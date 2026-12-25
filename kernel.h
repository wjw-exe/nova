/* =====================================================================
 *  NovaOS -- kernel-private shorthand header
 *
 *  fs.c and a few generated sources (genfont.py emits
 *  `#include "kernel.h"`) expect the short type names and PAGE_SIZE.
 *  Everything else lives in novaos.h; this header only adds the aliases
 *  and re-exports the core definitions, so `#include "kernel.h"` is a
 *  superset of `#include "novaos.h"`.
 * ===================================================================== */
#ifndef KERNEL_H
#define KERNEL_H

#include "novaos.h"

typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;

typedef signed char        i8;
typedef signed short       i16;
typedef signed int         i32;
typedef signed long long   i64;

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096u
#endif

#endif /* KERNEL_H */
