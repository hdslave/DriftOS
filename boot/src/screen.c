/* The overlay plane /dev/fb1 ("DISP3 FG"): the launcher draws there, over whatever the main plane shows.
 *
 * From DriftOS's VHS transition (src/vhs_overlay.c in its boot menu 1.3.0, AGPL-3.0-only); EMBER16's boot menu uses the
 * same plane. The plane's earlier set-up is written to plane.saved in the session folder before anything changes, and
 * the file goes when the set-up is back. */
#include "boot.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct plane_alpha
{
    int enable, alpha;
};
struct plane_pos
{
    uint16_t x, y;
};
#define IMX_ALPHA _IOW('F', 0x21, struct plane_alpha)
#define IMX_POS _IOWR('F', 0x24, struct plane_pos)
#define IMX_BLANK _IOR('F', 0x2b, uint32_t)
#define IMX_VSYNC _IOW('F', 0x20, uint32_t)

static int plane_fd = -1, front, was_up; /* was_up: an earlier picture was on it when it was opened */
static struct fb_var_screeninfo mode;
static uint16_t *plane, *picture;
static size_t plane_bytes;
static unsigned long plane_start;
static int plane_stride = SCREEN_W;

static const char* session_file(const char* name)
{
    static char path[2][PATH_LEN];
    static int turn;
    const char* session = getenv("BM_SESSION");
    turn = ! turn;
    snprintf(path[turn], sizeof path[turn], "%s/%s", session && *session ? session : "/tmp/bootmenu", name);
    return path[turn];
}

static int read_saved(struct fb_var_screeninfo* saved)
{
    FILE* f = fopen(session_file("plane.saved"), "rb");
    if (! f)
        return -1;
    const int ok = fread(saved, sizeof *saved, 1, f) == 1;
    fclose(f);
    return ok ? 0 : -1;
}

static int write_saved(const struct fb_var_screeninfo* saved)
{
    FILE* f = fopen(session_file("plane.tmp"), "wb");
    if (! f)
        return -1;
    const int ok = fwrite(saved, sizeof *saved, 1, f) == 1;
    return fclose(f) == 0 && ok ? rename(session_file("plane.tmp"), session_file("plane.saved")) : -1;
}

static int is_ours(const struct fb_var_screeninfo* m)
{
    return m->xres == SCREEN_W && m->yres == SCREEN_H && m->yres_virtual >= 2 * SCREEN_H && m->bits_per_pixel == 16 &&
           m->red.offset == 11 && m->green.offset == 5 && m->blue.offset == 0;
}

static int give_back(int fg)
{
    struct fb_var_screeninfo saved;
    if (read_saved(&saved) != 0)
        return -1;
    struct plane_alpha normal = {1, 128};
    const int bg = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    int ok = bg >= 0 && ioctl(fg, FBIOBLANK, FB_BLANK_POWERDOWN) == 0;
    saved.activate = FB_ACTIVATE_NOW;
    if (ioctl(fg, FBIOPUT_VSCREENINFO, &saved) < 0)
        ok = 0;
    if (bg >= 0 && ioctl(bg, IMX_ALPHA, &normal) < 0)
        ok = 0;
    if (bg >= 0)
        close(bg);
    if (ok)
        unlink(session_file("plane.saved"));
    else
        boot_log("screen: the overlay plane could not be given back completely");
    return ok ? 0 : -1;
}

int screen_give_back(void)
{
    if (access(session_file("plane.saved"), F_OK) != 0)
        return 0;
    const int fg = open("/dev/fb1", O_RDWR | O_CLOEXEC);
    const int rc = fg < 0 || flock(fg, LOCK_EX | LOCK_NB) ? -1 : give_back(fg);
    if (fg >= 0)
        close(fg);
    return rc;
}

