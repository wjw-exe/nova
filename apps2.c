/* =====================================================================
 *  NovaOS -- applications (part 2)
 *    file manager, text editor, calculator, system monitor, clock,
 *    about, system settings, help centre, network centre
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "apps.h"
#include "fs.h"
#include "net.h"
#include "textbuf.h"

/* ==================================================================== */
/*                          file manager                                */
/*                                                                      */
/*  A real file manager: a live directory tree, list and icon views,     */
/*  multiple selection, cut/copy/paste, rename, delete, properties and   */
/*  an editable address bar.                                            */
/* ==================================================================== */
#define FM_MAX_BACK   32
#define FM_MAX_SEL    64
#define FM_MAX_CLIP   64
#define FM_MAX_EXPAND 24
#define FM_ROW_H      22

typedef struct {
    char        cwd[256];
    fs_dirent_t ents[256];
    int         n;

    int         sel[FM_MAX_SEL];      /* selected entry indices            */
    int         nsel;
    int         anchor;               /* shift-click origin                */

    int         scroll;
    char        back[FM_MAX_BACK][256];
    int         back_n;
    char        fwd[FM_MAX_BACK][256];
    int         fwd_n;

    int         view;                 /* 0 = list, 1 = icons               */
    int         sort_by;              /* 0 name, 1 size, 2 type            */
    int         sort_desc;            /* 1 = reversed                      */
    int         show_tree;

    char        expanded[FM_MAX_EXPAND][256];   /* tree expansion state    */
    int         nexpand;

    /* clipboard */
    char        clip[FM_MAX_CLIP][256];
    int         clip_n;
    int         clip_cut;             /* 1 = cut, 0 = copy                 */

    /* address bar */
    char        addr[256];
    int         editing;
    int         cursor;

    /* context menu */
    int         ctx_open;
    int         ctx_x, ctx_y;
    int         ctx_hover;

    char        status[200];
    int         props_open;           /* index being shown, or -1          */
} fileman_t;

/* ------------------------------------------------------------ helpers */
static int fm_is_selected(fileman_t *fm, int i)
{
    for (int k = 0; k < fm->nsel; k++)
        if (fm->sel[k] == i) return 1;
    return 0;
}

static void fm_sel_clear(fileman_t *fm) { fm->nsel = 0; }

static void fm_sel_add(fileman_t *fm, int i)
{
    if (i < 0 || i >= fm->n) return;
    if (fm_is_selected(fm, i)) return;
    if (fm->nsel < FM_MAX_SEL) fm->sel[fm->nsel++] = i;
}

static void fm_sel_single(fileman_t *fm, int i)
{
    fm->nsel = 0;
    fm_sel_add(fm, i);
    fm->anchor = i;
}

static void fm_sel_range(fileman_t *fm, int a, int b)
{
    int lo = a < b ? a : b;
    int hi = a < b ? b : a;
    fm->nsel = 0;
    for (int i = lo; i <= hi && fm->nsel < FM_MAX_SEL; i++) fm->sel[fm->nsel++] = i;
}

static void fm_status(fileman_t *fm, const char *fmt, ...)
{
    char buf[200];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    __builtin_va_end(ap);
    strncpy(fm->status, buf, sizeof(fm->status) - 1);
    fm->status[sizeof(fm->status) - 1] = 0;
}

/* full path of entry i */
static void fm_path_of(fileman_t *fm, int i, char *out, int max)
{
    if (i < 0 || i >= fm->n) { if (max) out[0] = 0; return; }
    if (!strcmp(fm->cwd, "/")) snprintf(out, (size_t)max, "/%s", fm->ents[i].name);
    else snprintf(out, (size_t)max, "%s/%s", fm->cwd, fm->ents[i].name);
}

static int fm_icon_for(const fs_dirent_t *e)
{
    if (e->type == 2) return ICON_FOLDER;
    {
        const char *n = e->name;
        int len = (int)strlen(n);
        if (len > 4 && !strcasecmp(n + len - 4, ".bmp")) return ICON_IMAGE;
        if (len > 4 && !strcasecmp(n + len - 4, ".htm")) return ICON_BROWSER;
        if (len > 5 && !strcasecmp(n + len - 5, ".html")) return ICON_BROWSER;
        if (len > 4 && !strcasecmp(n + len - 4, ".txt")) return ICON_EDITOR;
        if (len > 5 && !strcasecmp(n + len - 5, ".napp")) return ICON_GAME;
    }
    return ICON_NOTES;
}

static const char *fm_type_name(const fs_dirent_t *e)
{
    if (e->type == 2) return "文件夹";
    {
        const char *n = e->name;
        int len = (int)strlen(n);
        const char *ext = NULL;
        for (int i = len - 1; i >= 0; i--)
            if (n[i] == '.') { ext = n + i + 1; break; }
        if (ext) {
            if (!strcasecmp(ext, "txt")) return "文本文件";
            if (!strcasecmp(ext, "bmp")) return "位图图片";
            if (!strcasecmp(ext, "html") || !strcasecmp(ext, "htm")) return "网页";
            if (!strcasecmp(ext, "napp")) return "应用程序";
        }
    }
    return "文件";
}

/* ------------------------------------------------------------- sorting */
static int fm_cmp(const fs_dirent_t *a, const fs_dirent_t *b, int by)
{
    if (by == 1) return (int)a->size - (int)b->size;
    if (by == 2) {
        int ta = a->type, tb = b->type;
        if (ta != tb) return tb - ta;                  /* folders first    */
        return strcmp(fm_type_name(a), fm_type_name(b));
    }
    return strcmp(a->name, b->name);
}

static void fm_reload(fileman_t *fm)
{
    fm->n = fs_list_dir(fm->cwd, fm->ents, 256);
    if (fm->n < 0) fm->n = 0;

    /* directories first, then according to the chosen key */
    for (int i = 0; i < fm->n - 1; i++) {
        for (int j = i + 1; j < fm->n; j++) {
            int swap = 0;
            if (fm->ents[i].type != fm->ents[j].type)
                swap = (fm->ents[i].type != 2);
            else {
                int c = fm_cmp(&fm->ents[i], &fm->ents[j], fm->sort_by);
                swap = fm->sort_desc ? (c < 0) : (c > 0);
            }
            if (swap) {
                fs_dirent_t t = fm->ents[i];
                fm->ents[i] = fm->ents[j];
                fm->ents[j] = t;
            }
        }
    }
    /* drop selections that no longer exist */
    for (int k = fm->nsel - 1; k >= 0; k--)
        if (fm->sel[k] >= fm->n) {
            for (int m = k; m + 1 < fm->nsel; m++) fm->sel[m] = fm->sel[m + 1];
            fm->nsel--;
        }
}

static void fm_go(fileman_t *fm, const char *dir)
{
    char path[300];
    norm_path(dir, path, sizeof(path));
    if (!fs_is_dir(path)) { fm_status(fm, "不是文件夹：%s", path); return; }

    if (fm->back_n < FM_MAX_BACK) {
        strncpy(fm->back[fm->back_n], fm->cwd, 255);
        fm->back[fm->back_n][255] = 0;
        fm->back_n++;
    }
    fm->fwd_n = 0;
    strncpy(fm->cwd, path, sizeof(fm->cwd) - 1);
    fm->cwd[sizeof(fm->cwd) - 1] = 0;
    fm->scroll = 0;
    fm_sel_clear(fm);
    fm_reload(fm);
    fm_status(fm, "%s  ——  %d 个项目", fm->cwd, fm->n);
}

static void fm_back(fileman_t *fm)
{
    if (fm->back_n <= 0) return;
    fm->back_n--;
    if (fm->fwd_n < FM_MAX_BACK) {
        strncpy(fm->fwd[fm->fwd_n], fm->cwd, 255);
        fm->fwd[fm->fwd_n][255] = 0;
        fm->fwd_n++;
    }
    strncpy(fm->cwd, fm->back[fm->back_n], sizeof(fm->cwd) - 1);
    fm->cwd[sizeof(fm->cwd) - 1] = 0;
    fm->scroll = 0;
    fm_sel_clear(fm);
    fm_reload(fm);
}

static void fm_forward(fileman_t *fm)
{
    if (fm->fwd_n <= 0) return;
    fm->fwd_n--;
    if (fm->back_n < FM_MAX_BACK) {
        strncpy(fm->back[fm->back_n], fm->cwd, 255);
        fm->back[fm->back_n][255] = 0;
        fm->back_n++;
    }
    strncpy(fm->cwd, fm->fwd[fm->fwd_n], sizeof(fm->cwd) - 1);
    fm->cwd[sizeof(fm->cwd) - 1] = 0;
    fm->scroll = 0;
    fm_sel_clear(fm);
    fm_reload(fm);
}

static void fm_up(fileman_t *fm)
{
    char up[300];
    path_resolve(fm->cwd, "..", up, sizeof(up));
    fm_go(fm, up);
}

/* --------------------------------------------------------- tree state */
static int fm_is_expanded(fileman_t *fm, const char *path)
{
    for (int i = 0; i < fm->nexpand; i++)
        if (!strcmp(fm->expanded[i], path)) return 1;
    return 0;
}

static void fm_toggle_expand(fileman_t *fm, const char *path)
{
    for (int i = 0; i < fm->nexpand; i++) {
        if (!strcmp(fm->expanded[i], path)) {
            for (int k = i; k + 1 < fm->nexpand; k++)
                strncpy(fm->expanded[k], fm->expanded[k + 1], 255);
            fm->nexpand--;
            return;
        }
    }
    if (fm->nexpand < FM_MAX_EXPAND) {
        strncpy(fm->expanded[fm->nexpand], path, 255);
        fm->expanded[fm->nexpand][255] = 0;
        fm->nexpand++;
    }
}

/* ------------------------------------------------------------ geometry */
/* Layout is recomputed by both the draw and the event handler so that
 * hit testing always agrees with what is on screen. */
typedef struct {
    int ax, ay, aw, ah;       /* main area                                 */
    int sx, sy, sw, sh;       /* sidebar                                   */
    int rows;                 /* visible rows in list view                 */
    int cols;                 /* visible columns in icon view              */
} fm_layout_t;

/* ==================================================================
 *  Breadcrumb bar
 *
 *  Splitting the current path into clickable steps is what modern file
 *  managers use instead of typing into an address field: any ancestor
 *  folder is one click away.  The layout is computed by one function so
 *  that drawing and hit testing can never disagree about where a step
 *  is -- that class of mismatch is exactly what stopped rows in the
 *  list from being clickable.
 * ================================================================== */
typedef struct {
    char path[256];        /* the full path this step leads to          */
    char name[48];         /* what is shown                             */
    int  x, w;             /* screen coordinates of the hit area        */
} crumb_t;

