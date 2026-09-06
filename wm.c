/* =====================================================================
 *  NovaOS -- desktop shell: panel, Kickoff menu, desktop icons, tray
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "net.h"
#include "fs.h"

#define ICON_CELL_W 96
#define ICON_CELL_H 92
#define ICON_SIZE   48
#define ICON_MARGIN 16
#define TRAY_W      190
#define MENU_W      268

typedef struct {
    char     label[40];
    int      icon;
    uint32_t color;
    void   (*launch)(void);
} desk_icon_t;

static desk_icon_t desk_icons[24];
static int         desk_icon_count = 0;
static int         desk_sel = -1;
static uint32_t    desk_last_click_ms = 0;
static int         desk_last_click_idx = -1;

static int menu_open = 0;          /* 1 = kickoff, 2 = context            */
static int menu_x = 0, menu_y = 0, menu_w = 0, menu_h = 0;
static int menu_hover = -1;
static int kickoff_hover = 0;
static int tray_hover = -1;

static int task_hover = -1;
static int task_drag = -1;

static char clock_str[16];
static char date_str[32];

extern void net_poll(void);

/* ------------------------------------------------------------- helpers */
static int desktop_area_h(void) { return gui_screen_h() - PANEL_H; }

static void swap_to_buffer(uint32_t *buf, uint32_t *save_addr, uint32_t *save_pitch)
{
    *save_addr = (uint32_t)g_fb.addr;
    *save_pitch = g_fb.pitch;
    g_fb.addr = buf;
}

static void swap_back(uint32_t addr, uint32_t pitch)
{
    g_fb.addr = (uint32_t *)addr;
    g_fb.pitch = pitch;
}

/* =====================================================================
 *  Flat icon set
 *
 *  Icons are drawn in a 100x100 design space and scaled to whatever size
 *  the caller asks for, so a single set of numbers serves the 48 px
 *  desktop icons and the 26 px menu icons alike.
 *
 *  One rule governs the set: a single accent colour per icon, white at
 *  reduced alpha for secondary detail, and a darkened accent for
 *  recesses.  No gradients, no outlines -- flat and geometric, which is
 *  what the crude hard edged boxes it replaces were not.
 * ==================================================================== */
#define ICX(v)  (x + ((v) * s) / 100)
#define ICY(v)  (y + ((v) * s) / 100)
#define ICD(v)  (((v) * s) / 100)

/* Integer square root.  The kernel is freestanding so there is no libm,
 * and the circles here only need a pixel of accuracy. */
static int ic_sqrt(int v)
{
    if (v <= 1) return v;
    int r = v;
    for (int i = 0; i < 20; i++) {
        int nr = (r + v / r) / 2;
        if (nr >= r) break;
        r = nr;
    }
    return r;
}

static uint32_t ic_mix(uint32_t a, uint32_t b, int t)
{
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    return RGB((ar * (255 - t) + br * t) / 255,
               (ag * (255 - t) + bg * t) / 255,
               (ab * (255 - t) + bb * t) / 255);
}

/* Shorthand used throughout: recesses are a much darker accent, detail
 * is white at partial alpha. */
#define DARK(c_)   ic_mix((c_), C_BLACK, 165)
#define LITE(c_)   ic_mix((c_), C_WHITE, 45)

static void ic_bar(int x0, int y0, int w, int h, uint32_t color, int alpha)
{
    if (w <= 0 || h <= 0) return;
    if (alpha >= 255) gfx_fill(x0, y0, w, h, color);
    else              gfx_fill_alpha(x0, y0, w, h, color, (uint8_t)alpha);
}

/* Solid disc by scanline: smoother and far cheaper than stepping a span
 * one pixel at a time. */
static void ic_disc(int cx, int cy, int r, uint32_t color, int alpha)
{
    for (int dy = -r; dy <= r; dy++) {
        int d2 = r * r - dy * dy;
        if (d2 < 0) continue;
        int half = ic_sqrt(d2);
        ic_bar(cx - half, cy + dy, half * 2 + 1, 1, color, alpha);
    }
}

/* Annulus by scanline.  Used for the settings gear hub and the help
 * mark, both of which need a hole that cannot be faked with a flat
 * background colour because icons sit on the wallpaper as well. */
static void ic_ring(int cx, int cy, int ro, int ri, uint32_t color, int alpha)
{
    for (int dy = -ro; dy <= ro; dy++) {
        int d2o = ro * ro - dy * dy;
        if (d2o < 0) continue;
        int ho = ic_sqrt(d2o);
        int d2i = ri * ri - dy * dy;
        int yy = cy + dy;
        if (d2i > 0) {
            int hi = ic_sqrt(d2i);
            if (hi >= ho) continue;
            ic_bar(cx - ho, yy, ho - hi, 1, color, alpha);
            ic_bar(cx + hi, yy, ho - hi, 1, color, alpha);
        } else {
            ic_bar(cx - ho, yy, ho * 2 + 1, 1, color, alpha);
        }
    }
}

/* Upper half of an annulus: the hook of a question mark. */
static void ic_ring_upper(int cx, int cy, int ro, int ri, uint32_t color, int alpha)
{
    for (int dy = -ro; dy <= 0; dy++) {
        int d2o = ro * ro - dy * dy;
        if (d2o < 0) continue;
        int ho = ic_sqrt(d2o);
        int d2i = ri * ri - dy * dy;
        int yy = cy + dy;
        if (d2i > 0) {
            int hi = ic_sqrt(d2i);
            if (hi >= ho) continue;
            ic_bar(cx - ho, yy, ho - hi, 1, color, alpha);
            ic_bar(cx + hi, yy, ho - hi, 1, color, alpha);
        } else {
            ic_bar(cx - ho, yy, ho * 2 + 1, 1, color, alpha);
        }
    }
}

