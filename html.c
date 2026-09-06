/* =====================================================================
 *  NovaBrowser -- HTML tokenizer + flow layout engine
 *
 *  Supports: headings, paragraphs, lists, links, bold/italic/code,
 *  horizontal rules, <pre>, simple tables, inline images (placeholder),
 *  entities, <title>, <meta charset> is irrelevant (ASCII assumed).
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "html.h"

#define MAX_RUNS   2048
#define MAX_LINKS  256
#define MAX_RECTS  160
#define TEXT_POOL  (96u * 1024u)
#define MARGIN     10
#define MAX_SCALE  3

struct html_doc {
    hw_run_t  *runs;
    int        nrun;
    hw_link_t *links;
    int        nlink;
    hw_rect_t *rects;
    int        nrect;
    char      *pool;
    int        pool_used;
    int        width;
    int        height;
    char       title[128];
};

/* ------------------------------------------------------------- entities */
static int decode_entity(const char *s, int *out_len, char *out)
{
    static const struct { const char *name; char ch; } ents[] = {
        { "amp;", '&' }, { "lt;", '<' }, { "gt;", '>' },
        { "quot;", '"' }, { "apos;", '\'' }, { "nbsp;", ' ' },
        { "copy;", 'C' }, { "reg;", 'R' }, { "trade;", 'T' },
        { "hellip;", '.' }, { "mdash;", '-' }, { "ndash;", '-' },
        { "deg;", 'C' }, { "euro;", 'E' }, { "times;", 'x' },
    };
    for (int i = 0; i < (int)(sizeof(ents) / sizeof(ents[0])); i++) {
        int n = (int)strlen(ents[i].name);
        if (!strncmp(s, ents[i].name, (size_t)n)) { *out = ents[i].ch; *out_len = n; return 1; }
    }
    /* numeric entity */
    if (s[0] == '#') {
        int v = 0, i = 1, n = 0;
        if (s[i] == 'x' || s[i] == 'X') {
            i++;
            while (isalnum(s[i]) || (s[i] >= 'a' && s[i] <= 'f') || (s[i] >= 'A' && s[i] <= 'F')) {
                char c = s[i++];
                int d = isdigit(c) ? c - '0' : (tolower(c) - 'a' + 10);
                v = v * 16 + d;
                if (++n > 4) break;
            }
        } else {
            while (isdigit(s[i])) { v = v * 10 + (s[i++] - '0'); if (++n > 4) break; }
        }
        if (s[i] == ';' && n > 0 && v > 0 && v < 128) {
            *out = (char)v;
            *out_len = i + 1;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------ tag names */
static int tag_name(const char *s, char *out, int max)
{
    int i = 0;
    if (*s == '/') s++;
    while (*s && *s != '>' && *s != ' ' && *s != '\t' && *s != '\n' && *s != '\r') {
        if (i < max - 1) out[i++] = (char)tolower(*s);
        s++;
    }
    out[i] = 0;
    return i;
}

static int attr_value(const char *tag, const char *name, char *out, int max)
{
    int nlen = (int)strlen(name);
    const char *p = tag;
    while (*p && *p != '>') {
        if ((*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') &&
            !strncmp(p + 1, name, (size_t)nlen)) {
            const char *q = p + 1 + nlen;
            while (*q == ' ' || *q == '\t') q++;
            if (*q != '=') { p++; continue; }
            q++;
            while (*q == ' ' || *q == '\t') q++;
            char delim = (*q == '"' || *q == '\'') ? *q++ : 0;
            int i = 0;
            while (*q && i < max - 1) {
                if (delim ? (*q == delim) : (*q == '>' || *q == ' ')) break;
                out[i++] = *q++;
            }
            out[i] = 0;
            return 1;
        }
        p++;
    }
    return 0;
}

static int is_block_tag(const char *t)
{
    static const char *blocks[] = {
        "html", "body", "div", "p", "h1", "h2", "h3", "h4", "h5", "h6",
        "ul", "ol", "li", "table", "tr", "td", "th", "blockquote", "pre",
        "center", "header", "footer", "section", "nav", "article", "main",
        "form", "dl", "dt", "dd", "fieldset", "figure", "address"
    };
    for (int i = 0; i < (int)(sizeof(blocks) / sizeof(blocks[0])); i++)
        if (!strcmp(t, blocks[i])) return 1;
    return 0;
}

static int is_void_tag(const char *t)
{
    static const char *v[] = { "br", "hr", "img", "meta", "link", "input",
                               "source", "wbr", "area", "base", "col" };
    for (int i = 0; i < (int)(sizeof(v) / sizeof(v[0])); i++)
        if (!strcmp(t, v[i])) return 1;
    return 0;
}

/* --------------------------------------------------------------- layout */
typedef struct {
    int      x, y;
    int      line_h;
    int      scale;
    int      bold;
    uint32_t color;
    int      link_idx;
    int      indent;
    int      pre;
    int      skip;
    html_doc_t *d;
    int      width;
} layout_t;

static void add_rect(layout_t *L, int x, int y, int w, int h, uint32_t color)
{
    html_doc_t *d = L->d;
    if (d->nrect >= MAX_RECTS) return;
    d->rects[d->nrect].x = x;
    d->rects[d->nrect].y = y;
    d->rects[d->nrect].w = w;
    d->rects[d->nrect].h = h;
    d->rects[d->nrect].color = color;
    d->nrect++;
}

static void add_text(layout_t *L, const char *s, int len)
{
    html_doc_t *d = L->d;
    if (!len || d->nrun >= MAX_RUNS) return;
    if (d->pool_used + len + 1 >= (int)TEXT_POOL) return;

    int off = d->pool_used;
    memcpy(d->pool + off, s, (size_t)len);
    d->pool[off + len] = 0;
    d->pool_used += len + 1;

    d->runs[d->nrun].off = off;
    d->runs[d->nrun].len = len;
    d->runs[d->nrun].x = L->x;
    d->runs[d->nrun].y = L->y;
    d->runs[d->nrun].scale = L->scale;
    d->runs[d->nrun].bold = L->bold;
    d->runs[d->nrun].color = L->color;
    d->runs[d->nrun].link = L->link_idx;
    d->nrun++;

    if (L->link_idx >= 0 && L->link_idx < d->nlink) {
        hw_link_t *lk = &d->links[L->link_idx];
        int right = L->x + gfx_text_width_len(s, len, L->bold) * L->scale;
        int bottom = L->y + FONT_H * L->scale;
        if (right > lk->x + lk->w) lk->w = right - lk->x;
        if (bottom > lk->y + lk->h) lk->h = bottom - lk->y;
    }
}

static void newline(layout_t *L, int extra)
{
    html_doc_t *d = L->d;
    L->y += L->line_h + extra;
    L->x = MARGIN + L->indent;
    if (L->y + FONT_H > d->height) d->height = L->y + FONT_H;
}

static void emit_word(layout_t *L, const char *w, int len)
{
    int tw = gfx_text_width_len(w, len, L->bold) * L->scale;
    int maxx = L->width - MARGIN;
    if (L->x + tw > maxx && L->x > MARGIN + L->indent) {
        newline(L, 0);
    }
    /* hard-break words that are still too long */
    while (L->x + tw > maxx && len > 1) {
        int fit = (maxx - L->x) / (FONT_W * L->scale);
        if (fit < 1) { newline(L, 0); fit = (maxx - L->x) / (FONT_W * L->scale); }
        if (fit < 1) fit = 1;
        if (fit > len) fit = len;
        add_text(L, w, fit);
        L->x += fit * FONT_W * L->scale;
        w += fit;
        len -= fit;
        tw = gfx_text_width_len(w, len, L->bold) * L->scale;
        if (len > 0) newline(L, 0);
    }
    if (len > 0) {
        add_text(L, w, len);
        L->x += tw;
    }
}

static void emit_text(layout_t *L, const char *src)
{
    /* collapse whitespace, decode entities, wrap on word boundaries */
    int i = 0;
    while (src[i]) {
        while (src[i] == ' ' || src[i] == '\t' || src[i] == '\n' || src[i] == '\r') i++;
        if (!src[i]) break;
        int start = i;
        char word[256];
        int n = 0;
        while (src[i] && src[i] != ' ' && src[i] != '\t' &&
               src[i] != '\n' && src[i] != '\r' && n < 250) {
            if (src[i] == '&') {
                char ch;
                int used = 0;
                if (decode_entity(src + i + 1, &used, &ch)) {
                    word[n++] = ch;
                    i += used + 1;
                    continue;
                }
            }
            word[n++] = src[i++];
        }
        word[n] = 0;
        if (n > 0) {
            emit_word(L, word, n);
            if (src[i]) {
                /* trailing space before the next word */
                int sp = FONT_W * L->scale;
                if (L->x + sp < L->width - MARGIN) L->x += sp;
            }
        }
        if (i == start) i++;
    }
}

static void emit_pre_line(layout_t *L, const char *line, int len)
{
    char buf[256];
    int n = len > 250 ? 250 : len;
    for (int i = 0; i < n; i++) buf[i] = (line[i] == '\t') ? ' ' : line[i];
    buf[n] = 0;
    add_text(L, buf, n);
    newline(L, 0);
}

/* ------------------------------------------------------------- parsing */
html_doc_t *html_parse(const char *html, int width)
{
    html_doc_t *d = kcalloc(1, sizeof(html_doc_t));
    if (!d) return NULL;
    d->runs = kcalloc(MAX_RUNS, sizeof(hw_run_t));
    d->links = kcalloc(MAX_LINKS, sizeof(hw_link_t));
    d->rects = kcalloc(MAX_RECTS, sizeof(hw_rect_t));
    d->pool = kmalloc(TEXT_POOL);
    if (!d->runs || !d->links || !d->rects || !d->pool) {
        html_free(d);
        return NULL;
    }
    d->width = width > 120 ? width : 120;
    d->height = MARGIN;

    layout_t L;
    memset(&L, 0, sizeof(L));
    L.d = d;
    L.width = d->width;
    L.x = MARGIN;
    L.y = MARGIN;
    L.scale = 1;
    L.bold = 0;
    L.color = C_TEXT;
    L.link_idx = -1;
    L.line_h = FONT_H;

    /* simple saved style stack for <a>/<b>/<h*> nesting */
    struct { int scale, bold, link, indent; uint32_t color; } stack[32];
    int sp = 0;
    stack[0].scale = 1; stack[0].bold = 0; stack[0].link = -1;
    stack[0].indent = 0; stack[0].color = C_TEXT;

    const char *p = html;
    int in_title = 0, in_script = 0, in_style = 0;
    char title[128];
    title[0] = 0;

    while (*p) {
        if (*p == '<') {
            /* comment */
            if (!strncmp(p, "<!--", 4)) {
                const char *e = strstr(p + 4, "-->");
                p = e ? e + 3 : p + 4;
                continue;
            }
            /* CDATA / doctype */
            if (p[1] == '!' || p[1] == '?') {
                const char *e = strchr(p, '>');
                p = e ? e + 1 : p + 1;
                continue;
            }

            char tag[24];
            const char *tend = strchr(p, '>');
            if (!tend) break;
            int tlen = (int)(tend - p);
            char raw[512];
            if (tlen >= (int)sizeof(raw)) tlen = (int)sizeof(raw) - 1;
            memcpy(raw, p + 1, (size_t)tlen);
            raw[tlen] = 0;

            int closing = (raw[0] == '/');
            tag_name(raw, tag, sizeof(tag));

            if (in_script) {
                if (closing && !strcmp(tag, "script")) in_script = 0;
                p = tend + 1;
                continue;
            }
            if (in_style) {
                if (closing && !strcmp(tag, "style")) in_style = 0;
                p = tend + 1;
                continue;
            }
            if (!strcmp(tag, "script")) { in_script = 1; p = tend + 1; continue; }
            if (!strcmp(tag, "style"))  { in_style = 1;  p = tend + 1; continue; }
            if (!strcmp(tag, "title"))  { in_title = !closing; p = tend + 1; continue; }

            if (!strcmp(tag, "br")) {
                newline(&L, 0);
            } else if (!strcmp(tag, "hr")) {
                newline(&L, 4);
                add_rect(&L, MARGIN, L.y, L.width - MARGIN * 2, 1, C_BORDER_LIGHT);
                L.y += 8;
            } else if (!strcmp(tag, "img")) {
                char alt[64] = "image";
                attr_value(raw, "alt", alt, sizeof(alt));
                int iw = 120, ih = 60;
                if (L.x + iw > L.width - MARGIN) newline(&L, 0);
                add_rect(&L, L.x, L.y, iw, ih, C_WINDOW_ALT);
                L.x += iw + 4;
            } else if (!strcmp(tag, "a") && !closing) {
                char href[256];
                href[0] = 0;
                attr_value(raw, "href", href, sizeof(href));
                if (sp < 31) {
                    stack[sp + 1] = stack[sp];
                    sp++;
                }
                if (d->nlink < MAX_LINKS && href[0]) {
                    d->links[d->nlink].x = L.x;
                    d->links[d->nlink].y = L.y;
                    d->links[d->nlink].w = 0;
                    d->links[d->nlink].h = FONT_H;
                    strncpy(d->links[d->nlink].href, href, 255);
                    d->links[d->nlink].href[255] = 0;
                    L.link_idx = d->nlink;
                    d->nlink++;
                } else {
                    L.link_idx = -1;
                }
                stack[sp].link = L.link_idx;
                L.color = C_LINK;
                L.bold = 1;
            } else if (!strcmp(tag, "a") && closing) {
                L.link_idx = -1;
                if (sp > 0) {
                    L.scale = stack[sp].scale;
                    L.bold = stack[sp].bold;
                    L.color = stack[sp].color;
                    L.indent = stack[sp].indent;
                    sp--;
                } else {
                    L.color = C_TEXT;
                    L.bold = 0;
                }
            } else if (!strcmp(tag, "b") || !strcmp(tag, "strong")) {
                L.bold = closing ? 0 : 1;
            } else if (!strcmp(tag, "i") || !strcmp(tag, "em") || !strcmp(tag, "u")) {
                /* no italics in the bitmap font: keep the text readable */
            } else if (!strcmp(tag, "code") || !strcmp(tag, "tt")) {
                L.color = closing ? C_TEXT : 0xFF7FD8A0;
            } else if (!strcmp(tag, "h1") || !strcmp(tag, "h2")) {
                if (!closing) {
                    newline(&L, 6);
                    L.scale = 2; L.bold = 1; L.color = C_WHITE; L.line_h = FONT_H * 2;
                } else {
                    newline(&L, 4);
                    L.scale = 1; L.bold = 0; L.color = C_TEXT; L.line_h = FONT_H;
                }
            } else if (!strcmp(tag, "h3") || !strcmp(tag, "h4") ||
                       !strcmp(tag, "h5") || !strcmp(tag, "h6")) {
                if (!closing) {
                    newline(&L, 4);
                    L.scale = 1; L.bold = 1; L.color = 0xFF7FDFFF;
                } else {
                    newline(&L, 2);
                    L.bold = 0; L.color = C_TEXT;
                }
            } else if (!strcmp(tag, "li")) {
                if (!closing) {
                    newline(&L, 0);
                    L.indent = 16;
                    L.x = MARGIN + L.indent;
                    add_text(&L, "* ", 2);
                } else {
                    L.indent = 0;
                    newline(&L, 0);
                }
            } else if (!strcmp(tag, "blockquote")) {
                if (!closing) {
                    newline(&L, 4);
                    L.indent = 20;
                    L.color = C_TEXT_DIM;
                } else {
                    L.indent = 0;
                    L.color = C_TEXT;
                    newline(&L, 4);
                }
            } else if (!strcmp(tag, "pre")) {
                if (!closing) {
                    newline(&L, 4);
                    L.pre = 1;
                    L.color = 0xFF7FD8A0;
                    /* copy the verbatim block out and render line by line */
                    const char *start = tend + 1;
                    const char *endp = strstr(start, "</pre>");
                    if (!endp) endp = start + strlen(start);
                    const char *q = start;
                    while (q < endp) {
                        const char *nl = q;
                        while (nl < endp && *nl != '\n') nl++;
                        emit_pre_line(&L, q, (int)(nl - q));
                        q = (nl < endp) ? nl + 1 : nl;
                    }
                    L.pre = 0;
                    L.color = C_TEXT;
                    /* continue after </pre> */
                    const char *jump = strstr(tend + 1, "</pre>");
                    p = jump ? jump + 6 : endp;
                    newline(&L, 4);
                    continue;
                }
            } else if (!strcmp(tag, "p") || !strcmp(tag, "div") ||
                       !strcmp(tag, "tr") || !strcmp(tag, "section") ||
                       !strcmp(tag, "article") || !strcmp(tag, "header") ||
                       !strcmp(tag, "footer") || !strcmp(tag, "nav") ||
                       !strcmp(tag, "main") || !strcmp(tag, "form")) {
                if (!closing) newline(&L, 2);
                else newline(&L, 6);
            } else if (!strcmp(tag, "td") || !strcmp(tag, "th")) {
                if (!closing) {
                    L.x += 8;
                    if (!strcmp(tag, "th")) L.bold = 1;
                } else {
                    L.bold = 0;
                }
            } else if (is_block_tag(tag)) {
                if (!closing) newline(&L, 0);
                else newline(&L, 2);
            }

            if (!is_void_tag(tag) && !is_block_tag(tag) && !closing) {
                /* unknown inline tag: ignore */
            }
            p = tend + 1;
            continue;
        }

        /* text node */
        if (in_title) {
            const char *e = strchr(p, '<');
            int n = e ? (int)(e - p) : (int)strlen(p);
            if ((int)strlen(title) + n < 120) {
                strncat(title, p, (size_t)(n < 120 ? n : 120));
            }
            p = e ? e : p + n;
            continue;
        }

        const char *e = strchr(p, '<');
        int n = e ? (int)(e - p) : (int)strlen(p);
        if (n > 0) {
            char *chunk = kmalloc((size_t)n + 1);
            if (chunk) {
                memcpy(chunk, p, (size_t)n);
                chunk[n] = 0;
                emit_text(&L, chunk);
                kfree(chunk);
            }
        }
        p = e ? e : p + n;
        if (!*p) break;
    }

    strncpy(d->title, title[0] ? title : "Untitled page", sizeof(d->title) - 1);
    d->height = L.y + FONT_H + MARGIN;
    return d;
}

void html_free(html_doc_t *d)
{
    if (!d) return;
    if (d->runs)  kfree(d->runs);
    if (d->links) kfree(d->links);
    if (d->rects) kfree(d->rects);
    if (d->pool)  kfree(d->pool);
    kfree(d);
}

int html_height(html_doc_t *d)            { return d ? d->height : 0; }
const char *html_title(html_doc_t *d)     { return d ? d->title : ""; }

void html_draw(html_doc_t *d, int ox, int oy, int scroll)
{
    if (!d) return;

    for (int i = 0; i < d->nrect; i++) {
        hw_rect_t *r = &d->rects[i];
        int y = oy + r->y - scroll;
        gfx_fill(ox + r->x, y, r->w, r->h, r->color);
    }

    for (int i = 0; i < d->nrun; i++) {
        hw_run_t *r = &d->runs[i];
        int y = oy + r->y - scroll;
        if (y + FONT_H * r->scale < 0 || y > gui_screen_h()) continue;
        const char *s = d->pool + r->off;
        char tmp[128];
        int n = r->len < 127 ? r->len : 127;
        memcpy(tmp, s, (size_t)n);
        tmp[n] = 0;
        gfx_text_s(ox + r->x, y, tmp, r->color, r->bold, r->scale);
    }

    /* underline links */
    for (int i = 0; i < d->nlink; i++) {
        hw_link_t *l = &d->links[i];
        int y = oy + l->y - scroll;
        if (l->w > 0 && y > -20 && y < gui_screen_h())
            gfx_fill(ox + l->x, y + FONT_H + 1, l->w, 1, C_LINK);
    }
}

/* colour palette for light (paper) pages */
#define P_TEXT      0xFF1F2428u
#define P_TEXT_DIM  0xFF5A6169u
#define P_HEAD      0xFF0F1418u
#define P_ACCENT    0xFF2A6A9Bu
#define P_LINK      0xFF1A5FB4u
#define P_CODE      0xFF0B6E4Fu
#define P_QUOTE     0xFF4A5158u
#define P_RULE      0xFFC4C9CEu
#define P_IMG       0xFFDDE1E4u

/* map a dark-theme colour onto its light-theme counterpart */
static uint32_t paper(uint32_t c)
{
    if (c == C_TEXT)            return P_TEXT;
    if (c == C_TEXT_DIM)        return P_TEXT_DIM;
    if (c == C_WHITE)           return P_HEAD;
    if (c == C_ACCENT)          return P_ACCENT;
    if (c == C_LINK)            return P_LINK;
    if (c == 0xFF7FD8A0u)       return P_CODE;
    if (c == 0xFF7FDFFFu)       return P_ACCENT;
    if (c == C_WINDOW_ALT)      return P_IMG;
    if (c == C_BORDER_LIGHT)    return P_RULE;
    return c;
}

void html_draw_dark(html_doc_t *d, int ox, int oy, int scroll,
                    int clipx, int clipy, int clipw, int cliph)
{
    if (!d) return;

    /* remember the previous clip and install the viewport */
    int px, py, pw, ph;
    gui_clip_get(&px, &py, &pw, &ph);
    gui_clip_set(clipx, clipy, clipw, cliph);

    for (int i = 0; i < d->nrect; i++) {
        hw_rect_t *r = &d->rects[i];
        int y = oy + r->y - scroll;
        gfx_fill(ox + r->x, y, r->w, r->h, paper(r->color));
    }

    for (int i = 0; i < d->nrun; i++) {
        hw_run_t *r = &d->runs[i];
        int y = oy + r->y - scroll;
        if (y + FONT_H * r->scale < clipy || y > clipy + cliph) continue;
        const char *s = d->pool + r->off;
        char tmp[128];
        int n = r->len < 127 ? r->len : 127;
        memcpy(tmp, s, (size_t)n);
        tmp[n] = 0;
        gfx_text_s(ox + r->x, y, tmp, paper(r->color), r->bold, r->scale);
    }

    for (int i = 0; i < d->nlink; i++) {
        hw_link_t *l = &d->links[i];
        int y = oy + l->y - scroll;
        if (l->w > 0 && y > clipy - 20 && y < clipy + cliph)
            gfx_fill(ox + l->x, y + FONT_H + 1, l->w, 1, P_LINK);
    }

    gui_clip_set(px, py, pw, ph);
}

int html_hit_link(html_doc_t *d, int x, int y, int scroll, char *href, int hrefmax)
{
    if (!d || !href || hrefmax <= 0) return 0;
    for (int i = 0; i < d->nlink; i++) {
        hw_link_t *l = &d->links[i];
        if (l->w <= 0) continue;
        if (x >= l->x - 2 && x <= l->x + l->w + 2 &&
            y + scroll >= l->y - 2 && y + scroll <= l->y + l->h + 2) {
            strncpy(href, l->href, (size_t)(hrefmax - 1));
            href[hrefmax - 1] = 0;
            return 1;
        }
    }
    return 0;
}
