/* The panel link /dev/subucom_spi0.1: 128-byte frames with the buttons, the encoder counters and the LCD's touch.
 *
 * From the freesp16 boot menu 1.3.0 (src/panel.c, GPL-3.0-or-later) with DriftOS's standby hand-off. Changed here: the
 * DJS-1000 layout is gone, and the POWER switch is read.
 *
 * Header byte 0 = 0x01, CRC-16/X-25 over bytes 0..123 stored little-endian at 124. Buttons: byte 1 bit 1 = SELECT push,
 * bit 2 = BACK, bit 3 = HOME; byte 2 bit 3 = PLAY. Written from the sp16-emulator's public documentation
 * (panel_map.py, hardware_stub.c), never from firmware code:
 *   - SELECT encoder: cumulative big-endian 16-bit counter at 0x3c (+ = clockwise); knob 1 at 0x30;
 *   - LCD touch: raw big-endian X at 0x2c, Y at 0x2e, contact inside X 45..967 / Y 45..908, (0, 0) = released;
 *     screen = round((940 - rawX) * 720 / 868) + 40, round((rawY - 87) * 405 / 779) + 29. A unit that was calibrated
 *     has its own numbers in place of these (panel_calibrate);
 *   - byte 5 bit 4 = POWER, active low: 0 is off. The menu ends when it goes to 0, and the launcher does the standby. A
 *     switch that is off from the first frame on counts when it was seen on earlier in the session (the mark of
 *     panel_power_mark) and stays off for POWER_OFF_FRAMES, or when it stays off for a second (panel_power_off), so a
 *     stale reply cannot keep the menu away;
 *   - normal open() resets and starts the timer. --standby --keep-timer requires a running link from the sampler.
 *     Only --standby sends a TX frame. A panel receipt keeps the sampler's lamps and HardMute state. For a
 *     physical POWER request verify the active-low input again just before setting the standby bit;
 *   - TX byte 102 bit 0 = HardMute. It ends about a second after the frames do. */
#include "boot.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PANEL_PATH "/dev/subucom_spi0.1"
#define FRAME 128
#define INTERVAL_MS 3
#define SELECTOR 0x3c
#define KNOB1 0x30
#define TOUCH_X 0x2c
#define TOUCH_Y 0x2e
#define POWER_BYTE 5
#define POWER_BIT 0x10
#define POWER_OFF_FRAMES 40 /* 0.12 s at 3 ms a frame */
#ifndef HUNG_S
#define HUNG_S 3        /* the menu has not read the panel for this long: it hangs */
#define HUNG_POWER_S 20 /* and gets this long once POWER is off: a large, full stick can take 18 s to save a file */
#endif

enum {
    REQ_MESSAGE = 0x40107000UL, REQ_SET_TIMER = 0x40017001UL, REQ_GET_TIMER = 0x80017001UL,
    REQ_SET_INTERVAL = 0x40047002UL, REQ_GET_INTERVAL = 0x80047002UL, REQ_SET_BITS = 0x40027003UL,
    REQ_GET_BITS = 0x80027003UL, REQ_SET_BYTES = 0x40047004UL, REQ_GET_BYTES = 0x80047004UL,
    REQ_GET_ENDIAN = 0x40017008UL, /* The kernel encodes this read as _IOW. */
    REQ_SET_ENDIAN = 0x40017009UL,
};

static struct {
    int fd;
    int have;               /* a reference frame was seen */
    uint16_t selector, knob1;
    uint8_t buttons[7];     /* bytes 0..6 of the previous frame */
    int touch_down, touch_good, last_rx, last_ry, tx, ty;
    long frames, bad;
    const char *mark;       /* panel_power_mark */
    int marked, power_seen_on, power_off_frames;
    double polled;          /* boot_now() at the last panel_poll; 0: nobody polls */
} P = {.fd = -1};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; /* P, between the menu's loop and power_watch */

/* What the touch panel reads at x = 40 and 760 and at y = 29 and 434 */
static const struct touch { double left, right, top, bottom; } usual = {940, 72, 87, 866};
static struct touch touch = {940, 72, 87, 866};

