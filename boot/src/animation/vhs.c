/* DriftOS's own start animation (animation=vhs in its app.ini): the picture on the screen is recorded once and drawn with
 * a worn tape's noise, torn by a rolling tracking band, for each refresh of the display. When the program is ready the
 * tape breaks up into static, which fades over the program's first picture. DriftOS, AGPL-3.0-only. */
#include "animation.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum
{
    TAPE_W = SCREEN_W,
    TAPE_H = SCREEN_H,
    SNOW_PERIOD = 8192
};
typedef struct
{
    uint16_t snow[3][SNOW_PERIOD + TAPE_W];
    /* The low-bandwidth chroma trail is baked once. Under RF loss only luma survives. */
    uint16_t colour[3][TAPE_H][TAPE_W], luma[TAPE_H][TAPE_W];
} Tape;
static Tape* tape;

static int clamp8(int x)
{
    return x < 0 ? 0 : x > 255 ? 255 : x;
}
static uint16_t rgb565(int r, int g, int b)
{
    return (uint16_t)((clamp8(r) >> 3) << 11 | (clamp8(g) >> 2) << 5 | (clamp8(b) >> 3));
}

static unsigned noise(unsigned* s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

/* Generate a band-limited monochrome noise carrier once. Every field takes fresh horizontal
 * slices; scanlines in the rolling mistracking band use a different gain. */
static void record_snow(Tape* t)
{
    unsigned seed = 0x95bf2719u;
    int previous = 0, envelope = 0;
    for (int x = 0; x < SNOW_PERIOD; ++x)
    {
        int white = (int)(noise(&seed) >> 24) - 128;
        /* Narrow RF bandwidth stretches grain along the scan. Short hot runs leave white
         * flecks with a decaying tail, even after the recorded picture is completely lost. */
        if ((noise(&seed) & 127u) == 0)
            envelope = 155;
        int carrier = (white + 2 * previous) / 3 + envelope;
        envelope = envelope * 7 / 8;
        previous = (white + previous) / 2;
        int levels[] = {32 + carrier / 2, 77 + carrier, 134 + carrier * 3 / 2};
        for (int i = 0; i < 3; ++i)
            t->snow[i][x] = rgb565(levels[i], levels[i], levels[i]);
    }
    for (int i = 0; i < 3; ++i)
        memcpy(t->snow[i] + SNOW_PERIOD, t->snow[i], TAPE_W * sizeof(uint16_t));
}

/* One 800x480 RGBA picture, its bottom line first */
static void record(Tape* t, const uint8_t* rgba)
{
    record_snow(t);
    unsigned rnd = 0xc94f2a17u;
    for (int y = 0; y < TAPE_H; ++y)
    {
        const uint8_t* row = rgba + (TAPE_H - 1 - y) * TAPE_W * 4;
        int previous = row[0], last = previous;
        int cb = 0, cr = 0;
        for (int x = 0; x < TAPE_W; ++x)
        {
            const uint8_t *p = row + 4 * x, *c = row + 4 * (x > 5 ? x - 5 : 0);
            int l = (77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8;
            int cl = (77 * c[0] + 150 * c[1] + 29 * c[2]) >> 8;
            /* Luma retains detail; the narrower, delayed colour signal leaves a soft edge to the right. */
            cr += ((c[0] - cl) * 256 - cr) / 7;
            cb += ((c[2] - cl) * 256 - cb) / 7;
            int level = (l * 6 + previous * 3 + last) / 10;
            int red = cr / 256, blue = cb / 256;
            /* Short luma echo on hard edges. Three independent noise samples per pixel
             * dither RGB565 and let neighbouring fields breathe on an otherwise still menu. */
            level += (last - previous) / 10;
            int green = -(77 * red + 29 * blue) / 150;
            for (int k = 0; k < 3; ++k)
            {
                int hiss = (int)(noise(&rnd) & 7) - 2 + k;
                int crawl = (int)(noise(&rnd) & 3) - 1;
                int v = level + hiss;
                t->colour[k][y][x] = rgb565(v + red + crawl, v + green, v + blue - crawl);
            }
            t->luma[y][x] = rgb565(level, level, level);
            last = previous;
            previous = l;
        }
    }
}

/* A time-base error shifts a whole line. Outside the recorded picture the signal falls to black. */
static void scanline(uint16_t* dst, const uint16_t* src, int skew)
{
    int left = skew > 0 ? skew : 0, right = skew < 0 ? -skew : 0;
    memset(dst, 0, left * sizeof *dst);
    memcpy(dst + left, src + right, (TAPE_W - left - right) * sizeof *dst);
    memset(dst + TAPE_W - right, 0, right * sizeof *dst);
}

/* Leave time for a tracking band to travel through the selected picture even on a fast boot. */
static double loss_start(double ready_age)
{
    return fmax(0.90, ready_age);
}
static const double breakup = 0.30, snow_hold = 0.10, reveal = 0.54;

static int opacity(const Moment* m)
{
    if (m->ready < 0)
        return 255;
    const double u = (m->age - (loss_start(m->ready) + breakup + snow_hold)) / reveal;
    if (u <= 0)
        return 255;
    if (u >= 1)
        return 0;
    return (int)(255 * (1 - u * u * (3 - 2 * u)) + 0.5);
}

static void play(const Tape* t, double age, double ready_age, uint16_t* pixels, int stride)
{
    /* Two fields per NTSC frame. Adjacent lines belong to different head passes. */
    const int field = (int)(fmax(0.0, age) * 60000.0 / 1001.0);
    const double surge = exp(-age * 3.3);
    const double loss = ready_age < 0 ? 0 : fmin(1, fmax(0, (age - loss_start(ready_age)) / breakup));
    for (int y = 0; y < TAPE_H; ++y)
    {
        const int f = field - ((field ^ y) & 1);
        const double sec = f * (1001.0 / 60000.0);
        const double centre = 1.0 - fmod(0.43 + sec * 0.54 + 0.042 * sin(sec * 4.2), 1.18);
        const double line = y - centre * TAPE_H;
        const double distance = fabs(line);
        double band = fmax(0.0, 1.0 - distance / (25.0 + 14.0 * surge));
        /* A second narrow patch crosses the first during the initial loss of lock. */
        double echo = fmax(0.0, 1.0 - fabs(y - (centre + 0.19) * TAPE_H) / 10.0);
        band = fmax(band, echo * (0.44 + 0.31 * surge));
        unsigned rnd = 0x961c8d3bu ^ (unsigned)f * 0x9e3779b9u ^ (unsigned)y * 0x1b873593u;
        uint16_t* dst = pixels + y * stride;
        /* Tape drops out in clusters of neighbouring scanlines. The tracking band loses its
         * picture first. In full snow every row is independent of the recorded menu. */
        unsigned group = 0x54af217bu ^ (unsigned)(y / 3) * 0x9e3779b9u;
        double threshold = 0.08 + 0.48 * fmin(1, distance / (TAPE_H * 0.42)) + 0.42 * (noise(&group) >> 24) / 255.0;
        if (loss >= threshold)
        {
            /* Lines near the tear share gain across a few neighbouring head passes. */
            unsigned packet = (unsigned)(y / 5) * 0x9e3779b9u ^ (unsigned)(f / 4) * 0x85ebca6bu;
            unsigned strength = noise(&packet) >> 24;
            int gain = 1;
            if (strength < 30 || (band > 0.12 && band < 0.48 && strength < 200))
                gain = 0;
            if (band > 0.57 || (y >= TAPE_H - 7 && strength > 60))
                gain = 2;
            unsigned offset = noise(&rnd) % SNOW_PERIOD;
            memcpy(dst, t->snow[gain] + offset, TAPE_W * sizeof *dst);
            continue;
        }
        int jitter = (int)(noise(&rnd) % 17) - 8;
        double bend = sin(y * 0.023 + sec * 6.0) + 0.45 * sin(y * 0.087 - sec * 3.7);
        double head = y > TAPE_H - 11 ? (y - (TAPE_H - 11)) / 10.0 : 0.0;
        /* A slipping head drags several neighbouring lines together and snaps them back.
         * Their noise differs by field, but their horizontal displacement stays coherent. */
        const double drag = sin(sec * 8.5 + 0.65 * sin(sec * 3.1));
        const double hook = line < 0 ? band * band : band;
        int skew = (int)(bend * (2.0 + 4 * surge) + hook * (25.0 + 50.0 * drag + 1.4 * jitter) +
                         head * (30.0 * sin(f * 0.37) + jitter * 2) + (y < 22 ? (22 - y) * (0.25 + surge) * 1.4 : 0));
        int lost = noise(&rnd) % 100 < (unsigned)(band * 84 + head * 12);
        int grain = (int)(noise(&rnd) % 3);
        /* Vertical sync slips only inside the bad band. Repeated lines drag the menu lettering. */
        int slip = (int)(hook * (5.0 + 4.0 * drag) + head * 2);
        int source_y = y >= slip ? y - slip : 0;
        scanline(dst, lost ? t->luma[source_y] : t->colour[grain][source_y], skew);
        /* Streak length and amplitude follow RF loss. Faults cluster along a line and alternate by field. */
        int tracking_bursts = 20 + (int)(noise(&rnd) % 66);
        int head_bursts = 5 + (int)(noise(&rnd) % 20);
        int bursts = (int)(band * band * tracking_bursts + head * head_bursts);
        if (! bursts && noise(&rnd) % 180 == 0)
            bursts = 1;
        for (int k = 0; k < bursts; ++k)
        {
            int x = (int)(noise(&rnd) % TAPE_W), n = 2 + (int)(noise(&rnd) % 24);
            int gain = 40 + (int)(noise(&rnd) % 178);
            uint16_t speck = rgb565(gain, gain, gain);
            while (n-- && x < TAPE_W)
            {
                int mix = (int)(noise(&rnd) & 7);
                if (mix < 3)
                    dst[x] = speck;
                else if (mix < 6)
                    dst[x] = ((dst[x] & 0xf7de) >> 1) + ((speck & 0xf7de) >> 1);
                ++x;
            }
        }
    }
}

static int open_tape(const Program* p)
{
    uint8_t* before = calloc(1, (size_t) SCREEN_W * SCREEN_H * 4); /* black when it cannot be read */
    (void) p;
    tape = malloc(sizeof *tape);
    if (tape && before)
    {
        (void) screen_capture(before);
        record(tape, before);
    }
    free(before);
    return tape && before ? 0 : -1;
}

static void draw(const Moment* m)
{
    int stride;
    uint16_t* px = screen_draw(&stride);
    if (px)
        play(tape, m->age, m->ready, px, stride);
    screen_show();
}

static void close_tape(void)
{
    free(tape), tape = NULL;
}

const Animation vhs_animation = {open_tape, draw, opacity, close_tape};
