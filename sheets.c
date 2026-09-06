/* =============================================================================
 *  sheets.c — NovaSheets 电子表格
 *  NovaOS 1.0 (Breeze) 内置应用
 *
 *  设计取舍
 *  --------
 *  1. 稀疏存储：只用 char* 指针数组，空格子不占内容内存（26x200 指针 = 20 KiB）
 *  2. 不做值缓存：可见格约 170 个，实时求值足够快；省下 40 KiB 缓存数组
 *  3. CSV 交换格式：纯文本、体积小，规避 NovaFS 单文件 64 KiB 上限
 *  4. 自实现数值解析与格式化：不依赖 fmt_double / atof_simple 的具体行为
 *
 *  遵循手册约束
 *  ------------
 *  · 布局与命中测试共用 sheet_compute()，输出一律屏幕坐标（第 7.6 / 11.4 节）
 *  · 事件入口统一换算 scrx/scry，之后只比较屏幕坐标
 *  · on_draw 幂等且只读状态，所有状态变更发生在 on_event
 *  · 只使用手册第 6/7 章列出的内核 API
 * ============================================================================= */

#include "novaos.h"
#include "gui.h"
#include "fs.h"

/* =============================================================================
 * 1. 常量
 * ============================================================================= */

#define SHEET_ROWS      200          /* 最大行数 */
#define SHEET_COLS      26           /* A..Z */

#define CELL_RAW        56           /* 单元格原始内容上限（含 '\0'） */
#define EDIT_MAX        56           /* 编辑缓冲区大小 */
#define PATH_MAX        28           /* NovaFS 文件名上限 27 字符 + '\0' */
#define VIEW_MAX        40           /* 显示文本缓冲 */

#define COL_W           88
#define ROW_H           20
#define ROWHDR_W        46
#define COLHDR_H        20
#define TOOLBAR_H       32
#define EDITBAR_H       30
#define STATUSBAR_H     22
#define SCROLLBAR       12

#define BTN_COUNT       6
#define BTN_W           62
#define BTN_H           24

#define EVAL_MAX_DEPTH  16           /* 公式递归深度上限，防循环引用 */

/* 求值错误码 */
#define E_OK            0
#define E_DIV0          1
#define E_CIRC          2
#define E_REF           3
#define E_NAME          4
#define E_VALUE         5

/* =============================================================================
 * 2. 数据结构
 * ============================================================================= */

/* 工具栏按钮编号 */
#define B_OPEN      0
#define B_SAVE      1
#define B_SAVEAS    2
#define B_SUM       3
#define B_CLEAR     4
#define B_ABOUT     5

/* 滚动条拖动目标 */
#define DRAG_NONE   0
#define DRAG_VSB    1
#define DRAG_HSB    2
#define DRAG_CELL   3

/* 布局缓存：所有字段均为【屏幕坐标】，绘制与命中测试共用同一份结果 */
typedef struct {
    int win_cx, win_cy, win_cw, win_ch;

    int tb_x, tb_y, tb_w, tb_h;             /* 工具栏 */
    int nb_x, nb_y, nb_w, nb_h;             /* 名称框 */
    int eb_x, eb_y, eb_w, eb_h;             /* 编辑栏输入框 */
    int ch_x, ch_y, ch_w, ch_h;             /* 列头 */
    int rh_x, rh_y, rh_w, rh_h;             /* 行头 */
    int gd_x, gd_y, gd_w, gd_h;             /* 网格可视区 */
    int vsb_x, vsb_y, vsb_w, vsb_h;         /* 垂直滚动条 */
    int hsb_x, hsb_y, hs_w, hsb_h;          /* 水平滚动条 */
    int st_x, st_y, st_w, st_h;             /* 状态栏 */

    int btn_x[BTN_COUNT], btn_y;            /* 按钮矩形（宽高固定 BTN_W/H） */

    int cols_vis, rows_vis;                 /* 可视行列数 */
} slay_t;

typedef struct {
    /* ---- 数据（稀疏） ---- */
    char *cells[SHEET_ROWS][SHEET_COLS];

    /* ---- 选择与光标 ---- */
    int  cur_row, cur_col;              /* 当前单元格 */
    int  anc_row, anc_col;              /* 选区锚点 */
    int  sel_r0, sel_c0, sel_r1, sel_c1;/* 规范化后的选区 */

    /* ---- 滚动 ---- */
    int  scroll_row, scroll_col;

    /* ---- 编辑 ---- */
    int  editing;
    char edit_buf[EDIT_MAX];
    int  edit_len, edit_pos;

    /* ---- 交互状态 ---- */
    int  hover_btn, pressed_btn;
    int  drag_mode;
    int  drag_start;                    /* 滚动条拖动起始像素/起始位置 */

    /* ---- 文件 ---- */
    char path[PATH_MAX];
    int  dirty;

    /* ---- 统计（惰性计算） ---- */
    int  stats_dirty;
    int  st_count;
    double st_sum, st_min, st_max;

    /* ---- 求值防循环（位图，堆上） ---- */
    uint32_t visiting[(SHEET_ROWS * SHEET_COLS + 31) / 32];
} sheet_t;

