/* =====================================================================
 *  NovaOS -- interrupts, timer, keyboard, mouse, PCI
 * ===================================================================== */
#include <novaos.h>

/* --------------------------------------------------------------- IDT */
struct idt_entry {
    uint16_t base_lo;
    uint16_t sel;
    uint8_t  zero;
    uint8_t  flags;
    uint16_t base_hi;
} PACKED;

struct idt_ptr {
    uint16_t limit;
    uint32_t base;
} PACKED;

static struct idt_entry idt[256];
static struct idt_ptr idtp;

extern uint32_t isr_stub_table[];
extern uint32_t irq_stub_table[];

typedef void (*handler_t)(void);
extern handler_t net_irq_hook;

static void idt_set_gate(int n, uint32_t base, uint16_t sel, uint8_t flags)
{
    idt[n].base_lo = (uint16_t)(base & 0xFFFF);
    idt[n].base_hi = (uint16_t)((base >> 16) & 0xFFFF);
    idt[n].sel     = sel;
    idt[n].zero    = 0;
    idt[n].flags   = flags;
}

void idt_init(void)
{
    idtp.limit = (uint16_t)(sizeof(idt) - 1);
    idtp.base  = (uint32_t)&idt;
    memset(idt, 0, sizeof(idt));

    for (int i = 0; i < 32; i++)
        idt_set_gate(i, isr_stub_table[i], 0x08, 0x8E);
    for (int i = 0; i < 16; i++)
        idt_set_gate(32 + i, irq_stub_table[i], 0x08, 0x8E);

    __asm__ volatile("lidt %0" : : "m"(idtp));
}

static const char *const exc_names[] = {
    "Division By Zero", "Debug", "Non Maskable Interrupt", "Breakpoint",
    "Overflow", "Bound Range", "Invalid Opcode", "Device Not Available",
    "Double Fault", "Coprocessor", "Invalid TSS", "Segment Not Present",
    "Stack Fault", "General Protection", "Page Fault", "Reserved",
    "x87 FPU", "Alignment Check", "Machine Check", "SIMD FPU",
    "Virtualization", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Security", "Reserved"
};

void isr_dispatch(uint32_t int_no, uint32_t err)
{
    if (int_no == 14) {
        uint32_t cr2;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
        kprintf("\n*** PAGE FAULT at 0x%08x (err 0x%x) ***\n", cr2, err);
    } else {
        kprintf("\n*** EXCEPTION %u: %s (err 0x%x) ***\n",
                int_no, int_no < 32 ? exc_names[int_no] : "?", err);
    }
    kprintf("System halted.\n");
    for (;;) __asm__ volatile("cli; hlt");
}

/* --------------------------------------------------------------- PIC */
#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

/* The 8259 wants a short pause between the ICW bytes; writing to an
 * unused port is the traditional way to burn that cycle. */
static void pic_io_wait(void)
{
    for (volatile int i = 0; i < 16; i++) (void)i;
    outb(0x80, 0x00);
}

void pic_init(void)
{
    outb(PIC1_CMD, 0x11);           /* ICW1: cascade + ICW4 needed         */
    pic_io_wait();
    outb(PIC2_CMD, 0x11);
    pic_io_wait();
    outb(PIC1_DATA, 0x20);          /* master: IRQs 0-7 -> 32-39           */
    pic_io_wait();
    outb(PIC2_DATA, 0x28);          /* slave:  IRQs 8-15 -> 40-47          */
    pic_io_wait();
    outb(PIC1_DATA, 0x04);          /* master: slave sits on IRQ2          */
    pic_io_wait();
    outb(PIC2_DATA, 0x02);          /* slave:  cascade identity 2          */
    pic_io_wait();
    outb(PIC1_DATA, 0x01);          /* ICW4: 8086 mode                     */
    pic_io_wait();
    outb(PIC2_DATA, 0x01);
    pic_io_wait();
    outb(PIC1_DATA, 0xFF);          /* mask everything initially           */
    pic_io_wait();
    outb(PIC2_DATA, 0xFF);
    pic_io_wait();
}

