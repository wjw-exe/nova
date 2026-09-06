/* =====================================================================
 *  NovaOS -- framebuffer graphics, bitmap text, BMP decoding
 * ===================================================================== */
#include <novaos.h>
#include "font_cjk.h"

fb_t g_fb = { 0 };

int fb_init(void)
{
    if (!g_boot || g_boot->fb_addr == 0 || g_boot->fb_bpp != 32) {
        g_fb.present = 0;
        return 0;
    }
    g_fb.phys   = g_boot->fb_addr;
    g_fb.addr   = (uint32_t *)g_boot->fb_addr;   /* identity mapped        */
    g_fb.pitch  = g_boot->fb_pitch;
    g_fb.width  = g_boot->fb_width;
    g_fb.height = g_boot->fb_height;
    g_fb.bpp    = g_boot->fb_bpp;
    g_fb.size   = g_fb.pitch * g_fb.height;
    g_fb.present = 1;
    return 1;
}

/* ------------------------------------------------------------ helpers */
static inline uint32_t mix(uint32_t dst, uint32_t src, uint8_t alpha)
{
    if (alpha >= 255) return src;
    if (alpha == 0)   return dst;
    uint32_t ia = 255u - alpha;
    uint32_t r = (((src >> 16) & 0xFF) * alpha + ((dst >> 16) & 0xFF) * ia) / 255u;
    uint32_t g = (((src >> 8) & 0xFF) * alpha + ((dst >> 8) & 0xFF) * ia) / 255u;
    uint32_t b = ((src & 0xFF) * alpha + (dst & 0xFF) * ia) / 255u;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

uint32_t fb_blend(uint32_t dst, uint32_t src, uint8_t alpha)
{
    return mix(dst, src, alpha);
}

/* ------------------------------------------------------------ drawing */
void fb_putpixel(int x, int y, uint32_t color)
{
    if (!g_fb.present) return;
    if (x < 0 || y < 0 || (uint32_t)x >= g_fb.width || (uint32_t)y >= g_fb.height) return;
    g_fb.addr[(uint32_t)y * (g_fb.pitch / 4) + (uint32_t)x] = color;
}

uint32_t fb_getpixel(int x, int y)
{
    if (!g_fb.present) return 0;
    if (x < 0 || y < 0 || (uint32_t)x >= g_fb.width || (uint32_t)y >= g_fb.height) return 0;
    return g_fb.addr[(uint32_t)y * (g_fb.pitch / 4) + (uint32_t)x];
}

void fb_clear(uint32_t color)
{
    if (!g_fb.present) return;
    uint32_t *p = g_fb.addr;
    uint32_t n = g_fb.pitch / 4 * g_fb.height;
    while (n--) *p++ = color;
}

void fb_fill_rect(int x, int y, int w, int h, uint32_t color)
{
    if (!g_fb.present || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w, y1 = y + h;
    if (x1 > (int)g_fb.width)  x1 = (int)g_fb.width;
    if (y1 > (int)g_fb.height) y1 = (int)g_fb.height;
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t stride = g_fb.pitch / 4;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = g_fb.addr + (uint32_t)yy * stride;
        for (int xx = x0; xx < x1; xx++) row[xx] = color;
    }
}

void fb_fill_rect_alpha(int x, int y, int w, int h, uint32_t color, uint8_t alpha)
{
    if (!g_fb.present || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w, y1 = y + h;
    if (x1 > (int)g_fb.width)  x1 = (int)g_fb.width;
    if (y1 > (int)g_fb.height) y1 = (int)g_fb.height;
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t stride = g_fb.pitch / 4;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = g_fb.addr + (uint32_t)yy * stride;
        for (int xx = x0; xx < x1; xx++) row[xx] = mix(row[xx], color, alpha);
    }
}

void fb_rect(int x, int y, int w, int h, uint32_t color)
{
    fb_fill_rect(x, y, w, 1, color);
    fb_fill_rect(x, y + h - 1, w, 1, color);
    fb_fill_rect(x, y, 1, h, color);
    fb_fill_rect(x + w - 1, y, 1, h, color);
}

void fb_line(int x0, int y0, int x1, int y1, uint32_t color)
{
    int dx = x1 - x0, dy = y1 - y0;
    int sx = dx < 0 ? -1 : 1;
    int sy = dy < 0 ? -1 : 1;
    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    int err = ax - ay;

    for (;;) {
        fb_putpixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -ay) { err -= ay; x0 += sx; }
        if (e2 < ax)  { err += ax; y0 += sy; }
    }
}

