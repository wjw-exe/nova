/* =====================================================================
 *  NovaOS -- NovaScript interpreter + installable .napp packages
 *
 *  An application is a text file in /Applications.  The [NovaApp] header
 *  registers it with the desktop; the [Script] body is interpreted here.
 *  Installing is therefore just copying a file -- no kernel rebuild.
 *
 *  Interpreter model
 *  -----------------
 *  build()  runs the script from the top, laying out widgets and filling
 *           the output area, stopping at 'return'/'end'.
 *  fire(h)  runs the block at label h with widget generation suppressed;
 *           the interface is then rebuilt from scratch so that anything
 *           the handler changed (variables, files) shows up on screen.
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "apps.h"
#include "script.h"
#include "fs.h"
#include "net.h"

/* ----------------------------------------------------------- utilities */
static int s_atoi(const char *s)
{
    if (!s) return 0;
    int neg = 0, v = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

static int is_space_c(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char *skipws(char *p)
{
    while (*p && is_space_c(*p)) p++;
    return p;
}

static const char *skipws_c(const char *p)
{
    while (*p && is_space_c(*p)) p++;
    return p;
}

static void rtrim(char *p)
{
    int n = (int)strlen(p);
    while (n > 0 && is_space_c(p[n - 1])) p[--n] = 0;
}

static int is_num_str(const char *s)
{
    if (!s || !*s) return 0;
    const char *p = s;
    if (*p == '-') p++;
    if (!*p) return 0;
    for (; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

static int is_name_c(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.';
}

/* case insensitive compare, for keywords */
static int kw_is(const char *p, const char *kw)
{
    int i = 0;
    while (kw[i]) {
        char a = p[i], b = kw[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (a != b) return 0;
        i++;
    }
    return !is_name_c(p[i]);
}

/* ------------------------------------------------------------- variables */
static const char *var_get(script_t *s, const char *name)
{
    for (int i = 0; i < s->nvars; i++)
        if (!strcmp(s->vars[i].name, name)) return s->vars[i].value;
    return "";
}

static void var_set(script_t *s, const char *name, const char *val)
{
    for (int i = 0; i < s->nvars; i++) {
        if (!strcmp(s->vars[i].name, name)) {
            strncpy(s->vars[i].value, val ? val : "", SCRIPT_LINE_LEN - 1);
            s->vars[i].value[SCRIPT_LINE_LEN - 1] = 0;
            return;
        }
    }
    if (s->nvars >= SCRIPT_MAX_VARS) return;
    strncpy(s->vars[s->nvars].name, name, sizeof(s->vars[0].name) - 1);
    s->vars[s->nvars].name[sizeof(s->vars[0].name) - 1] = 0;
    strncpy(s->vars[s->nvars].value, val ? val : "", SCRIPT_LINE_LEN - 1);
    s->vars[s->nvars].value[SCRIPT_LINE_LEN - 1] = 0;
    s->nvars++;
}

/* ----------------------------------------------------------- expressions */
static const char *eval_term(script_t *s, const char *p, char *out, int outsz);
static void eval(script_t *s, const char *expr, char *out, int outsz);

static const char *eval_func(script_t *s, const char *name, const char *p,
                             char *out, int outsz)
{
    char buf[SCRIPT_LINE_LEN];
    int o = 0, depth = 1;

    out[0] = 0;
    p++;                                    /* skip '(' */
    while (*p && depth > 0 && o < (int)sizeof(buf) - 1) {
        if (*p == '(') depth++;
        else if (*p == ')') { depth--; if (!depth) break; }
        buf[o++] = *p++;
    }
    buf[o] = 0;
    if (*p == ')') p++;

    char a[SCRIPT_LINE_LEN];
    eval(s, buf, a, sizeof(a));

    if (!strcmp(name, "len")) {
        snprintf(out, (size_t)outsz, "%d", (int)strlen(a));
    } else if (!strcmp(name, "upper") || !strcmp(name, "lower")) {
        int up = (name[0] == 'u');
        for (int i = 0; a[i]; i++) {
            char c = a[i];
            if (c >= 'a' && c <= 'z' && up) c = (char)(c - 32);
            else if (c >= 'A' && c <= 'Z' && !up) c = (char)(c + 32);
            out[i] = c;
        }
        out[strlen(a) < (size_t)outsz ? strlen(a) : (size_t)outsz - 1] = 0;
    } else if (!strcmp(name, "trim")) {
        char t[SCRIPT_LINE_LEN];
        strncpy(t, a, sizeof(t) - 1);
        t[sizeof(t) - 1] = 0;
        rtrim(t);
        strncpy(out, skipws(t), (size_t)outsz - 1);
        out[outsz - 1] = 0;
    } else if (!strcmp(name, "read")) {
        static char rb[4096];
        int n = fs_read_file(a, rb, sizeof(rb) - 1);
        if (n < 0) n = 0;
        rb[n] = 0;
        /* collapse newlines so it fits a one line value */
        for (int i = 0; i < n; i++)
            if (rb[i] == '\n' || rb[i] == '\r') rb[i] = ' ';
        strncpy(out, rb, (size_t)outsz - 1);
        out[outsz - 1] = 0;
    } else if (!strcmp(name, "size")) {
        snprintf(out, (size_t)outsz, "%d", fs_file_size(a));
    } else if (!strcmp(name, "exists")) {
        snprintf(out, (size_t)outsz, "%d", fs_exists(a) ? 1 : 0);
    } else if (!strcmp(name, "isdir")) {
        snprintf(out, (size_t)outsz, "%d", fs_is_dir(a) ? 1 : 0);
    } else if (!strcmp(name, "free")) {
        snprintf(out, (size_t)outsz, "%u", (unsigned)(fs_free_bytes() / 1024u));
    } else if (!strcmp(name, "total")) {
        snprintf(out, (size_t)outsz, "%u", (unsigned)(fs_total_bytes() / 1024u));
    } else if (!strcmp(name, "ip")) {
        strncpy(out, net_ip_string(), (size_t)outsz - 1);
        out[outsz - 1] = 0;
    } else if (!strcmp(name, "date") || !strcmp(name, "time")) {
        struct rtc_time t;
        rtc_now(&t);
        if (name[0] == 'd')
            snprintf(out, (size_t)outsz, "%04d-%02d-%02d", t.year, t.mon, t.day);
        else
            snprintf(out, (size_t)outsz, "%02d:%02d:%02d", t.hour, t.min, t.sec);
    }
    return p;
}

static const char *eval_term(script_t *s, const char *p, char *out, int outsz)
{
    out[0] = 0;
    p = skipws_c(p);
    if (!*p) return p;

    if (*p == '"') {                            /* string literal          */
        p++;
        int o = 0;
        while (*p && *p != '"' && o < outsz - 1) {
            if (*p == '\\' && p[1] == 'n') { out[o++] = '\n'; p += 2; }
            else out[o++] = *p++;
        }
        out[o] = 0;
        if (*p == '"') p++;
        return p;
    }
    if (*p == '$') p++;

    if (*p == '(') {                            /* parenthesised           */
        p++;
        char buf[SCRIPT_LINE_LEN];
        int o = 0, depth = 1;
        while (*p && depth && o < (int)sizeof(buf) - 1) {
            if (*p == '(') depth++;
            else if (*p == ')') { depth--; if (!depth) break; }
            buf[o++] = *p++;
        }
        buf[o] = 0;
        if (*p == ')') p++;
        eval(s, buf, out, outsz);
        return p;
    }

    char name[32];
    int n = 0;
    const char *q = p;
    while (*q && is_name_c(*q) && n < 31) name[n++] = *q++;
    name[n] = 0;
    if (!n) { p++; return p; }

    if (*q == '(') {                            /* function call           */
        return eval_func(s, name, q, out, outsz);
    }
    if (is_num_str(name)) {                     /* plain number            */
        strncpy(out, name, (size_t)outsz - 1);
        out[outsz - 1] = 0;
        return q;
    }
    strncpy(out, var_get(s, name), (size_t)outsz - 1);   /* variable      */
    out[outsz - 1] = 0;
    return q;
}

static void eval(script_t *s, const char *expr, char *out, int outsz)
{
    char tmp[SCRIPT_LINE_LEN], res[SCRIPT_LINE_LEN];

    out[0] = 0;
    if (!expr) return;
    const char *p = skipws_c(expr);
    if (!*p) return;

    p = eval_term(s, p, out, outsz);

    for (;;) {
        p = skipws_c(p);
        if (*p != '+') break;
        p = skipws_c(p + 1);
        p = eval_term(s, p, tmp, sizeof(tmp));
        if (is_num_str(out) && is_num_str(tmp))
            snprintf(res, sizeof(res), "%d", s_atoi(out) + s_atoi(tmp));
        else
            snprintf(res, sizeof(res), "%s%s", out, tmp);
        strncpy(out, res, (size_t)outsz - 1);
        out[outsz - 1] = 0;
    }
}

/* --------------------------------------------------------- block matching */
static int line_kw(script_t *s, int i, const char *kw) { return kw_is(s->lines[i], kw); }

/* Scan forward from 'from' for the matching end keyword, tracking nesting
 * of any of the open keywords.  Returns index or nlines. */
static int find_end(script_t *s, int from, const char *endkw,
                    const char *open1, const char *open2, int *mid,
                    const char *midkw)
{
    int depth = 0;
    if (mid) *mid = -1;
    for (int i = from; i < s->nlines; i++) {
        char *l = skipws(s->lines[i]);
        if (kw_is(l, open1) || (open2 && kw_is(l, open2))) depth++;
        else if (kw_is(l, endkw)) {
            if (depth == 0) return i;
            depth--;
        } else if (midkw && depth == 0 && kw_is(l, midkw) && *mid < 0) {
            *mid = i;
        }
    }
    return s->nlines;
}

/* Scan backward for the 'while' that owns the 'endwhile' at 'from'. */
static int find_while_start(script_t *s, int from)
{
    int depth = 0;
    for (int i = from; i >= 0; i--) {
        char *l = skipws(s->lines[i]);
        if (kw_is(l, "endwhile")) depth++;
        else if (kw_is(l, "while")) {
            if (depth == 0) return i;
            depth--;
        }
    }
    return -1;
}

static int find_label(script_t *s, const char *name)
{
    int n = (int)strlen(name);
    for (int i = 0; i < s->nlines; i++) {
        char *l = skipws(s->lines[i]);
        if (!strncmp(l, name, (size_t)n) && l[n] == ':') return i;
    }
    return -1;
}

/* --------------------------------------------------------------- output */
static void out_line(script_t *s, const char *text)
{
    if (s->nout >= SCRIPT_MAX_OUT) {
        /* scroll: drop the oldest line */
        for (int i = 1; i < SCRIPT_MAX_OUT; i++)
            memcpy(s->out[i - 1], s->out[i], SCRIPT_OUT_LEN);
        s->nout = SCRIPT_MAX_OUT - 1;
    }
    strncpy(s->out[s->nout], text, SCRIPT_OUT_LEN - 1);
    s->out[s->nout][SCRIPT_OUT_LEN - 1] = 0;
    s->nout++;
}

/* A value may hold embedded newlines (shell output, directory listings).
 * Split them so the text renders as the several lines it is. */
static void out_text(script_t *s, const char *text)
{
    char buf[SCRIPT_OUT_LEN * 4];
    int len;

    if (!text || !*text) return;
    len = (int)strlen(text);
    if (len >= (int)sizeof(buf)) len = (int)sizeof(buf) - 1;
    memcpy(buf, text, (size_t)len);
    buf[len] = 0;

    {
        char *p = buf;
        for (;;) {
            char *nl = NULL;
            for (char *q = p; *q; q++) if (*q == '\n') { nl = q; break; }
            if (nl) *nl = 0;
            rtrim(p);
            if (*p) out_line(s, p);
            if (!nl) break;
            p = nl + 1;
        }
    }
}

/* ------------------------------------------------------------- widgets */
static void add_widget(script_t *s, int kind, const char *text, const char *target, int h)
{
    if (s->nwidgets >= SCRIPT_MAX_WIDGETS) return;
    swidget_t *w = &s->w[s->nwidgets];
    w->kind = kind;
    w->y = s->next_y;
    w->h = h;
    strncpy(w->text, text ? text : "", sizeof(w->text) - 1);
    w->text[sizeof(w->text) - 1] = 0;
    strncpy(w->target, target ? target : "", sizeof(w->target) - 1);
    w->target[sizeof(w->target) - 1] = 0;
    s->nwidgets++;
    s->next_y += h + 6;
}

/* --------------------------------------------------------- one statement */
static int exec_line(script_t *s, char *line, int pc);

static int do_if(script_t *s, char *l, int pc)
{
    /* if <a> [op <b>] */
    char a[SCRIPT_LINE_LEN], b[SCRIPT_LINE_LEN];
    char op[4];
    int truth;

    l += 2;
    l = skipws(l);

    /* split on a comparison operator, if any */
    char *oppos = NULL;
    for (char *p = l; *p; p++) {
        if (*p == '=' && p[1] == '=') { oppos = p; break; }
        if (*p == '!' && p[1] == '=') { oppos = p; break; }
        if (*p == '<' || *p == '>') { oppos = p; break; }
    }
    if (oppos) {
        int n = (int)(oppos - l);
        strncpy(a, l, (size_t)(n < (int)sizeof(a) - 1 ? n : (int)sizeof(a) - 1));
        a[n < (int)sizeof(a) - 1 ? n : (int)sizeof(a) - 1] = 0;
        rtrim(a);
        op[0] = oppos[0];
        op[1] = (*oppos == '=' || *oppos == '!') ? oppos[1] : 0;
        op[2] = 0;
        char *rhs = oppos + ((op[1]) ? 2 : 1);
        eval(s, rhs, b, sizeof(b));
    } else {
        eval(s, l, a, sizeof(a));
        op[0] = 0;
        b[0] = 0;
    }

    if (!op[0]) {
        truth = (a[0] != 0 && strcmp(a, "0") != 0);
    } else {
        char av[SCRIPT_LINE_LEN];
        /* Evaluate the LEFT operand, not the whole line.  Passing `l`
         * here re-evaluated "task == \"\"" through eval(), which does
         * not parse comparison operators, so every conditional in every
         * .napp compared garbage and always took the same branch. */
        eval(s, a, av, sizeof(av));
        int num = is_num_str(av) && is_num_str(b);
        if (!strcmp(op, "=="))
            truth = num ? (s_atoi(av) == s_atoi(b)) : (strcmp(av, b) == 0);
        else if (!strcmp(op, "!="))
            truth = num ? (s_atoi(av) != s_atoi(b)) : (strcmp(av, b) != 0);
        else if (!strcmp(op, "<"))
            truth = s_atoi(av) < s_atoi(b);
        else if (!strcmp(op, ">"))
            truth = s_atoi(av) > s_atoi(b);
        else
            truth = 0;
    }

    int mid = -1;
    int endi = find_end(s, pc + 1, "endif", "if", NULL, &mid, "else");
    if (truth) return pc + 1;
    if (mid >= 0) return mid + 1;
    return endi + 1;
}

static int do_while(script_t *s, char *l, int pc)
{
    char v[SCRIPT_LINE_LEN];
    l += 5;
    eval(s, l, v, sizeof(v));
    int truth = (v[0] != 0 && strcmp(v, "0") != 0);
    if (truth) return pc + 1;
    int endi = find_end(s, pc + 1, "endwhile", "while", NULL, NULL, NULL);
    return endi + 1;
}

static int exec_line(script_t *s, char *line, int pc)
{
    char *l = line;

    /* strip trailing comment -- '#' at the start of a token */
    for (char *p = l; *p; p++) {
        if (*p == '#' && (p == l || is_space_c(p[-1]))) { *p = 0; break; }
    }
    rtrim(l);
    if (!*l) return pc + 1;

    /* label definition:  name: */
    {
        char *colon = NULL;
        for (char *p = l; *p; p++) if (*p == ':') { colon = p; break; }
        if (colon) {
            int allname = 1;
            for (char *p = l; p < colon; p++) if (!is_name_c(*p)) { allname = 0; break; }
            if (allname && colon > l) return pc + 1;
        }
    }

    if (kw_is(l, "return") || kw_is(l, "end")) { s->stop = 1; return pc + 1; }
    if (kw_is(l, "endif") || kw_is(l, "endwhile") || kw_is(l, "else")) return pc + 1;
    if (kw_is(l, "if")) return do_if(s, l, pc);
    if (kw_is(l, "while")) return do_while(s, l, pc);

    if (kw_is(l, "endwhile")) {
        int st = find_while_start(s, pc);
        return (st >= 0) ? st : pc + 1;
    }

    /* goto LABEL */
    if (l[0] == 'g' && kw_is(l, "goto")) {
        char name[32];
        int n = 0;
        char *p = skipws(l + 4);
        while (*p && is_name_c(*p) && n < 31) name[n++] = *p++;
        name[n] = 0;
        int t = find_label(s, name);
        return (t >= 0) ? t + 1 : pc + 1;
    }

    /* let VAR = expr */
    if (kw_is(l, "let") || kw_is(l, "set")) {
        char *p = skipws(l + 3);
        char name[32];
        int n = 0;
        while (*p && is_name_c(*p) && n < 31) name[n++] = *p++;
        name[n] = 0;
        p = skipws(p);
        if (*p == '=') p++;
        char v[SCRIPT_LINE_LEN];
        eval(s, p, v, sizeof(v));
        var_set(s, name, v);
        return pc + 1;
    }

    /* print expr */
    if (kw_is(l, "print")) {
        char v[SCRIPT_LINE_LEN];
        eval(s, l + 5, v, sizeof(v));
        if (s->building) out_text(s, v);
        return pc + 1;
    }

    /* title expr */
    if (kw_is(l, "title")) {
        char v[SCRIPT_LINE_LEN];
        eval(s, l + 5, v, sizeof(v));
        strncpy(s->title, v, sizeof(s->title) - 1);
        s->title[sizeof(s->title) - 1] = 0;
        if (s->win) win_set_title(s->win, s->title);
        return pc + 1;
    }

    /* clear */
    if (kw_is(l, "clear")) {
        if (s->building) s->nout = 0;
        return pc + 1;
    }

    /* msgbox expr */
    if (kw_is(l, "msgbox") || kw_is(l, "alert")) {
        char v[SCRIPT_LINE_LEN];
        eval(s, l + 6, v, sizeof(v));
        for (char *q = v; *q; q++)
            if (*q == '\n' || *q == '\r') *q = ' ';
        gui_message(s->title[0] ? s->title : "NovaApp", v, "OK");
        return pc + 1;
    }

    /* notify expr */
    if (kw_is(l, "notify")) {
        char v[SCRIPT_LINE_LEN];
        eval(s, l + 6, v, sizeof(v));
        gui_notify(v);
        return pc + 1;
    }

    /* ---- widgets (only while laying out) ---- */
    if (kw_is(l, "label")) {
        char v[SCRIPT_LINE_LEN];
        eval(s, l + 5, v, sizeof(v));
        if (s->building) add_widget(s, SW_LABEL, v, NULL, 20);
        return pc + 1;
    }
    if (kw_is(l, "heading")) {
        char v[SCRIPT_LINE_LEN];
        eval(s, l + 7, v, sizeof(v));
        if (s->building) add_widget(s, SW_TITLE, v, NULL, 22);
        return pc + 1;
    }
    if (kw_is(l, "button")) {
        /* button "caption" handler */
        char v[SCRIPT_LINE_LEN];
        char *p = skipws(l + 6);
        char cap[SCRIPT_LINE_LEN];
        if (*p == '"') {
            p = eval_term(s, p, cap, sizeof(cap));
        } else {
            eval(s, p, cap, sizeof(cap));
        }
        char *h = skipws(p);
        /* The syntax is  button "caption" -> handler  and the arrow is
         * decoration.  It used to be kept as part of the target, so
         * find_label() was asked for "-> refresh" and matched nothing:
         * every button in every .napp was dead. */
        if (h[0] == '-' && h[1] == '>') h = skipws(h + 2);
        strncpy(v, h, sizeof(v) - 1);
        v[sizeof(v) - 1] = 0;
        rtrim(v);
        if (s->building) add_widget(s, SW_BUTTON, cap, v, 26);
        return pc + 1;
    }
    if (kw_is(l, "field")) {
        char *p = skipws(l + 5);
        char name[32];
        int n = 0;
        while (*p && is_name_c(*p) && n < 31) name[n++] = *p++;
        name[n] = 0;
        if (s->building) {
            add_widget(s, SW_FIELD, name, NULL, 26);
            if (!s->vars || !var_get(s, name)[0]) var_set(s, name, "");
        }
        return pc + 1;
    }

    /* ---- file operations ---- */
    if (kw_is(l, "readfile")) {
        char *p = skipws(l + 8);
        char path[SCRIPT_LINE_LEN], vname[32];
        char *sp = NULL;
        for (char *q = p; *q; q++) if (is_space_c(*q)) { sp = q; break; }
        int n = sp ? (int)(sp - p) : (int)strlen(p);
        strncpy(path, p, (size_t)(n < (int)sizeof(path) - 1 ? n : (int)sizeof(path) - 1));
        path[n < (int)sizeof(path) - 1 ? n : (int)sizeof(path) - 1] = 0;
        vname[0] = 0;
        if (sp) {
            int k = 0;
            char *q = skipws(sp);
            while (*q && is_name_c(*q) && k < 31) vname[k++] = *q++;
            vname[k] = 0;
        }
        char pv[SCRIPT_LINE_LEN];
        eval(s, path, pv, sizeof(pv));
        static char fbuf[8192];
        int got = fs_read_file(pv, fbuf, sizeof(fbuf) - 1);
        if (got < 0) got = 0;
        fbuf[got] = 0;
        for (int i = 0; i < got; i++)
            if (fbuf[i] == '\n' || fbuf[i] == '\r') fbuf[i] = ' ';
        if (vname[0]) var_set(s, vname, fbuf);
        return pc + 1;
    }
    if (kw_is(l, "writefile")) {
        char *p = skipws(l + 9);
        char path[SCRIPT_LINE_LEN];
        int n = 0;
        while (*p && !is_space_c(*p) && n < (int)sizeof(path) - 1) path[n++] = *p++;
        path[n] = 0;
        char pv[SCRIPT_LINE_LEN], vv[SCRIPT_LINE_LEN];
        eval(s, path, pv, sizeof(pv));
        eval(s, skipws(p), vv, sizeof(vv));
        fs_write_file(pv, vv, (int)strlen(vv));
        return pc + 1;
    }
    if (kw_is(l, "appendfile")) {
        char *p = skipws(l + 10);
        char path[SCRIPT_LINE_LEN];
        int n = 0;
        while (*p && !is_space_c(*p) && n < (int)sizeof(path) - 1) path[n++] = *p++;
        path[n] = 0;
        char pv[SCRIPT_LINE_LEN], vv[SCRIPT_LINE_LEN];
        eval(s, path, pv, sizeof(pv));
        eval(s, skipws(p), vv, sizeof(vv));
        fs_append_file(pv, vv, (int)strlen(vv));
        return pc + 1;
    }
    if (kw_is(l, "deletefile") || kw_is(l, "rm")) {
        char pv[SCRIPT_LINE_LEN];
        eval(s, l + 11, pv, sizeof(pv));
        fs_delete(pv);
        return pc + 1;
    }
    if (kw_is(l, "mkdir")) {
        char pv[SCRIPT_LINE_LEN];
        eval(s, l + 5, pv, sizeof(pv));
        fs_mkdir(pv);
        return pc + 1;
    }
    if (kw_is(l, "copyfile") || kw_is(l, "cp")) {
        char *p = skipws(l + (l[0] == 'c' && l[1] == 'p' ? 2 : 8));
        char a[SCRIPT_LINE_LEN];
        int n = 0;
        while (*p && !is_space_c(*p) && n < (int)sizeof(a) - 1) a[n++] = *p++;
        a[n] = 0;
        char av[SCRIPT_LINE_LEN], bv[SCRIPT_LINE_LEN];
        eval(s, a, av, sizeof(av));
        eval(s, skipws(p), bv, sizeof(bv));
        fs_copy(av, bv);
        return pc + 1;
    }
    if (kw_is(l, "listdir")) {
        char *p = skipws(l + 7);
        char path[SCRIPT_LINE_LEN];
        int n = 0;
        while (*p && !is_space_c(*p) && n < (int)sizeof(path) - 1) path[n++] = *p++;
        path[n] = 0;
        char vname[32];
        int k = 0;
        char *q = skipws(p);
        while (*q && is_name_c(*q) && k < 31) vname[k++] = *q++;
        vname[k] = 0;
        char pv[SCRIPT_LINE_LEN];
        eval(s, path, pv, sizeof(pv));
        static fs_dirent_t ents[64];
        int cnt = fs_list_dir(pv, ents, 64);
        static char lb[2048];
        int o = 0;
        if (cnt < 0) cnt = 0;
        for (int i = 0; i < cnt && o < (int)sizeof(lb) - 40; i++) {
            o += snprintf(lb + o, sizeof(lb) - (size_t)o, "%s%s\n",
                          ents[i].name, ents[i].type == 2 ? "/" : "");
        }
        lb[o < (int)sizeof(lb) - 1 ? o : (int)sizeof(lb) - 1] = 0;
        if (vname[0]) var_set(s, vname, lb);
        return pc + 1;
    }
    if (kw_is(l, "download")) {
        char *p = skipws(l + 8);
        char url[SCRIPT_LINE_LEN];
        int n = 0;
        while (*p && !is_space_c(*p) && n < (int)sizeof(url) - 1) url[n++] = *p++;
        url[n] = 0;
        char uv[SCRIPT_LINE_LEN], pv[SCRIPT_LINE_LEN];
        eval(s, url, uv, sizeof(uv));
        eval(s, skipws(p), pv, sizeof(pv));
        if (!net_link_up()) {
            var_set(s, "status", "network is down");
            if (s->building) out_text(s, "network is down");
        } else {
            static char dl[8192];
            int got = http_get(uv, dl, sizeof(dl) - 1);
            if (got > 0) {
                char m[SCRIPT_OUT_LEN];
                dl[got] = 0;
                fs_write_file(pv, dl, got);
                snprintf(m, sizeof(m), "saved %d bytes to %s", got, pv);
                var_set(s, "status", m);
                if (s->building) out_text(s, m);
            } else {
                const char *err = net_last_error();
                char m[SCRIPT_OUT_LEN];
                snprintf(m, sizeof(m), "download failed: %s", err ? err : "error");
                var_set(s, "status", m);
                if (s->building) out_text(s, m);
            }
        }
        return pc + 1;
    }
    if (kw_is(l, "run")) {
        /* run a shell command and capture its output into a variable */
        char *p = skipws(l + 3);
        char vname[32];
        int k = 0;
        char *q = skipws(p);
        while (*q && is_name_c(*q) && k < 31) vname[k++] = *q++;
        vname[k] = 0;
        char cmd[SCRIPT_LINE_LEN];
        eval(s, skipws(q), cmd, sizeof(cmd));
        if (vname[0]) {
            static char capbuf[4096];
            shell_capture(cmd, capbuf, sizeof(capbuf));
            var_set(s, vname, capbuf);
        }
        return pc + 1;
    }
    if (kw_is(l, "open")) {
        char pv[SCRIPT_LINE_LEN];
        eval(s, l + 4, pv, sizeof(pv));
        open_path(pv);
        return pc + 1;
    }
    if (kw_is(l, "browse")) {
        char pv[SCRIPT_LINE_LEN];
        eval(s, l + 6, pv, sizeof(pv));
        app_browser_open(pv);
        return pc + 1;
    }

    /* unknown: ignore quietly */
    return pc + 1;
}

/* ------------------------------------------------------------ interface */
void script_init(script_t *s)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->focus = -1;
    s->width = 460;
    s->height = 340;
}

void script_free(script_t *s)
{
    if (!s) return;
    if (s->src) kfree(s->src);
    s->src = NULL;
    s->nlines = 0;
}

int script_set_source(script_t *s, const char *src)
{
    int n;
    if (!s || !src) return -1;
    n = (int)strlen(src);
    s->src = kmalloc((uint32_t)n + 2);
    if (!s->src) return -1;
    memcpy(s->src, src, (size_t)n + 1);
    s->nlines = 0;
    {
        char *p = s->src;
        while (*p && s->nlines < SCRIPT_MAX_LINES) {
            char *eol = NULL;
            for (char *q = p; *q; q++) if (*q == '\n') { eol = q; break; }
            if (eol) *eol = 0;
            s->lines[s->nlines++] = p;
            if (!eol) break;
            p = eol + 1;
        }
    }
    return 0;
}

static void run_from(script_t *s, int start)
{
    int pc = start;
    int guard = 0;

    s->stop = 0;
    while (pc >= 0 && pc < s->nlines) {
        if (++guard > 40000) break;             /* runaway loop guard      */
        pc = exec_line(s, s->lines[pc], pc);
        if (s->stop) break;
    }
}

void script_build(script_t *s)
{
    s->building = 1;
    s->nwidgets = 0;
    s->next_y = 0;
    run_from(s, 0);
    s->building = 0;
}

void script_fire(script_t *s, const char *handler)
{
    int at;
    if (!s || !handler || !*handler) return;
    at = find_label(s, handler);
    if (at < 0) return;
    s->building = 0;
    run_from(s, at + 1);
}

int napp_clear_instance(script_t *s);   /* defined with the packages below */

/* --------------------------------------------------------- script window */
static void script_draw(window_t *w)
{
    script_t *s = (script_t *)w->data;
    int mx = 0, my = 0;
    if (!s) return;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);

    for (int i = 0; i < s->nwidgets; i++) {
        swidget_t *sw = &s->w[i];
        int wy = w->cy + 10 + sw->y;
        if (wy + sw->h > w->cy + w->ch - 4) break;
        int wx = w->cx + 14;
        int ww = w->cw - 28;
        if (ww < 40) ww = 40;

        switch (sw->kind) {
        case SW_TITLE:
            gfx_text(wx, wy + 4, sw->text, C_ACCENT, 1);
            break;
        case SW_LABEL:
            gfx_text(wx, wy + 3, sw->text, C_TEXT, 0);
            break;
        case SW_BUTTON: {
            int st = hit_rect(mx, my, wx, wy, ww, sw->h) ? 1 : 0;
            gui_button(wx, wy, ww, sw->h, sw->text, st);
            break;
        }
        case SW_FIELD: {
            const char *val = var_get(s, sw->text);
            gui_field(wx, wy, ww, sw->h, val, (int)strlen(val),
                      (i == s->focus) ? 1 : 0);
            break;
        }
        default:
            break;
        }
    }

    /* output area */
    int oy = w->cy + 10 + s->next_y + 6;
    for (int i = 0; i < s->nout; i++) {
        int ly = oy + i * (FONT_H + 2);
        if (ly + FONT_H > w->cy + w->ch - 2) break;
        gfx_text(w->cx + 14, ly, s->out[i], C_TEXT_DIM, 0);
    }
}

static void script_event(window_t *w, event_t *e)
{
    script_t *s = (script_t *)w->data;
    if (!s) return;

    if (e->type == EV_MOUSE_DOWN && e->button == 1) {
        for (int i = 0; i < s->nwidgets; i++) {
            swidget_t *sw = &s->w[i];
            int wy = w->cy + 10 + sw->y;
            int wx = w->cx + 14;
            int ww = w->cw - 28;
            if (!hit_rect(e->mx, e->my, wx, wy, ww, sw->h)) continue;

            if (sw->kind == SW_FIELD) {
                s->focus = i;
                win_invalidate(w);
                return;
            }
            if (sw->kind == SW_BUTTON && sw->target[0]) {
                s->focus = -1;
                script_fire(s, sw->target);
                /* rebuild so handler output and changed state appear */
                {
                    int keep_focus = -1;
                    (void)keep_focus;
                    s->nwidgets = 0;
                    s->nout = 0;
                    s->next_y = 0;
                    script_build(s);
                }
                win_invalidate(w);
                return;
            }
        }
        s->focus = -1;
        win_invalidate(w);
        return;
    }

    if (e->type == EV_KEY && s->focus >= 0 && s->focus < s->nwidgets) {
        swidget_t *sw = &s->w[s->focus];
        if (sw->kind != SW_FIELD) return;
        char cur[SCRIPT_LINE_LEN];
        strncpy(cur, var_get(s, sw->text), sizeof(cur) - 1);
        cur[sizeof(cur) - 1] = 0;
        int n = (int)strlen(cur);

        if (e->key == KEY_BACKSPACE) {
            if (n > 0) cur[n - 1] = 0;
            var_set(s, sw->text, cur);
            win_invalidate(w);
            return;
        }
        if (e->key == KEY_ENTER) { s->focus = -1; win_invalidate(w); return; }
        if (e->key >= 32 && e->key < 127 && n < SCRIPT_LINE_LEN - 2) {
            cur[n] = (char)e->key;
            cur[n + 1] = 0;
            var_set(s, sw->text, cur);
            win_invalidate(w);
        }
        return;
    }
}

static void script_destroy(window_t *w)
{
    script_t *s = (script_t *)w->data;
    if (!s) return;
    /* tell the package its instance is gone, so it can be opened again */
    napp_clear_instance(s);
    script_free(s);
    kfree(s);
    w->data = NULL;
}

/* ==================================================================== */
/*                        .napp package management                      */
/* ==================================================================== */
typedef struct {
    int   used;
    char  name[40];
    char  exec[32];
    char  comment[72];
    uint32_t color;
    int   icon;
    int   on_desktop;
    int   width, height;
    char *script;              /* body, kept for repeated launches        */
    script_t *rt;              /* the live instance, or NULL              */
    app_entry_t entry;
} napp_t;

static napp_t g_napps[MAX_NAPPS];

/* fixed trampolines: C has no closures, so each slot gets one */
static void napp_launch_0(void)  { napp_run(0);  }
static void napp_launch_1(void)  { napp_run(1);  }
static void napp_launch_2(void)  { napp_run(2);  }
static void napp_launch_3(void)  { napp_run(3);  }
static void napp_launch_4(void)  { napp_run(4);  }
static void napp_launch_5(void)  { napp_run(5);  }
static void napp_launch_6(void)  { napp_run(6);  }
static void napp_launch_7(void)  { napp_run(7);  }
static void napp_launch_8(void)  { napp_run(8);  }
static void napp_launch_9(void)  { napp_run(9);  }
static void napp_launch_10(void) { napp_run(10); }
static void napp_launch_11(void) { napp_run(11); }

static void (*const g_launchers[MAX_NAPPS])(void) = {
    napp_launch_0, napp_launch_1, napp_launch_2, napp_launch_3,
    napp_launch_4, napp_launch_5, napp_launch_6, napp_launch_7,
    napp_launch_8, napp_launch_9, napp_launch_10, napp_launch_11
};

int napp_clear_instance(script_t *s)
{
    for (int i = 0; i < MAX_NAPPS; i++) {
        if (g_napps[i].used && g_napps[i].rt == s) {
            g_napps[i].rt = NULL;
            return 1;
        }
    }
    return 0;
}

/* ---------------------------------------------------------- icon lookup */
static int icon_from_name(const char *n)
{
    static const struct { const char *k; int v; } map[] = {
        { "terminal", ICON_TERMINAL }, { "folder", ICON_FOLDER },
        { "home", ICON_HOME },         { "browser", ICON_BROWSER },
        { "editor", ICON_EDITOR },     { "calc", ICON_CALC },
        { "settings", ICON_SETTINGS }, { "monitor", ICON_MONITOR },
        { "game", ICON_GAME },         { "paint", ICON_PAINT },
        { "image", ICON_IMAGE },       { "clock", ICON_CLOCK },
        { "about", ICON_ABOUT },       { "notes", ICON_NOTES },
        { "trash", ICON_TRASH },       { "network", ICON_NETWORK },
        { "disk", ICON_DISK },         { "help", ICON_HELP },
        { "music", ICON_MUSIC },       { "none", ICON_NONE },
    };
    if (!n || !*n) return ICON_NONE;
    for (uint32_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcmp(n, map[i].k)) return map[i].v;
    return ICON_NONE;
}

/* parse 0xRRGGBB or #RRGGBB */
static uint32_t color_from_name(const char *s)
{
    uint32_t v = 0;
    int i = 0;
    if (!s || !*s) return 0xFF3DAEE9;
    if (s[0] == '#') i = 1;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) i = 2;
    for (int k = 0; k < 6; k++) {
        char c = s[i + k];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return 0xFF3DAEE9;
        v = (v << 4) | (uint32_t)d;
    }
    return 0xFF000000u | v;
}

/* ------------------------------------------------------------ parsing */
static int parse_package(const char *text, napp_t *out)
{
    const char *p = text;
    const char *body = NULL;
    int state = 0;                  /* 0 before any section               */
    char line[256];

    memset(out, 0, sizeof(*out));
    out->color = 0xFF3DAEE9;
    out->icon = ICON_NONE;
    out->on_desktop = 0;
    out->width = 460;
    out->height = 340;
    snprintf(out->exec, sizeof(out->exec), "app%d", 0);

    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n') eol++;
        int n = (int)(eol - p);
        if (n > 255) n = 255;
        memcpy(line, p, (size_t)n);
        line[n] = 0;
        if (n > 0 && line[n - 1] == '\r') line[n - 1] = 0;

        char *l = skipws(line);
        if (l[0] == '[') {
            if (!strncmp(l, "[NovaApp]", 9)) { state = 1; }
            else if (!strncmp(l, "[Script]", 8)) {
                state = 2;
                body = (*eol) ? eol + 1 : eol;
            } else state = 0;
        } else if (state == 1 && *l && l[0] != '#') {
            char *eq = NULL;
            for (char *q = l; *q; q++) if (*q == '=') { eq = q; break; }
            if (eq) {
                *eq = 0;
                char *key = l, *val = skipws(eq + 1);
                rtrim(key);
                rtrim(val);
                if (!strcmp(key, "Name")) strncpy(out->name, val, sizeof(out->name) - 1);
                else if (!strcmp(key, "Exec")) strncpy(out->exec, val, sizeof(out->exec) - 1);
                else if (!strcmp(key, "Comment")) strncpy(out->comment, val, sizeof(out->comment) - 1);
                else if (!strcmp(key, "Icon")) out->icon = icon_from_name(val);
                else if (!strcmp(key, "Color")) out->color = color_from_name(val);
                else if (!strcmp(key, "Desktop")) out->on_desktop = (val[0] == '1' || val[0] == 'y' || val[0] == 'Y');
                else if (!strcmp(key, "Width")) out->width = s_atoi(val);
                else if (!strcmp(key, "Height")) out->height = s_atoi(val);
            }
        }

        if (!*eol) break;
        if (state != 2) p = eol + 1;
        else break;                 /* everything after [Script] is body  */
    }

    if (!out->name[0]) return -1;
    if (!body) return -1;

    {
        int blen = (int)strlen(body);
        out->script = kmalloc((uint32_t)blen + 2);
        if (!out->script) return -1;
        memcpy(out->script, body, (size_t)blen + 1);
    }
    if (out->width < 260) out->width = 260;
    if (out->width > 900) out->width = 900;
    if (out->height < 180) out->height = 180;
    if (out->height > 700) out->height = 700;
    return 0;
}

/* --------------------------------------------------------- registration */
static void napp_register(int i)
{
    napp_t *a = &g_napps[i];
    a->entry.name = a->name;
    a->entry.exec = a->exec;
    a->entry.comment = a->comment;
    a->entry.color = a->color;
    a->entry.icon = a->icon;
    a->entry.on_desktop = a->on_desktop;
    a->entry.launch = g_launchers[i];
    app_register(&a->entry);
}

/* find a free slot, or one already holding the same app */
static int napp_slot(const char *name, const char *exec)
{
    for (int i = 0; i < MAX_NAPPS; i++) {
        if (!g_napps[i].used) continue;
        if ((name && !strcmp(g_napps[i].name, name)) ||
            (exec && !strcmp(g_napps[i].exec, exec)))
            return i;
    }
    for (int i = 0; i < MAX_NAPPS; i++)
        if (!g_napps[i].used) return i;
    return -1;
}

int napp_install_data(const char *data, int len, const char *hint)
{
    napp_t parsed;
    int slot;
    char name[40], exec[32];

    (void)len;
    (void)hint;
    if (!data) return 0;
    if (parse_package(data, &parsed) < 0) {
        if (parsed.script) kfree(parsed.script);
        return 0;
    }
    strncpy(name, parsed.name, sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    strncpy(exec, parsed.exec, sizeof(exec) - 1);
    exec[sizeof(exec) - 1] = 0;

    slot = napp_slot(name, exec);
    if (slot < 0) { kfree(parsed.script); return 0; }

    if (g_napps[slot].used) {
        /* replace an existing installation */
        app_unregister(g_napps[slot].name);
        if (g_napps[slot].script) kfree(g_napps[slot].script);
        g_napps[slot].used = 0;
    }

    g_napps[slot] = parsed;
    g_napps[slot].used = 1;
    g_napps[slot].rt = NULL;
    napp_register(slot);
    return 1;
}

int napp_install_path(const char *path)
{
    static char buf[16384];
    int n = fs_read_file(path, buf, sizeof(buf) - 1);
    if (n < 0) return 0;
    buf[n] = 0;
    return napp_install_data(buf, n, path);
}

int napp_uninstall(const char *name)
{
    for (int i = 0; i < MAX_NAPPS; i++) {
        if (!g_napps[i].used) continue;
        if (strcmp(g_napps[i].name, name) && strcmp(g_napps[i].exec, name)) continue;

        app_unregister(g_napps[i].name);
        if (g_napps[i].script) kfree(g_napps[i].script);
        memset(&g_napps[i], 0, sizeof(g_napps[i]));
        gui_invalidate_all();
        return 1;
    }
    return 0;
}

int napps_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_NAPPS; i++) if (g_napps[i].used) n++;
    return n;
}

