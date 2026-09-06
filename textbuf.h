/* =====================================================================
 *  NovaOS -- editable text buffer (editor / viewer)
 * ===================================================================== */
#ifndef NOVA_TEXTBUF_H
#define NOVA_TEXTBUF_H

#include <novaos.h>

#define TB_MAX_LINES 6000
#define TB_LINE_MAX  256

typedef struct {
    char *lines[TB_MAX_LINES];
    int   count;
} textbuf_t;

textbuf_t *tb_new(void);
void       tb_free(textbuf_t *tb);
int        tb_load(textbuf_t *tb, const char *path);
int        tb_save(textbuf_t *tb, const char *path);
int        tb_ensure(textbuf_t *tb, int idx);
void       tb_insert_char(textbuf_t *tb, int row, int col, char c);
void       tb_delete_char(textbuf_t *tb, int row, int col);
void       tb_break_line(textbuf_t *tb, int row, int col);
void       tb_join_line(textbuf_t *tb, int row);

#endif /* NOVA_TEXTBUF_H */
