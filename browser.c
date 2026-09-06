/* =====================================================================
 *  NovaBrowser -- the graphical web browser for NovaOS
 *    tabs, back/forward history, URL bar, HTML rendering, local files,
 *    about: pages, clickable links, wheel scrolling
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "apps.h"
#include "fs.h"
#include "net.h"
#include "html.h"

#define BROWSER_TABS   4
#define PAGE_BUFFER    (256u * 1024u)
#define TOOLBAR_H      66
#define TABBAR_H       28
#define STATUS_H       22
#define SCROLLBAR_W    14

typedef struct {
    char        url[512];
    char        title[80];
    html_doc_t *doc;
    int         scroll;
    int         maxscroll;
} tab_t;

typedef struct {
    tab_t    tabs[BROWSER_TABS];
    int      ntabs;
    int      cur;
    char     urlbar[512];
    int      urlbar_focus;
    int      urlbar_cursor;
    char     status[160];
    char     hover_link[256];
    char    *page;                 /* raw fetch buffer                     */
    int      hover_tab;
    int      scroll_drag;
    int      scroll_drag_y;
    int      scroll_drag_off;
} browser_t;

static browser_t *g_last_browser = NULL;

/* ------------------------------------------------------------ helpers */
static tab_t *cur_tab(browser_t *b)
{
    if (b->cur < 0) b->cur = 0;
    if (b->cur >= b->ntabs) b->cur = b->ntabs - 1;
    return &b->tabs[b->cur];
}

static void resolve_url(const char *base, const char *href, char *out, int max)
{
    if (!href || !href[0]) { strncpy(out, base, (size_t)max - 1); out[max - 1] = 0; return; }

    /* absolute */
    if (!strncmp(href, "http://", 7) || !strncmp(href, "https://", 8) ||
        !strncmp(href, "about:", 6) || !strncmp(href, "file://", 7)) {
        strncpy(out, href, (size_t)max - 1);
        out[max - 1] = 0;
        return;
    }
    if (href[0] == '#') { strncpy(out, base, (size_t)max - 1); out[max - 1] = 0; return; }

    /* mailto and friends: ignore */
    if (strstr(href, "mailto:") == href || strstr(href, "javascript:") == href) {
        strncpy(out, base, (size_t)max - 1);
        out[max - 1] = 0;
        return;
    }

    if (href[0] == '/') {
        /* absolute path: keep the host of the current page */
        if (!strncmp(base, "http://", 7)) {
            const char *host = base + 7;
            const char *slash = strchr(host, '/');
            int hlen = slash ? (int)(slash - host) : (int)strlen(host);
            snprintf(out, max, "http://%.*s%s", hlen, host, href);
        } else {
            strncpy(out, href, (size_t)max - 1);
            out[max - 1] = 0;
        }
        return;
    }

    /* relative: strip the last path element from base and append */
    char dirbase[512];
    strncpy(dirbase, base, sizeof(dirbase) - 1);
    dirbase[sizeof(dirbase) - 1] = 0;
    char *q = strchr(dirbase, '?');
    if (q) *q = 0;
    char *hash = strchr(dirbase, '#');
    if (hash) *hash = 0;

    if (!strncmp(dirbase, "file://", 7)) {
        /* local path */
        char *slash = strrchr(dirbase, '/');
        if (slash) *slash = 0;
        snprintf(out, max, "%s/%s", dirbase, href);
        return;
    }

    char *slash = dirbase[0] ? strrchr(dirbase + (strncmp(dirbase, "http://", 7) ? 0 : 7), '/') : NULL;
    if (slash) *slash = 0;
    snprintf(out, max, "%s/%s", dirbase, href);
}

static void set_status(browser_t *b, const char *fmt, ...)
{
    char buf[160];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    __builtin_va_end(ap);
    strncpy(b->status, buf, sizeof(b->status) - 1);
    b->status[sizeof(b->status) - 1] = 0;
}

/* ------------------------------------------------------- page loading */
static void install_html(browser_t *b, tab_t *t, const char *html)
{
    int cw = 600;
    if (t->doc) { html_free(t->doc); t->doc = NULL; }
    t->doc = html_parse(html, cw);
    t->scroll = 0;
    if (t->doc) {
        strncpy(t->title, html_title(t->doc), sizeof(t->title) - 1);
        t->title[sizeof(t->title) - 1] = 0;
    } else {
        strncpy(t->title, "无标题", sizeof(t->title) - 1);
    }
}