/* Vertical ellipse outline: the meridian of a globe. */
static void ic_ellipse(int cx, int cy, int rx, int ry, int th,
                       uint32_t color, int alpha)
{
    for (int dy = -ry; dy <= ry; dy++) {
        int t = ((ry * ry - dy * dy) * 10000) / (ry * ry);
        if (t < 0) continue;
        int half = (rx * ic_sqrt(t)) / 100;
        ic_bar(cx - half, cy + dy, th, 1, color, alpha);
        if (half > 0) ic_bar(cx + half - th, cy + dy, th, 1, color, alpha);
    }
}

/* Horizontal chord of a circle at height dy: latitude lines. */
static void ic_chord(int cx, int cy, int r, int dy, int th,
                     uint32_t color, int alpha)
{
    int d2 = r * r - dy * dy;
    if (d2 <= 0) return;
    int half = ic_sqrt(d2);
    ic_bar(cx - half, cy + dy - th / 2, half * 2 + 1, th, color, alpha);
}

/* Any filled triangle, by scanline. */
static void ic_tri(int ax, int ay, int bx, int by, int cx2, int cy2,
                   uint32_t color, int alpha)
{
    int ymin = ay, ymax = ay;
    if (by < ymin) ymin = by;
    if (by > ymax) ymax = by;
    if (cy2 < ymin) ymin = cy2;
    if (cy2 > ymax) ymax = cy2;
    if (ymin == ymax) return;

    for (int yy = ymin; yy <= ymax; yy++) {
        int lo = 0, hi = 0, got = 0;
        struct { int xa, ya, xb, yb; } e[3] = {
            { ax, ay, bx, by }, { bx, by, cx2, cy2 }, { cx2, cy2, ax, ay }
        };
        for (int i = 0; i < 3; i++) {
            int ya = e[i].ya, yb = e[i].yb;
            if (ya == yb) continue;
            int yl = ya < yb ? ya : yb, yh = ya > yb ? ya : yb;
            if (yy < yl || yy > yh) continue;
            int vx = e[i].xa + (e[i].xb - e[i].xa) * (yy - ya) / (yb - ya);
            if (!got) { lo = hi = vx; got = 1; }
            else {
                if (vx < lo) lo = vx;
                if (vx > hi) hi = vx;
            }
        }
        if (got && hi >= lo) ic_bar(lo, yy, hi - lo + 1, 1, color, alpha);
    }
}

/* Trapezoid, rows interpolated between two widths: the waste bin body. */
static void ic_trapezoid(int cx, int y0, int y1, int w0, int w1,
                         uint32_t color, int alpha)
{
    if (y1 <= y0) return;
    for (int dy = y0; dy <= y1; dy++) {
        int w = w0 + (w1 - w0) * (dy - y0) / (y1 - y0);
        ic_bar(cx - w / 2, dy, w, 1, color, alpha);
    }
}

/* --------------------------------------------------------------- terminal */
static void icon_terminal(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(8), ICY(14), ICD(84), ICD(74), ICD(11), C_WINDOW_ALT);
    gfx_round_fill_top(ICX(8), ICY(14), ICD(84), ICD(18), ICD(11), c);
    ic_tri(ICX(20), ICY(46), ICX(20), ICY(66), ICX(33), ICY(56), C_WHITE, 190);
    ic_bar(ICX(40), ICY(53), ICD(38), ICD(12), c, 255);
}

/* ----------------------------------------------------------------- folder */
static void icon_folder(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(12), ICY(22), ICD(38), ICD(20), ICD(6), DARK(c));
    gfx_round_fill(ICX(8),  ICY(34), ICD(84), ICD(50), ICD(8), c);
    gfx_round_fill(ICX(16), ICY(46), ICD(68), ICD(30), ICD(5), LITE(c));
}

/* ------------------------------------------------------------------- home */
static void icon_home(int x, int y, int s, uint32_t c)
{
    ic_tri(ICX(50), ICY(8),  ICX(4),  ICY(50), ICX(96), ICY(50), c, 255);
    gfx_round_fill(ICX(18), ICY(46), ICD(64), ICD(44), ICD(5), c);
    gfx_round_fill_alpha_top(ICX(40), ICY(62), ICD(20), ICD(28), ICD(8),
                              C_WHITE, 205);
}

/* ---------------------------------------------------------------- browser */
static void icon_browser(int x, int y, int s, uint32_t c)
{
    int cx = ICX(50), cy = ICY(50), r = ICD(42);
    ic_disc(cx, cy, r, c, 255);
    ic_ellipse(cx, cy, ICD(17), r, ICD(4), C_WHITE, 165);
    ic_bar(cx - ICD(2), cy - r, ICD(4), r * 2 + 1, C_WHITE, 165);
    ic_chord(cx, cy, r, -ICD(20), ICD(3), C_WHITE, 165);
    ic_chord(cx, cy, r,  ICD(20), ICD(3), C_WHITE, 165);
}

/* ----------------------------------------------------------------- editor */
static void icon_editor(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(18), ICY(8), ICD(64), ICD(84), ICD(7), 0xFFF4F5F6);
    gfx_round_fill_top(ICX(18), ICY(8), ICD(64), ICD(17), ICD(7), c);
    for (int i = 0; i < 4; i++)
        ic_bar(ICX(26), ICY(36) + ICD(i * 13),
               ICD(48) - (i == 3 ? ICD(16) : 0), ICD(5), C_TEXT_DIM, 190);
}

/* ------------------------------------------------------------------- calc */
static void icon_calc(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(14), ICY(8), ICD(72), ICD(84), ICD(9), c);
    gfx_round_fill_alpha(ICX(22), ICY(16), ICD(56), ICD(18), ICD(4), C_WHITE, 215);
    for (int r = 0; r < 4; r++)
        for (int col = 0; col < 3; col++)
            gfx_round_fill_alpha(ICX(22) + ICD(col * 20), ICY(42) + ICD(r * 12),
                                 ICD(16), ICD(8), ICD(2), C_WHITE, 195);
}