/* Places every real file manager offers down the side, so the folders
 * people actually use are one click away instead of buried in a tree. */
static const struct { const char *label; const char *path; int icon; uint32_t color; }
fm_places[] = {
    { "主目录",   "/home",             ICON_HOME,  0xFF3DAEE9 },
    { "文档",     "/home/Documents",   ICON_FOLDER,  0xFFFDBC4B },
    { "下载",     "/home/Downloads",   ICON_DISK,  0xFF27AE60 },
    { "图片",     "/home/Pictures",    ICON_FOLDER,  0xFF9B59B6 },
    { "便签",     "/home/Notes",       ICON_FOLDER,  0xFFE67E22 },
    { "应用",     "/Applications",     ICON_DISK,  0xFF1ABC9C },
    { "文档库",   "/usr/share/doc",    ICON_FOLDER,  0xFF7F8C8D },
};
#define FM_NPLACES ((int)(sizeof(fm_places) / sizeof(fm_places[0])))

static int fm_crumbs(fileman_t *fm, window_t *w, crumb_t *out, int max)
{
    int n = 0;
    int x = w->cx + 8;

    /* the root is always the first step */
    if (n < max) {
        snprintf(out[n].path, sizeof(out[n].path), "/");
        strncpy(out[n].name, "文件系统", sizeof(out[n].name) - 1);
        out[n].name[sizeof(out[n].name) - 1] = 0;
        out[n].w = gfx_text_width(out[n].name, 0) + 14;
        out[n].x = x;
        x += out[n].w;
        n++;
    }

    /* then every component of the current path */
    const char *p = fm->cwd;
    char acc[256];
    acc[0] = 0;

    while (*p && n < max) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = strchr(p, '/');
        int len = e ? (int)(e - p) : (int)strlen(p);

        if ((int)strlen(acc) + len + 2 < (int)sizeof(acc)) {
            if (acc[0] == 0) snprintf(acc, sizeof(acc), "/%.*s", len, p);
            else {
                size_t o = strlen(acc);
                snprintf(acc + o, sizeof(acc) - o, "/%.*s", len, p);
            }
        }
        strncpy(out[n].path, acc, sizeof(out[n].path) - 1);
        out[n].path[sizeof(out[n].path) - 1] = 0;
        if (len >= (int)sizeof(out[n].name)) len = (int)sizeof(out[n].name) - 1;
        memcpy(out[n].name, p, (size_t)len);
        out[n].name[len] = 0;
        out[n].w = gfx_text_width(out[n].name, 0) + 14;
        out[n].x = x;
        x += out[n].w;
        n++;

        if (!e) break;
        p = e;
    }
    return n;
}

static void fm_layout(window_t *w, fileman_t *fm, fm_layout_t *L)
{
    int sidebar_w = fm->show_tree ? 168 : 0;
    L->sy = w->cy + 63;
    L->sx = w->cx;
    L->sw = sidebar_w;
    L->sh = w->ch - 63 - 22;
    L->ax = w->cx + sidebar_w;
    L->ay = w->cy + 63;
    L->aw = w->cw - sidebar_w;
    L->ah = w->ch - 63 - 22;

    if (fm->view == 0) {
        L->rows = (L->ah - 24) / FM_ROW_H;
        if (L->rows < 1) L->rows = 1;
        L->cols = 1;
    } else {
        L->cols = L->aw / 112;
        if (L->cols < 1) L->cols = 1;
        L->rows = L->ah / 96;
        if (L->rows < 1) L->rows = 1;
    }
}

/* row -> entry index, or -1 */
static int fm_index_at(fileman_t *fm, fm_layout_t *L, int lx, int ly)
{
    if (fm->view == 0) {
        int row = (ly - 24) / FM_ROW_H;
        if (row < 0 || row >= L->rows) return -1;
        {
            int idx = fm->scroll + row;
            return (idx >= 0 && idx < fm->n) ? idx : -1;
        }
    }
    {
        int col = (lx - 8) / 112;
        int row = (ly - 6) / 96;
        if (col < 0 || col >= L->cols || row < 0) return -1;
        {
            int idx = (fm->scroll + row) * L->cols + col;
            return (idx >= 0 && idx < fm->n) ? idx : -1;
        }
    }
}

/* --------------------------------------------------------- tree drawing */
/* Walks the real file system on every frame; there are few enough
 * directories for this to be instant, and it can never go stale. */
typedef struct {
    int x, y, w;
    int *count;
    fileman_t *fm;
    int mx, my;
} tree_ctx_t;

static void fm_draw_tree_rec(tree_ctx_t *c, const char *path, int depth)
{
    fs_dirent_t ents[32];
    int n;
    int dirs[32];

    if (depth > 4) return;
    n = fs_list_dir(path, ents, 32);
    if (n <= 0) return;

    /* keep only directories, sorted by name */
    {
        int m = 0;
        for (int i = 0; i < n; i++)
            if (ents[i].type == 2 && m < 32) dirs[m++] = i;
        n = m;
        for (int i = 0; i < n - 1; i++)
            for (int j = i + 1; j < n; j++)
                if (strcmp(ents[dirs[i]].name, ents[dirs[j]].name) > 0) {
                    int t = dirs[i]; dirs[i] = dirs[j]; dirs[j] = t;
                }
    }

    for (int i = 0; i < n; i++) {
        char full[300];
        int y = c->y + (*c->count) * 22;
        int open;

        if (!strcmp(path, "/")) snprintf(full, sizeof(full), "/%s", ents[dirs[i]].name);
        else snprintf(full, sizeof(full), "%s/%s", path, ents[dirs[i]].name);

        if (y + 22 > c->y + 4000) return;      /* safety                    */
        (*c->count)++;
        if (y < 0) continue;

        open = fm_is_expanded(c->fm, full);
        {
            int cur = !strcmp(full, c->fm->cwd);
            int ind = c->x + 8 + depth * 14;
            if (cur) gfx_fill(c->x + 2, y, c->w - 4, 20, C_ACCENT_DIM);
            else if (hit_rect(c->mx, c->my, c->x + 2, y, c->w - 4, 20))
                gfx_fill(c->x + 2, y, c->w - 4, 20, C_ACCENT_DARK);

            /* disclosure triangle */
            gfx_text(ind, y + 3, open ? "v" : ">", C_TEXT_DIM, 0);
            wm_draw_icon(ind + 14, y + 1, 18, ICON_FOLDER, C_ACCENT);
            gfx_text(ind + 36, y + 4, ents[dirs[i]].name,
                     cur ? C_WHITE : C_TEXT, 0);
        }
        if (open) fm_draw_tree_rec(c, full, depth + 1);
    }
}

/* hit test the tree: returns 1 and fills 'out' if a row was hit */
static int fm_tree_hit_rec(fileman_t *fm, const char *path, int depth,
                           int *row, int want_row, char *out, int max)
{
    fs_dirent_t ents[32];
    int n, dirs[32];

    if (depth > 4) return 0;
    n = fs_list_dir(path, ents, 32);
    if (n <= 0) return 0;
    {
        int m = 0;
        for (int i = 0; i < n; i++)
            if (ents[i].type == 2 && m < 32) dirs[m++] = i;
        n = m;
        for (int i = 0; i < n - 1; i++)
            for (int j = i + 1; j < n; j++)
                if (strcmp(ents[dirs[i]].name, ents[dirs[j]].name) > 0) {
                    int t = dirs[i]; dirs[i] = dirs[j]; dirs[j] = t;
                }
    }
    for (int i = 0; i < n; i++) {
        char full[300];
        if (!strcmp(path, "/")) snprintf(full, sizeof(full), "/%s", ents[dirs[i]].name);
        else snprintf(full, sizeof(full), "%s/%s", path, ents[dirs[i]].name);

        if (*row == want_row) {
            strncpy(out, full, (size_t)(max - 1));
            out[max - 1] = 0;
            return 1;
        }
        (*row)++;
        if (fm_is_expanded(fm, full)) {
            if (fm_tree_hit_rec(fm, full, depth + 1, row, want_row, out, max))
                return 1;
        }
    }
    return 0;
}

/* --------------------------------------------------------- operations */
static void fm_do_new_folder(fileman_t *fm)
{
    char name[40] = "新建文件夹";
    if (gui_prompt("新建文件夹", "名称：", name, sizeof(name))) {
        char path[300];
        if (name[0] == 0) return;
        snprintf(path, sizeof(path), "%s/%s", fm->cwd, name);
        if (!fs_mkdir(path)) gui_message("错误", "无法创建该文件夹。", "确定");
        else fm_status(fm, "已创建 %s", name);
        fm_reload(fm);
    }
}

static void fm_do_new_file(fileman_t *fm)
{
    char name[40] = "新建文件.txt";
    if (gui_prompt("新建文件", "名称：", name, sizeof(name))) {
        char path[300];
        if (name[0] == 0) return;
        snprintf(path, sizeof(path), "%s/%s", fm->cwd, name);
        if (!fs_create(path)) gui_message("错误", "无法创建该文件。", "确定");
        else fm_status(fm, "已创建 %s", name);
        fm_reload(fm);
        open_path(path);
    }
}

