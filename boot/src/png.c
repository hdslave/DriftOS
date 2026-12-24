/* Minimal PNG decoder (not interlaced) on top of zlib's uncompress(). Output: straight 0xAARRGGBB pixels.
 * From EMBER16 (src/png.c, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0). DriftOS's changes: the launcher's types,
 * and checks for files that a player supplies: chunk sizes, colour type and bit depth. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "boot.h"
#include <zlib.h>

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int valid_format(int depth, int ctype)            /* the PNG standard's table, without the rest */
{
    if (ctype == 0) return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
    if (ctype == 3) return depth == 1 || depth == 2 || depth == 4 || depth == 8;
    return (ctype == 2 || ctype == 4 || ctype == 6) && (depth == 8 || depth == 16);
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : (pb <= pc) ? b : c;
}

Picture *png_decode(const uint8_t *d, size_t n)
{
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint32_t w = 0, h = 0, pal[256];
    int depth = 0, ctype = 0, npal = 0, trns_gray = -1, trns_r = -1, trns_g = -1, trns_b = -1;
    uint8_t *idat = NULL;
    size_t nidat = 0, off = 8;
    int i;
    if (n < 8 || memcmp(d, sig, 8)) return NULL;
    for (i = 0; i < 256; i++) pal[i] = 0xff000000u;
    while (off + 12 <= n) {
        uint32_t len = be32(d + off);
        const uint8_t *type = d + off + 4, *c = d + off + 8;
        if (len > n - off - 12) break;
        if (!memcmp(type, "IHDR", 4)) {
            if (len < 13) { free(idat); return NULL; }
            w = be32(c); h = be32(c + 4); depth = c[8]; ctype = c[9];
            if (c[12] || !valid_format(depth, ctype)) { free(idat); return NULL; }
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = (int)(len / 3);
            for (i = 0; i < npal && i < 256; i++) pal[i] = 0xff000000u | c[3 * i] << 16 | c[3 * i + 1] << 8 | c[3 * i + 2];
        } else if (!memcmp(type, "tRNS", 4)) {
            if (ctype == 3) for (i = 0; i < (int)len && i < 256; i++) pal[i] = (pal[i] & 0xffffff) | (uint32_t)c[i] << 24;
            else if (ctype == 0 && len >= 2) trns_gray = c[0] << 8 | c[1];
            else if (ctype == 2 && len >= 6) { trns_r = c[0] << 8 | c[1]; trns_g = c[2] << 8 | c[3]; trns_b = c[4] << 8 | c[5]; }
        } else if (!memcmp(type, "IDAT", 4)) {
            uint8_t *t = realloc(idat, nidat + len + 1); /* never 0 bytes, which would free it */
            if (!t) { free(idat); return NULL; }
            idat = t; memcpy(idat + nidat, c, len); nidat += len;
        } else if (!memcmp(type, "IEND", 4)) break;
        off += 12 + len;
    }
    if (!w || !h || !idat || w > 4096 || h > 8192) { free(idat); return NULL; }
    {
        int chans = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : 4;
        size_t bitspp = (size_t)chans * depth, stride = (w * bitspp + 7) / 8, bpp = (bitspp + 7) / 8;
        unsigned long rawlen = (unsigned long)(stride + 1) * h;
        uint8_t *raw = malloc(rawlen), *prev, *cur;
        Picture *im;
        uint32_t x, y;
        if (!raw || uncompress(raw, &rawlen, idat, nidat) != 0 || rawlen != (stride + 1) * h) { free(raw); free(idat); return NULL; }
        free(idat);
        im = malloc(sizeof *im);
        if (im && !(im->px = malloc((size_t)w * h * 4))) { free(im); im = NULL; }
        if (!im) { free(raw); return NULL; }
        im->w = (int)w; im->h = (int)h;
        for (y = 0; y < h; y++) {                                 /* unfilter in place */
            uint8_t ft = raw[y * (stride + 1)];
            cur = raw + y * (stride + 1) + 1;
            prev = y ? raw + (y - 1) * (stride + 1) + 1 : NULL;
            for (x = 0; x < stride; x++) {
                int a = x >= bpp ? cur[x - bpp] : 0, b = prev ? prev[x] : 0, c2 = (prev && x >= bpp) ? prev[x - bpp] : 0;
                switch (ft) {
                case 1: cur[x] = (uint8_t)(cur[x] + a); break;
                case 2: cur[x] = (uint8_t)(cur[x] + b); break;
                case 3: cur[x] = (uint8_t)(cur[x] + ((a + b) >> 1)); break;
                case 4: cur[x] = (uint8_t)(cur[x] + paeth(a, b, c2)); break;
                default: break;
                }
            }
            for (x = 0; x < w; x++) {
                uint32_t p;
                const uint8_t *s = cur;
                if (depth < 8) {                                  /* gray or palette, 1/2/4 bits */
                    int per = 8 / depth, v = (s[x / per] >> ((per - 1 - x % per) * depth)) & ((1 << depth) - 1);
                    if (ctype == 3) p = pal[v];
                    else { int g = v * 255 / ((1 << depth) - 1); p = 0xff000000u | g * 0x10101u; if (v == trns_gray) p = 0; }
                } else if (depth == 8) {
                    const uint8_t *q = s + x * chans;
                    switch (ctype) {
                    case 0: p = 0xff000000u | q[0] * 0x10101u; if (q[0] == trns_gray) p = 0; break;
                    case 2: p = 0xff000000u | q[0] << 16 | q[1] << 8 | q[2];
                            if (q[0] == trns_r && q[1] == trns_g && q[2] == trns_b) p = 0;
                            break;
                    case 3: p = pal[q[0]]; break;
                    case 4: p = (uint32_t)q[1] << 24 | q[0] * 0x10101u; break;
                    default: p = (uint32_t)q[3] << 24 | q[0] << 16 | q[1] << 8 | q[2]; break;
                    }
                } else {                                          /* 16-bit: take the high bytes */
                    const uint8_t *q = s + x * chans * 2;
                    switch (ctype) {
                    case 0: p = 0xff000000u | q[0] * 0x10101u; break;
                    case 2: p = 0xff000000u | q[0] << 16 | q[2] << 8 | q[4]; break;
                    case 4: p = (uint32_t)q[2] << 24 | q[0] * 0x10101u; break;
                    default: p = (uint32_t)q[6] << 24 | q[0] << 16 | q[2] << 8 | q[4]; break;
                    }
                }
                im->px[y * w + x] = p;
            }
        }
        free(raw);
        return im;
    }
}

Picture *png_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    uint8_t *d;
    Picture *im;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 16 * 1024 * 1024) { fclose(f); return NULL; }
    d = malloc((size_t)n);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return NULL; }
    fclose(f);
    im = png_decode(d, (size_t)n);
    free(d);
    return im;
}