/* =============================================================================
 * 3. 工具函数
 * ============================================================================= */

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int iclamp(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double d_abs(double x) { return x < 0.0 ? -x : x; }

/* 向下取整。表格数值不会超出 int 范围，超出时原样返回避免未定义行为 */
static double d_floor(double x) {
    double t;
    if (x >= 2.0e9 || x <= -2.0e9) return x;
    t = (double)(int)x;                 /* 向零取整 */
    if (x >= 0.0) return t;
    return (t == x) ? x : t - 1.0;
}

/* 10 的整数次幂，n 限制在 0..9 */
static double d_pow10(int n) {
    double r = 1.0;
    int i;
    if (n < 0) n = 0;
    if (n > 9) n = 9;
    for (i = 0; i < n; i++) r *= 10.0;
    return r;
}

/* 严格数值解析：必须整串可解析才返回 1，不依赖 atof_simple 的具体行为 */
static int parse_num(const char *s, double *out) {
    double v = 0.0, frac = 0.1, sign = 1.0;
    int digits = 0, i = 0, state = 0;   /* 0 整数 1 小数 2 指数 */
    int esign = 1, eval = 0;
    if (!s) return 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (s[i] == '+' || s[i] == '-') {
        if (s[i] == '-') sign = -1.0;
        i++;
    }
    while (s[i]) {
        if (s[i] >= '0' && s[i] <= '9') {
            digits++;
            if (state == 0)      v = v * 10.0 + (s[i] - '0');
            else if (state == 1) { v += (s[i] - '0') * frac; frac *= 0.1; }
            else                 eval = eval * 10 + (s[i] - '0');
        } else if (s[i] == '.' && state == 0) {
            state = 1;
        } else if ((s[i] == 'e' || s[i] == 'E') && state != 2 && digits > 0) {
            state = 2; esign = 1; eval = 0;
            if (s[i + 1] == '+' || s[i + 1] == '-') {
                if (s[i + 1] == '-') esign = -1;
                i++;
            }
        } else break;
        i++;
    }
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (!digits || s[i]) return 0;
    v *= sign;
    if (state == 2) {
        int k;
        double p = 1.0;
        for (k = 0; k < eval; k++) p *= 10.0;
        v = esign > 0 ? v * p : v / p;
    }
    if (out) *out = v;
    return 1;
}

/* 数字格式化：整数不带小数点，否则最多 6 位小数并去掉尾随 0。
   逐位拆分整数与小数，全程不放大到 long —— 32 位下 long 只有 4 字节，
   放大 1e6 会溢出。超出 2^31 的数值输出 #NUM! 以保证行为可预测。 */
static void fmt_num(double v, char *buf, int max) {
    double av, ip, fp;
    char ibuf[32], fbuf[16];
    int neg = 0, n = 0, fn = 0, i;

    if (v != v) { snprintf(buf, max, "#NUM!"); return; }          /* NaN */
    if (v > 2.147483647e9 || v < -2.147483648e9) {
        snprintf(buf, max, "#NUM!"); return;
    }

    if (v < 0.0) { neg = 1; av = -v; } else av = v;

    av += 0.5e-6;                       /* 四舍五入到 6 位小数 */
    ip = d_floor(av);
    fp = av - ip;
    if (fp >= 1.0) { ip += 1.0; fp -= 1.0; }

    /* 整数部分 */
    if (ip < 1.0) ibuf[n++] = '0';
    while (ip >= 1.0 && n < 24) {
        double d = ip - d_floor(ip / 10.0) * 10.0;
        int digit = (int)(d + 0.5);
        if (digit > 9) digit = 9;
        ibuf[n++] = (char)('0' + digit);
        ip = d_floor(ip / 10.0);
    }
    ibuf[n] = '\0';
    for (i = 0; i < n / 2; i++) {
        char t = ibuf[i]; ibuf[i] = ibuf[n - 1 - i]; ibuf[n - 1 - i] = t;
    }

    /* 小数部分 */
    if (fp > 1e-9) {
        for (i = 0; i < 6; i++) {
            int digit;
            fp *= 10.0;
            digit = (int)d_floor(fp);
            if (digit > 9) digit = 9;
            if (digit < 0) digit = 0;
            fbuf[fn++] = (char)('0' + digit);
            fp -= digit;
        }
        while (fn > 0 && fbuf[fn - 1] == '0') fn--;
    }
    fbuf[fn] = '\0';

    if (fn > 0) {
        if (neg) snprintf(buf, max, "-%s.%s", ibuf, fbuf);
        else     snprintf(buf, max, "%s.%s", ibuf, fbuf);
    } else {
        if (neg) snprintf(buf, max, "-%s", ibuf);
        else     snprintf(buf, max, "%s", ibuf);
    }
}

static const char *err_text(int e) {
    switch (e) {
        case E_DIV0: return "#DIV/0!";
        case E_CIRC: return "#CIRC!";
        case E_REF:  return "#REF!";
        case E_NAME: return "#NAME?";
        case E_VALUE:return "#VALUE!";
        default:     return "";
    }
}

/* 列名：0 -> "A" .. 25 -> "Z" */
static void col_name(int c, char *out) {
    out[0] = (char)('A' + c);
    out[1] = '\0';
}

static void cell_name(int r, int c, char *out) {
    char cn[4];
    col_name(c, cn);
    snprintf(out, 8, "%s%d", cn, r + 1);
}

/* 解析 "A1" -> r=0,c=0；返回 0 失败 */
static int parse_ref(const char *s, int *r, int *c) {
    int col = -1, row = 0, i = 0;
    if (!s) return 0;
    if (s[0] == '$') i++;
    if (s[i] >= 'A' && s[i] <= 'Z') { col = s[i] - 'A'; i++; }
    else if (s[i] >= 'a' && s[i] <= 'z') { col = s[i] - 'a'; i++; }
    else return 0;
    if (s[i] == '$') i++;
    if (s[i] < '0' || s[i] > '9') return 0;
    while (s[i] >= '0' && s[i] <= '9') {
        row = row * 10 + (s[i] - '0');
        if (row > 65535) return 0;
        i++;
    }
    row--;
    if (col < 0 || col >= SHEET_COLS || row < 0 || row >= SHEET_ROWS) return 0;
    if (r) *r = row;
    if (c) *c = col;
    return 1;
}

/* =============================================================================
 * 4. 单元格存取
 * ============================================================================= */

static const char *cell_raw(sheet_t *s, int r, int c) {
    if (!s || r < 0 || r >= SHEET_ROWS || c < 0 || c >= SHEET_COLS) return NULL;
    return s->cells[r][c];
}

static int cell_set(sheet_t *s, int r, int c, const char *text) {
    char *p, *nd;
    if (!s || r < 0 || r >= SHEET_ROWS || c < 0 || c >= SHEET_COLS) return 0;
    if (!text || !text[0]) {
        if (s->cells[r][c]) { kfree(s->cells[r][c]); s->cells[r][c] = NULL; }
        s->stats_dirty = 1;
        s->dirty = 1;
        return 1;
    }
    p = s->cells[r][c];
    if (p && (int)strlen(text) < CELL_RAW) {
        snprintf(p, CELL_RAW, "%s", text);
    } else {
        nd = (char *)kmalloc(CELL_RAW);
        if (!nd) return 0;
        snprintf(nd, CELL_RAW, "%s", text);
        if (p) kfree(p);
        s->cells[r][c] = nd;
    }
    s->stats_dirty = 1;
    s->dirty = 1;
    return 1;
}

static void sheet_clear_all(sheet_t *s) {
    int r, c;
    if (!s) return;
    for (r = 0; r < SHEET_ROWS; r++)
        for (c = 0; c < SHEET_COLS; c++)
            if (s->cells[r][c]) { kfree(s->cells[r][c]); s->cells[r][c] = NULL; }
    s->stats_dirty = 1;
    s->dirty = 1;
}

/* =============================================================================
 * 5. 公式求值（递归下降）
 * ============================================================================= */

typedef struct {
    sheet_t *sh;
    const char *p;
    int depth;
    int err;
} parser_t;

static double p_expr(parser_t *ps);
static int    eval_cell(sheet_t *s, int r, int c, double *out, int depth);

static void skip_ws(parser_t *ps) {
    while (*ps->p == ' ' || *ps->p == '\t') ps->p++;
}

/* 读取标识符（函数名）：写入 out 并把解析位置推进到标识符之后 */
static int read_ident(parser_t *ps, char *out, int max) {
    int n = 0;
    while (n < max - 1) {
        char ch = ps->p[n];
        if (isalnum((int)(unsigned char)ch) || ch == '_' || ch == '.') {
            out[n] = ch;
            n++;
        } else break;
    }
    out[n] = '\0';
    ps->p += n;
    return n;
}

/* 范围聚合：op 0=SUM 1=AVG 2=MAX 3=MIN 4=COUNT */
static double range_agg(sheet_t *s, int r0, int c0, int r1, int c1,
                        int op, int *err)
{
    int r, c, n = 0;
    double acc = 0.0;
    int rr0 = imin(r0, r1), rr1 = imax(r0, r1);
    int cc0 = imin(c0, c1), cc1 = imax(c0, c1);

    if (rr1 - rr0 > SHEET_ROWS) rr1 = rr0 + SHEET_ROWS;   /* 防超大范围卡死 */
    if (cc1 - cc0 > SHEET_COLS) cc1 = cc0 + SHEET_COLS;

    for (r = rr0; r <= rr1; r++) {
        for (c = cc0; c <= cc1; c++) {
            const char *raw = cell_raw(s, r, c);
            double v;
            if (!raw || !raw[0]) continue;

            if (raw[0] == '=') {
                int e = eval_cell(s, r, c, &v, 0);       /* 递归求值公式格 */
                if (e) { if (err) *err = e; return 0.0; }
            } else if (!parse_num(raw, &v)) {
                continue;                                /* 文本不参与统计 */
            }

            n++;
            if (op == 0 || op == 1) acc += v;                            /* SUM/AVG */
            else if (op == 2) { if (n == 1 || v > acc) acc = v; }        /* MAX */
            else if (op == 3) { if (n == 1 || v < acc) acc = v; }        /* MIN */
        }
    }
    if (op == 1) return n ? acc / (double)n : 0.0;
    if (op == 4) return (double)n;
    return acc;
}

/* 扫描一个单元格引用，成功返回结束位置，失败返回 NULL */
static const char *scan_ref(const char *p, int *r, int *c) {
    char buf[24];
    int n = 0;
    while (n < 20) {
        char ch = *p;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '$') {
            buf[n++] = ch; p++;
        } else break;
    }
    buf[n] = '\0';
    if (!parse_ref(buf, r, c)) return NULL;
    return p;
}

