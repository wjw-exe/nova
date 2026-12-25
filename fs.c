/* ============================================================
 *  NovaOS -- NovaFS
 *
 *  A small, fully writable inode based file system.  The image is
 *  produced by mkfs.py and loaded into RAM by stage2 (LBA 1024 ->
 *  physical 0x00400000).  The kernel works directly on that copy;
 *  fs_sync() writes it back to the boot disk.
 *
 *  Layout (4 KiB blocks), identical on disk and in RAM:
 *     block 0                     superblock
 *     block 1 .. 1+n              inode table (128 B per inode)
 *     next m blocks               block bitmap (1 bit per block, 1 = used)
 *     data_start ..               file and directory data
 *
 *  Inode 0 is reserved, inode 1 is the root directory.  A directory is a
 *  sequence of 32-byte entries (u32 inode + char name[28]) inside its
 *  first direct blocks; inode == 0xFFFFFFFF marks a free slot.
 * ============================================================ */
#include "kernel.h"
#include "fs.h"

#define RAMDISK_LBA       1024u     /* must match stage2.asm            */
#define DIRENT_SIZE       32u       /* u32 inode + char name[28]        */
#define DIRENTS_PER_BLOCK (FS_BLOCK_SIZE / DIRENT_SIZE)
#define BITS_PER_BLOCK     (FS_BLOCK_SIZE * 8u)
#define ROOT_INO_DEFAULT   1u

static struct fs_super sb;
static u8     *vol;                 /* ramdisk base                     */
static u32     vol_bytes;
static int     fs_ready;

/* ------------------------------------------------------------ */
/*  block / bitmap accessors                                    */
/* ------------------------------------------------------------ */
static u8 *blk(u32 n)
{
    if (!vol || n >= sb.total_blocks) return NULL;
    return vol + n * FS_BLOCK_SIZE;
}

static u8 *bm_byte(u32 b)
{
    u32 which = b / BITS_PER_BLOCK;
    u8 *m;

    if (which >= sb.bitmap_blocks) return NULL;
    m = blk(sb.bitmap_block + which);
    if (!m) return NULL;
    return m + ((b % BITS_PER_BLOCK) >> 3);
}

static int bm_test(u32 b)
{
    u8 *p = bm_byte(b);
    if (!p) return 1;                       /* out of range: pretend used */
    return (*p >> (b & 7u)) & 1u;
}

static void bm_set(u32 b, int used)
{
    u8 *p = bm_byte(b);
    if (!p) return;
    if (used) *p = (u8)(*p | (1u << (b & 7u)));
    else      *p = (u8)(*p & ~(1u << (b & 7u)));
}

static u32 block_alloc(void)
{
    u32 b;

    for (b = sb.data_start; b < sb.total_blocks; b++) {
        u8 *p;
        if (bm_test(b)) continue;
        p = blk(b);
        bm_set(b, 1);
        if (p) memset(p, 0, FS_BLOCK_SIZE);
        return b;
    }
    return 0;
}

static void block_free(u32 b)
{
    if (b >= sb.data_start && b < sb.total_blocks) bm_set(b, 0);
}

/* ------------------------------------------------------------ */
/*  inodes                                                      */
/* ------------------------------------------------------------ */
static struct fs_inode *inode_at(u32 ino)
{
    u8 *tbl;
    u32 off;

    if (!vol || ino >= sb.inode_count) return NULL;
    tbl = blk(sb.inode_table_block);
    if (!tbl) return NULL;
    off = ino * FS_INODE_SIZE;
    if (off + FS_INODE_SIZE > sb.inode_table_blocks * FS_BLOCK_SIZE) return NULL;
    return (struct fs_inode *)(tbl + off);
}

static u32 inode_alloc(u32 type)
{
    u32 i;

    for (i = 2; i < sb.inode_count; i++) {          /* 0 reserved, 1 = root */
        struct fs_inode *in = inode_at(i);
        if (in && in->type == FS_TYPE_FREE) {
            memset(in, 0, FS_INODE_SIZE);
            in->type = type;
            in->size = 0;
            return i;
        }
    }
    return 0;
}

static void inode_wipe(u32 ino)
{
    struct fs_inode *in = inode_at(ino);
    u32 i;

    if (!in) return;
    for (i = 0; i < FS_DIRECT_BLOCKS; i++)
        if (in->blocks[i]) {
            block_free(in->blocks[i]);
            in->blocks[i] = 0;
        }
    memset(in, 0, FS_INODE_SIZE);
}