void fb_circle(int cx, int cy, int r, uint32_t color)
{
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        fb_putpixel(cx + x, cy + y, color);
        fb_putpixel(cx + y, cy + x, color);
        fb_putpixel(cx - y, cy + x, color);
        fb_putpixel(cx - x, cy + y, color);
        fb_putpixel(cx - x, cy - y, color);
        fb_putpixel(cx - y, cy - x, color);
        fb_putpixel(cx + y, cy - x, color);
        fb_putpixel(cx + x, cy - y, color);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x) + 1; }
    }
}

void fb_circle_fill(int cx, int cy, int r, uint32_t color)
{
    for (int y = -r; y <= r; y++) {
        int dx = r * r - y * y;
        if (dx < 0) continue;
        int span = 0;
        while (span * span <= dx) span++;
        fb_fill_rect(cx - span, cy + y, span * 2, 1, color);
    }
}

void fb_vgradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    if (h <= 0) return;
    uint8_t tr = (uint8_t)((top >> 16) & 0xFF), tg = (uint8_t)((top >> 8) & 0xFF), tb = (uint8_t)(top & 0xFF);
    uint8_t br = (uint8_t)((bottom >> 16) & 0xFF), bg = (uint8_t)((bottom >> 8) & 0xFF), bb = (uint8_t)(bottom & 0xFF);
    for (int i = 0; i < h; i++) {
        int t = (h == 1) ? 0 : (i * 255) / (h - 1);
        uint8_t r = (uint8_t)((tr * (255 - t) + br * t) / 255);
        uint8_t g = (uint8_t)((tg * (255 - t) + bg * t) / 255);
        uint8_t b = (uint8_t)((tb * (255 - t) + bb * t) / 255);
        fb_fill_rect(x, y + i, w, 1, RGB(r, g, b));
    }
}

void fb_blit(int x, int y, int w, int h, const uint32_t *src)
{
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++)
            fb_putpixel(x + xx, y + yy, src[yy * w + xx]);
}

/* ---------------------------------------------------------- text output */
int fb_text_width(const char *s, int scale)
{
    int w = 0;
    if (scale < 1) scale = 1;
    if (!s) return 0;
    while (*s) {
        uint32_t cp = 0;
        int adv = utf8_decode(s, &cp);
        if (adv <= 0) break;
        w += glyph_width(cp);
        s += adv;
    }
    return w * scale;
}

static void draw_glyph(int x, int y, char c, uint32_t color, int scale, int bold)
{
    const uint8_t *g = (bold ? font_bold : font_regular)[(uint8_t)c];
    if (scale <= 1) {
        for (int yy = 0; yy < FONT_H; yy++) {
            uint8_t row = g[yy];
            for (int xx = 0; xx < FONT_W; xx++) {
                if (row & (0x80 >> xx)) fb_putpixel(x + xx, y + yy, color);
            }
        }
    } else {
        for (int yy = 0; yy < FONT_H; yy++) {
            uint8_t row = g[yy];
            for (int xx = 0; xx < FONT_W; xx++) {
                if (row & (0x80 >> xx))
                    fb_fill_rect(x + xx * scale, y + yy * scale, scale, scale, color);
            }
        }
    }
}

/* Draw one code point.  ASCII keeps the 8x16 table; anything else is
 * looked up in the 16x16 CJK table.  Both are 16 pixels tall, so Latin
 * and Chinese sit on the same baseline. */
static void draw_glyph_u(int x, int y, uint32_t cp, uint32_t color,
                         int scale, int bold)
{
    if (cp < 0x80u) {
        draw_glyph(x, y, (char)cp, color, scale, bold);
        return;
    }
    {
        const uint8_t *g = cjk_lookup(cp);
        if (!g) return;                     /* not in the table           */
        for (int yy = 0; yy < CJK_H; yy++) {
            uint16_t row = (uint16_t)(((uint16_t)g[yy * 2] << 8) | g[yy * 2 + 1]);
            for (int xx = 0; xx < CJK_W; xx++) {
                if (!(row & (uint16_t)(0x8000u >> xx))) continue;
                if (scale <= 1) fb_putpixel(x + xx, y + yy, color);
                else fb_fill_rect(x + xx * scale, y + yy * scale, scale, scale, color);
            }
        }
    }
}

