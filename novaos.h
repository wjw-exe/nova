/* =====================================================================
 *  NovaOS -- core types, boot information, hardware and library API
 * ===================================================================== */
#ifndef NOVAOS_H
#define NOVAOS_H

/* ---------------------------------------------------------------- types */
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
typedef signed char        int8_t;
typedef signed short       int16_t;
typedef signed int         int32_t;
typedef signed long long   int64_t;
typedef unsigned int       size_t;
typedef unsigned int       uintptr_t;
typedef int                intptr_t;
typedef signed char        int8_t;
typedef signed short       int16_t;
typedef signed int         int32_t;
typedef signed long long   int64_t;
typedef signed int         ssize_t;

#define NULL ((void *)0)

#define UNUSED(x) (void)(x)

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define PACKED __attribute__((packed))

#define KERNEL_BASE   0x00100000
#define HEAP_START    0x01000000
#define HEAP_MAX      (64u * 1024u * 1024u)

/* ------------------------------------------------------------ boot info */
/* Handed over by stage2 at physical address 0x7000 */
struct boot_info {
    uint32_t magic;          /* 'NOVA'                                   */
    uint32_t fb_addr;        /* linear framebuffer physical address      */
    uint32_t fb_pitch;       /* bytes per scanline                       */
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_bpp;
    uint32_t mem_low_kb;     /* conventional memory                      */
    uint32_t mem_high_kb;    /* usable memory above 1 MiB                */
    uint32_t ramdisk_addr;   /* NovaFS image in RAM                      */
    uint32_t ramdisk_size;
    uint32_t e820_count;
    uint32_t e820_ptr;
    uint32_t boot_drive;
    uint32_t kernel_sectors;
};

struct e820_entry {
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t acpi;
} PACKED;

extern struct boot_info *g_boot;