static void fm_do_rename(fileman_t *fm)
{
    char path[300], to[300], name[40];
    int i;

    if (fm->nsel != 1) return;
    i = fm->sel[0];
    fm_path_of(fm, i, path, sizeof(path));
    strncpy(name, fm->ents[i].name, sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;

    if (!gui_prompt("重命名", "新名称：", name, sizeof(name))) return;
    if (name[0] == 0) return;
    snprintf(to, sizeof(to), "%s/%s", fm->cwd, name);
    if (!fs_rename(path, to)) gui_message("错误", "无法重命名。", "确定");
    else fm_status(fm, "已重命名为 %s", name);
    fm_reload(fm);
}

static void fm_do_delete(fileman_t *fm)
{
    char msg[200];
    int fail = 0;

    if (fm->nsel == 0) return;
    if (fm->nsel == 1) snprintf(msg, sizeof(msg), "确定删除“%s”吗？", fm->ents[fm->sel[0]].name);
    else snprintf(msg, sizeof(msg), "确定删除这 %d 个项目吗？", fm->nsel);

    if (gui_message("确认", msg, "删除|取消") != 0) return;

    for (int k = 0; k < fm->nsel; k++) {
        char path[300];
        int i = fm->sel[k];
        if (i < 0 || i >= fm->n) continue;
        fm_path_of(fm, i, path, sizeof(path));
        if (!fs_delete(path)) fail++;
    }
    if (fail) gui_message("错误", "部分项目无法删除。", "确定");
    else fm_status(fm, "已删除 %d 个项目", fm->nsel);
    fm_sel_clear(fm);
    fm_reload(fm);
}

static void fm_do_copy(fileman_t *fm, int cut)
{
    fm->clip_n = 0;
    fm->clip_cut = cut;
    for (int k = 0; k < fm->nsel && fm->clip_n < FM_MAX_CLIP; k++) {
        char path[300];
        int i = fm->sel[k];
        if (i < 0 || i >= fm->n) continue;
        fm_path_of(fm, i, path, sizeof(path));
        strncpy(fm->clip[fm->clip_n], path, 255);
        fm->clip[fm->clip_n][255] = 0;
        fm->clip_n++;
    }
    fm_status(fm, "已%s %d 个项目", cut ? "剪切" : "复制", fm->clip_n);
}

static void fm_do_paste(fileman_t *fm)
{
    int fail = 0;

    if (fm->clip_n == 0) return;
    for (int k = 0; k < fm->clip_n; k++) {
        char dest[300];
        const char *slash = strrchr(fm->clip[k], '/');
        const char *base = slash ? slash + 1 : fm->clip[k];

        snprintf(dest, sizeof(dest), "%s/%s", fm->cwd, base);
        if (!strcmp(fm->clip[k], dest)) continue;         /* same place    */

        if (!fs_copy(fm->clip[k], dest)) fail++;
        else if (fm->clip_cut) fs_delete(fm->clip[k]);
    }
    if (fail) gui_message("错误", "部分项目无法粘贴。", "确定");
    else fm_status(fm, "已粘贴 %d 个项目", fm->clip_n);

    if (fm->clip_cut) { fm->clip_n = 0; fm->clip_cut = 0; }
    fm_reload(fm);
}

static void fm_do_open(fileman_t *fm)
{
    if (fm->nsel != 1) return;
    {
        char path[300];
        int i = fm->sel[0];
        fm_path_of(fm, i, path, sizeof(path));
        if (fm->ents[i].type == 2) fm_go(fm, path);
        else open_path(path);
    }
}

static void fm_do_properties(fileman_t *fm)
{
    char info[400];
    char path[300];
    int i = (fm->nsel == 1) ? fm->sel[0] : -1;

    if (i < 0) {
        snprintf(info, sizeof(info),
                 "文件夹：%s\n\n项目数：%d\n可用空间：%u KiB / 共 %u KiB",
                 fm->cwd, fm->n,
                 (unsigned)(fs_free_bytes() / 1024u),
                 (unsigned)(fs_total_bytes() / 1024u));
        gui_message("属性", info, "确定");
        return;
    }
    fm_path_of(fm, i, path, sizeof(path));
    snprintf(info, sizeof(info),
             "名称：%s\n类型：%s\n大小：%u 字节\n位置：%s",
             fm->ents[i].name, fm_type_name(&fm->ents[i]),
             (unsigned)fm->ents[i].size, path);
    gui_message("属性", info, "确定");
}

/* ------------------------------------------------------------- drawing */
static void fm_draw(window_t *w)
{
    fileman_t *fm = (fileman_t *)w->data;
    fm_layout_t L;
    int mx = 0, my = 0;

    if (!fm) return;
    gui_mouse_pos(&mx, &my);
    fm_layout(w, fm, &L);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);

    /* ---- toolbar ---- */
    {
        const char *btns[] = { "<", ">", "^", "主目录", "刷新",
                               "新建文件夹", "新建文件", "重命名",
                               "复制", "剪切", "粘贴", "删除",
                               "视图", "属性" };
        const int nb = (int)(sizeof(btns) / sizeof(btns[0]));
        int bx = w->cx + 6;
        int ty = w->cy + 4;
        for (int i = 0; i < nb; i++) {
            int bw = gfx_text_width(btns[i], 0) + 14;
            int st = hit_rect(mx, my, bx, ty, bw, 24) ? BTN_HOVER : BTN_NORMAL;
            int dis = 0;
            if ((i == 0 && fm->back_n == 0) || (i == 1 && fm->fwd_n == 0)) dis = 1;
            if ((i == 7 || i == 8 || i == 9 || i == 11 || i == 13) && fm->nsel == 0) dis = 1;
            if (i == 10 && fm->clip_n == 0) dis = 1;
            if (dis) gfx_text(bx + 6, ty + 5, btns[i], C_TEXT_DIM, 0);
            else if (i == 11) gui_button_accent(bx, ty, bw, 24, btns[i], st);
            else gui_button(bx, ty, bw, 24, btns[i], st);
            bx += bw + 3;
        }
    }

    /* ---- address bar ---- */
    {
        int ay = w->cy + 34;
        gfx_fill(w->cx + 6, ay, w->cw - 12, 22, C_FIELD);
        gfx_rect(w->cx + 6, ay, w->cw - 12, 22,
                 fm->editing ? C_ACCENT : C_BORDER_LIGHT);
        if (fm->editing) {
            int cw = gfx_text_width(fm->addr, 0);
            gui_field(w->cx + 6, ay, w->cw - 12, 22, fm->addr, cw, 1);
        } else {
            crumb_t cr[16];
            int ncr = fm_crumbs(fm, w, cr, 16);
            for (int i = 0; i < ncr; i++) {
                int last = (i == ncr - 1);
                int hot  = hit_rect(mx, my, cr[i].x - 4, ay, cr[i].w, 22);

                if (hot && !last)
                    gfx_fill_alpha(cr[i].x - 4, ay + 2, cr[i].w, 18,
                                   C_ACCENT, 60);

                gfx_text(cr[i].x, ay + 3, cr[i].name,
                         last ? C_TEXT
                              : (hot ? C_WHITE : C_ACCENT),
                         0);
                if (!last)
                    gfx_text(cr[i].x + cr[i].w - 10, ay + 3, ">",
                             C_TEXT_DIM, 0);
            }
            /* clicking past the last step edits the path by hand */
            if (ncr > 0) {
                int end = cr[ncr - 1].x + cr[ncr - 1].w;
                if (hit_rect(mx, my, end, ay,
                             w->cx + w->cw - 6 - end, 22))
                    gfx_text(end + 2, ay + 3, "  输入路径", C_TEXT_DIM, 0);
            }
        }
    }
    gfx_fill(w->cx, w->cy + 62, w->cw, 1, C_BORDER);

    /* ---- sidebar: the real directory tree ---- */
    if (fm->show_tree) {
        tree_ctx_t c;
        gfx_fill(L.sx, L.sy, L.sw, L.sh, C_WINDOW_ALT);
        gfx_fill(L.sx + L.sw - 1, L.sy, 1, L.sh, C_BORDER);

        /* ---- places: the folders people actually open ---- */
        int py = L.sy + 6;
        for (int i = 0; i < FM_NPLACES; i++) {
            int cur = !strcmp(fm->cwd, fm_places[i].path);
            int hot = hit_rect(mx, my, L.sx + 2, py, L.sw - 4, 24);

            if (cur)      gfx_fill(L.sx + 2, py, L.sw - 4, 22, C_ACCENT_DIM);
            else if (hot) gfx_fill_alpha(L.sx + 2, py, L.sw - 4, 22, C_ACCENT, 40);

            wm_draw_icon(L.sx + 8, py + 2, 18, fm_places[i].icon,
                         fm_places[i].color);
            gfx_text(L.sx + 32, py + 5, fm_places[i].label,
                     cur ? C_WHITE : C_TEXT, 0);
            py += 24;
        }
        py += 4;
        gfx_fill(L.sx + 8, py, L.sw - 16, 1, C_BORDER);
        py += 8;

        {
            int row = 0;
            c.x = L.sx; c.y = py; c.w = L.sw;
            c.count = &row; c.fm = fm; c.mx = mx; c.my = my;
            /* the root itself, then everything under it */
            {
                int cur = !strcmp(fm->cwd, "/");
                if (cur) gfx_fill(L.sx + 2, c.y, L.sw - 4, 20, C_ACCENT_DIM);
                else if (hit_rect(mx, my, L.sx + 2, c.y, L.sw - 4, 20))
                    gfx_fill(L.sx + 2, c.y, L.sw - 4, 20, C_ACCENT_DARK);
                gfx_text(L.sx + 8, c.y + 3, "v", C_TEXT_DIM, 0);
                wm_draw_icon(L.sx + 22, c.y + 1, 18, ICON_DISK, C_ACCENT);
                gfx_text(L.sx + 44, c.y + 4, "文件系统",
                         cur ? C_WHITE : C_TEXT, 0);
                row++;
            }
            fm_draw_tree_rec(&c, "/", 0);
        }
        gfx_fill(L.sx + L.sw - 1, L.sy, 1, L.sh, C_BORDER);
    }

    /* ---- main area ---- */
    gfx_fill(L.ax, L.ay, L.aw, L.ah, C_WINDOW);

    if (fm->view == 0) {
        /* header */
        int hy = L.ay + 2;
        gfx_fill(L.ax, hy, L.aw, 20, C_WINDOW_ALT);
        const char *arrow = fm->sort_desc ? "v" : "^";
        gfx_text(L.ax + 10, hy + 4, "名称", C_TEXT_DIM, 1);
        gfx_text(L.ax + L.aw - 210, hy + 4, "大小", C_TEXT_DIM, 1);
        gfx_text(L.ax + L.aw - 130, hy + 4, "类型", C_TEXT_DIM, 1);
        /* mark which column the list is sorted by */
        {
            int hx = (fm->sort_by == 0) ? L.ax + 10 + gfx_text_width("名称", 1) + 4
                   : (fm->sort_by == 1) ? L.ax + L.aw - 210 + gfx_text_width("大小", 1) + 4
                   : L.ax + L.aw - 130 + gfx_text_width("类型", 1) + 4;
            gfx_text(hx, hy + 4, arrow, C_ACCENT, 1);
        }
        gfx_fill(L.ax, hy + 20, L.aw, 1, C_BORDER);

        for (int r = 0; r < L.rows; r++) {
            int idx = fm->scroll + r;
            int y = L.ay + 24 + r * FM_ROW_H;
            if (idx >= fm->n) break;
            {
                int sel = fm_is_selected(fm, idx);
                char size[32];

                if (sel) gfx_fill(L.ax + 2, y, L.aw - 4, FM_ROW_H - 1, C_ACCENT);
                else if (hit_rect(mx, my, L.ax, y, L.aw, FM_ROW_H))
                    gfx_fill(L.ax + 2, y, L.aw - 4, FM_ROW_H - 1, C_WINDOW_ALT);

                wm_draw_icon(L.ax + 8, y + 2, 18, fm_icon_for(&fm->ents[idx]),
                             sel ? C_WHITE : fm->ents[idx].type == 2 ? C_ACCENT : C_TEXT_DIM);
                gfx_text(L.ax + 32, y + 4, fm->ents[idx].name,
                         sel ? C_WHITE : C_TEXT, 0);

                if (fm->ents[idx].type == 2) strncpy(size, "--", sizeof(size));
                else snprintf(size, sizeof(size), "%u B", (unsigned)fm->ents[idx].size);
                gfx_text(L.ax + L.aw - 210, y + 4, size, sel ? C_WHITE : C_TEXT_DIM, 0);
                gfx_text(L.ax + L.aw - 130, y + 4, fm_type_name(&fm->ents[idx]),
                         sel ? C_WHITE : C_TEXT_DIM, 0);
            }
        }
    } else {
        int per_page = L.rows * L.cols;
        for (int r = 0; r < L.rows; r++) {
            for (int c = 0; c < L.cols; c++) {
                int idx = (fm->scroll + r) * L.cols + c;
                int ix = L.ax + 8 + c * 112;
                int iy = L.ay + 6 + r * 96;
                char label[28];
                int tw;

                if (idx >= fm->n) break;
                if (fm_is_selected(fm, idx))
                    gfx_fill(ix - 2, iy, 108, 88, C_ACCENT_DIM);
                else if (hit_rect(mx, my, ix - 2, iy, 108, 88))
                    gfx_fill(ix - 2, iy, 108, 88, C_WINDOW_ALT);

                wm_draw_icon(ix + 30, iy + 6, 48, fm_icon_for(&fm->ents[idx]), C_ACCENT);

                strncpy(label, fm->ents[idx].name, 27);
                label[27] = 0;
                if ((int)strlen(fm->ents[idx].name) > 13) {
                    memcpy(label, fm->ents[idx].name, 11);
                    label[11] = '.'; label[12] = '.'; label[13] = 0;
                }
                tw = gfx_text_width(label, 0);
                gfx_text(ix + (104 - tw) / 2, iy + 62, label, C_TEXT, 0);
            }
        }
        (void)per_page;
    }

    if (fm->n == 0) gfx_text(L.ax + 16, L.ay + 30, "（此文件夹为空）", C_TEXT_DIM, 0);

    /* ---- status bar ---- */
    {
        int st_y = w->cy + w->ch - 22;
        char st[200];
        gfx_fill(w->cx, st_y, w->cw, 22, C_PANEL);
        gfx_fill(w->cx, st_y, w->cw, 1, C_BORDER);
        if (fm->status[0]) {
            snprintf(st, sizeof(st), "%s", fm->status);
        } else {
            snprintf(st, sizeof(st), "共 %d 个项目", fm->n);
        }
        gfx_text(w->cx + 8, st_y + 3, st, C_TEXT_DIM, 0);
        if (fm->nsel > 0) {
            char sel[40];
            snprintf(sel, sizeof(sel), "已选中 %d 项", fm->nsel);
            gfx_text(w->cx + w->cw - 12 - gfx_text_width(sel, 0), st_y + 3,
                     sel, C_ACCENT, 0);
        }
        {
            char fr[40];
            snprintf(fr, sizeof(fr), "可用 %u KiB",
                     (unsigned)(fs_free_bytes() / 1024u));
            gfx_text(w->cx + w->cw - 130 - gfx_text_width(fr, 0), st_y + 3,
                     fr, C_TEXT_DIM, 0);
        }
    }

    /* ---- context menu ---- */
    if (fm->ctx_open) {
        const char *items[] = { "打开", "重命名", "复制", "剪切",
                                "删除", "属性" };
        const int ni = (int)(sizeof(items) / sizeof(items[0]));
        int mw = 140, mh = ni * 24 + 8;
        gfx_fill_alpha(fm->ctx_x + 3, fm->ctx_y + 3, mw, mh, C_BLACK, 90);
        gfx_fill(fm->ctx_x, fm->ctx_y, mw, mh, C_WINDOW);
        gfx_rect(fm->ctx_x, fm->ctx_y, mw, mh, C_BORDER);
        for (int i = 0; i < ni; i++) {
            int iy = fm->ctx_y + 4 + i * 24;
            if (i == fm->ctx_hover) gfx_fill(fm->ctx_x + 2, iy, mw - 4, 22, C_ACCENT);
            gfx_text(fm->ctx_x + 10, iy + 4, items[i],
                     i == fm->ctx_hover ? C_WHITE : C_TEXT, 0);
        }
    }
}

