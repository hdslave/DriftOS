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
const char* session_folder(void); /* in RAM: $BM_SESSION, from boot/runner.sh */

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
    char dir[PATH_LEN], exe[PATH_LEN], args[256], data[256], conf[256], prefix[256], preload[PATH_LEN], env[1024];
    char run_from[8];
    char animation[16]; /* animation= in app.ini: "vhs", or "" */
    char splash[208];   /* a picture in its folder, or "" */
    char icon_file[PATH_LEN], app_id[41], version[25];
    int official, hidden, frame_receipt;
    enum {KERNEL_STOCK, KERNEL_612, KERNEL_UNKNOWN} kernel; /* kernel= in app.ini: the Linux that it runs on */
    char image[208], cmdline[256]; /* for Linux 6.12: its own kernel in its folder, and more words for the kernel */
    long icon_at, size, mtime;
    int icon_w, icon_h;
} Program;
typedef struct
{
    char start[64];                /* default=: a program's id, official, last or none */
    int timeout, power_on_timeout; /* seconds until it starts: a stick that was just put in, one that was in at power-on */
    int show_official;
} Settings;
extern Program programs[MAX_PROGRAMS]; /* those of the menu, then the hidden ones */
extern int program_count;              /* those of the menu */
extern Settings settings;
void programs_find(const char* stick);
int programs_resolve(const char* spec); /* ID[@SOURCE]; -1 = none */
/* The one the menu opens at. `alone`: it may start without anybody there. `missing`: default= names none of these. */
int programs_first(const char* stick, int* alone, int* missing);
/* Writes what boot/runner.sh needs to start it to `out`. `alone`: nobody chose it. */
int programs_choose(int index, const char* stick, const char* out, int alone);
/* Why it cannot start here, or "". `alone` as above: Linux 6.12 that did not come up three times waits for the user. */
const char* programs_refusal(int index, const char* stick, int alone);
int settings_save(const char* stick, const Settings* new, char* why, size_t size); /* default= and the two times */
int program_note(const char* path, Program* p); /* the app-info note: 0 when it has one */
int program_is_arm(const char* path, long* size, long* mtime, int* library);
Picture* program_icon(const Program* p);
void draw_icon(const Program* p, Picture* icon, int x, int y, int size);
#define STOCK_EXE "/root/pdj/EP085_Main_R"

int program_in(const char* folder, const char* id, Program* p); /* a program's folder: 0 when this unit can run it */

/* ---- install/: the stick's `updates` folder ---- */
#define LAUNCHER "driftos"
#define LAUNCHER_VERSION 3 /* one more with every change to the launcher: an update never puts an older one in its place */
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

/* ---- linux.c: programs that bring Linux 6.12 (kernel=6.12) ---- */
#define KERNEL_FOLDER "kernel" /* on the stick: shared by every program */
#define KERNEL_NAME "zImage-sp16-dtb"
#define KERNEL_IMAGE KERNEL_FOLDER "/" KERNEL_NAME
#define KERNEL_LOADER KERNEL_FOLDER "/kexec_ram.ko"
int linux_start(int argc, char** argv);

/* ---- panel.c ---- */
typedef enum
{
    IN_TURN,
    IN_PUSH,
    IN_BACK,
    IN_HOME,
    IN_TOUCH_DOWN,
    IN_TOUCH_UP,
    IN_POWER /* the switch went off */
} InputKind;
typedef struct
{
    InputKind kind;
    int value, x, y;
} InputEvent;
int panel_open(char* info, size_t infolen);
int panel_is_open(void);
int panel_poll(InputEvent* out, int max);
int panel_frames(void); /* good frames since panel_open */
/* A file that is there once POWER was seen on in this session: from then on a switch that is off was switched off. */
void panel_power_mark(const char* path);
void panel_calibrate(const char* folder); /* the unit's settings: its touch calibration, which is only read */
int panel_power_off(void); /* POWER has been off in every frame since panel_open */
void panel_close(void);
int panel_power_state(void); /* 0 off, 2 on, 1 unreadable */
int panel_mute(void);        /* the outputs stay muted until panel_close() */
int panel_standby_now(int keep_timer, const char* frame_path, int check_power); /* 2: POWER is on. 1: did not work */
#define EXIT_POWER 76        /* the menu ended because of POWER */

/* ---- backlight.c ---- */
int backlight_wake(const char* settings_file, char* info, size_t infolen);

/* ---- stock.c ---- */
int stock_stop(void); /* SIGKILL only, and not in the middle of a save; the number stopped, -1 when one stays */
int stock_running(void);
int cursor_hide(int seconds);
#endif