void pic_eoi(uint8_t irq)
{
    if (irq >= 8) outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

void pic_mask(uint8_t irq)
{
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t val = inb(port) | (uint8_t)(1 << (irq & 7));
    outb(port, val);
}

void pic_unmask(uint8_t irq)
{
    /* An IRQ on the slave (8-15) reaches the CPU through the master's
     * IRQ2 cascade line.  Unmasking the slave line is not enough -- if
     * IRQ2 stays masked the interrupt never arrives, which is exactly
     * what killed the PS/2 mouse (IRQ12). */
    if (irq >= 8) pic_unmask(2);

    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t val = inb(port) & (uint8_t)~(1 << (irq & 7));
    outb(port, val);
}

/* -------------------------------------------------------------- timer */
static volatile uint32_t ticks = 0;

void timer_init(void)
{
    uint32_t div = 1193180u / HZ;
    outb(0x43, 0x36);
    outb(0x40, (uint8_t)(div & 0xFF));
    outb(0x40, (uint8_t)((div >> 8) & 0xFF));
    pic_unmask(0);
}

uint32_t timer_ticks(void)     { return ticks; }
uint64_t uptime_ms(void)       { return (uint64_t)ticks * (1000u / HZ); }

void msleep(uint32_t ms)
{
    uint32_t target = ticks + (ms + (1000 / HZ) - 1) / (1000 / HZ);
    if (ms == 0) return;
    while ((int32_t)(target - ticks) > 0) { irq_enable(); cpu_halt(); }
}

/* --------------------------------------------------- 8042 controller */
/* Last command byte we wrote to / read from the 8042, for diagnostics. */
static uint8_t g_kbc_cmd = 0;
/* Shared wait helpers for the keyboard controller.  The mouse code
 * below uses the same pair; they have to exist before kbd_init(). */
static void kbc_wait_in(void)
{
    for (volatile uint32_t t = 0; t < 100000; t++)
        if (!(inb(0x64) & 0x02)) return;      /* input buffer empty       */
}
static void kbc_wait_out(void)
{
    for (volatile uint32_t t = 0; t < 100000; t++)
        if (inb(0x64) & 0x01) return;         /* output buffer full       */
}

/* Reading the command byte means writing 0x20 and then reading port
 * 0x60.  As soon as that byte lands in the output buffer the 8042 raises
 * IRQ1 (the command byte has "keyboard IRQ" enabled), so an ISR would
 * grab it first and feed it to the keyboard decoder as a scancode.
 * 0x47 decodes to '7', which is how spurious sevens ended up typed into
 * the shell before the user touched a key.  Keep the pair atomic. */
static void kbc_set_command_byte(void)
{
    uint32_t efl;
    __asm__ volatile("pushf\n\tcli\n\tpop %0" : "=r"(efl));

    kbc_wait_in();
    outb(0x64, 0x20);
    kbc_wait_out();
    uint8_t status = inb(0x60);

    status |=  0x01;                          /* IRQ1  (keyboard) enable  */
    status |=  0x02;                          /* IRQ12 (mouse)    enable  */
    status |=  0x04;                          /* system flag              */
    status &= (uint8_t)~0x10;                 /* keyboard clock enabled   */
    status &= (uint8_t)~0x20;                 /* mouse clock enabled      */

    kbc_wait_in();
    outb(0x64, 0x60);
    kbc_wait_in();
    outb(0x60, status);
    g_kbc_cmd = status;

    __asm__ volatile("push %0\n\tpopf" : : "r"(efl) : "memory");
}

/* Same race for the plain read used by the diagnostics. */
uint8_t kbd_ctrl_command_byte(void)
{
    uint32_t efl;
    __asm__ volatile("pushf\n\tcli\n\tpop %0" : "=r"(efl));

    kbc_wait_in();
    outb(0x64, 0x20);
    kbc_wait_out();
    g_kbc_cmd = inb(0x60);

    __asm__ volatile("push %0\n\tpopf" : : "r"(efl) : "memory");
    return g_kbc_cmd;
}

/* ----------------------------------------------------------- keyboard */
#define KB_BUF_SIZE 256
static int kb_buf[KB_BUF_SIZE];
static volatile int kb_head = 0, kb_tail = 0;
static int shift_state = 0;          /* bit0 shift bit1 ctrl bit2 alt caps */

#define SS_SHIFT 0x01
#define SS_CTRL  0x02
#define SS_ALT   0x04
#define SS_CAPS  0x08

static const int keymap[128] = {
    /* 0x00 */ 0, KEY_ESC, '1','2','3','4','5','6','7','8','9','0','-','=', KEY_BACKSPACE,
    /* 0x0F */ '\t','q','w','e','r','t','y','u','i','o','p','[',']', KEY_ENTER, KEY_LCTRL,
    /* 0x1E */ 'a','s','d','f','g','h','j','k','l',';','\'','`', KEY_LSHIFT, '\\',
    /* 0x2C */ 'z','x','c','v','b','n','m',',','.','/', KEY_RSHIFT, '*', KEY_LALT, ' ', KEY_CAPS,
    /* 0x3B */ KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    /* 0x45 */ 0, 0,
    /* 0x47 */ '7','8','9','-', '4','5','6','+', '1','2','3','0','.',
    /* 0x54 */ 0, 0, 0,
    /* 0x57 */ KEY_F11, KEY_F12,
    /* 0x59 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

static const int keymap_shift[128] = {
    0, KEY_ESC, '!','@','#','$','%','^','&','*','(',')','_','+', KEY_BACKSPACE,
    '\t','Q','W','E','R','T','Y','U','I','O','P','{','}', KEY_ENTER, KEY_LCTRL,
    'A','S','D','F','G','H','J','K','L',':','"','~', KEY_LSHIFT, '|',
    'Z','X','C','V','B','N','M','<','>','?', KEY_RSHIFT, '*', KEY_LALT, ' ', KEY_CAPS,
    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
    0, 0,
    '7','8','9','-', '4','5','6','+', '1','2','3','0','.',
    0, 0, 0,
    KEY_F11, KEY_F12,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

static const int keymap_e0[128] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,                 /* 0x00-0x0F */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,                 /* 0x10-0x1F */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,                 /* 0x20-0x2F */
    0,0,0,0,0,'/',0,0,0,0,0,0,0,0,0,0,               /* 0x30-0x3F */
    0,0,0,0,0,0,0,KEY_HOME,KEY_UP,KEY_PGUP,0,KEY_LEFT,0,KEY_RIGHT,0,KEY_END,  /* 0x40-0x4F */
    KEY_DOWN,KEY_PGDN,KEY_INSERT,KEY_DELETE,0,0,0,0,0,0,0,KEY_SUPER,KEY_SUPER,0,KEY_LALT,0, /* 0x50-0x5F */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

static void kb_push(int key)
{
    int next = (kb_head + 1) % KB_BUF_SIZE;
    if (next == kb_tail) return;              /* buffer full, drop         */
    kb_buf[kb_head] = key;
    kb_head = next;
}

static void kbd_feed(uint8_t sc)
{
    static int e0 = 0;
    static int e1 = 0;

    if (sc == 0xE0) { e0 = 1; return; }
    if (sc == 0xE1) { e1 = 1; return; }

    int release = (sc & 0x80) != 0;
    int code = sc & 0x7F;

    if (e0) {
        e0 = 0;
        int key = keymap_e0[code];
        if (key == KEY_LALT && code == 0x38) {   /* right alt                */
            if (release) shift_state &= ~SS_ALT; else shift_state |= SS_ALT;
            return;
        }
        if (code == 0x1D) {                      /* right ctrl               */
            if (release) shift_state &= ~SS_CTRL; else shift_state |= SS_CTRL;
            return;
        }
        if (!release && key) kb_push(key);
        return;
    }
    if (e1) {                                    /* pause key, ignore        */
        e1 = 0;
        return;
    }

    switch (code) {
    case 0x2A: case 0x36:
        if (release) shift_state &= ~SS_SHIFT; else shift_state |= SS_SHIFT;
        return;
    case 0x1D:
        if (release) shift_state &= ~SS_CTRL; else shift_state |= SS_CTRL;
        return;
    case 0x38:
        if (release) shift_state &= ~SS_ALT; else shift_state |= SS_ALT;
        return;
    case 0x3A:
        if (!release) shift_state ^= SS_CAPS;
        return;
    default:
        break;
    }

    if (release) return;

    int key = (shift_state & SS_SHIFT) ? keymap_shift[code] : keymap[code];
    if (!key) return;

    if (key >= 'a' && key <= 'z' && (shift_state & SS_CAPS)) key -= 32;
    if (key >= 'A' && key <= 'Z' && (shift_state & SS_CAPS) && !(shift_state & SS_SHIFT)) key += 32;

    if (shift_state & SS_CTRL) {
        if (key >= 'a' && key <= 'z') key = key - 'a' + 1;
        else if (key >= 'A' && key <= 'Z') key = key - 'A' + 1;
    }
    kb_push(key);
}

void kbd_init(void)
{
    /* drain anything already sitting in the output buffer */
    while (inb(0x64) & 0x01) (void)inb(0x60);

    /* make sure the controller is really going to raise IRQ1 */
    kbc_set_command_byte();

    pic_unmask(1);
}

int kbd_getkey(void)
{
    if (kb_tail == kb_head) return -1;
    int k = kb_buf[kb_tail];
    kb_tail = (kb_tail + 1) % KB_BUF_SIZE;
    return k;
}

int kbd_getchar(void)
{
    int k = kbd_getkey();
    if (k < 0 || k > 127) return -1;
    return k;
}

/* Push characters straight into the keyboard queue.  Used by the TTL
 * console's 'type' command: QEMU in headless mode delivers no key
 * events at all, so without this there is no way to drive a text field
 * from a test harness. */
/* Push a single raw key code (special keys are > 0xFF and cannot go
 * through kbd_inject, which takes characters). */
void kbd_inject_key(int key)
{
    if (kb_head - kb_tail >= KB_BUF_SIZE) return;
    kb_push(key);
}

int kbd_inject(const char *text)
{
    if (!text) return 0;
    int n = 0;
    for (const char *p = text; *p; p++) {
        if (kb_head - kb_tail >= KB_BUF_SIZE) break;
        kb_push((int)(unsigned char)*p);
        n++;
    }
    return n;
}

int kbd_mods(void)
{
    int m = 0;
    if (shift_state & SS_SHIFT) m |= MOD_SHIFT;
    if (shift_state & SS_CTRL)  m |= MOD_CTRL;
    if (shift_state & SS_ALT)   m |= MOD_ALT;
    return m;
}

uint32_t kbd_shift_state(void) { return (uint32_t)shift_state; }

/* -------------------------------------------------------------- mouse */
static mouse_state_t g_mouse = { 0, 0, 0, 0 };
static int mouse_cycle = 0;
static uint8_t mouse_bytes[4];
static int mouse_ok = 0;
static int mouse_wheel = 0;          /* 1 = Intellimouse 4-byte packets    */

static void mouse_wait(uint8_t type)
{
    if (type == 0) kbc_wait_out();
    else           kbc_wait_in();
}

static void mouse_write(uint8_t cmd)
{
    mouse_wait(1);
    outb(0x64, 0xD4);
    mouse_wait(1);
    outb(0x60, cmd);
}

static uint8_t mouse_read(void)
{
    mouse_wait(0);
    return inb(0x60);
}

static void mouse_feed(uint8_t b)
{
    switch (mouse_cycle) {
    case 0:
        if (!(b & 0x08)) return;            /* sync bit must be set         */
        mouse_bytes[0] = b;
        mouse_cycle = 1;
        break;
    case 1:
        mouse_bytes[1] = b;
        mouse_cycle = 2;
        break;
    case 2:
        mouse_bytes[2] = b;
        if (mouse_wheel) { mouse_cycle = 3; break; }
        mouse_cycle = 0;
        {
            int dx = (int)(int8_t)mouse_bytes[1];
            int dy = (int)(int8_t)mouse_bytes[2];
            /* Bits 4/5 of byte 0 are the X/Y SIGN bits, not overflow.
             * dx/dy are already signed, so the sign bits are redundant --
             * only bits 6/7 mean overflow.  Testing 0x10/0x20 here zeroed
             * the delta on every leftward or downward move. */
            if (mouse_bytes[0] & 0x40) dx = 0;      /* X overflow          */
            if (mouse_bytes[0] & 0x80) dy = 0;      /* Y overflow          */
            g_mouse.buttons = mouse_bytes[0] & 0x07;
            g_mouse.x += dx;
            g_mouse.y -= dy;
            if (g_mouse.x < 0) g_mouse.x = 0;
            if (g_mouse.y < 0) g_mouse.y = 0;
        }
        break;
    case 3:
        mouse_bytes[3] = b;
        mouse_cycle = 0;
        {
            int dx = (int)(int8_t)mouse_bytes[1];
            int dy = (int)(int8_t)mouse_bytes[2];
            /* Bits 4/5 of byte 0 are the X/Y SIGN bits, not overflow.
             * dx/dy are already signed, so the sign bits are redundant --
             * only bits 6/7 mean overflow.  Testing 0x10/0x20 here zeroed
             * the delta on every leftward or downward move. */
            if (mouse_bytes[0] & 0x40) dx = 0;      /* X overflow          */
            if (mouse_bytes[0] & 0x80) dy = 0;      /* Y overflow          */
            g_mouse.buttons = mouse_bytes[0] & 0x07;
            g_mouse.x += dx;
            g_mouse.y -= dy;
            if (g_mouse.x < 0) g_mouse.x = 0;
            if (g_mouse.y < 0) g_mouse.y = 0;
            g_mouse.wheel += (int)(int8_t)(mouse_bytes[3] & 0xFF);
        }
        break;
    default:
        mouse_cycle = 0;
        break;
    }
}

/* Read one byte with a real timeout.  Returns 0 if nothing arrived --
 * the old code read port 0x60 unconditionally and took whatever stale
 * value was there, so a missing device looked exactly like a working
 * one. */
static int mouse_read_byte(uint8_t *out)
{
    for (volatile uint32_t t = 0; t < 200000; t++)
        if (inb(0x64) & 0x01) { *out = inb(0x60); return 1; }
    return 0;
}

static void kbc_drain(void)
{
    for (int i = 0; i < 64; i++) {
        if (!(inb(0x64) & 0x01)) break;
        (void)inb(0x60);
    }
}

void mouse_init(void)
{
    uint8_t v;

    mouse_wheel = 0;
    mouse_ok    = 0;
    mouse_cycle = 0;
    g_mouse.present = 0;

    kbc_wait_in();
    outb(0x64, 0xA8);                 /* enable the auxiliary port          */

    /* IRQ12 + mouse clock enabled (same helper the keyboard uses) */
    kbc_set_command_byte();

    /* Reset.  A real device answers 0xFA (ack), 0xAA (self test ok),
     * 0x00 (device id).  Nothing at all means there is no mouse. */
    kbc_drain();
    mouse_write(0xFF);
    if (!mouse_read_byte(&v)) {
        kprintf("in : no PS/2 mouse detected (reset timed out)\n");
        return;
    }
    if (v != 0xFA) kbc_drain();       /* unexpected byte, flush and go on   */
    if (!mouse_read_byte(&v)) {
        kprintf("in : PS/2 mouse reset incomplete\n");
        return;
    }
    if (v != 0xAA) kprintf("in : mouse self-test reported 0x%02x\n", v);
    mouse_read_byte(&v);              /* device id, 0x00 for a plain mouse  */

    mouse_write(0xF6);                /* use defaults                       */
    mouse_read_byte(&v);

    /* Intellimouse magic: sample rates 200/100/80 then read back the id.
     * Done before enabling streaming so the acks cannot be confused with
     * movement packets. */
    mouse_write(0xF3); mouse_read_byte(&v);
    mouse_write(200);  mouse_read_byte(&v);
    mouse_write(0xF3); mouse_read_byte(&v);
    mouse_write(100);  mouse_read_byte(&v);
    mouse_write(0xF3); mouse_read_byte(&v);
    mouse_write(80);   mouse_read_byte(&v);
    mouse_write(0xF2);
    if (mouse_read_byte(&v) && v == 3) mouse_wheel = 1;

    mouse_write(0xF4);                /* enable data reporting              */
    mouse_read_byte(&v);
    kbc_drain();

    g_mouse.x = 0;
    g_mouse.y = 0;
    g_mouse.buttons = 0;
    g_mouse.wheel = 0;
    g_mouse.present = 1;
    mouse_ok = 1;
    kprintf("in : PS/2 mouse ready%s\n", mouse_wheel ? " (wheel)" : "");

    /* Unmasking the slave line also opens the master's IRQ2 cascade. */
    pic_unmask(12);
}


/* ------------------------------------------------------- input service */
/* One place that turns a byte from the 8042 into a key or a mouse event.
 *
 * Status register bit 5 (AUXB) says whether the byte came from the
 * auxiliary port (mouse) or the keyboard.  Routing on that flag instead
 * of on which IRQ fired is far more robust: it is correct from an ISR
 * and from plain polling alike.
 */
static uint32_t input_via_irq  = 0;
static uint32_t input_via_poll_bytes = 0;
static uint8_t  input_last_sc  = 0;

/* Set while draining from an ISR so the diagnostics can tell which
 * path actually delivered the input. */
static int input_from_irq = 0;

/* Boot trace: remember the first bytes that reach the keyboard path, so
 * spurious input (e.g. mouse packets misrouted as keys) can be traced. */
#define TRACE_N 24
static struct { uint8_t data, st, from; } input_trace[TRACE_N];
static int trace_n;

static void input_route(void)
{
    uint8_t st = inb(0x64);
    if (!(st & 0x01)) return;                 /* nothing pending        */
    uint8_t data = inb(0x60);

    if (input_from_irq) input_via_irq++;
    else                input_via_poll_bytes++;

    if (st & 0x20) {                          /* AUXB: mouse            */
        mouse_feed(data);
    } else {
        input_last_sc = data;
        if (trace_n < TRACE_N) {
            input_trace[trace_n].data = data;
            input_trace[trace_n].st   = st;
            input_trace[trace_n].from = (uint8_t)input_from_irq;
            trace_n++;
        }
        kbd_feed(data);
    }
}

void input_trace_dump(void)
{
    kprintf("trace: %d bytes reached the keyboard path\n", trace_n);
    for (int i = 0; i < trace_n; i++)
        kprintf("  [%d] data=0x%02X st=0x%02X auxb=%d from=%s\n", i,
                input_trace[i].data, input_trace[i].st,
                (input_trace[i].st >> 5) & 1,
                input_trace[i].from ? "irq" : "poll");
}

/* Drain whatever the controller is holding.  Bounded so a wedged
 * controller can never spin here forever. */
void input_service_from_irq(void)
{
    input_from_irq = 1;
    for (int i = 0; i < 64; i++) {
        if (!(inb(0x64) & 0x01)) break;
        input_route();
    }
    input_from_irq = 0;
}

void input_poll(void)
{
    if (!(inb(0x64) & 0x01)) return;

    /* input_route() reads the status port and then the data port.  If an
     * ISR fires in between it drains the byte and we would then read an
     * empty buffer, so the pair has to be atomic.  Save/restore EFLAGS
     * rather than a blanket sti, to keep the caller's state intact. */
    uint32_t efl;
    __asm__ volatile("pushf\n\tcli\n\tpop %0" : "=r"(efl));

    input_from_irq = 0;
    for (int i = 0; i < 64; i++) {
        if (!(inb(0x64) & 0x01)) break;
        input_route();
    }

    __asm__ volatile("push %0\n\tpopf" : : "r"(efl) : "memory");
}

/* Called every frame by the GUI as a safety net in case the IRQ path
 * never fires (PIC wiring, IDT, mask -- any of it). */
/* Dump everything we know about the input path to the serial line. */
void input_dump(void)
{
    mouse_state_t m = mouse_get();
    kprintf("diag: irq timer=%u kbd=%u mouse=%u\n",
            irq_counts[0], irq_counts[1], irq_counts[12]);
    kprintf("diag: bytes via-irq=%u via-poll=%u last_sc=0x%02X\n",
            input_via_irq, input_via_poll_bytes, (unsigned)input_last_sc);
    kprintf("diag: PIC m=0x%02X s=0x%02X cmd=0x%02X\n",
            inb(0x21), inb(0xA1), (unsigned)kbd_ctrl_command_byte());
    kprintf("diag: mouse ok=%d x=%d y=%d b=%d wheel=%d\n",
            mouse_available(), m.x, m.y, m.buttons, m.wheel);
}

void input_counters(uint32_t *via_irq, uint32_t *via_poll, uint8_t *last_sc)
{
    if (via_irq)  *via_irq  = input_via_irq;
    if (via_poll) *via_poll = input_via_poll_bytes;
    if (last_sc)  *last_sc  = input_last_sc;
}

mouse_state_t mouse_get(void) { return g_mouse; }
int mouse_available(void)     { return mouse_ok; }

/* ---------------------------------------------------------------- PCI */
uint32_t pci_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off)
{
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                    ((uint32_t)func << 8) | (off & 0xFCu);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

void pci_write(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off, uint32_t val)
{
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
                    ((uint32_t)func << 8) | (off & 0xFCu);
    outl(0xCF8, addr);
    outl(0xCFC, val);
}

int pci_find(uint16_t vendor, uint16_t device, uint8_t *bus, uint8_t *slot, uint8_t *func)
{
    for (uint16_t b = 0; b < 8; b++) {
        for (uint8_t s = 0; s < 32; s++) {
            for (uint8_t f = 0; f < 8; f++) {
                uint32_t id = pci_read((uint8_t)b, s, f, 0);
                if ((uint16_t)(id & 0xFFFF) == vendor && (uint16_t)(id >> 16) == device) {
                    if (bus)  *bus  = (uint8_t)b;
                    if (slot) *slot = s;
                    if (func) *func = f;
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* -------------------------------------------------------- IRQ dispatch */
extern void net_irq(void);
extern int  net_irq_line(void);

/* How many times each IRQ line has fired.  The diagnostics use this to
 * tell "the interrupt never arrived" apart from "the byte was misread". */
uint32_t irq_counts[16];

/* Read both In-Service Registers as one 16-bit word:
 * low byte = master IRR/ISR 0-7, high byte = slave 8-15. */
static uint16_t pic_get_isr(void)
{
    outb(PIC1_CMD, 0x0B);
    outb(PIC2_CMD, 0x0B);
    return (uint16_t)(((uint16_t)inb(PIC2_CMD) << 8) | inb(PIC1_CMD));
}

void irq_dispatch(uint32_t int_no)
{
    uint8_t irq = (uint8_t)(int_no - 32);
    if (irq >= 16) { pic_eoi(0); return; }

    irq_counts[irq]++;

    switch (irq) {
    case 0:
        ticks++;
        break;

    case 1:
    case 12:
        /* Keyboard and mouse share the 8042, and the router decides which
         * is which from the AUXB status bit -- so it does not matter
         * which of the two lines actually fired. */
        input_service_from_irq();
        break;

    case 7:
        /* Spurious IRQ7: if the ISR bit is clear there was no real
         * interrupt, and sending EOI anyway desynchronises the PIC. */
        if (!(pic_get_isr() & 0x0080u)) return;
        break;

    case 15:
        /* Spurious IRQ15: EOI the master only. */
        if (!(pic_get_isr() & 0x8000u)) { outb(PIC1_CMD, 0x20); return; }
        break;

    default:
        if (net_irq_line() >= 0 && irq == (uint8_t)net_irq_line()) net_irq();
        break;
    }
    pic_eoi(irq);
}


/* ------------------------------------------------------------------ */
void shutdown_message(const char *msg)
{
    if (msg && *msg) {
        struct rtc_time t;
        rtc_now(&t);
        kprintf("[%02d:%02d:%02d] %s\n", t.hour, t.min, t.sec, msg);
    }
}