/* ------------------------------------------------------------ */
/*  directory entries                                           */
/* ------------------------------------------------------------ */
static struct fs_dirent_raw *dirent_at(struct fs_inode *dir, u32 idx)
{
    u32 b = idx / DIRENTS_PER_BLOCK;
    u8 *p;

    if (b >= FS_DIRECT_BLOCKS || !dir->blocks[b]) return NULL;
    p = blk(dir->blocks[b]);
    if (!p) return NULL;
    return (struct fs_dirent_raw *)(p + (idx % DIRENTS_PER_BLOCK) * DIRENT_SIZE);
}

static int name_matches(const char *field, const char *name)
{
    u32 n = (u32)strlen(name);

    if (n == 0 || n > FS_NAME_MAX) return 0;
    if (memcmp(field, name, n) != 0) return 0;
    if (n == FS_NAME_MAX) return 1;          /* name[27] holds no NUL */
    return field[n] == 0;
}

static int name_fits(const char *name)
{
    u32 n = (u32)strlen(name);
    return n > 0 && n <= FS_NAME_MAX;
}

static u32 dir_lookup(u32 dir_ino, const char *name)
{
    struct fs_inode *dir = inode_at(dir_ino);
    u32 count, i;

    if (!dir || dir->type != FS_TYPE_DIR) return 0;
    count = dir->size / DIRENT_SIZE;
    for (i = 0; i < count; i++) {
        struct fs_dirent_raw *de = dirent_at(dir, i);
        if (!de || de->inode == FS_DIRENT_FREE || de->inode == 0) continue;
        if (name_matches(de->name, name)) return de->inode;
    }
    return 0;
}

static int dir_add(u32 dir_ino, const char *name, u32 child)
{
    struct fs_inode *dir = inode_at(dir_ino);
    u32 count, i;
    struct fs_dirent_raw *de;

    if (!dir || dir->type != FS_TYPE_DIR) return -1;
    if (!name_fits(name)) return -1;

    count = dir->size / DIRENT_SIZE;

    /* reuse a hole left by a delete */
    for (i = 0; i < count; i++) {
        de = dirent_at(dir, i);
        if (de && (de->inode == FS_DIRENT_FREE || de->inode == 0)) {
            memset(de, 0, DIRENT_SIZE);
            de->inode = child;
            memcpy(de->name, name, strlen(name));
            return 0;
        }
    }

    /* append a new entry */
    if (count >= FS_DIRECT_BLOCKS * DIRENTS_PER_BLOCK) return -1;
    if (dir->blocks[count / DIRENTS_PER_BLOCK] == 0) {
        u32 nb = block_alloc();
        if (!nb) return -1;
        dir->blocks[count / DIRENTS_PER_BLOCK] = nb;
    }
    de = dirent_at(dir, count);
    if (!de) return -1;
    memset(de, 0, DIRENT_SIZE);
    de->inode = child;
    memcpy(de->name, name, strlen(name));
    dir->size += DIRENT_SIZE;
    return 0;
}

static int dir_remove(u32 dir_ino, const char *name)
{
    struct fs_inode *dir = inode_at(dir_ino);
    u32 count, i;

    if (!dir || dir->type != FS_TYPE_DIR) return -1;
    count = dir->size / DIRENT_SIZE;
    for (i = 0; i < count; i++) {
        struct fs_dirent_raw *de = dirent_at(dir, i);
        if (!de || de->inode == FS_DIRENT_FREE || de->inode == 0) continue;
        if (name_matches(de->name, name)) {
            de->inode = FS_DIRENT_FREE;
            memset(de->name, 0, sizeof(de->name));
            return 0;
        }
    }
    return -1;
}

/* ------------------------------------------------------------ */
/*  path resolution                                             */
/* ------------------------------------------------------------ */
static u32 lookup(const char *path)
{
    u32 cur;
    char comp[FS_NAME_MAX + 1];

    if (!fs_ready || !path) return 0;
    while (*path == '/') path++;
    cur = sb.root_inode ? sb.root_inode : ROOT_INO_DEFAULT;
    if (!*path) return cur;

    while (*path) {
        u32 n = 0;
        while (*path && *path != '/') {
            if (n < FS_NAME_MAX) comp[n++] = *path;
            path++;
        }
        comp[n] = 0;
        while (*path == '/') path++;
        if (n == 0) continue;
        if (comp[0] == '.' && comp[1] == 0) continue;
        if (comp[0] == '.' && comp[1] == '.' && comp[2] == 0) {
            cur = sb.root_inode ? sb.root_inode : ROOT_INO_DEFAULT;
            continue;                        /* no ".." links: clamp to / */
        }
        cur = dir_lookup(cur, comp);
        if (!cur) return 0;
    }
    return cur;
}