/* -------------------------------------------------------------- events */
static void fm_open_ctx(fileman_t *fm, int x, int y)
{
    fm->ctx_open = 1;
    fm->ctx_x = x;
    fm->ctx_y = y;
    fm->ctx_hover = -1;
}

static void fm_run_ctx(fileman_t *fm, int item)
{
    switch (item) {
    case 0: fm_do_open(fm); break;
    case 1: fm_do_rename(fm); break;
    case 2: fm_do_copy(fm, 0); break;
    case 3: fm_do_copy(fm, 1); break;
    case 4: fm_do_delete(fm); break;
    case 5: fm_do_properties(fm); break;
    default: break;
    }
}

static void fm_event(window_t *w, event_t *e)
{
    fileman_t *fm = (fileman_t *)w->data;
    fm_layout_t L;

    /* Screen coordinates of the pointer.
     *
     * fm_layout() reports absolute positions because that is what
     * drawing needs, while event coordinates are relative to the client
     * area.  Comparing the two directly -- which is what used to happen
     * here -- shifts every hit test down and to the right by the client
     * origin, so the first few rows of the list could not be clicked at
     * all and the rest selected the wrong entry.  Everything below works
     * in screen coordinates. */
    int scrx = w->cx + e->lx;
    int scry = w->cy + e->ly;

    if (!fm) return;
    fm_layout(w, fm, &L);

    /* ---- keyboard ---- */
    if (e->type == EV_KEY) {
        int mod = e->mods;

        if (fm->editing) {
            if (e->key == KEY_ENTER || e->key == '\n' || e->key == '\r') {
                fm->editing = 0;
                fm_go(fm, fm->addr);
                win_invalidate(w);
                return;
            }
            if (e->key == KEY_ESC) {
                fm->editing = 0;
                win_invalidate(w);
                return;
            }
            if (e->key == KEY_BACKSPACE) {
                int n = (int)strlen(fm->addr);
                if (n > 0) fm->addr[n - 1] = 0;
                win_invalidate(w);
                return;
            }
            if (e->key >= 32 && e->key < 127 &&
                (int)strlen(fm->addr) < (int)sizeof(fm->addr) - 2) {
                int n = (int)strlen(fm->addr);
                fm->addr[n] = (char)e->key;
                fm->addr[n + 1] = 0;
                win_invalidate(w);
            }
            return;
        }

        /* Ctrl+C / Ctrl+X / Ctrl+V */
        if (mod & MOD_CTRL) {
            if (e->key == 3)  { fm_do_copy(fm, 0); win_invalidate(w); return; }
            if (e->key == 24) { fm_do_copy(fm, 1); win_invalidate(w); return; }
            if (e->key == 22) { fm_do_paste(fm);   win_invalidate(w); return; }
            if (e->key == 1)  {
                fm_sel_clear(fm);
                for (int i = 0; i < fm->n && fm->nsel < FM_MAX_SEL; i++) fm->sel[fm->nsel++] = i;
                win_invalidate(w);
                return;
            }
        }
        /* Backspace goes up a level, as in every other file manager */
        if (e->key == KEY_BACKSPACE) { fm_up(fm); win_invalidate(w); return; }

        /* Arrow keys move the selection; Enter then opens it */
        if (e->key == KEY_UP || e->key == KEY_DOWN) {
            if (fm->n > 0) {
                int cur = (fm->nsel == 1) ? fm->sel[0] : -1;
                int next;
                if (e->key == KEY_DOWN) next = (cur < 0) ? 0 : cur + 1;
                else next = (cur < 0) ? fm->n - 1 : cur - 1;
                if (next < 0) next = 0;
                if (next >= fm->n) next = fm->n - 1;
                fm_sel_single(fm, next);
                fm->anchor = next;
                /* keep the chosen row visible */
                if (next < fm->scroll) fm->scroll = next;
                else if (fm->view == 0 && next >= fm->scroll + L.rows)
                    fm->scroll = next - L.rows + 1;
                fm_status(fm, "%s", fm->ents[next].name);
            }
            win_invalidate(w);
            return;
        }

        if (e->key == KEY_F2)    { fm_do_rename(fm);  win_invalidate(w); return; }
        if (e->key == KEY_DELETE){ fm_do_delete(fm);  win_invalidate(w); return; }
        if (e->key == KEY_ENTER) { fm_do_open(fm);    win_invalidate(w); return; }
        if (e->key == 27 && fm->ctx_open) { fm->ctx_open = 0; win_invalidate(w); return; }
        return;
    }

    if (e->type != EV_MOUSE_DOWN) {
        if (e->type == EV_MOUSE_MOVE && fm->ctx_open) {
            fm->ctx_hover = -1;
            if (e->mx >= fm->ctx_x && e->mx < fm->ctx_x + 140) {
                int k = (e->my - fm->ctx_y - 4) / 24;
                if (k >= 0 && k < 6 && e->my >= fm->ctx_y + 4) fm->ctx_hover = k;
            }
            win_invalidate(w);
        }
        return;
    }

    /* right click: context menu */
    if (e->button == 3) {
        int idx = -1;
        if (scrx >= L.ax && scrx < L.ax + L.aw &&
            scry >= L.ay && scry < L.ay + L.ah)
            idx = fm_index_at(fm, &L, scrx - L.ax, scry - L.ay);
        if (idx >= 0 && !fm_is_selected(fm, idx)) fm_sel_single(fm, idx);
        fm_open_ctx(fm, scrx, scry);
        win_invalidate(w);
        return;
    }
    if (e->button != 1) return;

    /* context menu first */
    if (fm->ctx_open) {
        if (e->mx >= fm->ctx_x && e->mx < fm->ctx_x + 140 &&
            e->my >= fm->ctx_y && e->my < fm->ctx_y + 6 * 24 + 8) {
            int k = (e->my - fm->ctx_y - 4) / 24;
            fm->ctx_open = 0;
            if (k >= 0 && k < 6) fm_run_ctx(fm, k);
        } else {
            fm->ctx_open = 0;
        }
        win_invalidate(w);
        return;
    }

    /* ---- toolbar ---- */
    {
        const char *btns[] = { "<", ">", "^", "主目录", "刷新",
                               "新建文件夹", "新建文件", "重命名",
                               "复制", "剪切", "粘贴", "删除",
                               "视图", "属性" };
        const int nb = (int)(sizeof(btns) / sizeof(btns[0]));
        int bx = w->cx + 6;
        int ty = w->cy + 4;
        for (int i = 0; i < nb; i++) {
            int bw = gfx_text_width(btns[i], 0) + 14;
            if (hit_rect(e->mx, e->my, bx, ty, bw, 24)) {
                switch (i) {
                case 0: fm_back(fm); break;
                case 1: fm_forward(fm); break;
                case 2: fm_up(fm); break;
                case 3: fm_go(fm, "/home"); break;
                case 4: fm_reload(fm);
                        fm_status(fm, "%s  ——  %d 个项目", fm->cwd, fm->n);
                        break;
                case 5: fm_do_new_folder(fm); break;
                case 6: fm_do_new_file(fm); break;
                case 7: fm_do_rename(fm); break;
                case 8: fm_do_copy(fm, 0); break;
                case 9: fm_do_copy(fm, 1); break;
                case 10: fm_do_paste(fm); break;
                case 11: fm_do_delete(fm); break;
                case 12: fm->view = !fm->view; fm->scroll = 0; break;
                case 13: fm_do_properties(fm); break;
                default: break;
                }
                win_invalidate(w);
                return;
            }
            bx += bw + 3;
        }
    }

    /* ---- address bar / breadcrumbs ---- */
    if (hit_rect(scrx, scry, w->cx + 6, w->cy + 34, w->cw - 12, 22)) {
        crumb_t cr[16];
        int ncr = fm_crumbs(fm, w, cr, 16);
        int hitcrumb = -1;
        for (int i = 0; i < ncr; i++)
            if (scrx >= cr[i].x - 4 && scrx < cr[i].x + cr[i].w) hitcrumb = i;

        /* the last step is where we already are; clicking past the end
         * of the trail switches to typing a path instead */
        if (hitcrumb >= 0 && hitcrumb == ncr - 1) hitcrumb = -1;

        if (hitcrumb >= 0) {
            fm_go(fm, cr[hitcrumb].path);
            win_invalidate(w);
            return;
        }
        fm->editing = 1;
        strncpy(fm->addr, fm->cwd, sizeof(fm->addr) - 1);
        fm->addr[sizeof(fm->addr) - 1] = 0;
        win_invalidate(w);
        return;
    }
    if (fm->editing) { fm->editing = 0; win_invalidate(w); }

    /* ---- sidebar tree ---- */
    if (fm->show_tree && scrx >= L.sx && scrx < L.sx + L.sw &&
        scry >= L.sy && scry < L.sy + L.ah) {

        /* places come first: they sit above the tree */
        int py = L.sy + 6;
        for (int i = 0; i < FM_NPLACES; i++) {
            if (scrx >= L.sx + 2 && scrx < L.sx + L.sw - 2 &&
                scry >= py && scry < py + 24) {
                fm_go(fm, fm_places[i].path);
                win_invalidate(w);
                return;
            }
            py += 24;
        }

        int row = (scry - L.sy - 6) / 22;
        if (row == 0) { fm_go(fm, "/"); win_invalidate(w); return; }
        {
            char path[300];
            int r = 1;
            if (fm_tree_hit_rec(fm, "/", 0, &r, row, path, sizeof(path))) {
                /* clicking an already-expanded node navigates into it */
                if (fm_is_expanded(fm, path) && !strcmp(path, fm->cwd))
                    fm_toggle_expand(fm, path);
                else if (!strcmp(path, fm->cwd))
                    fm_toggle_expand(fm, path);
                else
                    fm_go(fm, path);
                win_invalidate(w);
                return;
            }
        }
    }

    /* ---- column headers: click to sort ---- */
    if (fm->view == 0 &&
        scrx >= L.ax && scrx < L.ax + L.aw &&
        scry >= L.ay + 2 && scry < L.ay + 24) {
        int want = fm->sort_by;
        if (scrx < L.ax + L.aw - 210 + 40) want = 0;            /* 名称   */
        else if (scrx < L.ax + L.aw - 130 + 40) want = 1;       /* 大小   */
        else want = 2;                                          /* 类型   */

        if (want == fm->sort_by) fm->sort_desc = !fm->sort_desc;
        else { fm->sort_by = want; fm->sort_desc = 0; }
        fm_reload(fm);
        fm_status(fm, "排序：%s %s",
                  want == 0 ? "名称" : (want == 1 ? "大小" : "类型"),
                  fm->sort_desc ? "降序" : "升序");
        win_invalidate(w);
        return;
    }

    /* ---- main area ---- */
    if (scrx >= L.ax && scrx < L.ax + L.aw &&
        scry >= L.ay && scry < L.ay + L.ah) {
        int idx = fm_index_at(fm, &L, scrx - L.ax, scry - L.ay);
        int ctrl = (e->mods & MOD_CTRL) ? 1 : 0;
        int shift = (e->mods & MOD_SHIFT) ? 1 : 0;

        if (idx < 0) {
            fm_sel_clear(fm);
            win_invalidate(w);
            return;
        }

        if (shift && fm->anchor >= 0) {
            fm_sel_range(fm, fm->anchor, idx);
        } else if (ctrl) {
            if (fm_is_selected(fm, idx)) {
                int pos = -1;
                for (int k = 0; k < fm->nsel; k++) if (fm->sel[k] == idx) pos = k;
                if (pos >= 0) {
                    for (int k = pos; k + 1 < fm->nsel; k++) fm->sel[k] = fm->sel[k + 1];
                    fm->nsel--;
                }
            } else fm_sel_add(fm, idx);
            fm->anchor = idx;
        } else {
            fm_sel_single(fm, idx);
        }

        /* double click opens */
        {
            static uint32_t last_ms = 0;
            static int last_idx = -1;
            uint32_t now = (uint32_t)uptime_ms();
            if (idx == last_idx && (now - last_ms) < 450) {
                last_ms = 0;
                fm_do_open(fm);
            } else {
                last_ms = now;
                last_idx = idx;
            }
        }
        fm_status(fm, "%s", fm->ents[idx].name);
        win_invalidate(w);
        return;
    }

    fm_sel_clear(fm);
    win_invalidate(w);
}

