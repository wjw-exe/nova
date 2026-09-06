/* =====================================================================
 *  NovaOS -- desktop shell (KDE Plasma / Breeze inspired)
 * ===================================================================== */
#ifndef NOVA_WM_H
#define NOVA_WM_H

#include <novaos.h>
#include "gui.h"

#define PANEL_H 42

void wm_init(void);
void wm_load_wallpaper(void);
void wm_set_wallpaper(int style);
int  wm_wallpaper(void);
void wm_paint_desktop(uint32_t *buf);
void wm_draw_overlay(int x, int y, int w, int h);
int  wm_panel_height(void);

int  wm_handle_key(int key, int mods);
int  wm_handle_mouse_down(int x, int y, int button);
int  wm_handle_mouse_up(int x, int y, int button);
int  wm_handle_mouse_move(int x, int y);

/* generic icon renderer, also used by the application launcher */
void wm_draw_icon(int x, int y, int size, int kind, uint32_t color);

/* shell services */
void wm_refresh_desktop(void);
void wm_close_menu(void);

/* provided by apps.c */
void apps_register_all(void);
void apps_launch_default(void);

#endif /* NOVA_WM_H */
