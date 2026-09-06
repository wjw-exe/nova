/* =====================================================================
 *  NovaOS -- applications: nsh terminal/shell, file manager, editor,
 *            calculator, system monitor, clock, about, settings, help,
 *            network centre
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "apps.h"
#include "fs.h"
#include "net.h"
#include "textbuf.h"
#include "script.h"

/* ------------------------------------------------------------- path utils */
void norm_path(const char *in, char *out, int max)
{
    char segs[64][32];
    int n = 0;
    const char *p = in;
    int abs = (*p == '/');

    while (*p && n < 64) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = strchr(p, '/');
        int len = e ? (int)(e - p) : (int)strlen(p);
        if (len > 31) len = 31;
        char seg[32];
        memcpy(seg, p, (size_t)len);
        seg[len] = 0;
        if (!strcmp(seg, ".")) { /* skip */ }
        else if (!strcmp(seg, "..")) { if (n > 0) n--; }
        else { strcpy(segs[n], seg); n++; }
        if (!e) break;
        p = e;
    }

    int o = 0;
    if (abs) out[o++] = '/';
    for (int i = 0; i < n; i++) {
        if (i) out[o++] = '/';
        int l = (int)strlen(segs[i]);
        memcpy(out + o, segs[i], (size_t)l);
        o += l;
    }
    if (o == 0) { out[0] = abs ? '/' : '.'; o = 1; }
    if (o >= max) o = max - 1;
    out[o] = 0;
}

void path_resolve(const char *cwd, const char *arg, char *out, int max)
{
    char joined[512];
    if (!arg || arg[0] == 0) { norm_path(cwd, out, max); return; }
    if (arg[0] == '/') {
        norm_path(arg, out, max);
        return;
    }
    if (!strcmp(arg, "..")) {
        snprintf(joined, sizeof(joined), "%s/..", cwd);
    } else if (!strncmp(arg, "./", 2)) {
        snprintf(joined, sizeof(joined), "%s/%s", cwd, arg + 2);
    } else {
        snprintf(joined, sizeof(joined), "%s/%s", cwd, arg);
    }
    norm_path(joined, out, max);
}

/* ==================================================================== */
/*                            nsh -- the shell                          */
/* ==================================================================== */
#define TERM_COLS 160
#define TERM_ROWS 320
#define HIST_MAX  24

typedef struct {
    char lines[TERM_ROWS][TERM_COLS + 1];
    int  head, count;
    char cwd[256];
    char input[256];
    int  inlen, incur;
    char hist[HIST_MAX][256];
    int  hist_count, hist_pos;
    int  scroll;
    int  serial;        /* 1 = TTL console: output goes to the UART     */
    int  console;       /* 1 = full screen text console (F1)            */
} term_t;

static void t_newline(term_t *t)
{
    int idx = (t->head + t->count) % TERM_ROWS;
    if (t->count == TERM_ROWS) {
        t->head = (t->head + 1) % TERM_ROWS;
    } else {
        t->count++;
    }
    t->lines[idx][0] = 0;
    (void)idx;
    t->scroll = 0;
}

static void t_putc(term_t *t, char c)
{
    /* TTL console: straight to the UART, with a real erase for backspace */
    if (t->serial) {
        if (c == '\b') { serial_write("\b \b"); return; }
        serial_putc(c);
        return;
    }
    if (t->count == 0) { t->count = 1; t->lines[t->head][0] = 0; }
    if (c == '\n') { t_newline(t); return; }
    int last = (t->head + t->count - 1) % TERM_ROWS;
    int len = (int)strlen(t->lines[last]);
    if (len >= TERM_COLS) { t_newline(t); last = (t->head + t->count - 1) % TERM_ROWS; len = 0; }
    t->lines[last][len] = c;
    t->lines[last][len + 1] = 0;
}

static void t_puts(term_t *t, const char *s)
{
    while (*s) t_putc(t, *s++);
}

static void t_printf(term_t *t, const char *fmt, ...)
{
    char buf[512];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    __builtin_va_end(ap);
    t_puts(t, buf);
}

static void t_banner(term_t *t)
{
    t_puts(t, "NovaOS 1.0  ——  nsh（Nova 外壳）\n");
    t_puts(t, "输入 help 查看命令列表，输入 exit 关闭本窗口。\n\n");
}

/* ------------------------------------------------------------ commands */
static const char *const sh_help[] = {
    "help            显示本帮助列表",
    "ls [目录]        列出目录内容",
    "cd <目录>        切换当前目录",
    "pwd             显示当前所在目录",
    "cat <文件>       显示文件内容",
    "echo <文本>      输出文本（支持 > 写入文件）",
    "mkdir <目录>     创建文件夹",
    "touch <文件>     创建一个空文件",
    "rm <路径>        删除文件或文件夹",
    "mv <源> <目标>   重命名或移动",
    "cp <源> <目标>   复制文件",
    "edit <文件>      用文本编辑器打开",
    "open <路径>      用合适的程序打开",
    "browse <网址>    用浏览器打开网页",
    "wget <网址> <文件> 下载网址内容并保存",
    "tree [目录]      以树状图显示目录",
    "find <关键词> [起始目录]  按名称搜索文件",
    "grep <关键词> [起始目录]  搜索文件内容",
    "df              查看文件系统用量",
    "free            查看内存用量",
    "ps              列出窗口（任务）",
    "uptime          显示系统已运行时间",
    "date            显示当前日期与时间",
    "uname [-a]      显示系统信息",
    "ifconfig        查看网络配置",
    "ping <地址>      发送 3 个 ICMP 回显请求",
    "calc <表达式>    整数计算器，例如 calc 12*7",
    "sync            把文件系统写回磁盘",
    "neofetch        显示系统信息图标",
    "fortune         随机来一句",
    "history         显示命令历史",
    "clear           清屏",
    "reboot|shutdown 重启 / 关机",
    "install <包>     安装一个 .napp 应用包",
    "uninstall <名称> 卸载已安装的应用",
    "apps            列出已安装的应用",
    NULL
};

static void cmd_ls(term_t *t, const char *arg)
{
    char path[300];
    path_resolve(t->cwd, arg, path, sizeof(path));
    fs_dirent_t ents[256];
    int n = fs_list_dir(path, ents, 256);
    if (n < 0) { t_printf(t, "ls：无法访问“%s”\n", path); return; }

    int files = 0, dirs = 0;
    for (int i = 0; i < n; i++) {
        const char *nm = ents[i].name;
        if (ents[i].type == 2) {
            t_printf(t, "%-28s <DIR>\n", nm);
            dirs++;
        } else {
            t_printf(t, "%-28s %7u\n", nm, ents[i].size);
            files++;
        }
    }
    if (n == 0) t_puts(t, "(empty)\n");
}

