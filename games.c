/* =====================================================================
 *  NovaOS -- applications (part 3)
 *    snake, minesweeper, paint (with BMP export), image viewer,
 *    system settings, and the file type dispatcher
 * ===================================================================== */
#include <novaos.h>
#include "gui.h"
#include "wm.h"
#include "apps.h"
#include "fs.h"
#include "net.h"

/* ==================================================================== */
/*                               snake                                  */
/* ==================================================================== */
#define SNAKE_W 24
#define SNAKE_H 18
#define SNAKE_CELL 20

typedef struct {
    int      body[SNAKE_W * SNAKE_H][2];
    int      len;
    int      dx, dy;
    int      foodx, foody;
    int      score;
    int      over;
    int      started;
    uint32_t last_move;
} snake_t;

static void snake_reset(snake_t *s)
{
    s->len = 4;
    for (int i = 0; i < s->len; i++) {
        s->body[i][0] = SNAKE_W / 2 - i;
        s->body[i][1] = SNAKE_H / 2;
    }
    s->dx = 1; s->dy = 0;
    s->score = 0;
    s->over = 0;
    s->started = 0;
    s->foodx = (int)((unsigned)rand() % SNAKE_W);
    s->foody = (int)((unsigned)rand() % SNAKE_H);
}

static void snake_step(snake_t *s)
{
    if (s->over || !s->started) return;

    int nx = s->body[0][0] + s->dx;
    int ny = s->body[0][1] + s->dy;

    if (nx < 0 || ny < 0 || nx >= SNAKE_W || ny >= SNAKE_H) { s->over = 1; return; }
    for (int i = 0; i < s->len; i++)
        if (s->body[i][0] == nx && s->body[i][1] == ny) { s->over = 1; return; }

    int grow = (nx == s->foodx && ny == s->foody);
    for (int i = s->len; i > 0; i--) {
        s->body[i][0] = s->body[i - 1][0];
        s->body[i][1] = s->body[i - 1][1];
    }
    s->body[0][0] = nx;
    s->body[0][1] = ny;

    if (grow) {
        s->len++;
        s->score += 10;
        s->foodx = (int)((unsigned)rand() % SNAKE_W);
        s->foody = (int)((unsigned)rand() % SNAKE_H);
    }
}

static void snake_draw(window_t *w)
{
    snake_t *s = w->data;

    gfx_fill(w->cx, w->cy, w->cw, w->ch, 0xFF12181C);

    /* header */
    char buf[80];
    snprintf(buf, sizeof(buf), "Score: %d", s->score);
    gfx_text(w->cx + 10, w->cy + 8, buf, C_ACCENT, 1);
    snprintf(buf, sizeof(buf), "Length: %d", s->len);
    gfx_text(w->cx + 160, w->cy + 8, buf, C_TEXT_DIM, 0);

    int ox = w->cx + 10;
    int oy = w->cy + 32;

    gfx_fill(ox, oy, SNAKE_W * SNAKE_CELL, SNAKE_H * SNAKE_CELL, 0xFF1B2228);
    gfx_rect(ox, oy, SNAKE_W * SNAKE_CELL, SNAKE_H * SNAKE_CELL, C_BORDER_LIGHT);

    for (int y = 0; y < SNAKE_H; y++)
        for (int x = 0; x < SNAKE_W; x++)
            if ((x + y) & 1)
                gfx_fill(ox + x * SNAKE_CELL, oy + y * SNAKE_CELL,
                         SNAKE_CELL, SNAKE_CELL, 0xFF1E262C);

    /* food */
    gfx_circle_fill(ox + s->foodx * SNAKE_CELL + SNAKE_CELL / 2,
                    oy + s->foody * SNAKE_CELL + SNAKE_CELL / 2,
                    SNAKE_CELL / 2 - 3, C_RED);

    /* snake */
    for (int i = 0; i < s->len; i++) {
        int x = ox + s->body[i][0] * SNAKE_CELL;
        int y = oy + s->body[i][1] * SNAKE_CELL;
        uint32_t c = (i == 0) ? 0xFF7FD87F : C_GREEN;
        if (i > 0 && (i & 1)) c = 0xFF2E9E5A;
        gfx_fill(x + 1, y + 1, SNAKE_CELL - 2, SNAKE_CELL - 2, c);
    }

    if (s->over) {
        gfx_fill_alpha(ox + 40, oy + 100, SNAKE_W * SNAKE_CELL - 80, 80,
                       C_BLACK, 200);
        gfx_rect(ox + 40, oy + 100, SNAKE_W * SNAKE_CELL - 80, 80, C_ACCENT);
        gfx_text(ox + 70, oy + 116, "游戏结束", C_WHITE, 1);
        gfx_text(ox + 58, oy + 140, "按回车键重新开始", C_TEXT_DIM, 0);
    } else if (!s->started) {
        gfx_text(ox + 30, oy + 120, "按方向键开始游戏", C_TEXT_DIM, 0);
    }
}

