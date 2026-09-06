/* =====================================================================
 *  NovaOS -- window system / widget API
 * ===================================================================== */
#ifndef NOVA_GUI_H
#define NOVA_GUI_H

#include <novaos.h>

typedef struct window window_t;

/* event types */
enum {
    EV_NONE = 0,
    EV_KEY,             /* printable char or KEY_* code                  */
    EV_MOUSE_MOVE,
    EV_MOUSE_DOWN,
    EV_MOUSE_UP,
    EV_MOUSE_DBL,
    EV_MOUSE_WHEEL,
    EV_CLOSE,
    EV_FOCUS,
    EV_UNFOCUS
};

typedef struct {
    int type;
    int key;            /* EV_KEY                                        */
    int mods;
    int mx, my;         /* mouse position, screen coordinates            */
    int lx, ly;         /* mouse position relative to the client area    */
    int button;         /* 1 left, 2 right, 3 middle                     */
    int wheel;          /* EV_MOUSE_WHEEL: signed scroll delta           */
} event_t;

#define WIN_DECOR    0x0001     /* title bar + borders                    */
#define WIN_RESIZE   0x0002     /* resizable                              */
#define WIN_VISIBLE  0x0004
#define WIN_MAX      0x0008
#define WIN_MIN      0x0010
#define WIN_FOCUSED  0x0020
#define WIN_NOSHADOW 0x0040

struct window {
    int      id;
    int      x, y, w, h;        /* outer geometry                          */
    int      cx, cy, cw, ch;    /* client area (recomputed each layout)    */
    int      restore_x, restore_y, restore_w, restore_h;
    int      min_w, min_h;
    char     title[64];
    uint32_t flags;
    void    *data;
    void (*on_draw)(window_t *w);
    void (*on_event)(window_t *w, event_t *e);
    void (*on_destroy)(window_t *w);
    window_t *prev, *next;
};

/* ------------------------------------------------------------ lifecycle */
void     gui_init(void);
void     gui_run(void);
int      gui_pump_once(void);
void     gui_quit(void);

window_t *win_create(const char *title, int x, int y, int w, int h, uint32_t flags);
void      win_destroy(window_t *w);
void      win_show(window_t *w);
void      win_focus(window_t *w);
void      win_invalidate(window_t *w);
void      win_set_title(window_t *w, const char *title);
void      win_layout(window_t *w);
window_t *win_focused(void);
window_t *win_at(int x, int y);
void      win_raise(window_t *w);
window_t *win_list_head(void);
window_t *win_list_tail(void);
int       gui_screen_w(void);
int       gui_screen_h(void);
void gui_clip_set(int x, int y, int w, int h);
void gui_clip_get(int *x, int *y, int *w, int *h);
void      gui_mouse_pos(int *x, int *y);

/* --------------------------------------------------------------- drawing */
void gui_invalidate_rect(int x, int y, int w, int h);
void gui_invalidate_all(void);
void gui_flush(void);

/* clipped primitives -- applications must draw through these */
void gfx_fill(int x, int y, int w, int h, uint32_t color);
void gfx_fill_alpha(int x, int y, int w, int h, uint32_t color, uint8_t alpha);
void gfx_rect(int x, int y, int w, int h, uint32_t color);
void gfx_line(int x0, int y0, int x1, int y1, uint32_t color);
void gfx_circle(int cx, int cy, int r, uint32_t color);
void gfx_circle_fill(int cx, int cy, int r, uint32_t color);
void gfx_vgrad(int x, int y, int w, int h, uint32_t top, uint32_t bottom);

/* Rounded rectangle primitives.
 *
 * Breeze is defined by its rounded corners; every control used to be a
 * hard edged box, which is what made the UI look crude.  Both functions
 * antialias the corners by scanline coverage.  r is clamped to half the
 * shorter side, and r <= 0 degrades to the plain rectangle so callers
 * never need a special case. */
void gfx_round_fill(int x, int y, int w, int h, int r, uint32_t color);
void gfx_round_rect(int x, int y, int w, int h, int r, uint32_t color);
void gfx_round_vgrad(int x, int y, int w, int h, int r,
                     uint32_t top, uint32_t bottom);
void gfx_round_fill_alpha(int x, int y, int w, int h, int r,
                          uint32_t color, uint8_t alpha);
/* Rounded along the top edge only: for window frames, title bars
 * and menu headers whose foot meets a square body. */
void gfx_round_fill_top(int x, int y, int w, int h, int r, uint32_t color);
void gfx_round_fill_alpha_top(int x, int y, int w, int h, int r,
                              uint32_t color, uint8_t alpha);
void gfx_round_vgrad_top(int x, int y, int w, int h, int r,
                         uint32_t top, uint32_t bottom);
void gfx_text(int x, int y, const char *s, uint32_t color, int bold);
void gfx_text_s(int x, int y, const char *s, uint32_t color, int bold, int scale);
int  gfx_text_width(const char *s, int bold);
int  gfx_text_width_len(const char *s, int len, int bold);
void gfx_blit(int x, int y, int w, int h, const uint32_t *src);
void gfx_bmp(int x, int y, bmp_image_t *img);
void gfx_bmp_scaled(int x, int y, int w, int h, bmp_image_t *img);

/* --------------------------------------------------------------- widgets */
#define BTN_NORMAL  0
#define BTN_HOVER   1
#define BTN_PRESSED 2
#define BTN_DISABLED 3

void gui_button(int x, int y, int w, int h, const char *label, int state);
void gui_button_accent(int x, int y, int w, int h, const char *label, int state);
void gui_field(int x, int y, int w, int h, const char *text, int cursor, int focused);
void gui_scrollbar(int x, int y, int w, int h, int total, int visible, int pos);
void gui_checkbox(int x, int y, const char *label, int checked, int hover);
void gui_panel_title(int x, int y, int w, const char *text);

int  hit_rect(int x, int y, int rx, int ry, int rw, int rh);

/* -------------------------------------------------------------- dialogs */
int  gui_message(const char *title, const char *text, const char *buttons);
int  gui_prompt(const char *title, const char *label, char *buf, int max);

/* --------------------------------------------------------- notifications */
void gui_notify(const char *text);

/* ---------------------------------------------------------- application */
/* Every built in application registers one of these. */
/* icon kinds -- drawn procedurally, no image assets required */
enum {
    ICON_NONE = 0,
    ICON_TERMINAL, ICON_FOLDER, ICON_HOME, ICON_BROWSER, ICON_EDITOR,
    ICON_CALC, ICON_SETTINGS, ICON_MONITOR, ICON_GAME, ICON_PAINT,
    ICON_IMAGE, ICON_CLOCK, ICON_ABOUT, ICON_NOTES, ICON_TRASH,
    ICON_NETWORK, ICON_DISK, ICON_HELP, ICON_MUSIC
};

typedef struct {
    const char *name;
    const char *exec;
    const char *comment;
    uint32_t    color;
    int         icon;
    int         on_desktop;
    void      (*launch)(void);
} app_entry_t;

void      app_register(const app_entry_t *entry);
int       app_find(const char *name);
int       app_unregister(const char *name);
const app_entry_t *app_list(int *count);
void      app_launch_named(const char *name);

#endif /* NOVA_GUI_H */