/* --------------------------------------------------------------- settings */
static void icon_settings(int x, int y, int s, uint32_t c)
{
    int cx = ICX(50), cy = ICY(50);
    int d = ICD(34), t = ICD(16), o = ICD(24);
    /* eight teeth: four axial, four diagonal */
    for (int i = 0; i < 8; i++) {
        int dx = (i == 0) ? 0 : (i == 1) ? 0 : (i == 2) ? -d : (i == 3) ? d
               : (i == 4) ? -o : (i == 5) ? o : (i == 6) ? -o : o;
        int dy = (i == 0) ? -d : (i == 1) ? d : (i == 2) ? 0 : (i == 3) ? 0
               : (i == 4) ? -o : (i == 5) ? -o : (i == 6) ? o : o;
        gfx_round_fill(cx + dx - t / 2, cy + dy - t / 2, t, t, ICD(4), c);
    }
    ic_disc(cx, cy, ICD(27), c, 255);
    ic_disc(cx, cy, ICD(12), DARK(c), 255);
}

/* ---------------------------------------------------------------- monitor */
static void icon_monitor(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(6), ICY(12), ICD(88), ICD(62), ICD(7), C_WINDOW_ALT);
    gfx_round_fill(ICX(11), ICY(17), ICD(78), ICD(52), ICD(4), c);
    ic_bar(ICX(44), ICY(74), ICD(12), ICD(9), C_TEXT_DIM, 210);
    gfx_round_fill_alpha(ICX(26), ICY(83), ICD(48), ICD(6), ICD(2),
                          C_TEXT_DIM, 210);
}

/* ------------------------------------------------------------------- game */
static void icon_game(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(3), ICY(28), ICD(94), ICD(46), ICD(20), c);
    ic_bar(ICX(18), ICY(47), ICD(26), ICD(8), C_WHITE, 200);
    ic_bar(ICX(27), ICY(38), ICD(8),  ICD(26), C_WHITE, 200);
    ic_disc(ICX(66), ICY(45), ICD(6), C_WHITE, 200);
    ic_disc(ICX(80), ICY(56), ICD(6), C_WHITE, 200);
}

/* ------------------------------------------------------------------ paint */
static void icon_paint(int x, int y, int s, uint32_t c)
{
    ic_disc(ICX(50), ICY(44), ICD(40), c, 255);
    ic_disc(ICX(28), ICY(64), ICD(12), DARK(c), 255);
    ic_disc(ICX(44), ICY(26), ICD(8), 0xFFE84C4C, 255);
    ic_disc(ICX(62), ICY(22), ICD(8), 0xFFF4C744, 255);
    ic_disc(ICX(76), ICY(36), ICD(8), 0xFF5AD46A, 255);
    ic_disc(ICX(78), ICY(58), ICD(8), 0xFF4C9BE8, 255);
}

/* ------------------------------------------------------------------ image */
static void icon_image(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(6), ICY(16), ICD(88), ICD(68), ICD(7), c);
    ic_disc(ICX(70), ICY(32), ICD(9), C_WHITE, 205);
    ic_tri(ICX(16), ICY(76), ICX(44), ICY(38), ICX(72), ICY(76), C_WHITE, 205);
}

/* ------------------------------------------------------------------ clock */
static void icon_clock(int x, int y, int s, uint32_t c)
{
    int cx = ICX(50), cy = ICY(50);
    ic_disc(cx, cy, ICD(42), c, 255);
    ic_bar(cx - ICD(3), cy - ICD(26), ICD(6), ICD(28), C_WHITE, 210);
    ic_bar(cx, cy - ICD(3), ICD(24), ICD(6), C_WHITE, 210);
    ic_disc(cx, cy, ICD(5), DARK(c), 255);
}

/* ------------------------------------------------------------------ about */
static void icon_about(int x, int y, int s, uint32_t c)
{
    int cx = ICX(50);
    ic_disc(cx, ICY(50), ICD(42), c, 255);
    ic_disc(cx, ICY(31), ICD(7), C_WHITE, 255);
    gfx_round_fill(ICX(43), ICY(44), ICD(14), ICD(28), ICD(5), C_WHITE);
}

/* ------------------------------------------------------------------ notes */
static void icon_notes(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(14), ICY(8), ICD(72), ICD(84), ICD(7), c);
    ic_tri(ICX(66), ICY(72), ICX(86), ICY(72), ICX(86), ICY(92), DARK(c), 255);
    for (int i = 0; i < 4; i++)
        ic_bar(ICX(24), ICY(26) + ICD(i * 13),
               ICD(52) - (i == 3 ? ICD(18) : 0), ICD(5), C_WHITE, 190);
}

/* ------------------------------------------------------------------ trash */
static void icon_trash(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(42), ICY(6),  ICD(16), ICD(9),  ICD(3), DARK(c));
    gfx_round_fill(ICX(14), ICY(13), ICD(72), ICD(12), ICD(4), c);
    ic_trapezoid(ICX(50), ICY(26), ICY(93), ICD(62), ICD(46), c, 255);
    for (int i = 0; i < 3; i++)
        ic_bar(ICX(30) + ICD(i * 16), ICY(38), ICD(5), ICD(46), C_WHITE, 190);
}

/* ---------------------------------------------------------------- network */
static void icon_network(int x, int y, int s, uint32_t c)
{
    /* Three stacked half-rings plus the dot: the Wi-Fi mark.
     *
     * The first attempt swept a wedge limited by |dx| <= k * -dy, which
     * is a cone, not an annulus -- the arcs came out as straight sided
     * Vs with a flat top.  These are true ring segments, bounded by
     * radius rather than by angle. */
    int cx = ICX(50), cy = ICY(74), th = ICD(7);
    int rs[3] = { ICD(15), ICD(29), ICD(43) };
    for (int i = 0; i < 3; i++)
        ic_ring_upper(cx, cy, rs[i] + th / 2, rs[i] - th / 2, c, 255);
    ic_disc(cx, cy + ICD(8), ICD(9), c, 255);
}

