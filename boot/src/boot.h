/* The boot launcher's shared declarations. One small C program (`bootmenu`) that boot/runner.sh runs a command at a
 * time: it draws on the display's overlay plane, so it needs no GPU, no X window and no font library.
 *
 * Copyright (C) 2026 the EMBER16 authors (AGPL-3.0): the menu, discovery and session design, from Ember16 boot.
 * Copyright (C) the freesp16 boot menu authors (GPL-3.0-or-later): panel.c, backlight.c, the app-info note, standby.
 * Changes and new parts: DriftOS (AGPL-3.0-only). boot/README.md lists what came from where. */
#ifndef BOOT_H
#define BOOT_H

#include <stddef.h>
#include <stdint.h>

#define SCREEN_W 800
#define SCREEN_H 480
#define PATH_LEN 512
#define MAX_PROGRAMS 48

/* ---- main.c ---- */
double boot_now(void); /* CLOCK_MONOTONIC, seconds */
void boot_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

/* ---- picture.c: a canvas of 0x00RRGGBB, pictures of 0xAARRGGBB (straight alpha), letters ---- */
typedef struct
{
    int w, h;
    uint32_t* px;
} Picture;
enum
{
    FONT_SMALL,
    FONT_BODY,
    FONT_NAME,
    FONT_TITLE
};
extern uint32_t canvas[SCREEN_W * SCREEN_H];
void draw_fill(int x, int y, int w, int h, uint32_t argb);
void draw_box(int x, int y, int w, int h, int radius, uint32_t argb);
void draw_picture(const Picture* p, int x, int y, int w, int h);
int text_width(int font, const char* s);
int text_capital(int font);
/* `s` on the baseline `y`, cut off with dots at `max` pixels; align 0 left, 1 centred on x, 2 right */
void draw_text(int font, const char* s, int x, int y, int max, int align, uint32_t rgb);
int canvas_save(const char* path); /* a PPM file, for tests and pictures */
void picture_free(Picture* p);
/* png.c */
Picture* png_decode(const uint8_t* data, size_t size);
Picture* png_load(const char* path);

/* ---- screen.c: the overlay plane /dev/fb1 ---- */
/* Its earlier set-up is kept in the session folder ($BM_SESSION, in RAM) until the plane is given back, so a command
 * that dies can be cleaned up after. A picture stays up between two commands: the next one draws over it. */
int screen_open(void);               /* -1: no plane, but the canvas can be drawn. 1: an earlier picture is up */
void screen_present(void);           /* canvas -> the plane, at its next refresh */
uint16_t* screen_draw(int* stride);  /* a buffer in the plane's own format, then screen_show() */
void screen_show(void);
int screen_alpha(int alpha);         /* 0..255 */
int screen_capture(uint8_t* rgba);   /* what the display showed before screen_open(), bottom row first */
void screen_paint_under(void);       /* canvas -> the main plane, so nothing flashes when ours goes */
void screen_close(int give_back);    /* 0 leaves the picture up */
int screen_give_back(void);          /* undo what an earlier command left; 0 when there is nothing left to undo */

/* ---- programs.c ---- */
typedef struct
{
    char id[48], name[64], description[96], source[12]; /* source: stick | official */
    char dir[PATH_LEN], exe[PATH_LEN], args[128], data[128], conf[96], prefix[64], preload[PATH_LEN], env[512];
    char run_from[8];
    char animation[16]; /* animation= in app.ini: "vhs", or "" */
    char icon_file[PATH_LEN], app_id[41], version[25];
    int official, hidden, frame_receipt;
    int other_system; /* kernel= in app.ini: it needs another Linux, which this launcher cannot start */
    long icon_at, size, mtime;
    int icon_w, icon_h;
} Program;
typedef struct
{
    char start[64]; /* default= */
    int timeout, timeout_set, show_official;
} Settings;
extern Program programs[MAX_PROGRAMS];
extern int program_count;
extern Settings settings;
void programs_find(const char* stick);
int programs_resolve(const char* spec); /* ID[@SOURCE] | default | last; -1 = none */
int programs_choose(int index, const char* stick, const char* out);
int program_note(const char* path, Program* p); /* the app-info note: 0 when it has one */
int program_is_arm(const char* path, long* size, long* mtime, int* library);
Picture* program_icon(const Program* p);
void draw_icon(const Program* p, Picture* icon, int x, int y, int size);
#define STOCK_EXE "/root/pdj/EP085_Main_R"

int program_in(const char* folder, const char* id, Program* p); /* a program's folder: 0 when this unit can run it */

/* ---- install/: the stick's `updates` folder ---- */
#define LAUNCHER "driftos"
#define LAUNCHER_VERSION 1 /* one more with every change to the launcher: an update never puts an older one in its place */
#define LAUNCHER_FOLDER "data/bootmenu"
typedef void (*Progress)(const char* what, int permille);
typedef struct
{
    char problem[256];           /* something for the user to do, or "" */
    char news[256];              /* what was installed, or "" */
    char samples[256], pack[128]; /* a sample pack that waits for a yes, and what to call it */
} Notes;
void install_all(const char* stick, int ask_again, Progress progress, Notes* notes);
void install_samples(const char* stick, int yes, Progress progress, Notes* notes); /* the answer about notes->samples */

/* ---- load.c: the RAM copy, with a start animation (animation/) ---- */
int load_program(int argc, char** argv);

/* ---- panel.c ---- */
typedef enum
{
    IN_TURN,
    IN_PUSH,
    IN_BACK,
    IN_HOME,
    IN_TOUCH_DOWN,
    IN_TOUCH_UP
} InputKind;
typedef struct
{
    InputKind kind;
    int value, x, y;
} InputEvent;
int panel_open(char* info, size_t infolen);
int panel_poll(InputEvent* out, int max);
int panel_frames(void);    /* good frames since panel_open */
int panel_mode_held(void); /* MODE in the last good frame */
void panel_close(void);
int panel_standby_now(int keep_timer, const char* frame_path, int check_power);

/* ---- backlight.c ---- */
int backlight_wake(const char* settings_file, char* info, size_t infolen);

/* ---- stock.c ---- */
int stock_stop(void); /* SIGKILL only; the number stopped, -1 when one stays */
int cursor_hide(int seconds);
#endif
