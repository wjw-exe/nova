/* =====================================================================
 *  NovaOS -- NovaScript: the engine behind installable applications
 *
 *  A .napp package is a plain text file holding a [NovaApp] header and a
 *  [Script] body.  The header registers the app with the desktop shell;
 *  the body is interpreted here.  Installing an application is therefore
 *  just copying a file into /Applications -- no rebuild required.
 * ===================================================================== */
#ifndef NOVA_SCRIPT_H
#define NOVA_SCRIPT_H

#include <novaos.h>
#include "gui.h"

#define SCRIPT_MAX_LINES   220
#define SCRIPT_MAX_VARS    24
#define SCRIPT_MAX_WIDGETS 20
#define SCRIPT_MAX_OUT     14
#define SCRIPT_OUT_LEN     132
#define SCRIPT_LINE_LEN    160

/* widget kinds */
enum { SW_LABEL = 0, SW_BUTTON, SW_FIELD, SW_TITLE };

typedef struct {
    int  kind;
    int  y;
    int  h;
    char text[SCRIPT_LINE_LEN];     /* caption, or the bound variable name */
    char target[32];                /* button: handler label               */
} swidget_t;

typedef struct {
    char name[24];
    char value[SCRIPT_LINE_LEN];
} svar_t;

typedef struct {
    char *src;                      /* the whole script body               */
    char *lines[SCRIPT_MAX_LINES];  /* split in place, for speed           */
    int   nlines;

    svar_t    vars[SCRIPT_MAX_VARS];
    int       nvars;

    swidget_t w[SCRIPT_MAX_WIDGETS];
    int       nwidgets;

    char out[SCRIPT_MAX_OUT][SCRIPT_OUT_LEN];
    int  nout;

    char title[64];
    int  width, height;
    int  next_y;
    int  stop;                      /* set by 'return'                     */
    int  focus;                     /* index of the focused field, or -1   */
    int  building;                  /* 1 while laying out widgets          */
    window_t *win;
} script_t;

/* ---- interpreter ---------------------------------------------------- */
void script_init(script_t *s);
void script_free(script_t *s);
int  script_set_source(script_t *s, const char *src);
void script_build(script_t *s);             /* lay out the interface      */
void script_fire(script_t *s, const char *handler);  /* run an event      */

/* ---- package management -------------------------------------------- */
#define MAX_NAPPS 12

void napps_init(void);                       /* scan /Applications        */
int  napps_count(void);
int  napps_list(char *out, int max);         /* one line per app          */
int  napp_install_path(const char *path);    /* install from NovaFS       */
int  napp_install_data(const char *data, int len, const char *hint);
int  napp_uninstall(const char *name);
void napp_run(int index);

#endif /* NOVA_SCRIPT_H */