void fb_draw_char(int x, int y, char c, uint32_t color, int scale, int bold)
{
    if (!g_fb.present) return;
    if (scale < 1) scale = 1;
    draw_glyph(x, y, c, color, scale, bold);
}

void fb_draw_text(int x, int y, const char *s, uint32_t color, int scale, int bold)
{
    if (!g_fb.present || !s) return;
    if (scale < 1) scale = 1;
    {
        int cx = x;
        while (*s) {
            uint32_t cp = 0;
            int adv = utf8_decode(s, &cp);
            if (adv <= 0) break;
            draw_glyph_u(cx, y, cp, color, scale, bold);
            cx += glyph_width(cp) * scale;
            s += adv;
        }
    }
}

/* Clipped variant, and the one the GUI actually uses. */
static void draw_glyph_clipped_u(int x, int y, uint32_t cp, uint32_t color,
                                 int scale, int bold,
                                 int clip_x, int clip_y, int clip_x1, int clip_y1)
{
    int gw, gh, gwpx;

    if (cp < 0x80u) {
        const uint8_t *g = (bold ? font_bold : font_regular)[cp & 0xFF];
        gw = FONT_W; gh = FONT_H; gwpx = FONT_W * scale;
        if (x + gwpx <= clip_x || x >= clip_x1) return;

        for (int yy = 0; yy < gh; yy++) {
            int py = y + yy * scale;
            if (py + scale <= clip_y || py >= clip_y1) continue;
            {
                uint8_t row = g[yy];
                for (int xx = 0; xx < gw; xx++) {
                    if (!(row & (0x80 >> xx))) continue;
                    int px = x + xx * scale;
                    if (px + scale <= clip_x || px >= clip_x1) continue;
                    if (scale == 1) {
                        if (px >= clip_x && px < clip_x1 && py >= clip_y && py < clip_y1)
                            fb_putpixel(px, py, color);
                    } else {
                        for (int sy = 0; sy < scale; sy++)
                            for (int sx = 0; sx < scale; sx++) {
                                int fx = px + sx, fy = py + sy;
                                if (fx >= clip_x && fx < clip_x1 && fy >= clip_y && fy < clip_y1)
                                    fb_putpixel(fx, fy, color);
                            }
                    }
                }
            }
        }
        return;
    }

    {
        const uint8_t *g = cjk_lookup(cp);
        if (!g) return;
        gw = CJK_W; gh = CJK_H; gwpx = CJK_W * scale;
        if (x + gwpx <= clip_x || x >= clip_x1) return;

        for (int yy = 0; yy < gh; yy++) {
            int py = y + yy * scale;
            if (py + scale <= clip_y || py >= clip_y1) continue;
            {
                uint16_t row = (uint16_t)(((uint16_t)g[yy * 2] << 8) | g[yy * 2 + 1]);
                for (int xx = 0; xx < gw; xx++) {
                    if (!(row & (uint16_t)(0x8000u >> xx))) continue;
                    int px = x + xx * scale;
                    if (px + scale <= clip_x || px >= clip_x1) continue;
                    if (scale == 1) {
                        if (px >= clip_x && px < clip_x1 && py >= clip_y && py < clip_y1)
                            fb_putpixel(px, py, color);
                    } else {
                        for (int sy = 0; sy < scale; sy++)
                            for (int sx = 0; sx < scale; sx++) {
                                int fx = px + sx, fy = py + sy;
                                if (fx >= clip_x && fx < clip_x1 && fy >= clip_y && fy < clip_y1)
                                    fb_putpixel(fx, fy, color);
                            }
                    }
                }
            }
        }
    }
}