static void snake_event(window_t *w, event_t *e)
{
    snake_t *s = w->data;
    if (e->type != EV_KEY) return;

    if (s->over && e->key == KEY_ENTER) { snake_reset(s); win_invalidate(w); return; }

    switch (e->key) {
    case KEY_UP:    case 'w': if (s->dy != 1)  { s->dx = 0;  s->dy = -1; s->started = 1; } break;
    case KEY_DOWN:  case 's': if (s->dy != -1) { s->dx = 0;  s->dy = 1;  s->started = 1; } break;
    case KEY_LEFT:  case 'a': if (s->dx != 1)  { s->dx = -1; s->dy = 0;  s->started = 1; } break;
    case KEY_RIGHT: case 'd': if (s->dx != -1) { s->dx = 1;  s->dy = 0;  s->started = 1; } break;
    default: break;
    }
}

static void snake_destroy(window_t *w)
{
    if (w->data) kfree(w->data);
    w->data = NULL;
}

void app_snake(void)
{
    snake_t *s = kcalloc(1, sizeof(snake_t));
    if (!s) return;
    snake_reset(s);
    window_t *w = win_create("贪吃蛇", 240, 90, SNAKE_W * SNAKE_CELL + 22,
                             SNAKE_H * SNAKE_CELL + 74, WIN_DECOR);
    if (!w) { kfree(s); return; }
    w->data = s;
    w->on_draw = snake_draw;
    w->on_event = snake_event;
    w->on_destroy = snake_destroy;
}

/* ==================================================================== */
/*                            minesweeper                               */
/* ==================================================================== */
#define MINE_W 16
#define MINE_H 12
#define MINE_N 30
#define MINE_CELL 26

typedef struct {
    unsigned char mine[MINE_H][MINE_W];
    unsigned char open[MINE_H][MINE_W];
    unsigned char flag[MINE_H][MINE_W];
    int started, over, won;
    int opened;
} mine_t;

static int mine_count(mine_t *m, int x, int y)
{
    int n = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if (nx < 0 || ny < 0 || nx >= MINE_W || ny >= MINE_H) continue;
            if (m->mine[ny][nx]) n++;
        }
    return n;
}

static void mine_place(mine_t *m, int safe_x, int safe_y)
{
    memset(m->mine, 0, sizeof(m->mine));
    int placed = 0;
    while (placed < MINE_N) {
        int x = (int)((unsigned)rand() % MINE_W);
        int y = (int)((unsigned)rand() % MINE_H);
        if (m->mine[y][x]) continue;
        if (x >= safe_x - 1 && x <= safe_x + 1 &&
            y >= safe_y - 1 && y <= safe_y + 1) continue;
        m->mine[y][x] = 1;
        placed++;
    }
    m->started = 1;
}

static void mine_flood(mine_t *m, int x, int y)
{
    /* iterative flood fill through empty cells */
    static short stackx[1024], stacky[1024];
    int sp = 0;
    stackx[sp] = (short)x; stacky[sp] = (short)y; sp++;

    while (sp > 0 && sp < 1000) {
        sp--;
        int cx = stackx[sp], cy = stacky[sp];
        if (cx < 0 || cy < 0 || cx >= MINE_W || cy >= MINE_H) continue;
        if (m->open[cy][cx] || m->flag[cy][cx]) continue;
        m->open[cy][cx] = 1;
        m->opened++;
        if (mine_count(m, cx, cy) != 0) continue;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                if (!dx && !dy) continue;
                int nx = cx + dx, ny = cy + dy;
                if (nx < 0 || ny < 0 || nx >= MINE_W || ny >= MINE_H) continue;
                if (!m->open[ny][nx] && !m->flag[ny][nx]) {
                    stackx[sp] = (short)nx;
                    stacky[sp] = (short)ny;
                    sp++;
                    if (sp >= 1000) break;
                }
            }
    }
}

static void mine_reset(mine_t *m)
{
    memset(m, 0, sizeof(*m));
}

static void mine_draw(window_t *w)
{
    mine_t *m = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW_ALT);

    char buf[64];
    snprintf(buf, sizeof(buf), "Mines: %d   Cells: %d/%d", MINE_N, m->opened,
             MINE_W * MINE_H - MINE_N);
    gfx_text(w->cx + 10, w->cy + 8, buf, C_TEXT, 0);

    int ox = w->cx + 10;
    int oy = w->cy + 30;

    for (int y = 0; y < MINE_H; y++) {
        for (int x = 0; x < MINE_W; x++) {
            int px = ox + x * MINE_CELL;
            int py = oy + y * MINE_CELL;
            int hover = hit_rect(mx, my, px, py, MINE_CELL - 1, MINE_CELL - 1);

            if (m->open[y][x]) {
                gfx_fill(px, py, MINE_CELL - 1, MINE_CELL - 1, 0xFF252A2E);
                gfx_rect(px, py, MINE_CELL - 1, MINE_CELL - 1, 0xFF1A1E20);
                if (m->mine[y][x]) {
                    gfx_circle_fill(px + MINE_CELL / 2, py + MINE_CELL / 2, 5, C_RED);
                } else {
                    int n = mine_count(m, x, y);
                    if (n > 0) {
                        static const uint32_t cols[9] = {
                            0, 0xFF6FA8DC, 0xFF7FD87F, 0xFFDA4453, 0xFF8E6FD8,
                            0xFFD8A05F, 0xFF5FD8D0, 0xFFE0E0E0, 0xFFB0B0B0
                        };
                        char num[2] = { (char)('0' + n), 0 };
                        gfx_text(px + 9, py + 5, num, cols[n], 1);
                    }
                }
            } else {
                gfx_fill(px, py, MINE_CELL - 1, MINE_CELL - 1,
                         hover ? C_BUTTON_HI : C_BUTTON);
                gfx_rect(px, py, MINE_CELL - 1, MINE_CELL - 1, C_BORDER);
                if (m->flag[y][x]) {
                    gfx_fill(px + 11, py + 5, 2, 12, C_TEXT);
                    gfx_fill(px + 13, py + 5, 6, 5, C_RED);
                    gfx_fill(px + 8, py + 17, 12, 2, C_TEXT);
                }
            }
        }
    }

    if (m->over || m->won) {
        gfx_fill_alpha(ox + 60, oy + 100, MINE_W * MINE_CELL - 120, 70, C_BLACK, 210);
        gfx_rect(ox + 60, oy + 100, MINE_W * MINE_CELL - 120, 70,
                 m->won ? C_GREEN : C_RED);
        gfx_text(ox + 110, oy + 116, m->won ? "你赢了！" : "踩雷了！", C_WHITE, 1);
        gfx_text(ox + 78, oy + 138, "按回车键开新一局", C_TEXT_DIM, 0);
    }
}