/* ------------------------------------------------------------------- disk */
static void icon_disk(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(6), ICY(20), ICD(88), ICD(60), ICD(9), c);
    gfx_round_fill(ICX(15), ICY(29), ICD(70), ICD(20), ICD(4), DARK(c));
    ic_bar(ICX(15), ICY(58), ICD(42), ICD(6), C_WHITE, 195);
    ic_bar(ICX(15), ICY(68), ICD(28), ICD(6), C_WHITE, 195);
    ic_disc(ICX(76), ICY(66), ICD(5), 0xFF5AD46A, 255);
}

/* ------------------------------------------------------------------- help */
static void icon_help(int x, int y, int s, uint32_t c)
{
    int cx = ICX(50);
    ic_disc(cx, ICY(50), ICD(42), c, 255);
    ic_ring_upper(cx, ICY(36), ICD(17), ICD(8), C_WHITE, 255);
    gfx_round_fill(ICX(43), ICY(36), ICD(14), ICD(24), ICD(5), C_WHITE);
    ic_disc(cx, ICY(72), ICD(7), C_WHITE, 255);
}

/* ------------------------------------------------------------------ music */
static void icon_music(int x, int y, int s, uint32_t c)
{
    ic_disc(ICX(30), ICY(74), ICD(12), c, 255);
    ic_disc(ICX(70), ICY(66), ICD(12), c, 255);
    ic_bar(ICX(38), ICY(24), ICD(6), ICD(50), c, 255);
    ic_bar(ICX(78), ICY(16), ICD(6), ICD(50), c, 255);
    ic_bar(ICX(38), ICY(24), ICD(46), ICD(12), c, 255);
}

/* ------------------------------------------------------------------- file */
static void icon_file(int x, int y, int s, uint32_t c)
{
    gfx_round_fill(ICX(20), ICY(8), ICD(60), ICD(84), ICD(7), 0xFFF4F5F6);
    gfx_round_fill_top(ICX(20), ICY(8), ICD(60), ICD(16), ICD(7), c);
    for (int i = 0; i < 3; i++)
        ic_bar(ICX(28), ICY(38) + ICD(i * 14), ICD(44), ICD(5), C_TEXT_DIM, 190);
}

void wm_draw_icon(int x, int y, int size, int kind, uint32_t color)
{
    switch (kind) {
    case ICON_TERMINAL: icon_terminal(x, y, size, color); break;
    case ICON_FOLDER:   icon_folder(x, y, size, color); break;
    case ICON_HOME:     icon_home(x, y, size, color); break;
    case ICON_BROWSER:  icon_browser(x, y, size, color); break;
    case ICON_EDITOR:   icon_editor(x, y, size, color); break;
    case ICON_CALC:     icon_calc(x, y, size, color); break;
    case ICON_SETTINGS: icon_settings(x, y, size, color); break;
    case ICON_MONITOR:  icon_monitor(x, y, size, color); break;
    case ICON_GAME:     icon_game(x, y, size, color); break;
    case ICON_PAINT:    icon_paint(x, y, size, color); break;
    case ICON_IMAGE:    icon_image(x, y, size, color); break;
    case ICON_CLOCK:    icon_clock(x, y, size, color); break;
    case ICON_ABOUT:    icon_about(x, y, size, color); break;
    case ICON_NOTES:    icon_notes(x, y, size, color); break;
    case ICON_TRASH:    icon_trash(x, y, size, color); break;
    case ICON_NETWORK:  icon_network(x, y, size, color); break;
    case ICON_DISK:     icon_disk(x, y, size, color); break;
    case ICON_HELP:     icon_help(x, y, size, color); break;
    case ICON_MUSIC:    icon_music(x, y, size, color); break;
    default:           icon_file(x, y, size, color); break;
    }
}

/* --------------------------------------------------------- wall painting */
static int          wall_style = 0;
static bmp_image_t *wall_img = NULL;

int  wm_wallpaper(void) { return wall_style; }

void wm_set_wallpaper(int style)
{
    if (style < 0) style = 0;
    if (style > 3) style = 3;
    wall_style = style;
}

void wm_load_wallpaper(void)
{
    if (wall_img) { bmp_free(wall_img); wall_img = NULL; }
    if (fs_exists("/usr/share/wallpaper.bmp"))
        wall_img = bmp_load("/usr/share/wallpaper.bmp");
}

static void draw_wallpaper(void)
{
    int w = gui_screen_w(), h = gui_screen_h();

    if (wall_style == 3 && wall_img) {
        /* stretch the bitmap to fill the screen */
        for (int y = 0; y < h; y++) {
            int sy = y * wall_img->height / h;
            for (int x = 0; x < w; x++) {
                int sx = x * wall_img->width / w;
                fb_putpixel(x, y, wall_img->pixels[sy * wall_img->width + sx]);
            }
        }
        return;
    }

    uint32_t top, bot;
    switch (wall_style) {
    case 1:  top = 0xFF0E2A3C; bot = 0xFF04101A; break;   /* deep ocean  */
    case 2:  top = 0xFF14141E; bot = 0xFF05050A; break;   /* midnight    */
    case 3:  top = 0xFF1B3A5C; bot = 0xFF0B1622; break;   /* fallback    */
    default: top = 0xFF1B3A5C; bot = 0xFF0B1622; break;   /* breeze      */
    }
    gfx_vgrad(0, 0, w, h, top, bot);

    /* soft glow in the upper right */
    for (int i = 0; i < 6; i++)
        gfx_circle(w - 180, 130, 170 - i * 26, 0xFF24435F - 0x00060606u * (uint32_t)i);

    /* subtle scanlines */
    for (int y = 0; y < h; y += 4)
        gfx_fill_alpha(0, y, w, 1, 0x08FFFFFF, 8);

    /* NovaOS watermark */
    gfx_text_s(46, h / 2 - 60, "NOVA", C_WHITE, 1, 4);
    gfx_fill_alpha(46, h / 2 - 60 + 64, 4 * 8 * 4, 3, C_ACCENT, 200);
    gfx_text_s(48, h / 2 - 60 + 78, "NovaOS 1.0  -  Plasma Desktop", C_TEXT_DIM, 0, 2);
}

