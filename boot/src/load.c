/* The start of a program: its file is copied to RAM, so that the stick can go once it runs, and a picture covers the
 * screen until the program shows its own.
 *
 * Which picture is the program's choice (`animation=` in its app.ini):
 *   icon          its icon and a loading bar. Also what a program gets that says nothing
 *   vhs           the picture that is on the screen tears like a worn tape (DriftOS)
 *   <file>.png    a picture from the program's folder, over the bar. With animation_frames=N it holds N pictures, one
 *                 below the other, that play 12 a second
 *   none          nothing
 * The bar shows the bytes that have arrived. What a program then does before its first picture cannot be measured: the
 * bar stays full and says "Starting".
 *
 * DriftOS, AGPL-3.0-only. */
#include "boot.h"
#include "vhs.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define FRAMES_PER_SECOND 12
#define LONGEST_START 60 /* seconds: then the screen is uncovered, whatever the program says */

static volatile sig_atomic_t stopping;
static void stop(int number)
{
    (void) number;
    stopping = 1;
}

static const char* choice(const char* key)
{
    const char* v = getenv(key);
    return v ? v : "";
}

/* `permille` below 0: no bar. `hint` is the line at the bottom. */
void draw_start(const Program* p, Picture* icon, Picture* own, int frame, int permille, const char* text, const char* hint)
{
    int bar = 356;
    draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
    if (own)
    {
        const int frames = p->animation_frames > 1 && own->h / p->animation_frames > 0 ? p->animation_frames : 1;
        int w = own->w, h = own->h / frames;
        if (w > SCREEN_W)
            h = h * SCREEN_W / w, w = SCREEN_W;
        if (h > SCREEN_H)
            w = w * SCREEN_H / h, h = SCREEN_H;
        draw_picture(own, frame % frames, frames, (SCREEN_W - w) / 2, (SCREEN_H - h) / 2, w, h);
        bar = 424;
    }
    else
    {
        draw_icon(p, icon, (SCREEN_W - 144) / 2, 116, 144);
        draw_text(FONT_TITLE, p->name, SCREEN_W / 2, 312, 700, 1, 0xe6e8ec);
    }
    if (permille >= 0)
    {
        draw_box(240, bar, 320, 8, 4, own ? 0xc02a2e36 : 0xff2a2e36);
        const int w = 8 + (320 - 8) * (permille > 1000 ? 1000 : permille) / 1000;
        draw_box(240, bar, w, 8, 4, 0xffe6e8ec);
        draw_text(FONT_SMALL, text, SCREEN_W / 2, bar + 34, 700, 1, 0x8b9099);
    }
    if (hint)
        draw_text(FONT_SMALL, hint, SCREEN_W / 2, 456, 760, 1, 0x8b9099);
}

typedef struct
{
    volatile long done, total;
    volatile int state; /* 0 busy, 1 copied, 2 read only, -1 failed */
} Copy;

/* In a process of its own, so that the picture never waits for the stick. Without `to` the file is only read once, which
 * leaves it in the kernel's memory. */
static void copy(const char* from, const char* to, Copy* c)
{
    static char block[256 * 1024], part[PATH_LEN];
    struct statvfs room;
    char folder[PATH_LEN];
    int out = -1, ok = 1;
    ssize_t n;
    const int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0)
    {
        boot_log("load: %s: %s", from, strerror(errno));
        c->state = -1;
        return;
    }
    if (*to)
    {
        snprintf(folder, sizeof folder, "%s", to);
        *strrchr(folder, '/') = 0;
        snprintf(part, sizeof part, "%s.part", to);
        if (statvfs(folder, &room) == 0 && (double) room.f_bavail * (double) room.f_bsize > (double) c->total)
            out = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
        if (out < 0)
            boot_log("load: no room in RAM for %s, it runs from the stick", from);
    }
    while (ok && (n = read(in, block, sizeof block)) > 0)
    {
        for (ssize_t at = 0; out >= 0 && at < n;)
        {
            const ssize_t w = write(out, block + at, (size_t) (n - at));
            if (w <= 0)
            {
                ok = 0;
                break;
            }
            at += w;
        }
        c->done += n;
    }
    ok = ok && n == 0 && c->done == c->total;
    if (out >= 0)
    {
        if (close(out) != 0)
            ok = 0;
        if (! ok || rename(part, to) != 0)
            unlink(part), ok = 0;
    }
    close(in);
    c->state = ! ok ? -1 : out >= 0 ? 1 : 2;
}

static int in_folder(const char* folder, const char* name)
{
    char path[PATH_LEN];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    return access(path, F_OK) == 0;
}

/* bootmenu load TO FOLDER, with the choice file's variables in the environment. Copies $BM_EXE to TO (empty: only reads
 * it) and prints "copied", "stick" (run it from where it is) or "failed" when the program can start. With
 * $BM_FRAME_RECEIPT the picture then stays until the program has made FOLDER/ready, else it goes first. FOLDER/cancel
 * ends it at once. */