static double p_primary(parser_t *ps) {
    double v;
    skip_ws(ps);

    /* 括号 */
    if (*ps->p == '(') {
        ps->p++;
        v = p_expr(ps);
        skip_ws(ps);
        if (*ps->p == ')') ps->p++;
        else ps->err = E_VALUE;
        return v;
    }
    /* 一元正负 */
    if (*ps->p == '-') { ps->p++; return -p_primary(ps); }
    if (*ps->p == '+') { ps->p++; return p_primary(ps); }

    /* 数字 */
    if ((*ps->p >= '0' && *ps->p <= '9') || *ps->p == '.') {
        char num[40];
        int n = 0;
        while (n < 39 && (
               (*ps->p >= '0' && *ps->p <= '9') || *ps->p == '.' ||
                *ps->p == 'e' || *ps->p == 'E' ||
               ((*ps->p == '+' || *ps->p == '-') && n > 0 &&
                (ps->p[-1] == 'e' || ps->p[-1] == 'E')))) {
            num[n++] = *ps->p++;
        }
        num[n] = '\0';
        if (!parse_num(num, &v)) { ps->err = E_VALUE; return 0.0; }
        return v;
    }

    /* 字符串字面量：数值上下文中按 0 处理 */
    if (*ps->p == '"') {
        ps->p++;
        while (*ps->p && *ps->p != '"') ps->p++;
        if (*ps->p == '"') ps->p++;
        return 0.0;
    }

    /* 标识符：单元格引用或函数调用 */
    if (isalpha((int)(unsigned char)*ps->p) || *ps->p == '$') {
        const char *save = ps->p;
        const char *q;
        int r0 = 0, c0 = 0;

        /* --- 单元格引用（可带范围，范围在此处取左上角值） --- */
        q = scan_ref(save, &r0, &c0);
        if (q) {
            double cv;
            int e;
            ps->p = q;
            skip_ws(ps);
            if (*ps->p == ':') {
                int r1 = 0, c1 = 0;
                const char *q2 = scan_ref(ps->p + 1, &r1, &c1);
                if (!q2) { ps->err = E_REF; return 0.0; }
                ps->p = q2;
            }
            e = eval_cell(ps->sh, r0, c0, &cv, ps->depth + 1);
            if (e) { ps->err = e; return 0.0; }
            return cv;
        }

        /* --- 函数调用 --- */
        {
            char ident[16], up[16];
            int i, op = -1, argc = 0;
            double args[8];

            read_ident(ps, ident, sizeof(ident));
            for (i = 0; ident[i]; i++) up[i] = toupper(ident[i]);
            up[i] = '\0';

            skip_ws(ps);
            if (*ps->p != '(') { ps->err = E_NAME; return 0.0; }

            if (!strcmp(up, "SUM"))                                  op = 0;
            else if (!strcmp(up, "AVERAGE") || !strcmp(up, "AVG"))   op = 1;
            else if (!strcmp(up, "MAX"))                             op = 2;
            else if (!strcmp(up, "MIN"))                             op = 3;
            else if (!strcmp(up, "COUNT"))                           op = 4;

            ps->p++;

            if (op >= 0) {
                const char *save2 = ps->p;
                int rr0 = 0, cc0 = 0, rr1 = 0, cc1 = 0, isrange = 0;
                const char *q1 = scan_ref(save2, &rr0, &cc0);
                const char *qend = NULL;
                if (q1) {
                    const char *q2 = q1;
                    while (*q2 == ' ' || *q2 == '\t') q2++;
                    if (*q2 == ':') {
                        const char *q4 = scan_ref(q2 + 1, &rr1, &cc1);
                        if (q4) { qend = q4; isrange = 1; }
                    } else if (*q2 == ',' || *q2 == ')') {
                        rr1 = rr0; cc1 = cc0;
                        qend = q2; isrange = 1;
                    }
                }
                if (isrange) {
                    ps->p = qend;
                    skip_ws(ps);
                    if (*ps->p == ')') {
                        ps->p++;
                        return range_agg(ps->sh, rr0, cc0, rr1, cc1, op, &ps->err);
                    }
                    if (*ps->p == ',') {
                        /* 混合参数 SUM(A1:A3,10)：范围结果再累加后续表达式 */
                        double acc = range_agg(ps->sh, rr0, cc0, rr1, cc1, op, &ps->err);
                        while (*ps->p == ',') {
                            ps->p++;
                            acc += p_expr(ps);
                            skip_ws(ps);
                        }
                        if (*ps->p == ')') ps->p++;
                        else ps->err = E_VALUE;
                        return acc;
                    }
                    ps->err = E_VALUE;
                    return 0.0;
                }
                ps->p = save2;          /* 不是范围，回退到普通参数解析 */
            }

            /* 普通参数列表 */
            while (argc < 8) {
                skip_ws(ps);
                if (*ps->p == ')') break;
                args[argc++] = p_expr(ps);
                skip_ws(ps);
                if (*ps->p == ',') { ps->p++; continue; }
                break;
            }
            skip_ws(ps);
            if (*ps->p == ')') ps->p++;
            else ps->err = E_VALUE;

            if (!ps->err) {
                if (!strcmp(up, "ABS")) {
                    if (argc == 1) return d_abs(args[0]);
                    ps->err = E_VALUE; return 0.0;
                }
                if (!strcmp(up, "INT")) {
                    if (argc == 1) return d_floor(args[0]);
                    ps->err = E_VALUE; return 0.0;
                }
                if (!strcmp(up, "SQRT")) {
                    if (argc == 1) {
                        if (args[0] < 0.0) { ps->err = E_VALUE; return 0.0; }
                        return sqrt_val(args[0]);
                    }
                    ps->err = E_VALUE; return 0.0;
                }
                if (!strcmp(up, "ROUND")) {
                    if (argc >= 1 && argc <= 2) {
                        int d = (argc == 2) ? (int)args[1] : 0;
                        double p10;
                        if (d < 0) d = 0;
                        if (d > 9) d = 9;
                        p10 = d_pow10(d);
                        return d_floor(args[0] * p10 + 0.5) / p10;
                    }
                    ps->err = E_VALUE; return 0.0;
                }
                if (!strcmp(up, "IF")) {
                    if (argc == 2) return args[0] != 0.0 ? args[1] : 0.0;
                    if (argc == 3) return args[0] != 0.0 ? args[1] : args[2];
                    ps->err = E_VALUE; return 0.0;
                }
                if (!strcmp(up, "SIN")) {
                    if (argc == 1) return sin_rad(args[0]);
                    ps->err = E_VALUE; return 0.0;
                }
                if (!strcmp(up, "COS")) {
                    if (argc == 1) return cos_rad(args[0]);
                    ps->err = E_VALUE; return 0.0;
                }
                if (!strcmp(up, "SUM")) {
                    double acc = 0.0; int k;
                    for (k = 0; k < argc; k++) acc += args[k];
                    return acc;
                }
                if (!strcmp(up, "AVERAGE") || !strcmp(up, "AVG")) {
                    double acc = 0.0; int k;
                    if (!argc) return 0.0;
                    for (k = 0; k < argc; k++) acc += args[k];
                    return acc / (double)argc;
                }
                if (!strcmp(up, "MAX")) {
                    double m = 0.0; int k;
                    if (!argc) return 0.0;
                    for (k = 0; k < argc; k++) if (k == 0 || args[k] > m) m = args[k];
                    return m;
                }
                if (!strcmp(up, "MIN")) {
                    double m = 0.0; int k;
                    if (!argc) return 0.0;
                    for (k = 0; k < argc; k++) if (k == 0 || args[k] < m) m = args[k];
                    return m;
                }
                if (!strcmp(up, "COUNT")) return (double)argc;
            }

            ps->err = ps->err ? ps->err : E_NAME;
            return 0.0;
        }
    }

    ps->err = E_VALUE;
    return 0.0;
}

/* 幂运算（整数指数） */
static double p_power(parser_t *ps) {
    double base = p_primary(ps);
    for (;;) {
        skip_ws(ps);
        if (*ps->p == '^') {
            double ex, r = 1.0;
            int k, n;
            ps->p++;
            ex = p_primary(ps);
            n = (int)ex;
            if (ex < 0.0) { r = 1.0; n = -n; for (k = 0; k < n; k++) r *= base; return 1.0 / r; }
            for (k = 0; k < n; k++) r *= base;
            base = r;
            continue;
        }
        break;
    }
    return base;
}

static double p_term(parser_t *ps) {
    double v = p_power(ps);
    for (;;) {
        skip_ws(ps);
        if (*ps->p == '*') { ps->p++; v *= p_power(ps); continue; }
        if (*ps->p == '/') {
            double d;
            ps->p++;
            d = p_power(ps);
            if (d == 0.0) { ps->err = E_DIV0; return 0.0; }
            v /= d;
            continue;
        }
        if (*ps->p == '%') {
            double d;
            ps->p++;
            d = p_power(ps);
            if (d == 0.0) { ps->err = E_DIV0; return 0.0; }
            {
                double q = d_floor(v / d);
                v = v - q * d;
            }
            continue;
        }
        break;
    }
    return v;
}

static double p_expr(parser_t *ps) {
    double v = p_term(ps);
    for (;;) {
        skip_ws(ps);
        if (*ps->p == '+') { ps->p++; v += p_term(ps); continue; }
        if (*ps->p == '-') { ps->p++; v -= p_term(ps); continue; }
        break;
    }
    /* 比较运算：返回 1 / 0 */
    skip_ws(ps);
    if (*ps->p == '<' || *ps->p == '>' || *ps->p == '=') {
        int op = 0;
        if (*ps->p == '<') { op = 1; ps->p++; if (*ps->p == '=') { op = 4; ps->p++; } }
        else if (*ps->p == '>') { op = 2; ps->p++; if (*ps->p == '=') { op = 5; ps->p++; } }
        else { op = 3; ps->p++; }
        {
            double b = p_term(ps);
            if (op == 1) return v <  b ? 1.0 : 0.0;
            if (op == 2) return v >  b ? 1.0 : 0.0;
            if (op == 3) return v == b ? 1.0 : 0.0;
            if (op == 4) return v <= b ? 1.0 : 0.0;
            if (op == 5) return v >= b ? 1.0 : 0.0;
        }
    }
    return v;
}

/* 求值一个单元格；返回错误码，0 表示成功 */
static int eval_cell(sheet_t *s, int r, int c, double *out, int depth) {
    const char *raw;
    parser_t ps;
    double v;
    uint32_t mask;
    int idx;

    if (!s || r < 0 || r >= SHEET_ROWS || c < 0 || c >= SHEET_COLS) return E_REF;
    raw = s->cells[r][c];

    if (!raw || !raw[0]) { if (out) *out = 0.0; return E_OK; }
    if (raw[0] != '=') {
        if (parse_num(raw, &v)) { if (out) *out = v; return E_OK; }
        if (out) *out = 0.0;
        return E_OK;                 /* 文本在数值上下文中按 0 处理 */
    }

    if (depth > EVAL_MAX_DEPTH) return E_CIRC;

    idx = r * SHEET_COLS + c;
    mask = 1u << (idx & 31);
    if (s->visiting[idx >> 5] & mask) return E_CIRC;
    s->visiting[idx >> 5] |= mask;

    ps.sh = s; ps.p = raw + 1; ps.depth = depth; ps.err = 0;
    v = p_expr(&ps);
    skip_ws(&ps);
    if (*ps.p && !ps.err) ps.err = E_VALUE;

    s->visiting[idx >> 5] &= ~mask;

    if (ps.err) return ps.err;
    if (out) *out = v;
    return E_OK;
}

