/* =====================================================================
 *  NovaOS -- text buffer shared by the editor and the help viewer
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "textbuf.h"
#include "fs.h"


textbuf_t *tb_new(void)
{
    textbuf_t *tb = kcalloc(1, sizeof(textbuf_t));
    if (!tb) return NULL;
    tb->lines[0] = kcalloc(1, TB_LINE_MAX);
    if (!tb->lines[0]) { kfree(tb); return NULL; }
    tb->count = 1;
    return tb;
}

void tb_free(textbuf_t *tb)
{
    if (!tb) return;
    for (int i = 0; i < tb->count; i++)
        if (tb->lines[i]) kfree(tb->lines[i]);
    kfree(tb);
}

int tb_ensure(textbuf_t *tb, int idx)
{
    if (idx < 0 || idx >= TB_MAX_LINES) return 0;
    for (int i = tb->count; i <= idx; i++) {
        tb->lines[i] = kcalloc(1, TB_LINE_MAX);
        if (!tb->lines[i]) return 0;
        tb->count = i + 1;
    }
    return 1;
}

int tb_load(textbuf_t *tb, const char *path)
{
    int size = fs_file_size(path);
    if (size <= 0) return 0;
    char *raw = kmalloc((size_t)size + 1);
    if (!raw) return 0;
    int n = fs_read_file(path, raw, size);
    raw[n < 0 ? 0 : n] = 0;

    for (int i = 0; i < tb->count; i++) if (tb->lines[i]) kfree(tb->lines[i]);
    tb->count = 0;

    int line = 0, col = 0;
    tb_ensure(tb, 0);
    for (int i = 0; i < n && line < TB_MAX_LINES - 1; i++) {
        if (raw[i] == '\r') continue;
        if (raw[i] == '\n') {
            tb_ensure(tb, line + 1);
            line++;
            col = 0;
            continue;
        }
        if (col < TB_LINE_MAX - 1) tb->lines[line][col++] = raw[i];
    }
    kfree(raw);
    return 1;
}

int tb_save(textbuf_t *tb, const char *path)
{
    /* measure */
    int total = 0;
    for (int i = 0; i < tb->count; i++)
        total += (int)strlen(tb->lines[i]) + 1;

    char *out = kmalloc((size_t)total + 2);
    if (!out) return 0;
    int p = 0;
    for (int i = 0; i < tb->count; i++) {
        int l = (int)strlen(tb->lines[i]);
        memcpy(out + p, tb->lines[i], (size_t)l);
        p += l;
        out[p++] = '\n';
    }
    out[p] = 0;
    int rc = fs_write_file(path, out, p);
    kfree(out);
    return rc >= 0;
}

void tb_insert_char(textbuf_t *tb, int row, int col, char c)
{
    if (!tb_ensure(tb, row)) return;
    char *l = tb->lines[row];
    int len = (int)strlen(l);
    if (len >= TB_LINE_MAX - 2 || col < 0 || col > len) return;
    memmove(l + col + 1, l + col, (size_t)(len - col + 1));
    l[col] = c;
}

void tb_delete_char(textbuf_t *tb, int row, int col)
{
    if (row < 0 || row >= tb->count) return;
    char *l = tb->lines[row];
    int len = (int)strlen(l);
    if (col < 0 || col >= len) return;
    memmove(l + col, l + col + 1, (size_t)(len - col));
}

void tb_break_line(textbuf_t *tb, int row, int col)
{
    if (!tb_ensure(tb, row + 1)) return;
    /* shift lines down */
    for (int i = tb->count; i > row + 1; i--) {
        if (!tb->lines[i]) continue;
        memcpy(tb->lines[i], tb->lines[i - 1], TB_LINE_MAX);
    }
    char *cur = tb->lines[row];
    char *next = tb->lines[row + 1];
    int len = (int)strlen(cur);
    if (col < 0) col = 0;
    if (col > len) col = len;
    /* move the tail into the new line */
    int tail = len - col;
    memmove(next + 0, cur + col, (size_t)tail);
    next[tail] = 0;
    /* pad the new line to full length so the shift logic stays simple */
    memset(next + tail, 0, (size_t)(TB_LINE_MAX - tail));
    cur[col] = 0;
    memset(cur + col, 0, (size_t)(TB_LINE_MAX - col));
    tb->count++;
}

void tb_join_line(textbuf_t *tb, int row)
{
    if (row <= 0 || row >= tb->count) return;
    char *cur = tb->lines[row - 1];
    char *nxt = tb->lines[row];
    int cl = (int)strlen(cur);
    int nl = (int)strlen(nxt);
    int take = (TB_LINE_MAX - 1 - cl) < nl ? (TB_LINE_MAX - 1 - cl) : nl;
    if (take > 0) memcpy(cur + cl, nxt, (size_t)take);
    cur[cl + take] = 0;
    for (int i = row; i < tb->count - 1; i++)
        memcpy(tb->lines[i], tb->lines[i + 1], TB_LINE_MAX);
    tb->count--;
    if (tb->count < 1) tb->count = 1;
    memset(tb->lines[tb->count], 0, TB_LINE_MAX);
}