static void mine_event(window_t *w, event_t *e)
{
    mine_t *m = w->data;

    if (e->type == EV_KEY && e->key == KEY_ENTER) {
        mine_reset(m);
        win_invalidate(w);
        return;
    }

    if (e->type != EV_MOUSE_DOWN) return;
    if (m->over || m->won) return;

    int ox = w->cx + 10;
    int oy = w->cy + 30;
    int x = (e->mx - ox) / MINE_CELL;
    int y = (e->my - oy) / MINE_CELL;
    if (x < 0 || y < 0 || x >= MINE_W || y >= MINE_H) return;

    if (e->button == 2) {                       /* right click: flag      */
        if (!m->open[y][x]) m->flag[y][x] = !m->flag[y][x];
        win_invalidate(w);
        return;
    }
    if (e->button != 1) return;
    if (m->flag[y][x]) return;

    if (!m->started) mine_place(m, x, y);

    if (m->mine[y][x]) {
        m->over = 1;
        for (int yy = 0; yy < MINE_H; yy++)
            for (int xx = 0; xx < MINE_W; xx++)
                if (m->mine[yy][xx]) m->open[yy][xx] = 1;
        win_invalidate(w);
        return;
    }

    mine_flood(m, x, y);

    if (m->opened >= MINE_W * MINE_H - MINE_N) {
        m->won = 1;
        for (int yy = 0; yy < MINE_H; yy++)
            for (int xx = 0; xx < MINE_W; xx++)
                if (m->mine[yy][xx]) m->flag[yy][xx] = 1;
    }
    win_invalidate(w);
}

static void mine_destroy(window_t *w)
{
    if (w->data) kfree(w->data);
    w->data = NULL;
}

void app_mines(void)
{
    mine_t *m = kcalloc(1, sizeof(mine_t));
    if (!m) return;
    window_t *w = win_create("扫雷", 200, 80,
                             MINE_W * MINE_CELL + 20,
                             MINE_H * MINE_CELL + 62, WIN_DECOR);
    if (!w) { kfree(m); return; }
    w->data = m;
    w->on_draw = mine_draw;
    w->on_event = mine_event;
    w->on_destroy = mine_destroy;
}

/* ==================================================================== */
/*                                paint                                 */
/* ==================================================================== */
static void put32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}
#define PAINT_W 520
#define PAINT_H 340

typedef struct {
    uint32_t *px;
    int       w, h;
    uint32_t  color;
    int       size;
    int       drawing;
    int       lastx, lasty;
    int       tool;                 /* 0 brush, 1 line, 2 rect, 3 fill   */
    int       startx, starty;
    int       snapshot_valid;
    uint32_t *snapshot;
} paint_t;

static const uint32_t palette[14] = {
    0xFF000000, 0xFF808080, 0xFFC0C0C0, 0xFFFFFFFF,
    0xFFDA4453, 0xFFF67400, 0xFFFDBC4B, 0xFF27AE60,
    0xFF3DAEE9, 0xFF2980B9, 0xFF9B59B6, 0xFF8E6FD8,
    0xFF7FD87F, 0xFFB8543A
};

static void paint_line_on(paint_t *p, int x0, int y0, int x1, int y1, uint32_t c)
{
    int dx = x1 - x0, dy = y1 - y0;
    int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int err = ax - ay;
    int s = p->size;

    for (int guard = 0; guard < 20000; guard++) {
        for (int yy = -s / 2; yy <= s / 2; yy++)
            for (int xx = -s / 2; xx <= s / 2; xx++) {
                int px = x0 + xx, py = y0 + yy;
                if (px >= 0 && py >= 0 && px < p->w && py < p->h)
                    p->px[py * p->w + px] = c;
            }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -ay) { err -= ay; x0 += sx; }
        if (e2 < ax)  { err += ax; y0 += sy; }
    }
}

