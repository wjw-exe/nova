/* =====================================================================
 *  NovaOS -- built in applications (part 1)
 *    nsh terminal + shell, file manager, text editor, calculator,
 *    system monitor, clock, about, help centre
 * ===================================================================== */
#ifndef NOVA_APPS_H
#define NOVA_APPS_H

#include <novaos.h>
#include "gui.h"

/* shared path helpers (implemented in apps.c) */
void norm_path(const char *in, char *out, int max);
void path_resolve(const char *cwd, const char *arg, char *out, int max);

/* open a file with the application registered for its type */
void open_path(const char *path);

/* run one shell line and capture what it printed (used by NovaScript) */
int  shell_capture(const char *line, char *out, int max);

void app_terminal(void);
void app_files(void);
void app_editor(void);
void app_editor_open(const char *path);
void app_calc(void);
void app_monitor(void);
void app_clock(void);
void app_about(void);
void app_settings(void);
void app_help(void);
void app_network(void);
void app_viewer_open(const char *path);

void app_snake(void);
void app_mines(void);
void app_paint(void);
void app_images(void);

void app_browser(void);
void app_browser_open(const char *url);

#endif /* NOVA_APPS_H */