/* 取单元格显示文本。depth 用于防止纯引用链无限递归 */
static void cell_display(sheet_t *s, int r, int c, char *buf, int max, int depth) {
    const char *raw = cell_raw(s, r, c);
    if (!raw || !raw[0]) { buf[0] = '\0'; return; }

    if (raw[0] == '=') {
        int rr = 0, cc = 0;
        const char *q;
        double v;
        int e;

        if (depth > 8) { snprintf(buf, max, "%s", err_text(E_CIRC)); return; }

        /* 形如 "=A1" 的纯引用：透传被引用格的内容，使文本也能被引用 */
        q = scan_ref(raw + 1, &rr, &cc);
        if (q && *q == '\0') {
            cell_display(s, rr, cc, buf, max, depth + 1);
            return;
        }

        e = eval_cell(s, r, c, &v, 0);
        if (e) snprintf(buf, max, "%s", err_text(e));
        else   fmt_num(v, buf, max);
        return;
    }
    snprintf(buf, max, "%s", raw);
}

/* 该格是否为数值（用于右对齐） */
static int cell_is_number(sheet_t *s, int r, int c, int depth) {
    const char *raw = cell_raw(s, r, c);
    const char *q;
    int rr = 0, cc = 0;

    if (!raw || !raw[0]) return 0;
    if (raw[0] != '=') {
        double v;
        return parse_num(raw, &v);
    }
    if (depth > 8) return 0;
    /* 纯引用以被引用格的类型为准，其余公式结果一律按数值右对齐 */
    q = scan_ref(raw + 1, &rr, &cc);
    if (q && *q == '\0') return cell_is_number(s, rr, cc, depth + 1);
    return 1;
}

/* =============================================================================
 * 6. 选区统计
 * ============================================================================= */

static void norm_sel(sheet_t *s) {
    s->sel_r0 = imin(s->cur_row, s->anc_row);
    s->sel_r1 = imax(s->cur_row, s->anc_row);
    s->sel_c0 = imin(s->cur_col, s->anc_col);
    s->sel_c1 = imax(s->cur_col, s->anc_col);
}

static void calc_stats(sheet_t *s) {
    int r, c, n = 0;
    double sum = 0.0, mn = 0.0, mx = 0.0;
    if (!s) return;
    for (r = s->sel_r0; r <= s->sel_r1 && r < SHEET_ROWS; r++) {
        for (c = s->sel_c0; c <= s->sel_c1 && c < SHEET_COLS; c++) {
            const char *raw = cell_raw(s, r, c);
            double v;
            if (!raw || !raw[0]) continue;
            if (raw[0] == '=') {
                int e = eval_cell(s, r, c, &v, 0);
                if (e) continue;
            } else if (!parse_num(raw, &v)) continue;
            n++;
            sum += v;
            if (n == 1) { mn = v; mx = v; }
            else { if (v < mn) mn = v; if (v > mx) mx = v; }
        }
    }
    s->st_count = n;
    s->st_sum = sum;
    s->st_min = mn;
    s->st_max = mx;
    s->stats_dirty = 0;
}

/* =============================================================================
 * 7. 布局计算 —— 绘制与命中测试共用的唯一来源（屏幕坐标）
 * ============================================================================= */

static void sheet_compute(window_t *w, sheet_t *s, slay_t *L) {
    int x, y, cw, ch, i;
    win_layout(w);
    x = w->cx; y = w->cy; cw = w->cw; ch = w->ch;
    if (cw < 0) cw = 0;
    if (ch < 0) ch = 0;

    L->win_cx = x; L->win_cy = y; L->win_cw = cw; L->win_ch = ch;

    L->tb_x = x;      L->tb_y = y;
    L->tb_w = cw;     L->tb_h = TOOLBAR_H;

    L->nb_x = x + 6;
    L->nb_y = y + TOOLBAR_H + 4;
    L->nb_w = 62;
    L->nb_h = EDITBAR_H - 8;

    L->eb_x = L->nb_x + L->nb_w + 4;
    L->eb_y = L->nb_y;
    L->eb_w = cw - 12 - L->nb_w - 4;
    L->eb_h = L->nb_h;
    if (L->eb_w < 40) L->eb_w = 40;

    L->ch_x = x + ROWHDR_W;
    L->ch_y = y + TOOLBAR_H + EDITBAR_H;
    L->ch_w = cw - ROWHDR_W - SCROLLBAR;
    L->ch_h = COLHDR_H;
    if (L->ch_w < 0) L->ch_w = 0;

    L->rh_x = x;
    L->rh_y = L->ch_y + COLHDR_H;
    L->rh_w = ROWHDR_W;
    L->rh_h = ch - TOOLBAR_H - EDITBAR_H - COLHDR_H - SCROLLBAR - STATUSBAR_H;
    if (L->rh_h < 0) L->rh_h = 0;

    L->gd_x = x + ROWHDR_W;
    L->gd_y = L->rh_y;
    L->gd_w = cw - ROWHDR_W - SCROLLBAR;
    L->gd_h = L->rh_h;
    if (L->gd_w < 0) L->gd_w = 0;

    L->vsb_x = x + cw - SCROLLBAR;
    L->vsb_y = L->ch_y;
    L->vsb_w = SCROLLBAR;
    L->vsb_h = L->ch_h + L->gd_h;

    L->hsb_x = x;
    L->hsb_y = L->gd_y + L->gd_h;
    L->hs_w  = cw - SCROLLBAR;
    L->hsb_h = SCROLLBAR;
    if (L->hs_w < 0) L->hs_w = 0;

    L->st_x = x;
    L->st_y = L->hsb_y + SCROLLBAR;
    L->st_w = cw;
    L->st_h = STATUSBAR_H;

    L->btn_y = y + (TOOLBAR_H - BTN_H) / 2;
    for (i = 0; i < BTN_COUNT; i++)
        L->btn_x[i] = x + 6 + i * (BTN_W + 4);

    L->cols_vis = L->gd_w / COL_W;
    L->rows_vis = L->gd_h / ROW_H;
    if (L->cols_vis < 1) L->cols_vis = 1;
    if (L->rows_vis < 1) L->rows_vis = 1;

    /* 滚动位置夹紧 */
    if (!s) return;
    s->scroll_col = iclamp(s->scroll_col, 0, imax(0, SHEET_COLS - L->cols_vis));
    s->scroll_row = iclamp(s->scroll_row, 0, imax(0, SHEET_ROWS - L->rows_vis));
}

/* 屏幕坐标 -> 单元格；命中返回 1 */
static int hit_grid(const slay_t *L, const sheet_t *s, int x, int y,
                    int *row, int *col)
{
    int cc, rr;
    if (!hit_rect(x, y, L->gd_x, L->gd_y, L->gd_w, L->gd_h)) return 0;
    cc = s->scroll_col + (x - L->gd_x) / COL_W;
    rr = s->scroll_row + (y - L->gd_y) / ROW_H;
    if (cc < 0 || cc >= SHEET_COLS || rr < 0 || rr >= SHEET_ROWS) return 0;
    *row = rr; *col = cc;
    return 1;
}

static void scroll_to_visible(sheet_t *s, const slay_t *L, int r, int c) {
    if (c < s->scroll_col) s->scroll_col = c;
    if (c > s->scroll_col + L->cols_vis - 1) s->scroll_col = c - L->cols_vis + 1;
    if (r < s->scroll_row) s->scroll_row = r;
    if (r > s->scroll_row + L->rows_vis - 1) s->scroll_row = r - L->rows_vis + 1;
    s->scroll_col = iclamp(s->scroll_col, 0, imax(0, SHEET_COLS - L->cols_vis));
    s->scroll_row = iclamp(s->scroll_row, 0, imax(0, SHEET_ROWS - L->rows_vis));
}

/* =============================================================================
 * 8. 文件：CSV 读写
 * ============================================================================= */

static void csv_emit(char *out, int cap, int *len, char ch) {
    if (out && *len < cap - 1) out[*len] = ch;
    (*len)++;
}

/* 序列化为 CSV。out 为 NULL 时只返回所需字节数（不含结尾 '\0'） */
static int csv_build(sheet_t *s, char *out, int cap) {
    int len = 0, r, c, last_row = -1;

    for (r = 0; r < SHEET_ROWS; r++) {
        for (c = 0; c < SHEET_COLS; c++) {
            const char *raw = cell_raw(s, r, c);
            if (raw && raw[0]) { last_row = r; break; }
        }
    }

    for (r = 0; r <= last_row; r++) {
        for (c = 0; c < SHEET_COLS; c++) {
            const char *raw = cell_raw(s, r, c);
            int need_quote, i;
            if (c > 0) csv_emit(out, cap, &len, ',');
            if (!raw || !raw[0]) continue;
            need_quote = (strchr(raw, ',') != NULL || strchr(raw, '"') != NULL ||
                          raw[0] == ' ' || raw[(int)strlen(raw) - 1] == ' ');
            if (need_quote) csv_emit(out, cap, &len, '"');
            for (i = 0; raw[i]; i++) {
                if (need_quote && raw[i] == '"') csv_emit(out, cap, &len, '"');
                csv_emit(out, cap, &len, raw[i]);
            }
            if (need_quote) csv_emit(out, cap, &len, '"');
        }
        csv_emit(out, cap, &len, '\n');
    }
    if (out && cap > 0) {
        int t = (len < cap) ? len : cap - 1;
        out[t] = '\0';
    }
    return len;
}