static void paint_fill(paint_t *p, int x, int y, uint32_t c)
{
    if (x < 0 || y < 0 || x >= p->w || y >= p->h) return;
    uint32_t target = p->px[y * p->w + x];
    if (target == c) return;

    static short sx[8192], sy[8192];
    int sp = 0;
    sx[sp] = (short)x; sy[sp] = (short)y; sp++;

    while (sp > 0 && sp < 8000) {
        sp--;
        int cx = sx[sp], cy = sy[sp];
        if (cx < 0 || cy < 0 || cx >= p->w || cy >= p->h) continue;
        if (p->px[cy * p->w + cx] != target) continue;
        p->px[cy * p->w + cx] = c;

        if (cy > 0)         { sx[sp] = (short)cx; sy[sp] = (short)(cy - 1); sp++; }
        if (cy < p->h - 1)  { sx[sp] = (short)cx; sy[sp] = (short)(cy + 1); sp++; }
        if (cx > 0)         { sx[sp] = (short)(cx - 1); sy[sp] = (short)cy; sp++; }
        if (cx < p->w - 1)  { sx[sp] = (short)(cx + 1); sy[sp] = (short)cy; sp++; }
    }
}

static int bmp_save_file(const char *path, uint32_t *px, int w, int h)
{
    int stride = ((w * 3) + 3) & ~3;
    int img_bytes = stride * h;
    int total = 54 + img_bytes;
    uint8_t *buf = kmalloc((size_t)total);
    if (!buf) return 0;

    memset(buf, 0, 54);
    buf[0] = 'B'; buf[1] = 'M';
    put32_le(buf + 2, (uint32_t)total);
    put32_le(buf + 10, 54);
    put32_le(buf + 14, 40);
    put32_le(buf + 18, (uint32_t)w);
    put32_le(buf + 22, (uint32_t)h);
    buf[26] = 1; buf[28] = 24;
    put32_le(buf + 34, (uint32_t)img_bytes);

    for (int y = 0; y < h; y++) {
        uint8_t *row = buf + 54 + (size_t)(h - 1 - y) * (size_t)stride;
        for (int x = 0; x < w; x++) {
            uint32_t c = px[y * w + x];
            row[x * 3 + 0] = (uint8_t)(c & 0xFF);
            row[x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
            row[x * 3 + 2] = (uint8_t)((c >> 16) & 0xFF);
        }
    }
    int rc = fs_write_file(path, buf, total);
    kfree(buf);
    return rc >= 0;
}

static void paint_draw(window_t *w)
{
    paint_t *p = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW_ALT);

    /* canvas */
    int ox = w->cx + 10, oy = w->cy + 44;
    gfx_fill(ox - 1, oy - 1, p->w + 2, p->h + 2, C_BORDER_LIGHT);
    gfx_blit(ox, oy, p->w, p->h, p->px);

    /* toolbar: colours */
    for (int i = 0; i < 14; i++) {
        int bx = w->cx + 8 + i * 20;
        int by = w->cy + 8;
        gfx_fill(bx, by, 18, 18, palette[i]);
        gfx_rect(bx, by, 18, 18,
                 (p->color == palette[i]) ? C_ACCENT : C_BORDER);
    }

    /* tools */
    const char *tools[] = { "画笔", "直线", "矩形", "填充", "清空", "保存" };
    int tx = w->cx + 300;
    for (int i = 0; i < 6; i++) {
        int bw = gfx_text_width(tools[i], 0) + 14;
        int state = hit_rect(mx, my, tx, w->cy + 8, bw, 20) ? BTN_HOVER : BTN_NORMAL;
        if ((i < 4 && p->tool == i)) gui_button_accent(tx, w->cy + 8, bw, 20, tools[i], state);
        else gui_button(tx, w->cy + 8, bw, 20, tools[i], state);
        tx += bw + 4;
    }

    /* brush size */
    gfx_text(w->cx + 8, w->cy + p->h + 52, "画布尺寸", C_TEXT_DIM, 0);
    for (int i = 0; i < 5; i++) {
        int s = 1 << i;
        int bx = w->cx + 50 + i * 26;
        int by = w->cy + p->h + 48;
        gfx_fill(bx, by, 22, 20, (p->size == s) ? C_ACCENT : C_BUTTON);
        gfx_rect(bx, by, 22, 20, C_BORDER);
        gfx_circle_fill(bx + 11, by + 10, (s / 2) + 1,
                        (p->size == s) ? C_WHITE : C_TEXT);
    }
}

