/* bootmenu: the boot launcher's program. boot/runner.sh runs it a command at a time and starts the programs.
 *
 *   bootmenu menu --stick DIR --choice FILE [--always] [--message TEXT]
 *       Files what was dropped on the stick, stops the unit's own software and picks a program: the only one at once,
 *       else from the menu. Holding MODE opens the menu too. Exit 0: FILE says what to start. 1: nothing. 6: no stick.
 *   bootmenu choose --stick DIR --choice FILE ID       the same without a menu
 *   bootmenu list --stick DIR | place --stick DIR      what it finds | only the filing
 *   bootmenu load TO FOLDER                            load.c
 *   bootmenu screen-off | stop-stock | wake-backlight | cursor-off SECONDS
 *   bootmenu --standby [--keep-timer | --panel-power FILE | --panel-software FILE]      panel.c
 *
 * The order of a start and the MODE button are EMBER16's (boot/ember16boot.c, Copyright (C) 2026 the EMBER16 authors,
 * AGPL-3.0). DriftOS changed the look, and added icons, touch, the countdown and HOME. */
#include "boot.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SETTINGS_FILE "/root/data/Toraiz_SP16.dat" /* the official software's own */
#define ROWS 6
#define ROW_H 58
#define LIST_Y 74
#define COUNTDOWN 8

#define TEXT 0xe6e8ec
#define DIM 0x8b9099
#define DARK 0x15171b

double boot_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double) t.tv_sec + (double) t.tv_nsec / 1e9;
}

void boot_log(const char* fmt, ...)
{
    va_list args;
    char line[600];
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    fprintf(stderr, "[bootmenu] %s\n", line);
}

static char message[256];
static Picture* icons[MAX_PROGRAMS];

static void forget_icons(void)
{
    for (int i = 0; i < MAX_PROGRAMS; i++)
        picture_free(icons[i]), icons[i] = NULL;
}
static void load_icons(void)
{
    forget_icons();
    for (int i = 0; i < program_count; i++)
        icons[i] = program_icon(&programs[i]);
}

/* ---- input: the panel, or on a PC the letters of $BOOTMENU_KEYS, one for each look ---- */
static int next_input(InputEvent* out, int max)
{
#ifdef BM_HOST
    static const char* keys;
    if (! keys && ! (keys = getenv("BOOTMENU_KEYS")))
        keys = "";
    if (! *keys)
        return 0;
    (void) max;
    *out = (InputEvent) {IN_TURN, 1, 0, 0};
    switch (*keys++)
    {
        case 'd': return 1;
        case 'u': out->value = -1; return 1;
        case 'p': out->kind = IN_PUSH; return 1;
        case 'b': out->kind = IN_BACK; return 1;
        case 'h': out->kind = IN_HOME; return 1;
        default: return 0;
    }
#else
    return panel_poll(out, max);
#endif
}

/* MODE counts once the panel sends good data and reads held five times in a row: the first reading after the panel
 * opens can be wrong. */
static int mode_held(void)
{
#ifdef BM_HOST
    return getenv("BOOTMENU_MODE") != NULL;
#else
    InputEvent dropped[16];
    double from = boot_now();
    const double end = from + 0.8;
    int run = 0, good = 0;
    while (boot_now() < (good ? from + 0.5 : end))
    {
        (void) panel_poll(dropped, 16);
        if (panel_frames() >= 3)
        {
            if (! good)
                good = 1, from = boot_now();
            run = panel_mode_held() ? run + 1 : 0;
            if (run >= 5)
                return 1;
        }
        usleep(10000);
    }
    if (! good)
        boot_log("panel: no good frames in time, MODE was not read");
    return 0;
#endif
}

/* ---- pictures ---- */
static void draw_filing(const char* what, int permille)
{
    static double last;
    if (permille > 0 && permille < 1000 && boot_now() - last < 0.05)
        return;
    last = boot_now();
    draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
    draw_text(FONT_TITLE, what, SCREEN_W / 2, 212, 740, 1, TEXT);
    draw_box(240, 250, 320, 8, 4, 0xff2a2e36);
    draw_box(240, 250, 8 + 312 * permille / 1000, 8, 4, 0xffe6e8ec);
    draw_text(FONT_SMALL, "Leave the USB stick in", SCREEN_W / 2, 296, 740, 1, DIM);
    screen_present();
}