static void tree_rec(term_t *t, const char *path, int depth)
{
    if (depth > 4) return;
    fs_dirent_t ents[128];
    int n = fs_list_dir(path, ents, 128);
    if (n < 0) return;
    for (int i = 0; i < n; i++) {
        for (int d = 0; d < depth; d++) t_puts(t, "  ");
        t_puts(t, ents[i].type == 2 ? "+ " : "- ");
        t_puts(t, ents[i].name);
        t_puts(t, "\n");
        if (ents[i].type == 2) {
            char sub[320];
            if (path[strlen(path) - 1] == '/')
                snprintf(sub, sizeof(sub), "%s%s", path, ents[i].name);
            else
                snprintf(sub, sizeof(sub), "%s/%s", path, ents[i].name);
            tree_rec(t, sub, depth + 1);
        }
    }
}

/* ------------------------------------------------------------ searching */
/* Case insensitive substring test.  There is no strcasestr in the
 * freestanding C library, and NovaScript has no string indexing, so
 * matching has to happen down here for a search app to be possible at
 * all. */
static int ci_contains(const char *hay, const char *needle)
{
    if (!needle[0]) return 1;
    for (const char *h = hay; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b) {
            int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a;
            int cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b;
            if (ca != cb) break;
            a++; b++;
        }
        if (!*b) return 1;
    }
    return 0;
}

static int find_hits;

static void find_rec(term_t *t, const char *path, const char *needle, int depth)
{
    if (depth > 6 || find_hits >= 64) return;
    fs_dirent_t ents[96];
    int n = fs_list_dir(path, ents, 96);
    if (n < 0) return;
    int plen = (int)strlen(path);
    for (int i = 0; i < n && find_hits < 64; i++) {
        char sub[300];
        if (plen && path[plen - 1] == '/')
            snprintf(sub, sizeof(sub), "%s%s", path, ents[i].name);
        else
            snprintf(sub, sizeof(sub), "%s/%s", path, ents[i].name);

        if (ci_contains(ents[i].name, needle)) {
            t_printf(t, "%s\n", sub);
            find_hits++;
        }
        if (ents[i].type == 2) find_rec(t, sub, needle, depth + 1);
    }
}

static void cmd_find(term_t *t, const char *arg, const char *root)
{
    find_hits = 0;
    char path[300];
    path_resolve(t->cwd, root ? root : "/", path, sizeof(path));
    if (!fs_is_dir(path)) { t_printf(t, "find: %s: not a directory\n", path); return; }
    find_rec(t, path, arg, 0);
    if (find_hits == 0) t_printf(t, "find: no match for '%s'\n", arg);
    else if (find_hits >= 64) t_puts(t, "find: (结果已截断，共显示 64 条)\n");
}

static void grep_rec(term_t *t, const char *path, const char *needle, int depth)
{
    if (depth > 6 || find_hits >= 64) return;
    fs_dirent_t ents[96];
    int n = fs_list_dir(path, ents, 96);
    if (n < 0) return;
    int plen = (int)strlen(path);
    for (int i = 0; i < n && find_hits < 64; i++) {
        char sub[300];
        if (plen && path[plen - 1] == '/')
            snprintf(sub, sizeof(sub), "%s%s", path, ents[i].name);
        else
            snprintf(sub, sizeof(sub), "%s/%s", path, ents[i].name);

        if (ents[i].type == 2) {
            grep_rec(t, sub, needle, depth + 1);
        } else {
            /* Skip anything that is clearly not text: a binary match
             * would print garbage and could contain control bytes. */
            const char *nm = ents[i].name;
            int ln = (int)strlen(nm);
            int binary = 0;
            if (ln >= 4) {
                const char *ext = nm + ln - 4;
                if (!strcmp(ext, ".bmp") || !strcmp(ext, ".png") ||
                    !strcmp(ext, ".jpg")) binary = 1;
            }
            if (binary) continue;
            if (ents[i].size > 32768) continue;

            static char gbuf[32768];
            int got = fs_read_file(sub, gbuf, sizeof(gbuf) - 1);
            if (got <= 0) continue;
            gbuf[got] = 0;
            if (ci_contains(gbuf, needle)) {
                t_printf(t, "%s\n", sub);
                find_hits++;
            }
        }
    }
}

static void cmd_grep(term_t *t, const char *arg, const char *root)
{
    find_hits = 0;
    char path[300];
    path_resolve(t->cwd, root ? root : "/", path, sizeof(path));
    if (!fs_is_dir(path)) { t_printf(t, "grep: %s: not a directory\n", path); return; }
    grep_rec(t, path, arg, 0);
    if (find_hits == 0) t_printf(t, "grep: no match for '%s'\n", arg);
    else if (find_hits >= 64) t_puts(t, "grep: (结果已截断，共显示 64 条)\n");
}

static void cmd_tree(term_t *t, const char *arg)
{
    char path[300];
    path_resolve(t->cwd, arg, path, sizeof(path));
    if (!fs_is_dir(path)) { t_printf(t, "tree: %s: not a directory\n", path); return; }
    tree_rec(t, path, 0);
}

static void cmd_cat(term_t *t, const char *arg)
{
    char path[300];
    path_resolve(t->cwd, arg, path, sizeof(path));
    if (fs_is_dir(path)) { t_printf(t, "cat：%s 是一个文件夹\n", path); return; }
    int size = fs_file_size(path);
    if (size < 0) { t_printf(t, "cat：%s：文件不存在\n", path); return; }
    if (size > 60000) size = 60000;
    char *buf = kmalloc((size_t)size + 1);
    if (!buf) return;
    int n = fs_read_file(path, buf, size);
    if (n > 0) {
        buf[n] = 0;
        t_puts(t, buf);
        if (n > 0 && buf[n - 1] != '\n') t_puts(t, "\n");
    }
    kfree(buf);
}

static void cmd_date(term_t *t)
{
    struct rtc_time rt;
    rtc_now(&rt);
    t_printf(t, "%s %s %d  %02d:%02d:%02d  %d\n",
             rtc_wday_name(rt.wday), rtc_month_name(rt.mon), rt.day,
             rt.hour, rt.min, rt.sec, rt.year);
}

static void cmd_free(term_t *t)
{
    t_printf(t, "heap  : %u KiB used / %u KiB total\n",
             (unsigned)(heap_used() / 1024u), (unsigned)(heap_total() / 1024u));
    t_printf(t, "memory: %u MiB detected above 1 MiB\n", g_boot->mem_high_kb / 1024u);
}

static void cmd_uptime(term_t *t)
{
    uint64_t ms = uptime_ms();
    unsigned s = (unsigned)(ms / 1000u);
    t_printf(t, "up %02u:%02u:%02u, %u ticks\n",
             s / 3600u, (s / 60u) % 60u, s % 60u, (unsigned)timer_ticks());
}

