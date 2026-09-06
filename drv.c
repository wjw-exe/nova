/* ============================================================
 *  NovaOS -- device drivers
 *    ATA PIO disk, PS/2 keyboard + mouse, 16550 serial, RTC, PCI
 * ============================================================ */
#include "kernel.h"

/* ============================================================ */
/*  16550 serial (COM1) -- early / debug console                */
/* ============================================================ */
#define COM1 0x3F8

void serial_init(void) {
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);        /* 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);        /* 8N1 */
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

void serial_putc(char c) {
    while ((inb(COM1 + 5) & 0x20) == 0) ;
    outb(COM1, (u8)c);
}

/* ============================================================ */
/*  ATA PIO                                                     */
/* ============================================================ */
#define ATA_IO    0x1F0
#define ATA_CTRL  0x3F6

static int ata_present = 0;
static int ata_is_atapi = 0;

static int ata_wait_not_busy(void) {
    for (u32 i = 0; i < 1000000; i++) {
        u8 s = inb(ATA_IO + 7);
        if (!(s & 0x80)) return 0;
    }
    return -1;
}
static int ata_wait_drq(void) {
    for (u32 i = 0; i < 1000000; i++) {
        u8 s = inb(ATA_IO + 7);
        if (s & 0x01) return -1;          /* error */
        if (s & 0x08) return 0;           /* DRQ ready */
    }
    return -1;
}

static void ata_select_lba(u32 lba, u32 count, u32 cmd) {
    ata_wait_not_busy();
    outb(ATA_IO + 6, (u8)(0xE0 | ((lba >> 24) & 0x0F)));
    outb(ATA_IO + 2, (u8)count);
    outb(ATA_IO + 3, (u8)(lba & 0xFF));
    outb(ATA_IO + 4, (u8)((lba >> 8) & 0xFF));
    outb(ATA_IO + 5, (u8)((lba >> 16) & 0xFF));
    outb(ATA_IO + 7, (u8)cmd);
}

static void ata_insw(u16 port, void *dst, u32 dwords) {
    __asm__ volatile("cld; rep insl"
                     : "+D"(dst), "+c"(dwords)
                     : "d"(port)
                     : "memory");
}
static void ata_outsw(u16 port, const void *src, u32 dwords) {
    __asm__ volatile("cld; rep outsl"
                     : "+S"(src), "+c"(dwords)
                     : "d"(port)
                     : "memory");
}

int ata_read_sectors(u32 lba, u32 count, void *buf) {
    if (!ata_present) return -1;
    if (!count) return 0;
    ata_select_lba(lba, count, 0x20);
    u32 *d = (u32 *)buf;
    for (u32 i = 0; i < count; i++) {
        if (ata_wait_drq() != 0) return -1;
        ata_insw(ATA_IO, d, 128);
        d += 128;
        io_delay();
    }
    return 0;
}

int ata_write_sectors(u32 lba, u32 count, const void *buf) {
    if (!ata_present) return -1;
    if (!count) return 0;
    ata_select_lba(lba, count, 0x30);
    const u32 *s = (const u32 *)buf;
    for (u32 i = 0; i < count; i++) {
        if (ata_wait_drq() != 0) return -1;
        ata_outsw(ATA_IO, s, 128);
        s += 128;
        io_delay();
    }
    /* flush cache */
    ata_wait_not_busy();
    outb(ATA_IO + 7, 0xE7);
    ata_wait_not_busy();
    return 0;
}

void ata_init(void) {
    /* probe: write to the drive select register and read status back */
    outb(ATA_IO + 6, 0xA0);
    io_delay(); io_delay(); io_delay(); io_delay();
    u8 st = inb(ATA_IO + 7);
    if (st == 0xFF || st == 0x00) {
        kprintf("  ata     : no drive on primary master\n");
        ata_present = 0;
        return;
    }
    ata_wait_not_busy();
    outb(ATA_IO + 6, 0xA0);
    io_delay();
    u8 lba_mid = inb(ATA_IO + 4);
    u8 lba_hi  = inb(ATA_IO + 5);
    if (lba_mid == 0x14 && lba_hi == 0xEB) {
        ata_is_atapi = 1;
        kprintf("  ata     : ATAPI device (not supported)\n");
        ata_present = 0;
        return;
    }
    outb(ATA_IO + 7, 0xEC);            /* IDENTIFY */
    if (inb(ATA_IO + 7) == 0) {
        ata_present = 0;
        kprintf("  ata     : no ATA device\n");
        return;
    }
    ata_wait_drq();
    u16 id[256];
    for (u32 i = 0; i < 256; i++) id[i] = inw(ATA_IO);
    ata_present = 1;
    (void)ata_is_atapi;
    kprintf("  ata     : primary master ready (LBA28)\n");
}