void fb_draw_text_clipped(int x, int y, const char *s, uint32_t color, int scale, int bold,
                          int clip_x, int clip_y, int clip_w, int clip_h)
{
    if (!g_fb.present || !s) return;
    if (scale < 1) scale = 1;
    {
        int clip_x1 = clip_x + clip_w;
        int clip_y1 = clip_y + clip_h;
        int cx = x;

        while (*s) {
            uint32_t cp = 0;
            int adv = utf8_decode(s, &cp);
            if (adv <= 0) break;
            if (cx < clip_x1 && cx + glyph_width(cp) * scale > clip_x)
                draw_glyph_clipped_u(cx, y, cp, color, scale, bold,
                                     clip_x, clip_y, clip_x1, clip_y1);
            cx += glyph_width(cp) * scale;
            s += adv;
            if (cx >= clip_x1) break;       /* everything after is off screen */
        }
    }
}

/* ----------------------------------------------------------------- BMP */
struct bmp_header {
    uint16_t type;
    uint32_t size;
    uint16_t res1, res2;
    uint32_t offset;
    uint32_t dib_size;
    int32_t  width;
    int32_t  height;
    uint16_t planes;
    uint16_t bpp;
    uint32_t compression;
    uint32_t image_size;
    int32_t  xppm, yppm;
    uint32_t colors;
    uint32_t important_colors;
} PACKED;

bmp_image_t *bmp_from_memory(const void *data, int size)
{
    const uint8_t *p = data;
    struct bmp_header h;

    if (!data || size < (int)sizeof(struct bmp_header)) return NULL;
    memcpy(&h, p, sizeof(h));

    if (h.type != 0x4D42) return NULL;
    if (h.bpp != 24 && h.bpp != 32) return NULL;
    if (h.compression != 0) return NULL;

    int flip = h.height > 0;                 /* positive height = bottom-up */
    int hgt = h.height < 0 ? -h.height : h.height;
    int wid = h.width;
    if (wid <= 0 || hgt <= 0) return NULL;
    if (wid > 4096 || hgt > 4096) return NULL;

    int bytes_pp = h.bpp / 8;
    int src_stride = ((wid * bytes_pp) + 3) & ~3;

    bmp_image_t *img = kmalloc(sizeof(bmp_image_t));
    if (!img) return NULL;
    img->width = wid;
    img->height = hgt;
    img->pixels = kmalloc((size_t)wid * (size_t)hgt * sizeof(uint32_t));
    if (!img->pixels) { kfree(img); return NULL; }

    const uint8_t *pix = p + h.offset;
    for (int y = 0; y < hgt; y++) {
        int src_y = flip ? (hgt - 1 - y) : y;
        const uint8_t *row = pix + (size_t)src_y * (size_t)src_stride;
        uint32_t *dst = img->pixels + (size_t)y * (size_t)wid;
        for (int x = 0; x < wid; x++) {
            const uint8_t *q = row + (size_t)x * (size_t)bytes_pp;
            dst[x] = RGB(q[2], q[1], q[0]);
        }
    }
    return img;
}

bmp_image_t *bmp_load(const char *path)
{
    int size = fs_file_size(path);
    if (size <= 0) return NULL;
    uint8_t *buf = kmalloc((size_t)size);
    if (!buf) return NULL;
    int n = fs_read_file(path, buf, size);
    bmp_image_t *img = NULL;
    if (n > 0) img = bmp_from_memory(buf, n);
    kfree(buf);
    return img;
}

void bmp_free(bmp_image_t *img)
{
    if (!img) return;
    if (img->pixels) kfree(img->pixels);
    kfree(img);
}

void bmp_draw(int x, int y, bmp_image_t *img)
{
    if (!img || !g_fb.present) return;
    for (int yy = 0; yy < img->height; yy++) {
        for (int xx = 0; xx < img->width; xx++) {
            uint32_t c = img->pixels[yy * img->width + xx];
            if (c) fb_putpixel(x + xx, y + yy, c);
        }
    }
}

void bmp_draw_scaled(int x, int y, int w, int h, bmp_image_t *img)
{
    if (!img || !g_fb.present || w <= 0 || h <= 0) return;
    for (int yy = 0; yy < h; yy++) {
        int sy = yy * img->height / h;
        for (int xx = 0; xx < w; xx++) {
            int sx = xx * img->width / w;
            uint32_t c = img->pixels[sy * img->width + sx];
            fb_putpixel(x + xx, y + yy, c);
        }
    }
}