static void draw_menu(int selected, int top, int seconds, int back)
{
    char line[300];
    draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
    draw_text(FONT_TITLE, "Choose a program", 32, 48, 0, 0, TEXT);
    if (seconds > 0)
    {
        snprintf(line, sizeof line, "%s starts in %d", programs[selected].name, seconds);
        draw_text(FONT_BODY, line, SCREEN_W - 32, 46, 400, 2, DIM);
    }
    for (int row = 0; row < ROWS && top + row < program_count; row++)
    {
        const Program* p = &programs[top + row];
        const int y = LIST_Y + row * ROW_H, on = top + row == selected;
        draw_box(24, y, SCREEN_W - 48, ROW_H - 6, 8, on ? 0xffe6e8ec : 0xff1a1d22);
        draw_icon(p, icons[top + row], 32, y + 6, 40);
        const int middle = y + (ROW_H - 6) / 2;
        const int name = *p->description ? middle - 3 : middle + text_capital(FONT_NAME) / 2;
        draw_text(FONT_NAME, p->name, 88, name, 540, 0, on ? DARK : TEXT);
        if (*p->description)
            draw_text(FONT_SMALL, p->description, 88, middle + 17, 540, 0, on ? 0x4a4f58 : DIM);
        draw_text(FONT_BODY, p->version, SCREEN_W - 42, middle + text_capital(FONT_BODY) / 2, 130, 2, on ? 0x4a4f58 : DIM);
    }
    if (top > 0)
        draw_text(FONT_SMALL, "more above", SCREEN_W / 2, LIST_Y - 6, 0, 1, DIM);
    if (back)
        draw_text(FONT_BODY, "Push BACK again to start the Pioneer DJ software", 32, 452, 736, 0, 0xf0b35a);
    else if (*message)
        draw_text(FONT_BODY, message, 32, 452, 736, 0, 0xf0b35a);
    else
        draw_text(FONT_SMALL, "SELECT or a tap starts a program.  HOME looks at the stick again.  BACK twice starts the Pioneer DJ software.",
                  32, 452, 736, 0, DIM);
    if (top + ROWS < program_count)
        draw_text(FONT_SMALL, "more below", SCREEN_W / 2, 472, 0, 1, DIM);
    screen_present();
}

/* ---- the menu ---- */
static int programs_of_the_stick(void)
{
    int n = 0;
    for (int i = 0; i < program_count; i++)
        n += strcmp(programs[i].source, "official") != 0;
    return n;
}

/* `default=` in bootmenu.conf, else what ran last, else the first program. */
static int first_choice(const char* stick)
{
    char path[PATH_LEN], last[80] = "";
    int i = programs_resolve("default");
    if (i >= 0)
        return i;
    snprintf(path, sizeof path, "%s/bootmenu.last", stick);
    FILE* f = fopen(path, "r");
    if (f)
    {
        if (! fgets(last, sizeof last, f))
            *last = 0;
        fclose(f);
        last[strcspn(last, "\r\n")] = 0;
        i = programs_resolve(last);
    }
    return i >= 0 ? i : 0;
}

/* The index of the choice, -1 for none, -2 when the stick is gone. */
static int run_menu(const char* stick, int seconds)
{
    int selected = first_choice(stick), top = 0, back = 0, down = -1, changed = 1, shown = -1;
    double end = seconds > 0 && program_count > 0 ? boot_now() + seconds : 0, looked = boot_now();
    load_icons();
    for (;;)
    {
        InputEvent events[16] = {{IN_TURN, 0, 0, 0}};
        struct stat st;
        const int left = end > 0 ? (int) (end - boot_now() + 0.999) : 0;
        if (end > 0 && left <= 0)
            return selected;
        if (selected < top)
            top = selected;
        if (selected >= top + ROWS)
            top = selected - ROWS + 1;
        if (changed || left != shown)
            draw_menu(selected, top, left, back);
        changed = 0, shown = left;
        const int n = next_input(events, 16);
        for (int i = 0; i < n; i++)
        {
            const InputEvent* e = &events[i];
            const int row = e->y >= LIST_Y && e->x >= 24 && e->x < SCREEN_W - 24 ? top + (e->y - LIST_Y) / ROW_H : -1;
            const int on = row >= 0 && row < top + ROWS && row < program_count ? row : -1;
            end = 0, changed = 1; /* any touch of the controls stops the countdown */
            if (e->kind != IN_BACK)
                back = 0;
            switch (e->kind)
            {
                case IN_TURN:
                    selected += e->value > 0 ? 1 : -1;
                    selected = selected < 0 || program_count == 0 ? 0 : selected >= program_count ? program_count - 1 : selected;
                    break;
                case IN_PUSH:
                    if (selected < program_count)
                        return selected;
                    break;
                case IN_BACK:
                    if (back)
                        return programs_resolve("official@official");
                    back = 1;
                    break;
                case IN_HOME:
                    (void) place_all(stick, draw_filing, message, sizeof message);
                    programs_find(stick);
                    load_icons();
                    selected = first_choice(stick), top = 0;
                    break;
                case IN_TOUCH_DOWN:
                    if ((down = on) >= 0)
                        selected = on;
                    break;
                case IN_TOUCH_UP:
                    if (down >= 0 && down == on)
                        return on;
                    down = -1;
                    break;
            }
        }
        if (n == 0)
        {
#ifdef BM_HOST
            if (end <= 0)
                return selected < program_count ? selected : -1;
#endif
            usleep(15000);
        }
        if (boot_now() - looked > 0.5)
        {
            looked = boot_now();
            if (stat(stick, &st) != 0)
                return -2;
        }
    }
}