static void cmd_ps(term_t *t)
{
    t_puts(t, "  ID  FLAGS  TITLE\n");
    int n = 0;
    for (window_t *w = win_list_head(); w; w = w->next) {
        t_printf(t, "  %2d  0x%04x  %s%s\n", w->id, w->flags, w->title,
                 (w->flags & WIN_FOCUSED) ? "  [active]" : "");
        n++;
    }
    t_printf(t, "%d window(s)\n", n);
}

static void cmd_df(term_t *t)
{
    uint32_t tot = fs_total_bytes(), used = fs_used_bytes();
    t_printf(t, "NovaFS  %u KiB used, %u KiB free, %u KiB total\n",
             used / 1024u, (tot - used) / 1024u, tot / 1024u);
    if (ata_present()) {
        char model[64];
        ata_identify(model, sizeof(model));
        t_printf(t, "disk    %s  %u MiB  (ata0)\n", model,
                 (unsigned)(ata_total_sectors() / 2048u));
    } else {
        t_puts(t, "disk    no ATA disk detected\n");
    }
}

static void cmd_ifconfig(term_t *t)
{
    if (!net_present()) { t_puts(t, "no network interface\n"); return; }
    t_printf(t, "eth0    link %s\n", net_link_up() ? "up" : "down");
    t_printf(t, "        ether %s\n", net_mac_string());
    t_printf(t, "        inet  %s\n", net_ip_string());
    t_printf(t, "        gw    %s\n", net_gateway_string());
    t_printf(t, "        dns   %s\n", net_dns_string());
    t_printf(t, "        rx    %u packets / %u bytes\n",
             net_packets_rx(), net_bytes_rx());
    t_printf(t, "        tx    %u packets / %u bytes\n",
             net_packets_tx(), net_bytes_tx());
}

static void cmd_ping(term_t *t, const char *arg)
{
    uint32_t ip;
    if (!dns_resolve(arg, &ip)) {
        t_printf(t, "ping：无法解析“%s”\n", arg);
        return;
    }
    t_printf(t, "正在 Ping %u.%u.%u.%u\n", (ip >> 24) & 0xFF, (ip >> 16) & 0xFF,
             (ip >> 8) & 0xFF, ip & 0xFF);
    for (int i = 0; i < 3; i++) {
        uint32_t rtt = 0;
        if (net_ping(ip, &rtt)) t_printf(t, "来自 %s 的回复：时间=%u 毫秒\n", arg, rtt);
        else t_puts(t, "请求超时\n");
    }
}

static int calc_expr(const char *e, int *out);

static void cmd_calc(term_t *t, const char *arg)
{
    int v = 0;
    if (!calc_expr(arg, &v)) { t_puts(t, "calc: bad expression\n"); return; }
    t_printf(t, "= %d\n", v);
}

static void cmd_uname(term_t *t, int full)
{
    if (full) t_puts(t, "NovaOS 1.0 i686 NovaFS NovaDesktop\n");
    else t_puts(t, "NovaOS\n");
}

static void cmd_neofetch(term_t *t)
{
    struct rtc_time rt;
    rtc_now(&rt);
    static const char *logo[] = {
        "        .-----------.        ",
        "      /               \\      ",
        "     |    NOVA  OS     |     ",
        "      \\               /      ",
        "        '-----------'        ",
        "     ___________________     ",
    };
    char info[6][80];
    snprintf(info[0], 80, "  OS      : NovaOS 1.0 (i686)");
    snprintf(info[1], 80, "  Kernel  : nova 1.0.0-breeze");
    snprintf(info[2], 80, "  Shell   : nsh 1.0");
    snprintf(info[3], 80, "  Memory  : %u / %u KiB", (unsigned)(heap_used() / 1024u),
             (unsigned)(heap_total() / 1024u));
    snprintf(info[4], 80, "  Uptime  : %u s", (unsigned)(uptime_ms() / 1000u));
    snprintf(info[5], 80, "  Display : %ux%ux%u", g_fb.width, g_fb.height, g_fb.bpp);

    for (int i = 0; i < 6; i++)
        t_printf(t, "%s   %s\n", logo[i], info[i]);
    (void)rt;
}

static void cmd_fortune(term_t *t)
{
    static const char *f[] = {
        "The best way to predict the future is to invent it.",
        "A working computer is a computer that boots.",
        "Simplicity is prerequisite for reliability.",
        "Free software is a matter of liberty, not price.",
        "Talk is cheap. Show me the code.",
        "There are two ways of constructing a software design.",
        "Weeks of coding can save you hours of planning.",
        "Any sufficiently advanced bug is indistinguishable from a feature.",
    };
    t_printf(t, "%s\n", f[(unsigned)rand() % (sizeof(f) / sizeof(f[0]))]);
}

static int calc_expr(const char *e, int *out)
{
    /* integer calculator: + - * / ( ) with precedence */
    int acc = 0, cur = 0;
    char op = '+';
    int i = 0, started = 0;

    while (e[i]) {
        if (e[i] == ' ') { i++; continue; }
        if (e[i] >= '0' && e[i] <= '9') {
            int v = 0;
            while (e[i] >= '0' && e[i] <= '9') { v = v * 10 + (e[i] - '0'); i++; }
            if (op == '+') { acc += cur; cur = v; }
            else if (op == '-') { acc += cur; cur = -v; }
            else if (op == '*') { cur *= v; }
            else if (op == '/') { if (v == 0) return 0; cur /= v; }
            started = 1;
            continue;
        }
        if (e[i] == '+' || e[i] == '-' || e[i] == '*' || e[i] == '/') {
            op = e[i];
            i++;
            continue;
        }
        return 0;
    }
    if (!started) return 0;
    *out = acc + cur;
    return 1;
}

/* --------------------------------------------------------- shell runner */