/* ============================================================ */
/*  PS/2 keyboard                                               */
/* ============================================================ */
#define KBD_PORT 0x60

static const char keymap[128] = {
    0,  27, '1','2','3','4','5','6','7','8','9','0','-','=', '\b', '\t',
    'q','w','e','r','t','y','u','i','o','p','[',']', '\n',
    0,                                  /* 0x1D ctrl */
    'a','s','d','f','g','h','j','k','l',';','\'','`',
    0,                                  /* 0x2A lshift */
    '\\','z','x','c','v','b','n','m',',','.','/',
    0,                                  /* 0x36 rshift */
    '*',
    0,                                  /* 0x38 alt */
    ' ',
    0,                                  /* 0x3A caps */
    0,0,0,0,0,0,0,0,0,0,                /* 0x3B..0x44 F1..F10 */
    0,0,                                /* numlock, scrolllock */
    '7','8','9','-','4','5','6','+','1','2','3','0','.',
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

static const char keymap_shift[128] = {
    0,  27, '!','@','#','$','%','^','&','*','(',')','_','+', '\b', '\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}', '\n',
    0,
    'A','S','D','F','G','H','J','K','L',':','"','~',
    0,
    '|','Z','X','C','V','B','N','M','<','>','?',
    0,
    '*',
    0,
    ' ',
    0,
    0,0,0,0,0,0,0,0,0,0,
    0,0,
    '7','8','9','-','4','5','6','+','1','2','3','0','.',
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

static u32 kbd_mods;        /* bit0 shift, bit1 ctrl, bit2 alt */
static u32 kbd_extended;

/* push an event into the shared hardware queue */
void shm_push_hw_event(u32 type, i32 a, i32 b, i32 c);

void kbd_irq(void) {
    u8 sc = inb(KBD_PORT);
    if (sc == 0xE0) { kbd_extended = 1; return; }

    int release = (sc & 0x80) != 0;
    u8 code = sc & 0x7F;
    kbd_extended = 0;

    switch (code) {
    case 0x2A: case 0x36:
        if (release) kbd_mods &= ~1u; else kbd_mods |= 1u;
        return;
    case 0x1D:
        if (release) kbd_mods &= ~2u; else kbd_mods |= 2u;
        return;
    case 0x38:
        if (release) kbd_mods &= ~4u; else kbd_mods |= 4u;
        return;
    default:
        break;
    }
    if (release) return;

    char ch = (kbd_mods & 1) ? keymap_shift[code] : keymap[code];
    if (!ch) {
        /* function keys / arrows still get reported as raw codes */
        ch = 0;
    }
    /* key event: a = ascii (0 if none), b = scancode, c = modifiers */
    shm_push_hw_event(1, (i32)(u8)ch, (i32)code, (i32)kbd_mods);
}

void kbd_init(void) {
    kbd_mods = 0;
    kbd_extended = 0;
    /* flush the controller output buffer */
    for (u32 i = 0; i < 64; i++) {
        if (!(inb(0x64) & 0x01)) break;
        inb(KBD_PORT);
    }
    irq_unmask(1);
    kprintf("  kbd     : ok\n");
}

/* ============================================================ */
/*  PS/2 mouse                                                  */
/* ============================================================ */
static u8  mouse_cycle;
static u8  mouse_bytes[4];
static int mouse_present;

static void mouse_write(u8 val) {
    outb(0x64, 0xD4);
    outb(0x60, val);
    /* wait for ACK */
    for (u32 i = 0; i < 100000; i++)
        if ((inb(0x64) & 0x01)) break;
    inb(0x60);
}

void mouse_irq(void) {
    u8 data = inb(0x60);
    switch (mouse_cycle) {
    case 0:
        mouse_bytes[0] = data;
        if (data & 0x08) mouse_cycle = 1;
        break;
    case 1:
        mouse_bytes[1] = data;
        mouse_cycle = 2;
        break;
    case 2:
        mouse_bytes[2] = data;
        mouse_cycle = 0;
        if (!g_shm) return;
        u8 flags = mouse_bytes[0];
        i32 dx = (i32)mouse_bytes[1];
        i32 dy = (i32)mouse_bytes[2];
        if (flags & 0x10) dx -= 256;
        if (flags & 0x20) dy -= 256;
        dy = -dy;                       /* screen Y grows downward */
        i32 nx = (i32)g_shm->mouse_x + dx;
        i32 ny = (i32)g_shm->mouse_y + dy;
        if (nx < 0) nx = 0;
        if (ny < 0) ny = 0;
        if (nx > (i32)g_shm->fb_w - 1) nx = (i32)g_shm->fb_w - 1;
        if (ny > (i32)g_shm->fb_h - 1) ny = (i32)g_shm->fb_h - 1;
        g_shm->mouse_x = (u32)nx;
        g_shm->mouse_y = (u32)ny;

        u32 prev = g_shm->mouse_buttons;
        u32 now = (flags & 0x01) ? 1 : 0;
        if (flags & 0x02) now |= 2;
        if (flags & 0x04) now |= 4;
        g_shm->mouse_buttons = now;

        shm_push_hw_event(2, nx, ny, (i32)now);
        for (u32 b = 0; b < 3; b++) {
            u32 m = 1u << b;
            if ((now & m) && !(prev & m))
                shm_push_hw_event(3, nx, ny, (i32)b);
            if (!(now & m) && (prev & m))
                shm_push_hw_event(4, nx, ny, (i32)b);
        }
        break;
    default:
        mouse_cycle = 0;
        break;
    }
}

void mouse_init(void) {
    mouse_cycle = 0;
    mouse_present = 0;

    outb(0x64, 0xA8);                    /* enable auxiliary device */
    outb(0x64, 0x20);
    u8 status = inb(0x60);
    status |= 0x02;                      /* enable IRQ12 */
    status &= (u8)~0x20;
    outb(0x64, 0x60);
    outb(0x60, status);

    mouse_write(0xF6);                   /* set defaults */
    mouse_write(0xF4);                   /* enable data reporting */
    mouse_present = 1;
    irq_unmask(12);
    kprintf("  mouse   : ok\n");
}

/* ============================================================ */
/*  RTC / CMOS                                                  */
/* ============================================================ */
static u8 cmos_read(u8 reg) {
    outb(0x70, (u8)(reg | 0x80));
    io_delay();
    return inb(0x71);
}
static u8 bcd2bin(u8 v) { return (u8)(((v & 0xF0) >> 1) + ((v & 0xF0) >> 3) + (v & 0xF)); }

u64 rtc_time(void) {
    /* returns a Unix-ish timestamp (UTC) */
    u8 sec = bcd2bin(cmos_read(0x00));
    u8 min = bcd2bin(cmos_read(0x02));
    u8 hour = bcd2bin(cmos_read(0x04));
    u8 day = bcd2bin(cmos_read(0x07));
    u8 mon = bcd2bin(cmos_read(0x08));
    u16 year = (u16)bcd2bin(cmos_read(0x09)) + 2000;

    u32 days = 0;
    static const u16 mdays[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    for (u16 y = 1970; y < year; y++)
        days += ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 366 : 365;
    for (u8 m = 1; m < mon; m++) days += mdays[m - 1];
    days += day - 1;
    return (u64)days * 86400 + (u64)hour * 3600 + (u64)min * 60 + sec;
}

/* ============================================================ */
/*  PCI                                                         */
/* ============================================================ */
u32 pci_read(u32 bus, u32 dev, u32 func, u32 off) {
    u32 addr = 0x80000000u | (bus << 16) | (dev << 11) | (func << 8) | (off & 0xFC);
    outl(0xCF8, addr);
    return inl(0xCFC);
}
void pci_write(u32 bus, u32 dev, u32 func, u32 off, u32 val) {
    u32 addr = 0x80000000u | (bus << 16) | (dev << 11) | (func << 8) | (off & 0xFC);
    outl(0xCF8, addr);
    outl(0xCFC, val);
}

u32 pci_find(u16 vendor, u16 device) {
    for (u32 bus = 0; bus < 8; bus++) {
        for (u32 dev = 0; dev < 32; dev++) {
            u32 v = pci_read(bus, dev, 0, 0);
            if (v == 0xFFFFFFFFu) continue;
            if ((v & 0xFFFF) != vendor) continue;
            u32 d = pci_read(bus, dev, 0, 8);
            if (((d >> 16) & 0xFFFF) != device) continue;
            return (bus << 16) | (dev << 8) | 0;
        }
    }
    return 0xFFFFFFFFu;
}