/* The numbers from the unit's own calibration, in the folder of its settings. They are only read: X and Y at the top left,
 * the top right, the bottom left and the bottom right. The user's own come before those from the factory. The files and
 * the check are those of EMBER16's start menu (labestiaroot/newkernel, bootmenu/, AGPL-3.0). */
void panel_calibrate(const char *folder) {
    static const char *const names[] = {"userTouchCalibration.xml", "touchcalibration.xml"};
    touch = usual;
    for (int k = 0; k < 2; k++) {
        char path[PATH_LEN], text[2048], key[40];
        int v[8], good = 0;
        snprintf(path, sizeof path, "%s/%s", folder, names[k]);
        FILE *in = fopen(path, "r");
        if (!in) continue;
        text[fread(text, 1, sizeof text - 1, in)] = 0;
        fclose(in);
        for (int i = 0; i < 8; i++) {
            const int high = i == 0 || i == 4 || i == 5 || i == 7; /* X falls to the right, Y rises to the bottom */
            snprintf(key, sizeof key, "CALIB_VALUE_TOUCH_%c%d=\"", i % 2 ? 'Y' : 'X', i / 2);
            const char *at = strstr(text, key);
            v[i] = at ? atoi(at + strlen(key)) : -1;
            good += high ? v[i] > 0x200 && v[i] < 0x400 : v[i] >= 0 && v[i] < 0x200;
        }
        if (good == 8) {
            touch = (struct touch){(v[0] + v[4]) / 2.0, (v[2] + v[6]) / 2.0, (v[1] + v[3]) / 2.0, (v[5] + v[7]) / 2.0};
            boot_log("touch: the unit's calibration, %s", names[k]);
            return;
        }
        boot_log("touch: %s is not used, it has no complete calibration", names[k]);
    }
}

static int on_screen(double at, int size) { /* the nearest pixel */
    const int n = (int)(at < 0 ? at - 0.5 : at + 0.5);
    return n < 0 ? 0 : n >= size ? size - 1 : n;
}

static uint16_t crc_x25(const uint8_t *d, int n) {
    uint16_t crc = 0xffff;
    for (int i = 0; i < n; i++) {
        crc ^= d[i];
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0x8408) : (uint16_t)(crc >> 1);
    }
    return (uint16_t)~crc;
}

static int step(int fd, const char *what, unsigned long req, void *arg, char *info, size_t infolen) {
    if (ioctl(fd, req, arg) == 0) return 0;
    /* A transfer under way as the timer went off starts it again, and the set-up is refused: off once more. */
    for (int i = 0; i < 5 && errno == EBUSY && (req == REQ_SET_BITS || req == REQ_SET_BYTES); i++) {
        uint8_t off = 0;
        (void)ioctl(fd, REQ_SET_TIMER, &off);
        usleep(10000);
        if (ioctl(fd, req, arg) == 0) return 0;
    }
    snprintf(info, infolen, "panel: %s (0x%08lx) failed: %s", what, req, strerror(errno));
    return -1;
}

struct transfer {
    uint8_t multi_id, reserved, part_id, part_num;
    uint32_t bytes;
    uint64_t tx_buf;
};

static int running_as_wanted(int fd) {
    uint8_t on = 0;
    uint16_t bits = 0;
    uint32_t bytes = 0, iv = 0;
    return ioctl(fd, REQ_GET_TIMER, &on) == 0 && on && ioctl(fd, REQ_GET_BITS, &bits) == 0 && bits == 32 &&
           ioctl(fd, REQ_GET_BYTES, &bytes) == 0 && bytes == FRAME && ioctl(fd, REQ_GET_INTERVAL, &iv) == 0 &&
           iv == INTERVAL_MS;
}

