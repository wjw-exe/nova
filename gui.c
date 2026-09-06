/* =====================================================================
 *  NovaOS -- window manager core: compositing, events, widgets
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "font_cjk.h"
#include "wm.h"
#include "net.h"

static int absi(int v) { return v < 0 ? -v : v; }

#define TITLE_H    28
#define BORDER_W   1
#define BTN_W      24
#define BTN_H      18
#define RESIZE_GRIP 14
#define MAX_DIRTY  16
#define MAX_APPS   32

typedef struct { int x, y, w, h; } rect_t;

static window_t *win_head = NULL;      /* bottom of the z stack            */
static window_t *win_tail = NULL;      /* top of the z stack               */
static window_t *focus_win = NULL;
static window_t *modal_win = NULL;
static int       next_id = 1;
static int       running = 0;

static uint32_t *desktop_buf = NULL;

/* Back buffer for compositing.
 *
 * The compositor used to paint straight into the framebuffer: for every
 * dirty rectangle it first copied the desktop image back (wiping every
 * window), then redrew the windows on top.  A window drag issues a dirty
 * rectangle for every single mouse packet -- at 100 Hz that is a hundred
 * full wipes and redraws per second, which is exactly the violent
 * flicker that was reported.
 *
 * Painting into this buffer and blitting the finished rectangle once
 * means the hardware only ever sees complete frames. */
static uint32_t *back_buf = NULL;

/* Forward declared: draw_notify() sits above the definition and needs it. */
static void blit_rect(const rect_t *d);
static int       mouse_x = 0, mouse_y = 0, mouse_buttons = 0;
/* Set while the TTL console has parked the pointer: the PS/2 state
 * is ignored until a real mouse reports movement again. */
static int       mouse_override = 0;
static int       last_ps2_x = 0, last_ps2_y = 0;
static int       last_mx = 0, last_my = 0;
static uint32_t  last_click_ms = 0;
static int       last_click_x = 0, last_click_y = 0;
static int       last_wheel = 0;

static rect_t    dirty[MAX_DIRTY];
static int       dirty_count = 0;
static rect_t    g_clip = { 0, 0, 0, 0 };

/* Slack added around a dragged window's dirty rectangles so that drop
 * shadows and focus rings drawn outside the frame are repainted too. */
#define DRAG_PAD   8

/* Window frame geometry: Breeze rounds the top corners and drops a soft
 * shadow.  WIN_SHADOW must stay below DRAG_PAD so the dirty rectangles
 * raised while dragging still cover the shadow. */
#define WIN_RADIUS   4
#define WIN_SHADOW   4

static int       drag_mode = 0;        /* 1 move, 2 resize                 */
static int       drag_off_x = 0, drag_off_y = 0;
static int       drag_orig_x = 0, drag_orig_y = 0, drag_orig_w = 0, drag_orig_h = 0;

static app_entry_t apps[MAX_APPS];
static int         app_count = 0;

static char  notify_text[128];
static uint32_t notify_until = 0;

extern void net_poll(void);

/* ------------------------------------------------------------- helpers */
static int rect_overlap(rect_t a, rect_t b, rect_t *out)
{
    int x0 = a.x > b.x ? a.x : b.x;
    int y0 = a.y > b.y ? a.y : b.y;
    int x1 = (a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w);
    int y1 = (a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h);
    if (x0 >= x1 || y0 >= y1) return 0;
    if (out) { out->x = x0; out->y = y0; out->w = x1 - x0; out->h = y1 - y0; }
    return 1;
}

/* --- hover highlight tracking ----------------------------------------
 * Hover bars are painted inside on_draw from the current pointer
 * position.  When the pointer moves away the old bar has to be
 * repainted, but only the small cursor rectangle was invalidated, so
 * the rest of the bar stayed on screen as a coloured smear.
 *
 * Every rectangle accepted by hit_rect() *while painting* is therefore
 * remembered here, and the next mouse move invalidates it.
 * ------------------------------------------------------------------- */
static int    hover_painting = 0;
static rect_t hover_now  = { 0, 0, 0, 0 };
static rect_t hover_prev = { 0, 0, 0, 0 };

static void hover_note(int x, int y, int w, int h)
{
    int x0, y0, x1, y1;

    if (w <= 0 || h <= 0) return;
    if (hover_now.w <= 0) {
        hover_now.x = x; hover_now.y = y; hover_now.w = w; hover_now.h = h;
        return;
    }
    x0 = x < hover_now.x ? x : hover_now.x;
    y0 = y < hover_now.y ? y : hover_now.y;
    x1 = (x + w) > (hover_now.x + hover_now.w) ? (x + w) : (hover_now.x + hover_now.w);
    y1 = (y + h) > (hover_now.y + hover_now.h) ? (y + h) : (hover_now.y + hover_now.h);

    /* Merging everything can end up invalidating a whole window on every
     * pointer move; past a sane area keep only the newest rectangle. */
    if ((x1 - x0) * (y1 - y0) > 220 * 220) {
        hover_now.x = x; hover_now.y = y; hover_now.w = w; hover_now.h = h;
        return;
    }
    hover_now.x = x0; hover_now.y = y0;
    hover_now.w = x1 - x0; hover_now.h = y1 - y0;
}

int hit_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    if (x >= rx && y >= ry && x < rx + rw && y < ry + rh) {
        if (hover_painting) hover_note(rx, ry, rw, rh);
        return 1;
    }
    return 0;
}

static void clip_set(int x, int y, int w, int h)
{
    g_clip.x = x; g_clip.y = y; g_clip.w = w; g_clip.h = h;
}

/* -------------------------------------------------------------- desktop */
static int desktop_init(void)
{
    if (!g_fb.present) return 0;
    desktop_buf = kmalloc(g_fb.pitch * g_fb.height);
    if (!desktop_buf) return 0;

    /* If this fails, keep the desktop cache and let the compositor fall
     * back to drawing straight into video memory.  Freeing desktop_buf
     * here would leave nothing to restore the background from. */
    back_buf = kmalloc(g_fb.pitch * g_fb.height);
    return 1;
}

void gui_invalidate_rect(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    for (int i = 0; i < dirty_count; i++) {
        /* merge overlapping / touching rectangles */
        if (x < dirty[i].x + dirty[i].w + 2 && x + w + 2 > dirty[i].x &&
            y < dirty[i].y + dirty[i].h + 2 && y + h + 2 > dirty[i].y) {
            int x0 = x < dirty[i].x ? x : dirty[i].x;
            int y0 = y < dirty[i].y ? y : dirty[i].y;
            int x1 = (x + w) > (dirty[i].x + dirty[i].w) ? (x + w) : (dirty[i].x + dirty[i].w);
            int y1 = (y + h) > (dirty[i].y + dirty[i].h) ? (y + h) : (dirty[i].y + dirty[i].h);
            dirty[i].x = x0; dirty[i].y = y0;
            dirty[i].w = x1 - x0; dirty[i].h = y1 - y0;
            return;
        }
    }
    if (dirty_count >= MAX_DIRTY) {
        /* Running out of slots: fold the pending rectangles into one.
         * The rectangle being added MUST go into that union as well --
         * dropping it here is what used to leave cursor and highlight
         * smears behind, because the cursor's old position is very
         * often the one that arrives after the table has filled up. */
        int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
        for (int i = 0; i < dirty_count; i++) {
            if (dirty[i].x < x0) x0 = dirty[i].x;
            if (dirty[i].y < y0) y0 = dirty[i].y;
            if (dirty[i].x + dirty[i].w > x1) x1 = dirty[i].x + dirty[i].w;
            if (dirty[i].y + dirty[i].h > y1) y1 = dirty[i].y + dirty[i].h;
        }
        dirty[0].x = x0; dirty[0].y = y0;
        dirty[0].w = x1 - x0; dirty[0].h = y1 - y0;
        dirty_count = 1;
        return;
    }
    dirty[dirty_count].x = x;
    dirty[dirty_count].y = y;
    dirty[dirty_count].w = w;
    dirty[dirty_count].h = h;
    dirty_count++;
}

/* Re-render the cached desktop image and repaint everything.
 *
 * Marking the screen dirty is not enough on its own: the compositor
 * restores the desktop by copying from desktop_buf, so anything baked
 * into that buffer -- a selected icon, for instance -- comes back on
 * every repaint until the buffer itself is rebuilt. */
void gui_repaint_desktop(void)
{
    if (desktop_buf) wm_paint_desktop(desktop_buf);
    gui_invalidate_all();
}

void gui_invalidate_all(void)
{
    dirty_count = 0;
    if (!g_fb.present) return;
    gui_invalidate_rect(0, 0, (int)g_fb.width, (int)g_fb.height);
}

/* --------------------------------------------------------- gfx wrappers */
void gfx_fill(int x, int y, int w, int h, uint32_t color)
{
    int cx0 = x > g_clip.x ? x : g_clip.x;
    int cy0 = y > g_clip.y ? y : g_clip.y;
    int cx1 = (x + w) < (g_clip.x + g_clip.w) ? (x + w) : (g_clip.x + g_clip.w);
    int cy1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    if (cx0 >= cx1 || cy0 >= cy1) return;
    fb_fill_rect(cx0, cy0, cx1 - cx0, cy1 - cy0, color);
}

void gfx_fill_alpha(int x, int y, int w, int h, uint32_t color, uint8_t alpha)
{
    int cx0 = x > g_clip.x ? x : g_clip.x;
    int cy0 = y > g_clip.y ? y : g_clip.y;
    int cx1 = (x + w) < (g_clip.x + g_clip.w) ? (x + w) : (g_clip.x + g_clip.w);
    int cy1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    if (cx0 >= cx1 || cy0 >= cy1) return;
    fb_fill_rect_alpha(cx0, cy0, cx1 - cx0, cy1 - cy0, color, alpha);
}

