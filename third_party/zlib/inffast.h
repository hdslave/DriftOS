/* inffast.h -- header to use inffast.c
 * Copyright (C) 1995-2003, 2010 Mark Adler
 * For conditions of distribution and use, see copyright notice in zlib.h
 */

/* WARNING: this file should *not* be used by applications. It is
   part of the implementation of the compression library and is
   subject to change. Applications should only use zlib.h.
 */

/* Changed for DriftOS: what inflate_fast() needs for a round of its loop (see there). */
#define INFLATE_FAST_MIN_INPUT 13
#define INFLATE_FAST_MIN_OUTPUT 259

void ZLIB_INTERNAL inflate_fast(z_streamp strm, unsigned start);