/* split "/a/b/c" into parent inode + leaf name */
static int split_parent(const char *path, u32 *parent, char *leaf, u32 leafsz)
{
    u32 len, slash, i, start;
    char tmp[128];

    if (!path || leafsz < 2) return 0;
    len = (u32)strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return 0;

    slash = 0;
    for (i = 0; i < len; i++) if (path[i] == '/') slash = i + 1;

    start = slash;
    i = 0;
    while (path[start] && i < leafsz - 1) leaf[i++] = path[start++];
    leaf[i] = 0;
    if (i == 0) return 0;

    if (slash == 0) {                        /* no slash: parent is root */
        *parent = sb.root_inode ? sb.root_inode : ROOT_INO_DEFAULT;
        return 1;
    }

    memcpy(tmp, path, slash);                /* keep the trailing '/'    */
    tmp[slash] = 0;
    *parent = lookup(tmp);
    return *parent != 0;
}

/* ------------------------------------------------------------ */
/*  byte level file access                                      */
/* ------------------------------------------------------------ */
static int read_at(u32 ino, u32 off, void *buf, u32 n)
{
    struct fs_inode *in = inode_at(ino);
    u8 *dst = (u8 *)buf;
    u32 done = 0;

    if (!in || in->type != FS_TYPE_FILE) return -1;
    if (off >= in->size) return 0;
    if (off + n > in->size) n = in->size - off;

    while (done < n) {
        u32 pos = off + done;
        u32 lb = pos / FS_BLOCK_SIZE;
        u32 o  = pos % FS_BLOCK_SIZE;
        u32 chunk = FS_BLOCK_SIZE - o;
        u8 *src;

        if (chunk > n - done) chunk = n - done;
        if (lb >= FS_DIRECT_BLOCKS || !in->blocks[lb]) break;
        src = blk(in->blocks[lb]);
        if (!src) break;
        memcpy(dst + done, src + o, chunk);
        done += chunk;
    }
    return (int)done;
}

static int write_at(u32 ino, u32 off, const void *buf, u32 n)
{
    struct fs_inode *in = inode_at(ino);
    const u8 *src = (const u8 *)buf;
    u32 done = 0;

    if (!in || in->type != FS_TYPE_FILE) return -1;
    if (off + n > FS_MAX_FILE_SIZE) return -1;

    while (done < n) {
        u32 pos = off + done;
        u32 lb = pos / FS_BLOCK_SIZE;
        u32 o  = pos % FS_BLOCK_SIZE;
        u32 chunk = FS_BLOCK_SIZE - o;
        u8 *dst;

        if (chunk > n - done) chunk = n - done;
        if (lb >= FS_DIRECT_BLOCKS) break;
        if (!in->blocks[lb]) {
            u32 nb = block_alloc();
            if (!nb) break;
            in->blocks[lb] = nb;
        }
        dst = blk(in->blocks[lb]);
        if (!dst) break;
        memcpy(dst + o, src + done, chunk);
        done += chunk;
    }
    if (off + done > in->size) in->size = off + done;
    return (int)done;
}

