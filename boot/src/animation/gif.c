/* A program's own start animation: animation.gif in its folder, played in a loop over the loading bar. It is read frame
 * by frame, because an SP-16 has no memory for all of them. Anybody may have made the file, so nothing in it is trusted.
 * DriftOS, AGPL-3.0-only. */
#include "animation.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOST_BYTES (4 * 1024 * 1024)

static uint8_t* file;
static size_t size, at, first_block;
static uint32_t colours[256];
static Picture picture, saved; /* `saved`: what was under a frame that is to be taken away again */
static double next;            /* the age at which the next frame is due */
static int due_away;           /* how the frame on the picture goes: 2 cleared, 3 what was there before */
static int left, top, width, height; /* where that frame is */
static int drawn_permille;

static int u16(size_t i)
{
    return file[i] | file[i + 1] << 8;
}

static int palette(uint32_t* to, int count)
{
    if (at + (size_t) count * 3 > size)
        return -1;
    memset(to, 0, 256 * sizeof *to);
    for (int i = 0; i < count; i++, at += 3)
        to[i] = 0xff000000u | (uint32_t) file[at] << 16 | (uint32_t) file[at + 1] << 8 | file[at + 2];
    return 0;
}

/* The pixels of a frame, compressed with LZW in blocks of up to 255 bytes. They end where the frame does, or early. */
static int pixels(const uint32_t* palette_now, int transparent, int interlaced)
{
    static uint16_t before[4096];
    static uint8_t last[4096], stack[4097];
    static const int from[] = {0, 4, 2, 1}, steps[] = {8, 8, 4, 2};
    if (at >= size || file[at] < 1 || file[at] > 11)
        return -1;
    const int least = file[at++], clear = 1 << least, end = clear + 1;
    int bits = least + 1, next_code = clear + 2, previous = -1, first = 0;
    int x = 0, y = 0, pass = 0, lines = 0, have = 0, block = 0, over = 0;
    uint32_t hold = 0;
    for (int i = 0; i < clear; i++)
        last[i] = (uint8_t) i;
    while (! over)
    {
        while (have < bits && ! over)
        {
            if (block == 0 && (at >= size || (block = file[at++]) == 0))
            {
                over = 1;
                break;
            }
            if (at >= size)
                return -1;
            hold |= (uint32_t) file[at++] << have, have += 8, block--;
        }
        if (over)
            return lines == height ? 0 : -1; /* the blocks ended: with a whole frame that is fine */
        int code = (int) (hold & ((1u << bits) - 1)), depth = 0;
        hold >>= bits, have -= bits;
        if (code == clear)
        {
            bits = least + 1, next_code = clear + 2, previous = -1;
            continue;
        }
        if (code == end)
            break;
        if (code > next_code || (code == next_code && previous < 0) || (previous < 0 && code >= clear))
            return -1;
        const int now = code;
        if (code == next_code) /* the code that is just being made */
            stack[depth++] = (uint8_t) first, code = previous;
        while (code >= clear)
            stack[depth++] = last[code], code = before[code];
        first = last[code];
        stack[depth++] = (uint8_t) first;
        if (previous >= 0 && next_code < 4096)
        {
            before[next_code] = (uint16_t) previous, last[next_code] = (uint8_t) first;
            if (++next_code == 1 << bits && bits < 12)
                bits++;
        }
        previous = now;
        while (depth && lines < height)
        {
            const int index = stack[--depth];
            if (index != transparent)
                picture.px[(top + y) * picture.w + left + x] = palette_now[index];
            if (++x < width)
                continue;
            x = 0, lines++;
            y += interlaced ? steps[pass] : 1;
            while (interlaced && y >= height && pass < 3)
                y = from[++pass];
        }
    }
    while (block > 0 || (at < size && file[at])) /* what is left of the blocks */
    {
        at += (size_t) block;
        block = 0;
        if (at < size && file[at])
            at += (size_t) file[at] + 1;
    }
    at++;
    return lines == height ? 0 : -1;
}