int load_program(int argc, char** argv)
{
    if (argc < 2)
        return 2;
    const char *to = argv[0], *folder = argv[1], *kind = choice("BM_ANIMATION"), *session = getenv("BM_SESSION");
    const int waits = ! strcmp(choice("BM_FRAME_RECEIPT"), "1"), vhs = ! strcmp(kind, "vhs"), none = ! strcmp(kind, "none");
    const pid_t runner = getppid();
    Program p;
    memset(&p, 0, sizeof p);
    snprintf(p.exe, sizeof p.exe, "%s", choice("BM_EXE"));
    if (strcmp(choice("BM_OFFICIAL_EXE"), "1"))
        (void) program_note(p.exe, &p);
    snprintf(p.name, sizeof p.name, "%s", choice("BM_NAME"));
    snprintf(p.icon_file, sizeof p.icon_file, "%s", choice("BM_ICON"));
    p.animation_frames = atoi(choice("BM_ANIMATION_FRAMES"));

    signal(SIGTERM, stop), signal(SIGINT, stop), signal(SIGHUP, stop);
    struct stat st;
    Copy* c = mmap(NULL, sizeof *c, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (c == MAP_FAILED)
        return 1;
    c->total = stat(p.exe, &st) == 0 ? (long) st.st_size : 0;
    fflush(NULL);
    const pid_t child = fork();
    if (child == 0)
    {
        copy(p.exe, to, c);
        _exit(0);
    }
    if (child < 0)
        copy(p.exe, to, c);

    Tape* tape = NULL;
    uint8_t* before = vhs ? malloc((size_t) SCREEN_W * SCREEN_H * 4) : NULL;
    int captured = before && screen_capture(before) == 0; /* the main plane, unless ours is up */
    const int up = none && ! in_folder(session ? session : "/tmp/bootmenu", "plane.saved") ? -1 : screen_open();
    if (before)
    {
        if (up == 1)
            captured = screen_capture(before) == 0;
        if (! captured)
            memset(before, 0, (size_t) SCREEN_W * SCREEN_H * 4);
        if ((tape = malloc(sizeof *tape)) != NULL)
        {
            tape_record(tape, before);
            tape->start = boot_now();
        }
        free(before);
    }
    Picture *icon = NULL, *own = NULL;
    if (! none && ! tape)
    {
        const char* dot = strrchr(kind, '.');
        char path[PATH_LEN];
        snprintf(path, sizeof path, "%s/%s", choice("BM_DIR"), kind);
        if (dot && ! strcasecmp(dot, ".png") && (own = png_load(path)) == NULL)
            boot_log("load: %s is no picture this launcher can show", path);
        if (! own)
            icon = program_icon(&p);
    }

    const double begun = boot_now();
    double said = 0, ready = -1;
    int told = 0, rc = 0, last = -1;
    for (;;)
    {
        const double now = boot_now();
        if (! told && c->state)
        {
            told = 1, said = now;
            boot_log("load: %s, %ld bytes in %.1f s", c->state == 1 ? "copied to RAM" : c->state == 2 ? "read" : "failed", c->done,
                     now - begun);
            if (! waits || c->state < 0)
                break;
            puts(c->state == 1 ? "copied" : "stick");
            fflush(stdout);
        }
        if (stopping || kill(runner, 0) != 0 || in_folder(folder, "cancel") ||
            in_folder(session ? session : "/tmp/bootmenu", "gone") || (told && now - said > LONGEST_START))
            break;
        if (told && ready < 0 && in_folder(folder, "ready"))
        {
            boot_log("load: first picture after %.1f s", now - begun);
            ready = now;
        }
        if (up < 0)
        {
#ifndef BM_HOST
            if (ready >= 0)
                break;
            usleep(20000);
            continue;
#endif
        }
        int alpha = 255;
        if (tape)
        {
            int stride;
            uint16_t* px = screen_draw(&stride);
            alpha = tape_opacity(now - tape->start, ready < 0 ? -1 : ready - tape->start);
            if (alpha && px)
                tape_frame_with_ready(tape, now - tape->start, ready < 0 ? -1 : ready - tape->start, px, stride);
        }
        else if (ready >= 0)
            alpha = none ? 0 : (int) (255 * (1 - (now - ready) / 0.25));
        if (alpha <= 0)
            break;
        (void) screen_alpha(alpha);
        if (tape)
            screen_show();
        else if (! none)
        {
            const int permille = c->total > 0 ? (int) ((double) c->done * 1000 / (double) c->total) : 1000;
            const int frame = own ? (int) ((now - begun) * FRAMES_PER_SECOND) : 0;
            const int look = (permille * 320 / 1000) * 100000 + frame * 2 + told;
            if (look != last)
            {
                draw_start(&p, icon, own, frame, permille, told ? "Starting" : "Loading", NULL);
                screen_present();
                last = look;
            }
        }
        usleep(tape ? 1000 : 15000);
    }
    if (child > 0)
    {
        if (! c->state)
            kill(child, SIGKILL);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
            ;
    }
    if (! waits || ! told || c->state < 0)
    {
        /* The program draws when it is ready. Until then the last picture stands on the main plane. */
        if (up >= 0 && told && c->state > 0)
        {
            if (none || tape)
                draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff000000);
            else
                draw_start(&p, icon, own, 0, 1000, "Starting", NULL);
            screen_paint_under();
        }
        screen_close(1);
        puts(c->state == 1 ? "copied" : c->state == 2 ? "stick" : "failed");
        rc = c->state < 0;
    }
    else
        screen_close(1);
    picture_free(icon), picture_free(own);
    free(tape);
    return rc;
}