static int csv_load(sheet_t *s, const char *text) {
    int r = 0, c = 0, i = 0, in_quote = 0;
    char field[CELL_RAW];
    int flen = 0;

    if (!s || !text) return 0;
    sheet_clear_all(s);

    while (text[i]) {
        char ch = text[i];

        if (in_quote) {
            if (ch == '"') {
                if (text[i + 1] == '"') {
                    if (flen < CELL_RAW - 1) field[flen++] = '"';
                    i += 2;
                    continue;
                }
                in_quote = 0;
                i++;
                continue;
            }
            if (flen < CELL_RAW - 1) field[flen++] = ch;
            i++;
            continue;
        }

        if (ch == '"' && flen == 0) { in_quote = 1; i++; continue; }
        if (ch == ',') {
            field[flen] = '\0';
            if (r < SHEET_ROWS && c < SHEET_COLS) cell_set(s, r, c, field);
            c++; flen = 0; i++;
            continue;
        }
        if (ch == '\r') { i++; continue; }
        if (ch == '\n') {
            field[flen] = '\0';
            if (r < SHEET_ROWS && c < SHEET_COLS) cell_set(s, r, c, field);
            r++; c = 0; flen = 0; i++;
            if (r >= SHEET_ROWS) break;
            continue;
        }
        if (flen < CELL_RAW - 1) field[flen++] = ch;
        i++;
    }
    if (flen > 0 || (r < SHEET_ROWS && c > 0)) {
        field[flen] = '\0';
        if (r < SHEET_ROWS && c < SHEET_COLS) cell_set(s, r, c, field);
    }
    s->dirty = 0;
    s->stats_dirty = 1;
    return 1;
}

/* =============================================================================
 * 9. 文件动作
 * ============================================================================= */

static void update_title(window_t *w, sheet_t *s) {
    char t[80];
    if (s->dirty) snprintf(t, sizeof(t), "NovaSheets - %s *", s->path);
    else          snprintf(t, sizeof(t), "NovaSheets - %s", s->path);
    win_set_title(w, t);
}

static void do_save_as(window_t *w, sheet_t *s) {
    char path[PATH_MAX];
    int need, n;
    char *buf;

    snprintf(path, sizeof(path), "%s", s->path);
    if (!gui_prompt("另存为", "文件路径（27 字符内）", path, PATH_MAX) || !path[0])
        return;

    need = csv_build(s, NULL, 0);
    if (need > 65536) {
        gui_message("保存失败",
                    "内容超过 NovaFS 单文件上限 64 KiB，请减少数据后重试。",
                    "确定");
        return;
    }
    buf = (char *)kmalloc(need + 2);
    if (!buf) { gui_notify("内存不足，保存失败"); return; }
    csv_build(s, buf, need + 2);
    n = fs_write_file(path, buf, need);
    kfree(buf);
    if (n < 0) {
        gui_message("保存失败", "写入失败：路径非法或超过 64 KiB 上限。", "确定");
        return;
    }
    snprintf(s->path, PATH_MAX, "%s", path);
    s->dirty = 0;
    update_title(w, s);
    gui_notify("已保存。别忘了在终端执行 sync 才能写回磁盘。");
}

static void do_save(window_t *w, sheet_t *s) {
    int need, n;
    char *buf;
    if (!s->path[0]) { do_save_as(w, s); return; }

    need = csv_build(s, NULL, 0);
    if (need > 65536) {
        gui_message("保存失败",
                    "内容超过 NovaFS 单文件上限 64 KiB，请减少数据后重试。",
                    "确定");
        return;
    }
    buf = (char *)kmalloc(need + 2);
    if (!buf) { gui_notify("内存不足，保存失败"); return; }
    csv_build(s, buf, need + 2);
    n = fs_write_file(s->path, buf, need);
    kfree(buf);
    if (n < 0) {
        gui_message("保存失败", "写入失败：路径非法或超过 64 KiB 上限。", "确定");
        return;
    }
    s->dirty = 0;
    update_title(w, s);
    gui_notify("已保存。别忘了在终端执行 sync 才能写回磁盘。");
}

static void do_open(window_t *w, sheet_t *s) {
    char path[PATH_MAX];
    int sz, n;
    char *buf;

    snprintf(path, sizeof(path), "%s", s->path);
    if (!gui_prompt("打开表格", "CSV 文件路径", path, PATH_MAX) || !path[0])
        return;
    if (!fs_exists(path)) {
        gui_message("打开失败", "文件不存在。", "确定");
        return;
    }
    sz = fs_file_size(path);
    if (sz < 0 || sz > 65536) {
        gui_message("打开失败", "文件过大或无法读取。", "确定");
        return;
    }
    buf = (char *)kmalloc(sz + 2);
    if (!buf) { gui_notify("内存不足"); return; }
    n = fs_read_file(path, buf, sz + 1);
    if (n < 0) { kfree(buf); gui_message("打开失败", "读取失败。", "确定"); return; }
    buf[n] = '\0';
    csv_load(s, buf);
    kfree(buf);
    snprintf(s->path, PATH_MAX, "%s", path);
    s->cur_row = 0; s->cur_col = 0;
    s->anc_row = 0; s->anc_col = 0;
    norm_sel(s);
    s->scroll_row = 0; s->scroll_col = 0;
    s->editing = 0;
    s->edit_buf[0] = '\0'; s->edit_len = 0; s->edit_pos = 0;
    update_title(w, s);
    gui_notify("已打开");
}

/* 在选区下方（或右侧）插入求和公式 */
static void do_sum(window_t *w, sheet_t *s) {
    char f[40], c0n[4], c1n[4];
    int tr, tc;
    if (s->sel_r1 >= SHEET_ROWS - 1) {
        gui_message("无法插入", "选区已到表格底部。", "确定");
        return;
    }
    tr = s->sel_r1 + 1;
    tc = s->sel_c0;
    col_name(s->sel_c0, c0n);
    col_name(s->sel_c1, c1n);
    snprintf(f, sizeof(f), "=SUM(%s%d:%s%d)",
             c0n, s->sel_r0 + 1, c1n, s->sel_r1 + 1);
    cell_set(s, tr, tc, f);
    s->cur_row = tr; s->cur_col = tc;
    s->anc_row = tr; s->anc_col = tc;
    norm_sel(s);
    s->dirty = 1;
    s->stats_dirty = 1;
    win_invalidate(w);
    gui_notify("已插入求和公式");
}

static void do_clear(window_t *w, sheet_t *s) {
    if (gui_message("清空表格", "确定清空全部内容？此操作不可撤销。",
                    "取消/确定") != 1)
        return;
    sheet_clear_all(s);
    s->editing = 0;
    s->edit_buf[0] = '\0'; s->edit_len = 0; s->edit_pos = 0;
    win_invalidate(w);
    gui_notify("已清空");
}

static void do_about(void) {
    gui_message("关于 NovaSheets",
                "NovaSheets 1.0 — NovaOS 电子表格\n"
                "26 列 x 200 行，支持公式与 CSV 读写。\n"
                "保存后请在终端执行 sync 写回磁盘。",
                "确定");
}

static void toolbar_action(window_t *w, sheet_t *s, int btn) {
    switch (btn) {
        case B_OPEN:   do_open(w, s);   break;
        case B_SAVE:   do_save(w, s);   break;
        case B_SAVEAS: do_save_as(w, s);break;
        case B_SUM:    do_sum(w, s);    break;
        case B_CLEAR:  do_clear(w, s);  break;
        case B_ABOUT:  do_about();      break;
        default: break;
    }
}

static const char *btn_label(int i) {
    switch (i) {
        case B_OPEN:   return "打开";
        case B_SAVE:   return "保存";
        case B_SAVEAS: return "另存为";
        case B_SUM:    return "求和";
        case B_CLEAR:  return "清空";
        case B_ABOUT:  return "关于";
        default:       return "";
    }
}

/* =============================================================================
 * 10. 编辑
 * ============================================================================= */

static void begin_edit(sheet_t *s, int replace) {
    const char *raw = cell_raw(s, s->cur_row, s->cur_col);
    s->editing = 1;
    if (replace || !raw) { s->edit_buf[0] = '\0'; s->edit_len = 0; }
    else {
        snprintf(s->edit_buf, EDIT_MAX, "%s", raw);
        s->edit_len = (int)strlen(s->edit_buf);
    }
    s->edit_pos = s->edit_len;
}

static void commit_edit(sheet_t *s) {
    if (!s->editing) return;
    s->edit_buf[s->edit_len] = '\0';
    cell_set(s, s->cur_row, s->cur_col, s->edit_buf);
    s->editing = 0;
    s->stats_dirty = 1;
    s->dirty = 1;
}

static void cancel_edit(sheet_t *s) {
    s->editing = 0;
    s->edit_buf[0] = '\0';
    s->edit_len = 0;
    s->edit_pos = 0;
}