int screen_open(void)
{
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo main_mode, saved;
    const char* why = "not the display this launcher knows";
    int blank = FB_BLANK_POWERDOWN;
    picture = calloc((size_t) SCREEN_W * SCREEN_H, 2);
    const int bg = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    int fg = open("/dev/fb1", O_RDWR | O_CLOEXEC);
    if (! picture || bg < 0 || fg < 0 || flock(fg, LOCK_EX | LOCK_NB))
    {
        why = strerror(errno);
        goto failed;
    }
    if (ioctl(bg, FBIOGET_VSCREENINFO, &main_mode) || main_mode.xres != SCREEN_W || main_mode.yres != SCREEN_H ||
        ioctl(fg, FBIOGET_FSCREENINFO, &fix) || strncmp(fix.id, "DISP3 FG", sizeof fix.id) ||
        ioctl(fg, FBIOGET_VSCREENINFO, &mode))
        goto failed;
    (void) ioctl(fg, IMX_BLANK, &blank);
    const int up = read_saved(&saved) == 0 && is_ours(&mode) && blank == FB_BLANK_UNBLANK;
    if (! up)
    {
        if (read_saved(&saved) != 0 && write_saved(&mode) != 0)
        {
            why = "its set-up could not be saved";
            goto failed;
        }
        mode.xres = mode.xres_virtual = SCREEN_W;
        mode.yres = SCREEN_H;
        mode.yres_virtual = 2 * SCREEN_H;
        mode.xoffset = mode.yoffset = 0;
        mode.bits_per_pixel = 16;
        mode.activate = FB_ACTIVATE_NOW;
        if (ioctl(fg, FBIOPUT_VSCREENINFO, &mode) || ioctl(fg, FBIOGET_VSCREENINFO, &mode))
            goto undo;
    }
    if (ioctl(fg, FBIOGET_FSCREENINFO, &fix) || ! is_ours(&mode) || fix.line_length < 2 * SCREEN_W || fix.line_length > 8192 ||
        fix.line_length % 2)
        goto undo;
    plane_bytes = (size_t) fix.line_length * 2 * SCREEN_H;
    if (plane_bytes > fix.smem_len)
        goto undo;
    plane = mmap(NULL, plane_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fg, 0);
    if (plane == MAP_FAILED)
    {
        plane = NULL;
        goto undo;
    }
    plane_stride = (int) fix.line_length / 2;
    plane_start = fix.smem_start;
    front = mode.yoffset >= SCREEN_H;
    if (! up)
    {
        struct plane_pos pos = {0, 0};
        struct plane_alpha opaque = {1, 255};
        memset(plane, 0, plane_bytes);
        if (ioctl(fg, IMX_POS, &pos) || ioctl(fg, IMX_ALPHA, &opaque))
            goto undo;
    }
    plane_fd = fg, was_up = up;
    close(bg);
    return up;
undo:
    if (plane)
        munmap(plane, plane_bytes);
    plane = NULL;
    (void) give_back(fg);
failed:
    if (fg >= 0)
        close(fg);
    if (bg >= 0)
        close(bg);
    boot_log("screen: no picture (%s)", why);
    return -1;
}

uint16_t* screen_draw(int* stride)
{
    if (! picture)
        picture = calloc((size_t) SCREEN_W * SCREEN_H, 2);
    *stride = SCREEN_W;
    return picture;
}

