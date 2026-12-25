#!/usr/bin/env python3
"""
NovaOS -- NovaFS on-disk image validator

Reads a NovaFS image straight from disk (independently of fs.c), walks the
directory tree and checks that every block a directory occupies is marked
used in the block bitmap.

    python3 tests/verify_image.py build/novafs.img            # standalone image
    python3 tests/verify_image.py build/novaos.img 1024       # inside the disk image

Second argument is the LBA the NovaFS image starts at (0 = plain image,
1024 = where mkimage.py puts it inside build/novaos.img).
"""
import struct
import sys

MAGIC = b"NOVAFS1\x00"
TYPE_FILE, TYPE_DIR = 1, 2


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    path = argv[1]
    lba = int(argv[2]) if len(argv) > 2 else 0

    raw = open(path, "rb").read()[lba * 512:]
    magic, ver, bsz, total, inodes, itbl, itbln, bmb, bmn, dstart = \
        struct.unpack_from("<8sIIIIIIIII", raw, 0)
    root = struct.unpack_from("<I", raw, 44)[0]
    print("super: magic=%r ver=%u block=%u total=%u inodes=%u "
          "inode_table=%u+%u bitmap=%u+%u data=%u root=%u"
          % (magic, ver, bsz, total, inodes, itbl, itbln, bmb, bmn, dstart, root))
    if magic != MAGIC:
        print("FAIL: bad magic %r" % (magic,))
        return 1
    if ver != 1 or bsz != 4096:
        print("FAIL: unsupported version/block size")
        return 1

    def block(n):
        return raw[n * bsz:(n + 1) * bsz]

    def inode(i):
        b = block(itbl + i * 128 // bsz)
        off = (i * 128) % bsz
        typ, size = struct.unpack_from("<II", b, off)
        blocks = list(struct.unpack_from("<16I", b, off + 8))
        return typ, size, blocks

    used = set()

    def walk(ino, depth):
        typ, size, blocks = inode(ino)
        if typ != TYPE_DIR:
            return
        entries = []
        for blkno in blocks:
            if blkno == 0:
                continue
            used.add(blkno)
            b = block(blkno)
            for k in range(0, bsz, 32):
                ci = struct.unpack_from("<I", b, k)[0]
                if ci in (0, 0xFFFFFFFF):
                    continue
                name = b[k + 4:k + 32].split(b"\x00")[0].decode("utf-8", "replace")
                entries.append((name, ci))
        for name, ci in entries:
            child = inode(ci)[0]
            print("  " * depth + ("[%s]" % name if child == TYPE_DIR else name))
            walk(ci, depth + 1)
        if size != len(entries) * 32:
            print("FAIL: dir inode %u has size %u but %u entries"
                  % (ino, size, len(entries)))

    walk(root, 1)

    bm = block(bmb)
    marked = {i for i in range(total) if (bm[i >> 3] >> (i & 7)) & 1}
    missing = sorted(used - marked)
    print("blocks used by directories: %s" % sorted(used))
    print("blocks marked in bitmap:    %u" % len(marked))
    if missing:
        print("FAIL: bitmap does not mark %s" % missing)
        return 1
    print("OK: image is self-consistent")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
