/* Host-side functional test for the rewritten NovaFS (fs.c).
 * Builds against the same fs.c / fs.h / kernel.h / novaos.h the kernel uses,
 * with kprintf() and ata_write() stubbed and g_boot pointing at an image
 * produced by mkfs.py.  Not part of the kernel build. */
#include "kernel.h"
#include "fs.h"

/* glibc entry points, declared by hand: novaos.h redefines size_t as 32-bit,
 * so pulling in <stdio.h> here would collide. */
extern int   open(const char *path, int flags, ...);
extern long  read(int fd, void *buf, unsigned long n);
extern long  write(int fd, const void *buf, unsigned long n);
extern int   close(int fd);
extern void *malloc(unsigned long n);
extern void  free(void *p);
extern int   printf(const char *fmt, ...);
extern int   strcmp(const char *a, const char *b);
extern long  lseek(int fd, long off, int whence);
extern void *mmap(void *addr, unsigned long len, int prot, int flags, int fd, long off);

/* ---------------------------------------------------------------- libc bits */
unsigned int strlen(const char *s)
{
    unsigned int n = 0;
    while (s[n]) n++;
    return n;
}

void *memset(void *dst, int c, unsigned int n)
{
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}

void *memcpy(void *dst, const void *src, unsigned int n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

int memcmp(const void *a, const void *b, unsigned int n)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    while (n--) { if (*x != *y) return (int)*x - (int)*y; x++; y++; }
    return 0;
}

/* ------------------------------------------------------------- kernel stubs */
struct boot_info *g_boot;
static struct boot_info boot;
static unsigned char *image;          /* the ramdisk copy at 0x40000000 */
static unsigned long   image_size;
static unsigned char *disk;           /* simulated whole-disk image    */
static unsigned long   disk_size;
static int             synced;

int kprintf(const char *fmt, ...)
{
    (void)fmt;                       /* keep the test output clean */
    return 0;
}

int ata_write(uint32_t lba, uint32_t sectors, const void *buf)
{
    unsigned long off = (unsigned long)lba * 512u;
    unsigned long bytes = (unsigned long)sectors * 512u;

    if (off + bytes > disk_size) return -1;
    memcpy(disk + off, buf, (unsigned int)bytes);
    synced = 1;
    return 0;
}

/* --------------------------------------------------------------- test utils */
static int failures;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        failures++;
    }
}

/* The kernel gets the image as a 32-bit physical address (0x00400000), so the
 * host test maps it below 4 GiB as well - otherwise the uint32_t round trip
 * through boot_info would truncate a 64-bit heap pointer. */
static unsigned long slurp(const char *path, unsigned char **out)
{
    int fd = open(path, 0);
    unsigned char *buf;
    long size, n;

    if (fd < 0) return 0;
    size = lseek(fd, 0, 2);
    if (size <= 0) { close(fd); return 0; }
    lseek(fd, 0, 0);

    buf = (unsigned char *)mmap((void *)0x40000000UL, (unsigned long)size,
                                1 | 2, 0x02 | 0x10 | 0x20, -1, 0);
    if (!buf) { close(fd); return 0; }
    n = read(fd, buf, (unsigned long)size);
    close(fd);
    if (n != size) return 0;
    *out = buf;
    return (unsigned long)size;
}

static void spit(const char *path, const unsigned char *buf, unsigned long n)
{
    int fd = open(path, 1 | 0100 | 01000, 0644);   /* O_WRONLY|O_CREAT|O_TRUNC */
    if (fd < 0) return;
    write(fd, buf, n);
    close(fd);
}

static int read_text(const char *path, char *dst, int max)
{
    fs_dirent_t one;
    int n = fs_file_size(path);
    int got;

    (void)one;
    if (n < 0) return -1;
    got = fs_read_file(path, dst, max - 1);
    if (got < 0) return -1;
    dst[got] = 0;
    return got;
}