/* ------------------------------------------------------------ */
/*  lifecycle                                                   */
/* ------------------------------------------------------------ */
int fs_init(void)
{
    fs_ready = 0;
    vol = NULL;
    vol_bytes = 0;

    if (!g_boot || g_boot->magic != 0x41564F4Eu) return 0;
    if (!g_boot->ramdisk_addr || g_boot->ramdisk_size < FS_BLOCK_SIZE) return 0;

    vol = (u8 *)(uintptr_t)g_boot->ramdisk_addr;
    vol_bytes = g_boot->ramdisk_size;

    memcpy(&sb, vol, sizeof(sb));
    if (memcmp(sb.magic, FS_MAGIC, 8) != 0) {
        kprintf("  fs      : no NovaFS superblock in the ramdisk\n");
        return 0;
    }
    if (sb.version != 1u ||
        sb.block_size != FS_BLOCK_SIZE ||
        sb.total_blocks == 0 ||
        sb.inode_count < 2 ||
        sb.root_inode == 0 ||
        sb.root_inode >= sb.inode_count ||
        sb.inode_table_block == 0 ||
        sb.inode_table_block + sb.inode_table_blocks > sb.total_blocks ||
        sb.bitmap_block == 0 ||
        sb.bitmap_block + sb.bitmap_blocks > sb.total_blocks ||
        sb.data_start == 0 ||
        sb.data_start >= sb.total_blocks ||
        sb.total_blocks * FS_BLOCK_SIZE > vol_bytes) {
        kprintf("  fs      : NovaFS superblock is inconsistent\n");
        return 0;
    }

    fs_ready = 1;
    kprintf("  fs      : NovaFS %u blocks (%u KiB), %u inodes\n",
            sb.total_blocks, (sb.total_blocks * FS_BLOCK_SIZE) / 1024u,
            sb.inode_count);
    return 1;
}

int fs_sync(void)
{
    if (!fs_ready || !vol) return -1;
    if (ata_write(RAMDISK_LBA, vol_bytes / 512u, vol) != 0) return -1;
    return 0;
}

int fs_ok(void)
{
    return fs_ready;
}

/* ------------------------------------------------------------ */
/*  queries                                                     */
/* ------------------------------------------------------------ */
int fs_exists(const char *path)
{
    return lookup(path) != 0;
}

int fs_is_dir(const char *path)
{
    struct fs_inode *in = inode_at(lookup(path));
    return in ? (in->type == FS_TYPE_DIR) : 0;
}

int fs_file_size(const char *path)
{
    struct fs_inode *in = inode_at(lookup(path));
    if (!in || in->type != FS_TYPE_FILE) return -1;
    return (int)in->size;
}

u32 fs_total_bytes(void)
{
    return fs_ready ? sb.total_blocks * FS_BLOCK_SIZE : 0;
}

u32 fs_used_bytes(void)
{
    u32 b, used = 0;

    if (!fs_ready) return 0;
    for (b = 0; b < sb.total_blocks; b++)
        if (bm_test(b)) used++;
    return used * FS_BLOCK_SIZE;
}

u32 fs_free_bytes(void)
{
    return fs_total_bytes() - fs_used_bytes();
}

/* ------------------------------------------------------------ */
/*  data access                                                 */
/* ------------------------------------------------------------ */
int fs_read_file(const char *path, void *buf, int max)
{
    u32 ino = lookup(path);

    if (!ino || !buf || max <= 0) return -1;
    return read_at(ino, 0, buf, (u32)max);
}