static int open_panel(char *info, size_t infolen, int keep_timer) {
    int fd = open(PANEL_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        snprintf(info, infolen, "panel: cannot open %s: %s", PANEL_PATH, strerror(errno));
        return -1;
    }
    uint16_t bits = 32;
    uint8_t endian = 1, current_endian = 0, off = 0, on = 1;
    uint32_t bytes = FRAME, interval = INTERVAL_MS;
    int taken = keep_timer && running_as_wanted(fd);
    if (keep_timer && (!taken || ioctl(fd, REQ_GET_ENDIAN, &current_endian) != 0 || current_endian != endian)) {
        snprintf(info, infolen, "panel: standby refused because the sampler's timer or byte order could not be verified");
        close(fd);
        return -1;
    }
    if (!taken && (step(fd, "timer off", REQ_SET_TIMER, &off, info, infolen) ||
               step(fd, "set bits", REQ_SET_BITS, &bits, info, infolen) ||
               step(fd, "set endian", REQ_SET_ENDIAN, &endian, info, infolen) ||
               step(fd, "set bytes", REQ_SET_BYTES, &bytes, info, infolen) ||
               step(fd, "set interval", REQ_SET_INTERVAL, &interval, info, infolen))) {
        close(fd);
        return -1;
    }
    P.fd = fd;
    P.have = 0;
    P.frames = P.bad = 0;
    if (!taken && step(fd, "timer on", REQ_SET_TIMER, &on, info, infolen)) {
        close(fd);
        P.fd = -1;
        return -1;
    }
    snprintf(info, infolen, "panel: %s ok (%s)", PANEL_PATH, taken ? "taken over running" : "set up");
    return 0;
}

int panel_is_open(void) { return P.fd >= 0; }

int panel_frames(void) { return (int)P.frames; }

void panel_power_mark(const char *path) {
    P.mark = path && *path ? path : NULL;
    P.marked = P.mark && access(P.mark, F_OK) == 0;
}

int panel_power_off(void) { return P.fd >= 0 && !P.power_seen_on && P.power_off_frames >= POWER_OFF_FRAMES; }

static uint16_t word(const uint8_t *p) {
    return (uint16_t)(p[0] << 8 | p[1]);
}

static int add(InputEvent *out, int n, int max, InputKind k, int value, int x, int y) {
    if (n < max) out[n] = (InputEvent){k, value, x, y}, n++;
    return n;
}

static int decode(const uint8_t *f, InputEvent *out, int n, int max) {
    uint16_t sel = word(f + SELECTOR), k1 = word(f + KNOB1);
    if (P.have) {
        int16_t d = (int16_t)(uint16_t)(sel - P.selector);
        int16_t d1 = (int16_t)(uint16_t)(k1 - P.knob1);
        if (d) n = add(out, n, max, IN_TURN, d, 0, 0);
        if (d1) n = add(out, n, max, IN_TURN, d1, 0, 0);
        uint8_t pressed1 = (uint8_t)(f[1] & ~P.buttons[1]), pressed2 = (uint8_t)(f[2] & ~P.buttons[2]);
        if (pressed1 & 0x02) n = add(out, n, max, IN_PUSH, 0, 0, 0);
        if (pressed2 & 0x08) n = add(out, n, max, IN_PUSH, 0, 0, 0); /* PLAY launches too */
        if (pressed1 & 0x04) n = add(out, n, max, IN_BACK, 0, 0, 0);
        if (pressed1 & 0x08) n = add(out, n, max, IN_HOME, 0, 0, 0);
        /* POWER: when its bit goes to 0, as the unit's own software does */
        if (P.buttons[POWER_BYTE] & ~f[POWER_BYTE] & POWER_BIT) n = add(out, n, max, IN_POWER, 0, 0, 0);
    }
    if (f[POWER_BYTE] & POWER_BIT) {
        P.power_seen_on = 1;
        P.power_off_frames = 0;
        if (P.mark && !P.marked) {
            FILE *made = fopen(P.mark, "w");
            if (made) fclose(made);
            P.marked = 1;
        }
    } else if (P.power_off_frames < POWER_OFF_FRAMES && ++P.power_off_frames == POWER_OFF_FRAMES && P.marked &&
               !P.power_seen_on) {
        boot_log("panel: POWER was switched off before the menu came up");
        n = add(out, n, max, IN_POWER, 0, 0, 0);
    }
    /* Buttons held in the first frame (the push that started nothing) are the reference, never a press. */
    P.selector = sel, P.knob1 = k1;
    memcpy(P.buttons, f, sizeof P.buttons);
    P.have = 1;

    int rx = word(f + TOUCH_X), ry = word(f + TOUCH_Y);
    /* Without a finger both are 0, which a low calibration would have on the screen */
    int inside = rx >= 10 && ry >= 10 && rx >= touch.right - 27 && rx <= touch.left + 27 && ry >= touch.top - 42 &&
                 ry <= touch.bottom + 42;
    if (!inside) {
        if (P.touch_down) n = add(out, n, max, IN_TOUCH_UP, 0, P.tx, P.ty);
        P.touch_down = P.touch_good = 0;
        return n;
    }
    if (P.touch_good && (abs(rx - P.last_rx) > 48 || abs(ry - P.last_ry) > 48) && !P.touch_down) P.touch_good = 0;
    P.touch_good++;
    P.last_rx = rx, P.last_ry = ry;
    int x = on_screen(40 + (rx - touch.left) * 720.0 / (touch.right - touch.left), SCREEN_W);
    int y = on_screen(29 + (ry - touch.top) * 405.0 / (touch.bottom - touch.top), SCREEN_H);
    P.tx = x, P.ty = y;
    if (!P.touch_down && P.touch_good >= 3) {
        P.touch_down = 1;
        n = add(out, n, max, IN_TOUCH_DOWN, 0, x, y);
    }
    return n;
}