/* ---------------------------------------------------------- desktop icons */
static void icon_cell(int idx, int *x, int *y)
{
    int col = idx / ((desktop_area_h() - ICON_MARGIN) / ICON_CELL_H);
    int row = idx % ((desktop_area_h() - ICON_MARGIN) / ICON_CELL_H);
    if (col < 0) col = 0;
    if (row < 0) row = 0;
    *x = ICON_MARGIN + col * ICON_CELL_W;
    *y = ICON_MARGIN + row * ICON_CELL_H;
}

static int icon_hit(int mx, int my)
{
    if (my < 0 || my > desktop_area_h()) return -1;
    for (int i = 0; i < desk_icon_count; i++) {
        int x, y;
        icon_cell(i, &x, &y);
        if (hit_rect(mx, my, x, y, ICON_CELL_W, ICON_CELL_H - 10)) return i;
    }
    return -1;
}

static void draw_desktop_icons(void)
{
    for (int i = 0; i < desk_icon_count; i++) {
        int x, y;
        icon_cell(i, &x, &y);
        int ix = x + (ICON_CELL_W - ICON_SIZE) / 2;
        int iy = y + 6;

        if (i == desk_sel) {
            /* Rounded to match the rest of the shell.  This is the
             * highlight that used to be left behind after the desktop
             * cache was repainted without being rebuilt. */
            gfx_round_fill_alpha(x + 2, y + 2, ICON_CELL_W - 4,
                                 ICON_CELL_H - 14, 4, C_ACCENT, 55);
            gfx_round_rect(x + 2, y + 2, ICON_CELL_W - 4, ICON_CELL_H - 14,
                           4, C_ACCENT);
        }

        wm_draw_icon(ix, iy, ICON_SIZE, desk_icons[i].icon, desk_icons[i].color);

        /* label with a subtle shadow */
        int tw = gfx_text_width(desk_icons[i].label, 0);
        int tx = x + (ICON_CELL_W - tw) / 2;
        int ty = y + ICON_CELL_H - 24;
        gfx_fill_alpha(tx - 2, ty - 1, tw + 4, FONT_H + 2, C_BLACK, 110);
        gfx_text(tx + 1, ty + 1, desk_icons[i].label, 0xFF000000, 0);
        gfx_text(tx, ty, desk_icons[i].label, C_WHITE, 0);
    }
}

void wm_paint_desktop(uint32_t *buf)
{
    if (!buf || !g_fb.present) return;
    uint32_t save_addr, save_pitch;
    int cx, cy, cw, ch;

    swap_to_buffer(buf, &save_addr, &save_pitch);
    /* The clip has to go back to what it was: leaving it at full screen
     * lets later painting escape the rectangle it was meant to stay in. */
    gui_clip_get(&cx, &cy, &cw, &ch);
    gui_clip_set(0, 0, (int)g_fb.width, (int)g_fb.height);
    draw_wallpaper();
    draw_desktop_icons();
    gui_clip_set(cx, cy, cw, ch);
    swap_back(save_addr, save_pitch);
}

void wm_refresh_desktop(void)
{
    extern void gui_repaint_desktop(void);
    gui_repaint_desktop();
}

/* --------------------------------------------------------------- the panel */
static void draw_kickoff_button(void)
{
    int py = gui_screen_h() - PANEL_H;
    int hover = kickoff_hover || (menu_open == 1);
    uint32_t bg = hover ? 0xFF2A6A9B : C_PANEL_HI;

    gfx_fill(0, py, 92, PANEL_H, bg);
    if (hover) gfx_fill(0, py, 92, 2, C_ACCENT);

    /* Nova logo: a small glowing N */
    gfx_circle_fill(24, py + PANEL_H / 2, 13, C_ACCENT);
    gfx_fill(19, py + 13, 4, 16, C_WHITE);
    gfx_fill(23, py + 13, 4, 8, C_WHITE);
    gfx_fill(27, py + 13, 4, 16, C_WHITE);
    gfx_text(44, py + PANEL_H / 2 - FONT_H / 2, "Nova", C_WHITE, 1);
}

static void draw_taskbar(void)
{
    int py = gui_screen_h() - PANEL_H;
    int x = 96;
    int idx = 0;
    window_t *w = win_list_head();

    while (w) {
        if (!(w->flags & WIN_VISIBLE)) { w = w->next; continue; }
        int bw = 168;
        if (x + bw > gui_screen_w() - TRAY_W - 4) break;

        int focused = (w->flags & WIN_FOCUSED) && !(w->flags & WIN_MIN);
        uint32_t bg = C_PANEL_HI;
        if (idx == task_hover) bg = C_BUTTON_HI;
        if (focused) bg = 0xFF2A6A9B;

        gfx_fill(x, py + 4, bw, PANEL_H - 8, bg);
        if (focused) gfx_fill(x, py + PANEL_H - 6, bw, 2, C_ACCENT);
        gfx_rect(x, py + 4, bw, PANEL_H - 8, focused ? C_ACCENT : C_BORDER);

        wm_draw_icon(x + 5, py + 6, 26, ICON_DISK,
                     focused ? C_WHITE : C_TEXT_DIM);

        /* title, truncated to fit */
        char title[24];
        int n = (int)strlen(w->title);
        if (n > 18) n = 18;
        memcpy(title, w->title, (size_t)n);
        title[n] = 0;
        if (n == 18) { title[17] = '.'; title[18] = '.'; title[19] = 0; }
        gfx_text(x + 36, py + PANEL_H / 2 - FONT_H / 2, title,
                 focused ? C_WHITE : C_TEXT, 0);

        x += bw + 4;
        idx++;
        w = w->next;
    }
}