int fs_write_file(const char *path, const void *buf, int size)
{
    u32 ino, keep, b;
    struct fs_inode *in;
    int n;

    if (!fs_ready || size < 0 || (size > 0 && !buf)) return -1;
    if ((u32)size > FS_MAX_FILE_SIZE) return -1;

    ino = lookup(path);
    if (!ino) {
        if (!fs_create(path)) return -1;
        ino = lookup(path);
        if (!ino) return -1;
    }
    in = inode_at(ino);
    if (!in || in->type != FS_TYPE_FILE) return -1;

    n = (size > 0) ? write_at(ino, 0, buf, (u32)size) : 0;
    if (n < 0) return -1;

    in = inode_at(ino);
    keep = ((u32)size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;
    for (b = keep; b < FS_DIRECT_BLOCKS; b++)
        if (in->blocks[b]) {
            block_free(in->blocks[b]);
            in->blocks[b] = 0;
        }
    in->size = (u32)size;
    return n;
}

int fs_append_file(const char *path, const void *buf, int size)
{
    u32 ino = lookup(path);
    int cur;

    if (!ino || !buf || size < 0) return -1;
    cur = fs_file_size(path);
    if (cur < 0) return -1;
    if ((u32)cur + (u32)size > FS_MAX_FILE_SIZE) return -1;
    return write_at(ino, (u32)cur, buf, (u32)size);
}

/* ------------------------------------------------------------ */
/*  directory access                                            */
/* ------------------------------------------------------------ */
int fs_list_dir(const char *path, fs_dirent_t *out, int max)
{
    u32 ino = lookup(path);
    struct fs_inode *dir;
    u32 count, i, n = 0;

    if (!ino || !out || max <= 0) return -1;
    dir = inode_at(ino);
    if (!dir || dir->type != FS_TYPE_DIR) return -1;

    count = dir->size / DIRENT_SIZE;
    for (i = 0; i < count && n < (u32)max; i++) {
        struct fs_dirent_raw *de = dirent_at(dir, i);
        struct fs_inode *ci;

        if (!de || de->inode == FS_DIRENT_FREE || de->inode == 0) continue;
        ci = inode_at(de->inode);
        out[n].inode = de->inode;
        memset(out[n].name, 0, sizeof(out[n].name));
        memcpy(out[n].name, de->name, FS_NAME_MAX);
        out[n].type = ci ? ci->type : FS_TYPE_FREE;
        out[n].size = ci ? ci->size : 0;
        n++;
    }
    return (int)n;
}

int fs_mkdir(const char *path)
{
    char leaf[FS_NAME_MAX + 1];
    u32 parent, ino, nb;
    struct fs_inode *in;

    if (!fs_ready || !split_parent(path, &parent, leaf, sizeof(leaf))) return 0;
    if (lookup(path)) return 0;

    ino = inode_alloc(FS_TYPE_DIR);
    if (!ino) return 0;
    nb = block_alloc();
    if (!nb) {
        inode_wipe(ino);
        return 0;
    }
    in = inode_at(ino);
    in->blocks[0] = nb;
    in->size = 0;

    if (dir_add(parent, leaf, ino) != 0) {
        inode_wipe(ino);
        return 0;
    }
    return 1;
}

int fs_create(const char *path)
{
    char leaf[FS_NAME_MAX + 1];
    u32 parent, ino;

    if (!fs_ready || !split_parent(path, &parent, leaf, sizeof(leaf))) return 0;
    if (lookup(path)) return 1;              /* already there */

    ino = inode_alloc(FS_TYPE_FILE);
    if (!ino) return 0;
    if (dir_add(parent, leaf, ino) != 0) {
        inode_wipe(ino);
        return 0;
    }
    return 1;
}

int fs_delete(const char *path)
{
    char leaf[FS_NAME_MAX + 1];
    u32 parent, ino;
    struct fs_inode *in;
    u32 count, i;

    if (!fs_ready || !split_parent(path, &parent, leaf, sizeof(leaf))) return 0;
    ino = lookup(path);
    if (!ino || ino == sb.root_inode) return 0;

    in = inode_at(ino);
    if (in && in->type == FS_TYPE_DIR) {
        count = in->size / DIRENT_SIZE;
        for (i = 0; i < count; i++) {
            struct fs_dirent_raw *de = dirent_at(in, i);
            if (de && de->inode != FS_DIRENT_FREE && de->inode != 0)
                return 0;                    /* directory not empty */
        }
    }
    if (dir_remove(parent, leaf) != 0) return 0;
    inode_wipe(ino);
    return 1;
}

int fs_rename(const char *from, const char *to)
{
    char fleaf[FS_NAME_MAX + 1], tleaf[FS_NAME_MAX + 1];
    u32 fparent, tparent, ino;

    if (!fs_ready) return 0;
    if (!split_parent(from, &fparent, fleaf, sizeof(fleaf))) return 0;
    if (!split_parent(to, &tparent, tleaf, sizeof(tleaf))) return 0;

    ino = lookup(from);
    if (!ino || ino == sb.root_inode) return 0;
    if (lookup(to)) return 0;
    if (dir_add(tparent, tleaf, ino) != 0) return 0;
    dir_remove(fparent, fleaf);
    return 1;
}

int fs_copy(const char *from, const char *to)
{
    static u8 scratch[FS_BLOCK_SIZE];
    u32 src = lookup(from), dst;
    int total = fs_file_size(from);
    int done = 0;

    if (!src || total < 0) return 0;
    if (fs_write_file(to, NULL, 0) < 0) return 0;   /* create or truncate */
    dst = lookup(to);
    if (!dst) return 0;

    while (done < total) {
        int chunk = total - done;
        int got;
        if (chunk > (int)FS_BLOCK_SIZE) chunk = (int)FS_BLOCK_SIZE;
        got = read_at(src, (u32)done, scratch, (u32)chunk);
        if (got <= 0) return 0;
        if (write_at(dst, (u32)done, scratch, (u32)got) != got) return 0;
        done += got;
    }
    return 1;
}

/* kept for callers that only want to know whether the volume mounted */
int fs_is_ready(void)
{
    return fs_ready;
}