int napps_list(char *out, int max)
{
    int pos = 0;
    if (!out || max < 4) return 0;
    out[0] = 0;
    for (int i = 0; i < MAX_NAPPS; i++) {
        if (!g_napps[i].used) continue;
        if (pos + 80 >= max) break;
        pos += snprintf(out + pos, (size_t)(max - pos), "%-20s %-16s %s\n",
                        g_napps[i].name, g_napps[i].exec, g_napps[i].comment);
    }
    return pos;
}

void napps_init(void)
{
    static fs_dirent_t ents[32];
    int cnt = fs_list_dir("/Applications", ents, 32);
    if (cnt < 0) return;
    for (int i = 0; i < cnt; i++) {
        int n = (int)strlen(ents[i].name);
        if (n < 6) continue;
        if (strcmp(ents[i].name + n - 5, ".napp")) continue;
        if (ents[i].type == 2) continue;
        {
            char path[300];
            snprintf(path, sizeof(path), "/Applications/%s", ents[i].name);
            napp_install_path(path);
        }
    }
}

/* ------------------------------------------------------------- launcher */
void napp_run(int index)
{
    napp_t *a;
    script_t *s;

    if (index < 0 || index >= MAX_NAPPS) return;
    a = &g_napps[index];
    if (!a->used) return;

    if (a->rt && a->rt->win) {          /* already open: bring it forward  */
        win_focus(a->rt->win);
        return;
    }

    s = (script_t *)kcalloc(1, sizeof(script_t));
    if (!s) return;
    script_init(s);
    if (script_set_source(s, a->script) < 0) { kfree(s); return; }
    s->width = a->width;
    s->height = a->height;
    strncpy(s->title, a->name, sizeof(s->title) - 1);

    script_build(s);

    {
        int h = s->next_y + s->nout * (FONT_H + 2) + 60;
        if (h < a->height) h = a->height;
        if (h > 720) h = 720;
        window_t *w = win_create(a->name, 130 + index * 18, 80 + index * 16,
                                 a->width, h, WIN_DECOR | WIN_RESIZE);
        if (!w) { script_free(s); kfree(s); return; }
        w->data = s;
        w->on_draw = script_draw;
        w->on_event = script_event;
        w->on_destroy = script_destroy;
        w->min_w = 260;
        w->min_h = 160;
        s->win = w;
        a->rt = s;
    }
}
