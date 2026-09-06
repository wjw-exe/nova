/* =====================================================================
 *  NovaOS -- 16x16 CJK glyph lookup
 *
 *  The table is generated at build time (tools/mkfont_cjk.py) and holds
 *  every GB2312 character.  A binary search keeps lookups cheap even
 *  though the table is thousands of entries long.
 * ===================================================================== */
#include <novaos.h>
#include "font_cjk.h"

/* Emitted by the generator: sizeof() cannot be applied to an array whose
 * length is only declared elsewhere. */
extern const int cjk_table_count;

int cjk_glyph_count(void)
{
    return cjk_table_count;
}

const uint8_t *cjk_lookup(uint32_t cp)
{
    int lo = 0, hi = cjk_glyph_count() - 1;

    if (cp > 0xFFFFu) return NULL;          /* table is BMP only          */
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        uint16_t c = cjk_codes[mid];
        if ((uint32_t)c == cp) return cjk_bits[mid];
        if ((uint32_t)c < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

int utf8_decode(const char *s, uint32_t *cp)
{
    const uint8_t *p = (const uint8_t *)s;
    uint8_t c;

    if (!s || !*s) { *cp = 0; return 0; }
    c = *p;

    if (c < 0x80u) {                                    /* 1 byte        */
        *cp = c;
        return 1;
    }
    if ((c & 0xE0u) == 0xC0u && p[1]) {                 /* 2 bytes       */
        *cp = (uint32_t)(c & 0x1Fu) << 6 |
              (uint32_t)(p[1] & 0x3Fu);
        return 2;
    }
    if ((c & 0xF0u) == 0xE0u && p[1] && p[2]) {         /* 3 bytes       */
        *cp = (uint32_t)(c & 0x0Fu) << 12 |
              (uint32_t)(p[1] & 0x3Fu) << 6 |
              (uint32_t)(p[2] & 0x3Fu);
        return 3;
    }
    if ((c & 0xF8u) == 0xF0u && p[1] && p[2] && p[3]) { /* 4 bytes       */
        *cp = (uint32_t)(c & 0x07u) << 18 |
              (uint32_t)(p[1] & 0x3Fu) << 12 |
              (uint32_t)(p[2] & 0x3Fu) << 6 |
              (uint32_t)(p[3] & 0x3Fu);
        return 4;
    }
    /* Malformed: consume one byte so the caller still advances. */
    *cp = c;
    return 1;
}

int glyph_width(uint32_t cp)
{
    if (cp < 0x80u) return FONT_W;
    if (cjk_lookup(cp)) return CJK_W;
    /* Fullwidth forms and CJK punctuation also take two cells. */
    if (cp >= 0x2E80u) return CJK_W;
    return FONT_W;
}
