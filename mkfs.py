#!/usr/bin/env python3
"""
NovaOS -- NovaFS image builder

Takes a directory tree (rootfs/) and produces a NovaFS image that stage2
loads into RAM at 4 MiB.

Layout (4 KiB blocks)
    block 0                     superblock
    block 1 .. 1+n              inode table (32 inodes per block)
    next m blocks               block allocation bitmap
    remaining blocks            file / directory data

Inode 0 is reserved, inode 1 is the root directory.
"""
import os
import struct
import sys

BLOCK = 4096
INODE_SIZE = 128
INODES_PER_BLK = BLOCK // INODE_SIZE
DIRECT_BLOCKS = 16
NAME_MAX = 27
MAGIC = b"NOVAFS1"
FS_FREE, FS_FILE, FS_DIR = 0, 1, 2


class Node:
    def __init__(self, name, is_dir):
        self.name = name
        self.is_dir = is_dir
        self.children = {}          # name -> Node   (directories)
        self.data = b""             # files
        self.ino = 0


def build_tree(root):
    """Read rootfs/ into an in-memory tree."""
    r = Node("", True)
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        rel = os.path.relpath(dirpath, root)
        if rel == ".":
            cur = r
        else:
            cur = r
            for part in rel.split(os.sep):
                if part not in cur.children:
                    cur.children[part] = Node(part, True)
                cur = cur.children[part]
        for d in dirnames:
            cur.children[d] = Node(d, True)
        for f in sorted(filenames):
            path = os.path.join(dirpath, f)
            with open(path, "rb") as fh:
                n = Node(f, False)
                n.data = fh.read()
                cur.children[f] = n
    return r


def flatten(root):
    """Return a list of (node, parent_ino) in a stable order."""
    out = []
    counter = [2]                   # 0 reserved, 1 = root

    def walk(node, parent):
        for name in sorted(node.children.keys()):
            child = node.children[name]
            child.ino = counter[0]
            counter[0] += 1
            out.append((child, parent))
            if child.is_dir:
                walk(child, child.ino)

    root.ino = 1
    out.append((root, 0))
    walk(root, 1)
    return out, counter[0]


def pad(data, size):
    if len(data) >= size:
        return data[:size]
    return data + b"\x00" * (size - len(data))


