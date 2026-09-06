/* ============================================================
 *  NovaOS -- NovaFS: a small inode based file system
 *
 *  block 0        : super block
 *  block A        : inode bitmap
 *  block B        : data bitmap
 *  block C..      : inode table
 *  block D..      : data blocks
 * ============================================================ */
#include "kernel.h"

#define FS_LBA_START 8192u          /* partition start, in 512-byte sectors */
#define SECTORS_PER_BLOCK (PAGE_SIZE / 512)
#define NOVAFS_MAGIC "NOVAFS10"

#define INODE_SIZE   128
#define INODES_PER_BLOCK (PAGE_SIZE / INODE_SIZE)
#define DIRENT_SIZE  64
#define DIRENTS_PER_BLOCK (PAGE_SIZE / DIRENT_SIZE)

#define INODE_DIRECT  12
#define BLK_PER_IND   (PAGE_SIZE / 4)

#define CACHE_BLOCKS  768
#define INVALID_BLOCK 0xFFFFFFFFu

struct novafs_sb {
    char magic[8];
    u32  block_size;
    u32  total_blocks;
    u32  inode_count;
    u32  inode_bitmap;
    u32  inode_bitmap_blocks;
    u32  data_bitmap;
    u32  data_bitmap_blocks;
    u32  inode_table;
    u32  inode_table_blocks;
    u32  data_start;
    u32  root_ino;
    u32  blocks_used;
    u32  reserved[13];
};

static struct novafs_sb sb;
static int fs_ready = 0;

struct cache_entry {
    u32 block;
    u32 dirty;
    u64 stamp;
    u8 *data;
};
static struct cache_entry cache[CACHE_BLOCKS];
static u64 cache_clock;

/* ------------------------------------------------------------ */
/*  block layer                                                 */
/* ------------------------------------------------------------ */
static int disk_read_blocks(u32 blk, u32 count, void *buf) {
    return ata_read_sectors(FS_LBA_START + blk * SECTORS_PER_BLOCK,
                            count * SECTORS_PER_BLOCK, buf);
}
static int disk_write_blocks(u32 blk, u32 count, const void *buf) {
    return ata_write_sectors(FS_LBA_START + blk * SECTORS_PER_BLOCK,
                             count * SECTORS_PER_BLOCK, buf);
}

void fs_sync(void) {
    if (!fs_ready) return;
    for (u32 i = 0; i < CACHE_BLOCKS; i++) {
        if (cache[i].block != INVALID_BLOCK && cache[i].dirty) {
            disk_write_blocks(cache[i].block, 1, cache[i].data);
            cache[i].dirty = 0;
        }
    }
}

static struct cache_entry *cache_find(u32 blk) {
    for (u32 i = 0; i < CACHE_BLOCKS; i++)
        if (cache[i].block == blk) return &cache[i];
    return NULL;
}

static struct cache_entry *cache_slot(u32 blk) {
    struct cache_entry *c = cache_find(blk);
    if (c) { c->stamp = ++cache_clock; return c; }

    /* free slot ? */
    for (u32 i = 0; i < CACHE_BLOCKS; i++) {
        if (cache[i].block == INVALID_BLOCK) {
            if (!cache[i].data) {
                cache[i].data = (u8 *)kmalloc(PAGE_SIZE);
                if (!cache[i].data) panic("fs cache oom");
            }
            cache[i].block = blk;
            cache[i].dirty = 0;
            if (disk_read_blocks(blk, 1, cache[i].data) != 0) {
                memset(cache[i].data, 0, PAGE_SIZE);
            }
            cache[i].stamp = ++cache_clock;
            return &cache[i];
        }
    }
    /* evict LRU */
    u32 victim = 0;
    u64 oldest = ~0ULL;
    for (u32 i = 0; i < CACHE_BLOCKS; i++) {
        if (cache[i].stamp < oldest) { oldest = cache[i].stamp; victim = i; }
    }
    c = &cache[victim];
    if (c->dirty) disk_write_blocks(c->block, 1, c->data);
    c->block = blk;
    c->dirty = 0;
    if (disk_read_blocks(blk, 1, c->data) != 0) memset(c->data, 0, PAGE_SIZE);
    c->stamp = ++cache_clock;
    return c;
}