static void edit_insert_char(sheet_t *s, char ch) {
    int i;
    if (s->edit_len >= EDIT_MAX - 1) return;
    for (i = s->edit_len; i > s->edit_pos; i--) s->edit_buf[i] = s->edit_buf[i - 1];
    s->edit_buf[s->edit_pos] = ch;
    s->edit_len++;
    s->edit_pos++;
    s->edit_buf[s->edit_len] = '\0';
}

static void edit_backspace(sheet_t *s) {
    int i;
    if (s->edit_pos <= 0) return;
    for (i = s->edit_pos - 1; i < s->edit_len - 1; i++) s->edit_buf[i] = s->edit_buf[i + 1];
    s->edit_len--;
    s->edit_pos--;
    s->edit_buf[s->edit_len] = '\0';
}

/* =============================================================================
 * 11. 绘制
 * ============================================================================= */

static void draw_grid(window_t *w, sheet_t *s, const slay_t *L) {
    int i;
    char txt[VIEW_MAX];
    int ncols = imin(L->cols_vis + 1, SHEET_COLS - s->scroll_col);
    int nrows = imin(L->rows_vis + 1, SHEET_ROWS - s->scroll_row);

    /* 背景 */
    gfx_fill(L->gd_x, L->gd_y, L->gd_w, L->gd_h, C_WINDOW);

    /* 行背景交替 + 选区高亮 */
    for (i = 0; i < nrows; i++) {
        int r0 = s->scroll_row + i;
        int yy = L->gd_y + i * ROW_H;
        int hh = imin(ROW_H, L->gd_y + L->gd_h - yy);
        if (hh <= 0) break;
        if (r0 >= s->sel_r0 && r0 <= s->sel_r1)
            gfx_fill(L->gd_x, yy, L->gd_w, hh, C_ACCENT_DIM);
        else if (r0 & 1)
            gfx_fill(L->gd_x, yy, L->gd_w, hh, C_WINDOW_ALT);
    }

    /* 列头 */
    gfx_fill(L->ch_x, L->ch_y, L->ch_w, L->ch_h, C_PANEL_HI);
    gfx_fill(L->rh_x, L->rh_y, L->rh_w, L->rh_h, C_PANEL_HI);
    gfx_fill(L->gd_x, L->gd_y, L->gd_w, 1, C_BORDER);

    for (i = 0; i < ncols; i++) {
        int c0 = s->scroll_col + i;
        int xx = L->gd_x + i * COL_W;
        char cn[4];
        int tw;
        if (xx >= L->gd_x + L->gd_w) break;
        col_name(c0, cn);
        if (c0 >= s->sel_c0 && c0 <= s->sel_c1)
            gfx_fill(xx, L->ch_y, COL_W - 1, L->ch_h, C_ACCENT_DARK);
        gfx_rect(xx, L->ch_y, COL_W, L->ch_h, C_BORDER);
        tw = gfx_text_width(cn, 0);
        gfx_text(xx + (COL_W - tw) / 2, L->ch_y + (COLHDR_H - FONT_H) / 2,
                 cn, c0 >= s->sel_c0 && c0 <= s->sel_c1 ? C_WHITE : C_TEXT, 0);
    }
    gfx_fill(L->ch_x, L->ch_y, 1, L->ch_h, C_BORDER);
    gfx_fill(L->ch_x, L->ch_y + L->ch_h - 1, L->ch_w, 1, C_BORDER);

    /* 行头 */
    for (i = 0; i < nrows; i++) {
        int r0 = s->scroll_row + i;
        int yy = L->gd_y + i * ROW_H;
        char rn[8];
        int tw;
        if (yy >= L->gd_y + L->gd_h) break;
        if (r0 >= s->sel_r0 && r0 <= s->sel_r1)
            gfx_fill(L->rh_x, yy, L->rh_w - 1, ROW_H, C_ACCENT_DARK);
        gfx_rect(L->rh_x, yy, L->rh_w, ROW_H, C_BORDER);
        snprintf(rn, sizeof(rn), "%d", r0 + 1);
        tw = gfx_text_width(rn, 0);
        gfx_text(L->rh_x + (L->rh_w - tw) / 2, yy + (ROW_H - FONT_H) / 2, rn,
                 r0 >= s->sel_r0 && r0 <= s->sel_r1 ? C_WHITE : C_TEXT_DIM, 0);
    }

    /* 单元格内容 */
    for (i = 0; i < nrows; i++) {
        int r0 = s->scroll_row + i;
        int yy = L->gd_y + i * ROW_H;
        int j;
        if (yy >= L->gd_y + L->gd_h) break;
        for (j = 0; j < ncols; j++) {
            int c0 = s->scroll_col + j;
            int xx = L->gd_x + j * COL_W;
            int maxpx = COL_W - 8;
            int n;
            if (xx >= L->gd_x + L->gd_w) break;

            cell_display(s, r0, c0, txt, VIEW_MAX, 0);
            if (!txt[0]) continue;

            /* 截断到列宽 */
            n = 0;
            while (txt[n] && gfx_text_width_len(txt, n + 1, 0) < maxpx) n++;
            if (txt[n]) {
                /* 需要省略号：回退一个字符宽度 */
                if (n > 0) n--;
                txt[n] = '.';
                if (n > 0) txt[n - 1] = '.';
            }
            txt[VIEW_MAX - 1] = '\0';

            if (cell_is_number(s, r0, c0, 0)) {
                int tw = gfx_text_width(txt, 0);
                if (tw > maxpx) tw = maxpx;
                gfx_text(xx + COL_W - 4 - tw, yy + (ROW_H - FONT_H) / 2, txt,
                         C_TEXT, 0);
            } else {
                gfx_text(xx + 4, yy + (ROW_H - FONT_H) / 2, txt, C_TEXT, 0);
            }
        }
    }

    /* 网格线 */
    for (i = 0; i <= nrows; i++) {
        int yy = L->gd_y + i * ROW_H;
        if (yy > L->gd_y + L->gd_h) break;
        gfx_fill(L->rh_x, yy, L->gd_w + L->rh_w, 1, C_BORDER);
    }
    for (i = 0; i <= ncols; i++) {
        int xx = L->gd_x + i * COL_W;
        if (xx > L->gd_x + L->gd_w) break;
        gfx_fill(xx, L->gd_y, 1, L->gd_h, C_BORDER);
    }

    /* 当前单元格粗框 */
    {
        int cx0 = L->gd_x + (s->cur_col - s->scroll_col) * COL_W;
        int cy0 = L->gd_y + (s->cur_row - s->scroll_row) * ROW_H;
        if (s->cur_col >= s->scroll_col && s->cur_col < s->scroll_col + ncols &&
            s->cur_row >= s->scroll_row && s->cur_row < s->scroll_row + nrows) {
            gfx_rect(cx0, cy0, COL_W, ROW_H, C_WHITE);
            gfx_rect(cx0 + 1, cy0 + 1, COL_W - 2, ROW_H - 2, C_WHITE);
        }
    }

    /* 填充柄 */
    if (s->cur_col >= s->scroll_col && s->cur_col < s->scroll_col + ncols &&
        s->cur_row >= s->scroll_row && s->cur_row < s->scroll_row + nrows) {
        int cx0 = L->gd_x + (s->cur_col - s->scroll_col) * COL_W;
        int cy0 = L->gd_y + (s->cur_row - s->scroll_row) * ROW_H;
        gfx_fill(cx0 + COL_W - 4, cy0 + ROW_H - 4, 3, 3, C_ACCENT);
    }
}