/* The next frame. Its time in seconds, 0 at the end of the file or of what can be read. */
static double next_frame(void)
{
    static uint32_t own[256];
    int transparent = -1, away = 0, hundredths = 10;
    while (at < size && file[at] != ';')
    {
        const int kind = file[at++];
        if (kind == '!' && at + 7 < size && file[at] == 0xf9 && file[at + 1] == 4) /* about the frame that follows */
        {
            away = file[at + 2] >> 2 & 7;
            hundredths = u16(at + 3) > 1 ? u16(at + 3) : 10; /* as browsers do */
            transparent = file[at + 2] & 1 ? file[at + 5] : -1;
        }
        if (kind == '!')
        {
            for (at++; at < size && file[at];)
                at += (size_t) file[at] + 1;
            at++;
            continue;
        }
        if (kind != ',' || at + 9 > size)
            return 0;
        for (int row = due_away >= 2 ? 0 : height; row < height; row++)
        {
            uint32_t* to = picture.px + (top + row) * picture.w + left;
            if (due_away == 3)
                memcpy(to, saved.px + (top + row) * picture.w + left, (size_t) width * 4);
            else
                memset(to, 0, (size_t) width * 4);
        }
        due_away = 0;
        left = u16(at), top = u16(at + 2), width = u16(at + 4), height = u16(at + 6);
        const int flags = file[at + 8];
        at += 9;
        if (! width || ! height || left + width > picture.w || top + height > picture.h ||
            (flags & 0x80 && palette(own, 2 << (flags & 7)) != 0))
            return width = height = 0;
        if (away == 3)
            memcpy(saved.px, picture.px, (size_t) picture.w * (size_t) picture.h * 4);
        if (pixels(flags & 0x80 ? own : colours, transparent, flags & 0x40) != 0)
            return width = height = 0;
        due_away = away;
        return hundredths / 100.0;
    }
    return 0;
}

static void rewind_file(void)
{
    at = first_block, due_away = width = height = 0;
    memset(picture.px, 0, (size_t) picture.w * (size_t) picture.h * 4);
}

static void close_gif(void)
{
    free(file), free(picture.px), free(saved.px);
    file = NULL, picture.px = saved.px = NULL;
}

static int open_gif(const Program* p)
{
    char path[PATH_LEN];
    if (snprintf(path, sizeof path, "%s/animation.gif", p->dir) >= (int) sizeof path)
        return -1;
    FILE* f = fopen(path, "rb");
    if (! f)
        return -1;
    file = malloc(MOST_BYTES + 1);
    size = file ? fread(file, 1, MOST_BYTES + 1, f) : 0;
    fclose(f);
    const char* why = "it is no GIF";
    if (size > MOST_BYTES)
        why = "it is larger than 4 MB";
    else if (size > 13 && (! memcmp(file, "GIF87a", 6) || ! memcmp(file, "GIF89a", 6)))
    {
        const int flags = file[10];
        picture.w = u16(6), picture.h = u16(8), at = 13;
        why = "it is larger than the screen, 800 x 480";
        if (picture.w > 0 && picture.h > 0 && picture.w <= SCREEN_W && picture.h <= SCREEN_H)
        {
            const size_t bytes = (size_t) picture.w * (size_t) picture.h * 4;
            picture.px = malloc(bytes), saved.px = malloc(bytes);
            why = "its first frame is damaged";
            if (picture.px && saved.px && (! (flags & 0x80) || palette(colours, 2 << (flags & 7)) == 0))
            {
                first_block = at;
                rewind_file();
                if ((next = next_frame()) > 0)
                {
                    drawn_permille = -1;
                    return 0;
                }
            }
        }
    }
    boot_log("%s is not shown: %s", path, why);
    close_gif();
    return -1;
}

static void draw(const Moment* m)
{
    if (m->age >= next)
    {
        double time = next_frame();
        if (time <= 0)
            rewind_file(), time = next_frame(); /* the first frame was good before */
        next = m->age > next + time ? m->age + time : next + time; /* a slow stick makes it slower, not jump */
    }
    else if (m->permille == drawn_permille)
        return;
    drawn_permille = m->permille;
    draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
    draw_picture(&picture, (SCREEN_W - picture.w) / 2, (SCREEN_H - picture.h) / 2, picture.w, picture.h);
    draw_bar(424, m->permille, m->text);
    screen_present();
}

const Animation gif_animation = {open_gif, draw, NULL, close_gif};