static void sh_exec(term_t *t, const char *line)
{
    char cmd[512];
    strncpy(cmd, line, sizeof(cmd) - 1);
    cmd[sizeof(cmd) - 1] = 0;

    /* strip leading spaces */
    char *p = cmd;
    while (*p == ' ') p++;
    if (*p == 0) return;

    /* redirection: echo/cat text > file */
    char *redir = strchr(p, '>');
    char *append = strstr(p, ">>");

    /* history */
    if (t->hist_count == 0 || strcmp(t->hist[(t->hist_count - 1) % HIST_MAX], p)) {
        strncpy(t->hist[t->hist_count % HIST_MAX], p, 255);
        t->hist[t->hist_count % HIST_MAX][255] = 0;
        t->hist_count++;
    }
    t->hist_pos = t->hist_count;

    if (!strcmp(p, "exit")) {
        /* In the full screen console there is no window to close; the
         * caller watches for this word and leaves the mode instead. */
        if (t->console) return;
        t_puts(t, "已注销\n");
        if (win_focused()) win_destroy(win_focused());
        return;
    }

    char *argv[16];
    int argc = 0;
    char *save = p;
    for (int i = 0; i < 16; i++) argv[i] = NULL;

    if (redir && !append) {
        *redir = 0;
        char *file = redir + 1;
        while (*file == ' ') file++;
        /* tokenize the left side */
        for (char *tok = strtok_r_simple(save, " ", &save); tok && argc < 15;
             tok = strtok_r_simple(NULL, " ", &save))
            argv[argc++] = tok;

        if (argc && (!strcmp(argv[0], "echo") || !strcmp(argv[0], "cat"))) {
            /* build the text */
            char text[400];
            int o = 0;
            for (int i = 1; i < argc; i++) {
                if (i > 1) text[o++] = ' ';
                int l = (int)strlen(argv[i]);
                if (o + l < 390) { memcpy(text + o, argv[i], (size_t)l); o += l; }
            }
            text[o++] = '\n';
            text[o] = 0;
            char path[300];
            path_resolve(t->cwd, file, path, sizeof(path));
            if (fs_write_file(path, text, o) < 0)
                t_printf(t, "nsh: cannot write '%s'\n", path);
            return;
        }
        t_puts(t, "nsh: only echo and cat support redirection\n");
        return;
    }

    save = p;
    for (char *tok = strtok_r_simple(save, " ", &save); tok && argc < 15;
         tok = strtok_r_simple(NULL, " ", &save))
        argv[argc++] = tok;
    if (argc == 0) return;

    const char *a1 = (argc > 1) ? argv[1] : "";

    if (!strcmp(argv[0], "help")) {
        for (int i = 0; sh_help[i]; i++) t_printf(t, "%s\n", sh_help[i]);
    } else if (!strcmp(argv[0], "ls")) {
        cmd_ls(t, argc > 1 ? a1 : NULL);
    } else if (!strcmp(argv[0], "cd")) {
        char path[300];
        path_resolve(t->cwd, argc > 1 ? a1 : "/", path, sizeof(path));
        if (!fs_is_dir(path)) t_printf(t, "cd：%s：不是文件夹\n", path);
        else { strncpy(t->cwd, path, sizeof(t->cwd) - 1); t->cwd[255] = 0; }
    } else if (!strcmp(argv[0], "pwd")) {
        t_printf(t, "%s\n", t->cwd);
    } else if (!strcmp(argv[0], "cat")) {
        if (argc < 2) t_puts(t, "用法：cat <文件>\n");
        else cmd_cat(t, a1);
    } else if (!strcmp(argv[0], "echo")) {
        for (int i = 1; i < argc; i++) t_printf(t, "%s%s", i > 1 ? " " : "", argv[i]);
        t_puts(t, "\n");
    } else if (!strcmp(argv[0], "mkdir")) {
        if (argc < 2) t_puts(t, "用法：mkdir <文件夹>\n");
        else {
            char path[300];
            path_resolve(t->cwd, a1, path, sizeof(path));
            if (!fs_mkdir(path)) t_printf(t, "mkdir: cannot create '%s'\n", path);
        }
    } else if (!strcmp(argv[0], "touch")) {
        if (argc < 2) t_puts(t, "usage: touch <file>\n");
        else {
            char path[300];
            path_resolve(t->cwd, a1, path, sizeof(path));
            if (!fs_exists(path)) fs_create(path);
            else { /* touch: keep contents, no mtime support */ }
        }
    } else if (!strcmp(argv[0], "rm")) {
        if (argc < 2) t_puts(t, "usage: rm <path>\n");
        else if (!strcmp(a1, "/")) t_puts(t, "rm: refusing to remove /\n");
        else {
            char path[300];
            path_resolve(t->cwd, a1, path, sizeof(path));
            if (!fs_delete(path)) t_printf(t, "rm: cannot remove '%s'\n", path);
        }
    } else if (!strcmp(argv[0], "mv")) {
        if (argc < 3) t_puts(t, "usage: mv <from> <to>\n");
        else {
            char from[300], to[300];
            path_resolve(t->cwd, argv[1], from, sizeof(from));
            path_resolve(t->cwd, argv[2], to, sizeof(to));
            if (!fs_rename(from, to)) t_puts(t, "mv: failed\n");
        }
    } else if (!strcmp(argv[0], "cp")) {
        if (argc < 3) t_puts(t, "usage: cp <from> <to>\n");
        else {
            char from[300], to[300];
            path_resolve(t->cwd, argv[1], from, sizeof(from));
            path_resolve(t->cwd, argv[2], to, sizeof(to));
            if (!fs_copy(from, to)) t_puts(t, "cp: failed\n");
        }
    } else if (!strcmp(argv[0], "edit")) {
        if (argc < 2) t_puts(t, "usage: edit <file>\n");
        else {
            char path[300];
            path_resolve(t->cwd, a1, path, sizeof(path));
            app_editor_open(path);
        }
    } else if (!strcmp(argv[0], "open")) {
        if (argc < 2) t_puts(t, "usage: open <path>\n");
        else {
            char path[300];
            path_resolve(t->cwd, a1, path, sizeof(path));
            if (!fs_exists(path)) t_printf(t, "open: %s: not found\n", path);
            else open_path(path);
        }
    } else if (!strcmp(argv[0], "sheets")) {
        if (argc < 2) sheets_open_file(NULL);
        else {
            char path[300];
            path_resolve(t->cwd, a1, path, sizeof(path));
            if (!fs_exists(path)) t_printf(t, "sheets: %s: 文件不存在\n", path);
            else sheets_open_file(path);
        }
    } else if (!strcmp(argv[0], "browse")) {
        if (argc < 2) app_browser();
        else app_browser_open(a1);
    } else if (!strcmp(argv[0], "wget")) {
        if (argc < 3) t_puts(t, "用法：wget <网址> <保存为>\n");
        else {
            char path[300];
            path_resolve(t->cwd, argv[2], path, sizeof(path));
            t_printf(t, "正在获取 %s ...\n", argv[1]);
            char *body = kmalloc(400000);
            if (!body) { t_puts(t, "wget：内存不足\n"); return; }
            int n = http_get(argv[1], body, 400000);
            if (n < 0) t_printf(t, "wget：%s\n", net_last_error());
            else {
                fs_write_file(path, body, n);
                t_printf(t, "已保存 %d 字节到 %s\n", n, path);
            }
            kfree(body);
        }
    } else if (!strcmp(argv[0], "tree")) {
        cmd_tree(t, argc > 1 ? a1 : NULL);
    } else if (!strcmp(argv[0], "find")) {
        if (argc < 2) t_puts(t, "用法：find <名称片段> [起始目录]\n");
        else cmd_find(t, a1, argc > 2 ? argv[2] : NULL);
    } else if (!strcmp(argv[0], "grep")) {
        if (argc < 2) t_puts(t, "用法：grep <内容片段> [起始目录]\n");
        else cmd_grep(t, a1, argc > 2 ? argv[2] : NULL);
    } else if (!strcmp(argv[0], "df")) {
        cmd_df(t);
    } else if (!strcmp(argv[0], "free")) {
        cmd_free(t);
    } else if (!strcmp(argv[0], "ps")) {
        cmd_ps(t);
    } else if (!strcmp(argv[0], "uptime")) {
        cmd_uptime(t);
    } else if (!strcmp(argv[0], "date")) {
        cmd_date(t);
    } else if (!strcmp(argv[0], "uname")) {
        cmd_uname(t, argc > 1 && !strcmp(a1, "-a"));
    } else if (!strcmp(argv[0], "ifconfig") || !strcmp(argv[0], "ip")) {
        cmd_ifconfig(t);
    } else if (!strcmp(argv[0], "ping")) {
        if (argc < 2) t_puts(t, "用法：ping <主机或地址>\n");
        else cmd_ping(t, a1);
    } else if (!strcmp(argv[0], "calc")) {
        if (argc < 2) t_puts(t, "用法：calc <表达式>\n");
        else cmd_calc(t, a1);
    } else if (!strcmp(argv[0], "sync")) {
        if (fs_sync()) t_puts(t, "文件系统已写入磁盘\n");
        else t_puts(t, "sync：失败（磁盘不可写？）\n");
    } else if (!strcmp(argv[0], "neofetch")) {
        cmd_neofetch(t);
    } else if (!strcmp(argv[0], "fortune")) {
        cmd_fortune(t);
    } else if (!strcmp(argv[0], "history")) {
        int start = t->hist_count > HIST_MAX ? t->hist_count - HIST_MAX : 0;
        for (int i = start; i < t->hist_count; i++)
            t_printf(t, "%4d  %s\n", i + 1, t->hist[i % HIST_MAX]);
    } else if (!strcmp(argv[0], "clear")) {
        t->count = 0;
        t->head = 0;
        t->scroll = 0;
    } else if (!strcmp(argv[0], "reboot")) {
        t_puts(t, "rebooting ...\n");
        reboot();
    } else if (!strcmp(argv[0], "shutdown") || !strcmp(argv[0], "poweroff")) {
        t_puts(t, "shutting down ...\n");
        shutdown();

    /* ---- installable applications (.napp packages) ---- */
    } else if (!strcmp(argv[0], "install")) {
        if (argc < 2) {
            t_puts(t, "用法：install <文件.napp> 或 install <网址>\n");
            t_puts(t, "\n");
        } else {
            char src[300];
            path_resolve(t->cwd, a1, src, sizeof(src));

            if (!strncmp(src, "http://", 7)) {
                static char dl[16384];
                t_puts(t, "正在下载安装包 ...\n");
                int got = http_get(src, dl, sizeof(dl) - 1);
                if (got <= 0) {
                    t_printf(t, "install: download failed (%s)\n", net_last_error());
                } else {
                    dl[got] = 0;
                    if (napp_install_data(dl, got, src)) {
                        /* keep a copy so it is still there after reboot */
                        static char dst[300];
                        const char *slash = strrchr(src, '/');
                        snprintf(dst, sizeof(dst), "/Applications/%s",
                                 slash ? slash + 1 : "package.napp");
                        fs_write_file(dst, dl, got);
                        fs_sync();
                        t_printf(t, "已安装 -> %s\n", dst);
                    } else {
                        t_puts(t, "install：不是有效的 .napp 安装包\n");
                    }
                }
            } else if (napp_install_path(src)) {
                t_puts(t, "已安装（重启会话后菜单会刷新）\n");
            } else {
                t_printf(t, "install: cannot install '%s'\n", src);
            }
        }
    } else if (!strcmp(argv[0], "uninstall")) {
        if (argc < 2) t_puts(t, "用法：uninstall <应用名称>\n");
        else {
            /* Application names often contain spaces ("Disk Usage"), and
             * the shell has no quoting, so rejoin every argument.  The
             * short exec name works too, since it is matched as well. */
            char full[128];
            int o = 0;
            for (int i = 1; i < argc && o < (int)sizeof(full) - 2; i++) {
                int l = (int)strlen(argv[i]);
                if (o + l + 1 >= (int)sizeof(full)) break;
                if (o) full[o++] = ' ';
                memcpy(full + o, argv[i], (size_t)l);
                o += l;
            }
            full[o] = 0;
            if (napp_uninstall(full)) t_printf(t, "已移除 %s\n", full);
            else if (napp_uninstall(a1)) t_printf(t, "已移除 %s\n", a1);
            else t_printf(t, "uninstall：找不到应用“%s”\n", full);
        }
    } else if (!strcmp(argv[0], "apps")) {
        static char list[2048];
        int n = napps_list(list, sizeof(list));
        if (n <= 0) t_puts(t, "/Applications 中还没有安装任何应用\n");
        else t_printf(t, "%s", list);

    } else {
        /* Fall back to the application registry before giving up.
         * Installed .napp packages were otherwise reachable only from
         * the Kickoff menu -- typing their name did nothing, which made
         * them feel like second class citizens next to built-ins. */
        char full[128];
        int o = 0;
        for (int i = 0; i < argc && o < (int)sizeof(full) - 2; i++) {
            int l = (int)strlen(argv[i]);
            if (o + l + 1 >= (int)sizeof(full)) break;
            if (o) full[o++] = ' ';
            memcpy(full + o, argv[i], (size_t)l);
            o += l;
        }
        full[o] = 0;

        if (app_find(full) >= 0 || app_find(argv[0]) >= 0) {
            app_launch_named(app_find(full) >= 0 ? full : argv[0]);
        } else {
            t_printf(t, "nsh：%s：找不到该命令（试试 help）\n", argv[0]);
        }
    }
}

