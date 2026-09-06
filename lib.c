/* =====================================================================
 *  NovaOS -- C library: strings, formatted output, heap allocator
 * ===================================================================== */
#include <novaos.h>

/* ------------------------------------------------------------- strings */
size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}

char *strcpy(char *dst, const char *src)
{
    char *d = dst;
    while ((*d++ = *src++)) ;
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n)
{
    size_t i;
    for (i = 0; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}

char *strncat(char *dst, const char *src, size_t n)
{
    char *p = dst + strlen(dst);
    size_t i = 0;
    while (i < n && src[i]) { p[i] = src[i]; i++; }
    p[i] = 0;
    return dst;
}

char *strcat(char *dst, const char *src)
{
    strcpy(dst + strlen(dst), src);
    return dst;
}

char *strchr(const char *s, int c)
{
    while (*s) {
        if (*s == (char)c) return (char *)s;
        s++;
    }
    return (c == 0) ? (char *)s : NULL;
}

char *strrchr(const char *s, int c)
{
    const char *last = NULL;
    while (*s) {
        if (*s == (char)c) last = s;
        s++;
    }
    return (c == 0) ? (char *)s : (char *)last;
}

char *strstr(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (!nl) return (char *)hay;
    while (*hay) {
        if (!strncmp(hay, needle, nl)) return (char *)hay;
        hay++;
    }
    return NULL;
}

int atoi(const char *s)
{
    int sign = 1, v = 0;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') { s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return sign * v;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    if (d == s) return dst;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n; s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    while (n--) {
        if (*x != *y) return (int)*x - (int)*y;
        x++; y++;
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    while (n--) {
        if (*p == (uint8_t)c) return (void *)p;
        p++;
    }
    return NULL;
}

int isspace(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
char toupper(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
char tolower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* case insensitive helpers (local additions) */
int strcasecmp(const char *a, const char *b)
{
    while (*a && tolower(*a) == tolower(*b)) { a++; b++; }
    return tolower(*a) - tolower(*b);
}

/* ------------------------------------------------- small floating point */
/* These avoid libm so the kernel stays freestanding.                     */
#define NOVA_PI 3.14159265358979323846

double atof_simple(const char *s)
{
    double v = 0.0, frac = 0.1;
    int neg = 0, infrac = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    while (*s) {
        if (*s >= '0' && *s <= '9') {
            if (infrac) { v += (double)(*s - '0') * frac; frac *= 0.1; }
            else v = v * 10.0 + (double)(*s - '0');
        } else if (*s == '.') {
            infrac = 1;
        } else {
            break;
        }
        s++;
    }
    return neg ? -v : v;
}

void fmt_double(double v, char *buf, int max)
{
    if (max <= 1) return;
    if (v < 0) { buf[0] = '-'; fmt_double(-v, buf + 1, max - 1); return; }

    /* round to 6 decimals */
    unsigned long long ipart = (unsigned long long)v;
    double frac = v - (double)ipart;
    unsigned long long fpart = (unsigned long long)(frac * 1000000.0 + 0.5);

    char tmp[32];
    int n = 0;
    if (ipart == 0) tmp[n++] = '0';
    while (ipart) { tmp[n++] = (char)('0' + (ipart % 10)); ipart /= 10; }
    int o = 0;
    while (n && o < max - 1) buf[o++] = tmp[--n];

    if (fpart != 0 && o + 8 < max) {
        buf[o++] = '.';
        char ft[8];
        for (int i = 6; i >= 0; i--) { ft[i] = (char)('0' + (fpart % 10)); fpart /= 10; }
        for (int i = 0; i < 7 && o < max - 1; i++) buf[o++] = ft[i];
        while (o > 0 && buf[o - 1] == '0') buf[--o] = 0;
    }
    buf[o] = 0;
}

double sin_rad(double x)
{
    /* range reduce to [-pi, pi] */
    while (x > NOVA_PI)  x -= 2.0 * NOVA_PI;
    while (x < -NOVA_PI) x += 2.0 * NOVA_PI;

    double t = x, sum = x;
    double term = x;
    for (int i = 1; i < 12; i++) {
        term = -term * x * x / (double)((2 * i) * (2 * i + 1));
        sum += term;
    }
    (void)t;
    return sum;
}

double cos_rad(double x)
{
    while (x > NOVA_PI)  x -= 2.0 * NOVA_PI;
    while (x < -NOVA_PI) x += 2.0 * NOVA_PI;

    double sum = 1.0, term = 1.0;
    for (int i = 1; i < 12; i++) {
        term = -term * x * x / (double)((2 * i - 1) * (2 * i));
        sum += term;
    }
    return sum;
}

double sqrt_val(double x)
{
    if (x <= 0.0) return 0.0;
    double r = x;
    for (int i = 0; i < 40; i++) {
        if (r <= 0.0) return 0.0;
        r = 0.5 * (r + x / r);
    }
    return r;
}

/* Minimal strtok_r: splits on any character in delim. */
char *strtok_r_simple(char *str, const char *delim, char **saveptr)
{
    char *start;

    if (str) *saveptr = str;
    start = *saveptr;
    if (!start) return NULL;

    while (*start && strchr(delim, *start)) start++;
    if (*start == 0) { *saveptr = NULL; return NULL; }

    char *end = start;
    while (*end && !strchr(delim, *end)) end++;

    if (*end) { *end = 0; *saveptr = end + 1; }
    else *saveptr = NULL;

    return start;
}

char *trim(char *s)
{
    char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    end = s + strlen(s) - 1;
    while (end >= s && isspace((unsigned char)*end)) *end-- = 0;
    return s;
}

/* ---------------------------------------------------------- conversions */
void itoa_s(int value, char *buf, int base)
{
    char tmp[32];
    int i = 0, neg = 0;
    unsigned int v;
    if (value < 0 && base == 10) { neg = 1; v = (unsigned int)(-value); }
    else v = (unsigned int)value;
    if (v == 0) tmp[i++] = '0';
    while (v) {
        int d = (int)(v % (unsigned int)base);
        tmp[i++] = (d < 10) ? (char)('0' + d) : (char)('a' + d - 10);
        v /= (unsigned int)base;
    }
    if (neg) tmp[i++] = '-';
    while (i) *buf++ = tmp[--i];
    *buf = 0;
}

void uitoa_s(unsigned int value, char *buf, int base)
{
    char tmp[32];
    int i = 0;
    if (value == 0) tmp[i++] = '0';
    while (value) {
        unsigned int d = value % (unsigned int)base;
        tmp[i++] = (d < 10) ? (char)('0' + d) : (char)('a' + d - 10);
        value /= (unsigned int)base;
    }
    while (i) *buf++ = tmp[--i];
    *buf = 0;
}

/* -------------------------------------------------------------- printf */
static const char hex_digits[] = "0123456789abcdef";

int vsnprintf(char *buf, size_t size, const char *fmt, __builtin_va_list ap)
{
    size_t pos = 0;
    if (!buf || size == 0) return 0;

#define EMIT(c) do { if (pos + 1 < size) buf[pos] = (c); pos++; } while (0)

    while (*fmt) {
        if (*fmt != '%') { EMIT(*fmt++); continue; }
        fmt++;
        int zero = 0, width = 0, lflag = 0, neg = 0, alt = 0, left = 0;
        /* Precision applies to strings.  Without it "%.*s" fell through
         * to the default branch and came out as the literal ".*s", which
         * is how the file manager ended up asking for a folder called
         * "/.*s".  -1 means "no precision given". */
        int prec = -1;

        if (*fmt == '#') { alt = 1; fmt++; }
        if (*fmt == '0') { zero = 1; fmt++; }
        /* '-' means left align.  Without handling it, "%-28s" fell through
         * to the default branch and was printed literally as "-28s". */
        if (*fmt == '-') { left = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');

        if (*fmt == '.') {
            fmt++;
            if (*fmt == '*') {
                /* precision comes from the argument list */
                prec = __builtin_va_arg(ap, int);
                fmt++;
            } else {
                prec = 0;
                while (*fmt >= '0' && *fmt <= '9')
                    prec = prec * 10 + (*fmt++ - '0');
            }
            if (prec < 0) prec = -1;
        }

        if (*fmt == 'l') { lflag = 1; fmt++; }

        char tmp[32];
        const char *s = NULL;
        int len = 0;

        switch (*fmt) {
        case 'd': case 'i': {
            int v = __builtin_va_arg(ap, int);
            unsigned int uv;
            if (v < 0) { neg = 1; uv = (unsigned int)(-v); } else uv = (unsigned int)v;
            uitoa_s(uv, tmp, 10);
            s = tmp;
            break;
        }
        case 'u':
            uitoa_s(__builtin_va_arg(ap, unsigned int), tmp, 10);
            s = tmp;
            break;
        case 'x': case 'X': {
            unsigned int v = __builtin_va_arg(ap, unsigned int);
            const char *digs = (*fmt == 'X') ? "0123456789ABCDEF" : hex_digits;
            char rev[16];
            int n = 0;
            if (!v) rev[n++] = '0';
            while (v) { rev[n++] = digs[v & 0xF]; v >>= 4; }
            int k;
            for (k = 0; k < n; k++) tmp[k] = rev[n - 1 - k];
            tmp[n] = 0;
            s = tmp;
            break;
        }
        case 'p': {
            unsigned int v = (unsigned int)(uintptr_t)__builtin_va_arg(ap, void *);
            char rev[16];
            int n = 0;
            if (!v) rev[n++] = '0';
            while (v) { rev[n++] = hex_digits[v & 0xF]; v >>= 4; }
            int k;
            tmp[0] = '0'; tmp[1] = 'x';
            for (k = 0; k < n; k++) tmp[2 + k] = rev[n - 1 - k];
            tmp[2 + n] = 0;
            s = tmp;
            break;
        }
        case 's':
            s = __builtin_va_arg(ap, const char *);
            if (!s) s = "(null)";
            /* Truncate to the requested precision by copying into tmp.
             * Callers rely on this: the browser builds "http://%.*s%s"
             * from a host name that is not NUL terminated at the end. */
            if (prec >= 0) {
                int n = 0;
                while (n < prec && s[n] && n < (int)sizeof(tmp) - 1) n++;
                memcpy(tmp, s, (size_t)n);
                tmp[n] = 0;
                s = tmp;
            }
            break;
        case 'c':
            tmp[0] = (char)__builtin_va_arg(ap, int);
            tmp[1] = 0;
            s = tmp;
            break;
        case '%':
            EMIT('%');
            fmt++;
            continue;
        default:
            EMIT(*fmt++);
            continue;
        }
        (void)lflag; (void)alt;

        len = (int)strlen(s);
        if (neg && zero) EMIT('-');
        int pad = width - len - (neg && !zero ? 1 : 0);

        if (left) {
            /* sign, then the value, then trailing padding */
            if (neg) EMIT('-');
            for (int i = 0; i < len; i++) EMIT(s[i]);
            while (pad-- > 0) EMIT(' ');
        } else if (!neg || zero) {
            if (pad > 0 && !zero) while (pad--) EMIT(' ');
            if (pad > 0 && zero) while (pad--) EMIT('0');
            for (int i = 0; i < len; i++) EMIT(s[i]);
        } else {
            EMIT('-');
            for (int i = 0; i < len; i++) EMIT(s[i]);
            while (pad-- > 0) EMIT(' ');
        }
        fmt++;
    }
#undef EMIT
    buf[pos < size ? pos : size - 1] = 0;
    return (int)pos;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    __builtin_va_end(ap);
    return n;
}

/* ------------------------------------------------------------------ heap */
typedef struct block {
    uint32_t magic;
    uint32_t size;          /* bytes after this header                   */
    uint32_t used;
    struct block *next;
    struct block *prev;
} block_t;

#define HEAP_MAGIC 0xB10C4B0C
#define HDR_SIZE   ((int)sizeof(block_t))
#define HEAP_MIN_BLOCK 32

static block_t *heap_first = NULL;
static uint32_t heap_base = HEAP_START;
static uint32_t heap_limit = HEAP_START + HEAP_MAX;
static size_t heap_used_bytes = 0;

void heap_init(uint32_t total_kb)
{
    uint32_t mem_end = 0x01000000u + (uint32_t)total_kb * 1024u;
    if (mem_end < HEAP_START + (8u * 1024u * 1024u)) mem_end = HEAP_START + (8u * 1024u * 1024u);
    if (mem_end > HEAP_START + HEAP_MAX) mem_end = HEAP_START + HEAP_MAX;
    heap_limit = mem_end;
    heap_base = HEAP_START;

    heap_first = (block_t *)heap_base;
    heap_first->magic = HEAP_MAGIC;
    heap_first->size = heap_limit - heap_base - HDR_SIZE;
    heap_first->used = 0;
    heap_first->next = NULL;
    heap_first->prev = NULL;
    heap_used_bytes = 0;
}

size_t heap_used(void)   { return heap_used_bytes; }
size_t heap_total(void)  { return heap_limit - heap_base; }

static void split_block(block_t *b, uint32_t size)
{
    if (b->size >= size + HDR_SIZE + HEAP_MIN_BLOCK) {
        block_t *nb = (block_t *)((uint8_t *)b + HDR_SIZE + size);
        nb->magic = HEAP_MAGIC;
        nb->size = b->size - size - HDR_SIZE;
        nb->used = 0;
        nb->prev = b;
        nb->next = b->next;
        if (b->next) b->next->prev = nb;
        b->next = nb;
        b->size = size;
    }
}

void *kmalloc(size_t size)
{
    if (!size) return NULL;
    size = (size + 15u) & ~15u;
    block_t *b = heap_first;
    while (b) {
        if (!b->used && b->size >= size) {
            split_block(b, size);
            b->used = 1;
            heap_used_bytes += size;
            return (void *)((uint8_t *)b + HDR_SIZE);
        }
        b = b->next;
    }
    return NULL;
}

void *kcalloc(size_t n, size_t size)
{
    void *p = kmalloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}

void *krealloc(void *p, size_t size)
{
    if (!p) return kmalloc(size);
    block_t *b = (block_t *)((uint8_t *)p - HDR_SIZE);
    if (b->magic != HEAP_MAGIC) return NULL;
    if (size <= b->size) return p;
    void *np = kmalloc(size);
    if (!np) return NULL;
    memcpy(np, p, b->size);
    kfree(p);
    return np;
}

void kfree(void *p)
{
    if (!p) return;
    block_t *b = (block_t *)((uint8_t *)p - HDR_SIZE);
    if (b->magic != HEAP_MAGIC) return;
    b->used = 0;
    heap_used_bytes -= b->size;

    /* merge with the following block */
    while (b->next && !b->next->used) {
        b->size += HDR_SIZE + b->next->size;
        b->next = b->next->next;
        if (b->next) b->next->prev = b;
    }
    /* merge with the previous block */
    while (b->prev && !b->prev->used) {
        block_t *p = b->prev;
        p->size += HDR_SIZE + b->size;
        p->next = b->next;
        if (b->next) b->next->prev = p;
        b = p;
    }
}

/* --------------------------------------------------------------- random */
static unsigned int rseed = 123456789;

unsigned int rand_seed_get(void) { return rseed; }
void srand(unsigned int seed)    { rseed = seed ? seed : 1; }

int rand(void)
{
    rseed = rseed * 1103515245u + 12345u;
    return (int)((rseed >> 8) & 0x7FFFFFFF);
}

/* ---------------------------------------------------------------- panic */
void panic(const char *msg)
{
    irq_disable();
    kprintf("\n*** KERNEL PANIC: %s ***\n", msg);
    for (;;) { __asm__ volatile("hlt"); }
}