static int menu(const char* stick, const char* out, int always)
{
    char info[200], said[sizeof message];
    memcpy(said, message, sizeof said); /* from the runner: why the last program ended */
    (void) screen_open();
    (void) place_all(stick, draw_filing, message, sizeof message);
    if (! *message)
        memcpy(message, said, sizeof message);
    programs_find(stick);
    const int count = programs_of_the_stick(), first = first_choice(stick);
    if (count == 0 && ! *message)
        snprintf(message, sizeof message, "No program on this stick. Copy one onto it, then push HOME.");
    /* One program needs no menu, unless there is something to tell. */
    int at_once = ! always && count == 1 && ! *message && ! settings.timeout_set;
    if (at_once)
    {
        Picture* icon = program_icon(&programs[first]);
        draw_start(&programs[first], icon, NULL, 0, -1, "", "Hold MODE for the menu");
        screen_present();
        picture_free(icon);
    }
    else
        load_icons(), draw_menu(first, first >= ROWS ? first - ROWS + 1 : 0, 0, 0);
    if (stock_stop() < 0)
        boot_log("the unit's own software did not stop");
    (void) backlight_wake(SETTINGS_FILE, info, sizeof info);
    boot_log("%s", info);
    if (panel_open(info, sizeof info) != 0)
        boot_log("no controls: the first program starts");
    boot_log("%s", info);
    if (at_once && mode_held())
        at_once = 0;
    int seconds = always ? 0 : settings.timeout_set ? settings.timeout : COUNTDOWN;
#ifndef BM_HOST
    if (panel_frames() == 0 && seconds == 0 && ! always)
        seconds = COUNTDOWN; /* nothing can be chosen without the panel */
#endif
    const int choice = at_once ? first : run_menu(stick, seconds);
    panel_close();
    int rc = choice == -2 ? 6 : choice < 0 || programs_choose(choice, stick, out) != 0;
    /* The unit's own software draws on the main plane. A program's start animation goes on from our picture. */
    screen_close(rc != 0 || ! strcmp(programs[choice].source, "official"));
    forget_icons();
    return rc;
}

static int usage(void)
{
    fputs("bootmenu: see boot/README.md\n", stderr);
    return 2;
}

int main(int argc, char** argv)
{
    const char *command = argc > 1 ? argv[1] : "", *stick = "", *out = "", *id = "";
    int always = 0;
    setvbuf(stderr, NULL, _IOLBF, 0);
    if (! strcmp(command, "load"))
        return load_program(argc - 2, argv + 2);
    if (! strcmp(command, "screen-off"))
        return screen_give_back() != 0;
    if (! strcmp(command, "stop-stock"))
        return stock_stop() < 0;
    if (! strcmp(command, "cursor-off"))
        return cursor_hide(argc > 2 ? atoi(argv[2]) : 0);
    if (! strcmp(command, "wake-backlight"))
    {
        char info[200];
        const int rc = backlight_wake(SETTINGS_FILE, info, sizeof info);
        boot_log("%s", info);
        return rc != 0;
    }
    if (! strcmp(command, "--standby"))
    {
        const char* how = argc > 2 ? argv[2] : "";
        const int power = ! strcmp(how, "--panel-power"), frame = power || ! strcmp(how, "--panel-software");
        if ((*how && ! frame && strcmp(how, "--keep-timer")) || (frame && argc < 4))
            return usage();
        return panel_standby_now(*how != 0, frame ? argv[3] : NULL, power);
    }
    for (int i = 2; i < argc; i++)
        if (! strcmp(argv[i], "--always"))
            always = 1;
        else if (argv[i][0] != '-')
            id = argv[i];
        else if (i + 1 >= argc)
            return usage();
        else if (! strcmp(argv[i], "--stick"))
            stick = argv[++i];
        else if (! strcmp(argv[i], "--choice"))
            out = argv[++i];
        else if (! strcmp(argv[i], "--message"))
            snprintf(message, sizeof message, "%s", argv[++i]);
        else
            return usage();
    if (! *stick)
        return usage();
    if (! strcmp(command, "menu"))
        return menu(stick, out, always);
    if (! strcmp(command, "place") || ! strcmp(command, "choose"))
        (void) place_all(stick, NULL, message, sizeof message);
    if (! strcmp(command, "place"))
        return 0;
    programs_find(stick);
    if (! strcmp(command, "list"))
        for (int i = 0; i < program_count; i++)
            printf("%s@%s\t%s\t%s\t%s\t%s\n", programs[i].id, programs[i].source, programs[i].name, programs[i].version,
                   programs[i].animation, programs[i].exe);
    else if (! strcmp(command, "choose"))
    {
        const int i = programs_resolve(id);
        if (i < 0)
            boot_log("%s: not on this stick", id);
        return i < 0 || programs_choose(i, stick, out) != 0;
    }
    else
        return usage();
    return 0;
}