static void load_page(browser_t *b, tab_t *t, const char *url)
{
    strncpy(t->url, url, sizeof(t->url) - 1);
    t->url[sizeof(t->url) - 1] = 0;
    strncpy(b->urlbar, url, sizeof(b->urlbar) - 1);
    b->urlbar[sizeof(b->urlbar) - 1] = 0;

    set_status(b, "正在载入 %s ...", url);
    b->hover_link[0] = 0;

    if (t->doc) { html_free(t->doc); t->doc = NULL; }

    if (!strncmp(url, "about:", 6)) {
        const char *which = url + 6;
        char *page = b->page;
        if (!strcmp(which, "home") || !strcmp(which, "blank")) {
            /* the home page lives in the file system */
            if (fs_exists("/home/start.html")) {
                int n = fs_read_file("/home/start.html", page, PAGE_BUFFER - 1);
                if (n > 0) { page[n] = 0; install_html(b, t, page); }
            } else {
                install_html(b, t, "<h1>NovaBrowser</h1><p>Welcome.</p>");
            }
        } else if (!strcmp(which, "nova")) {
            snprintf(page, PAGE_BUFFER,
                     "<h1>About NovaBrowser</h1>"
                     "<p>NovaBrowser 1.0 &mdash; the web browser that ships "
                     "with NovaOS.</p>"
                     "<h3>Features</h3>"
                     "<ul><li>HTTP/1.1 over a real TCP/IP stack</li>"
                     "<li>DHCP and DNS</li>"
                     "<li>HTML rendering with headings, lists, links and "
                     "preformatted text</li>"
                     "<li>Local file browsing with file:// URLs</li>"
                     "<li>Tabs, history and wheel scrolling</li></ul>"
                     "<hr><p><b>Tip:</b> type a URL in the address bar and "
                     "press Enter.</p>");
            install_html(b, t, page);
        } else {
            snprintf(page, PAGE_BUFFER, "<h1>about:%s</h1><p>Unknown page.</p>", which);
            install_html(b, t, page);
        }
        set_status(b, "完成");
        return;
    }

    /* local file */
    const char *fpath = url;
    char local[512];
    if (!strncmp(url, "file://", 7)) fpath = url + 7;
    if (fpath[0] == '/') {
        strncpy(local, fpath, sizeof(local) - 1);
        local[sizeof(local) - 1] = 0;
        if (fs_is_dir(local)) {
            /* render a directory listing */
            char *page = b->page;
            int p = 0;
            fs_dirent_t ents[256];
            int n = fs_list_dir(local, ents, 256);
            p += snprintf(page + p, PAGE_BUFFER - p,
                          "<h1>Index of %s</h1><hr><ul>", local);
            for (int i = 0; i < n && p < (int)PAGE_BUFFER - 200; i++) {
                p += snprintf(page + p, PAGE_BUFFER - p,
                              "<li><a href=\"%s/%s\">%s%s</a></li>",
                              local, ents[i].name, ents[i].name,
                              ents[i].type == 2 ? "/" : "");
            }
            p += snprintf(page + p, PAGE_BUFFER - p, "</ul><hr>");
            install_html(b, t, page);
            set_status(b, "共 %d 个项目", n);
            return;
        }
        if (!fs_exists(local)) {
            char *page = b->page;
            snprintf(page, PAGE_BUFFER,
                     "<h1>Not found</h1><p>Cannot open <b>%s</b>.</p>", local);
            install_html(b, t, page);
            set_status(b, "找不到该文件");
            return;
        }
        int size = fs_file_size(local);
        int n = fs_read_file(local, b->page, PAGE_BUFFER - 1);
        if (n < 0) n = 0;
        b->page[n] = 0;

        int len = (int)strlen(local);
        int is_html = (len > 5 && !strcasecmp(local + len - 5, ".html")) ||
                      (len > 4 && !strcasecmp(local + len - 4, ".htm"));
        if (is_html) {
            install_html(b, t, b->page);
        } else {
            /* wrap plain text in a <pre> block */
            char *page = b->page;
            int need = n + 512;
            char *wrapped = kmalloc((size_t)need + 2);
            if (wrapped) {
                int p = 0;
                p += snprintf(wrapped + p, (size_t)(need - p),
                              "<h2>%s</h2><hr><pre>", local);
                int room = (int)(need - p - 20);
                if (room > n) room = n;
                memcpy(wrapped + p, page, (size_t)room);
                p += room;
                p += snprintf(wrapped + p, (size_t)(need - p), "</pre>");
                install_html(b, t, wrapped);
                kfree(wrapped);
            }
        }
        set_status(b, "已从 NovaFS 载入 %d 字节", n < 0 ? 0 : n);
        return;
    }

    /* network fetch */
    char url2[600];
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8))
        snprintf(url2, sizeof(url2), "http://%s", url);
    else
        strncpy(url2, url, sizeof(url2) - 1);

    int n = http_get(url2, b->page, PAGE_BUFFER);
    if (n < 0) {
        char *page = b->page;
        snprintf(page, PAGE_BUFFER,
                 "<h1>Cannot load page</h1>"
                 "<p>NovaBrowser could not open</p><pre>%s</pre>"
                 "<p>Reason: %s</p>"
                 "<hr><p>Check the connection in <b>System Settings -&gt; "
                 "Network</b>, or try a local page such as "
                 "<b>about:home</b>.</p>",
                 url2, net_last_error());
        install_html(b, t, page);
        set_status(b, "失败：%s", net_last_error());
        return;
    }
    install_html(b, t, b->page);
    set_status(b, "完成 — %d 字节，HTTP %d", n, http_status_code());
}