/* -------------------------------------------------------------- library */
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strcpy(char *dst, const char *src);
char  *strncpy(char *dst, const char *src, size_t n);
char  *strcat(char *dst, const char *src);
char  *strncat(char *dst, const char *src, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strstr(const char *hay, const char *needle);
int    atoi(const char *s);
void  *memset(void *dst, int c, size_t n);
void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
void  *memchr(const void *s, int c, size_t n);

int    strcasecmp(const char *a, const char *b);
char  *strtok_r_simple(char *str, const char *delim, char **saveptr);

double atof_simple(const char *s);
void   fmt_double(double v, char *buf, int max);
double sin_rad(double x);
double cos_rad(double x);
double sqrt_val(double x);

int    vsnprintf(char *buf, size_t size, const char *fmt, __builtin_va_list ap);
int    snprintf(char *buf, size_t size, const char *fmt, ...);
int    kprintf(const char *fmt, ...);
void   kputs(const char *s);
void   panic(const char *msg);

void  *kmalloc(size_t size);
void  *kcalloc(size_t n, size_t size);
void  *krealloc(void *p, size_t size);
void   kfree(void *p);
size_t heap_used(void);
size_t heap_total(void);

unsigned int rand_seed_get(void);
void   srand(unsigned int seed);
int    rand(void);

char   toupper(char c);
char   tolower(char c);
int    isspace(int c);
int    isdigit(int c);
int    isalpha(int c);
int    isalnum(int c);

void   itoa_s(int value, char *buf, int base);
void   uitoa_s(unsigned int value, char *buf, int base);

/* ---------------------------------------------------------------- ports */
static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline void outw(uint16_t port, uint16_t val)
{
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}
static inline void outl(uint16_t port, uint32_t val)
{
    __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint8_t inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline uint16_t inw(uint16_t port)
{
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline uint32_t inl(uint16_t port)
{
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void io_wait(void)
{
    __asm__ volatile("outb %%al, $0x80" : : "a"(0));
}
static inline void cpu_halt(void)   { __asm__ volatile("hlt"); }
static inline void cpu_pause(void)  { __asm__ volatile("pause"); }
static inline void irq_disable(void){ __asm__ volatile("cli"); }
static inline void irq_enable(void) { __asm__ volatile("sti"); }

/* ------------------------------------------------------------- interrupts */
void idt_init(void);
void pic_init(void);
void pic_eoi(uint8_t irq);
void pic_mask(uint8_t irq);
void pic_unmask(uint8_t irq);

/* ---------------------------------------------------------------- timing */
#define HZ 100
void     timer_init(void);
uint32_t timer_ticks(void);
uint64_t uptime_ms(void);
void     msleep(uint32_t ms);

/* --------------------------------------------------------------- console */
/* Text console (VGA 0xB8000) -- used when no framebuffer is available, and
 * as the kernel log target. */
#define CON_W 80
#define CON_H 25
void con_init(void);
void con_clear(void);
void con_putc(char c);
void con_write(const char *s);
void con_set_color(uint8_t fg, uint8_t bg);

/* --------------------------------------------------------------- serial */
void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s);

/* TTL serial console */
int  serial_rx_ready(void);
int  serial_getc(void);
void ttl_init(void);
void ttl_poll(void);

/* Pointer debug hooks (driven from the TTL console) */
void gui_debug_set_mouse(int x, int y);

/* full screen command line mode (F1) */
void console_mode(void);
int  gui_dirty_count(void);
void gui_debug_click(int button, int x, int y);
void gui_debug_press(int button, int x, int y);
void gui_debug_release(int button, int x, int y);
uint32_t gui_blit_pixels(void);
uint32_t gui_blit_calls(void);
void gui_blit_reset(void);

/* -------------------------------------------------------------- keyboard */
#define KEY_NONE      0
#define KEY_UP        0x100
#define KEY_DOWN      0x101
#define KEY_LEFT      0x102
#define KEY_RIGHT     0x103
#define KEY_HOME      0x104
#define KEY_END       0x105
#define KEY_PGUP      0x106
#define KEY_PGDN      0x107
#define KEY_INSERT    0x108
#define KEY_DELETE    0x109
#define KEY_ESC       0x11B
#define KEY_BACKSPACE 0x1080
#define KEY_TAB       0x1090
#define KEY_ENTER     0x110A
#define KEY_F1        0x1200
#define KEY_F2        0x1201
#define KEY_F3        0x1202
#define KEY_F4        0x1203
#define KEY_F5        0x1204
#define KEY_F6        0x1205
#define KEY_F7        0x1206
#define KEY_F8        0x1207
#define KEY_F9        0x1208
#define KEY_F10       0x1209
#define KEY_F11       0x120A
#define KEY_F12       0x120B
#define KEY_LCTRL     0x1300
#define KEY_LSHIFT    0x1301
#define KEY_RSHIFT    0x1302
#define KEY_LALT      0x1303
#define KEY_CAPS      0x1304
#define KEY_SUPER     0x1305

#define MOD_SHIFT 0x01
#define MOD_CTRL  0x02
#define MOD_ALT   0x04

void     kbd_init(void);
int      kbd_getkey(void);          /* -1 when empty; key code            */
int      kbd_inject(const char *text);  /* for the TTL console 'type'    */
void     kbd_inject_key(int key);       /* raw code, for special keys    */
int      kbd_getchar(void);         /* -1 when empty; printable ASCII     */
int      kbd_mods(void);
uint32_t kbd_shift_state(void);

/* ----------------------------------------------------------------- mouse */
typedef struct {
    int x, y;
    int buttons;                     /* bit0 left, bit1 right, bit2 middle */
    int wheel;                       /* accumulated wheel delta            */
    int present;
} mouse_state_t;

void mouse_init(void);
mouse_state_t mouse_get(void);
int  mouse_available(void);
void     input_poll(void);
void     input_service_from_irq(void);
void     input_counters(uint32_t *via_irq, uint32_t *via_poll, uint8_t *last_sc);
extern uint32_t irq_counts[16];
uint8_t   kbd_ctrl_command_byte(void);
void      input_dump(void);
void      input_trace_dump(void);

/* ------------------------------------------------------------------- PCI */
uint32_t pci_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off);
void     pci_write(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off, uint32_t val);
int      pci_find(uint16_t vendor, uint16_t device, uint8_t *bus, uint8_t *slot, uint8_t *func);

/* ------------------------------------------------------------------- ATA */
int  ata_init(void);
int  ata_present(void);
int  ata_read(uint32_t lba, uint32_t sectors, void *buf);
int  ata_write(uint32_t lba, uint32_t sectors, const void *buf);
void ata_identify(char *model, int max);
uint32_t ata_total_sectors(void);

/* ------------------------------------------------------------ framebuffer */
typedef struct {
    uint32_t *addr;                 /* virtual address                     */
    uint32_t  phys;
    uint32_t  pitch;                /* bytes per line                       */
    uint32_t  width, height, bpp;
    uint32_t  size;
    int       present;
} fb_t;

extern fb_t g_fb;

/* Breeze-ish palette */
#define C_BLACK        0xFF000000
#define C_WHITE        0xFFFFFFFF
#define C_TEXT         0xFFEFF0F1
#define C_TEXT_DIM     0xFF9AA0A6
#define C_WINDOW       0xFF31363B
#define C_WINDOW_ALT   0xFF232629
#define C_PANEL        0xFF1B1E20
#define C_PANEL_HI     0xFF2A2E32
#define C_ACCENT       0xFF3DAEE9
#define C_ACCENT_DARK  0xFF2A8EC7
#define C_ACCENT_DIM   0xFF1D6A9B
#define C_SEL          0xFF3DAEE9
#define C_BORDER       0xFF15181A
#define C_BORDER_LIGHT 0xFF4D5459
#define C_BUTTON       0xFF3B4045
#define C_BUTTON_HI    0xFF4A5055
#define C_FIELD        0xFF1B1E20
#define C_FIELD_TEXT   0xFFF0F0F0
#define C_GREEN        0xFF27AE60
#define C_RED          0xFFDA4453
#define C_ORANGE       0xFFF67400
#define C_YELLOW       0xFFFDBC4B
#define C_VIOLET       0xFF9B59B6
#define C_LINK         0xFF2980B9
#define C_DESKTOP      0xFF1D3A5C

#define RGB(r,g,b)     (0xFF000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

int  fb_init(void);
void fb_putpixel(int x, int y, uint32_t color);
uint32_t fb_getpixel(int x, int y);
void fb_clear(uint32_t color);
void fb_fill_rect(int x, int y, int w, int h, uint32_t color);
void fb_rect(int x, int y, int w, int h, uint32_t color);
void fb_line(int x0, int y0, int x1, int y1, uint32_t color);
void fb_circle(int cx, int cy, int r, uint32_t color);
void fb_circle_fill(int cx, int cy, int r, uint32_t color);
void fb_vgradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void fb_blit(int x, int y, int w, int h, const uint32_t *src);
void fb_fill_rect_alpha(int x, int y, int w, int h, uint32_t color, uint8_t alpha);
uint32_t fb_blend(uint32_t dst, uint32_t src, uint8_t alpha);

/* text rendering on the framebuffer */
extern const uint8_t font_regular[256][16];
extern const uint8_t font_bold[256][16];
#define FONT_W 8
#define FONT_H 16

int  fb_text_width(const char *s, int scale);
void fb_draw_char(int x, int y, char c, uint32_t color, int scale, int bold);
void fb_draw_text(int x, int y, const char *s, uint32_t color, int scale, int bold);
void fb_draw_text_clipped(int x, int y, const char *s, uint32_t color, int scale, int bold,
                          int clip_x, int clip_y, int clip_w, int clip_h);

/* --------------------------------------------------------------- bitmaps */
typedef struct {
    int width, height;
    uint32_t *pixels;               /* 0xAARRGGBB rows                     */
} bmp_image_t;

bmp_image_t *bmp_load(const char *path);
bmp_image_t *bmp_from_memory(const void *data, int size);
void bmp_free(bmp_image_t *img);
void bmp_draw(int x, int y, bmp_image_t *img);
void bmp_draw_scaled(int x, int y, int w, int h, bmp_image_t *img);

/* ------------------------------------------------------------------ RTC */
struct rtc_time {
    int sec, min, hour;
    int day, mon, year;          /* year is full, e.g. 2026                */
    int wday;                    /* 0 = Sunday                             */
};

void rtc_init(void);
void rtc_now(struct rtc_time *t);
const char *rtc_month_name(int m);
const char *rtc_wday_name(int d);
const char *rtc_wday_short(int d);

/* ------------------------------------------------------------- shutdown */
void reboot(void);
void shutdown(void);
void shutdown_message(const char *msg);

#endif /* NOVAOS_H */