static void draw_tray(void)
{
    int py = gui_screen_h() - PANEL_H;
    int w = gui_screen_w();
    int x = w - TRAY_W;

    gfx_fill(x - 6, py + 6, 1, PANEL_H - 12, C_BORDER_LIGHT);

    /* network status */
    uint32_t ncol = net_link_up() ? C_GREEN : C_TEXT_DIM;
    if (tray_hover == 0) gfx_fill(x, py + 4, 40, PANEL_H - 8, C_BUTTON_HI);
    wm_draw_icon(x + 4, py + 7, 26, ICON_NETWORK, ncol);

    /* storage indicator */
    if (tray_hover == 1) gfx_fill(x + 44, py + 4, 40, PANEL_H - 8, C_BUTTON_HI);
    wm_draw_icon(x + 48, py + 7, 26, ICON_DISK, C_ACCENT);

    /* clock */
    struct rtc_time t;
    rtc_now(&t);
    snprintf(clock_str, sizeof(clock_str), "%02d:%02d", t.hour, t.min);
    snprintf(date_str, sizeof(date_str), "%s %s %d",
             rtc_wday_short(t.wday), rtc_month_name(t.mon), t.day);
    if (t.mon >= 1 && t.mon <= 12) {
        char mname[4];
        memcpy(mname, rtc_month_name(t.mon), 3);
        mname[3] = 0;
        snprintf(date_str, sizeof(date_str), "%s %s %d",
                 rtc_wday_short(t.wday), mname, t.day);
    }

    int cx = w - 96;
    if (tray_hover == 2) gfx_fill(cx, py + 2, 92, PANEL_H - 4, C_BUTTON_HI);
    int tw = gfx_text_width(clock_str, 1);
    gfx_text(cx + (92 - tw) / 2, py + 4, clock_str, C_WHITE, 1);
    int dw = gfx_text_width(date_str, 0);
    gfx_text(cx + (92 - dw) / 2, py + 22, date_str, C_TEXT_DIM, 0);
}

/* ----------------------------------------------------------- kickoff menu */
static int menu_item_count(void)
{
    int n;
    app_list(&n);
    return n + 2;                    /* separator + Leave                  */
}

static void draw_kickoff_menu(void)
{
    int n;
    const app_entry_t *apps = app_list(&n);
    int ph = 30;
    menu_w = MENU_W;

    /* Height has to cover: header 40, the list, the separator gap 8,
     * the "leave" row and a small bottom margin.  It used to budget
     * only 16 for the header, so with 16 applications the last one was
     * cut off by the break below and could never be clicked. */
    menu_h = 40 + ph * n + 8 + ph + 4;
    int maxh = desktop_area_h() - 16;
    if (menu_h > maxh) menu_h = maxh;
    menu_x = 4;
    menu_y = gui_screen_h() - PANEL_H - menu_h - 2;

    /* Rounded panel with a matching rounded shadow.  A translucent
     * rectangle offset behind the menu read as a sticker; rounding it
     * and the menu together makes them look like one object. */
    gfx_round_fill_alpha(menu_x + 3, menu_y + 3, menu_w, menu_h, 6,
                         C_BLACK, 90);
    gfx_round_fill(menu_x, menu_y, menu_w, menu_h, 6, C_WINDOW);
    gfx_round_rect(menu_x, menu_y, menu_w, menu_h, 6, C_BORDER);

    /* header, rounded to follow the top of the panel */
    gfx_round_vgrad_top(menu_x + 1, menu_y + 1, menu_w - 2, 34, 5,
                        0xFF3DAEE9, 0xFF2A7FB8);
    gfx_text(menu_x + 12, menu_y + 10, "NovaOS 应用程序", C_WHITE, 1);

    int y = menu_y + 40;
    for (int i = 0; i < n; i++) {
        if (y + ph > menu_y + menu_h - ph - 8) break;
        if (menu_hover == i) {
            gfx_round_fill(menu_x + 3, y, menu_w - 6, ph - 2, 3, C_ACCENT);
            gfx_round_rect(menu_x + 3, y, menu_w - 6, ph - 2, 3, C_ACCENT_DARK);
        }
        wm_draw_icon(menu_x + 8, y + 2, 26, apps[i].icon,
                     menu_hover == i ? C_WHITE : apps[i].color);
        gfx_text(menu_x + 42, y + 7, apps[i].name,
                 menu_hover == i ? C_WHITE : C_TEXT, 0);
        y += ph;
    }

    /* separator */
    gfx_fill(menu_x + 10, y + 2, menu_w - 20, 1, C_BORDER_LIGHT);
    y += 8;

    /* Leave entry */
    if (menu_hover == n) gfx_round_fill(menu_x + 3, y, menu_w - 6, ph - 2, 3,
                                        C_RED);
    wm_draw_icon(menu_x + 8, y + 2, 26, ICON_ABOUT, C_WHITE);
    gfx_text(menu_x + 42, y + 7, "离开 ...",
             menu_hover == n ? C_WHITE : C_TEXT, 0);
}

/* ---------------------------------------------------------- context menu */
typedef struct {
    const char *label;
    void (*action)(void);
} ctx_item_t;

static void ctx_new_folder(void)
{
    char name[32] = "新建文件夹";
    if (gui_prompt("新建文件夹", "文件夹名称：", name, sizeof(name))) {
        char path[300];
        snprintf(path, sizeof(path), "/home/%s", name);
        if (fs_mkdir(path)) {
            gui_notify("文件夹已创建");
            wm_refresh_desktop();
        } else {
            gui_message("错误", "无法创建该文件夹。", "确定");
        }
    }
}

static void ctx_refresh(void)   { wm_refresh_desktop(); }
static void ctx_settings(void)  { app_launch_named("系统设置"); }
static void ctx_about(void)     { app_launch_named("关于本机"); }
static void ctx_terminal(void)  { app_launch_named("终端"); }