void gfx_rect(int x, int y, int w, int h, uint32_t color)
{
    gfx_fill(x, y, w, 1, color);
    gfx_fill(x, y + h - 1, w, 1, color);
    gfx_fill(x, y, 1, h, color);
    gfx_fill(x + w - 1, y, 1, h, color);
}

void gfx_line(int x0, int y0, int x1, int y1, uint32_t color)
{
    int dx = x1 - x0, dy = y1 - y0;
    int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int err = ax - ay;
    for (int guard = 0; guard < 8192; guard++) {
        if (x0 >= g_clip.x && y0 >= g_clip.y &&
            x0 < g_clip.x + g_clip.w && y0 < g_clip.y + g_clip.h)
            fb_putpixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -ay) { err -= ay; x0 += sx; }
        if (e2 < ax)  { err += ax; y0 += sy; }
    }
}

void gfx_circle(int cx, int cy, int r, uint32_t color)
{
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        const int px[8] = { cx + x, cx + y, cx - y, cx - x, cx - x, cx - y, cx + y, cx + x };
        const int py[8] = { cy + y, cy + x, cy + x, cy + y, cy - y, cy - x, cy - x, cy - y };
        for (int i = 0; i < 8; i++)
            if (px[i] >= g_clip.x && py[i] >= g_clip.y &&
                px[i] < g_clip.x + g_clip.w && py[i] < g_clip.y + g_clip.h)
                fb_putpixel(px[i], py[i], color);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x) + 1; }
    }
}

void gfx_circle_fill(int cx, int cy, int r, uint32_t color)
{
    for (int y = -r; y <= r; y++) {
        int d = r * r - y * y;
        if (d < 0) continue;
        int span = 0;
        while (span * span <= d) span++;
        gfx_fill(cx - span, cy + y, span * 2, 1, color);
    }
}

void gfx_vgrad(int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    if (h <= 0) return;
    uint8_t tr = (uint8_t)((top >> 16) & 0xFF), tg = (uint8_t)((top >> 8) & 0xFF), tb = (uint8_t)(top & 0xFF);
    uint8_t br = (uint8_t)((bottom >> 16) & 0xFF), bg = (uint8_t)((bottom >> 8) & 0xFF), bb = (uint8_t)(bottom & 0xFF);
    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    for (int yy = y0; yy < y1; yy++) {
        int t = (h == 1) ? 0 : ((yy - y) * 255) / (h - 1);
        uint8_t r = (uint8_t)((tr * (255 - t) + br * t) / 255);
        uint8_t g = (uint8_t)((tg * (255 - t) + bg * t) / 255);
        uint8_t b = (uint8_t)((tb * (255 - t) + bb * t) / 255);
        gfx_fill(x, yy, w, 1, RGB(r, g, b));
    }
}

/* The kernel is freestanding: there is no libm to link against, so the
 * handful of floating point helpers the rounded rectangle code needs are
 * implemented here.  Pixel geometry only needs a few bits of precision. */
static double n_floor(double v)
{
    if (v >= 0.0) return (double)(long)v;
    long n = (long)v;
    return (v == (double)n) ? (double)n : (double)(n - 1);
}

static double n_ceil(double v)
{
    return -n_floor(-v);
}

static double n_sqrt(double v)
{
    if (v <= 0.0) return 0.0;
    double x = v;
    for (int i = 0; i < 12; i++) {
        if (x <= 0.0) { x = 1e-9; continue; }
        x = 0.5 * (x + v / x);
    }
    return x;
}

/* Distance from the vertical edge of a rounded rectangle at row `ry`.
 * Rows in the middle have no inset; rows inside a corner band are pulled
 * in by the circle offset.  Pure geometry, no drawing. */
/* r_top / r_bottom lets a shape be rounded only along one edge, which is
 * what a window title bar needs: its top follows the frame's curve while
 * its bottom sits square on the client area. */
static double round_row_inset(int h, int r_top, int r_bottom, int ry)
{
    double r, dy;
    if (ry < r_top)                         { r = r_top;    dy = r - ry - 0.5; }
    else if (r_bottom > 0 && ry >= h - r_bottom)
                                            { r = r_bottom; dy = (double)(ry - (h - r_bottom)) + 0.5; }
    else                                    return 0.0;

    double d2 = r * r - dy * dy;
    if (d2 <= 0.0) return r;                  /* row entirely outside */
    return r - n_sqrt(d2);
}

/* Antialiased single pixel; coverage 0..1 scaled by an overall alpha. */
static void plot_aa_a(int x, int y, uint32_t color, double cov, int alpha)
{
    if (cov <= 0.004) return;
    int a = (int)(cov * (double)alpha + 0.5);
    if (a <= 0) return;
    if (a >= 255) { gfx_fill(x, y, 1, 1, color); return; }
    gfx_fill_alpha(x, y, 1, 1, color, (uint8_t)a);
}

static void plot_aa(int x, int y, uint32_t color, double cov)
{
    plot_aa_a(x, y, color, cov, 255);
}

/* Draw a single row of a rounded rectangle.  Shared by the flat and the
 * gradient variants so the corner geometry exists in one place. */
static void round_row(int x, int y, int w, int h, int r_top, int r_bottom,
                      int ry, uint32_t color, int alpha)
{
    /* Which corner band this row falls in, or 0 for the straight middle.
     * Rows in the middle have an inset of 0 and must never be skipped --
     * testing "inset >= radius" against a zero radius throws away the
     * entire body of any shape that is square along the bottom, which is
     * exactly what a window frame is. */
    double r_here = 0.0;
    if (ry < r_top)                                r_here = (double)r_top;
    else if (r_bottom > 0 && ry >= h - r_bottom)   r_here = (double)r_bottom;

    double inset = round_row_inset(h, r_top, r_bottom, ry);
    if (r_here > 0.0 && inset >= r_here) return;   /* outside the shape */

    double xa = (double)x + inset;                       /* span [xa, xb) */
    double xb = (double)(x + w) - inset;
    if (xb <= xa) return;

    int i0 = (int)n_ceil(xa);
    int i1 = (int)n_floor(xb);
    if (i1 > i0) {
        int cx0 = i0 > g_clip.x ? i0 : g_clip.x;
        int cx1 = i1 < (g_clip.x + g_clip.w) ? i1 : (g_clip.x + g_clip.w);
        if (cx1 > cx0) {
            if (alpha >= 255) fb_fill_rect(cx0, y + ry, cx1 - cx0, 1, color);
            else fb_fill_rect_alpha(cx0, y + ry, cx1 - cx0, 1, color,
                                    (uint8_t)alpha);
        }
    }
    /* partial pixel just outside each end */
    if (i0 - 1 >= x) plot_aa_a(i0 - 1, y + ry, color, (double)i0 - xa, alpha);
    if (i1 < x + w)  plot_aa_a(i1, y + ry, color, (double)xb - i1, alpha);
}

/* Blend two 0xRRGGBB colours; t is 0..255 towards b. */
static uint32_t mix_c(uint32_t a, uint32_t b, int t)
{
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    return RGB((ar * (255 - t) + br * t) / 255,
               (ag * (255 - t) + bg * t) / 255,
               (ab * (255 - t) + bb * t) / 255);
}

static int clamp_r(int w, int h, int r)
{
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    return r < 0 ? 0 : r;
}

void gfx_round_fill(int x, int y, int w, int h, int r, uint32_t color)
{
    if (w <= 0 || h <= 0) return;
    r = clamp_r(w, h, r);
    if (r <= 0) { gfx_fill(x, y, w, h, color); return; }

    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    for (int yy = y0; yy < y1; yy++)
        round_row(x, y, w, h, r, r, yy - y, color, 255);
}

/* Rounded rectangle with a vertical gradient: the corners stay smooth
 * while the body shades, which a plain round fill cannot do. */
void gfx_round_vgrad(int x, int y, int w, int h, int r,
                     uint32_t top, uint32_t bottom)
{
    if (w <= 0 || h <= 0) return;
    r = clamp_r(w, h, r);
    if (r <= 0) { gfx_vgrad(x, y, w, h, top, bottom); return; }

    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    for (int yy = y0; yy < y1; yy++) {
        int t = (h <= 1) ? 0 : ((yy - y) * 255) / (h - 1);
        round_row(x, y, w, h, r, r, yy - y, mix_c(top, bottom, t), 255);
    }
}

void gfx_round_rect(int x, int y, int w, int h, int r, uint32_t color)
{
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { gfx_rect(x, y, w, h, color); return; }

    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);

    for (int yy = y0; yy < y1; yy++) {
        int ry = yy - y;
        double inset = round_row_inset(h, r, r, ry);
        if (inset >= (double)r) continue;

        double xa = (double)x + inset;
        double xb = (double)(x + w) - inset;

        int pl = (int)n_floor(xa);                 /* left border pixel   */
        int pr = (int)n_ceil(xb) - 1;              /* right border pixel  */
        double cl = (double)(pl + 1) - xa;       /* its coverage        */
        double cr = xb - (double)pr;

        /* the very first and last rows are horizontal edges: fill them
         * end to end, not just the two ends */
        if (ry == 0 || ry == h - 1) {
            for (int px = pl; px <= pr; px++) {
                double c = 1.0;
                if (px == pl) c = cl;
                else if (px == pr) c = cr;
                plot_aa(px, yy, color, c);
            }
        } else {
            plot_aa(pl, yy, color, cl);
            plot_aa(pr, yy, color, cr);
        }
    }
}

/* Rounded along the top edge only, square along the bottom.  Used for
 * window frames and title bars, where the foot of the window meets the
 * client area and must stay square. */
