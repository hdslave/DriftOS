/* bootmenu: the boot launcher's program. boot/runner.sh runs it a command at a time and starts the programs.
 *
 *   bootmenu menu --stick DIR --choice FILE [--start power-on|plugged-in|again] [--power-mark FILE] [--message TEXT]
 *       Shows the menu, stops the unit's own software, installs what is in the stick's `updates` and lets the user pick a
 *       program. One starts by itself after a while (--start again: none does). Exit 0: FILE says what to start.
 *       1: nothing. 6: the stick is gone. 76: POWER is off; the caller switches the unit off.
 *   bootmenu choose --stick DIR --choice FILE ID       the same without a menu
 *   bootmenu list --stick DIR | install --stick DIR    what it finds | only the updates
 *   bootmenu load TO FOLDER                            load.c
 *   bootmenu linux DIR FOLDER                           linux.c
 *   bootmenu screen-off | stop-stock | wake-backlight | cursor-off SECONDS
 *   bootmenu --power                                   0: POWER is off. 2: on. 1: it cannot be read
 *   bootmenu --standby [--keep-timer | --check-power | --panel-power FILE | --panel-software FILE]      panel.c
 *
 * The order of a start is EMBER16's (boot/ember16boot.c, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0). POWER and the
 * settings are from the freesp16 boot menu (GPL-3.0-or-later). DriftOS changed the look, and added icons, touch and HOME. */
#include "animation/animation.h"
#include "install/install.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define SETTINGS_FILE "/root/data/Toraiz_SP16.dat" /* the official software's own */
#define ROWS 6
#define ROW_H 58
#define LIST_Y 74
#define LINUX_COUNTDOWN 5 /* at least, for a program that brings another Linux */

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

const char* session_folder(void)
{
    const char* session = getenv("BM_SESSION");
    return session && *session ? session : "/dev/bootmenu";
}

static char message[256]; /* something to tell, over the programs */
static int message_waits;  /* and something to do about it, so nothing starts by itself */
static Notes notes;
static int leaving; /* EXIT_POWER: POWER is off. EXIT_GONE: the stick is gone. The menu ends with it */
#define EXIT_GONE 6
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

/* ---- input: the panel, or on a PC the letters of $BOOTMENU_KEYS, one for each look. From a w on nothing comes ---- */
#ifdef BM_HOST
static const char* keys_left(void)
{
    static const char* keys;
    if (! keys && ! (keys = getenv("BOOTMENU_KEYS")))
        keys = "";
    return *keys && *keys != 'w' ? keys++ : keys;
}
static int key_waiting;
#endif

static int next_input(InputEvent* out, int max)
{
#ifdef BM_HOST
    const char key = key_waiting ? (char) key_waiting : *keys_left();
    key_waiting = 0;
    (void) max;
    *out = (InputEvent) {IN_TURN, 1, 0, 0};
    switch (key)
    {
        case 'd': return 1;
        case 'u': out->value = -1; return 1;
        case 'p': out->kind = IN_PUSH; return 1;
        case 'b': out->kind = IN_BACK; return 1;
        case 'h': out->kind = IN_HOME; return 1;
        case 'o': leaving = EXIT_POWER; return 0;
        case 0: return -1; /* nothing comes any more */
        default: return 0;
    }
#else
    static double opened, off_since, looked;
    static const char* stick;
    const double now = boot_now();
    struct stat st;
    if (! panel_is_open() && now - opened >= 1) /* it did not open: POWER and every button hang on it */
    {
        char info[200];
        opened = now;
        if (panel_open(info, sizeof info) == 0)
            boot_log("%s", info);
    }
    const int n = panel_poll(out, max);
    for (int i = 0; i < n; i++)
        if (out[i].kind == IN_POWER)
            leaving = EXIT_POWER;
    /* Switched off before the first menu came up: there is no reading of "on" to compare with, so it has to stay off for
     * a second. */
    if (! panel_power_off())
        off_since = 0;
    else if (off_since == 0)
        off_since = now;
    else if (now - off_since > 1)
        leaving = EXIT_POWER;
    if (now - looked > 0.5)
    {
        looked = now;
        if (! stick)
            stick = getenv("BM_STICK");
        if (! leaving && stick && stat(stick, &st) != 0)
            leaving = EXIT_GONE;
    }
    return leaving ? 0 : n;
#endif
}