static u8 *fs_block(u32 blk) {
    if (blk == INVALID_BLOCK || blk >= sb.total_blocks) return NULL;
    return cache_slot(blk)->data;
}
static void fs_block_dirty(u32 blk) {
    struct cache_entry *c = cache_find(blk);
    if (c) c->dirty = 1;
}

/* ------------------------------------------------------------ */
/*  bitmaps                                                     */
/* ------------------------------------------------------------ */
static int bm_get_bit(u32 bitmap_block, u32 idx) {
    u8 *b = fs_block(bitmap_block + idx / (PAGE_SIZE * 8));
    if (!b) return 1;
    return (b[(idx / 8) % PAGE_SIZE] >> (idx & 7)) & 1;
}
static void bm_set_bit(u32 bitmap_block, u32 idx, int v) {
    u8 *b = fs_block(bitmap_block + idx / (PAGE_SIZE * 8));
    if (!b) return;
    u32 off = (idx / 8) % PAGE_SIZE;
    if (v) b[off] |= (u8)(1u << (idx & 7));
    else   b[off] &= (u8)~(1u << (idx & 7));
    fs_block_dirty(bitmap_block + idx / (PAGE_SIZE * 8));
}
static u32 bm_alloc_bit(u32 bitmap_block, u32 limit) {
    for (u32 i = 0; i < limit; i++) {
        if (!bm_get_bit(bitmap_block, i)) {
            bm_set_bit(bitmap_block, i, 1);
            return i;
        }
    }
    return INVALID_BLOCK;
}

/* ------------------------------------------------------------ */
/*  inodes                                                      */
/* ------------------------------------------------------------ */
static struct novafs_inode *in_get(u32 ino) {
    if (ino == 0 || ino > sb.inode_count) return NULL;
    u32 idx = ino - 1;
    u8 *b = fs_block(sb.inode_table + idx / INODES_PER_BLOCK);
    if (!b) return NULL;
    return (struct novafs_inode *)(b + (idx % INODES_PER_BLOCK) * INODE_SIZE);
}
static void in_dirty(u32 ino) {
    if (ino == 0) return;
    fs_block_dirty(sb.inode_table + (ino - 1) / INODES_PER_BLOCK);
}

static u32 in_alloc(void) {
    u32 i = bm_alloc_bit(sb.inode_bitmap, sb.inode_count);
    if (i == INVALID_BLOCK) return 0;
    u32 ino = i + 1;
    struct novafs_inode *in = in_get(ino);
    memset(in, 0, INODE_SIZE);
    in->nlink = 0;
    in->size = 0;
    in->ctime = (u32)timer_ms();
    in->mtime = in->ctime;
    in_dirty(ino);
    return ino;
}

static void in_free(u32 ino) {
    struct novafs_inode *in = in_get(ino);
    if (!in) return;
    /* release data blocks */
    for (u32 i = 0; i < INODE_DIRECT; i++) {
        if (in->direct[i]) {
            bm_set_bit(sb.data_bitmap, in->direct[i] - sb.data_start, 0);
            in->direct[i] = 0;
        }
    }
    if (in->indirect) {
        u32 *tbl = (u32 *)fs_block(in->indirect);
        if (tbl) {
            for (u32 i = 0; i < BLK_PER_IND; i++) {
                if (tbl[i]) bm_set_bit(sb.data_bitmap, tbl[i] - sb.data_start, 0);
            }
        }
        bm_set_bit(sb.data_bitmap, in->indirect - sb.data_start, 0);
        in->indirect = 0;
    }
    in->size = 0;
    in->type = 0;
    in_dirty(ino);
    bm_set_bit(sb.inode_bitmap, ino - 1, 0);
}