static void fm_destroy(window_t *w)
{
    if (w->data) kfree(w->data);
    w->data = NULL;
}

void app_files(void)
{
    fileman_t *fm = (fileman_t *)kcalloc(1, sizeof(fileman_t));
    window_t *w;

    if (!fm) return;
    strncpy(fm->cwd, "/home", sizeof(fm->cwd) - 1);
    fm->anchor = -1;
    fm->view = 0;
    fm->sort_by = 0;
    fm->show_tree = 1;
    fm->props_open = -1;

    /* start with the current folder's branch expanded */
    strncpy(fm->expanded[fm->nexpand], "/", 255);
    fm->nexpand++;
    strncpy(fm->expanded[fm->nexpand], "/home", 255);
    fm->nexpand++;

    fm_reload(fm);
    fm_status(fm, "%s  ——  %d 个项目", fm->cwd, fm->n);

    w = win_create("文件管理器", 70, 46, 880, 560, WIN_DECOR | WIN_RESIZE);
    if (!w) { kfree(fm); return; }
    w->data = fm;
    w->on_draw = fm_draw;
    w->on_event = fm_event;
    w->on_destroy = fm_destroy;
    w->min_w = 520;
    w->min_h = 320;
}

/* ==================================================================== */
/*                            text editor                               */
/* ==================================================================== */
typedef struct {
    textbuf_t *tb;
    char       path[256];
    int        row, col;
    int        scroll_row;
    int        scroll_col;
    int        dirty;
} editor_t;

static void ed_draw(window_t *w)
{
    editor_t *ed = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    /* toolbar */
    int ty = w->cy + 4;
    const char *btns[] = { "保存", "另存为", "重新加载", "关闭" };
    int bx = w->cx + 6;
    for (int i = 0; i < 4; i++) {
        int bw = gfx_text_width(btns[i], 0) + 18;
        int state = hit_rect(mx, my, bx, ty, bw, 24) ? BTN_HOVER : BTN_NORMAL;
        if (i == 0) gui_button_accent(bx, ty, bw, 24, btns[i], state);
        else gui_button(bx, ty, bw, 24, btns[i], state);
        bx += bw + 4;
    }
    gfx_fill(w->cx, w->cy + 34, w->cw, 1, C_BORDER);

    int area_y = w->cy + 36;
    int area_h = w->ch - 36 - 22;
    int gutter = 34;
    gfx_fill(w->cx, area_y, w->cw, area_h, 0xFF1B1E20);
    gfx_fill(w->cx + gutter - 2, area_y, 1, area_h, C_BORDER);

    int rows = area_h / (FONT_H + 2);
    int cols = (w->cw - gutter - 8) / FONT_W;

    for (int i = 0; i < rows; i++) {
        int line = ed->scroll_row + i;
        if (line >= ed->tb->count) break;
        int y = area_y + 2 + i * (FONT_H + 2);

        char num[8];
        snprintf(num, sizeof(num), "%4d", line + 1);
        gfx_text(w->cx + 4, y, num, C_TEXT_DIM, 0);

        char text[256];
        strncpy(text, ed->tb->lines[line], 255);
        text[255] = 0;
        int len = (int)strlen(text);
        int start = 0;
        if (ed->scroll_col < len) start = ed->scroll_col;
        if (len - start > cols - 1) text[start + cols - 1] = 0;

        gfx_text(w->cx + gutter + 2, y, text + start, C_TEXT, 0);
    }

    /* cursor */
    int crow = ed->row - ed->scroll_row;
    int ccol = ed->col - ed->scroll_col;
    if (crow >= 0 && crow < rows && ccol >= 0 && ccol < cols &&
        ((int)(timer_ticks() / 30) & 1)) {
        gfx_fill(w->cx + gutter + 2 + ccol * FONT_W,
                 area_y + 2 + crow * (FONT_H + 2), FONT_W, FONT_H, C_ACCENT);
    }

    /* status bar */
    int st_y = w->cy + w->ch - 22;
    gfx_fill(w->cx, st_y, w->cw, 22, C_PANEL);
    gfx_fill(w->cx, st_y, w->cw, 1, C_BORDER);
    char st[200];
    snprintf(st, sizeof(st), "%s   Ln %d, Col %d   %d lines%s",
             ed->path, ed->row + 1, ed->col + 1, ed->tb->count,
             ed->dirty ? "   [modified]" : "");
    gfx_text(w->cx + 8, st_y + 3, st, C_TEXT_DIM, 0);
}