void gfx_round_vgrad_top(int x, int y, int w, int h, int r,
                        uint32_t top, uint32_t bottom)
{
    if (w <= 0 || h <= 0) return;
    r = clamp_r(w, h, r);
    if (r <= 0) { gfx_vgrad(x, y, w, h, top, bottom); return; }

    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    for (int yy = y0; yy < y1; yy++) {
        int t = (h <= 1) ? 0 : ((yy - y) * 255) / (h - 1);
        round_row(x, y, w, h, r, 0, yy - y, mix_c(top, bottom, t), 255);
    }
}

void gfx_round_fill_top(int x, int y, int w, int h, int r, uint32_t color)
{
    if (w <= 0 || h <= 0) return;
    r = clamp_r(w, h, r);
    if (r <= 0) { gfx_fill(x, y, w, h, color); return; }

    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    for (int yy = y0; yy < y1; yy++)
        round_row(x, y, w, h, r, 0, yy - y, color, 255);
}

/* Rounded rectangle in a translucent colour, used for menu drop shadows
 * where a hard edged rectangle reads as a sticker rather than a shadow. */
void gfx_round_fill_alpha(int x, int y, int w, int h, int r,
                          uint32_t color, uint8_t alpha)
{
    if (w <= 0 || h <= 0 || alpha == 0) return;
    r = clamp_r(w, h, r);
    if (r <= 0) { gfx_fill_alpha(x, y, w, h, color, alpha); return; }

    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    for (int yy = y0; yy < y1; yy++)
        round_row(x, y, w, h, r, r, yy - y, color, alpha);
}

void gfx_round_fill_alpha_top(int x, int y, int w, int h, int r,
                              uint32_t color, uint8_t alpha)
{
    if (w <= 0 || h <= 0 || alpha == 0) return;
    r = clamp_r(w, h, r);
    if (r <= 0) { gfx_fill_alpha(x, y, w, h, color, alpha); return; }

    int y0 = y > g_clip.y ? y : g_clip.y;
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    for (int yy = y0; yy < y1; yy++)
        round_row(x, y, w, h, r, 0, yy - y, color, alpha);
}

void gfx_text_s(int x, int y, const char *s, uint32_t color, int bold, int scale)
{
    if (!s || scale < 1) return;
    fb_draw_text_clipped(x, y, s, color, scale, bold,
                         g_clip.x, g_clip.y, g_clip.w, g_clip.h);
}

void gfx_text(int x, int y, const char *s, uint32_t color, int bold)
{
    gfx_text_s(x, y, s, color, bold, 1);
}

int gfx_text_width(const char *s, int bold)
{
    (void)bold;
    /* Bytes are not pixels: a Chinese character is three bytes wide in
     * UTF-8 but sixteen pixels on screen. */
    return fb_text_width(s, 1);
}

int gfx_text_width_len(const char *s, int len, int bold)
{
    int w = 0, used = 0;
    (void)bold;
    if (!s) return 0;
    while (*s && used < len) {
        uint32_t cp = 0;
        int adv = utf8_decode(s, &cp);
        if (adv <= 0) break;
        if (used + adv > len) break;
        w += glyph_width(cp);
        s += adv;
        used += adv;
    }
    return w;
}

void gfx_blit(int x, int y, int w, int h, const uint32_t *src)
{
    if (!g_fb.present || !src || w <= 0 || h <= 0) return;

    int x0 = x > g_clip.x ? x : g_clip.x;
    int y0 = y > g_clip.y ? y : g_clip.y;
    int x1 = (x + w) < (g_clip.x + g_clip.w) ? (x + w) : (g_clip.x + g_clip.w);
    int y1 = (y + h) < (g_clip.y + g_clip.h) ? (y + h) : (g_clip.y + g_clip.h);
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t stride = g_fb.pitch / 4;
    for (int yy = y0; yy < y1; yy++) {
        const uint32_t *s = src + (size_t)(yy - y) * (size_t)w + (size_t)(x0 - x);
        memcpy(g_fb.addr + (size_t)yy * stride + (size_t)x0, s,
               (size_t)(x1 - x0) * sizeof(uint32_t));
    }
}

void gfx_bmp(int x, int y, bmp_image_t *img)
{
    if (!img) return;
    for (int yy = 0; yy < img->height; yy++) {
        for (int xx = 0; xx < img->width; xx++) {
            int px = x + xx, py = y + yy;
            if (px < g_clip.x || py < g_clip.y ||
                px >= g_clip.x + g_clip.w || py >= g_clip.y + g_clip.h) continue;
            uint32_t c = img->pixels[yy * img->width + xx];
            fb_putpixel(px, py, c);
        }
    }
}

void gfx_bmp_scaled(int x, int y, int w, int h, bmp_image_t *img)
{
    if (!img || w <= 0 || h <= 0) return;
    for (int yy = 0; yy < h; yy++) {
        int sy = yy * img->height / h;
        for (int xx = 0; xx < w; xx++) {
            int px = x + xx, py = y + yy;
            if (px < g_clip.x || py < g_clip.y ||
                px >= g_clip.x + g_clip.w || py >= g_clip.y + g_clip.h) continue;
            fb_putpixel(px, py, img->pixels[sy * img->width + xx * img->width / w]);
        }
    }
}

/* -------------------------------------------------------------- widgets */
void gui_button(int x, int y, int w, int h, const char *label, int state)
{
    uint32_t bg = C_BUTTON, fg = C_TEXT;
    if (state == BTN_HOVER)   bg = C_BUTTON_HI;
    if (state == BTN_PRESSED) bg = C_ACCENT_DARK;
    if (state == BTN_DISABLED) { bg = C_WINDOW_ALT; fg = C_TEXT_DIM; }

    /* Breeze buttons: rounded, very slightly graded, with a one pixel
     * lighter seam along the top that reads as a highlight.  A flat
     * rectangle with a hard outline looked cheap by comparison. */
    uint32_t top = mix_c(bg, C_WHITE, 20);
    uint32_t bot = mix_c(bg, C_BLACK, 26);
    gfx_round_vgrad(x, y, w, h, 3, top, bot);

    gfx_round_rect(x, y, w, h, 3, state == BTN_HOVER ? C_ACCENT : C_BORDER);
    if (state != BTN_PRESSED && state != BTN_DISABLED)
        gfx_round_rect(x + 1, y + 1, w - 2, h - 2, 2, mix_c(bg, C_WHITE, 34));

    int tw = gfx_text_width(label, 0);
    int tx = x + (w - tw) / 2;
    int ty = y + (h - FONT_H) / 2 + (state == BTN_PRESSED ? 1 : 0);
    gfx_text(tx, ty, label, fg, 0);
}

void gui_button_accent(int x, int y, int w, int h, const char *label, int state)
{
    uint32_t bg = C_ACCENT;
    if (state == BTN_HOVER)   bg = 0xFF4EBEF5;
    if (state == BTN_PRESSED) bg = C_ACCENT_DARK;
    if (state == BTN_DISABLED) bg = C_ACCENT_DIM;
    gfx_round_vgrad(x, y, w, h, 3,
                    mix_c(bg, C_WHITE, 26), mix_c(bg, C_BLACK, 22));
    gfx_round_rect(x, y, w, h, 3, C_ACCENT_DARK);
    if (state != BTN_PRESSED && state != BTN_DISABLED)
        gfx_round_rect(x + 1, y + 1, w - 2, h - 2, 2, mix_c(bg, C_WHITE, 44));
    int tw = gfx_text_width(label, 1);
    int tx = x + (w - tw) / 2;
    int ty = y + (h - FONT_H) / 2 + (state == BTN_PRESSED ? 1 : 0);
    gfx_text(tx, ty, label, C_WHITE, 1);
}

void gui_field(int x, int y, int w, int h, const char *text, int cursor, int focused)
{
    /* Sunken look: a dark seam along the top makes the field read as
     * pressed into the surface rather than painted on it. */
    gfx_round_fill(x, y, w, h, 3, C_FIELD);
    gfx_round_rect(x, y, w, h, 3, focused ? C_ACCENT : C_BORDER_LIGHT);
    if (!focused) gfx_round_rect(x + 1, y + 1, w - 2, h - 2, 2,
                                 mix_c(C_FIELD, C_BLACK, 40));

    int maxchars = (w - 8) / FONT_W;
    int len = (int)strlen(text);
    int start = 0;
    if (cursor >= maxchars) start = cursor - maxchars + 1;
    if (len - start < maxchars) start = len - maxchars + 1 > 0 ? len - maxchars + 1 : 0;

    char vis[128];
    int n = len - start;
    if (n > maxchars - 1) n = maxchars - 1;
    if (n < 0) n = 0;
    memcpy(vis, text + start, (size_t)n);
    vis[n] = 0;
    gfx_text(x + 4, y + (h - FONT_H) / 2, vis, C_FIELD_TEXT, 0);

    if (focused && ((int)(timer_ticks() / 30) & 1)) {
        int cxp = x + 4 + (cursor - start) * FONT_W;
        gfx_fill(cxp, y + 4, 1, h - 8, C_ACCENT);
    }
}

void gui_scrollbar(int x, int y, int w, int h, int total, int visible, int pos)
{
    gfx_fill(x, y, w, h, C_WINDOW_ALT);
    if (total <= visible || visible <= 0) return;
    int track = h - 4;
    int thumb = track * visible / total;
    if (thumb < 14) thumb = 14;
    int maxpos = total - visible;
    int ty = y + 2 + (track - thumb) * pos / maxpos;
    gfx_round_fill(x + 2, ty, w - 4, thumb, (w - 4) / 2, C_BUTTON_HI);
    gfx_round_rect(x + 2, ty, w - 4, thumb, (w - 4) / 2, C_BORDER);
}