static int poll_frames(InputEvent *out, int max) {
    uint8_t f[FRAME];
    int n = 0;
    /* At most 32 frames a call (the driver delivers one every few ms; the loop calls this every frame). */
    for (int i = 0; i < 32; i++) {
        /* poll first: do not rely on the driver honouring O_NONBLOCK in read() */
        struct pollfd p = {P.fd, POLLIN, 0};
        if (poll(&p, 1, 0) <= 0 || !(p.revents & POLLIN)) break;
        ssize_t r = read(P.fd, f, FRAME);
        if (r != FRAME) break;
        if (f[0] != 0x01 || crc_x25(f, 124) != (uint16_t)(f[124] | f[125] << 8)) {
            P.bad++;
            continue;
        }
        P.frames++;
        n = decode(f, out, n, max);
    }
    return n;
}

int panel_poll(InputEvent *out, int max) {
    pthread_mutex_lock(&lock);
    int n = P.fd < 0 ? 0 : poll_frames(out, max);
    P.polled = boot_now();
    pthread_mutex_unlock(&lock);
    return n;
}

void panel_close(void) {
    if (P.fd < 0) return;
    pthread_mutex_lock(&lock);
    uint8_t off = 0;
    (void)ioctl(P.fd, REQ_SET_TIMER, &off);
    close(P.fd);
    P.fd = -1;
    P.polled = 0;
    pthread_mutex_unlock(&lock);
    boot_log("panel: closed (frames=%ld bad_crc=%ld)", P.frames, P.bad);
}

/* The sampler hands off the frame the driver is already repeating. Only the standby bit and CRC change. */
static int saved_frame(const char *path, uint8_t *f) {
    FILE *in = fopen(path, "rb");
    if (!in) return 0;
    int ok = fread(f, 1, FRAME, in) == FRAME && fgetc(in) == EOF && !ferror(in);
    fclose(in);
    if (!ok || f[0] != 0x02 || (f[103] & 1) || f[110] != 4 || f[119] != 0xaa ||
        crc_x25(f, 124) != (uint16_t)(f[124] | f[125] << 8)) return 0;
    for (int i = 1; i <= 96; ++i) if (f[i] > 74) return 0;
    return 1;
}

/* POWER now: 1 off, 0 on, -1 unreadable. The first reply can predate the handoff, and one with a wrong header or CRC
 * says nothing. The answer is what four in a row agree on. */
static int power_held(void) {
    uint8_t f[FRAME];
    int last = -1, same = 0;
    for (int i = 0; i < 40 && same < 4; i++) {
        struct pollfd p = {P.fd, POLLIN, 0};
        if (poll(&p, 1, 100) != 1 || p.revents != POLLIN || read(P.fd, f, FRAME) != FRAME) return -1;
        if (i == 0 || f[0] != 0x01 || crc_x25(f, 124) != (uint16_t)(f[124] | f[125] << 8)) continue;
        int held = !(f[POWER_BYTE] & POWER_BIT);
        same = held == last ? same + 1 : 1;
        last = held;
    }
    return same < 4 ? -1 : last;
}