static void ed_clamp(editor_t *ed)
{
    if (ed->row < 0) ed->row = 0;
    if (ed->row >= ed->tb->count) ed->row = ed->tb->count - 1;
    int len = (int)strlen(ed->tb->lines[ed->row]);
    if (ed->col > len) ed->col = len;
    if (ed->col < 0) ed->col = 0;
}

static void ed_event(window_t *w, event_t *e)
{
    editor_t *ed = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    if (e->type == EV_MOUSE_DOWN && e->button == 1) {
        int ty = w->cy + 4;
        const char *btns[] = { "保存", "另存为", "重新加载", "关闭" };
        int bx = w->cx + 6;
        for (int i = 0; i < 4; i++) {
            int bw = gfx_text_width(btns[i], 0) + 18;
            if (hit_rect(e->mx, e->my, bx, ty, bw, 24)) {
                if (i == 0) {
                    if (tb_save(ed->tb, ed->path)) {
                        ed->dirty = 0;
                        gui_notify("文件已保存");
                    } else {
                        gui_message("错误", "无法保存该文件。", "OK");
                    }
                } else if (i == 1) {
                    char name[200];
                    strncpy(name, ed->path, sizeof(name) - 1);
                    if (gui_prompt("另存为", "保存位置：", name, sizeof(name))) {
                        if (tb_save(ed->tb, name)) {
                            strncpy(ed->path, name, sizeof(ed->path) - 1);
                            ed->dirty = 0;
                            win_set_title(w, ed->path);
                        }
                    }
                } else if (i == 2) {
                    tb_load(ed->tb, ed->path);
                    ed->row = 0; ed->col = 0; ed->dirty = 0;
                } else {
                    if (ed->dirty) {
                        if (gui_message("关闭", "要保存修改吗？", "Save|Discard|Cancel") == 0)
                            tb_save(ed->tb, ed->path);
                    }
                    win_destroy(w);
                    return;
                }
                win_invalidate(w);
                return;
            }
            bx += bw + 4;
        }

        /* click to position the caret */
        int area_y = w->cy + 36;
        int area_h = w->ch - 36 - 22;
        int gutter = 34;
        if (e->ly > 36 && e->ly < 36 + area_h && e->lx > gutter) {
            int row = ed->scroll_row + (e->ly - 36 - 2) / (FONT_H + 2);
            int col = ed->scroll_col + (e->lx - gutter - 2) / FONT_W;
            ed->row = row;
            ed->col = col;
            ed_clamp(ed);
            win_invalidate(w);
        }
        return;
    }

    if (e->type == EV_KEY) {
        int k = e->key;
        if (e->mods & MOD_CTRL) {
            if (k == 's' || k == 19) {
                if (tb_save(ed->tb, ed->path)) {
                    ed->dirty = 0;
                    gui_notify("文件已保存");
                }
                win_invalidate(w);
                return;
            }
        }
        int rows_vis = (w->ch - 36 - 22) / (FONT_H + 2);

        switch (k) {
        case KEY_UP:
            if (ed->row > 0) { ed->row--; ed_clamp(ed); }
            if (ed->row < ed->scroll_row) ed->scroll_row = ed->row;
            break;
        case KEY_DOWN:
            if (ed->row < ed->tb->count - 1) { ed->row++; ed_clamp(ed); }
            if (ed->row >= ed->scroll_row + rows_vis)
                ed->scroll_row = ed->row - rows_vis + 1;
            break;
        case KEY_LEFT:
            if (ed->col > 0) ed->col--;
            else if (ed->row > 0) {
                ed->row--;
                ed->col = (int)strlen(ed->tb->lines[ed->row]);
            }
            break;
        case KEY_RIGHT:
            if (ed->col < (int)strlen(ed->tb->lines[ed->row])) ed->col++;
            else if (ed->row < ed->tb->count - 1) { ed->row++; ed->col = 0; }
            break;
        case KEY_HOME: ed->col = 0; break;
        case KEY_END:  ed->col = (int)strlen(ed->tb->lines[ed->row]); break;
        case KEY_PGUP:
            ed->scroll_row -= rows_vis - 1; ed->row -= rows_vis - 1;
            if (ed->scroll_row < 0) ed->scroll_row = 0;
            ed_clamp(ed);
            break;
        case KEY_PGDN:
            ed->scroll_row += rows_vis - 1; ed->row += rows_vis - 1;
            if (ed->scroll_row > ed->tb->count - 1) ed->scroll_row = ed->tb->count - 1;
            ed_clamp(ed);
            break;
        case KEY_ENTER:
            tb_break_line(ed->tb, ed->row, ed->col);
            ed->row++;
            ed->col = 0;
            ed->dirty = 1;
            break;
        case KEY_BACKSPACE:
            if (ed->col > 0) {
                tb_delete_char(ed->tb, ed->row, ed->col - 1);
                ed->col--;
                ed->dirty = 1;
            } else if (ed->row > 0) {
                ed->col = (int)strlen(ed->tb->lines[ed->row - 1]);
                tb_join_line(ed->tb, ed->row);
                ed->row--;
                ed->dirty = 1;
            }
            break;
        case KEY_DELETE:
            if (ed->col < (int)strlen(ed->tb->lines[ed->row])) {
                tb_delete_char(ed->tb, ed->row, ed->col);
                ed->dirty = 1;
            } else if (ed->row < ed->tb->count - 1) {
                tb_join_line(ed->tb, ed->row + 1);
                ed->dirty = 1;
            }
            break;
        case KEY_TAB:
            tb_insert_char(ed->tb, ed->row, ed->col, ' ');
            tb_insert_char(ed->tb, ed->row, ed->col, ' ');
            tb_insert_char(ed->tb, ed->row, ed->col, ' ');
            tb_insert_char(ed->tb, ed->row, ed->col, ' ');
            ed->col += 4;
            ed->dirty = 1;
            break;
        default:
            if (k >= 32 && k < 127) {
                tb_insert_char(ed->tb, ed->row, ed->col, (char)k);
                ed->col++;
                ed->dirty = 1;
            }
            break;
        }
        ed_clamp(ed);
        win_invalidate(w);
    }
}

static void ed_destroy(window_t *w)
{
    editor_t *ed = w->data;
    if (ed) {
        if (ed->tb) tb_free(ed->tb);
        kfree(ed);
    }
    w->data = NULL;
}

void app_editor_open(const char *path)
{
    editor_t *ed = kcalloc(1, sizeof(editor_t));
    if (!ed) return;
    ed->tb = tb_new();
    if (!ed->tb) { kfree(ed); return; }
    strncpy(ed->path, path, sizeof(ed->path) - 1);
    if (fs_exists(path)) tb_load(ed->tb, path);

    char title[300];
    snprintf(title, sizeof(title), "Editor -- %s", path);
    window_t *w = win_create(title, 100, 70, 700, 480, WIN_DECOR | WIN_RESIZE);
    if (!w) { tb_free(ed->tb); kfree(ed); return; }
    w->data = ed;
    w->on_draw = ed_draw;
    w->on_event = ed_event;
    w->on_destroy = ed_destroy;
    w->min_w = 320;
    w->min_h = 220;
}

void app_editor(void) { app_editor_open("/home/notes.txt"); }

/* ==================================================================== */
/*                             calculator                               */
/* ==================================================================== */
typedef struct {
    char display[64];
    double acc;
    char   op;
    int    fresh;
} calc_t;

static const char *calc_keys[5][4] = {
    { "C",  "<-", "%",  "/" },
    { "7",  "8",  "9",  "*" },
    { "4",  "5",  "6",  "-" },
    { "1",  "2",  "3",  "+" },
    { "0",  ".",  "+/-", "=" }
};

static void calc_apply(calc_t *c)
{
    double v = atof_simple(c->display);
    switch (c->op) {
    case '+': c->acc += v; break;
    case '-': c->acc -= v; break;
    case '*': c->acc *= v; break;
    case '/': if (v != 0.0) c->acc /= v; break;
    default:  c->acc = v; break;
    }
    fmt_double(c->acc, c->display, sizeof(c->display));
    c->fresh = 1;
}

static void calc_press(calc_t *c, const char *key)
{
    if (!strcmp(key, "C")) { c->acc = 0; c->op = 0; c->display[0] = '0';
                             c->display[1] = 0; c->fresh = 1; return; }
    if (!strcmp(key, "<-")) {
        int l = (int)strlen(c->display);
        if (l > 1) c->display[l - 1] = 0;
        else { c->display[0] = '0'; c->display[1] = 0; }
        return;
    }
    if (!strcmp(key, "+/-")) {
        if (c->display[0] == '-') memmove(c->display, c->display + 1, strlen(c->display));
        else {
            char t[64];
            snprintf(t, sizeof(t), "-%s", c->display);
            strcpy(c->display, t);
        }
        return;
    }
    if (!strcmp(key, "%")) {
        double v = atof_simple(c->display) / 100.0;
        fmt_double(v, c->display, sizeof(c->display));
        c->fresh = 1;
        return;
    }
    if (!strcmp(key, "=")) { calc_apply(c); c->op = 0; return; }
    if (!strcmp(key, "+") || !strcmp(key, "-") ||
        !strcmp(key, "*") || !strcmp(key, "/")) {
        calc_apply(c);
        c->op = key[0];
        return;
    }
    if (c->fresh && strcmp(key, ".")) { c->display[0] = 0; c->fresh = 0; }
    if (strlen(c->display) < 40) strcat(c->display, key);
}

static void calc_draw(window_t *w)
{
    calc_t *c = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW_ALT);

    gfx_fill(w->cx + 10, w->cy + 10, w->cw - 20, 46, C_FIELD);
    gfx_rect(w->cx + 10, w->cy + 10, w->cw - 20, 46, C_BORDER_LIGHT);
    int tw = gfx_text_width(c->display, 1) * 2;
    int tx = w->cx + w->cw - 20 - tw;
    if (tx < w->cx + 18) tx = w->cx + 18;
    gfx_text_s(tx, w->cy + 22, c->display, C_WHITE, 1, 2);

    for (int r = 0; r < 5; r++) {
        for (int col = 0; col < 4; col++) {
            int bx = w->cx + 10 + col * ((w->cw - 20) / 4);
            int by = w->cy + 66 + r * 42;
            int bw = (w->cw - 20) / 4 - 6;
            int bh = 36;
            int hover = hit_rect(mx, my, bx, by, bw, bh);
            int accent = (col == 3) || (r == 4 && col == 3);
            if (accent) gui_button_accent(bx, by, bw, bh, calc_keys[r][col],
                                          hover ? BTN_HOVER : BTN_NORMAL);
            else gui_button(bx, by, bw, bh, calc_keys[r][col],
                            hover ? BTN_HOVER : BTN_NORMAL);
        }
    }
}