static void paint_event(window_t *w, event_t *e)
{
    paint_t *p = w->data;
    int ox = w->cx + 10, oy = w->cy + 44;

    if (e->type == EV_MOUSE_DOWN && e->button == 1) {
        /* palette */
        for (int i = 0; i < 14; i++) {
            int bx = w->cx + 8 + i * 20;
            if (hit_rect(e->mx, e->my, bx, w->cy + 8, 18, 18)) {
                p->color = palette[i];
                win_invalidate(w);
                return;
            }
        }

        /* tools */
        const char *tools[] = { "画笔", "直线", "矩形", "填充", "清空", "保存" };
        int tx = w->cx + 300;
        for (int i = 0; i < 6; i++) {
            int bw = gfx_text_width(tools[i], 0) + 14;
            if (hit_rect(e->mx, e->my, tx, w->cy + 8, bw, 20)) {
                if (i < 4) {
                    p->tool = i;
                } else if (i == 4) {
                    for (int k = 0; k < p->w * p->h; k++) p->px[k] = C_WHITE;
                } else if (i == 5) {
                    static int save_n = 1;
                    char path[64];
                    snprintf(path, sizeof(path), "/home/Pictures/painting%d.bmp", save_n++);
                    if (bmp_save_file(path, p->px, p->w, p->h)) {
                        char msg[120];
                        snprintf(msg, sizeof(msg), "已保存到 %s", path);
                        gui_message("画图", msg, "OK");
                    } else {
                        gui_message("画图", "无法保存该图片。", "OK");
                    }
                }
                win_invalidate(w);
                return;
            }
            tx += bw + 4;
        }

        /* brush size */
        for (int i = 0; i < 5; i++) {
            int bx = w->cx + 50 + i * 26;
            int by = w->cy + p->h + 48;
            if (hit_rect(e->mx, e->my, bx, by, 22, 20)) {
                p->size = 1 << i;
                win_invalidate(w);
                return;
            }
        }

        /* canvas */
        int cx = e->mx - ox, cy = e->my - oy;
        if (cx >= 0 && cy >= 0 && cx < p->w && cy < p->h) {
            if (p->tool == 0) {
                p->drawing = 1;
                p->lastx = cx; p->lasty = cy;
                paint_line_on(p, cx, cy, cx, cy, p->color);
            } else if (p->tool == 3) {
                paint_fill(p, cx, cy, p->color);
            } else {
                p->drawing = 1;
                p->startx = cx; p->starty = cy;
                p->lastx = cx; p->lasty = cy;
            }
            win_invalidate(w);
        }
        return;
    }

    if (e->type == EV_MOUSE_UP) {
        if (p->drawing && (p->tool == 1 || p->tool == 2)) {
            int cx = e->mx - ox, cy = e->my - oy;
            if (p->tool == 1) paint_line_on(p, p->startx, p->starty, cx, cy, p->color);
            else {
                int x0 = p->startx < cx ? p->startx : cx;
                int x1 = p->startx > cx ? p->startx : cx;
                int y0 = p->starty < cy ? p->starty : cy;
                int y1 = p->starty > cy ? p->starty : cy;
                for (int x = x0; x <= x1; x++) {
                    paint_line_on(p, x, y0, x, y0, p->color);
                    paint_line_on(p, x, y1, x, y1, p->color);
                }
                for (int y = y0; y <= y1; y++) {
                    paint_line_on(p, x0, y, x0, y, p->color);
                    paint_line_on(p, x1, y, x1, y, p->color);
                }
            }
            win_invalidate(w);
        }
        p->drawing = 0;
        return;
    }

    if (e->type == EV_MOUSE_MOVE && p->drawing && p->tool == 0) {
        int cx = e->mx - ox, cy = e->my - oy;
        paint_line_on(p, p->lastx, p->lasty, cx, cy, p->color);
        p->lastx = cx; p->lasty = cy;
        win_invalidate(w);
    }
}

static void paint_destroy(window_t *w)
{
    paint_t *p = w->data;
    if (p) {
        if (p->px) kfree(p->px);
        kfree(p);
    }
    w->data = NULL;
}

void app_paint(void)
{
    paint_t *p = kcalloc(1, sizeof(paint_t));
    if (!p) return;
    p->w = PAINT_W; p->h = PAINT_H;
    p->px = kmalloc((size_t)(p->w * p->h) * sizeof(uint32_t));
    if (!p->px) { kfree(p); return; }
    for (int i = 0; i < p->w * p->h; i++) p->px[i] = C_WHITE;
    p->color = 0xFF3DAEE9;
    p->size = 2;

    window_t *w = win_create("画图", 60, 40,
                             PAINT_W + 20, PAINT_H + 130, WIN_DECOR);
    if (!w) { kfree(p->px); kfree(p); return; }
    w->data = p;
    w->on_draw = paint_draw;
    w->on_event = paint_event;
    w->on_destroy = paint_destroy;
}

/* ==================================================================== */
/*                            image viewer                              */
/* ==================================================================== */
typedef struct {
    char         files[64][40];
    int          nfiles;
    int          cur;
    bmp_image_t *img;
    uint32_t    *scaled;
    int          sw, sh;
    int          zoom;             /* percent                            */
    int          ox, oy;
    int          dragging;
    int          dragx, dragy;
} viewer_t;

static void viewer_load(viewer_t *v, const char *path)
{
    if (v->img) { bmp_free(v->img); v->img = NULL; }
    v->img = bmp_load(path);
    v->zoom = 100;
    v->ox = 0; v->oy = 0;
    if (v->scaled) { kfree(v->scaled); v->scaled = NULL; }
    v->sw = v->sh = 0;
}

static void viewer_scan(viewer_t *v, const char *dir, const char *select)
{
    fs_dirent_t ents[128];
    int n = fs_list_dir(dir, ents, 128);
    v->nfiles = 0;
    for (int i = 0; i < n && v->nfiles < 64; i++) {
        int len = (int)strlen(ents[i].name);
        if (ents[i].type != 1) continue;
        if (!(len > 4 && !strcasecmp(ents[i].name + len - 4, ".bmp"))) continue;
        strncpy(v->files[v->nfiles], ents[i].name, 39);
        v->files[v->nfiles][39] = 0;
        if (select && !strcmp(ents[i].name, select)) v->cur = v->nfiles;
        v->nfiles++;
    }
}