void gui_checkbox(int x, int y, const char *label, int checked, int hover)
{
    gfx_round_fill(x, y, 14, 14, 3, C_FIELD);
    gfx_round_rect(x, y, 14, 14, 3, hover ? C_ACCENT : C_BORDER_LIGHT);
    if (checked) {
        gfx_round_fill(x + 3, y + 3, 8, 8, 2, C_ACCENT);
        gfx_round_rect(x + 3, y + 3, 8, 8, 2, mix_c(C_ACCENT, C_WHITE, 60));
    }
    gfx_text(x + 20, y - 1, label, C_TEXT, 0);
}

void gui_panel_title(int x, int y, int w, const char *text)
{
    gfx_text(x + 6, y + 2, text, C_ACCENT, 1);
    gfx_fill(x, y + FONT_H + 4, w, 1, C_BORDER);
}

/* --------------------------------------------------------------- cursor */
static const char *cursor_bits[20] = {
    "#...........",
    "##..........",
    "#o#.........",
    "#oo#........",
    "#ooo#.......",
    "#oooo#......",
    "#ooooo#.....",
    "#oooooo#....",
    "#ooooooo#...",
    "#oooooooo#..",
    "#ooooooooo#.",
    "#oooooooooo#",
    "#oooooo#####",
    "###ooo#.....",
    "..#ooo#.....",
    "..#oo#......",
    "...#o#......",
    "...##.......",
    "....#.......",
    "............",
};

#define CURSOR_W 12
#define CURSOR_H 20

/* Where the cursor was last painted.  The compositor only redraws inside
 * dirty rectangles, so both the old and the new spot have to be marked --
 * without this the pointer simply never moves. */
static int cur_painted_x = 0;
static int cur_painted_y = 0;

static void cursor_invalidate(void)
{
    gui_invalidate_rect(cur_painted_x, cur_painted_y, CURSOR_W, CURSOR_H);
    gui_invalidate_rect(mouse_x, mouse_y, CURSOR_W, CURSOR_H);
    cur_painted_x = mouse_x;
    cur_painted_y = mouse_y;
}

/* ==================================================================
 *  Pointer trail ("TTL mode")
 *
 *  Every sample lives for TRAIL_TTL milliseconds and fades out over
 *  that time.  The important part is teardown: when a sample expires
 *  its rectangle is invalidated, so the compositor repaints that patch
 *  without the blob and the smear disappears.  Turning the mode off
 *  drains the queue the same way -- nothing is ever left on screen.
 * ================================================================== */
#define TRAIL_MAX   48
#define TRAIL_TTL   420u        /* lifetime of one sample, in ms       */
#define TRAIL_MIN   5           /* minimum distance between samples    */
#define TRAIL_A     170u        /* opacity of a brand new sample       */

typedef struct { int x, y; unsigned t; } trail_t;

static trail_t g_trail[TRAIL_MAX];
static int     g_trail_n  = 0;
static int     g_trail_on = 0;

int gui_trail_enabled(void) { return g_trail_on; }

static void trail_drop(int first, int n)
{
    for (int i = 0; i < n; i++)
        gui_invalidate_rect(g_trail[first + i].x - 7, g_trail[first + i].y - 7,
                            14, 14);
}

/* Forget every sample, repainting what they covered. */
static void trail_clear(void)
{
    if (g_trail_n > 0) trail_drop(0, g_trail_n);
    g_trail_n = 0;
}

void gui_trail_set(int on)
{
    if (on && !g_trail_on) { g_trail_on = 1; return; }
    if (!on && g_trail_on) { g_trail_on = 0; trail_clear(); }
}

static void trail_push(int x, int y)
{
    if (!g_trail_on) return;
    unsigned now = (unsigned)uptime_ms();

    if (g_trail_n > 0) {
        trail_t *l = &g_trail[g_trail_n - 1];
        int dx = x - l->x, dy = y - l->y;
        if (dx * dx + dy * dy < TRAIL_MIN * TRAIL_MIN) return;
    }
    if (g_trail_n >= TRAIL_MAX) {
        /* Full: retire the oldest sample and repaint where it was. */
        trail_drop(0, 1);
        memmove(&g_trail[0], &g_trail[1], sizeof(trail_t) * (TRAIL_MAX - 1));
        g_trail_n--;
    }
    g_trail[g_trail_n].x = x;
    g_trail[g_trail_n].y = y;
    g_trail[g_trail_n].t = now;
    g_trail_n++;
}

/* Called once per frame: retire samples whose time to live has run out. */
static void trail_expire(void)
{
    if (g_trail_n == 0) return;
    unsigned now = (unsigned)uptime_ms();
    int drop = 0;
    while (drop < g_trail_n && now - g_trail[drop].t >= TRAIL_TTL) drop++;
    if (drop <= 0) return;
    trail_drop(0, drop);
    memmove(&g_trail[0], &g_trail[drop], sizeof(trail_t) * (size_t)(g_trail_n - drop));
    g_trail_n -= drop;
}

static void draw_trail(void)
{
    if (!g_trail_on || g_trail_n == 0) return;
    unsigned now = (unsigned)uptime_ms();

    for (int i = 0; i < g_trail_n; i++) {
        unsigned age = now - g_trail[i].t;
        if (age >= TRAIL_TTL) continue;
        unsigned left = TRAIL_TTL - age;
        int a  = (int)((left * TRAIL_A) / TRAIL_TTL);
        int sz = 3 + (int)((left * 7u) / TRAIL_TTL);       /* 10 -> 3 px */
        gfx_fill_alpha(g_trail[i].x - sz / 2, g_trail[i].y - sz / 2,
                       sz, sz, C_ACCENT, (uint8_t)a);
        if (left > TRAIL_TTL / 2)
            gfx_fill_alpha(g_trail[i].x - 1, g_trail[i].y - 1, 2, 2,
                           0xFFDCEBFA, (uint8_t)a);
    }
}

static void draw_cursor(int x, int y)
{
    for (int yy = 0; yy < 20; yy++) {
        for (int xx = 0; xx < 12; xx++) {
            char c = cursor_bits[yy][xx];
            if (c == '.') continue;
            int px = x + xx, py = y + yy;
            if (px < g_clip.x || py < g_clip.y ||
                px >= g_clip.x + g_clip.w || py >= g_clip.y + g_clip.h) continue;
            fb_putpixel(px, py, c == '#' ? 0xFF000000 : 0xFFFFFFFF);
        }
    }
}

/* -------------------------------------------------------------- windows */
void win_layout(window_t *w)
{
    int top = (w->flags & WIN_DECOR) ? TITLE_H : 0;
    int b = (w->flags & WIN_DECOR) ? BORDER_W : 0;
    w->cx = w->x + b;
    w->cy = w->y + top;
    w->cw = w->w - b * 2;
    w->ch = w->h - top - b;
    if (w->cw < 0) w->cw = 0;
    if (w->ch < 0) w->ch = 0;
}

window_t *win_create(const char *title, int x, int y, int w, int h, uint32_t flags)
{
    window_t *nw = kcalloc(1, sizeof(window_t));
    if (!nw) return NULL;
    nw->id = next_id++;
    strncpy(nw->title, title ? title : "Window", sizeof(nw->title) - 1);
    nw->x = x; nw->y = y; nw->w = w; nw->h = h;
    nw->min_w = 160; nw->min_h = 100;
    nw->flags = flags | WIN_VISIBLE;

    /* Clamp to the screen.  The default sizes are drawn for 1024x768,
       but the bootloader may have negotiated a smaller VBE mode, and a
       window must never cover the panel or run off the right edge. */
    {
        int sw = gui_screen_w();
        int sh = gui_screen_h() - PANEL_H;
        int deco = (flags & WIN_DECOR) ? TITLE_H : 0;
        int maxw = sw - 16;
        int maxh = sh - deco - 16;
        if (maxw < 160) maxw = 160;
        if (maxh < 100) maxh = 100;
        if (nw->w > maxw) nw->w = maxw;
        if (nw->h > maxh) nw->h = maxh;
        if (nw->x < 0) nw->x = 0;
        if (nw->y < 0) nw->y = 0;
        if (nw->x + nw->w > sw)  nw->x = sw - nw->w;
        if (nw->y + deco + nw->h > sh) nw->y = sh - deco - nw->h;
        if (nw->y < deco) nw->y = deco;
    }
    win_layout(nw);

    /* append at the top of the stack */
    nw->prev = win_tail;
    nw->next = NULL;
    if (win_tail) win_tail->next = nw;
    win_tail = nw;
    if (!win_head) win_head = nw;

    win_focus(nw);
    gui_invalidate_rect(nw->x, nw->y, nw->w, nw->h + 4);
    return nw;
}

/* Bring a window to the top of the stack without touching the focus. */
void win_raise(window_t *w)
{
    if (!w || win_tail == w) return;

    if (w->prev) w->prev->next = w->next;
    if (w->next) w->next->prev = w->prev;
    if (win_head == w) win_head = w->next;
    w->prev = win_tail;
    w->next = NULL;
    if (win_tail) win_tail->next = w;
    win_tail = w;
    gui_invalidate_all();
}

void win_focus(window_t *w)
{
    if (!w) return;

    /* Note: no early return when the focus is unchanged.  A window can
     * already hold the focus and still sit below one that was opened
     * later, and clicking it has to lift it -- returning here used to
     * leave the click apparently going "through" to the window above. */
    int was_focused = (focus_win == w);

    if (focus_win && focus_win != w && (focus_win->flags & WIN_FOCUSED)) {
        window_t *old = focus_win;
        focus_win = NULL;
        old->flags &= ~WIN_FOCUSED;
        gui_invalidate_rect(old->x, old->y, old->w, TITLE_H);
        event_t e = { 0 };
        e.type = EV_UNFOCUS;
        if (old->on_event) old->on_event(old, &e);
    }
    focus_win = w;
    w->flags |= WIN_FOCUSED;

    /* raise if it is not already on top */
    if (win_tail != w) {
        win_raise(w);
    } else {
        gui_invalidate_rect(w->x, w->y, w->w, TITLE_H);
    }

    if (!was_focused) {
        event_t e = { 0 };
        e.type = EV_FOCUS;
        if (w->on_event) w->on_event(w, &e);
    }
}