static void calc_event(window_t *w, event_t *e)
{
    calc_t *c = w->data;

    if (e->type == EV_MOUSE_DOWN && e->button == 1) {
        for (int r = 0; r < 5; r++) {
            for (int col = 0; col < 4; col++) {
                int bx = w->cx + 10 + col * ((w->cw - 20) / 4);
                int by = w->cy + 66 + r * 42;
                int bw = (w->cw - 20) / 4 - 6;
                if (hit_rect(e->mx, e->my, bx, by, bw, 36)) {
                    calc_press(c, calc_keys[r][col]);
                    win_invalidate(w);
                    return;
                }
            }
        }
        return;
    }

    if (e->type == EV_KEY) {
        int k = e->key;
        char one[2] = { 0, 0 };
        if (k >= '0' && k <= '9') { one[0] = (char)k; calc_press(c, one); }
        else if (k == '+') calc_press(c, "+");
        else if (k == '-') calc_press(c, "-");
        else if (k == '*') calc_press(c, "*");
        else if (k == '/') calc_press(c, "/");
        else if (k == '.') calc_press(c, ".");
        else if (k == KEY_ENTER || k == '=') calc_press(c, "=");
        else if (k == KEY_BACKSPACE) calc_press(c, "<-");
        else if (k == KEY_ESC) calc_press(c, "C");
        win_invalidate(w);
    }
}

static void calc_destroy(window_t *w)
{
    if (w->data) kfree(w->data);
    w->data = NULL;
}

void app_calc(void)
{
    calc_t *c = kcalloc(1, sizeof(calc_t));
    if (!c) return;
    strcpy(c->display, "0");
    window_t *w = win_create("计算器", 300, 120, 300, 320, WIN_DECOR);
    if (!w) { kfree(c); return; }
    w->data = c;
    w->on_draw = calc_draw;
    w->on_event = calc_event;
    w->on_destroy = calc_destroy;
}

/* ==================================================================== */
/*                           system monitor                             */
/* ==================================================================== */
typedef struct {
    int      samples[120];
    int      nsamp;
    uint32_t last_tick;
} mon_t;

static void bar(int x, int y, int w, int h, uint32_t used, uint32_t total,
                const char *label)
{
    gfx_text(x, y, label, C_TEXT, 0);
    int by = y + 18;
    gfx_fill(x, by, w, h, C_FIELD);
    gfx_rect(x, by, w, h, C_BORDER_LIGHT);
    int fill = 0;
    if (total) fill = (int)((uint64_t)used * (uint64_t)(w - 4) / (uint64_t)total);
    if (fill > w - 4) fill = w - 4;
    if (fill > 0) gfx_fill(x + 2, by + 2, fill, h - 4, C_ACCENT);

    char txt[64];
    snprintf(txt, sizeof(txt), "%u / %u KiB (%u%%)",
             (unsigned)(used / 1024u), (unsigned)(total / 1024u),
             total ? (unsigned)(used * 100u / total) : 0u);
    gfx_text(x + w + 10, by + (h - FONT_H) / 2, txt, C_TEXT_DIM, 0);
}

static void mon_draw(window_t *w)
{
    mon_t *m = w->data;

    /* sample the heap once per second */
    uint32_t now = timer_ticks();
    if (now - m->last_tick >= HZ) {
        m->last_tick = now;
        int v = (int)(heap_used() / 1024u);
        if (m->nsamp < 120) m->samples[m->nsamp++] = v;
        else {
            for (int i = 0; i < 119; i++) m->samples[i] = m->samples[i + 1];
            m->samples[119] = v;
        }
    }

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);
    gui_panel_title(w->cx, w->cy + 4, w->cw, "资源占用");

    int y = w->cy + 26;
    uint32_t used = (uint32_t)heap_used(), total = (uint32_t)heap_total();
    bar(w->cx + 12, y, 220, 18, used, total, "内核堆");
    y += 44;
    bar(w->cx + 12, y, 220, 18, fs_used_bytes(), fs_total_bytes(), "NovaFS 映像");
    y += 44;

    /* heap history graph */
    gfx_text(w->cx + 12, y, "Heap usage history", C_TEXT, 0);
    int gx = w->cx + 12, gy = y + 18, gw = w->cw - 24, gh = 70;
    gfx_fill(gx, gy, gw, gh, C_FIELD);
    gfx_rect(gx, gy, gw, gh, C_BORDER_LIGHT);
    int peak = 1;
    for (int i = 0; i < m->nsamp; i++) if (m->samples[i] > peak) peak = m->samples[i];
    for (int i = 1; i < m->nsamp; i++) {
        int x0 = gx + (i - 1) * gw / 120;
        int x1 = gx + i * gw / 120;
        int y0 = gy + gh - 2 - (m->samples[i - 1] * (gh - 6)) / peak;
        int y1 = gy + gh - 2 - (m->samples[i] * (gh - 6)) / peak;
        gfx_line(x0, y0, x1, y1, C_ACCENT);
    }
    y = gy + gh + 12;

    /* system info */
    char line[160];
    snprintf(line, sizeof(line), "Uptime    : %u s", (unsigned)(uptime_ms() / 1000u));
    gfx_text(w->cx + 12, y, line, C_TEXT, 0); y += 18;
    snprintf(line, sizeof(line), "Display   : %ux%ux%u",
             g_fb.width, g_fb.height, g_fb.bpp);
    gfx_text(w->cx + 12, y, line, C_TEXT, 0); y += 18;
    snprintf(line, sizeof(line), "Detected  : %u MiB RAM", g_boot->mem_high_kb / 1024u);
    gfx_text(w->cx + 12, y, line, C_TEXT, 0); y += 18;
    snprintf(line, sizeof(line), "Network   : %s", net_link_up() ? net_ip_string() : "offline");
    gfx_text(w->cx + 12, y, line, C_TEXT, 0); y += 26;

    /* window list */
    gui_panel_title(w->cx, y, w->cw, "窗口");
    y += 22;
    int n = 0;
    for (window_t *ww = win_list_head(); ww && n < 12; ww = ww->next) {
        snprintf(line, sizeof(line), "%2d  %-40s %s", ww->id, ww->title,
                 (ww->flags & WIN_FOCUSED) ? "active" : "");
        gfx_text(w->cx + 12, y, line, ww->flags & WIN_FOCUSED ? C_ACCENT : C_TEXT, 0);
        y += 17;
        n++;
    }
}

static void mon_destroy(window_t *w)
{
    if (w->data) kfree(w->data);
    w->data = NULL;
}

void app_monitor(void)
{
    mon_t *m = kcalloc(1, sizeof(mon_t));
    if (!m) return;
    window_t *w = win_create("系统监视器", 120, 60, 520, 520, WIN_DECOR);
    if (!w) { kfree(m); return; }
    w->data = m;
    w->on_draw = mon_draw;
    w->on_destroy = mon_destroy;
}

/* ==================================================================== */
/*                                clock                                 */
/* ==================================================================== */
static void clock_draw(window_t *w)
{
    struct rtc_time t;
    rtc_now(&t);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);
    int cx = w->cx + w->cw / 2;
    int cy = w->cy + 140;
    int r = 96;

    gfx_circle_fill(cx, cy, r + 6, C_WINDOW_ALT);
    gfx_circle(cx, cy, r + 6, C_BORDER_LIGHT);
    gfx_circle_fill(cx, cy, r, 0xFF1B1E20);

    for (int i = 0; i < 12; i++) {
        double ang = (double)i * 3.14159265 / 6.0 - 1.57079633;
        int x1 = cx + (int)(cos_rad(ang) * (double)(r - 10));
        int y1 = cy + (int)(sin_rad(ang) * (double)(r - 10));
        int x2 = cx + (int)(cos_rad(ang) * (double)(r - 4));
        int y2 = cy + (int)(sin_rad(ang) * (double)(r - 4));
        gfx_line(x1, y1, x2, y2, i % 3 == 0 ? C_TEXT : C_TEXT_DIM);
    }

    double ha = ((double)(t.hour % 12) + (double)t.min / 60.0) * 3.14159265 / 6.0 - 1.57079633;
    double ma = ((double)t.min + (double)t.sec / 60.0) * 3.14159265 / 30.0 - 1.57079633;
    double sa = (double)t.sec * 3.14159265 / 30.0 - 1.57079633;

    gfx_line(cx, cy, cx + (int)(cos_rad(ha) * (double)(r * 0.48)),
             cy + (int)(sin_rad(ha) * (double)(r * 0.48)), C_WHITE);
    gfx_line(cx, cy, cx + (int)(cos_rad(ma) * (double)(r * 0.70)),
             cy + (int)(sin_rad(ma) * (double)(r * 0.70)), C_TEXT);
    gfx_line(cx, cy, cx + (int)(cos_rad(sa) * (double)(r * 0.82)),
             cy + (int)(sin_rad(sa) * (double)(r * 0.82)), C_ACCENT);
    gfx_circle_fill(cx, cy, 4, C_ACCENT);

    char buf[64];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", t.hour, t.min, t.sec);
    int tw = gfx_text_width(buf, 1) * 2;
    gfx_text_s(cx - tw / 2, w->cy + 250, buf, C_WHITE, 1, 2);

    snprintf(buf, sizeof(buf), "%s, %s %d, %d",
             rtc_wday_name(t.wday), rtc_month_name(t.mon), t.day, t.year);
    tw = gfx_text_width(buf, 0);
    gfx_text(cx - tw / 2, w->cy + 290, buf, C_TEXT_DIM, 0);
}

void app_clock(void)
{
    window_t *w = win_create("时钟", 380, 120, 320, 340, WIN_DECOR);
    if (!w) return;
    w->on_draw = clock_draw;
}