/* ---- pictures ---- */
static void draw_working(const char* what, int permille)
{
    static double last;
    InputEvent dropped[16];
#ifdef BM_HOST
    if (! key_waiting && (key_waiting = *keys_left()) == 'o')
        leaving = EXIT_POWER;
    (void) dropped;
#else
    (void) next_input(dropped, 16);
#endif
    if (leaving) /* the next start goes on where this one stops, as after a power cut */
        _exit(leaving);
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

/* Three sliders, where a program has its icon */
static void draw_settings_icon(int x, int y, int on)
{
    static const int knob[] = {24, 10, 18};
    for (int i = 0; i < 3; i++)
    {
        draw_box(x + 6, y + 9 + i * 10, 28, 3, 1, on ? 0xff4a4f58 : 0xff8b9099);
        draw_box(x + knob[i], y + 6 + i * 10, 8, 9, 3, on ? 0xff15171b : 0xffe6e8ec);
    }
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
    for (int row = 0; row < ROWS && top + row <= program_count; row++) /* the last one: the settings */
    {
        static const Program page = {.name = "Settings", .description = "What starts by itself, and when"};
        const Program* p = top + row < program_count ? &programs[top + row] : &page;
        const int y = LIST_Y + row * ROW_H, on = top + row == selected;
        draw_box(24, y, SCREEN_W - 48, ROW_H - 6, 8, on ? 0xffe6e8ec : 0xff1a1d22);
        if (p == &page)
            draw_settings_icon(32, y + 6, on);
        else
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
        draw_text(FONT_BODY, message, 32, 452, 736, 0, message_waits ? 0xf0b35a : TEXT);
    else
        draw_text(FONT_SMALL, "SELECT or a tap starts a program.  HOME looks at the stick again.  BACK twice starts the Pioneer DJ software.",
                  32, 452, 736, 0, DIM);
    if (top + ROWS <= program_count)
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

static void look_at_stick(const char* stick, int again)
{
    install_all(stick, again, draw_working, &notes);
    programs_find(stick);
}

static int read_only(const char* stick) /* from the kernel's list: statvfs() would count the free room, which can take long */
{
    char line[1024], folder[PATH_LEN], options[512];
    int found = 0;
    FILE* f = fopen("/proc/mounts", "r");
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "%*s %511s %*s %511s", folder, options) == 2 && ! strcmp(folder, stick))
            found = ! strncmp(options, "ro", 2) && (! options[2] || options[2] == ',');
    if (f)
        fclose(f);
    return found;
}

/* EMBER16's USB STOP: the program has closed the stick, and the session has taken its log off it. */
static int is_closed_to_be_pulled(void)
{
    Path moved;
    return join(moved, session_folder(), "log_moved") == 0 && exists(moved);
}

/* What there is to say, the most urgent first. `ended`: why the last program ended */
static void choose_message(const char* stick, const char* ended)
{
    char lost[sizeof message] = "";
    int alone, missing;
    (void) programs_first(stick, &alone, &missing);
    if (missing)
        snprintf(lost, sizeof lost, "%.60s should start by itself but is not on this stick. Choose another in Settings.", settings.start);
    const char* said = *notes.problem            ? notes.problem
                       : *ended                  ? ended
                       : ! programs_of_the_stick() ? "No program on this stick. Put one's ZIP in the updates folder, then push HOME."
                       : missing                 ? lost
                       : ! read_only(stick)      ? ""
                       : is_closed_to_be_pulled() ? "The stick can be pulled out now. To go on with it, start a program."
                                                  : "This stick is read-only: nothing can be saved on it.";
    message_waits = *said != 0;
    snprintf(message, sizeof message, "%s", message_waits ? said : notes.news);
}

/* Samples only go to the user's own folder when they say so. */
static void ask_about_samples(const char* stick, const char* ended)
{
    char line[300];
    Notes more;
    int answer = -1, down = -1;
    while (*notes.samples)
    {
        snprintf(line, sizeof line, "Add \"%s\" to your samples?", notes.pack);
        draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
        draw_text(FONT_TITLE, line, SCREEN_W / 2, 176, 740, 1, TEXT);
        draw_text(FONT_BODY, "It gets a folder of its own in Samples. Nothing there is replaced.", SCREEN_W / 2, 212, 740, 1, DIM);
        draw_box(170, 262, 220, 56, 8, 0xff1a1d22), draw_box(410, 262, 220, 56, 8, 0xffe6e8ec);
        draw_text(FONT_NAME, "Not now", 280, 298, 200, 1, TEXT), draw_text(FONT_NAME, "Add", 520, 298, 200, 1, DARK);
        draw_text(FONT_SMALL, "BACK: not now.  SELECT: add.", SCREEN_W / 2, 360, 740, 1, DIM);
        screen_present();
        for (answer = -1; answer < 0;)
        {
            InputEvent e[16] = {{IN_TURN, 0, 0, 0}};
            const int n = next_input(e, 16);
            for (int i = 0; i < n && answer < 0; i++)
            {
                const int on = e[i].y < 262 || e[i].y >= 318 ? -1 : e[i].x >= 170 && e[i].x < 390 ? 0 : e[i].x >= 410 && e[i].x < 630 ? 1 : -1;
                if (e[i].kind == IN_PUSH || e[i].kind == IN_BACK)
                    answer = e[i].kind == IN_PUSH;
                else if (e[i].kind == IN_TOUCH_DOWN)
                    down = on;
                else if (e[i].kind == IN_TOUCH_UP && on >= 0 && on == down)
                    answer = on;
            }
            if (leaving || n < 0)
                return;
            if (n == 0)
                usleep(15000);
        }
        install_samples(stick, answer, draw_working, &notes);
        install_all(stick, 0, draw_working, &more); /* and the next pack */
        memcpy(notes.samples, more.samples, sizeof notes.samples), memcpy(notes.pack, more.pack, sizeof notes.pack);
        choose_message(stick, ended);
    }
}

/* ---- the settings: what starts by itself, and when ---- */
#define SET_Y 84
#define SET_H 72
#define VALUE_X 392 /* the arrows and what is between them */
#define VALUE_W 384
#define ARROW_W 56
enum
{
    SET_PROGRAM,
    SET_POWER_ON,
    SET_PLUGGED_IN,
    SET_DONE,
    SET_ROWS
};

static struct
{
    volatile int state; /* 0 not counted yet, 1 counted, 2 cannot */
    double free, size;
} room;

/* On a thread of its own: on a large, full stick the kernel can look through its whole table for this. */
static void* count_room(void* stick)
{
    struct statvfs v;
    const int good = statvfs(stick, &v) == 0 && v.f_blocks;
    if (good)
        room.free = (double) v.f_bavail * (double) v.f_frsize, room.size = (double) v.f_blocks * (double) v.f_frsize;
    __sync_synchronize();
    room.state = good ? 1 : 2;
    return NULL;
}

/* default= as a place in the list: the last one used, none, then the programs. -1: one that is not on the stick */
static int start_place(const Settings* s)
{
    if (! *s->start || ! strcmp(s->start, "last") || ! strcmp(s->start, "default"))
        return 0;
    if (! strcmp(s->start, "none"))
        return 1;
    const int i = programs_resolve(s->start);
    return i >= 0 && i < program_count ? i + 2 : -1;
}

static void change_setting(Settings* s, int row, int by)
{
    static const int times[] = {0, 3, 5, 8, 10, 15, 20, 30, 60};
    if (row == SET_PROGRAM)
    {
        const int now = start_place(s);
        int place = now < 0 ? 0 : now + by;
        place = place < 0 ? 0 : place > program_count + 1 ? program_count + 1 : place;
        snprintf(s->start, sizeof s->start, "%s", place == 0 ? "last" : place == 1 ? "none" : programs[place - 2].id);
        return;
    }
    int* time = row == SET_POWER_ON ? &s->power_on_timeout : &s->timeout;
    int next = *time;
    for (size_t i = 0; i < sizeof times / sizeof *times; i++)
    {
        if (by < 0 && times[i] < *time)
            next = times[i];
        if (by > 0 && times[i] > *time)
        {
            next = times[i];
            break;
        }
    }
    *time = next;
}

static void draw_settings(const Settings* s, int selected, int editing)
{
    static const char* const names[] = {"Starts by itself", "Unit switched on, stick in", "Stick plugged in"};
    const int place = start_place(s), never = place == 1;
    char value[80];
    draw_fill(0, 0, SCREEN_W, SCREEN_H, 0xff101010);
    draw_text(FONT_TITLE, "Settings", 32, 48, 0, 0, TEXT);
    if (room.state == 1)
    {
        snprintf(value, sizeof value, "%.1f GB of %.0f GB free on the stick", room.free / 1e9, room.size / 1e9);
        draw_text(FONT_SMALL, value, SCREEN_W - 32, 46, 400, 2, room.free < 256e6 ? 0xf0b35a : DIM);
    }
    for (int row = 0; row < SET_ROWS; row++)
    {
        const int y = SET_Y + row * SET_H, on = row == selected, middle = y + (SET_H - 8) / 2;
        const int line = middle + text_capital(FONT_NAME) / 2;
        draw_box(24, y, SCREEN_W - 48, SET_H - 8, 8, on && ! editing ? 0xffe6e8ec : 0xff1a1d22);
        if (row == SET_DONE)
        {
            draw_text(FONT_NAME, "Done", SCREEN_W / 2, line, 0, 1, on ? DARK : TEXT);
            continue;
        }
        if (row == SET_PROGRAM)
            snprintf(value, sizeof value, "%s", place == 0  ? "The last one used"
                                                : place == 1 ? "Nothing"
                                                : place < 0  ? s->start
                                                             : programs[place - 2].name);
        else
        {
            const int seconds = row == SET_POWER_ON ? s->power_on_timeout : s->timeout;
            snprintf(value, sizeof value, never || ! seconds ? "The menu waits" : "After %d seconds", seconds);
        }
        const uint32_t colour = on && ! editing ? DARK : never && row != SET_PROGRAM ? DIM : TEXT;
        const uint32_t arrow = on && ! editing ? 0xffcfd3da : on ? 0xffe6e8ec : 0xff2a2e36;
        draw_text(FONT_NAME, names[row], 44, line, VALUE_X - 56, 0, on && ! editing ? DARK : TEXT);
        draw_box(VALUE_X, y + 6, ARROW_W, SET_H - 20, 6, arrow);
        draw_box(VALUE_X + VALUE_W - ARROW_W - 6, y + 6, ARROW_W, SET_H - 20, 6, arrow);
        draw_text(FONT_NAME, "<", VALUE_X + ARROW_W / 2, line, 0, 1, on ? DARK : TEXT);
        draw_text(FONT_NAME, ">", VALUE_X + VALUE_W - 6 - ARROW_W / 2, line, 0, 1, on ? DARK : TEXT);
        draw_text(FONT_BODY, value, VALUE_X + VALUE_W / 2 - 3, middle + text_capital(FONT_BODY) / 2, VALUE_W - 2 * ARROW_W - 24, 1, colour);
    }
    draw_text(FONT_SMALL, editing ? "Turn SELECT to change it, then push it." : "SELECT changes a line, or tap the arrows.  BACK keeps the changes and goes back.",
              32, 452, 736, 0, DIM);
    screen_present();
}

static void settings_page(const char* stick)
{
    static int counting;
    Settings new = settings;
    int row = 0, editing = 0, changed = 1, down = 0, done = 0, counted = room.state;
    pthread_t thread;
    if (! counting && pthread_create(&thread, NULL, count_room, (void*) stick) == 0)
        pthread_detach(thread), counting = 1;
    while (! done && ! leaving)
    {
        InputEvent events[16] = {{IN_TURN, 0, 0, 0}};
        if (changed || counted != room.state)
            draw_settings(&new, row, editing);
        changed = 0, counted = room.state;
        const int n = next_input(events, 16);
        for (int i = 0; i < n && ! done; i++)
        {
            const InputEvent* e = &events[i];
            const int at = e->y >= SET_Y && e->x >= 24 && e->x < SCREEN_W - 24 ? (e->y - SET_Y) / SET_H : SET_ROWS;
            /* what is under the finger: 1 + the row, and 16 for its left or 32 for its right arrow */
            const int on = at >= SET_ROWS                   ? 0
                           : at == SET_DONE || e->x < VALUE_X ? at + 1
                           : e->x < VALUE_X + VALUE_W / 2   ? at + 17
                                                            : at + 33;
            changed = 1;
            switch (e->kind)
            {
                case IN_TURN:
                    if (editing)
                        change_setting(&new, row, e->value > 0 ? 1 : -1);
                    else
                        row = row + (e->value > 0) - (e->value < 0), row = row < 0 ? 0 : row >= SET_ROWS ? SET_ROWS - 1 : row;
                    break;
                case IN_PUSH:
                    done = row == SET_DONE, editing = ! done && ! editing;
                    break;
                case IN_BACK:
                    done = ! editing, editing = 0;
                    break;
                case IN_HOME: done = 1; break;
                case IN_TOUCH_DOWN:
                    down = on, editing = 0;
                    if (on)
                        row = at;
                    break;
                case IN_TOUCH_UP:
                    if (on && on == down && on > 16)
                        change_setting(&new, row, on > 32 ? 1 : -1);
                    done = on && on == down && row == SET_DONE;
                    down = 0;
                    break;
                case IN_POWER: break;
            }
        }
        if (n < 0)
            return;
        if (n == 0)
            usleep(15000);
    }
    /* Kept when POWER goes off here, too */
    if (leaving == EXIT_GONE || (! strcmp(new.start, settings.start) && new.timeout == settings.timeout &&
                                 new.power_on_timeout == settings.power_on_timeout))
        return;
    char why[80];
    if (settings_save(stick, &new, why, sizeof why) == 0)
        settings = new;
    message_waits = *why != 0;
    snprintf(message, sizeof message, *why ? "The settings were not saved: %s." : "The settings are saved.", why);
}

/* ---- the menu ---- */
static int can_start(int i, int alone)
{
    if (i < 0 || i >= program_count)
        return 0;
    const char* why = programs_refusal(i, getenv("BM_STICK"), alone);
    if (*why)
        snprintf(message, sizeof message, "%s", why), message_waits = 1;
    return ! *why;
}

static int first_row(int selected) { return selected < ROWS ? 0 : selected - ROWS + 1; }

/* The index of the choice, -1 for none. `seconds`: when the first one starts by itself, 0 for never. `alone` is set when it
 * did. */
static int run_menu(const char* stick, int seconds, int* alone)
{
    int may, missing, selected = programs_first(stick, &may, &missing), top = 0, back = 0, down = -1, changed = 1, shown = -1;
    double end = 0;
    if (seconds > 0 && may && program_count > 0 && can_start(selected, 1))
        end = boot_now() + (programs[selected].kernel == KERNEL_612 && seconds < LINUX_COUNTDOWN ? LINUX_COUNTDOWN : seconds);
    if (end > 0)
        boot_log("%s starts by itself in %.0f s", programs[selected].id, end - boot_now());
    load_icons();
    while (! leaving)
    {
        InputEvent events[16] = {{IN_TURN, 0, 0, 0}};
        const int left = end > 0 ? (int) (end - boot_now() + 0.999) : 0;
        if (end > 0 && left <= 0)
        {
            *alone = 1;
            return selected;
        }
        if (selected < top)
            top = selected;
        if (selected >= top + ROWS)
            top = first_row(selected);
        if (changed || left != shown)
            draw_menu(selected, top, left, back);
        changed = 0, shown = left;
        const int n = next_input(events, 16);
        for (int i = 0; i < n; i++)
        {
            const InputEvent* e = &events[i];
            const int row = e->y >= LIST_Y && e->x >= 24 && e->x < SCREEN_W - 24 ? top + (e->y - LIST_Y) / ROW_H : -1;
            const int on = row >= 0 && row < top + ROWS && row <= program_count ? row : -1;
            int start = 0;
            end = 0, changed = 1; /* any touch of the controls stops the countdown */
            if (e->kind != IN_BACK)
                back = 0;
            switch (e->kind)
            {
                case IN_TURN:
                    selected += e->value > 0 ? 1 : -1;
                    selected = selected < 0 ? 0 : selected > program_count ? program_count : selected;
                    break;
                case IN_PUSH: start = 1; break;
                case IN_BACK:
                    if (back)
                        return programs_resolve("official@official");
                    back = 1;
                    break;
                case IN_HOME:
                    look_at_stick(stick, 1);
                    choose_message(stick, "");
                    ask_about_samples(stick, "");
                    load_icons();
                    selected = programs_first(stick, &may, &missing), top = 0;
                    break;
                case IN_TOUCH_DOWN:
                    if ((down = on) >= 0)
                        selected = on;
                    break;
                case IN_TOUCH_UP:
                    start = down >= 0 && down == on;
                    down = -1;
                    break;
                case IN_POWER: break;
            }
            if (start && selected == program_count)
            {
                settings_page(stick);
                break; /* what came with the push is not meant for the menu */
            }
            if (start && can_start(selected, 0))
                return selected;
        }
        if (n < 0 && end <= 0)
            return -1;
        if (n <= 0)
            usleep(15000);
    }
    return -1;
}

static void open_controls(void)
{
    char info[200];
    if (panel_is_open())
        return;
    panel_calibrate("/root/data");
    if (panel_open(info, sizeof info) != 0)
        boot_log("no controls yet, trying again");
    boot_log("%s", info);
}

static int menu(const char* stick, const char* out, const char* start)
{
    char info[200], ended[sizeof message];
    int alone = 0, missing, choice, rc = 1;
    snprintf(ended, sizeof ended, "%s", message); /* from the runner */
    (void) setenv("BM_STICK", stick, 1);
    (void) screen_open();
    if (! stock_running()) /* or it answers POWER until it is stopped. Before the stick, which can stall */
        open_controls();
    programs_find(stick);
    load_icons();
    const int first = programs_first(stick, &alone, &missing);
    draw_menu(first, first_row(first), 0, 0);
    if (stock_stop() < 0)
        boot_log("the unit's own software did not stop");
    (void) backlight_wake(SETTINGS_FILE, info, sizeof info);
    boot_log("%s", info);
    open_controls();
    look_at_stick(stick, 0);
    choose_message(stick, ended);
    ask_about_samples(stick, ended);
    int seconds = ! strcmp(start, "again") || message_waits ? 0 : ! strcmp(start, "power-on") ? settings.power_on_timeout : settings.timeout;
    for (;;)
    {
        alone = 0, choice = run_menu(stick, seconds, &alone);
        if (choice < 0 || leaving || programs_choose(choice, stick, out, alone) == 0)
            break;
        /* What is official starts without a choice file, too */
        if (programs[choice].official)
        {
            choice = -1;
            break;
        }
        snprintf(message, sizeof message, "%.60s could not be started, see " LAUNCHER_FOLDER "/log.txt", programs[choice].name);
        message_waits = 1, seconds = 0;
    }
    panel_close();
    rc = leaving ? leaving : choice < 0;
    if (leaving)
        boot_log("%s", leaving == EXIT_POWER ? "POWER is off" : "the stick is gone");
    /* The unit's own software draws on the main plane. A program's start animation goes on from our picture, and at a
     * power-off it stays until the power goes. */
    screen_close(rc == 1 || rc == EXIT_GONE || (rc == 0 && ! strcmp(programs[choice].source, "official")));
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
    const char *command = argc > 1 ? argv[1] : "", *stick = "", *out = "", *id = "", *start = "plugged-in";
    setvbuf(stderr, NULL, _IOLBF, 0);
    if (! strcmp(command, "load"))
        return load_program(argc - 2, argv + 2);
    if (! strcmp(command, "linux"))
        return linux_start(argc - 2, argv + 2);
    if (! strcmp(command, "--power"))
        return panel_power_state();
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
        const int check = ! strcmp(how, "--check-power"), keep = ! strcmp(how, "--keep-timer");
        if ((*how && ! frame && ! check && ! keep) || (frame && argc < 4))
            return usage();
        return panel_standby_now(frame || keep, frame ? argv[3] : NULL, power || check);
    }
    for (int i = 2; i < argc; i++)
        if (argv[i][0] != '-')
            id = argv[i];
        else if (i + 1 >= argc)
            return usage();
        else if (! strcmp(argv[i], "--stick"))
            stick = argv[++i];
        else if (! strcmp(argv[i], "--choice"))
            out = argv[++i];
        else if (! strcmp(argv[i], "--start"))
            start = argv[++i];
        else if (! strcmp(argv[i], "--power-mark"))
            panel_power_mark(argv[++i]);
        else if (! strcmp(argv[i], "--message"))
            snprintf(message, sizeof message, "%s", argv[++i]);
        else
            return usage();
    if (! *stick)
        return usage();
    if (! strcmp(command, "menu"))
        return menu(stick, out, start);
    use_stick(stick);
    if (! strcmp(command, "choose") && plan_waits(stick))
    {
        /* The program may be the one that is being replaced. Only the menu goes on with it: runner.sh keeps still then. */
        boot_log("%s has to wait: an update is not finished", id);
        return 3;
    }
    if (! strcmp(command, "install"))
    {
        install_all(stick, 0, NULL, &notes);
        if (*id && *notes.samples) /* for the tests: `install yes` */
            install_samples(stick, ! strcmp(id, "yes"), NULL, &notes);
        printf("problem\t%s\nnews\t%s\nsamples\t%s\n", notes.problem, notes.news, notes.pack);
        return *notes.problem != 0;
    }
    programs_find(stick);
    if (! strcmp(command, "list"))
        for (int i = 0; i < program_count; i++)
            printf("%s@%s\t%s\t%s\t%s\t%s\n", programs[i].id, programs[i].source, programs[i].name, programs[i].version,
                   programs[i].data, programs[i].exe);
    else if (! strcmp(command, "choose"))
    {
        const int i = programs_resolve(id);
        const char* why = i < 0 ? "not on this stick" : programs_refusal(i, stick, 1);
        if (*why)
            boot_log("%s: %s", id, why);
        return *why || programs_choose(i, stick, out, 1) != 0;
    }
    else
        return usage();
    return 0;
}