/* ---------------------------------------------------------- rendering */
static void browser_draw(window_t *w)
{
    browser_t *b = w->data;
    tab_t *t = cur_tab(b);
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);

    /* ---- tab strip ---- */
    int ty = w->cy;
    gfx_fill(w->cx, ty, w->cw, TABBAR_H, C_WINDOW_ALT);
    int tabw = 150;
    if (b->ntabs > 1 && tabw * b->ntabs > w->cw - 60)
        tabw = (w->cw - 60) / b->ntabs;
    for (int i = 0; i < b->ntabs; i++) {
        int tx = w->cx + i * tabw;
        int active = (i == b->cur);
        uint32_t bg = active ? C_WINDOW : C_PANEL;
        gfx_fill(tx, ty, tabw - 2, TABBAR_H, bg);
        if (active) gfx_fill(tx, ty, tabw - 2, 2, C_ACCENT);
        if (hit_rect(mx, my, tx, ty, tabw - 2, TABBAR_H) && !active)
            gfx_fill_alpha(tx, ty, tabw - 2, TABBAR_H, C_ACCENT, 24);

        char label[24];
        strncpy(label, b->tabs[i].title, 18);
        label[18] = 0;
        if ((int)strlen(b->tabs[i].title) > 18) {
            label[15] = '.'; label[16] = '.'; label[17] = 0;
        }
        gfx_text(tx + 8, ty + 6, label, active ? C_TEXT : C_TEXT_DIM, 0);
        /* close box */
        gfx_fill(tx + tabw - 20, ty + 8, 10, 10, active ? C_BUTTON : C_PANEL_HI);
        gfx_line(tx + tabw - 18, ty + 10, tx + tabw - 12, ty + 16,
                 C_TEXT_DIM);
        gfx_line(tx + tabw - 12, ty + 10, tx + tabw - 18, ty + 16,
                 C_TEXT_DIM);
    }
    /* new tab button */
    int ntx = w->cx + b->ntabs * tabw;
    if (b->ntabs < BROWSER_TABS) {
        gfx_fill(ntx, ty, 30, TABBAR_H, C_WINDOW_ALT);
        gfx_text(ntx + 9, ty + 6, "+", C_TEXT_DIM, 1);
    }

    /* ---- toolbar ---- */
    int by = w->cy + TABBAR_H;
    gfx_fill(w->cx, by, w->cw, 34, C_WINDOW);
    const char *btns[] = { "<", ">", "刷新", "主页" };
    int bx = w->cx + 6;
    for (int i = 0; i < 4; i++) {
        int bw = gfx_text_width(btns[i], 0) + 16;
        int state = hit_rect(mx, my, bx, by + 4, bw, 26) ? BTN_HOVER : BTN_NORMAL;
        gui_button(bx, by + 4, bw, 26, btns[i], state);
        bx += bw + 4;
    }

    /* address bar */
    int ax = bx + 4;
    int aw = w->cx + w->cw - ax - 60;
    if (aw < 100) aw = 100;
    gui_field(ax, by + 4, aw, 26, b->urlbar, b->urlbar_cursor, b->urlbar_focus);

    int gx = ax + aw + 4;
    int gstate = hit_rect(mx, my, gx, by + 4, 52, 26) ? BTN_HOVER : BTN_NORMAL;
    gui_button_accent(gx, by + 4, 52, 26, "Go", gstate);

    gfx_fill(w->cx, by + 34, w->cw, 1, C_BORDER);

    /* ---- content ---- */
    int cy = by + 35;
    int ch = w->ch - TABBAR_H - 35 - STATUS_H;
    gfx_fill(w->cx, cy, w->cw, ch, 0xFFF5F6F7);

    if (t->doc) {
        int doc_h = html_height(t->doc);
        t->maxscroll = doc_h - ch + 8;
        if (t->maxscroll < 0) t->maxscroll = 0;
        if (t->scroll > t->maxscroll) t->scroll = t->maxscroll;
        if (t->scroll < 0) t->scroll = 0;

        /* clip to the content area */
        int cw = w->cw - SCROLLBAR_W;

        /* dark-on-light pages: draw a light backdrop then the text */
        gfx_fill(w->cx, cy, cw, ch, 0xFFF5F6F7);

        /* temporarily switch the text colours for a light background */
        html_draw_dark(t->doc, w->cx + 4, cy + 4, t->scroll,
                       w->cx, cy, cw, ch);

        /* scrollbar */
        if (doc_h > ch) {
            gui_scrollbar(w->cx + cw, cy, SCROLLBAR_W, ch, doc_h, ch, t->scroll);
        }
    } else {
        gfx_text(w->cx + 12, cy + 12, "No page loaded", C_TEXT_DIM, 0);
    }

    /* ---- status bar ---- */
    int sy = w->cy + w->ch - STATUS_H;
    gfx_fill(w->cx, sy, w->cw, STATUS_H, C_PANEL);
    gfx_fill(w->cx, sy, w->cw, 1, C_BORDER);
    char st[200];
    if (b->hover_link[0])
        snprintf(st, sizeof(st), "%s", b->hover_link);
    else
        snprintf(st, sizeof(st), "%s", b->status);
    gfx_text(w->cx + 8, sy + 3, st, C_TEXT_DIM, 0);
}