/* ==================================================================== */
/*                                about                                 */
/* ==================================================================== */
static void about_draw(window_t *w)
{
    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);
    gfx_vgrad(w->cx, w->cy, w->cw, 90, 0xFF2A7FB8, C_WINDOW);
    gfx_fill(w->cx, w->cy + 88, w->cw, 2, C_ACCENT);

    wm_draw_icon(w->cx + 16, w->cy + 12, 64, ICON_ABOUT, C_ACCENT);
    gfx_text_s(w->cx + 92, w->cy + 16, "NovaOS", C_WHITE, 1, 3);
    gfx_text(w->cx + 94, w->cy + 58, "Version 1.0  \"Breeze\"", C_TEXT, 0);

    int y = w->cy + 104;
    char line[200];
    struct {
        const char *k;
        char v[140];
    } rows[9];

    snprintf(rows[0].v, 140, "NovaOS 1.0 (i686, 32-bit, BIOS/MBR)"); rows[0].k = "操作系统";
    snprintf(rows[1].v, 140, "%ux%u @ %u bpp", g_fb.width, g_fb.height, g_fb.bpp); rows[1].k = "Display";
    snprintf(rows[2].v, 140, "%u MiB", g_boot->mem_high_kb / 1024u); rows[2].k = "Memory";
    snprintf(rows[3].v, 140, "NovaFS (in RAM, synced to disk)"); rows[3].k = "文件系统";
    snprintf(rows[4].v, 140, "%s", net_present() ? net_mac_string() : "none"); rows[4].k = "Network";
    snprintf(rows[5].v, 140, "%s", net_link_up() ? net_ip_string() : "not configured"); rows[5].k = "Address";
    snprintf(rows[6].v, 140, "nsh 1.0"); rows[6].k = "命令行外壳";
    snprintf(rows[7].v, 140, "NovaBrowser 1.0"); rows[7].k = "浏览器";
    snprintf(rows[8].v, 140, "%u s", (unsigned)(uptime_ms() / 1000u)); rows[8].k = "Uptime";

    for (int i = 0; i < 9; i++) {
        snprintf(line, sizeof(line), "%s", rows[i].k);
        gfx_text(w->cx + 16, y, line, C_TEXT_DIM, 0);
        gfx_text(w->cx + 180, y, rows[i].v, C_TEXT, 0);
        y += 20;
    }
    y += 8;
    gfx_text(w->cx + 16, y, "Built from scratch: bootloader, kernel, drivers,",
             C_TEXT_DIM, 0);
    gfx_text(w->cx + 16, y + 18, "file system, network stack and desktop.",
             C_TEXT_DIM, 0);
}

void app_about(void)
{
    window_t *w = win_create("关于本机", 220, 100, 460, 380, WIN_DECOR);
    if (!w) return;
    w->on_draw = about_draw;
}

/* ==================================================================== */
/*                          network centre                              */
/* ==================================================================== */
static void net_draw(window_t *w)
{
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);
    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);
    gui_panel_title(w->cx, w->cy + 6, w->cw, "网络连接");

    int y = w->cy + 34;
    char line[200];
    struct { const char *k; const char *v; } rows[8] = {
        { "网卡",     "eth0（Realtek RTL8139）" },
        { "状态",     net_link_up() ? "已连接" : "未连接" },
        { "MAC 地址", net_mac_string() },
        { "IP 地址",  net_ip_string() },
        { "网关",     net_gateway_string() },
        { "DNS",      net_dns_string() },
        { "已接收",   "" },
        { "已发送",   "" },
    };

    for (int i = 0; i < 6; i++) {
        gfx_text(w->cx + 16, y, rows[i].k, C_TEXT_DIM, 0);
        gfx_text(w->cx + 150, y, rows[i].v, C_TEXT, 0);
        y += 20;
    }
    snprintf(line, sizeof(line), "%u packets / %u bytes",
             net_packets_rx(), net_bytes_rx());
    gfx_text(w->cx + 16, y, "Received", C_TEXT_DIM, 0);
    gfx_text(w->cx + 150, y, line, C_TEXT, 0);
    y += 20;
    snprintf(line, sizeof(line), "%u packets / %u bytes",
             net_packets_tx(), net_bytes_tx());
    gfx_text(w->cx + 16, y, "Sent", C_TEXT_DIM, 0);
    gfx_text(w->cx + 150, y, line, C_TEXT, 0);
    y += 34;

    const char *btns[] = { "续租（DHCP）", "Ping 网关", "打开浏览器" };
    int bx = w->cx + 16;
    for (int i = 0; i < 3; i++) {
        int bw = gfx_text_width(btns[i], 0) + 20;
        int state = hit_rect(mx, my, bx, y, bw, 26) ? BTN_HOVER : BTN_NORMAL;
        if (i == 0) gui_button_accent(bx, y, bw, 26, btns[i], state);
        else gui_button(bx, y, bw, 26, btns[i], state);
        bx += bw + 6;
    }
    y += 40;

    if (net_last_error()[0]) {
        gfx_text(w->cx + 16, y, net_last_error(), C_ORANGE, 0);
    }
}

static void net_event(window_t *w, event_t *e)
{
    if (e->type != EV_MOUSE_DOWN || e->button != 1) return;
    const char *btns[] = { "续租（DHCP）", "Ping 网关", "打开浏览器" };
    int y = w->cy + 34 + 6 * 20 + 2 * 20 + 34;
    int bx = w->cx + 16;
    for (int i = 0; i < 3; i++) {
        int bw = gfx_text_width(btns[i], 0) + 20;
        if (hit_rect(e->mx, e->my, bx, y, bw, 26)) {
            if (i == 0) {
                net_dhcp_renew();
                gui_notify("DHCP 已续租");
            } else if (i == 1) {
                uint32_t ip = 0;
                if (dns_resolve(net_gateway_string(), &ip)) {
                    uint32_t rtt = 0;
                    if (net_ping(ip, &rtt)) {
                        char msg[80];
                        snprintf(msg, sizeof(msg), "Gateway replied in %ums", rtt);
                        gui_message("Ping", msg, "OK");
                    } else {
                        gui_message("Ping", "网关没有回应。", "OK");
                    }
                } else {
                    gui_message("Ping", "无法解析网关地址。", "OK");
                }
            } else {
                app_browser();
            }
            win_invalidate(w);
            return;
        }
        bx += bw + 6;
    }
}

void app_network(void)
{
    window_t *w = win_create("网络", 260, 120, 420, 300, WIN_DECOR);
    if (!w) return;
    w->on_draw = net_draw;
    w->on_event = net_event;
}

/* ==================================================================== */
/*                            help centre                               */
/* ==================================================================== */
typedef struct {
    textbuf_t *tb;
    char       docs[16][32];
    int        ndocs;
    int        sel;
    int        scroll;
} help_t;

/* The documents on disk keep their English filenames; the sidebar shows
 * a translated title instead, so the file names stay stable for scripts
 * and for the 'cat /usr/share/doc/...' examples in the text. */
static const char *help_title(const char *file)
{
    static const struct { const char *f, *t; } map[] = {
        { "about.txt",           "关于 NovaOS" },
        { "browser.txt",         "浏览器" },
        { "desktop.txt",         "桌面" },
        { "filesystem.txt",      "文件系统" },
        { "games.txt",           "游戏" },
        { "network.txt",         "网络" },
        { "readme.txt",          "入门指南" },
        { "settings.txt",        "系统设置" },
        { "shell.txt",           "命令行" },
        { "troubleshooting.txt", "故障排查" },
    };
    for (uint32_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcasecmp(file, map[i].f)) return map[i].t;
    return file;                        /* unknown file: show it as is   */
}

static void help_load(help_t *h, int idx)
{
    if (idx < 0 || idx >= h->ndocs) return;
    char path[128];
    snprintf(path, sizeof(path), "/usr/share/doc/%s", h->docs[idx]);
    h->sel = idx;
    h->scroll = 0;
    tb_load(h->tb, path);
}

static void help_draw(window_t *w)
{
    help_t *h = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);
    gfx_fill(w->cx, w->cy, 150, w->ch, C_WINDOW_ALT);
    gfx_fill(w->cx + 149, w->cy, 1, w->ch, C_BORDER);
    gui_panel_title(w->cx, w->cy + 4, 150, "主题");

    for (int i = 0; i < h->ndocs; i++) {
        int y = w->cy + 30 + i * 26;
        if (i == h->sel) gfx_fill(w->cx + 4, y - 2, 142, 24, C_ACCENT);
        else if (hit_rect(mx, my, w->cx, y - 2, 150, 24))
            gfx_fill_alpha(w->cx + 4, y - 2, 142, 24, C_ACCENT, 30);
        gfx_text(w->cx + 12, y + 3, help_title(h->docs[i]),
                 i == h->sel ? C_WHITE : C_TEXT, 0);
    }

    /* document text */
    int tx = w->cx + 158;
    int ty = w->cy + 10;
    int rows = (w->ch - 20) / (FONT_H + 2);
    for (int i = 0; i < rows; i++) {
        int ln = h->scroll + i;
        if (ln >= h->tb->count) break;
        gfx_text(tx, ty + i * (FONT_H + 2), h->tb->lines[ln], C_TEXT, 0);
    }
}

static void help_event(window_t *w, event_t *e)
{
    help_t *h = w->data;

    if (e->type == EV_MOUSE_DOWN && e->button == 1) {
        if (e->lx < 150) {
            int idx = (e->ly - 30) / 26;
            if (idx >= 0 && idx < h->ndocs) {
                help_load(h, idx);
                win_invalidate(w);
            }
        }
        return;
    }
    if (e->type == EV_KEY) {
        int rows = (w->ch - 20) / (FONT_H + 2);
        if (e->key == KEY_DOWN) { h->scroll++; win_invalidate(w); }
        else if (e->key == KEY_UP) { if (h->scroll) h->scroll--; win_invalidate(w); }
        else if (e->key == KEY_PGDN) { h->scroll += rows - 1; win_invalidate(w); }
        else if (e->key == KEY_PGUP) { h->scroll -= rows - 1;
                                       if (h->scroll < 0) h->scroll = 0;
                                       win_invalidate(w); }
    }
}

static void help_destroy(window_t *w)
{
    help_t *h = w->data;
    if (h) {
        if (h->tb) tb_free(h->tb);
        kfree(h);
    }
    w->data = NULL;
}

void app_help(void)
{
    help_t *h = kcalloc(1, sizeof(help_t));
    if (!h) return;
    h->tb = tb_new();
    if (!h->tb) { kfree(h); return; }

    fs_dirent_t ents[32];
    int n = fs_list_dir("/usr/share/doc", ents, 32);
    if (n > 0) {
        for (int i = 0; i < n && h->ndocs < 16; i++) {
            if (ents[i].type == 1) {
                strncpy(h->docs[h->ndocs], ents[i].name, 31);
                h->docs[h->ndocs][31] = 0;
                h->ndocs++;
            }
        }
    }
    if (h->ndocs == 0) {
        strncpy(h->docs[0], "readme.txt", 31);
        h->ndocs = 1;
    }
    help_load(h, 0);

    window_t *w = win_create("帮助中心", 140, 60, 700, 460,
                             WIN_DECOR | WIN_RESIZE);
    if (!w) { tb_free(h->tb); kfree(h); return; }
    w->data = h;
    w->on_draw = help_draw;
    w->on_event = help_event;
    w->on_destroy = help_destroy;
    w->min_w = 420;
    w->min_h = 260;
}