/* return the physical block for logical index `idx`, allocating if needed */
static u32 in_block(struct novafs_inode *in, u32 ino, u32 idx, int alloc) {
    if (idx < INODE_DIRECT) {
        if (in->direct[idx]) return in->direct[idx];
        if (!alloc) return 0;
        u32 b = bm_alloc_bit(sb.data_bitmap, sb.total_blocks - sb.data_start);
        if (b == INVALID_BLOCK) return 0;
        u32 phys = b + sb.data_start;
        in->direct[idx] = phys;
        sb.blocks_used++;
        in_dirty(ino);
        u8 *z = fs_block(phys);
        if (z) { memset(z, 0, PAGE_SIZE); fs_block_dirty(phys); }
        return phys;
    }
    u32 j = idx - INODE_DIRECT;
    if (j >= BLK_PER_IND) return 0;
    if (!in->indirect) {
        if (!alloc) return 0;
        u32 b = bm_alloc_bit(sb.data_bitmap, sb.total_blocks - sb.data_start);
        if (b == INVALID_BLOCK) return 0;
        in->indirect = b + sb.data_start;
        sb.blocks_used++;
        in_dirty(ino);
        u8 *z = fs_block(in->indirect);
        if (z) { memset(z, 0, PAGE_SIZE); fs_block_dirty(in->indirect); }
    }
    u32 *tbl = (u32 *)fs_block(in->indirect);
    if (!tbl) return 0;
    if (tbl[j]) return tbl[j];
    if (!alloc) return 0;
    u32 b = bm_alloc_bit(sb.data_bitmap, sb.total_blocks - sb.data_start);
    if (b == INVALID_BLOCK) return 0;
    tbl[j] = b + sb.data_start;
    fs_block_dirty(in->indirect);
    sb.blocks_used++;
    u8 *z = fs_block(tbl[j]);
    if (z) { memset(z, 0, PAGE_SIZE); fs_block_dirty(tbl[j]); }
    return tbl[j];
}