window_t *win_focused(void)   { return focus_win; }
window_t *win_list_head(void) { return win_head; }
window_t *win_list_tail(void) { return win_tail; }

void gui_clip_get(int *x, int *y, int *w, int *h)
{
    if (x) *x = g_clip.x;
    if (y) *y = g_clip.y;
    if (w) *w = g_clip.w;
    if (h) *h = g_clip.h;
}

void gui_clip_set(int x, int y, int w, int h) { clip_set(x, y, w, h); }
void gui_mouse_pos(int *x, int *y) { if (x) *x = mouse_x; if (y) *y = mouse_y; }

void win_set_title(window_t *w, const char *title)
{
    if (!w || !title) return;
    strncpy(w->title, title, sizeof(w->title) - 1);
    gui_invalidate_rect(w->x, w->y, w->w, TITLE_H);
}

void win_invalidate(window_t *w)
{
    if (!w) return;
    gui_invalidate_rect(w->x, w->y, w->w, w->h);
}

void win_destroy(window_t *w)
{
    if (!w) return;
    if (w->on_destroy) w->on_destroy(w);
    if (w->prev) w->prev->next = w->next;
    if (w->next) w->next->prev = w->prev;
    if (win_head == w) win_head = w->next;
    if (win_tail == w) win_tail = w->prev;
    gui_invalidate_rect(w->x, w->y, w->w, w->h + 4);
    if (focus_win == w) {
        focus_win = NULL;
        if (win_tail) win_focus(win_tail);
    }
    if (modal_win == w) modal_win = NULL;
    kfree(w);
}

void win_show(window_t *w)
{
    if (!w) return;
    w->flags &= ~WIN_MIN;
    win_focus(w);
    gui_invalidate_rect(w->x, w->y, w->w, w->h);
}

/* ---------------------------------------------------- window hit testing */
static int title_btn_hit(window_t *w, int mx, int my, int *which)
{
    if (!(w->flags & WIN_DECOR)) return 0;
    int bx = w->x + w->w - 6 - BTN_W * 3;
    int by = w->y + (TITLE_H - BTN_H) / 2;
    for (int i = 0; i < 3; i++) {
        if (hit_rect(mx, my, bx + i * BTN_W, by, BTN_W, BTN_H)) {
            if (which) *which = i;      /* 0 minimize, 1 maximize, 2 close */
            return 1;
        }
    }
    return 0;
}

window_t *win_at(int x, int y)
{
    window_t *w = win_tail;
    while (w) {
        if ((w->flags & WIN_VISIBLE) && !(w->flags & WIN_MIN) &&
            hit_rect(x, y, w->x, w->y, w->w, w->h))
            return w;
        w = w->prev;
    }
    return NULL;
}

/* ------------------------------------------------------- window painting */
static void draw_title_button(window_t *w, int which)
{
    int bx = w->x + w->w - 6 - BTN_W * 3 + which * BTN_W;
    int by = w->y + (TITLE_H - BTN_H) / 2;
    int hover = hit_rect(mouse_x, mouse_y, bx, by, BTN_W, BTN_H);
    uint32_t bg = 0x00000000;
    if (hover) bg = (which == 2) ? 0xFFDA4453 : 0x22FFFFFF;

    if (which == 2 && hover) gfx_fill(bx, by, BTN_W, BTN_H, C_RED);
    else if (hover) gfx_fill_alpha(bx, by, BTN_W, BTN_H, bg, 60);

    uint32_t fg = (which == 2 && hover) ? C_WHITE : C_TEXT;
    int cx = bx + BTN_W / 2;
    int cy = by + BTN_H / 2;

    if (which == 0) {                            /* minimize               */
        gfx_fill(cx - 5, cy + 4, 10, 2, fg);
    } else if (which == 1) {                     /* maximize / restore     */
        gfx_rect(cx - 5, cy - 5, 11, 10, fg);
        if (!(w->flags & WIN_MAX)) gfx_fill(cx - 5, cy - 5, 11, 2, fg);
        else {
            gfx_rect(cx - 2, cy - 2, 8, 7, fg);
            gfx_fill(cx - 2, cy - 2, 8, 2, fg);
        }
    } else {                                     /* close                  */
        gfx_line(cx - 4, cy - 4, cx + 5, cy + 5, fg);
        gfx_line(cx + 4, cy - 4, cx - 5, cy + 5, fg);
    }
}

static void draw_window(window_t *w, rect_t *clip)
{
    if (!(w->flags & WIN_VISIBLE)) return;
    if (w->flags & WIN_MIN) return;

    rect_t wr = { w->x, w->y, w->w, w->h };
    rect_t isect;
    if (!rect_overlap(wr, *clip, &isect)) return;

    int focused = (w->flags & WIN_FOCUSED) != 0;

    /* Soft shadow: a stack of one pixel bands, each fainter than the
     * one above.  The old single hard band looked like a sticker; this
     * falls off the way Breeze's does.  It stays inside DRAG_PAD so the
     * dirty rectangles from a drag still cover it. */
    if (!(w->flags & WIN_NOSHADOW)) {
        for (int i = 0; i < WIN_SHADOW; i++) {
            uint8_t a = (uint8_t)(52 - i * 13);            /* 52 39 26 13 */
            gfx_fill_alpha(w->x + WIN_SHADOW, w->y + w->h + i,
                           w->w - WIN_SHADOW, 1, 0xFF000000, a);
            gfx_fill_alpha(w->x + w->w + i, w->y + WIN_SHADOW,
                           1, w->h - 1, 0xFF000000, a);
        }
        /* square off the corner where the two bands meet */
        for (int i = 0; i < WIN_SHADOW; i++) {
            uint8_t a = (uint8_t)(40 - i * 10);
            gfx_fill_alpha(w->x + w->w + i, w->y + w->h, 1, WIN_SHADOW,
                           0xFF000000, a);
        }
    }

    /* frame, rounded along the top like the title bar it carries */
    gfx_round_fill_top(w->x, w->y, w->w, w->h, WIN_RADIUS, C_BORDER);

    if (w->flags & WIN_DECOR) {
        uint32_t t1 = focused ? 0xFF3DAEE9 : 0xFF3A3F45;
        uint32_t t2 = focused ? 0xFF2A7FB8 : 0xFF2A2E32;
        gfx_round_vgrad_top(w->x + 1, w->y + 1, w->w - 2, TITLE_H - 1,
                            WIN_RADIUS - 1, t1, t2);

        /* a light seam under the title bar separates it from the body */
        gfx_fill(w->x + 1, w->y + TITLE_H - 1, w->w - 2, 1,
                 focused ? 0xFF1F6C9B : C_BORDER);

        int tw = gfx_text_width(w->title, 1);
        int tx = w->x + (w->w - tw) / 2;
        int ty = w->y + (TITLE_H - FONT_H) / 2;
        tx = tx < w->x + 8 ? w->x + 8 : tx;
        /* Drawn once.  It used to be drawn a second time one pixel to the
         * right to fake weight, but bold already selects the bold face --
         * the double pass only smeared every title. */
        gfx_text_s(tx, ty, w->title, focused ? C_WHITE : C_TEXT_DIM, 1, 1);

        for (int i = 0; i < 3; i++) draw_title_button(w, i);
    }

    /* client area */
    win_layout(w);
    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);

    rect_t crect = { w->cx, w->cy, w->cw, w->ch };
    rect_t cisect;
    if (rect_overlap(crect, *clip, &cisect)) {
        rect_t saved = g_clip;
        clip_set(cisect.x, cisect.y, cisect.w, cisect.h);
        if (w->on_draw) w->on_draw(w);
        clip_set(saved.x, saved.y, saved.w, saved.h);
    }

    /* resize grip */
    if ((w->flags & WIN_RESIZE) && !(w->flags & WIN_MAX)) {
        for (int i = 0; i < 3; i++)
            gfx_line(w->x + w->w - 4 - i * 4, w->y + w->h - 2,
                     w->x + w->w - 2, w->y + w->h - 4 - i * 4, C_BORDER_LIGHT);
    }
}

/* --------------------------------------------------------------- notify */
void gui_notify(const char *text)
{
    strncpy(notify_text, text, sizeof(notify_text) - 1);
    notify_text[sizeof(notify_text) - 1] = 0;
    notify_until = (uint32_t)uptime_ms() + 3000;
    gui_invalidate_rect(gui_screen_w() - 320, 60, 310, 40);
}

static void draw_notify(void)
{
    if (!notify_text[0]) return;
    if ((uint32_t)uptime_ms() > notify_until) {
        notify_text[0] = 0;
        gui_invalidate_rect(gui_screen_w() - 320, 60, 310, 40);
        return;
    }
    int w = gui_screen_w();
    rect_t saved = g_clip;

    if (!back_buf) {
        clip_set(w - 320, 60, 310, 40);
        gfx_fill(w - 320, 60, 310, 34, 0xE0232629);
        gfx_rect(w - 320, 60, 310, 34, C_ACCENT);
        gfx_text(w - 310, 69, notify_text, C_TEXT, 0);
        g_clip = saved;
        return;
    }

    /* The toast is an overlay, not part of the composited scene: it has
     * to be drawn into the back buffer and blitted, otherwise the next
     * flush -- which restores the desktop over this area -- would erase
     * it before it was ever visible. */
    uint32_t *real = g_fb.addr;
    g_fb.addr = back_buf;
    clip_set(w - 320, 60, 310, 40);
    gfx_fill(w - 320, 60, 310, 34, 0xE0232629);
    gfx_rect(w - 320, 60, 310, 34, C_ACCENT);
    gfx_text(w - 310, 69, notify_text, C_TEXT, 0);
    g_clip = saved;
    g_fb.addr = real;

    rect_t nr = { w - 320, 60, 310, 40 };
    if (nr.x + nr.w > (int)g_fb.width)  nr.w = (int)g_fb.width - nr.x;
    if (nr.y + nr.h > (int)g_fb.height) nr.h = (int)g_fb.height - nr.y;
    if (nr.w > 0 && nr.h > 0) blit_rect(&nr);
}