/* ------------------------------------------------------ terminal window */
static void term_draw(window_t *w)
{
    term_t *t = w->data;
    gfx_fill(w->cx, w->cy, w->cw, w->ch, 0xFF1B1E20);

    int rows_visible = (w->ch - 8) / (FONT_H + 2);
    if (rows_visible < 1) rows_visible = 1;
    int total = t->count;
    int first = total > rows_visible ? total - rows_visible : 0;

    for (int i = 0; i < rows_visible && (first + i) < total; i++) {
        int idx = (t->head + first + i) % TERM_ROWS;
        int y = w->cy + 4 + i * (FONT_H + 2);
        gfx_text(w->cx + 6, y, t->lines[idx], 0xFFD8DEE9, 0);
    }

    /* prompt line */
    int py = w->cy + 4 + (total < rows_visible ? total : rows_visible) * (FONT_H + 2);
    if (py + FONT_H + 2 <= w->cy + w->ch) {
        char prompt[300];
        snprintf(prompt, sizeof(prompt), "%s $ ", t->cwd);
        gfx_text(w->cx + 6, py, prompt, 0xFF8FD67A, 1);
        int px = w->cx + 6 + gfx_text_width(prompt, 1);
        gfx_text(px, py, t->input, C_TEXT, 0);
        if (((int)(timer_ticks() / 30) & 1)) {
            int cx = px + t->incur * FONT_W;
            gfx_fill(cx, py + 2, FONT_W, FONT_H - 4, C_ACCENT);
        }
    }
}