static void viewer_draw(window_t *w)
{
    viewer_t *v = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, 0xFF14181B);

    /* toolbar */
    const char *btns[] = { "<", ">", "适应窗口", "原始大小", "+", "-", "属性" };
    int bx = w->cx + 6;
    for (int i = 0; i < 7; i++) {
        int bw = gfx_text_width(btns[i], 0) + 18;
        int state = hit_rect(mx, my, bx, w->cy + 4, bw, 22) ? BTN_HOVER : BTN_NORMAL;
        gui_button(bx, w->cy + 4, bw, 22, btns[i], state);
        bx += bw + 4;
    }

    int area_y = w->cy + 32;
    int area_h = w->ch - 32;
    gfx_fill(w->cx, area_y, w->cw, area_h, 0xFF14181B);

    if (!v->img) {
        gfx_text(w->cx + 20, area_y + 20, "尚未载入图片", C_TEXT_DIM, 0);
        return;
    }

    int iw = v->img->width * v->zoom / 100;
    int ih = v->img->height * v->zoom / 100;
    if (iw < 8) iw = 8;
    if (ih < 8) ih = 8;

    int px = w->cx + (w->cw - iw) / 2 + v->ox;
    int py = area_y + (area_h - ih) / 2 + v->oy;

    if (v->zoom == 100) {
        gfx_blit(px, py, v->img->width, v->img->height, v->img->pixels);
    } else {
        if (!v->scaled || v->sw != iw || v->sh != ih) {
            if (v->scaled) kfree(v->scaled);
            v->scaled = kmalloc((size_t)iw * (size_t)ih * sizeof(uint32_t));
            v->sw = iw;
            v->sh = ih;
            if (!v->scaled) { v->sw = v->sh = 0; return; }
            for (int y = 0; y < ih; y++) {
                int sy = y * v->img->height / ih;
                for (int x = 0; x < iw; x++) {
                    int sx = x * v->img->width / iw;
                    v->scaled[y * iw + x] = v->img->pixels[sy * v->img->width + sx];
                }
            }
        }
        gfx_blit(px, py, iw, ih, v->scaled);
    }

    char info[120];
    snprintf(info, sizeof(info), "%d x %d  (%d%%)  %d/%d",
             v->img->width, v->img->height, v->zoom,
             v->nfiles ? v->cur + 1 : 0, v->nfiles);
    gfx_text(w->cx + 6, w->cy + w->ch - 18, info, C_TEXT_DIM, 0);
    if (v->nfiles) gfx_text(w->cx + 6, w->cy + w->ch - 18 - 0, v->files[v->cur], C_TEXT, 0);
}

static void viewer_event(window_t *w, event_t *e)
{
    viewer_t *v = w->data;

    if (e->type == EV_MOUSE_DOWN && e->button == 1) {
        const char *btns[] = { "<", ">", "适应窗口", "原始大小", "+", "-", "属性" };
        int bx = w->cx + 6;
        for (int i = 0; i < 7; i++) {
            int bw = gfx_text_width(btns[i], 0) + 18;
            if (hit_rect(e->mx, e->my, bx, w->cy + 4, bw, 22)) {
                char path[128];
                switch (i) {
                case 0:
                    if (v->nfiles) {
                        v->cur = (v->cur - 1 + v->nfiles) % v->nfiles;
                        snprintf(path, sizeof(path), "/home/Pictures/%s", v->files[v->cur]);
                        viewer_load(v, path);
                    }
                    break;
                case 1:
                    if (v->nfiles) {
                        v->cur = (v->cur + 1) % v->nfiles;
                        snprintf(path, sizeof(path), "/home/Pictures/%s", v->files[v->cur]);
                        viewer_load(v, path);
                    }
                    break;
                case 2:
                    if (v->img) {
                        int zx = (w->cw - 20) * 100 / v->img->width;
                        int zy = (w->ch - 60) * 100 / v->img->height;
                        v->zoom = zx < zy ? zx : zy;
                        if (v->zoom > 400) v->zoom = 400;
                        if (v->zoom < 5) v->zoom = 5;
                        v->ox = v->oy = 0;
                    }
                    break;
                case 3: v->zoom = 100; v->ox = v->oy = 0; break;
                case 4: v->zoom += 25; if (v->zoom > 800) v->zoom = 800; break;
                case 5: v->zoom -= 25; if (v->zoom < 10) v->zoom = 10; break;
                case 6:
                    if (v->img) {
                        char msg[160];
                        snprintf(msg, sizeof(msg), "%s\n%d x %d pixels\n%s",
                                 v->files[v->cur], v->img->width, v->img->height,
                                 "/home/Pictures");
                        (void)msg;
                        gui_message("图片属性",
                                    "详细信息请看底部状态栏。", "OK");
                    }
                    break;
                }
                win_invalidate(w);
                return;
            }
            bx += bw + 4;
        }
        v->dragging = 1;
        v->dragx = e->mx;
        v->dragy = e->my;
        return;
    }

    if (e->type == EV_MOUSE_UP) { v->dragging = 0; return; }

    if (e->type == EV_MOUSE_MOVE && v->dragging) {
        v->ox += e->mx - v->dragx;
        v->oy += e->my - v->dragy;
        v->dragx = e->mx;
        v->dragy = e->my;
        win_invalidate(w);
    }
}

static void viewer_destroy(window_t *w)
{
    viewer_t *v = w->data;
    if (v) {
        if (v->img) bmp_free(v->img);
        if (v->scaled) kfree(v->scaled);
        kfree(v);
    }
    w->data = NULL;
}