#ifdef BM_HOST
/* On a PC every shown picture goes to $BOOTMENU_FRAMES/NNNN.ppm. */
static void show_on_host(void)
{
    static int number;
    const char* folder = getenv("BOOTMENU_FRAMES");
    char path[PATH_LEN];
    if (! folder)
        return;
    snprintf(path, sizeof path, "%s/%04d.ppm", folder, number++);
    FILE* f = fopen(path, "wb");
    if (! f)
        return;
    fprintf(f, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
    {
        const int p = picture[i], r = p >> 11, g = p >> 5 & 63, b = p & 31;
        const unsigned char c[3] = {(unsigned char) (r << 3 | r >> 2), (unsigned char) (g << 2 | g >> 4),
                                    (unsigned char) (b << 3 | b >> 2)};
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}
#endif

static void copy_to(int buffer)
{
    for (int y = 0; y < SCREEN_H; y++)
        memcpy(plane + (buffer * SCREEN_H + y) * plane_stride, picture + y * SCREEN_W, 2 * SCREEN_W);
}

void screen_show(void)
{
#ifdef BM_HOST
    show_on_host();
#endif
    if (plane_fd < 0)
        return;
    static int shown;
    if (! shown)
    {
        /* Both buffers and no pan: the plane may still be off. Switching it on can move its memory. */
        struct fb_fix_screeninfo fix;
        const unsigned long at = plane_start;
        shown = 1;
        copy_to(0), copy_to(1);
        (void) ioctl(plane_fd, FBIOBLANK, FB_BLANK_UNBLANK);
        if (ioctl(plane_fd, FBIOGET_FSCREENINFO, &fix) == 0 && fix.smem_start != at)
        {
            uint16_t* moved = mmap(NULL, plane_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, plane_fd, 0);
            if (moved != MAP_FAILED)
            {
                munmap(plane, plane_bytes);
                plane = moved, plane_start = fix.smem_start;
                copy_to(0), copy_to(1);
            }
        }
        return;
    }
    copy_to(! front);
    mode.yoffset = (unsigned) (! front * SCREEN_H);
    if (ioctl(plane_fd, FBIOPAN_DISPLAY, &mode) != 0)
        copy_to(front); /* the other buffer stays in front: a torn picture is better than an old one */
    else
        front = ! front;
    (void) ioctl(plane_fd, IMX_VSYNC, 0);
}

void screen_present(void)
{
    int stride;
    uint16_t* to = screen_draw(&stride);
    if (! to)
        return;
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
    {
        const uint32_t p = canvas[i];
        to[i] = (uint16_t) ((p >> 8 & 0xf800) | (p >> 5 & 0x07e0) | (p >> 3 & 0x1f));
    }
    screen_show();
}

int screen_alpha(int alpha)
{
    struct plane_alpha a = {1, alpha};
    return plane_fd < 0 ? 0 : ioctl(plane_fd, IMX_ALPHA, &a);
}

static uint32_t channel(uint32_t v, const struct fb_bitfield* f)
{
    if (f->length == 0 || f->length > 8)
        return 0;
    v = v >> f->offset & ((1u << f->length) - 1);
    return v * 255 / ((1u << f->length) - 1);
}

/* The main plane, mapped from the row it shows. Returns its bytes a pixel, or 0. */
static int map_main(int* fd, uint8_t** base, size_t* bytes, struct fb_var_screeninfo* v, struct fb_fix_screeninfo* fix)
{
    *fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (*fd < 0)
        return 0;
    if (ioctl(*fd, FBIOGET_VSCREENINFO, v) == 0 && ioctl(*fd, FBIOGET_FSCREENINFO, fix) == 0 && v->xres == SCREEN_W &&
        v->yres == SCREEN_H && (v->bits_per_pixel == 16 || v->bits_per_pixel == 32))
    {
        *bytes = (size_t) fix->line_length * (v->yoffset + SCREEN_H);
        *base = *bytes <= fix->smem_len ? mmap(NULL, *bytes, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0) : MAP_FAILED;
        if (*base != MAP_FAILED)
            return (int) v->bits_per_pixel / 8;
    }
    close(*fd);
    return 0;
}

int screen_capture(uint8_t* rgba)
{
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo fix;
    uint8_t* base;
    size_t bytes;
    int fd, pixel;
    if (plane_fd >= 0 && was_up)
    {
        for (int y = 0; y < SCREEN_H; y++)
            for (int x = 0; x < SCREEN_W; x++)
            {
                const int p = plane[(front * SCREEN_H + y) * plane_stride + x];
                uint8_t* to = rgba + ((SCREEN_H - 1 - y) * SCREEN_W + x) * 4;
                to[0] = (uint8_t) ((p >> 11) * 255 / 31), to[1] = (uint8_t) ((p >> 5 & 63) * 255 / 63);
                to[2] = (uint8_t) ((p & 31) * 255 / 31), to[3] = 255;
            }
        return 0;
    }
#ifdef BM_HOST
    /* On a PC $BOOTMENU_BEFORE, one of the pictures above, is what the screen shows. */
    FILE* f = getenv("BOOTMENU_BEFORE") ? fopen(getenv("BOOTMENU_BEFORE"), "rb") : NULL;
    if (f)
    {
        int c = 0;
        while (c != EOF && c != '\n')
            c = fgetc(f);
        for (int y = SCREEN_H - 1; y >= 0; y--)
            for (int x = 0; x < SCREEN_W; x++)
            {
                uint8_t* to = rgba + (y * SCREEN_W + x) * 4;
                if (fread(to, 1, 3, f) != 3)
                    memset(to, 0, 3);
                to[3] = 255;
            }
        fclose(f);
        return 0;
    }
#endif
    if ((pixel = map_main(&fd, &base, &bytes, &v, &fix)) == 0)
        return -1;
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++)
        {
            uint32_t p = 0;
            memcpy(&p, base + (size_t) fix.line_length * (v.yoffset + (unsigned) y) + (size_t) x * (size_t) pixel, (size_t) pixel);
            uint8_t* to = rgba + ((SCREEN_H - 1 - y) * SCREEN_W + x) * 4;
            to[0] = (uint8_t) channel(p, &v.red), to[1] = (uint8_t) channel(p, &v.green);
            to[2] = (uint8_t) channel(p, &v.blue), to[3] = 255;
        }
    munmap(base, bytes);
    close(fd);
    return 0;
}

void screen_paint_under(void)
{
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo fix;
    uint8_t* base;
    size_t bytes;
    int fd;
    const int pixel = map_main(&fd, &base, &bytes, &v, &fix);
    if (pixel == 0)
        return;
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++)
        {
            const uint32_t c = canvas[y * SCREEN_W + x];
            uint32_t p = v.transp.length ? ((1u << v.transp.length) - 1) << v.transp.offset : 0;
            if (v.red.length <= 8 && v.green.length <= 8 && v.blue.length <= 8)
                p |= (c >> 16 & 255) >> (8 - v.red.length) << v.red.offset | (c >> 8 & 255) >> (8 - v.green.length) << v.green.offset |
                     (c & 255) >> (8 - v.blue.length) << v.blue.offset;
            memcpy(base + (size_t) fix.line_length * (v.yoffset + (unsigned) y) + (size_t) x * (size_t) pixel, &p, (size_t) pixel);
        }
    munmap(base, bytes);
    close(fd);
}

void screen_close(int back)
{
    if (plane_fd >= 0)
    {
        if (plane)
            munmap(plane, plane_bytes);
        if (back)
            (void) give_back(plane_fd);
        close(plane_fd);
    }
    plane = NULL;
    plane_fd = -1;
    free(picture);
    picture = NULL;
}