static void term_event(window_t *w, event_t *e)
{
    term_t *t = w->data;

    if (e->type == EV_KEY) {
        int k = e->key;
        if (k == KEY_ENTER) {
            t_putc(t, '\n');
            /* echo the command with the prompt */
            char prompt[300];
            snprintf(prompt, sizeof(prompt), "%s $ %s", t->cwd, t->input);
            (void)prompt;
            sh_exec(t, t->input);
            t->input[0] = 0;
            t->inlen = 0;
            t->incur = 0;
            win_invalidate(w);
            return;
        }
        if (k == KEY_BACKSPACE) {
            if (t->incur > 0) {
                memmove(t->input + t->incur - 1, t->input + t->inlen,
                        (size_t)(t->inlen - t->incur + 1));
                t->inlen--;
                t->incur--;
                win_invalidate(w);
            }
            return;
        }
        if (k == KEY_UP) {
            if (t->hist_count > 0) {
                if (t->hist_pos > 0) t->hist_pos--;
                strncpy(t->input, t->hist[t->hist_pos % HIST_MAX], 255);
                t->inlen = (int)strlen(t->input);
                t->incur = t->inlen;
                win_invalidate(w);
            }
            return;
        }
        if (k == KEY_DOWN) {
            if (t->hist_pos < t->hist_count - 1) {
                t->hist_pos++;
                strncpy(t->input, t->hist[t->hist_pos % HIST_MAX], 255);
            } else {
                t->hist_pos = t->hist_count;
                t->input[0] = 0;
            }
            t->inlen = (int)strlen(t->input);
            t->incur = t->inlen;
            win_invalidate(w);
            return;
        }
        if (k == KEY_LEFT)  { if (t->incur > 0) t->incur--; win_invalidate(w); return; }
        if (k == KEY_RIGHT) { if (t->incur < t->inlen) t->incur++; win_invalidate(w); return; }
        if (e->mods & MOD_CTRL) {
            if (k == 'l' || k == 12) { t->count = 0; t->head = 0; win_invalidate(w); return; }
            if (k == 'c') { t->input[0] = 0; t->inlen = 0; t->incur = 0; win_invalidate(w); return; }
        }

        if (k >= 32 && k < 127 && t->inlen < 250) {
            memmove(t->input + t->incur + 1, t->input + t->incur,
                    (size_t)(t->inlen - t->incur + 1));
            t->input[t->incur] = (char)k;
            t->inlen++;
            t->incur++;
            win_invalidate(w);
        }
        return;
    }

    if (e->type == EV_MOUSE_DOWN && e->button == 2) {
        /* paste nothing, just acknowledge */
        win_invalidate(w);
    }
}

static void term_destroy(window_t *w)
{
    if (w->data) kfree(w->data);
    w->data = NULL;
}

/* ---------------------------------------------------------- headless nsh
 * Run one command line through the same dispatcher the terminal uses and
 * hand back its output.  Scripts call this via the 'run' statement.
 *
 * A full term_t is used rather than a NULL terminal so that every command
 * keeps working unchanged (cd writes t->cwd, clear resets t->lines, ...).
 * It lives in .bss, which costs nothing in the image. */
static term_t g_capture_term;

int shell_capture(const char *line, char *out, int max)
{
    term_t *t = &g_capture_term;
    int pos = 0;

    if (!out || max < 4) return 0;
    out[0] = 0;

    t->head = 0;
    t->count = 1;
    t->lines[0][0] = 0;
    t->scroll = 0;
    strncpy(t->cwd, "/home", sizeof(t->cwd) - 1);
    t->cwd[sizeof(t->cwd) - 1] = 0;

    sh_exec(t, line);

    for (int i = 0; i < t->count; i++) {
        int idx = (t->head + i) % TERM_ROWS;
        const char *s = t->lines[idx];
        int n = (int)strlen(s);
        if (pos + n + 2 >= max) break;
        memcpy(out + pos, s, (size_t)n);
        pos += n;
        out[pos++] = '\n';
    }
    out[pos] = 0;
    return pos;
}

void app_terminal(void)
{
    term_t *t = kcalloc(1, sizeof(term_t));
    if (!t) return;
    strncpy(t->cwd, "/home", sizeof(t->cwd) - 1);
    window_t *w = win_create("Terminal -- nsh", 60, 60, 760, 480,
                             WIN_DECOR | WIN_RESIZE);
    if (!w) { kfree(t); return; }
    w->data = t;
    w->on_draw = term_draw;
    w->on_event = term_event;
    w->on_destroy = term_destroy;
    w->min_w = 400;
    w->min_h = 200;
    t_banner(t);
}

/* ==================================================================== */
/*                     TTL console -- nsh over COM1                    */
/* =====================================================================
 *  Lets the machine be used with nothing but a USB-TTL adapter wired to
 *  the serial port: 115200 8N1.  It runs next to the desktop rather than
 *  replacing it, so the screen stays live.
 *
 *  Two extra commands exist here only (mouse, click) to drive the
 *  pointer, which is otherwise impossible to reach from outside.
 * ==================================================================== */
#define TTL_MAX 256

static term_t ttl_term;
static char   ttl_line[TTL_MAX];
static int    ttl_len;
static int    ttl_ready;

static int ttl_next_int(char **p)
{
    int v = 0, any = 0;
    while (**p == ' ') (*p)++;
    while (**p >= '0' && **p <= '9') { v = v * 10 + (**p - '0'); (*p)++; any = 1; }
    return any ? v : -1;
}

void ttl_init(void)
{
    memset(&ttl_term, 0, sizeof(ttl_term));
    ttl_term.serial = 1;
    strncpy(ttl_term.cwd, "/home", sizeof(ttl_term.cwd) - 1);
    ttl_ready = 1;

    serial_write("\r\n");
    serial_write("NovaOS TTL console - COM1 115200 8N1\r\n");
    serial_write("Type 'help' for the command list.\r\n\r\n");
    serial_write("nova> ");
}