void app_viewer_open(const char *path)
{
    viewer_t *v = kcalloc(1, sizeof(viewer_t));
    if (!v) return;

    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;

    char dir[200];
    if (slash && slash > path) {
        int n = (int)(slash - path);
        memcpy(dir, path, (size_t)n);
        dir[n] = 0;
    } else {
        strcpy(dir, "/home/Pictures");
    }

    viewer_scan(v, dir, base);
    viewer_load(v, path);

    window_t *w = win_create("图片查看器", 150, 60, 640, 500,
                             WIN_DECOR | WIN_RESIZE);
    if (!w) {
        if (v->img) bmp_free(v->img);
        kfree(v);
        return;
    }
    w->data = v;
    w->on_draw = viewer_draw;
    w->on_event = viewer_event;
    w->on_destroy = viewer_destroy;
    w->min_w = 320;
    w->min_h = 260;
}

void app_images(void)
{
    fs_dirent_t ents[64];
    int n = fs_list_dir("/home/Pictures", ents, 64);
    for (int i = 0; i < n; i++) {
        int len = (int)strlen(ents[i].name);
        if (ents[i].type == 1 && len > 4 && !strcasecmp(ents[i].name + len - 4, ".bmp")) {
            char path[128];
            snprintf(path, sizeof(path), "/home/Pictures/%s", ents[i].name);
            app_viewer_open(path);
            return;
        }
    }
    app_viewer_open("/usr/share/wallpaper.bmp");
}

/* ==================================================================== */
/*                          system settings                             */
/* ==================================================================== */
typedef struct {
    int tab;                       /* 0 appearance, 1 display, 2 network */
} settings_t;

static void settings_draw(window_t *w)
{
    settings_t *s = w->data;
    int mx = 0, my = 0;
    gui_mouse_pos(&mx, &my);

    gfx_fill(w->cx, w->cy, w->cw, w->ch, C_WINDOW);

    /* icon strip (KDE style) */
    const char *tabs[] = { "外观", "显示", "网络", "关于" };
    int icons[4] = { ICON_SETTINGS, ICON_MONITOR, ICON_NETWORK, ICON_ABOUT };
    int ty = w->cy + 10;
    for (int i = 0; i < 4; i++) {
        int bw = 96;
        int bx = w->cx + 12 + i * (bw + 6);
        if (i == s->tab) {
            gfx_fill(bx, ty, bw, 74, C_ACCENT);
        } else if (hit_rect(mx, my, bx, ty, bw, 74)) {
            gfx_fill_alpha(bx, ty, bw, 74, C_ACCENT, 30);
        }
        wm_draw_icon(bx + 34, ty + 6, 32, icons[i],
                     i == s->tab ? C_WHITE : C_ACCENT);
        int tw = gfx_text_width(tabs[i], 0);
        gfx_text(bx + (bw - tw) / 2, ty + 46, tabs[i],
                 i == s->tab ? C_WHITE : C_TEXT, 0);
    }
    int sep_y = w->cy + 96;
    gfx_fill(w->cx, sep_y, w->cw, 1, C_BORDER);

    int y = sep_y + 16;
    char line[180];

    if (s->tab == 0) {
        gui_panel_title(w->cx + 12, y, w->cw - 24, "桌面壁纸");
        y += 26;
        const char *walls[] = { "Breeze 渐变", "深海", "午夜",
                                "壁纸图片" };
        for (int i = 0; i < 4; i++) {
            int bx = w->cx + 16;
            int by = y + i * 32;
            int bw = 220;
            int hover = hit_rect(mx, my, bx, by, bw, 26);
            gui_button(bx, by, bw, 26, walls[i], hover ? BTN_HOVER : BTN_NORMAL);
            if (wm_wallpaper() == i) {
                wm_draw_icon(bx + bw + 10, by + 3, 20, ICON_ABOUT, C_GREEN);
                gfx_text(bx + bw + 36, by + 5, "当前", C_TEXT_DIM, 0);
            }
        }
        y += 4 * 32 + 10;
        gui_panel_title(w->cx + 12, y, w->cw - 24, "主题");
        y += 26;
        gfx_text(w->cx + 16, y, "Breeze 深色（内置）", C_TEXT, 0);
        y += 20;
        gfx_text(w->cx + 16, y, "强调色：Breeze 蓝 #3DAEE9", C_TEXT_DIM, 0);
    } else if (s->tab == 1) {
        gui_panel_title(w->cx + 12, y, w->cw - 24, "显示");
        y += 26;
        snprintf(line, sizeof(line), "分辨率：%u x %u", g_fb.width, g_fb.height);
        gfx_text(w->cx + 16, y, line, C_TEXT, 0); y += 20;
        snprintf(line, sizeof(line), "色彩深度：%u bpp（RGBX8888）", g_fb.bpp);
        gfx_text(w->cx + 16, y, line, C_TEXT, 0); y += 20;
        snprintf(line, sizeof(line), "帧缓冲区：0x%08x（%u KiB）",
                 g_fb.phys, g_fb.size / 1024u);
        gfx_text(w->cx + 16, y, line, C_TEXT, 0); y += 20;
        snprintf(line, sizeof(line), "显卡：VBE 2.0 线性帧缓冲区");
        gfx_text(w->cx + 16, y, line, C_TEXT, 0);
    } else if (s->tab == 2) {
        gui_panel_title(w->cx + 12, y, w->cw - 24, "网络");
        y += 26;
        snprintf(line, sizeof(line), "状态：%s",
                 net_link_up() ? "已连接" : "未连接");
        gfx_text(w->cx + 16, y, line, C_TEXT, 0); y += 20;
        snprintf(line, sizeof(line), "IP 地址：%s", net_ip_string());
        gfx_text(w->cx + 16, y, line, C_TEXT, 0); y += 20;
        snprintf(line, sizeof(line), "网关：%s", net_gateway_string());
        gfx_text(w->cx + 16, y, line, C_TEXT, 0); y += 20;
        snprintf(line, sizeof(line), "DNS：%s", net_dns_string());
        gfx_text(w->cx + 16, y, line, C_TEXT, 0); y += 30;

        int bx = w->cx + 16;
        int bw = gfx_text_width("续租 DHCP", 0) + 20;
        int hover = hit_rect(mx, my, bx, y, bw, 26);
        gui_button_accent(bx, y, bw, 26, "续租 DHCP",
                          hover ? BTN_HOVER : BTN_NORMAL);
    } else {
        gui_panel_title(w->cx + 12, y, w->cw - 24, "关于本系统");
        y += 26;
        gfx_text(w->cx + 16, y, "NovaOS 1.0“Breeze”", C_TEXT, 1); y += 24;
        snprintf(line, sizeof(line), "内核：nova 1.0.0（i686，32 位）");
        gfx_text(w->cx + 16, y, line, C_TEXT_DIM, 0); y += 20;
        snprintf(line, sizeof(line), "内存：%u MiB", g_boot->mem_high_kb / 1024u);
        gfx_text(w->cx + 16, y, line, C_TEXT_DIM, 0); y += 20;
        snprintf(line, sizeof(line), "已运行：%u 秒", (unsigned)(uptime_ms() / 1000u));
        gfx_text(w->cx + 16, y, line, C_TEXT_DIM, 0); y += 20;
        snprintf(line, sizeof(line), "命令行：nsh 1.0");
        gfx_text(w->cx + 16, y, line, C_TEXT_DIM, 0); y += 20;
        gfx_text(w->cx + 16, y, "从零构建：引导程序、内核、", C_TEXT_DIM, 0);
        gfx_text(w->cx + 16, y + 18, "驱动、文件系统、TCP/IP 与桌面环境。",
                 C_TEXT_DIM, 0);
    }
}