static const ctx_item_t ctx_items[] = {
    { "在此打开终端", ctx_terminal },
    { "新建 > 文件夹 ...", ctx_new_folder },
    { "刷新桌面", ctx_refresh },
    { "桌面设置 ...", ctx_settings },
    { "关于本机", ctx_about },
};
#define CTX_COUNT ((int)(sizeof(ctx_items) / sizeof(ctx_items[0])))

static void draw_context_menu(void)
{
    int ph = 26;
    menu_w = 210;
    menu_h = ph * CTX_COUNT + 8;
    gfx_round_fill_alpha(menu_x + 3, menu_y + 3, menu_w, menu_h, 5,
                         C_BLACK, 90);
    gfx_round_fill(menu_x, menu_y, menu_w, menu_h, 5, C_WINDOW);
    gfx_round_rect(menu_x, menu_y, menu_w, menu_h, 5, C_BORDER);
    for (int i = 0; i < CTX_COUNT; i++) {
        int y = menu_y + 4 + i * ph;
        if (menu_hover == i) {
            gfx_round_fill(menu_x + 3, y, menu_w - 6, ph - 2, 3, C_ACCENT);
            gfx_round_rect(menu_x + 3, y, menu_w - 6, ph - 2, 3, C_ACCENT_DARK);
        }
        gfx_text(menu_x + 12, y + 5, ctx_items[i].label,
                 menu_hover == i ? C_WHITE : C_TEXT, 0);
    }
}

/* ------------------------------------------------------------- overlays */
void wm_draw_overlay(int px, int py, int pw, int ph)
{
    (void)px; (void)py; (void)pw; (void)ph;

    /* panel */
    int pyy = gui_screen_h() - PANEL_H;
    gfx_fill(0, pyy, gui_screen_w(), PANEL_H, C_PANEL);
    gfx_fill(0, pyy, gui_screen_w(), 1, C_BORDER_LIGHT);

    draw_kickoff_button();
    draw_taskbar();
    draw_tray();

    if (menu_open == 1) draw_kickoff_menu();
    else if (menu_open == 2) draw_context_menu();
}

int wm_panel_height(void) { return PANEL_H; }

void wm_close_menu(void)
{
    if (menu_open) {
        menu_open = 0;
        menu_hover = -1;
        gui_invalidate_all();
    }
}

/* --------------------------------------------------------------- input */
static void leave_dialog(void)
{
    int r = gui_message("离开", "要结束当前会话吗？",
                        "关机|重启|取消");
    if (r == 0) shutdown();
    else if (r == 1) reboot();
}

int wm_handle_key(int key, int mods)
{
    if (key == 27 && menu_open) { wm_close_menu(); return 1; }

    if ((mods & MOD_ALT) && key == '\t') {
        /* cycle windows */
        window_t *cur = win_focused();
        window_t *next = NULL;
        if (cur && cur->next) next = cur->next;
        else if (cur && !cur->next) next = win_list_head();
        else next = win_list_head();
        for (int i = 0; next && i < 64; i++) {
            if (next != cur && !(next->flags & WIN_MIN)) break;
            next = next->next ? next->next : win_list_head();
        }
        if (next && next != cur) {
            next->flags &= ~WIN_MIN;
            win_focus(next);
            gui_invalidate_all();
        }
        return 1;
    }

    /* F1 -- full screen command line mode */
    if (key == KEY_F1) {
        extern void console_mode(void);
        console_mode();
        return 1;
    }

    /* F4 -- pointer trail ("TTL mode"): samples fade out after their
     * time to live expires instead of lingering on screen. */
    if (key == KEY_F4) {
        extern void gui_trail_set(int);
        extern int  gui_trail_enabled(void);
        gui_trail_set(!gui_trail_enabled());
        gui_notify(gui_trail_enabled() ? "鼠标拖尾：开（F4 关闭）"
                                       : "鼠标拖尾：关");
        gui_invalidate_all();
        return 1;
    }

    if (key == KEY_SUPER || ((mods & MOD_CTRL) && key == KEY_ESC)) {
        menu_open = (menu_open == 1) ? 0 : 1;
        menu_hover = -1;
        gui_invalidate_all();
        return 1;
    }
    return 0;
}

