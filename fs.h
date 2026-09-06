/* =====================================================================
 *  NovaOS -- NovaFS: a small, fully writable inode based file system
 *
 *  Layout (4 KiB blocks):
 *     block 0                  superblock
 *     block 1 .. 1+n           inode table (32 inodes per block)
 *     next m blocks            block allocation bitmap
 *     remaining blocks         file / directory data
 *
 *  The whole image lives in RAM (loaded by stage2) and can be written
 *  back to the boot disk with fs_sync().
 * ===================================================================== */
#ifndef NOVAFS_H
#define NOVAFS_H

#include <novaos.h>

#define FS_BLOCK_SIZE      4096u
#define FS_MAGIC           "NOVAFS1"
#define FS_INODE_SIZE      128u
#define FS_INODES_PER_BLK  (FS_BLOCK_SIZE / FS_INODE_SIZE)
#define FS_DIRECT_BLOCKS   16u
#define FS_NAME_MAX        27u
#define FS_MAX_FILE_SIZE   (FS_DIRECT_BLOCKS * FS_BLOCK_SIZE)

#define FS_TYPE_FREE       0u
#define FS_TYPE_FILE       1u
#define FS_TYPE_DIR        2u

#define FS_DIRENT_FREE     0xFFFFFFFFu

struct fs_super {
    char     magic[8];
    uint32_t version;
    uint32_t block_size;
    uint32_t total_blocks;
    uint32_t inode_count;
    uint32_t inode_table_block;
    uint32_t inode_table_blocks;
    uint32_t bitmap_block;
    uint32_t bitmap_blocks;
    uint32_t data_start;
    uint32_t root_inode;
};

struct fs_inode {
    uint32_t type;
    uint32_t size;
    uint32_t blocks[FS_DIRECT_BLOCKS];
    uint32_t created;
    uint32_t reserved[12];
};

struct fs_dirent_raw {
    uint32_t inode;
    char     name[28];
};

typedef struct {
    uint32_t inode;
    char     name[28];
    uint32_t type;
    uint32_t size;
} fs_dirent_t;

/* lifecycle */
int fs_init(void);
int fs_sync(void);
int fs_ok(void);

/* queries */
int      fs_exists(const char *path);
int      fs_is_dir(const char *path);
int      fs_file_size(const char *path);
uint32_t fs_total_bytes(void);
uint32_t fs_used_bytes(void);
uint32_t fs_free_bytes(void);

/* data access */
int fs_read_file(const char *path, void *buf, int max);
int fs_write_file(const char *path, const void *buf, int size);
int fs_append_file(const char *path, const void *buf, int size);

/* directory access */
int fs_list_dir(const char *path, fs_dirent_t *out, int max);
int fs_mkdir(const char *path);
int fs_create(const char *path);
int fs_delete(const char *path);
int fs_rename(const char *from, const char *to);
int fs_copy(const char *from, const char *to);

#endif /* NOVAFS_H */