void ttl_poll(void)
{
    if (!ttl_ready) return;

    while (serial_rx_ready()) {
        int c = serial_getc();
        if (c < 0) break;

        if (c == '\r' || c == '\n') {
            serial_write("\r\n");
            ttl_line[ttl_len] = 0;
            if (ttl_len) {
                if (!strncmp(ttl_line, "mouse ", 6)) {
                    char *p = ttl_line + 6;
                    int x = ttl_next_int(&p);
                    int y = ttl_next_int(&p);
                    if (x >= 0 && y >= 0) {
                        gui_debug_set_mouse(x, y);
                        t_printf(&ttl_term, "pointer -> %d,%d\n", x, y);
                    } else {
                        t_puts(&ttl_term, "用法: mouse <x> <y>\n");
                    }
                } else if (!strncmp(ttl_line, "blitstats", 9)) {
                    t_printf(&ttl_term, "blit: %u px in %u rect(s)\n",
                             gui_blit_pixels(), gui_blit_calls());
                } else if (!strncmp(ttl_line, "blitreset", 9)) {
                    gui_blit_reset();
                    t_puts(&ttl_term, "blit counters cleared\n");
                } else if (!strncmp(ttl_line, "icons", 5)) {
                    /* Dump one icon as ASCII over the serial line so its
                     * shape can be judged.  At 48 px on a busy desktop a
                     * lopsided roof or a misplaced gear tooth is
                     * invisible; printing all 19 at once overflows the
                     * UART before the host can read it. */
                    static const int kinds[] = {
                        ICON_TERMINAL, ICON_FOLDER, ICON_HOME, ICON_BROWSER,
                        ICON_EDITOR, ICON_CALC, ICON_SETTINGS, ICON_MONITOR,
                        ICON_GAME, ICON_PAINT, ICON_IMAGE, ICON_CLOCK,
                        ICON_ABOUT, ICON_NOTES, ICON_TRASH, ICON_NETWORK,
                        ICON_DISK, ICON_HELP, ICON_MUSIC
                    };
                    static const char *names[] = {
                        "terminal", "folder", "home", "browser", "editor",
                        "calc", "settings", "monitor", "game", "paint",
                        "image", "clock", "about", "notes", "trash",
                        "network", "disk", "help", "music"
                    };
                    const char *want = ttl_line + 5;
                    while (*want == ' ') want++;

                    /* Optional size, defaulting to the 48 px desktop
                     * icon.  The Kickoff menu draws the same icons at
                     * 26 px, where details a few units wide collapse,
                     * so both sizes need to be inspectable. */
                    int isz = 48;
                    {
                        char *sp = (char *)want;
                        while (*sp && *sp != ' ') sp++;
                        if (*sp == ' ') {
                            int v = 0, any = 0;
                            char *q = sp + 1;
                            while (*q >= '0' && *q <= '9') {
                                v = v * 10 + (*q - '0'); q++; any = 1;
                            }
                            if (any && v >= 8 && v <= 56) {
                                isz = v;
                                *sp = 0;              /* strip the size */
                            }
                        }
                    }

                    if (!*want) {
                        t_puts(&ttl_term, "用法: icons <名称>\n");
                        t_puts(&ttl_term, "  terminal folder home browser"
                                          " editor calc settings\n"
                                          "  monitor game paint image clock"
                                          " about\n  notes trash network"
                                          " disk help music\n");
                    } else {
                        int k = -1;
                        for (int i = 0; i < 19; i++)
                            if (!strcmp(want, names[i])) { k = i; break; }
                        if (k < 0) {
                            t_puts(&ttl_term, "未知图标\n");
                        } else {
                            static uint32_t buf[64 * 64];
                            for (int i = 0; i < 64 * 64; i++)
                                buf[i] = 0xFF101214;
                            uint32_t *save = g_fb.addr;
                            int sw = (int)g_fb.width, sh = (int)g_fb.height;
                            uint32_t sp = g_fb.pitch;
                            g_fb.addr = buf;
                            g_fb.width = 64; g_fb.height = 64;
                            g_fb.pitch = 64 * 4;
                            gui_clip_set(0, 0, 64, 64);
                            wm_draw_icon(8, 8, isz, kinds[k], 0xFF3DAEE9);
                            gui_clip_set(0, 0, sw, sh);
                            g_fb.addr = save;
                            g_fb.width = (uint32_t)sw;
                            g_fb.height = (uint32_t)sh;
                            g_fb.pitch = sp;
                            t_printf(&ttl_term, "ICON %s %d\n",
                                     names[k], isz);
                            for (int ry = 0; ry < 64;
                                 ry += (isz >= 40 ? 2 : 1)) {
                                char row[80];
                                int n = 0;
                                int step = (isz >= 40 ? 2 : 1);
                                for (int rx = 0; rx < 64; rx += step) {
                                    uint32_t px = buf[ry * 64 + rx];
                                    int lum = (int)(((px >> 16) & 0xFF) +
                                                    ((px >> 8) & 0xFF) +
                                                    (px & 0xFF)) / 3;
                                    row[n++] = (lum < 30) ? ' '
                                             : (lum < 90) ? '.'
                                             : (lum < 150) ? '+'
                                             : (lum < 210) ? '*' : '#';
                                }
                                row[n] = 0;
                                t_printf(&ttl_term, "  %s\n", row);
                            }
                        }
                    }
                } else if (!strncmp(ttl_line, "key backspace", 13)) {
                    /* Special keys cannot be written as text, and a
                     * field cannot be cleared without them. */
                    kbd_inject_key(KEY_BACKSPACE);
                } else if (!strncmp(ttl_line, "type ", 5)) {
                    int n = kbd_inject(ttl_line + 5);
                    t_printf(&ttl_term, "typed %d char(s)\n", n);
                } else if (!strncmp(ttl_line, "press ", 6)) {
                    char *p = ttl_line + 6;
                    int b = ttl_next_int(&p);
                    int x = ttl_next_int(&p);
                    int y = ttl_next_int(&p);
                    if (b >= 1 && b <= 3 && x >= 0 && y >= 0) {
                        gui_debug_press(b, x, y);
                        t_printf(&ttl_term, "press %d at %d,%d\n", b, x, y);
                    } else {
                        t_puts(&ttl_term, "用法: press <1|2|3> <x> <y>\n");
                    }
                } else if (!strncmp(ttl_line, "release ", 8)) {
                    char *p = ttl_line + 8;
                    int b = ttl_next_int(&p);
                    int x = ttl_next_int(&p);
                    int y = ttl_next_int(&p);
                    if (b >= 1 && b <= 3 && x >= 0 && y >= 0) {
                        gui_debug_release(b, x, y);
                        t_printf(&ttl_term, "release %d at %d,%d\n", b, x, y);
                    } else {
                        t_puts(&ttl_term, "用法: release <1|2|3> <x> <y>\n");
                    }
                } else if (!strncmp(ttl_line, "click ", 6)) {
                    char *p = ttl_line + 6;
                    int b = ttl_next_int(&p);
                    int x = ttl_next_int(&p);
                    int y = ttl_next_int(&p);
                    if (b >= 1 && b <= 3 && x >= 0 && y >= 0) {
                        gui_debug_click(b, x, y);
                        t_printf(&ttl_term, "click %d at %d,%d\n", b, x, y);
                    } else {
                        t_puts(&ttl_term, "用法: click <1=左|2=右|3=中> <x> <y>\n");
                    }
                } else {
                    sh_exec(&ttl_term, ttl_line);
                }
                ttl_len = 0;
            }
            serial_write("nova> ");
        } else if (c == '\b' || c == 127) {
            if (ttl_len > 0) { ttl_len--; serial_write("\b \b"); }
        } else if (c >= 32 && c < 127) {
            if (ttl_len < TTL_MAX - 1) {
                ttl_line[ttl_len++] = (char)c;
                serial_putc((char)c);
            }
        }
    }
}

