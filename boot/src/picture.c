/* The launcher's drawing: fills, boxes, scaled pictures and letters on one 800x480 canvas.
 * blend() is EMBER16's (src/gfx.c, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0); the rest is DriftOS's. */
#include "boot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "font.h"

uint32_t canvas[SCREEN_W * SCREEN_H];

static uint32_t blend(uint32_t dst, uint32_t src, int a) /* a 0..255 */
{
    if (a >= 255)
        return src & 0xffffff;
    if (a <= 0)
        return dst;
    uint32_t rb = (src & 0xff00ff) * (unsigned) a + (dst & 0xff00ff) * (unsigned) (255 - a) + 0x800080;
    uint32_t g = (src & 0x00ff00) * (unsigned) a + (dst & 0x00ff00) * (unsigned) (255 - a) + 0x008000;
    rb = ((rb + ((rb >> 8) & 0xff00ff)) >> 8) & 0xff00ff;
    g = ((g + ((g >> 8) & 0x00ff00)) >> 8) & 0x00ff00;
    return rb | g;
}

static void dot(int x, int y, uint32_t rgb, int a)
{
    if (x >= 0 && y >= 0 && x < SCREEN_W && y < SCREEN_H)
        canvas[y * SCREEN_W + x] = blend(canvas[y * SCREEN_W + x], rgb, a);
}

void draw_fill(int x, int y, int w, int h, uint32_t argb)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            dot(i, j, argb, (int) (argb >> 24));
}

/* A filled box with round, smoothed corners. */
void draw_box(int x, int y, int w, int h, int radius, uint32_t argb)
{
    const int alpha = (int) (argb >> 24);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
        {
            const float cx = i < radius ? (float) (radius - i) - 0.5f : i >= w - radius ? (float) (i - w + radius) + 0.5f : 0;
            const float cy = j < radius ? (float) (radius - j) - 0.5f : j >= h - radius ? (float) (j - h + radius) + 0.5f : 0;
            float cover = 1;
            if (cx > 0 && cy > 0)
                cover = (float) radius + 0.5f - sqrtf(cx * cx + cy * cy);
            if (cover > 0)
                dot(x + i, y + j, argb, cover >= 1 ? alpha : (int) ((float) alpha * cover));
        }
}

/* Each screen pixel is the average of the picture's pixels below it, or a blend of the nearest four when enlarged. */
void draw_picture(const Picture* p, int row, int rows, int x, int y, int w, int h)
{
    if (! p || rows < 1 || w <= 0 || h <= 0)
        return;
    const int ph = p->h / rows, top = row * ph;
    if (p->w == w && ph == h)
    {
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++)
            {
                const uint32_t c = p->px[(top + j) * w + i];
                dot(x + i, y + j, c, (int) (c >> 24));
            }
        return;
    }
    const float sx = (float) p->w / (float) w, sy = (float) ph / (float) h;
    const float rx = sx > 1 ? sx : 1, ry = sy > 1 ? sy : 1;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
        {
            const float mx = ((float) i + 0.5f) * sx, my = ((float) j + 0.5f) * sy;
            const float x0 = mx - rx / 2, x1 = mx + rx / 2, y0 = my - ry / 2, y1 = my + ry / 2;
            float a = 0, r = 0, g = 0, b = 0, area = 0;
            for (int v = (int) floorf(y0); (float) v < y1; v++)
            {
                const float cy = fminf(y1, (float) v + 1) - fmaxf(y0, (float) v);
                const int pv = v < 0 ? 0 : v >= ph ? ph - 1 : v;
                for (int u = (int) floorf(x0); (float) u < x1; u++)
                {
                    const float cover = cy * (fminf(x1, (float) u + 1) - fmaxf(x0, (float) u));
                    const uint32_t c = p->px[(top + pv) * p->w + (u < 0 ? 0 : u >= p->w ? p->w - 1 : u)];
                    const float ca = cover * (float) (c >> 24);
                    a += ca, area += cover;
                    r += ca * (float) (c >> 16 & 255), g += ca * (float) (c >> 8 & 255), b += ca * (float) (c & 255);
                }
            }
            if (a > 0)
                dot(x + i, y + j, (uint32_t) (r / a + 0.5f) << 16 | (uint32_t) (g / a + 0.5f) << 8 | (uint32_t) (b / a + 0.5f),
                    (int) (a / area + 0.5f));
        }
}

void picture_free(Picture* p)
{
    if (p)
        free(p->px);
    free(p);
}

/* The letter at `*s` and the step to the next one. Letters that the font lacks show as a question mark. */
static int letter(const char** s)
{
    const unsigned char c = (unsigned char) *(*s)++;
    while (c >= 0xc0 && ((unsigned char) **s & 0xc0) == 0x80)
        (*s)++;
    return c >= 0x20 && c < 0x7f ? c - 0x20 : '?' - 0x20;
}

int text_width(int font, const char* s)
{
    int w = 0;
    while (*s)
        w += font_glyphs[font][letter(&s)].advance;
    return (w + 15) / 16;
}

int text_capital(int font)
{
    return font_capitals[font];
}

void draw_text(int font, const char* s, int x, int y, int max, int align, uint32_t rgb)
{
    char line[256];
    snprintf(line, sizeof line, "%s", s);
    if (max > 0 && text_width(font, line) > max)
    {
        size_t n = strlen(line);
        do
        {
            do
                n--;
            while (n > 0 && ((unsigned char) line[n] & 0xc0) == 0x80);
            snprintf(line + n, sizeof line - n, "...");
        } while (n > 0 && text_width(font, line) > max);
    }
    const int w = text_width(font, line);
    int pen = (align == 1 ? x - w / 2 : align == 2 ? x - w : x) * 16 + 8;
    for (const char* c = line; *c;)
    {
        const int k = letter(&c);
        const unsigned char* px = font_pixels + font_glyphs[font][k].at;
        for (int n = 0, j = 0; j < font_glyphs[font][k].h; j++)
            for (int i = 0; i < font_glyphs[font][k].w; i++, n++)
            {
                const int a = n & 1 ? px[n >> 1] & 15 : px[n >> 1] >> 4;
                if (a)
                    dot(pen / 16 + font_glyphs[font][k].x + i, y + font_glyphs[font][k].y + j, rgb, a * 17);
            }
        pen += font_glyphs[font][k].advance;
    }
}

int canvas_save(const char* path)
{
    FILE* f = fopen(path, "wb");
    if (! f)
        return -1;
    fprintf(f, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
    {
        const unsigned char b[3] = {(unsigned char) (canvas[i] >> 16), (unsigned char) (canvas[i] >> 8), (unsigned char) canvas[i]};
        fwrite(b, 1, 3, f);
    }
    return fclose(f);
}