/* ------------------------------------------------------------ */
/*  path handling                                               */
/* ------------------------------------------------------------ */
static u32 dir_lookup(u32 dir_ino, const char *name) {
    struct novafs_inode *in = in_get(dir_ino);
    if (!in || in->type != FT_DIR) return 0;
    u32 nblocks = (in->size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (u32 b = 0; b < nblocks; b++) {
        u32 phys = in_block(in, dir_ino, b, 0);
        if (!phys) continue;
        struct novafs_dirent *de = (struct novafs_dirent *)fs_block(phys);
        if (!de) continue;
        for (u32 i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (!de[i].ino || !de[i].nlen) continue;
            if (strlen(name) != de[i].nlen) continue;
            if (memcmp(de[i].name, name, de[i].nlen) == 0) return de[i].ino;
        }
    }
    return 0;
}

/* resolve an absolute path */
u32 fs_lookup(const char *path) {
    if (!fs_ready) return 0;
    while (*path == '/') path++;
    if (!*path) return sb.root_ino;

    u32 cur = sb.root_ino;
    char comp[64];
    while (*path) {
        u32 i = 0;
        while (*path && *path != '/') {
            if (i < sizeof(comp) - 1) comp[i++] = *path;
            path++;
        }
        comp[i] = 0;
        while (*path == '/') path++;
        if (!i) continue;
        if (comp[0] == '.' && comp[1] == 0) continue;
        if (comp[0] == '.' && comp[1] == '.' && comp[2] == 0) {
            /* no parent pointer in this simple FS: clamp to root */
            cur = sb.root_ino;
            continue;
        }
        cur = dir_lookup(cur, comp);
        if (!cur) return 0;
    }
    return cur;
}

u32 fs_size(u32 ino) {
    struct novafs_inode *in = in_get(ino);
    return in ? in->size : 0;
}
u32 fs_type(u32 ino) {
    struct novafs_inode *in = in_get(ino);
    return in ? in->type : 0;
}

/* ------------------------------------------------------------ */
/*  directory entries                                           */
/* ------------------------------------------------------------ */
static int dir_add(u32 dir_ino, const char *name, u32 child_ino, u32 ctype) {
    struct novafs_inode *din = in_get(dir_ino);
    if (!din || din->type != FT_DIR) return -1;
    u32 nlen = strlen(name);
    if (!nlen || nlen > 57) return -1;

    u32 nblocks = (din->size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (u32 b = 0; b < nblocks; b++) {
        u32 phys = in_block(din, dir_ino, b, 0);
        if (!phys) continue;
        struct novafs_dirent *de = (struct novafs_dirent *)fs_block(phys);
        if (!de) continue;
        for (u32 i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (de[i].ino) continue;
            de[i].ino = child_ino;
            de[i].type = (u8)ctype;
            de[i].nlen = (u8)nlen;
            memcpy(de[i].name, name, nlen);
            de[i].name[nlen] = 0;
            fs_block_dirty(phys);
            return 0;
        }
    }
    /* need a new block */
    u32 nb = nblocks;
    u32 phys = in_block(din, dir_ino, nb, 1);
    if (!phys) return -1;
    din = in_get(dir_ino);
    din->size = (nb + 1) * PAGE_SIZE;
    din->mtime = (u32)timer_ms();
    in_dirty(dir_ino);
    struct novafs_dirent *de = (struct novafs_dirent *)fs_block(phys);
    memset(de, 0, PAGE_SIZE);
    de[0].ino = child_ino;
    de[0].type = (u8)ctype;
    de[0].nlen = (u8)nlen;
    memcpy(de[0].name, name, nlen);
    fs_block_dirty(phys);
    return 0;
}

static int dir_remove(u32 dir_ino, const char *name) {
    struct novafs_inode *din = in_get(dir_ino);
    if (!din || din->type != FT_DIR) return -1;
    u32 nblocks = (din->size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (u32 b = 0; b < nblocks; b++) {
        u32 phys = in_block(din, dir_ino, b, 0);
        if (!phys) continue;
        struct novafs_dirent *de = (struct novafs_dirent *)fs_block(phys);
        if (!de) continue;
        for (u32 i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (!de[i].ino || !de[i].nlen) continue;
            if (strlen(name) != de[i].nlen) continue;
            if (memcmp(de[i].name, name, de[i].nlen)) continue;
            de[i].ino = 0;
            de[i].nlen = 0;
            de[i].name[0] = 0;
            fs_block_dirty(phys);
            return 0;
        }
    }
    return -1;
}

/* return the parent directory inode of a path */
static u32 parent_of(const char *path, char *leaf, u32 leafsz) {
    u32 len = strlen(path);
    if (!len) return 0;
    u32 slash = 0;
    for (u32 i = 0; i < len; i++) if (path[i] == '/') slash = i;
    if (!slash) return sb.root_ino;
    char tmp[256];
    if (slash >= sizeof(tmp)) return 0;
    memcpy(tmp, path, slash);
    tmp[slash] = 0;
    u32 start = slash;
    while (path[start] == '/') start++;
    u32 i = 0;
    while (path[start] && i < leafsz - 1) leaf[i++] = path[start++];
    leaf[i] = 0;
    return fs_lookup(tmp);
}

/* ------------------------------------------------------------ */
/*  public file operations                                      */
/* ------------------------------------------------------------ */
u32 fs_open(const char *path, u32 flags) {
    (void)flags;
    return fs_lookup(path);
}

u32 fs_read(u32 ino, u32 off, void *buf, u32 n) {
    struct novafs_inode *in = in_get(ino);
    if (!in) return 0;
    if (in->type == FT_DIR) return 0;
    if (off >= in->size) return 0;
    if (off + n > in->size) n = in->size - off;
    u8 *dst = (u8 *)buf;
    u32 done = 0;
    while (done < n) {
        u32 lb = (off + done) / PAGE_SIZE;
        u32 o  = (off + done) % PAGE_SIZE;
        u32 chunk = PAGE_SIZE - o;
        if (chunk > n - done) chunk = n - done;
        u32 phys = in_block(in, ino, lb, 0);
        if (!phys) break;
        u8 *src = fs_block(phys);
        if (!src) break;
        memcpy(dst + done, src + o, chunk);
        done += chunk;
        in = in_get(ino);   /* cache may have moved */
    }
    return done;
}

u32 fs_write_file(u32 ino, u32 off, const void *buf, u32 n, u32 size_hint) {
    (void)size_hint;
    struct novafs_inode *in = in_get(ino);
    if (!in || in->type == FT_DIR) return 0;

    if (size_hint && size_hint < in->size) {
        /* truncate */
        u32 old_blocks = (in->size + PAGE_SIZE - 1) / PAGE_SIZE;
        u32 new_blocks = (size_hint + PAGE_SIZE - 1) / PAGE_SIZE;
        for (u32 b = new_blocks; b < old_blocks; b++) {
            u32 phys = in_block(in, ino, b, 0);
            if (phys) {
                bm_set_bit(sb.data_bitmap, phys - sb.data_start, 0);
                sb.blocks_used--;
            }
        }
        /* clear direct/indirect slots beyond new_blocks */
        for (u32 i = new_blocks; i < INODE_DIRECT; i++) in->direct[i] = 0;
        in->size = size_hint;
        in_dirty(ino);
    }

    const u8 *src = (const u8 *)buf;
    u32 done = 0;
    while (done < n) {
        u32 pos = off + done;
        u32 lb = pos / PAGE_SIZE;
        u32 o  = pos % PAGE_SIZE;
        u32 chunk = PAGE_SIZE - o;
        if (chunk > n - done) chunk = n - done;
        u32 phys = in_block(in, ino, lb, 1);
        if (!phys) break;
        u8 *dst = fs_block(phys);
        if (!dst) break;
        memcpy(dst + o, src + done, chunk);
        fs_block_dirty(phys);
        done += chunk;
        in = in_get(ino);
    }
    in = in_get(ino);
    if (off + done > in->size) in->size = off + done;
    in->mtime = (u32)timer_ms();
    in_dirty(ino);
    return done;
}

u32 fs_resize(u32 ino, u32 newsize) {
    struct novafs_inode *in = in_get(ino);
    if (!in) return 0;
    if (newsize > in->size) {
        u32 pos = in->size;
        while (pos < newsize) {
            u32 lb = pos / PAGE_SIZE;
            if (!in_block(in, ino, lb, 1)) break;
            pos = (lb + 1) * PAGE_SIZE;
            in = in_get(ino);
        }
    }
    in = in_get(ino);
    in->size = newsize;
    in_dirty(ino);
    return in->size;
}

u32 fs_create(const char *path, u32 type) {
    char leaf[64];
    u32 dir = parent_of(path, leaf, sizeof(leaf));
    if (!dir) return 0;
    u32 exist = dir_lookup(dir, leaf);
    if (exist) return exist;
    u32 ino = in_alloc();
    if (!ino) return 0;
    struct novafs_inode *in = in_get(ino);
    in->type = type;
    in->size = 0;
    in->nlink = 1;
    in_dirty(ino);
    if (dir_add(dir, leaf, ino, type) != 0) { in_free(ino); return 0; }
    return ino;
}

u32 fs_mkdir(const char *path) {
    u32 ino = fs_create(path, FT_DIR);
    if (!ino) return 0;
    /* "." and ".." entries are implicit; keep size 0 for simplicity */
    return ino;
}

u32 fs_unlink(const char *path) {
    char leaf[64];
    u32 dir = parent_of(path, leaf, sizeof(leaf));
    if (!dir) return 0;
    u32 ino = dir_lookup(dir, leaf);
    if (!ino) return 0;
    struct novafs_inode *in = in_get(ino);
    if (in && in->type == FT_DIR && in->size > 0) {
        /* non-empty directory (rough check) */
        for (u32 b = 0; b < (in->size + PAGE_SIZE - 1) / PAGE_SIZE; b++) {
            u32 phys = in_block(in, ino, b, 0);
            if (!phys) continue;
            struct novafs_dirent *de = (struct novafs_dirent *)fs_block(phys);
            for (u32 i = 0; i < DIRENTS_PER_BLOCK; i++)
                if (de[i].ino) return 0;
        }
    }
    dir_remove(dir, leaf);
    if (in && in->nlink) in->nlink--;
    in_dirty(ino);
    if (!in || in->nlink == 0) in_free(ino);
    return 1;
}

u32 fs_rename(const char *oldp, const char *newp) {
    char oleaf[64], nleaf[64];
    u32 odir = parent_of(oldp, oleaf, sizeof(oleaf));
    u32 ndir = parent_of(newp, nleaf, sizeof(nleaf));
    if (!odir || !ndir) return 0;
    u32 ino = dir_lookup(odir, oleaf);
    if (!ino) return 0;
    struct novafs_inode *in = in_get(ino);
    u32 type = in ? in->type : FT_FILE;
    if (dir_add(ndir, nleaf, ino, type) != 0) return 0;
    dir_remove(odir, oleaf);
    return 1;
}

u32 fs_stat(const char *path, struct stat *st) {
    u32 ino = fs_lookup(path);
    if (!ino) return 0;
    struct novafs_inode *in = in_get(ino);
    if (!in) return 0;
    st->ino = ino;
    st->type = in->type;
    st->size = in->size;
    st->nlink = in->nlink;
    st->ctime = in->ctime;
    st->mtime = in->mtime;
    return 1;
}

u32 fs_readdir(u32 ino, u32 index, char *name, u32 *type, u32 *size) {
    struct novafs_inode *in = in_get(ino);
    if (!in || in->type != FT_DIR) return 0;
    u32 count = 0;
    u32 nblocks = (in->size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (u32 b = 0; b < nblocks; b++) {
        u32 phys = in_block(in, ino, b, 0);
        if (!phys) continue;
        struct novafs_dirent *de = (struct novafs_dirent *)fs_block(phys);
        if (!de) continue;
        for (u32 i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (!de[i].ino || !de[i].nlen) continue;
            if (count == index) {
                u32 n = de[i].nlen;
                memcpy(name, de[i].name, n);
                name[n] = 0;
                *type = de[i].type;
                struct novafs_inode *ci = in_get(de[i].ino);
                *size = ci ? ci->size : 0;
                return de[i].ino;
            }
            count++;
        }
        in = in_get(ino);
    }
    return 0;
}

/* ------------------------------------------------------------ */
void fs_init(void) {
    for (u32 i = 0; i < CACHE_BLOCKS; i++) {
        cache[i].block = INVALID_BLOCK;
        cache[i].dirty = 0;
        cache[i].stamp = 0;
        cache[i].data = NULL;
    }
    cache_clock = 0;

    u8 *b = (u8 *)kmalloc(PAGE_SIZE);
    if (disk_read_blocks(0, 1, b) != 0) {
        kprintf("[fs] disk read error\n");
        fs_ready = 0;
        return;
    }
    memcpy(&sb, b, sizeof(sb));
    if (memcmp(sb.magic, NOVAFS_MAGIC, 8) != 0) {
        kprintf("[fs] no NovaFS superblock at LBA %u\n", FS_LBA_START);
        fs_ready = 0;
        return;
    }
    kfree(b);

    fs_ready = 1;
    kprintf("  fs      : NovaFS %u blocks (%u KiB), %u inodes\n",
            sb.total_blocks, sb.total_blocks * 4, sb.inode_count);
}

int fs_is_ready(void) { return fs_ready; }