/* ==================================================================== */
/*              command line mode -- a full screen console              */
/* =====================================================================
 *  The whole screen becomes one terminal: no windows, no pointer, just
 *  text.  Enter it with F1 from the desktop and leave it again with the
 *  'exit' command.
 *
 *  It is drawn straight onto the framebuffer rather than through the
 *  compositor, so the window manager is completely bypassed while it
 *  runs.  That also means it has to repaint the screen itself, and it
 *  only does so when something actually changed -- redrawing every
 *  iteration would mean a full screen fill at loop speed.
 * ==================================================================== */
static term_t con_term;
static int    con_active;

static void con_render(void)
{
    int W = gui_screen_w(), H = gui_screen_h();
    int lh = FONT_H + 2;
    int rows = (H - 8 - lh - 4) / lh;          /* leave room for the bar */

    gui_clip_set(0, 0, W, H);
    gfx_fill(0, 0, W, H, 0xFF0B0E10);

    int used  = con_term.count < rows ? con_term.count : rows;
    int first = con_term.count - used;

    for (int i = 0; i < used; i++) {
        int idx = (con_term.head + first + i) % TERM_ROWS;
        gfx_text(8, 4 + i * lh, con_term.lines[idx], C_TEXT, 0);
    }

    /* the line being typed */
    int py = 4 + used * lh;
    char lead[300];
    snprintf(lead, sizeof(lead), "%s $ ", con_term.cwd);
    gfx_text(8, py, lead, C_ACCENT, 1);

    int lx = 8 + gfx_text_width(lead, 1);
    gfx_text(lx, py, con_term.input, C_TEXT, 0);

    if ((int)(timer_ticks() / 30) & 1) {
        char pre[256];
        int n = con_term.incur;
        if (n > 255) n = 255;
        memcpy(pre, con_term.input, (size_t)n);
        pre[n] = 0;
        gfx_fill(lx + gfx_text_width(pre, 0), py, FONT_W, FONT_H, C_ACCENT);
    }

    /* hint bar along the bottom */
    gfx_fill(0, H - lh - 4, W, lh + 4, 0xFF14181B);
    gfx_fill(0, H - lh - 4, W, 1, C_BORDER);
    gfx_text(8, H - lh - 1,
             "命令行模式  ·  help 查看命令  ·  exit 返回桌面  ·  F1 再次进入",
             C_TEXT_DIM, 0);
}

void console_mode(void)
{
    if (!g_fb.present || con_active) return;
    con_active = 1;

    memset(&con_term, 0, sizeof(con_term));
    strncpy(con_term.cwd, "/home", sizeof(con_term.cwd) - 1);
    con_term.console = 1;

    t_puts(&con_term, "NovaOS 命令行模式\n");
    t_puts(&con_term, "输入 help 查看可用命令，输入 exit 返回桌面。\n\n");

    int running = 1;
    int last_blink = -1;

    while (running) {
        input_poll();

        int k;
        while ((k = kbd_getkey()) >= 0) {
            int mods = kbd_mods();

            if (k == KEY_ENTER) {
                t_putc(&con_term, '\n');
                if (!strcmp(con_term.input, "exit")) { running = 0; break; }
                sh_exec(&con_term, con_term.input);
                con_term.input[0] = 0;
                con_term.inlen = 0;
                con_term.incur = 0;
            } else if (k == KEY_BACKSPACE) {
                if (con_term.incur > 0) {
                    memmove(con_term.input + con_term.incur - 1,
                            con_term.input + con_term.inlen,
                            (size_t)(con_term.inlen - con_term.incur + 1));
                    con_term.inlen--;
                    con_term.incur--;
                }
            } else if (k == KEY_UP) {
                if (con_term.hist_count > 0) {
                    if (con_term.hist_pos > 0) con_term.hist_pos--;
                    strncpy(con_term.input,
                            con_term.hist[con_term.hist_pos % HIST_MAX], 255);
                    con_term.inlen = (int)strlen(con_term.input);
                    con_term.incur = con_term.inlen;
                }
            } else if (k == KEY_DOWN) {
                if (con_term.hist_pos < con_term.hist_count - 1) {
                    con_term.hist_pos++;
                    strncpy(con_term.input,
                            con_term.hist[con_term.hist_pos % HIST_MAX], 255);
                } else {
                    con_term.hist_pos = con_term.hist_count;
                    con_term.input[0] = 0;
                }
                con_term.inlen = (int)strlen(con_term.input);
                con_term.incur = con_term.inlen;
            } else if (k == KEY_LEFT) {
                if (con_term.incur > 0) con_term.incur--;
            } else if (k == KEY_RIGHT) {
                if (con_term.incur < con_term.inlen) con_term.incur++;
            } else if ((mods & MOD_CTRL) && (k == 'l' || k == 12)) {
                con_term.count = 0;
                con_term.head = 0;
            } else if ((mods & MOD_CTRL) && k == 'c') {
                con_term.input[0] = 0;
                con_term.inlen = 0;
                con_term.incur = 0;
            } else if (k >= 32 && k < 127 && con_term.inlen < 250) {
                memmove(con_term.input + con_term.incur + 1,
                        con_term.input + con_term.incur,
                        (size_t)(con_term.inlen - con_term.incur + 1));
                con_term.input[con_term.incur] = (char)k;
                con_term.inlen++;
                con_term.incur++;
            }
            con_render();
        }

        if (!running) break;

        /* repaint for the blinking cursor only, never at loop speed */
        int blink = (int)(timer_ticks() / 30) & 1;
        if (blink != last_blink) {
            last_blink = blink;
            con_render();
        }
        for (int i = 0; i < 4000; i++) io_wait();
    }

    con_active = 0;

    /* hand the screen back to the desktop */
    extern void gui_repaint_desktop(void);
    gui_repaint_desktop();
}