int main(int argc, char **argv)
{
    char buf[4096];
    fs_dirent_t ents[64];
    int n, i, found_hello = 0, found_sub = 0;
    uint32_t free_before;

    if (argc < 2) {
        printf("usage: %s <novafs.img>\n", argv[0]);
        return 2;
    }

    image_size = slurp(argv[1], &image);
    if (!image_size) {
        printf("cannot read %s\n", argv[1]);
        return 2;
    }
    disk_size = 8u * 1024u * 1024u;
    disk = (unsigned char *)malloc(disk_size);
    if (!disk) return 2;
    memset(disk, 0, (unsigned int)disk_size);
    memcpy(disk + 1024u * 512u, image, (unsigned int)image_size);

    boot.magic = 0x41564F4Eu;
    boot.ramdisk_addr = (uint32_t)(uintptr_t)image;
    boot.ramdisk_size = (uint32_t)image_size;
    g_boot = &boot;

    printf("[fs_init]\n");
    check(fs_init() == 1, "mounts the mkfs.py image");
    check(fs_ok() == 1, "fs_ok() reports ready");
    check(fs_total_bytes() == 256u * 4096u, "total = 256 blocks * 4 KiB");

    printf("[root directory]\n");
    n = fs_list_dir("/", ents, 64);
    check(n >= 2, "lists root entries");
    for (i = 0; i < n; i++) {
        if (!strcmp(ents[i].name, "hello.txt")) {
            found_hello = 1;
            check(ents[i].type == FS_TYPE_FILE, "hello.txt is a file");
            check(ents[i].size == 12u, "hello.txt is 12 bytes");
        }
        if (!strcmp(ents[i].name, "sub")) {
            found_sub = 1;
            check(ents[i].type == FS_TYPE_DIR, "sub is a directory");
        }
    }
    check(found_hello, "hello.txt present");
    check(found_sub, "sub present");

    printf("[read]\n");
    check(read_text("/hello.txt", buf, sizeof(buf)) == 12, "read 12 bytes");
    check(!strcmp(buf, "hello novafs"), "content matches");
    check(read_text("/sub/inner.txt", buf, sizeof(buf)) == 7, "nested file readable");
    check(!strcmp(buf, "nested\n"), "nested content matches");
    check(fs_read_file("/nope.txt", buf, sizeof(buf)) == -1, "missing file -> -1");
    check(fs_file_size("/hello.txt") == 12, "fs_file_size");

    printf("[write / append / truncate]\n");
    free_before = fs_free_bytes();
    check(fs_write_file("/new.txt", "abcdef", 6) == 6, "create + write 6 bytes");
    check(fs_file_size("/new.txt") == 6, "size is 6");
    check(fs_append_file("/new.txt", "ghij", 4) == 4, "append 4 bytes");
    check(fs_file_size("/new.txt") == 10, "size is 10");
    check(read_text("/new.txt", buf, sizeof(buf)) == 10 && !strcmp(buf, "abcdefghij"),
          "append lands at the right offset");
    check(fs_write_file("/new.txt", "xy", 2) == 2, "truncate to 2 bytes");
    check(fs_file_size("/new.txt") == 2, "size is 2");
    check(read_text("/new.txt", buf, sizeof(buf)) == 2 && !strcmp(buf, "xy"), "truncated content");
    check(fs_free_bytes() < free_before, "free space dropped after writes");

    printf("[big file: 3 blocks]\n");
    {
        static char big[9000];
        for (i = 0; i < 9000; i++) big[i] = (char)('a' + (i % 26));
        check(fs_write_file("/big.bin", big, 9000) == 9000, "write 9000 bytes");
        {
    check(fs_file_size("/big.bin") == 9000, "size is 9000");
            static char back[9001];
            int got = fs_read_file("/big.bin", back, 9000);
            check(got == 9000 && !memcmp(back, big, 9000), "read back identical");
        }
    }

    printf("[directories]\n");
    check(fs_mkdir("/newdir") == 1, "mkdir /newdir");
    check(fs_is_dir("/newdir") == 1, "fs_is_dir");
    check(fs_mkdir("/newdir") == 0, "mkdir twice fails");
    check(fs_write_file("/newdir/a.txt", "abc", 3) == 3, "write inside new dir");
    check(fs_delete("/newdir") == 0, "cannot delete non-empty dir");
    check(fs_list_dir("/newdir", ents, 64) == 1, "ls inside new dir");
    check(fs_delete("/newdir/a.txt") == 1, "delete file");
    check(fs_delete("/newdir") == 1, "delete now-empty dir");
    check(!fs_exists("/newdir"), "dir is gone");

    printf("[rename / copy]\n");
    check(fs_rename("/new.txt", "/renamed.txt") == 1, "rename");
    check(!fs_exists("/new.txt") && fs_exists("/renamed.txt"), "rename took effect");
    check(fs_copy("/renamed.txt", "/copy.txt") == 1, "copy");
    check(fs_file_size("/copy.txt") == 2, "copy size");
    check(read_text("/copy.txt", buf, sizeof(buf)) == 2 && !strcmp(buf, "xy"), "copy content");

    printf("[sync]\n");
    check(fs_sync() == 0, "fs_sync writes the image back");
    check(synced, "ata_write was called");
    spit(argv[2] ? argv[2] : "/tmp/novafs-after.img", disk, disk_size);

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