static void sheets_draw(window_t *w) {
    sheet_t *s = (sheet_t *)w->data;
    slay_t L;
    int i;
    /* 中文按 UTF-8 计 3 字节/字，状态栏整行最长约 110 字节，留足余量 */
    char name[16], txt[192];

    if (!s) return;
    sheet_compute(w, s, &L);

    /* 背景 */
    gfx_fill(L.win_cx, L.win_cy, L.win_cw, L.win_ch, C_WINDOW);

    /* 工具栏 */
    gfx_vgrad(L.tb_x, L.tb_y, L.tb_w, L.tb_h, C_PANEL_HI, C_PANEL);
    gfx_fill(L.tb_x, L.tb_y + L.tb_h - 1, L.tb_w, 1, C_BORDER);
    for (i = 0; i < BTN_COUNT; i++) {
        int state = BTN_NORMAL;
        if (s->pressed_btn == i) state = BTN_PRESSED;
        else if (s->hover_btn == i) state = BTN_HOVER;
        if (i == B_SAVE || i == B_SUM)
            gui_button_accent(L.btn_x[i], L.btn_y, BTN_W, BTN_H,
                              btn_label(i), state);
        else
            gui_button(L.btn_x[i], L.btn_y, BTN_W, BTN_H, btn_label(i), state);
    }
    {
        int hx = L.btn_x[BTN_COUNT - 1] + BTN_W + 12;
        gfx_text(hx, L.tb_y + (TOOLBAR_H - FONT_H) / 2,
                 "26 列 x 200 行 | 保存后记得 sync", C_TEXT_DIM, 0);
    }

    /* 编辑栏 */
    cell_name(s->cur_row, s->cur_col, name);
    gfx_fill(L.nb_x, L.nb_y, L.nb_w, L.nb_h, C_FIELD);
    gfx_rect(L.nb_x, L.nb_y, L.nb_w, L.nb_h, C_BORDER_LIGHT);
    {
        int tw = gfx_text_width(name, 1);
        gfx_text(L.nb_x + (L.nb_w - tw) / 2, L.nb_y + (L.nb_h - FONT_H) / 2,
                 name, C_ACCENT, 1);
    }
    if (s->editing) {
        gui_field(L.eb_x, L.eb_y, L.eb_w, L.eb_h, s->edit_buf, s->edit_pos, 1);
    } else {
        const char *raw = cell_raw(s, s->cur_row, s->cur_col);
        gui_field(L.eb_x, L.eb_y, L.eb_w, L.eb_h, raw ? raw : "", 0, 0);
    }

    /* 网格 */
    draw_grid(w, s, &L);

    /* 滚动条 */
    gui_scrollbar(L.vsb_x, L.vsb_y, L.vsb_w, L.vsb_h,
                  SHEET_ROWS, L.rows_vis, s->scroll_row);
    gui_scrollbar(L.hsb_x, L.hsb_y, L.hs_w, L.hsb_h,
                  SHEET_COLS, L.cols_vis, s->scroll_col);
    gfx_fill(L.hsb_x + L.hs_w, L.hsb_y, SCROLLBAR, L.hsb_h, C_PANEL);

    /* 状态栏 */
    gfx_fill(L.st_x, L.st_y, L.st_w, L.st_h, C_PANEL);
    gfx_fill(L.st_x, L.st_y, L.st_w, 1, C_BORDER);
    if (s->stats_dirty) calc_stats(s);
    if (s->st_count > 0) {
        char a[24], b[24], c2[24];
        fmt_num(s->st_sum, a, sizeof(a));
        fmt_num(s->st_sum / s->st_count, b, sizeof(b));
        fmt_num(s->st_max, c2, sizeof(c2));
        snprintf(txt, sizeof(txt),
                 "计数=%d   求和=%s   平均=%s   最大=%s",
                 s->st_count, a, b, c2);
    } else {
        snprintf(txt, sizeof(txt),
                 "就绪  |  双击或输入编辑，方向键移动，Enter 下移，Delete 清空");
    }
    gfx_text(L.st_x + 8, L.st_y + (STATUSBAR_H - FONT_H) / 2, txt, C_TEXT_DIM, 0);

}

/* =============================================================================
 * 12. 事件
 * ============================================================================= */

static void sheets_event(window_t *w, event_t *e) {
    sheet_t *s = (sheet_t *)w->data;
    slay_t L;
    int scrx, scry;
    int destroy_pending = 0;

    if (!s) return;

    /* ★ 手册 7.6：客户区坐标 -> 屏幕坐标，之后一律只用屏幕坐标 */
    scrx = w->cx + e->lx;
    scry = w->cy + e->ly;
    sheet_compute(w, s, &L);

    switch (e->type) {

    case EV_MOUSE_MOVE: {
        int i, hb = -1;
        for (i = 0; i < BTN_COUNT; i++)
            if (hit_rect(scrx, scry, L.btn_x[i], L.btn_y, BTN_W, BTN_H)) { hb = i; break; }

        if (s->drag_mode == DRAG_VSB) {
            int track = L.vsb_h - 4;
            int thumb = track * L.rows_vis / SHEET_ROWS;
            int room, maxpos, pos;
            if (thumb < 12) thumb = 12;
            room = track - thumb;
            if (room < 1) room = 1;
            maxpos = SHEET_ROWS - L.rows_vis;
            if (maxpos < 0) maxpos = 0;
            pos = ((scry - L.vsb_y - 2) - s->drag_start) * maxpos / room;
            s->scroll_row = iclamp(pos, 0, maxpos);
            win_invalidate(w);
            return;
        }
        if (s->drag_mode == DRAG_HSB) {
            int track = L.hs_w - 4;
            int thumb = track * L.cols_vis / SHEET_COLS;
            int room, maxpos, pos;
            if (thumb < 12) thumb = 12;
            room = track - thumb;
            if (room < 1) room = 1;
            maxpos = SHEET_COLS - L.cols_vis;
            if (maxpos < 0) maxpos = 0;
            pos = ((scrx - L.hsb_x - 2) - s->drag_start) * maxpos / room;
            s->scroll_col = iclamp(pos, 0, maxpos);
            win_invalidate(w);
            return;
        }
        if (s->drag_mode == DRAG_CELL) {
            int r, c;
            if (hit_grid(&L, s, scrx, scry, &r, &c)) {
                if (r != s->cur_row || c != s->cur_col) {
                    s->cur_row = r; s->cur_col = c;
                    norm_sel(s);
                    s->stats_dirty = 1;
                    scroll_to_visible(s, &L, r, c);
                    win_invalidate(w);
                }
            }
            return;
        }
        if (hb != s->hover_btn) { s->hover_btn = hb; win_invalidate(w); }
        break;
    }

    case EV_MOUSE_DOWN: {
        int i;
        if (e->button != 1 && e->button != 2) break;

        /* 工具栏 */
        for (i = 0; i < BTN_COUNT; i++) {
            if (hit_rect(scrx, scry, L.btn_x[i], L.btn_y, BTN_W, BTN_H)) {
                s->pressed_btn = i;
                win_invalidate(w);
                return;
            }
        }
        /* 垂直滚动条：抓拇指平滑拖动，点轨道则跳转并让拇指居中 */
        if (hit_rect(scrx, scry, L.vsb_x, L.vsb_y, L.vsb_w, L.vsb_h)) {
            int track = L.vsb_h - 4;
            int thumb = track * L.rows_vis / SHEET_ROWS;
            int room, maxpos, thumb_off, rel;
            if (thumb < 12) thumb = 12;
            room = track - thumb;
            if (room < 1) room = 1;
            maxpos = SHEET_ROWS - L.rows_vis;
            if (maxpos < 0) maxpos = 0;
            thumb_off = maxpos > 0 ? room * s->scroll_row / maxpos : 0;
            rel = scry - L.vsb_y - 2;
            s->drag_mode = DRAG_VSB;
            if (rel >= thumb_off && rel < thumb_off + thumb) {
                s->drag_start = rel - thumb_off;              /* 抓住拇指 */
            } else {
                s->drag_start = thumb / 2;                    /* 点轨道 */
                s->scroll_row = iclamp((rel - thumb / 2) * maxpos / room, 0, maxpos);
            }
            win_invalidate(w);
            return;
        }
        /* 水平滚动条：同上 */
        if (hit_rect(scrx, scry, L.hsb_x, L.hsb_y, L.hs_w, L.hsb_h)) {
            int track = L.hs_w - 4;
            int thumb = track * L.cols_vis / SHEET_COLS;
            int room, maxpos, thumb_off, rel;
            if (thumb < 12) thumb = 12;
            room = track - thumb;
            if (room < 1) room = 1;
            maxpos = SHEET_COLS - L.cols_vis;
            if (maxpos < 0) maxpos = 0;
            thumb_off = maxpos > 0 ? room * s->scroll_col / maxpos : 0;
            rel = scrx - L.hsb_x - 2;
            s->drag_mode = DRAG_HSB;
            if (rel >= thumb_off && rel < thumb_off + thumb) {
                s->drag_start = rel - thumb_off;
            } else {
                s->drag_start = thumb / 2;
                s->scroll_col = iclamp((rel - thumb / 2) * maxpos / room, 0, maxpos);
            }
            win_invalidate(w);
            return;
        }
        /* 编辑栏输入框 */
        if (hit_rect(scrx, scry, L.eb_x, L.eb_y, L.eb_w, L.eb_h)) {
            if (!s->editing) begin_edit(s, 0);
            win_invalidate(w);
            return;
        }
        /* 列头：选中整列 */
        if (hit_rect(scrx, scry, L.ch_x, L.ch_y, L.ch_w, L.ch_h)) {
            int c = s->scroll_col + (scrx - L.gd_x) / COL_W;
            if (c >= 0 && c < SHEET_COLS) {
                commit_edit(s);
                s->cur_col = c; s->cur_row = 0;
                s->anc_col = c; s->anc_row = SHEET_ROWS - 1;
                norm_sel(s);
                s->stats_dirty = 1;
                win_invalidate(w);
            }
            return;
        }
        /* 行头：选中整行 */
        if (hit_rect(scrx, scry, L.rh_x, L.rh_y, L.rh_w, L.rh_h)) {
            int r = s->scroll_row + (scry - L.gd_y) / ROW_H;
            if (r >= 0 && r < SHEET_ROWS) {
                commit_edit(s);
                s->cur_row = r; s->cur_col = 0;
                s->anc_row = r; s->anc_col = SHEET_COLS - 1;
                norm_sel(s);
                s->stats_dirty = 1;
                win_invalidate(w);
            }
            return;
        }
        /* 网格 */
        {
            int r, c;
            if (hit_grid(&L, s, scrx, scry, &r, &c)) {
                commit_edit(s);
                s->cur_row = r; s->cur_col = c;
                if (!(e->mods & MOD_SHIFT)) { s->anc_row = r; s->anc_col = c; }
                norm_sel(s);
                s->stats_dirty = 1;
                s->drag_mode = DRAG_CELL;
                win_invalidate(w);
                return;
            }
        }
        break;
    }

    case EV_MOUSE_UP: {
        if (s->pressed_btn >= 0) {
            int btn = s->pressed_btn;
            s->pressed_btn = -1;
            if (hit_rect(scrx, scry, L.btn_x[btn], L.btn_y, BTN_W, BTN_H))
                toolbar_action(w, s, btn);
            win_invalidate(w);
            return;
        }
        if (s->drag_mode != DRAG_NONE) {
            s->drag_mode = DRAG_NONE;
            win_invalidate(w);
            return;
        }
        break;
    }

    case EV_MOUSE_WHEEL: {
        int d = e->wheel;
        if (d == 0) d = 3;                  /* 部分驱动只给方向不含量 */
        if (d >  10) d =  10;
        if (d < -10) d = -10;
        if (e->mods & MOD_SHIFT)
            s->scroll_col = iclamp(s->scroll_col + d,
                                   0, imax(0, SHEET_COLS - L.cols_vis));
        else
            s->scroll_row = iclamp(s->scroll_row + d,
                                   0, imax(0, SHEET_ROWS - L.rows_vis));
        win_invalidate(w);
        break;
    }

    case EV_MOUSE_DBL: {
        int r, c;
        if (hit_grid(&L, s, scrx, scry, &r, &c)) {
            s->cur_row = r; s->cur_col = c;
            s->anc_row = r; s->anc_col = c;
            norm_sel(s);
            begin_edit(s, 0);
            win_invalidate(w);
        }
        break;
    }

    case EV_KEY: {
        int k = e->key;

        if (s->editing) {
            if (k == KEY_ENTER) {
                commit_edit(s);
                if (s->cur_row < SHEET_ROWS - 1) s->cur_row++;
                s->anc_row = s->cur_row; s->anc_col = s->cur_col;
                norm_sel(s);
                scroll_to_visible(s, &L, s->cur_row, s->cur_col);
                win_invalidate(w);
            } else if (k == KEY_TAB) {
                commit_edit(s);
                if (s->cur_col < SHEET_COLS - 1) s->cur_col++;
                s->anc_row = s->cur_row; s->anc_col = s->cur_col;
                norm_sel(s);
                scroll_to_visible(s, &L, s->cur_row, s->cur_col);
                win_invalidate(w);
            } else if (k == KEY_ESC) {
                cancel_edit(s);
                win_invalidate(w);
            } else if (k == KEY_BACKSPACE) {
                edit_backspace(s);
                win_invalidate(w);
            } else if (k == KEY_LEFT) {
                if (s->edit_pos > 0) s->edit_pos--;
                win_invalidate(w);
            } else if (k == KEY_RIGHT) {
                if (s->edit_pos < s->edit_len) s->edit_pos++;
                win_invalidate(w);
            } else if (k >= 32 && k <= 126) {
                edit_insert_char(s, (char)k);
                win_invalidate(w);
            }
            return;
        }

        /* 非编辑模式 */
        if (k == KEY_UP) {
            if (s->cur_row > 0) s->cur_row--;
            if (!(e->mods & MOD_SHIFT)) { s->anc_row = s->cur_row; s->anc_col = s->cur_col; }
            norm_sel(s); s->stats_dirty = 1;
            scroll_to_visible(s, &L, s->cur_row, s->cur_col);
            win_invalidate(w);
        } else if (k == KEY_DOWN) {
            if (s->cur_row < SHEET_ROWS - 1) s->cur_row++;
            if (!(e->mods & MOD_SHIFT)) { s->anc_row = s->cur_row; s->anc_col = s->cur_col; }
            norm_sel(s); s->stats_dirty = 1;
            scroll_to_visible(s, &L, s->cur_row, s->cur_col);
            win_invalidate(w);
        } else if (k == KEY_LEFT) {
            if (s->cur_col > 0) s->cur_col--;
            if (!(e->mods & MOD_SHIFT)) { s->anc_row = s->cur_row; s->anc_col = s->cur_col; }
            norm_sel(s); s->stats_dirty = 1;
            scroll_to_visible(s, &L, s->cur_row, s->cur_col);
            win_invalidate(w);
        } else if (k == KEY_RIGHT) {
            if (s->cur_col < SHEET_COLS - 1) s->cur_col++;
            if (!(e->mods & MOD_SHIFT)) { s->anc_row = s->cur_row; s->anc_col = s->cur_col; }
            norm_sel(s); s->stats_dirty = 1;
            scroll_to_visible(s, &L, s->cur_row, s->cur_col);
            win_invalidate(w);
        } else if (k == KEY_PGUP) {
            s->cur_row = imax(0, s->cur_row - L.rows_vis);
            s->anc_row = s->cur_row; s->anc_col = s->cur_col;
            norm_sel(s); s->stats_dirty = 1;
            scroll_to_visible(s, &L, s->cur_row, s->cur_col);
            win_invalidate(w);
        } else if (k == KEY_PGDN) {
            s->cur_row = imin(SHEET_ROWS - 1, s->cur_row + L.rows_vis);
            s->anc_row = s->cur_row; s->anc_col = s->cur_col;
            norm_sel(s); s->stats_dirty = 1;
            scroll_to_visible(s, &L, s->cur_row, s->cur_col);
            win_invalidate(w);
        } else if (k == KEY_ENTER) {
            begin_edit(s, 0);
            win_invalidate(w);
        } else if (k == KEY_DELETE) {
            cell_set(s, s->cur_row, s->cur_col, "");
            s->stats_dirty = 1;
            win_invalidate(w);
        } else if (k >= 32 && k <= 126) {
            begin_edit(s, 1);
            edit_insert_char(s, (char)k);
            win_invalidate(w);
        }
        break;
    }

    case EV_CLOSE: {
        if (s->dirty) {
            int r = gui_message("NovaSheets",
                                "表格已修改，是否保存后关闭？",
                                "不保存/保存");
            if (r == 1) do_save(w, s);
        }
        destroy_pending = 1;
        break;
    }

    case EV_UNFOCUS:
        s->hover_btn = -1;
        s->pressed_btn = -1;
        s->drag_mode = DRAG_NONE;
        break;

    default:
        break;
    }

    if (destroy_pending) win_destroy(w);
}

