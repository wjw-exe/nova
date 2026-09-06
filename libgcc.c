/* =====================================================================
 *  NovaOS -- minimal compiler runtime (libgcc replacements)
 *
 *  The kernel is freestanding, so the 64-bit arithmetic helpers that
 *  GCC emits calls for have to be supplied here.
 * ===================================================================== */
#include <novaos.h>

/* ------------------------------------------------------ unsigned 64-bit */
uint64_t __udivdi3(uint64_t num, uint64_t den)
{
    if (den == 0) return 0;
    if (num == 0) return 0;

    /* both operands fit in 32 bits: use the hardware divider */
    if ((num >> 32) == 0 && (den >> 32) == 0)
        return (uint64_t)((uint32_t)num / (uint32_t)den);
    if (num < den) return 0;
    if (num == den) return 1;

    /* restoring binary long division */
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1u);
        if (r >= den) {
            r -= den;
            q |= ((uint64_t)1 << i);
        }
    }
    return q;
}

uint64_t __umoddi3(uint64_t num, uint64_t den)
{
    if (den == 0) return 0;
    if ((num >> 32) == 0 && (den >> 32) == 0)
        return (uint64_t)((uint32_t)num % (uint32_t)den);
    return num - __udivdi3(num, den) * den;
}

/* -------------------------------------------------------- signed 64-bit */
int64_t __divdi3(int64_t a, int64_t b)
{
    int neg = 0;
    uint64_t ua, ub, uq;

    if (b == 0) return 0;
    if (a < 0) { ua = (uint64_t)(-(a + 1)) + 1u; neg = !neg; }
    else ua = (uint64_t)a;
    if (b < 0) { ub = (uint64_t)(-(b + 1)) + 1u; neg = !neg; }
    else ub = (uint64_t)b;

    uq = __udivdi3(ua, ub);
    return neg ? -(int64_t)uq : (int64_t)uq;
}

int64_t __moddi3(int64_t a, int64_t b)
{
    return (int64_t)((uint64_t)a - (uint64_t)__divdi3(a, b) * (uint64_t)b);
}

/* -------------------------------------------------------- 64-bit shifts */
uint64_t __ashldi3(uint64_t v, int n)
{
    return n < 0 ? (v >> (-n)) : (v << n);
}

uint64_t __lshrdi3(uint64_t v, int n)
{
    return n < 0 ? (v << (-n)) : (v >> n);
}

int64_t __ashrdi3(int64_t v, int n)
{
    return n < 0 ? (v << (-n)) : (v >> n);
}
