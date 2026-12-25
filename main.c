/* =====================================================================
 *  NovaOS -- kernel entry point (kmain)
 *
 *  Boot sequence
 *    console / serial     -> early diagnostics
 *    heap, IDT, PIC, PIT  -> interrupts and time
 *    RTC, PCI, ATA        -> hardware discovery
 *    framebuffer          -> VBE mode handed over by stage2
 *    NovaFS               -> the file system image loaded by stage2
 *    keyboard, mouse      -> input
 *    RTL8139 + TCP/IP     -> networking (DHCP)
 *    GUI + window manager -> the Plasma style desktop
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "apps.h"
#include "fs.h"
#include "net.h"
#include "html.h"
#include "script.h"

/* ---- boot splash (painted on the framebuffer before the GUI) -------- */
static void splash_begin(void);
static void splash_step(const char *text, int pct);


struct boot_info *g_boot = (struct boot_info *)0x6000;

/* stage2 leaves the boot info block at 0x6000 (identity mapped) */
static void banner(void)
{
    kprintf("\n");
    kprintf(" _   _                        ___    ____ \n");
    kprintf("| \\ | |  ___           __ _  / _ \\  / ___|\n");
    kprintf("|  \\| | / _ \\ __   __ / _` || | | | \\___ \\\n");
    kprintf("| |\\  || (_) |\\ \\ / /| (_| || |_| | ___) |\n");
    kprintf("|_| \\_| \\___/  \\ V /  \\__,_| \\___/ |____/ \n");
    kprintf("\n");
    kprintf(" NovaOS 1.0 \"Breeze\"  --  i686, 32-bit, BIOS/MBR\n");
    kprintf(" Copyright (c) 2026 NovaOS contributors\n\n");
}

static void dump_boot_info(void)
{
    if (!g_boot || g_boot->magic != 0x41564F4Eu) {     /* 'NOVA' */
        kprintf("boot: no boot info block, using defaults\n");
        return;
    }
    kprintf("boot: framebuffer %ux%ux%u at 0x%08x pitch %u\n",
            g_boot->fb_width, g_boot->fb_height, g_boot->fb_bpp,
            g_boot->fb_addr, g_boot->fb_pitch);
    kprintf("boot: memory %u KiB low, %u KiB high (%u regions)\n",
            g_boot->mem_low_kb, g_boot->mem_high_kb, g_boot->e820_count);
    kprintf("boot: ramdisk at 0x%08x, %u bytes\n",
            g_boot->ramdisk_addr, g_boot->ramdisk_size);
    kprintf("boot: kernel %u sectors, drive 0x%02x\n",
            g_boot->kernel_sectors, g_boot->boot_drive);
}

void kmain(void)
{
    serial_init();
    banner();
    dump_boot_info();

    /* ---- memory ---- */
    uint32_t mem_kb = (g_boot && g_boot->mem_high_kb) ? g_boot->mem_high_kb : 32768;
    if (mem_kb < 8192) mem_kb = 8192;
    heap_init(mem_kb);
    kprintf("mm : heap initialised (%u KiB detected)\n", mem_kb);

    /* ---- cpu state ---- */
    idt_init();
    pic_init();
    timer_init();
    /* Interrupts must be on from here on.  timer_ticks() -- and hence
       uptime_ms() -- only advances on the PIT interrupt, and the DHCP
       handshake below waits on it; with interrupts off it never would. */
    irq_enable();
    kprintf("cpu: idt, pic and timer (%d Hz) ready\n", (int)HZ);

    /* ---- prove the interrupt path works before relying on it ----------
     * If the timer tick never advances then nothing polled later (DHCP,
     * mouse, keyboard) can ever make progress, so say so loudly. */
    {
        uint32_t efl;
        __asm__ volatile("pushf; pop %0" : "=r"(efl));
        kprintf("cpu: EFLAGS=0x%08x IF=%u\n", efl, (efl >> 9) & 1);

        uint32_t t0 = timer_ticks();
        for (volatile uint32_t i = 0; i < 5000000u; i++) { }
        uint32_t dt = timer_ticks() - t0;
        if (dt == 0)
            kprintf("!! WARN: no timer interrupt arrived\n");
        else
            kprintf("cpu: interrupt path verified (%u ticks)\n", dt);
    }

    rtc_init();
    {
        struct rtc_time t;
        rtc_now(&t);
        kprintf("rtc: %04d-%02d-%02d %02d:%02d:%02d\n",
                t.year, t.mon, t.day, t.hour, t.min, t.sec);
    }

    /* ---- graphics ---- */
    if (!fb_init()) {
        kprintf("fb : no framebuffer, continuing in text mode\n");
    } else {
        kprintf("fb : %ux%ux%u linear framebuffer at 0x%08x\n",
                g_fb.width, g_fb.height, g_fb.bpp, g_fb.phys);
    }

    /* The splash needs a working framebuffer, so it can only start
     * once fb_init() above has succeeded. */
    splash_begin();

    con_init();

    /* ---- input ---- */
    kbd_init();
    mouse_init();
    {
        uint8_t m = inb(0x21), sl = inb(0xA1);
        /* bit0 timer, bit1 keyboard, bit2 slave cascade must all be clear */
        kprintf("in : PIC mask master=0x%02x slave=0x%02x%s\n", m, sl,
                (m & 0x07) ? "  <-- IRQ0/1/2 STILL MASKED" : "  (ok)");
        kprintf("in : 8042 command byte = 0x%02x\n", kbd_ctrl_command_byte());
    }
    splash_step("正在初始化输入设备", 15);

    splash_step("正在检测存储设备", 30);

    /* ---- buses and storage ---- */
    if (ata_init()) {
        char model[64];
        ata_identify(model, sizeof(model));
        kprintf("ata: %s (%u MiB)\n", model, ata_total_sectors() / 2048u);
    } else {
        kprintf("ata: no disk found, NovaFS will stay in RAM only\n");
    }

    splash_step("正在挂载文件系统", 55);

    /* ---- file system ---- */
    if (fs_init()) {
        kprintf("fs : NovaFS mounted, %u KiB free\n", fs_free_bytes() / 1024u);
    } else {
        kprintf("fs : mounting failed\n");
    }

    splash_step("正在初始化网络", 75);

    /* ---- networking (before the GUI so the tray shows a real state) ---- */
    if (net_init())
        kprintf("net: link up, address %s\n", net_ip_string());

    /* ---- desktop ---- */
    splash_step("正在启动桌面", 95);

    if (g_fb.present) {
        kprintf("gui: starting the Plasma style desktop\n");
        apps_register_all();
        /* .napp packages live in the file system, so they can only be
         * discovered once NovaFS is mounted. */
        napps_init();
        kprintf("app: %d package(s) installed from /Applications\n",
                napps_count());
        ttl_init();
        gui_init();
        apps_launch_default();
        kprintf("gui: running\n");

        gui_run();

        /* gui_quit() returned: say goodbye */
        shutdown_message("session ended, shutting down");
        fs_sync();
        shutdown();
    }

    /* no framebuffer: fall back to a diagnostic console loop */
    kprintf("\nNo graphical console available - halting.\n");
    for (;;) __asm__ volatile("hlt");
}