/* ---------------------------------------------------------------- flush */
/* Blit a finished rectangle from the back buffer to the hardware. */
/* Pixels actually handed to the hardware.  Before the back buffer the
 * compositor wrote the desktop wipe straight into video memory, so this
 * counted the flicker as well as the picture; now it only counts
 * finished frames. */
static uint32_t blit_pixels = 0;
static uint32_t blit_calls = 0;

uint32_t gui_blit_pixels(void) { return blit_pixels; }
uint32_t gui_blit_calls(void)  { return blit_calls; }
void gui_blit_reset(void)      { blit_pixels = 0; blit_calls = 0; }

static void blit_rect(const rect_t *d)
{
    blit_pixels += (uint32_t)(d->w * d->h);
    blit_calls++;
    uint32_t stride = g_fb.pitch / 4;
    for (int yy = d->y; yy < d->y + d->h; yy++)
        memcpy(g_fb.addr + (uint32_t)yy * stride + (uint32_t)d->x,
               back_buf    + (uint32_t)yy * stride + (uint32_t)d->x,
               (size_t)d->w * 4);
}

/* Composite one rectangle into the back buffer.  'to_screen' then copies
 * it to the framebuffer, so the hardware never sees a half-drawn frame. */
static void composite_rect(const rect_t *d)
{
    uint32_t *real = g_fb.addr;
    rect_t saved = g_clip;

    g_fb.addr = back_buf;
    clip_set(d->x, d->y, d->w, d->h);

    /* 1. restore the desktop image (walls, icons) */
    if (desktop_buf) {
        uint32_t stride = g_fb.pitch / 4;
        for (int yy = d->y; yy < d->y + d->h; yy++)
            memcpy(back_buf + (uint32_t)yy * stride + (uint32_t)d->x,
                   desktop_buf + (uint32_t)yy * stride + (uint32_t)d->x,
                   (size_t)d->w * 4);
    } else {
        gfx_fill(d->x, d->y, d->w, d->h, C_DESKTOP);
    }

    /* 2. windows, bottom to top */
    for (window_t *w = win_head; w; w = w->next)
        draw_window(w, (rect_t *)d);

    /* 3. desktop shell (panel, menus, clock) */
    wm_draw_overlay(d->x, d->y, d->w, d->h);

    /* 4. pointer trail, then the cursor on top of it */
    draw_trail();
    draw_cursor(mouse_x, mouse_y);

    g_clip = saved;
    g_fb.addr = real;
}

void gui_flush(void)
{
    if (!g_fb.present || dirty_count == 0) { dirty_count = 0; return; }

    hover_painting = 1;
    hover_now.w = 0;

    for (int i = 0; i < dirty_count; i++) {
        rect_t *d = &dirty[i];
        if (d->x < 0) { d->w += d->x; d->x = 0; }
        if (d->y < 0) { d->h += d->y; d->y = 0; }
        if (d->x + d->w > (int)g_fb.width)  d->w = (int)g_fb.width - d->x;
        if (d->y + d->h > (int)g_fb.height) d->h = (int)g_fb.height - d->y;
        if (d->w <= 0 || d->h <= 0) continue;

        if (back_buf) {
            composite_rect(d);
            blit_rect(d);
        } else {
            /* no back buffer: composite directly (old behaviour) */
            rect_t saved = g_clip;
            clip_set(d->x, d->y, d->w, d->h);
            if (desktop_buf) {
                uint32_t stride = g_fb.pitch / 4;
                for (int yy = d->y; yy < d->y + d->h; yy++)
                    memcpy(g_fb.addr + (uint32_t)yy * stride + d->x,
                           desktop_buf + (uint32_t)yy * stride + d->x,
                           (size_t)d->w * 4);
            } else {
                gfx_fill(d->x, d->y, d->w, d->h, C_DESKTOP);
            }
            for (window_t *w = win_head; w; w = w->next)
                draw_window(w, d);
            wm_draw_overlay(d->x, d->y, d->w, d->h);
            draw_trail();
            draw_cursor(mouse_x, mouse_y);
            g_clip = saved;
        }
    }

    hover_painting = 0;
    if (hover_now.w > 0) hover_prev = hover_now;   /* for the next move */

    dirty_count = 0;
    draw_notify();
}

/* ----------------------------------------------------------- app registry */
void app_register(const app_entry_t *entry)
{
    if (app_count >= MAX_APPS) return;
    apps[app_count++] = *entry;
}

/* Removing an entry is what makes uninstalling a .napp package possible:
 * the Kickoff menu and the desktop are rebuilt from this list every time
 * they draw, so dropping the entry takes the launcher away as well. */
int app_unregister(const char *name)
{
    if (!name) return 0;
    for (int i = 0; i < app_count; i++) {
        /* Try the display name first, then the short exec name.  The
         * displayed names are localised, so callers passing a stable
         * identifier would otherwise find nothing. */
        if (!apps[i].name || strcmp(apps[i].name, name)) {
            if (!apps[i].exec || strcasecmp(apps[i].exec, name)) continue;
        }
        for (int k = i; k + 1 < app_count; k++) apps[k] = apps[k + 1];
        app_count--;
        return 1;
    }
    return 0;
}

const app_entry_t *app_list(int *count)
{
    if (count) *count = app_count;
    return apps;
}

/* Index of a registered application by display name or exec name, or
 * -1.  Lets the shell tell "no such command" from "this is an installed
 * application" without having to reach into the registry array. */
int app_find(const char *name)
{
    if (!name || !*name) return -1;
    for (int i = 0; i < app_count; i++) {
        if (!strcasecmp(apps[i].name, name) ||
            (apps[i].exec && !strcasecmp(apps[i].exec, name)))
            return i;
    }
    return -1;
}

void app_launch_named(const char *name)
{
    int i = app_find(name);
    if (i >= 0 && apps[i].launch) apps[i].launch();
}

/* ------------------------------------------------------------ dialogs */
typedef struct {
    char  buttons[3][24];
    int   nbuttons;
    int   result;
    char  label[64];
    char *buffer;
    int   bufsize;
    int   cursor;
} dialog_data_t;

static void dialog_draw(window_t *w)
{
    dialog_data_t *d = w->data;
    int y = w->cy + 12;
    gfx_text(w->cx + 14, y, d->label, C_TEXT, 0);
    gfx_text_s(w->cx + 14, y + 26, d->label + 64, C_TEXT_DIM, 0, 1);

    if (d->buffer) {
        int by = w->cy + w->ch - 46;
        gui_field(w->cx + 14, by, w->cw - 28, 26, d->buffer, d->cursor, 1);
    }

    int bw = 92, bh = 26;
    int total = d->nbuttons * (bw + 8) - 8;
    int bx = w->cx + w->cw - total - 12;
    int byy = w->cy + w->ch - 34;
    if (!d->buffer) byy = w->cy + w->ch - 40;
    for (int i = 0; i < d->nbuttons; i++) {
        int state = hit_rect(mouse_x, mouse_y, bx + i * (bw + 8), byy, bw, bh) ? BTN_HOVER : BTN_NORMAL;
        if (i == 0) gui_button_accent(bx + i * (bw + 8), byy, bw, bh, d->buttons[i], state);
        else        gui_button(bx + i * (bw + 8), byy, bw, bh, d->buttons[i], state);
    }
}

static void dialog_event(window_t *w, event_t *e)
{
    dialog_data_t *d = w->data;
    int bw = 92, bh = 26;
    int total = d->nbuttons * (bw + 8) - 8;
    int bx = w->cx + w->cw - total - 12;
    int byy = w->cy + w->ch - 34;
    if (!d->buffer) byy = w->cy + w->ch - 40;

    if (e->type == EV_KEY) {
        if (d->buffer) {
            int len = (int)strlen(d->buffer);
            if (e->key == KEY_BACKSPACE && d->cursor > 0) {
                memmove(d->buffer + d->cursor - 1, d->buffer + d->cursor, (size_t)(len - d->cursor + 1));
                d->cursor--;
                win_invalidate(w);
            } else if (e->key == KEY_LEFT && d->cursor > 0) {
                d->cursor--;
                win_invalidate(w);
            } else if (e->key == KEY_RIGHT && d->cursor < len) {
                d->cursor++;
                win_invalidate(w);
            } else if (e->key == KEY_ENTER) {
                d->result = 0;
            } else if (e->key >= 32 && e->key < 127 && len < d->bufsize - 1) {
                memmove(d->buffer + d->cursor + 1, d->buffer + d->cursor, (size_t)(len - d->cursor + 1));
                d->buffer[d->cursor] = (char)e->key;
                d->cursor++;
                win_invalidate(w);
            }
            if (d->result >= 0) { win_destroy(w); return; }
        }
        if (e->key == KEY_ENTER) { d->result = 0; win_destroy(w); return; }
        if (e->key == KEY_ESC)   { d->result = d->nbuttons - 1; win_destroy(w); return; }
        return;
    }

    if (e->type == EV_MOUSE_DOWN) {
        for (int i = 0; i < d->nbuttons; i++) {
            if (hit_rect(e->mx, e->my, bx + i * (bw + 8), byy, bw, bh)) {
                d->result = i;
                win_destroy(w);
                return;
            }
        }
    }
}

