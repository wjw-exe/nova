/* =====================================================================
 *  NovaBrowser -- HTML rendering engine interface
 * ===================================================================== */
#ifndef NOVA_HTML_H
#define NOVA_HTML_H

#include <novaos.h>

typedef struct html_doc html_doc_t;

typedef struct {
    int      off, len;          /* offset into the document text pool      */
    int      x, y;              /* position relative to the page origin    */
    int      scale;             /* 1 = 8x16, 2 = 16x32 ...                 */
    int      bold;
    uint32_t color;
    int      link;              /* index into the link table, or -1        */
} hw_run_t;

typedef struct {
    int      x, y, w, h;        /* clickable area, relative to the page    */
    char     href[256];
} hw_link_t;

typedef struct {
    int      x, y, w, h;
    uint32_t color;
} hw_rect_t;

html_doc_t *html_parse(const char *html, int width);
void        html_free(html_doc_t *d);
int         html_height(html_doc_t *d);
const char *html_title(html_doc_t *d);

/* ox/oy = page origin on screen, scroll = vertical scroll offset */
void html_draw(html_doc_t *d, int ox, int oy, int scroll);

/* draw onto a light background; clip to the given screen rectangle.
 * link colour is remapped to a readable blue and text to near-black.  */
void html_draw_dark(html_doc_t *d, int ox, int oy, int scroll,
                    int clipx, int clipy, int clipw, int cliph);
int  html_hit_link(html_doc_t *d, int x, int y, int scroll, char *href, int hrefmax);

#endif /* NOVA_HTML_H */