/* ====================================================================
 *                            boot splash
 * --------------------------------------------------------------------
 *  Painted straight onto the framebuffer, before the window manager
 *  exists, so the machine is not sitting on a blank screen while the
 *  slow parts run (disk detection, mounting, DHCP).
 * ==================================================================== */
static int  splash_on  = 0;

static void splash_centre(int cx, int y, const char *txt,
                          uint32_t color, int bold, int scale)
{
    int w = gfx_text_width(txt, bold) * scale;
    gfx_text_s(cx - w / 2, y, txt, color, bold, scale);
}

static void splash_begin(void)
{
    if (!g_fb.present) return;
    int W = (int)g_fb.width, H = (int)g_fb.height;
    int cx = W / 2;

    gui_clip_set(0, 0, W, H);
    gfx_vgrad(0, 0, W, H, 0xFF1D2226, 0xFF0B0E10);

    splash_centre(cx, H / 2 - 120, "NovaOS", 0xFFEFF0F1, 1, 5);
    splash_centre(cx, H / 2 - 52,  "1.0  Breeze", 0xFF3DAEE9, 0, 2);
    gfx_fill(cx - 60, H / 2 - 20, 120, 2, 0xFF3DAEE9);

    /* progress bar, drawn empty to begin with */
    gfx_fill(cx - 180, H / 2 + 24, 360, 8, 0xFF23272B);
    gfx_rect(cx - 180, H / 2 + 24, 360, 8, 0xFF3A4046);

    /* solid strip so the status line can be cleared and rewritten */
    gfx_fill(cx - 240, H / 2 + 48, 480, 22, 0xFF15181B);

    gfx_text(12, H - 24, "NovaOS 1.0", 0xFF7F8C8D, 0);
    gfx_text(W - 12 - gfx_text_width("从引导程序开始，全部从零编写", 0),
             H - 24, "从引导程序开始，全部从零编写", 0xFF7F8C8D, 0);

    splash_on = 1;
    splash_step("正在启动", 5);
}

static void splash_step(const char *text, int pct)
{
    if (!splash_on || !g_fb.present) return;

    int W = (int)g_fb.width, H = (int)g_fb.height;
    int cx = W / 2;

    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;

    gui_clip_set(0, 0, W, H);

    gfx_fill(cx - 180, H / 2 + 24, 360, 8, 0xFF23272B);
    if (pct > 0)
        gfx_fill(cx - 180, H / 2 + 24, 360 * pct / 100, 8, 0xFF3DAEE9);
    gfx_rect(cx - 180, H / 2 + 24, 360, 8, 0xFF3A4046);

    gfx_fill(cx - 240, H / 2 + 48, 480, 22, 0xFF15181B);
    splash_centre(cx, H / 2 + 53, text, 0xFFB0BEC5, 0, 1);
}