static int run_modal(window_t *w)
{
    modal_win = w;
    dialog_data_t *d = w->data;
    while (d->result < 0 && modal_win) gui_pump_once();
    int r = d->result < 0 ? d->nbuttons - 1 : d->result;
    if (modal_win == w) win_destroy(w);
    modal_win = NULL;
    return r;
}

/* Buttons are named in English at hundreds of call sites.  Translating
 * them here, in the one place they turn into pixels, keeps every dialog
 * consistent without touching a single caller. */
static const char *tr_button(const char *word)
{
    static const struct { const char *from, *to; } map[] = {
        { "OK",       "确定" },   { "Cancel",   "取消" },
        { "Yes",      "是" },     { "No",       "否" },
        { "Delete",   "删除" },   { "Close",    "关闭" },
        { "Save",     "保存" },   { "Save As",  "另存为" },
        { "Open",     "打开" },   { "Reload",   "重新加载" },
        { "Retry",    "重试" },   { "Shutdown", "关机" },
        { "Reboot",   "重启" },   { "Logout",   "注销" },
        { "Clear",    "清空" },   { "Apply",    "应用" },
        { "Quit",     "退出" },   { "Refresh",  "刷新" },
        { "Connect",  "连接" },   { "Rename",   "重命名" },
    };
    for (uint32_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcmp(word, map[i].from)) return map[i].to;
    return word;
}

int gui_message(const char *title, const char *text, const char *buttons)
{
    if (!g_fb.present) return -1;
    char bcopy[80];
    strncpy(bcopy, buttons ? buttons : "OK", sizeof(bcopy) - 1);
    bcopy[sizeof(bcopy) - 1] = 0;

    dialog_data_t *d = kcalloc(1, sizeof(dialog_data_t));
    if (!d) return -1;
    d->result = -1;
    d->nbuttons = 0;
    char *p = bcopy;
    while (*p && d->nbuttons < 3) {
        char *bar = strchr(p, '|');
        int n = bar ? (int)(bar - p) : (int)strlen(p);
        if (n > 23) n = 23;
        memcpy(d->buttons[d->nbuttons], p, (size_t)n);
        d->buttons[d->nbuttons][n] = 0;
        d->nbuttons++;
        if (!bar) break;
        p = bar + 1;
    }
    if (d->nbuttons == 0) { strcpy(d->buttons[0], "OK"); d->nbuttons = 1; }
    for (int i = 0; i < d->nbuttons; i++) {
        const char *t = tr_button(d->buttons[i]);
        strncpy(d->buttons[i], t, 23);
        d->buttons[i][23] = 0;
    }

    strncpy(d->label, text ? text : "", 63);
    d->label[63] = 0;

    int w = 420, h = 150;
    window_t *win = win_create(title ? title : "NovaOS",
                               (gui_screen_w() - w) / 2, (gui_screen_h() - h) / 2,
                               w, h, WIN_DECOR);
    if (!win) { kfree(d); return -1; }
    win->data = d;
    win->on_draw = dialog_draw;
    win->on_event = dialog_event;
    win->on_destroy = NULL;
    win->flags &= ~WIN_RESIZE;
    return run_modal(win);
}

int gui_prompt(const char *title, const char *label, char *buf, int max)
{
    if (!g_fb.present) return 0;
    dialog_data_t *d = kcalloc(1, sizeof(dialog_data_t));
    if (!d) return 0;
    d->result = -1;
    d->nbuttons = 2;
    strcpy(d->buttons[0], tr_button("OK"));
    strcpy(d->buttons[1], tr_button("Cancel"));
    strncpy(d->label, label ? label : "", 63);
    d->buffer = buf;
    d->bufsize = max;
    d->cursor = (int)strlen(buf);

    int w = 420, h = 170;
    window_t *win = win_create(title, (gui_screen_w() - w) / 2, (gui_screen_h() - h) / 2,
                               w, h, WIN_DECOR);
    if (!win) { kfree(d); return 0; }
    win->data = d;
    win->on_draw = dialog_draw;
    win->on_event = dialog_event;
    win->flags &= ~WIN_RESIZE;
    int r = run_modal(win);
    return r == 0;
}

/* ------------------------------------------------------------ main loop */
int gui_screen_w(void) { return g_fb.present ? (int)g_fb.width : CON_W * FONT_W; }
int gui_screen_h(void) { return g_fb.present ? (int)g_fb.height : CON_H * FONT_H; }

/* ------------------------------------------------------- input debug */
static int g_input_debug = 0;

#define DBG_X 6
#define DBG_Y 6
#define DBG_W 268
#define DBG_H 108

static void draw_input_debug(void)
{
    uint32_t via_irq = 0, via_poll = 0;
    uint8_t  last_sc = 0;
    input_counters(&via_irq, &via_poll, &last_sc);
    mouse_state_t m = mouse_get();
    char buf[72];

    gfx_fill(DBG_X, DBG_Y, DBG_W, DBG_H, 0xCC000000u);
    gfx_rect(DBG_X, DBG_Y, DBG_W, DBG_H, C_ACCENT);

    int y = DBG_Y + 5;
    gfx_text(DBG_X + 7, y, "INPUT DEBUG - F2 to hide", C_ACCENT, 1);
    y += 15;

    snprintf(buf, sizeof buf, "irq timer=%u kbd=%u mouse=%u",
             irq_counts[0], irq_counts[1], irq_counts[12]);
    gfx_text(DBG_X + 7, y, buf,
             irq_counts[1] || irq_counts[12] ? C_GREEN : C_RED, 0);
    y += 14;

    snprintf(buf, sizeof buf, "bytes via-irq=%u via-poll=%u", via_irq, via_poll);
    gfx_text(DBG_X + 7, y, buf, via_irq ? C_GREEN : C_WHITE, 0);
    y += 14;

    snprintf(buf, sizeof buf, "mouse x=%d y=%d b=%d wheel=%d",
             m.x, m.y, m.buttons, m.wheel);
    gfx_text(DBG_X + 7, y, buf, C_WHITE, 0);
    y += 14;

    snprintf(buf, sizeof buf, "mouse ok=%d  last sc=0x%02X",
             mouse_available(), (unsigned)last_sc);
    gfx_text(DBG_X + 7, y, buf, C_WHITE, 0);
    y += 14;

    snprintf(buf, sizeof buf, "PIC mask m=0x%02X s=0x%02X", inb(0x21), inb(0xA1));
    gfx_text(DBG_X + 7, y, buf,
             ((inb(0x21) & 0x04) == 0) ? C_GREEN : C_RED, 0);
    y += 14;

    snprintf(buf, sizeof buf, "8042 st=0x%02X cmd=0x%02X", inb(0x64),
             (unsigned)kbd_ctrl_command_byte());
    gfx_text(DBG_X + 7, y, buf, C_WHITE, 0);
}

static void dispatch_key(int key, int mods)
{
    if (key == KEY_F2) { g_input_debug = !g_input_debug; gui_invalidate_all(); return; }
    if (key == KEY_F3) { input_dump(); return; }
    if (wm_handle_key(key, mods)) return;
    window_t *w = modal_win ? modal_win : focus_win;
    if (!w) return;
    event_t e = { 0 };
    e.type = EV_KEY;
    e.key = key;
    e.mods = mods;
    e.mx = mouse_x; e.my = mouse_y;
    e.lx = mouse_x - w->cx; e.ly = mouse_y - w->cy;
    if (w->on_event) w->on_event(w, &e);
}

static void mouse_down(int button)
{
    /* the desktop shell gets clicks first (panel, menu) */
    if (wm_handle_mouse_down(mouse_x, mouse_y, button)) return;

    window_t *w = modal_win ? modal_win : win_at(mouse_x, mouse_y);
    if (!w) return;
    if (!modal_win) win_focus(w);

    int which = 0;
    if (title_btn_hit(w, mouse_x, mouse_y, &which)) {
        if (which == 0) {
            w->flags |= WIN_MIN;
            gui_invalidate_all();
            return;
        } else if (which == 1) {
            if (w->flags & WIN_MAX) {
                w->flags &= ~WIN_MAX;
                w->x = w->restore_x; w->y = w->restore_y;
                w->w = w->restore_w; w->h = w->restore_h;
            } else {
                w->restore_x = w->x; w->restore_y = w->y;
                w->restore_w = w->w; w->restore_h = w->h;
                w->flags |= WIN_MAX;
                w->x = 0; w->y = 0;
                w->w = gui_screen_w();
                w->h = gui_screen_h() - wm_panel_height();
            }
            win_layout(w);
            gui_invalidate_all();
            return;
        } else {
            event_t e = { 0 };
            e.type = EV_CLOSE;
            if (w->on_event) w->on_event(w, &e);
            win_destroy(w);
            return;
        }
    }

    if ((w->flags & WIN_DECOR) && hit_rect(mouse_x, mouse_y, w->x, w->y, w->w, TITLE_H)) {
        drag_mode = 1;
        drag_off_x = mouse_x - w->x;
        drag_off_y = mouse_y - w->y;
        return;
    }

    if ((w->flags & WIN_RESIZE) && !(w->flags & WIN_MAX) &&
        hit_rect(mouse_x, mouse_y, w->x + w->w - RESIZE_GRIP, w->y + w->h - RESIZE_GRIP,
                 RESIZE_GRIP, RESIZE_GRIP)) {
        drag_mode = 2;
        drag_off_x = mouse_x - (w->x + w->w);
        drag_off_y = mouse_y - (w->y + w->h);
        return;
    }

    event_t e = { 0 };
    e.type = EV_MOUSE_DOWN;
    e.button = button;
    e.mx = mouse_x; e.my = mouse_y;
    e.lx = mouse_x - w->cx; e.ly = mouse_y - w->cy;
    if (w->on_event) w->on_event(w, &e);
}

