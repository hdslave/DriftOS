/* The start of a program: its file is copied to RAM, so that the stick can go once it runs, and an animation (animation/)
 * covers the screen until the program shows its own picture. DriftOS, AGPL-3.0-only. */
#include "animation/animation.h"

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

const Animation* animation_for(const Program* p)
{
    char own[PATH_LEN];
    snprintf(own, sizeof own, "%s/animation.gif", p->dir);
    return ! strcmp(p->animation, "vhs") ? &vhs_animation
           : access(own, R_OK) == 0      ? &gif_animation
           : *p->splash                  ? &still_animation
                                         : &icon_animation;
}

const Animation* animation_open(const Program* p)
{
    const Animation* animation = animation_for(p);
    if (animation->open(p) == 0)
        return animation;
    animation->close();
    (void) icon_animation.open(p);
    return &icon_animation;
}

void program_of_choice(Program* p)
{
    memset(p, 0, sizeof *p);
    snprintf(p->exe, sizeof p->exe, "%s", choice("BM_EXE"));
    if (strcmp(choice("BM_OFFICIAL_EXE"), "1"))
        (void) program_note(p->exe, p);
    snprintf(p->id, sizeof p->id, "%s", choice("BM_ID"));
    snprintf(p->name, sizeof p->name, "%s", choice("BM_NAME"));
    snprintf(p->dir, sizeof p->dir, "%s", choice("BM_DIR"));
    snprintf(p->icon_file, sizeof p->icon_file, "%s", choice("BM_ICON"));
    snprintf(p->animation, sizeof p->animation, "%s", choice("BM_ANIMATION"));
    snprintf(p->splash, sizeof p->splash, "%s", choice("BM_SPLASH"));
    snprintf(p->image, sizeof p->image, "%s", choice("BM_IMAGE"));
    snprintf(p->cmdline, sizeof p->cmdline, "%s", choice("BM_CMDLINE"));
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

static int over(const char* folder, pid_t runner) /* the program ended, or the stick is gone */
{
    return stopping || kill(runner, 0) != 0 || in_folder(folder, "cancel") || in_folder(session_folder(), "gone");
}

/* bootmenu load TO FOLDER, with the choice file's variables in the environment. Copies $BM_EXE to TO (empty: only reads
 * it) and prints "copied", "stick" (run it from where it is) or "failed" when the program can start. With
 * $BM_FRAME_RECEIPT the animation then goes on until the program has made FOLDER/ready, else it goes first.
 * FOLDER/cancel ends it at once. */
int load_program(int argc, char** argv)
{
    if (argc < 2)
        return 2;
    const char *to = argv[0], *folder = argv[1];
    const int waits = ! strcmp(choice("BM_FRAME_RECEIPT"), "1");
    const pid_t runner = getppid();
    Program p;
    program_of_choice(&p);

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

    const int no_screen = screen_open() < 0;
    const Animation* animation = animation_open(&p);

    const double begun = boot_now();
    Moment m = {0, -1, 0, "Loading"};
    double told = -1; /* the age at which the runner heard that the program can start */
    while (! over(folder, runner))
    {
        m.age = boot_now() - begun;
        m.permille = c->total > 0 ? (int) ((double) c->done * 1000 / (double) c->total) : 1000;
        if (told < 0 && c->state)
        {
            told = m.age, m.text = "Starting";
            boot_log("load: %s, %ld bytes in %.1f s", c->state == 1 ? "copied to RAM" : c->state == 2 ? "read" : "failed", c->done, m.age);
            if (! waits || c->state < 0)
                break;
            puts(c->state == 1 ? "copied" : "stick");
            fflush(stdout);
        }
        if (told >= 0 && m.age - told > LONGEST_START)
            break;
        if (told >= 0 && m.ready < 0 && in_folder(folder, "ready"))
        {
            boot_log("load: first picture after %.1f s", m.age);
            m.ready = m.age;
        }
        const int opacity = m.ready < 0 ? 255 : animation->opacity ? animation->opacity(&m) : (int) (255 * (1 - (m.age - m.ready) / 0.25));
        if (opacity <= 0)
            break;
        (void) screen_alpha(opacity);
        animation->draw(&m);
        usleep(no_screen ? 20000 : 2000);
    }
    if (child > 0)
    {
        if (! c->state)
            kill(child, SIGKILL);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
            ;
    }
    int failed = 0;
    if (told < 0 || ! waits || c->state < 0)
    {
        /* The program draws when it is ready. Until then the last picture stands on the main plane. */
        if (told >= 0 && c->state > 0)
        {
            draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff000000);
            animation->draw(&m);
            screen_paint_under();
        }
        puts(c->state == 1 ? "copied" : c->state == 2 ? "stick" : "failed");
        failed = c->state < 0;
    }
    screen_close(1);
    animation->close();
    return failed;
}
