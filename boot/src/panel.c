/* The panel link /dev/subucom_spi0.1: 128-byte frames with the buttons, the encoder counters and the LCD's touch.
 *
 * From the freesp16 boot menu 1.3.0 (src/panel.c, GPL-3.0-or-later) with DriftOS's standby hand-off. Changed here: the
 * DJS-1000 layout is gone, and MODE is reported while it is held, for EMBER16's "hold MODE for the menu".
 *
 * Header byte 0 = 0x01, CRC-16/X-25 over bytes 0..123 stored little-endian at 124. Buttons: byte 1 bit 1 = SELECT push,
 * bit 2 = BACK, bit 3 = HOME; byte 2 bit 3 = PLAY, bit 5 = MODE. Written from the sp16-emulator's public documentation
 * (panel_map.py, hardware_stub.c), never from firmware code:
 *   - SELECT encoder: cumulative big-endian 16-bit counter at 0x3c (+ = clockwise); knob 1 at 0x30;
 *   - LCD touch: raw big-endian X at 0x2c, Y at 0x2e, contact inside X 45..967 / Y 45..908, (0, 0) = released;
 *     screen = round((940 - rawX) * 720 / 868) + 40, round((rawY - 87) * 405 / 779) + 29;
 *   - normal open() resets and starts the timer. --standby --keep-timer requires a running link from the sampler.
 *     Only --standby sends a TX frame. A panel receipt keeps the sampler's lamps and HardMute state. For a
 *     physical POWER request verify the active-low input again just before setting the standby bit. */
#include "boot.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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
} P = {-1, 0, 0, 0, {0}, 0, 0, 0, 0, 0, 0, 0, 0};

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

int panel_open(char *info, size_t infolen) { return open_panel(info, infolen, 0); }

int panel_frames(void) { return (int)P.frames; }

int panel_mode_held(void) { return P.have && (P.buttons[2] & 0x20); }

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
    }
    /* Buttons held in the first frame (the push that started nothing) are the reference, never a press. */
    P.selector = sel, P.knob1 = k1;
    memcpy(P.buttons, f, sizeof P.buttons);
    P.have = 1;

    int rx = word(f + TOUCH_X), ry = word(f + TOUCH_Y);
    int inside = rx >= 45 && rx <= 967 && ry >= 45 && ry <= 908;
    if (!inside) {
        if (P.touch_down) n = add(out, n, max, IN_TOUCH_UP, 0, P.tx, P.ty);
        P.touch_down = P.touch_good = 0;
        return n;
    }
    if (P.touch_good && (abs(rx - P.last_rx) > 48 || abs(ry - P.last_ry) > 48) && !P.touch_down) P.touch_good = 0;
    P.touch_good++;
    P.last_rx = rx, P.last_ry = ry;
    int x = (int)((940 - rx) * 720.0 / 868.0 + (rx <= 940 ? 0.5 : -0.5)) + 40;
    int y = (int)((ry - 87) * 405.0 / 779.0 + (ry >= 87 ? 0.5 : -0.5)) + 29;
    P.tx = x, P.ty = y;
    if (!P.touch_down && P.touch_good >= 3) {
        P.touch_down = 1;
        n = add(out, n, max, IN_TOUCH_DOWN, 0, x, y);
    }
    return n;
}

int panel_poll(InputEvent *out, int max) {
    if (P.fd < 0) return 0;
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

void panel_close(void) {
    if (P.fd < 0) return;
    uint8_t off = 0;
    (void)ioctl(P.fd, REQ_SET_TIMER, &off);
    close(P.fd);
    P.fd = -1;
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

/* The first reply can predate the handoff. Wait for a new exchange with a valid header and CRC.
 * A missing or corrupt sample cannot authorize a power cut. */
static int power_held(void) {
    uint8_t f[FRAME];
    for (int i = 0; i < 2; ++i) {
        struct pollfd p = {P.fd, POLLIN, 0};
        if (poll(&p, 1, 100) != 1 || p.revents != POLLIN || read(P.fd, f, FRAME) != FRAME) return -1;
    }
    if (f[0] != 0x01 || crc_x25(f, 124) != (uint16_t)(f[124] | f[125] << 8)) return -1;
    return !(f[5] & 0x10);
}

int panel_standby_now(int keep_timer, const char *frame_path, int check_power) {
    char info[160];
    if (open_panel(info, sizeof info, keep_timer)) {
        boot_log("%s", info);
        return 1;
    }
    boot_log("%s", info);
    uint8_t frame[FRAME] = {[0] = 0x02, [102] = 1, [103] = 1, [110] = 4, [119] = 0xaa};
    if (frame_path) {
        if (!saved_frame(frame_path, frame)) {
            boot_log("panel: invalid sampler frame, standby refused");
            close(P.fd);
            P.fd = -1;
            return 1;
        }
        frame[103] |= 1;
    }
    uint16_t c = crc_x25(frame, 124);
    frame[124] = (uint8_t)c, frame[125] = (uint8_t)(c >> 8);
    struct transfer t;
    memset(&t, 0, sizeof t);
    t.part_num = 1;
    t.bytes = FRAME;
    t.tx_buf = (uintptr_t)frame;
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
        if (step(P.fd, "standby TX", REQ_MESSAGE, &t, info, sizeof info)) {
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