static void mouse_up(int button)
{
    drag_mode = 0;
    if (wm_handle_mouse_up(mouse_x, mouse_y, button)) return;
    window_t *w = modal_win ? modal_win : win_at(mouse_x, mouse_y);
    if (!w) return;
    event_t e = { 0 };
    e.type = EV_MOUSE_UP;
    e.button = button;
    e.mx = mouse_x; e.my = mouse_y;
    e.lx = mouse_x - w->cx; e.ly = mouse_y - w->cy;
    if (w->on_event) w->on_event(w, &e);
}

static void mouse_move(void)
{
    /* Drop the highlight painted under the old pointer position: it is
     * usually far wider than the cursor itself. */
    if (hover_prev.w > 0)
        gui_invalidate_rect(hover_prev.x, hover_prev.y,
                            hover_prev.w, hover_prev.h);

    /* Erase the cursor where it was and draw it where it goes. */
    cursor_invalidate();
    trail_push(mouse_x, mouse_y);

    if (drag_mode == 1 && (focus_win || win_tail)) {
        window_t *w = focus_win ? focus_win : win_tail;
        int nx = mouse_x - drag_off_x;
        int ny = mouse_y - drag_off_y;
        if (ny < 0) ny = 0;

        /* Only the area the window left and the area it now covers need
         * repainting.  A full screen invalidate on every mouse packet was
         * the second half of the drag flicker: it forced the compositor
         * to wipe and redraw the entire desktop a hundred times a
         * second.  The margin covers window shadows that extend past the
         * frame. */
        int oldx = w->x, oldy = w->y, oldw = w->w, oldh = w->h;

        w->x = nx;
        w->y = ny;
        win_layout(w);

        gui_invalidate_rect(oldx - DRAG_PAD, oldy - DRAG_PAD,
                            oldw + DRAG_PAD * 2, oldh + DRAG_PAD * 2);
        gui_invalidate_rect(w->x - DRAG_PAD, w->y - DRAG_PAD,
                            w->w + DRAG_PAD * 2, w->h + DRAG_PAD * 2);

        cur_painted_x = mouse_x;
        cur_painted_y = mouse_y;
        return;
    }
    if (drag_mode == 2 && focus_win) {
        window_t *w = focus_win;
        int nw = mouse_x - w->x - drag_off_x;
        int nh = mouse_y - w->y - drag_off_y;
        if (nw < w->min_w) nw = w->min_w;
        if (nh < w->min_h) nh = w->min_h;
        if (nw > gui_screen_w() - w->x) nw = gui_screen_w() - w->x;
        if (nh > gui_screen_h() - w->y) nh = gui_screen_h() - w->y;

        int oldw = w->w, oldh = w->h;
        w->w = nw; w->h = nh;
        win_layout(w);

        /* Growing needs the new area marked; shrinking needs the strip
         * that was just exposed.  Taking the union of old and new is
         * simpler and still far smaller than the whole screen. */
        int uw = (nw > oldw ? nw : oldw) + DRAG_PAD * 2;
        int uh = (nh > oldh ? nh : oldh) + DRAG_PAD * 2;
        gui_invalidate_rect(w->x - DRAG_PAD, w->y - DRAG_PAD, uw, uh);

        cur_painted_x = mouse_x;
        cur_painted_y = mouse_y;
        return;
    }

    wm_handle_mouse_move(mouse_x, mouse_y);

    window_t *w = modal_win ? modal_win : win_at(mouse_x, mouse_y);
    if (w) {
        event_t e = { 0 };
        e.type = EV_MOUSE_MOVE;
        e.mx = mouse_x; e.my = mouse_y;
        e.lx = mouse_x - w->cx; e.ly = mouse_y - w->cy;
        if (w->on_event) w->on_event(w, &e);
    }
}

int gui_pump_once(void)
{
    /* Retire trail samples whose TTL has run out before anything is
     * drawn, so the invalidation they issue is picked up by the very
     * same flush below. */
    trail_expire();

    /* Poll the 8042 as well as using IRQs.  If the interrupt path is
     * broken for any reason the desktop would otherwise be completely
     * dead, and there is no way to tell from the outside why. */
    input_poll();

    /* Service the TTL serial console: it runs alongside the desktop so
     * the system stays usable over a plain UART with no screen. */
    ttl_poll();

    /* keyboard */
    int key;
    while ((key = kbd_getkey()) >= 0)
        dispatch_key(key, kbd_mods());

    /* mouse */
    if (mouse_available()) {
        mouse_state_t m = mouse_get();
        if (m.x >= (int)g_fb.width)  m.x = (int)g_fb.width - 1;
        if (m.y >= (int)g_fb.height) m.y = (int)g_fb.height - 1;
        if (m.x < 0) m.x = 0;
        if (m.y < 0) m.y = 0;
        /* A real mouse takes control back the moment it moves; until
         * then the position the console asked for is kept. */
        if (mouse_override && (m.x != last_ps2_x || m.y != last_ps2_y))
            mouse_override = 0;
        last_ps2_x = m.x;
        last_ps2_y = m.y;

        if (!mouse_override) {
            int moved = (m.x != mouse_x) || (m.y != mouse_y);
            mouse_x = m.x;
            mouse_y = m.y;
            if (moved) mouse_move();
        }

        int b = m.buttons;
        uint32_t now = (uint32_t)uptime_ms();
        for (int i = 0; i < 3; i++) {
            int bit = 1 << i;
            if ((b & bit) && !(mouse_buttons & bit)) {
                if (i == 0) {
                    if (now - last_click_ms < 450 &&
                        absi(mouse_x - last_click_x) < 5 && absi(mouse_y - last_click_y) < 5) {
                        /* double click: forward as a plain click, apps use
                         * their own timing for double clicks */
                        last_click_ms = 0;
                    } else {
                        last_click_ms = now;
                        last_click_x = mouse_x;
                        last_click_y = mouse_y;
                    }
                }
                mouse_down(i + 1);
            } else if (!(b & bit) && (mouse_buttons & bit)) {
                mouse_up(i + 1);
            }
        }
        mouse_buttons = b;

        /* wheel */
        int dw = m.wheel - last_wheel;
        if (dw) {
            last_wheel = m.wheel;
            window_t *w = modal_win ? modal_win : win_at(mouse_x, mouse_y);
            if (w) {
                event_t e = { 0 };
                e.type = EV_MOUSE_WHEEL;
                e.wheel = dw;
                e.mx = mouse_x; e.my = mouse_y;
                e.lx = mouse_x - w->cx; e.ly = mouse_y - w->cy;
                if (w->on_event) w->on_event(w, &e);
            }
        }
    }

    net_poll();

    /* One-shot report three seconds in: by then the desktop is up and the
     * counters say whether input arrived by interrupt or only by polling. */
    {
        static int reported = 0;
        if (!reported && uptime_ms() > 3000) {
            reported = 1;
            input_dump();
            /* only noisy when something unexpected reached the keyboard */
            {
                uint32_t vi = 0, vp = 0;
                uint8_t sc = 0;
                input_counters(&vi, &vp, &sc);
                if (sc) input_trace_dump();
            }
        }
    }

    if (g_input_debug) gui_invalidate_rect(DBG_X, DBG_Y, DBG_W, DBG_H);
    if (dirty_count) gui_flush();
    if (g_input_debug) draw_input_debug();

    /* idle: wait for the next interrupt (timer, keyboard, mouse) */
    cpu_halt();
    return 1;
}

void gui_run(void)
{
    running = 1;
    cur_painted_x = mouse_x;
    cur_painted_y = mouse_y;
    gui_invalidate_all();
    while (running) gui_pump_once();
}

void gui_quit(void) { running = 0; }

void gui_init(void)
{
    mouse_x = gui_screen_w() / 2;
    mouse_y = gui_screen_h() / 2;
    wm_init();
    desktop_init();
    if (desktop_buf) wm_paint_desktop(desktop_buf);
}

/* =====================================================================
 *  Pointer debug hooks
 *
 *  QEMU delivers neither monitor mouse_move nor VNC pointer events to
 *  this guest, so there is no way to drive the pointer from outside.
 *  These are reachable from the TTL serial console and let the hover
 *  repaint path be exercised -- and let a bare metal user check the
 *  pointer without a working mouse.
 * ===================================================================== */
void gui_debug_set_mouse(int x, int y)
{
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > (int)gui_screen_w() - 1) x = (int)gui_screen_w() - 1;
    if (y > (int)gui_screen_h() - 1) y = (int)gui_screen_h() - 1;

    mouse_x = x;
    mouse_y = y;
    mouse_override = 1;      /* do not let the PS/2 state overwrite this */
    mouse_move();
    gui_flush();
}

void gui_debug_click(int button, int x, int y)
{
    gui_debug_set_mouse(x, y);
    mouse_down(button);
    mouse_up(button);
    gui_flush();
}

/* Separate press/release so a drag can be driven from the TTL console.
 * A click is down+up in one go, which cannot express holding a window
 * title bar and moving it. */
void gui_debug_press(int button, int x, int y)
{
    gui_debug_set_mouse(x, y);
    mouse_down(button);
    gui_flush();
}

void gui_debug_release(int button, int x, int y)
{
    gui_debug_set_mouse(x, y);
    mouse_up(button);
    gui_flush();
}

/* diagnostic: how many dirty rectangles are pending */
int gui_dirty_count(void) { return dirty_count; }