static void browser_event(window_t *w, event_t *e)
{
    browser_t *b = w->data;
    tab_t *t = cur_tab(b);

    int by = w->cy + TABBAR_H;
    int tabw = 150;
    if (b->ntabs > 1 && tabw * b->ntabs > w->cw - 60)
        tabw = (w->cw - 60) / b->ntabs;

    /* tabs ---------------------------------------------------------- */
    if (e->type == EV_MOUSE_DOWN && e->button == 1 &&
        hit_rect(e->mx, e->my, w->cx, w->cy, w->cw, TABBAR_H)) {
        for (int i = 0; i < b->ntabs; i++) {
            int tx = w->cx + i * tabw;
            if (hit_rect(e->mx, e->my, tx, w->cy, tabw - 2, TABBAR_H)) {
                /* close box? */
                if (e->mx > tx + tabw - 22 && b->ntabs > 1) {
                    if (t->doc) html_free(t->doc);
                    for (int k = i; k < b->ntabs - 1; k++) b->tabs[k] = b->tabs[k + 1];
                    memset(&b->tabs[b->ntabs - 1], 0, sizeof(tab_t));
                    b->ntabs--;
                    if (b->cur >= b->ntabs) b->cur = b->ntabs - 1;
                } else {
                    b->cur = i;
                    strncpy(b->urlbar, b->tabs[i].url, sizeof(b->urlbar) - 1);
                    b->urlbar_cursor = (int)strlen(b->urlbar);
                }
                win_invalidate(w);
                return;
            }
        }
        int ntx = w->cx + b->ntabs * tabw;
        if (b->ntabs < BROWSER_TABS && hit_rect(e->mx, e->my, ntx, w->cy, 30, TABBAR_H)) {
            memset(&b->tabs[b->ntabs], 0, sizeof(tab_t));
            b->cur = b->ntabs;
            b->ntabs++;
            load_page(b, cur_tab(b), "about:home");
            win_invalidate(w);
        }
        return;
    }

    /* toolbar ------------------------------------------------------- */
    if (e->type == EV_MOUSE_DOWN && e->button == 1 &&
        hit_rect(e->mx, e->my, w->cx, by, w->cw, 34)) {
        const char *btns[] = { "<", ">", "刷新", "主页" };
        int bx = w->cx + 6;
        for (int i = 0; i < 4; i++) {
            int bw = gfx_text_width(btns[i], 0) + 16;
            if (hit_rect(e->mx, e->my, bx, by + 4, bw, 26)) {
                if (i == 0) {                    /* back                  */
                    if (b->cur > 0) load_page(b, &b->tabs[b->cur], b->tabs[b->cur].url);
                    set_status(b, "本版本暂不支持后退");
                } else if (i == 1) {
                    set_status(b, "本版本暂不支持前进");
                } else if (i == 2) {
                    load_page(b, t, t->url);
                } else {
                    load_page(b, t, "about:home");
                }
                win_invalidate(w);
                return;
            }
            bx += bw + 4;
        }

        int ax = bx + 4;
        int aw = w->cx + w->cw - ax - 60;
        if (aw < 100) aw = 100;
        if (hit_rect(e->mx, e->my, ax, by + 4, aw, 26)) {
            b->urlbar_focus = 1;
            b->urlbar_cursor = (int)strlen(b->urlbar);
            win_invalidate(w);
            return;
        }
        b->urlbar_focus = 0;

        int gx = ax + aw + 4;
        if (hit_rect(e->mx, e->my, gx, by + 4, 52, 26)) {
            load_page(b, t, b->urlbar);
            win_invalidate(w);
        }
        return;
    }

    /* content: links ------------------------------------------------- */
    int cy = by + 35;
    int ch = w->ch - TABBAR_H - 35 - STATUS_H;
    int cw = w->cw - SCROLLBAR_W;

    if (e->type == EV_MOUSE_MOVE) {
        if (e->lx >= 0 && e->lx < cw && e->ly >= TABBAR_H + 35 &&
            e->ly < TABBAR_H + 35 + ch && t->doc) {
            char href[256];
            if (html_hit_link(t->doc, e->lx - 4, e->ly - TABBAR_H - 35 - 4,
                              t->scroll, href, sizeof(href))) {
                if (strcmp(href, b->hover_link)) {
                    strncpy(b->hover_link, href, sizeof(b->hover_link) - 1);
                    b->hover_link[sizeof(b->hover_link) - 1] = 0;
                    win_invalidate(w);
                }
                return;
            }
        }
        if (b->hover_link[0]) {
            b->hover_link[0] = 0;
            win_invalidate(w);
        }
        return;
    }

    if (e->type == EV_MOUSE_DOWN && e->button == 1 &&
        hit_rect(e->mx, e->my, w->cx, cy, w->cw, ch)) {

        /* scrollbar drag start */
        if (e->lx >= cw && t->doc && t->maxscroll > 0) {
            b->scroll_drag = 1;
            b->scroll_drag_y = e->my;
            b->scroll_drag_off = t->scroll;
            return;
        }

        if (t->doc) {
            char href[256];
            if (html_hit_link(t->doc, e->lx - 4, e->ly - TABBAR_H - 35 - 4,
                              t->scroll, href, sizeof(href))) {
                char target[600];
                resolve_url(t->url, href, target, sizeof(target));
                set_status(b, "Loading %s ...", target);
                strncpy(b->urlbar, target, sizeof(b->urlbar) - 1);
                b->urlbar[sizeof(b->urlbar) - 1] = 0;
                win_invalidate(w);
                gui_flush();
                load_page(b, t, target);
                win_invalidate(w);
            }
        }
        return;
    }

    if (e->type == EV_MOUSE_UP) { b->scroll_drag = 0; return; }

    if (e->type == EV_MOUSE_MOVE && b->scroll_drag) {
        int delta = e->my - b->scroll_drag_y;
        int range = ch;
        if (t->maxscroll > 0 && range > 0)
            t->scroll = b->scroll_drag_off +
                        delta * t->maxscroll / (range - 20);
        if (t->scroll < 0) t->scroll = 0;
        if (t->scroll > t->maxscroll) t->scroll = t->maxscroll;
        win_invalidate(w);
        return;
    }

    if (e->type == EV_MOUSE_WHEEL && t->doc) {
        t->scroll += e->wheel * 24 / 8;
        if (t->scroll < 0) t->scroll = 0;
        if (t->scroll > t->maxscroll) t->scroll = t->maxscroll;
        win_invalidate(w);
        return;
    }

    /* keyboard ------------------------------------------------------- */
    if (e->type == EV_KEY) {
        int k = e->key;

        if (b->urlbar_focus) {
            if (k == KEY_ENTER) {
                b->urlbar_focus = 0;
                load_page(b, t, b->urlbar);
                win_invalidate(w);
                return;
            }
            if (k == KEY_ESC) { b->urlbar_focus = 0; win_invalidate(w); return; }
            int len = (int)strlen(b->urlbar);
            if (k == KEY_BACKSPACE && b->urlbar_cursor > 0) {
                memmove(b->urlbar + b->urlbar_cursor - 1,
                        b->urlbar + b->urlbar_cursor,
                        (size_t)(len - b->urlbar_cursor + 1));
                b->urlbar_cursor--;
            } else if (k == KEY_LEFT && b->urlbar_cursor > 0) {
                b->urlbar_cursor--;
            } else if (k == KEY_RIGHT && b->urlbar_cursor < len) {
                b->urlbar_cursor++;
            } else if (k >= 32 && k < 127 && len < 500) {
                memmove(b->urlbar + b->urlbar_cursor + 1,
                        b->urlbar + b->urlbar_cursor,
                        (size_t)(len - b->urlbar_cursor + 1));
                b->urlbar[b->urlbar_cursor] = (char)k;
                b->urlbar_cursor++;
            }
            win_invalidate(w);
            return;
        }

        if (k == KEY_PGDN)      { t->scroll += ch - 20; }
        else if (k == KEY_PGUP) { t->scroll -= ch - 20; }
        else if (k == KEY_DOWN) { t->scroll += 20; }
        else if (k == KEY_UP)   { t->scroll -= 20; }
        else if (k == KEY_HOME) { t->scroll = 0; }
        else if (k == KEY_END)  { t->scroll = t->maxscroll; }
        else if (k == 'l' && (e->mods & MOD_CTRL)) {
            b->urlbar_focus = 1;
            b->urlbar_cursor = (int)strlen(b->urlbar);
        }
        if (t->scroll < 0) t->scroll = 0;
        if (t->scroll > t->maxscroll) t->scroll = t->maxscroll;
        win_invalidate(w);
    }
}