/* The menu hangs (a stick that no longer answers holds whoever reads or writes it) and POWER is off: it cannot do its
 * part any more, so this thread ends the program as POWER does. The mark tells the runner, for the case that the kernel
 * does not let the program go either. */
static void *power_watch(void *arg) {
    (void)arg;
    double off_since = 0;
    for (;;) {
        usleep(500000);
        pthread_mutex_lock(&lock);
        double now = boot_now();
        int hung = P.fd >= 0 && P.polled > 0 && now - P.polled > HUNG_S && (P.power_seen_on || P.marked);
        int off = hung && power_held() == 1;
        pthread_mutex_unlock(&lock);
        if (!off) off_since = 0;
        else if (off_since == 0) off_since = now;
        else if (now - off_since > HUNG_POWER_S) {
            char path[300];
            snprintf(path, sizeof path, "%s.hung", P.mark);
            FILE *made = fopen(path, "w");
            if (made) fclose(made);
            _exit(EXIT_POWER);
        }
    }
    return NULL;
}

int panel_open(char *info, size_t infolen) {
    static int watched;
    pthread_mutex_lock(&lock);
    int bad = open_panel(info, infolen, 0);
    P.polled = boot_now();
    pthread_mutex_unlock(&lock);
    pthread_t t;
    if (!bad && !watched && P.mark && pthread_create(&t, NULL, power_watch, NULL) == 0) {
        pthread_detach(t);
        watched = 1;
    }
    return bad;
}

int panel_power_state(void) {
    char info[160];
    if (open_panel(info, sizeof info, 0)) {
        boot_log("%s", info);
        return 1;
    }
    int held = power_held();
    panel_close();
    return held == 1 ? 0 : held == 0 ? 2 : 1;
}

/* A frame for the driver to repeat until it gets another one or its timer stops. */
static int send_frame(uint8_t *frame, char *info, size_t infolen) {
    uint16_t c = crc_x25(frame, 124);
    frame[124] = (uint8_t)c, frame[125] = (uint8_t)(c >> 8);
    struct transfer t;
    memset(&t, 0, sizeof t);
    t.part_num = 1;
    t.bytes = FRAME;
    t.tx_buf = (uintptr_t)frame;
    return step(P.fd, "TX", REQ_MESSAGE, &t, info, infolen);
}

int panel_mute(void) {
    char info[160];
    uint8_t frame[FRAME] = {[0] = 0x02, [102] = 1, [110] = 4, [119] = 0xaa};
    if (open_panel(info, sizeof info, 0) || send_frame(frame, info, sizeof info)) {
        boot_log("%s", info);
        panel_close();
        return -1;
    }
    usleep(50000); /* a few frames on the way */
    return 0;
}

int panel_standby_now(int keep_timer, const char *frame_path, int check_power) {
    char info[160];
    if (open_panel(info, sizeof info, keep_timer)) {
        boot_log("%s", info);
        return 1;
    }
    boot_log("%s", info);
    uint8_t frame[FRAME] = {[0] = 0x02, [102] = 1, [103] = 1, [110] = 4, [119] = 0xaa};
    if (check_power) frame[102] = 0; /* nothing plays by now, and the unit's own standby does not mute either */
    if (frame_path) {
        if (!saved_frame(frame_path, frame)) {
            boot_log("panel: invalid sampler frame, standby refused");
            close(P.fd);
            P.fd = -1;
            return 1;
        }
        frame[103] |= 1;
    }
    if (check_power) {
        int held = power_held();
        if (held != 1) {
            boot_log("panel: %s, standby cancelled", held < 0 ? "cannot verify POWER" : "POWER released");
            close(P.fd);
            P.fd = -1;
            return held == 0 ? 2 : 1;
        }
    }
    boot_log("panel: standby requested");
    /* The panel cuts the power within a few frames; the request is repeated until then. */
    double deadline = boot_now() + 20.0;
    do {
        if (send_frame(frame, info, sizeof info)) {
            boot_log("%s", info);
            panel_close();
            return 1;
        }
        usleep(250000);
    } while (boot_now() < deadline);
    boot_log("panel: standby did not cut the power within 20 s");
    panel_close();
    return 1;
}