/* =============================================================================
 * 13. 生命周期
 * ============================================================================= */

static void sheets_destroy(window_t *w) {
    sheet_t *s;
    int r, c;
    if (!w) return;
    s = (sheet_t *)w->data;
    if (!s) return;
    for (r = 0; r < SHEET_ROWS; r++)
        for (c = 0; c < SHEET_COLS; c++)
            if (s->cells[r][c]) { kfree(s->cells[r][c]); s->cells[r][c] = NULL; }
    kfree(s);
    w->data = NULL;
}

/* path 为 NULL 或空串时打开默认文件 /home/sheet.csv */
static void sheets_open_path(const char *path) {
    sheet_t *s;
    window_t *w;

    s = (sheet_t *)kcalloc(1, sizeof(sheet_t));
    if (!s) { gui_notify("内存不足，无法启动 NovaSheets"); return; }

    if (path && path[0])
        snprintf(s->path, PATH_MAX, "%s", path);
    else
        snprintf(s->path, PATH_MAX, "/home/sheet.csv");
    s->cur_row = 0; s->cur_col = 0;
    s->anc_row = 0; s->anc_col = 0;
    norm_sel(s);
    s->editing = 0;
    s->hover_btn = -1;
    s->pressed_btn = -1;
    s->drag_mode = DRAG_NONE;
    s->stats_dirty = 1;
    s->dirty = 0;

    w = win_create("NovaSheets", 118, 84, 788, 548,
                   WIN_DECOR | WIN_RESIZE);
    if (!w) { kfree(s); return; }

    w->min_w = 420;
    w->min_h = 300;
    w->data        = s;
    w->on_draw     = sheets_draw;
    w->on_event    = sheets_event;
    w->on_destroy  = sheets_destroy;
    win_invalidate(w);

    /* 默认文件存在则自动载入 */
    if (fs_exists(s->path)) {
        int sz = fs_file_size(s->path);
        if (sz > 0 && sz <= 65536) {
            char *buf = (char *)kmalloc(sz + 2);
            if (buf) {
                int n = fs_read_file(s->path, buf, sz + 1);
                if (n > 0) { buf[n] = '\0'; csv_load(s, buf); }
                kfree(buf);
            }
        }
    }
    update_title(w, s);
}

static void sheets_launch(void) {
    sheets_open_path(NULL);
}

void app_register_sheets(void) {
    static const app_entry_t e = {
        "表格",                       /* name        */
        "sheets",                     /* exec        */
        "电子表格，支持公式与 CSV",    /* comment     */
        0xFF27AE60,                   /* color       */
        ICON_NOTES,                   /* icon        */
        1,                            /* on_desktop  */
        sheets_launch                 /* launch      */
    };
    app_register(&e);
}

/* Called by open_path() when a .csv file is activated, so that files can
 * be opened straight from the file manager or the terminal. */
void sheets_open_file(const char *path) {
    sheets_open_path(path);
}