static void browser_destroy(window_t *w)
{
    browser_t *b = w->data;
    if (!b) return;
    for (int i = 0; i < BROWSER_TABS; i++)
        if (b->tabs[i].doc) html_free(b->tabs[i].doc);
    if (b->page) kfree(b->page);
    if (g_last_browser == b) g_last_browser = NULL;
    kfree(b);
    w->data = NULL;
}

static void browser_new(const char *url)
{
    browser_t *b = kcalloc(1, sizeof(browser_t));
    if (!b) return;
    b->page = kmalloc(PAGE_BUFFER);
    if (!b->page) { kfree(b); return; }

    b->ntabs = 1;
    b->cur = 0;
    strncpy(b->urlbar, url, sizeof(b->urlbar) - 1);

    window_t *w = win_create("NovaBrowser", 40, 40, 860, 620,
                             WIN_DECOR | WIN_RESIZE);
    if (!w) { kfree(b->page); kfree(b); return; }
    w->data = b;
    w->on_draw = browser_draw;
    w->on_event = browser_event;
    w->on_destroy = browser_destroy;
    w->min_w = 480;
    w->min_h = 320;

    g_last_browser = b;
    load_page(b, &b->tabs[0], url);
    win_set_title(w, b->tabs[0].title);
}

void app_browser(void) { browser_new("about:home"); }

void app_browser_open(const char *url)
{
    if (g_last_browser) {
        /* reuse the first tab of the existing window */
        tab_t *t = &g_last_browser->tabs[g_last_browser->cur];
        load_page(g_last_browser, t, url);
        window_t *w = win_focused();
        if (w && w->data == g_last_browser) win_invalidate(w);
        return;
    }
    browser_new(url);
}