def make_image(root_dir, out_path, total_blocks=512):
    """total_blocks defaults to 512 => a 2 MiB image."""
    tree = build_tree(root_dir)
    nodes, used_inodes = flatten(tree)

    # Reserve far more inodes than the tree needs.  Sizing the table to
    # exactly the number of files means the running system has no free
    # inode at all, so mkdir / touch / saving a file all fail and NovaFS
    # behaves as if it were read only.  Round up to whole blocks and keep
    # generous headroom.
    inode_count = max(used_inodes * 3, 256)
    inode_count = ((inode_count + INODES_PER_BLK - 1) // INODES_PER_BLK) * INODES_PER_BLK

    if inode_count > total_blocks:
        raise SystemExit("too many files for the requested image size")

    inode_blocks = (inode_count + INODES_PER_BLK - 1) // INODES_PER_BLK
    bitmap_start = 1 + inode_blocks
    data_start = bitmap_start + 1

    # allocate: directories get one block, files get ceil(size/BLOCK)
    blocks_free = [False] * total_blocks
    for i in range(data_start):
        blocks_free[i] = True       # metadata is never free
    next_block = [data_start]
    bitmap_blocks = 1
    blocks_free[bitmap_start] = True

    def alloc(n):
        if next_block[0] + n > total_blocks:
            raise SystemExit("image too small: increase total_blocks")
        start = next_block[0]
        for i in range(start, start + n):
            blocks_free[i] = True
        next_block[0] += n
        return start

    image = bytearray(total_blocks * BLOCK)

    def write_block(idx, data):
        image[idx * BLOCK:(idx + 1) * BLOCK] = pad(data, BLOCK)

    inodes = []
    for node, parent in nodes:
        if node.is_dir:
            b = alloc(1)
            blocks = [b] + [0] * (DIRECT_BLOCKS - 1)
            size = 0
            # directory entries are filled in below
            entries = []
            for name in sorted(node.children.keys()):
                entries.append((node.children[name].ino, name))
            buf = bytearray()
            for ino, name in entries:
                nb = name.encode("utf-8")[:NAME_MAX]
                buf += struct.pack("<I", ino) + pad(nb, 28)
            # fill the rest of the block with the "free" marker
            per_block = BLOCK // 32
            while len(buf) + 32 <= BLOCK:
                buf += struct.pack("<I", 0xFFFFFFFF) + b"\x00" * 28
            write_block(b, bytes(buf))
            size = len(entries) * 32
            inodes.append((FS_DIR, size, blocks, node))
        else:
            data = node.data
            n = (len(data) + BLOCK - 1) // BLOCK
            if n == 0:
                n = 1
            if n > DIRECT_BLOCKS:
                print("warning: %s is too large, truncating" % node.name)
                data = data[:DIRECT_BLOCKS * BLOCK]
                n = DIRECT_BLOCKS
            if n == 0:
                blocks = [0] * DIRECT_BLOCKS
            else:
                start = alloc(n)
                for i in range(n):
                    chunk = data[i * BLOCK:(i + 1) * BLOCK]
                    write_block(start + i, chunk)
                blocks = [start + i for i in range(n)]
                blocks += [0] * (DIRECT_BLOCKS - n)
            inodes.append((FS_FILE, len(data), blocks, node))

    # ---- inode table ----
    # Place each node at ITS OWN inode number (node.ino), not at its
    # position in the list.  flatten() numbers nodes in DFS order
    # (1 = root, 2 = first child, ...) and directory entries record those
    # numbers; appending in list order instead shifted every inode by one
    # and dropped the root from the table, so root_inode pointed at an
    # empty directory and 'ls /' showed nothing.
    inode_table = bytearray(INODE_SIZE * inode_count)
    for typ, size, blocks, node in inodes:
        off = node.ino * INODE_SIZE
        raw = struct.pack("<II", typ, size)
        for b in blocks:
            raw += struct.pack("<I", b)
        raw += struct.pack("<I", 0)     # created
        raw += b"\x00" * (12 * 4)       # reserved
        inode_table[off:off + INODE_SIZE] = pad(raw, INODE_SIZE)
    for i in range(1, inode_blocks + 1):
        write_block(i, bytes(inode_table[(i - 1) * BLOCK:i * BLOCK]))

    # ---- block bitmap: 1 = used ----
    # One bit per block.  The kernel reads this bitmap bit by bit, so
    # writing whole bytes would mark eight times too many blocks as used.
    nbytes = (total_blocks + 7) // 8
    bitmap = bytearray(nbytes)
    for i in range(next_block[0]):
        bitmap[i >> 3] |= (1 << (i & 7))
    write_block(bitmap_start, pad(bytes(bitmap), BLOCK))

    # ---- superblock ----
    sb = struct.pack("<8sIIIIIIIII",
                     MAGIC, 1, BLOCK, total_blocks, inode_count,
                     1, inode_blocks,
                     bitmap_start, bitmap_blocks,
                     data_start)
    sb += struct.pack("<I", 1)          # root inode
    write_block(0, sb)

    with open(out_path, "wb") as fh:
        fh.write(bytes(image))

    used = next_block[0]
    print("mkfs: %s  %u blocks (%u KiB), %u inodes, %u blocks used"
          % (out_path, total_blocks, total_blocks * 4, inode_count, used))


if __name__ == "__main__":
    root = sys.argv[1] if len(sys.argv) > 1 else "rootfs"
    out = sys.argv[2] if len(sys.argv) > 2 else "build/novafs.img"
    size = int(sys.argv[3]) if len(sys.argv) > 3 else 512
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    make_image(root, out, size)
