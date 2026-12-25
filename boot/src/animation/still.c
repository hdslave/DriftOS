/* A program's own picture, still, over a loading bar: splash= in its app.ini, or splash.bmp or splash.png in its folder.
 * The key and its 800 x 480 BMP with 24 or 32 bits are from the boot contract that EMBER16 wrote; smaller ones are
 * centred, and a PNG will do. DriftOS, AGPL-3.0-only. */
#include "animation.h"
#include "../install/install.h"

#include <stdlib.h>
#include <string.h>

#define MOST_BYTES (4 << 20)

static Picture* picture;
static int drawn_permille;
static char drawn_text;

static uint32_t u32(const uint8_t* p) { return p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24; }

static Picture* bmp_decode(const uint8_t* file, size_t size)
{
    if (size < 54 || memcmp(file, "BM", 2) != 0 || u32(file + 14) < 40 || u32(file + 30) != 0)
        return NULL;
    const int bits = file[28] | file[29] << 8;
    if (bits != 24 && bits != 32)
        return NULL;
    const int32_t w = (int32_t) u32(file + 18), rows = (int32_t) u32(file + 22); /* fewer than 0 rows: the first is on top */
    if (w <= 0 || w > SCREEN_W || rows == 0 || rows > SCREEN_H || rows < -SCREEN_H)
        return NULL;
    const int h = rows < 0 ? -rows : rows;
    const size_t start = u32(file + 10), line = ((size_t) w * (size_t) bits / 8 + 3) & ~(size_t) 3;
    if (start > size || line * (size_t) h > size - start)
        return NULL;
    Picture* p = malloc(sizeof *p);
    uint32_t* px = malloc((size_t) w * (size_t) h * 4);
    if (! p || ! px)
    {
        free(p), free(px);
        return NULL;
    }
    p->w = w, p->h = h, p->px = px;
    for (int y = 0; y < h; y++)
    {
        const uint8_t* from = file + start + line * (size_t) (rows < 0 ? y : h - 1 - y);
        for (int x = 0; x < w; x++, from += bits / 8) /* a fourth byte says nothing in this format */
            *px++ = 0xff000000 | (uint32_t) from[2] << 16 | (uint32_t) from[1] << 8 | from[0];
    }
    return p;
}

static void close_still(void)
{
    picture_free(picture), picture = NULL;
}

static int open_still(const Program* p)
{
    Path path;
    size_t size = 0;
    char* file = join(path, p->dir, p->splash) == 0 ? read_text(path, MOST_BYTES, &size) : NULL;
    if (file)
        picture = ! memcmp(size > 1 ? file : "  ", "BM", 2) ? bmp_decode((const uint8_t*) file, size)
                                                            : png_decode((const uint8_t*) file, size);
    free(file);
    if (picture && (picture->w > SCREEN_W || picture->h > SCREEN_H))
        close_still();
    if (! picture)
    {
        boot_log("%s/%s is not shown: it is no BMP with 24 or 32 bits, and no PNG, of up to 800 x 480", p->dir, p->splash);
        return -1;
    }
    drawn_permille = -1;
    return 0;
}

static void draw(const Moment* m)
{
    if (m->permille == drawn_permille && *m->text == drawn_text)
        return;
    drawn_permille = m->permille, drawn_text = *m->text;
    draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
    draw_picture(picture, (SCREEN_W - picture->w) / 2, (SCREEN_H - picture->h) / 2, picture->w, picture->h);
    draw_bar(424, m->permille, m->text);
    screen_present();
}

const Animation still_animation = {open_still, draw, NULL, close_still};
