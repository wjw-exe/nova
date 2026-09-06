/* =====================================================================
 *  NovaOS -- text console (VGA), serial port, kernel log
 * ===================================================================== */
#include <novaos.h>

#define COM1 0x3F8

/* ------------------------------------------------------------- serial */
void serial_init(void)
{
    outb(COM1 + 1, 0x00);   /* no interrupts                            */
    outb(COM1 + 3, 0x80);   /* DLAB on                                  */
    outb(COM1 + 0, 0x01);   /* 115200 baud                              */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);   /* 8N1                                      */
    outb(COM1 + 2, 0xC7);   /* FIFO                                     */
    outb(COM1 + 4, 0x0B);
}

void serial_putc(char c)
{
    while (!(inb(COM1 + 5) & 0x20)) io_wait();
    outb(COM1, (uint8_t)c);
}

void serial_write(const char *s)
{
    while (*s) {
        if (*s == '\n') serial_putc('\r');
        serial_putc(*s++);
    }
}

/* Input side, for the TTL console.  Polled rather than interrupt driven:
 * the console is serviced from the GUI loop and must never block. */
int serial_rx_ready(void)
{
    return inb(COM1 + 5) & 0x01;
}

int serial_getc(void)
{
    if (!serial_rx_ready()) return -1;
    return (int)inb(COM1);
}

/* -------------------------------------------------------------- console */
static uint16_t *con_buf = (uint16_t *)0xB8000;
static int con_x = 0, con_y = 0;
static uint8_t con_color = 0x07;

void con_set_color(uint8_t fg, uint8_t bg)
{
    con_color = (uint8_t)((bg << 4) | (fg & 0x0F));
}

void con_clear(void)
{
    for (int i = 0; i < CON_W * CON_H; i++)
        con_buf[i] = (uint16_t)(((uint16_t)con_color << 8) | ' ');
    con_x = 0;
    con_y = 0;
}

void con_init(void)
{
    con_color = 0x07;
    con_clear();
}

static void con_scroll(void)
{
    for (int y = 0; y < CON_H - 1; y++)
        for (int x = 0; x < CON_W; x++)
            con_buf[y * CON_W + x] = con_buf[(y + 1) * CON_W + x];
    for (int x = 0; x < CON_W; x++)
        con_buf[(CON_H - 1) * CON_W + x] = (uint16_t)(((uint16_t)con_color << 8) | ' ');
}

static void con_set_cursor(void)
{
    uint16_t pos = (uint16_t)(con_y * CON_W + con_x);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)((pos >> 8) & 0xFF));
}

void con_putc(char c)
{
    if (c == '\n') {
        con_x = 0;
        con_y++;
    } else if (c == '\r') {
        con_x = 0;
    } else if (c == '\t') {
        con_x = (con_x + 8) & ~7;
    } else if (c == '\b') {
        if (con_x) con_x--;
        else if (con_y) { con_y--; con_x = CON_W - 1; }
        con_buf[con_y * CON_W + con_x] = (uint16_t)(((uint16_t)con_color << 8) | ' ');
    } else {
        con_buf[con_y * CON_W + con_x] = (uint16_t)(((uint16_t)con_color << 8) | (uint8_t)c);
        con_x++;
    }

    if (con_x >= CON_W) { con_x = 0; con_y++; }
    while (con_y >= CON_H) { con_scroll(); con_y--; }
    con_set_cursor();
}

void con_write(const char *s)
{
    while (*s) con_putc(*s++);
}

/* -------------------------------------------------------- kernel logging */
int kprintf(const char *fmt, ...)
{
    char buf[512];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    __builtin_va_end(ap);
    serial_write(buf);
    con_write(buf);
    return n;
}

void kputs(const char *s)
{
    serial_write(s);
    con_write(s);
}

/* --------------------------------------------------------- power control */
void reboot(void)
{
    irq_disable();
    uint8_t good = 0x02;
    while (good & 0x02) good = inb(0x64);
    outb(0x64, 0xFE);
    for (;;) cpu_halt();
}

void shutdown(void)
{
    /* ACPI PM1a_CNT SLP_TYP is a rabbit hole; QEMU understands the
     * Bochs/QEMU debug exit port, and the 0x604 port works on QEMU. */
    irq_disable();
    con_clear();
    con_write("NovaOS: it is now safe to power off.\n");
    outw(0x604, 0x2000);
    for (;;) cpu_halt();
}