int wm_handle_mouse_down(int x, int y, int button)
{
    /* context menu has priority */
    if (menu_open == 2) {
        if (hit_rect(x, y, menu_x, menu_y, menu_w, menu_h)) {
            if (button == 1 && menu_hover >= 0 && menu_hover < CTX_COUNT)
                ctx_items[menu_hover].action();
            wm_close_menu();
            return 1;
        }
        wm_close_menu();
        return 1;                       /* swallow the click                 */
    }

    if (menu_open == 1) {
        if (hit_rect(x, y, menu_x, menu_y, menu_w, menu_h)) {
            int n;
            app_list(&n);
            if (button == 1 && menu_hover >= 0) {
                if (menu_hover < n) {
                    const app_entry_t *apps = app_list(&n);
                    void (*launch)(void) = apps[menu_hover].launch;
                    wm_close_menu();
                    if (launch) launch();
                } else {
                    wm_close_menu();
                    leave_dialog();
                }
            }
            return 1;
        }
        wm_close_menu();
        return 1;
    }

    int py = gui_screen_h() - PANEL_H;

    /* kickoff button */
    if (hit_rect(x, y, 0, py, 92, PANEL_H)) {
        menu_open = 1;
        menu_hover = -1;
        gui_invalidate_all();
        return 1;
    }

    /* taskbar buttons */
    if (hit_rect(x, y, 96, py, gui_screen_w() - TRAY_W - 100, PANEL_H)) {
        int bx = 96, idx = 0;
        window_t *w = win_list_head();
        while (w) {
            if (!(w->flags & WIN_VISIBLE)) { w = w->next; continue; }
            int bw = 168;
            if (bx + bw > gui_screen_w() - TRAY_W - 4) break;
            if (hit_rect(x, y, bx, py + 4, bw, PANEL_H - 8)) {
                if (w->flags & WIN_FOCUSED) w->flags ^= WIN_MIN;
                else win_focus(w);
                gui_invalidate_all();
                return 1;
            }
            bx += bw + 4;
            idx++;
            w = w->next;
        }
        (void)idx;
        return 1;
    }

    /* tray */
    if (hit_rect(x, y, gui_screen_w() - TRAY_W, py, TRAY_W, PANEL_H)) {
        if (x >= gui_screen_w() - 96) {
            app_launch_named("时钟");
        } else if (x < gui_screen_w() - TRAY_W + 44) {
            app_launch_named("网络");
        } else {
            app_launch_named("系统监视器");
        }
        return 1;
    }

    if (y >= py) return 1;              /* empty panel area swallows clicks  */

    /* A window under the pointer takes the click, whatever the desktop
     * happens to have behind it.
     *
     * This check is what stops clicks falling "through the layers":
     * desktop icons and the desktop context menu used to be handled
     * before any window was considered, so pressing on a window that
     * covered an icon selected the icon instead -- and a right click
     * anywhere opened the desktop menu rather than the window's own. */
    if (win_at(x, y)) return 0;

    /* right click on the desktop opens the context menu */
    if (button == 2) {
        menu_open = 2;
        menu_x = x;
        menu_y = y;
        menu_hover = -1;
        if (menu_x + 210 > gui_screen_w()) menu_x = gui_screen_w() - 214;
        if (menu_y + CTX_COUNT * 26 + 8 > py) menu_y = py - CTX_COUNT * 26 - 12;
        gui_invalidate_all();
        return 1;
    }

    /* desktop icons */
    int idx = icon_hit(x, y);
    if (idx >= 0) {
        uint32_t now = (uint32_t)uptime_ms();
        desk_sel = idx;
        wm_refresh_desktop();
        if (desk_last_click_idx == idx && (now - desk_last_click_ms) < 500) {
            desk_last_click_ms = 0;
            void (*launch)(void) = desk_icons[idx].launch;
            if (launch) launch();
        } else {
            desk_last_click_ms = now;
            desk_last_click_idx = idx;
        }
        return 1;
    }

    if (desk_sel != -1) { desk_sel = -1; wm_refresh_desktop(); }
    return 0;
}

int wm_handle_mouse_up(int x, int y, int button)
{
    (void)x; (void)y; (void)button;
    return 0;
}

int wm_handle_mouse_move(int x, int y)
{
    int ph = 0;
    int py = gui_screen_h() - PANEL_H;

    /* kickoff hover */
    int kh = hit_rect(x, y, 0, py, 92, PANEL_H) ? 1 : 0;
    if (kh != kickoff_hover) { kickoff_hover = kh; ph = 1; }

    /* tray hover */
    int th = -1;
    if (hit_rect(x, y, gui_screen_w() - TRAY_W, py, TRAY_W, PANEL_H)) {
        if (x >= gui_screen_w() - 96) th = 2;
        else if (x < gui_screen_w() - TRAY_W + 44) th = 0;
        else th = 1;
    }
    if (th != tray_hover) { tray_hover = th; ph = 1; }

    /* task buttons hover */
    int tbh = -1;
    if (hit_rect(x, y, 96, py, gui_screen_w() - TRAY_W - 100, PANEL_H)) {
        int bx = 96, idx = 0;
        window_t *w = win_list_head();
        while (w) {
            if (!(w->flags & WIN_VISIBLE)) { w = w->next; continue; }
            int bw = 168;
            if (bx + bw > gui_screen_w() - TRAY_W - 4) break;
            if (hit_rect(x, y, bx, py + 4, bw, PANEL_H - 8)) { tbh = idx; break; }
            bx += bw + 4;
            idx++;
            w = w->next;
        }
    }
    if (tbh != task_hover) { task_hover = tbh; ph = 1; }

    /* menu hover */
    if (menu_open) {
        int h = -1;
        if (hit_rect(x, y, menu_x, menu_y, menu_w, menu_h)) {
            if (menu_open == 1) {
                int n;
                app_list(&n);
                int rel = y - (menu_y + 40);
                if (rel >= 0) {
                    int idx = rel / 30;
                    if (idx >= n) idx = n;
                    h = idx;
                }
            } else {
                int rel = (y - menu_y - 4) / 26;
                if (rel >= 0 && rel < CTX_COUNT) h = rel;
            }
        }
        if (h != menu_hover) { menu_hover = h; ph = 1; }
    }

    if (ph) {
        /* The panel strip, plus the menu where it really is: a context
         * menu opens at the pointer and can be anywhere on screen, so
         * it must not be assumed to sit just above the panel. */
        gui_invalidate_rect(0, py, gui_screen_w(), PANEL_H);
        if (menu_open)
            gui_invalidate_rect(menu_x - 4, menu_y - 4,
                                menu_w + 12, menu_h + 12);
    }
    return 0;
}

/* ------------------------------------------------------------------ init */
void wm_init(void)
{
    int n;
    const app_entry_t *apps = app_list(&n);

    desk_icon_count = 0;

    /* Home is always the first desktop icon */
    strncpy(desk_icons[desk_icon_count].label, "主目录", 39);
    desk_icons[desk_icon_count].icon = ICON_HOME;
    desk_icons[desk_icon_count].color = C_ACCENT;
    desk_icons[desk_icon_count].launch = NULL;
    desk_icon_count++;

    for (int i = 0; i < n && desk_icon_count < 24; i++) {
        if (!apps[i].on_desktop) continue;
        strncpy(desk_icons[desk_icon_count].label, apps[i].name, 39);
        desk_icons[desk_icon_count].icon = apps[i].icon;
        desk_icons[desk_icon_count].color = apps[i].color;
        desk_icons[desk_icon_count].launch = apps[i].launch;
        desk_icon_count++;
    }

    wm_load_wallpaper();

    /* Home opens the file manager */
    desk_icons[0].launch = NULL;
    for (int i = 0; i < n; i++) {
        if (!strcmp(apps[i].name, "文件管理器"))
            desk_icons[0].launch = apps[i].launch;
    }
}