static void settings_event(window_t *w, event_t *e)
{
    settings_t *s = w->data;
    if (e->type != EV_MOUSE_DOWN || e->button != 1) return;

    const char *tabs[] = { "外观", "显示", "网络", "关于" };
    for (int i = 0; i < 4; i++) {
        int bx = w->cx + 12 + i * 102;
        if (hit_rect(e->mx, e->my, bx, w->cy + 10, 96, 74)) {
            s->tab = i;
            win_invalidate(w);
            return;
        }
    }

    if (s->tab == 0) {
        int y = w->cy + 96 + 16 + 26;
        for (int i = 0; i < 4; i++) {
            if (hit_rect(e->mx, e->my, w->cx + 16, y + i * 32, 220, 26)) {
                wm_set_wallpaper(i);
                wm_refresh_desktop();
                win_invalidate(w);
                return;
            }
        }
    } else if (s->tab == 2) {
        int y = w->cy + 96 + 16 + 26 + 4 * 20 + 30;
        int bw = gfx_text_width("续租 DHCP", 0) + 20;
        if (hit_rect(e->mx, e->my, w->cx + 16, y, bw, 26)) {
            net_dhcp_renew();
            gui_notify("DHCP 租约已续期");
            win_invalidate(w);
        }
    }
}

static void settings_destroy(window_t *w)
{
    if (w->data) kfree(w->data);
    w->data = NULL;
}

void app_settings(void)
{
    settings_t *s = kcalloc(1, sizeof(settings_t));
    if (!s) return;
    window_t *w = win_create("系统设置", 180, 60, 560, 400, WIN_DECOR);
    if (!w) { kfree(s); return; }
    w->data = s;
    w->on_draw = settings_draw;
    w->on_event = settings_event;
    w->on_destroy = settings_destroy;
}

/* ==================================================================== */
/*                     file type dispatcher                             */
/* ==================================================================== */
/* provided by sheets.c */
void sheets_open_file(const char *path);

void open_path(const char *path)
{
    if (!path) return;
    int len = (int)strlen(path);

    if (fs_is_dir(path)) {
        app_files();
        return;
    }
    if (len > 4 && !strcasecmp(path + len - 4, ".csv")) { sheets_open_file(path); return; }
    if (len > 4 && !strcasecmp(path + len - 4, ".bmp")) { app_viewer_open(path); return; }
    if (len > 5 && !strcasecmp(path + len - 5, ".html")) { app_browser_open(path); return; }
    if (len > 4 && !strcasecmp(path + len - 4, ".htm"))  { app_browser_open(path); return; }
    if (len > 4 && !strcasecmp(path + len - 4, ".url")) {
        /* a shortcut file holding a single URL */
        int sz = fs_file_size(path);
        if (sz > 0 && sz < 512) {
            char *buf = kmalloc((size_t)sz + 1);
            if (buf) {
                int n = fs_read_file(path, buf, sz);
                if (n > 0) {
                    buf[n] = 0;
                    char *nl = strchr(buf, '\n');
                    if (nl) *nl = 0;
                    if (strchr(buf, '\r')) *strchr(buf, '\r') = 0;
                    app_browser_open(buf);
                }
                kfree(buf);
            }
        }
        return;
    }
    app_editor_open(path);
}
