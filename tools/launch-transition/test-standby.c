/* Host check for the patched VHS panel handoff. Use synthetic packets and a socket pair, never a real panel. */
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int link_fds[2], order, sent, timer_writes;
static uint8_t last[128];

static int test_open(const char *path, int flags) {
    (void)path;
    (void)flags;
    return dup(link_fds[0]);
}
static int test_ioctl(int fd, unsigned long req, void *arg);
#define open test_open
#define ioctl test_ioctl
#include "panel.c"
#undef ioctl
#undef open

const Unit *unit(void) {
    static const Unit sp = {.id = UNIT_SP16, .name = "test"};
    return &sp;
}
void bm_log(const char *fmt, ...) { (void)fmt; }
double bm_now(void) {
    static double clock;
    return clock += 21; /* end the retry loop after the first transmission */
}

static int test_ioctl(int fd, unsigned long req, void *arg) {
    (void)fd;
    switch (req) {
    case REQ_GET_BITS: *(uint16_t *)arg = 32; break;
    case REQ_GET_BYTES: *(uint32_t *)arg = FRAME; break;
    case REQ_GET_INTERVAL: *(uint32_t *)arg = 3; break;
    case REQ_GET_TIMER: *(uint8_t *)arg = 1; break;
    case 0x40017008UL:
        if (order < 0) return -1;
        *(uint8_t *)arg = (uint8_t)order;
        break;
    case REQ_MESSAGE: {
        struct transfer *t = arg;
        assert(t->bytes == FRAME && t->part_num == 1);
        memcpy(last, (const void *)(uintptr_t)t->tx_buf, FRAME);
        ++sent;
        break;
    }
    case REQ_SET_TIMER: ++timer_writes; break;
    default: assert(0 && "unexpected panel configuration change");
    }
    return 0;
}

static void seal(uint8_t *f) {
    uint16_t crc = crc_x25(f, 124);
    f[124] = (uint8_t)crc;
    f[125] = (uint8_t)(crc >> 8);
}
static void reply(int held, int corrupt) {
    uint8_t f[FRAME] = {1};
    f[5] = held ? 0 : 0x10;
    seal(f);
    if (corrupt) f[124] ^= 1;
    assert(write(link_fds[1], f, FRAME) == FRAME);
}

int main(void) {
    char path[] = "/tmp/standby-test-XXXXXX";
    int file = mkstemp(path);
    assert(file >= 0);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, link_fds) == 0);
    for (int mute = 0; mute <= 1; ++mute) {
        /* USB CONNECT may be lit when DriftOS hands the frame to the launcher. */
        uint8_t f[FRAME] = {2, 74, 12, 3, [99] = 32, [101] = (uint8_t)!mute, [102] = (uint8_t)mute,
                            [110] = 4, [119] = 0xaa};
        seal(f);
        assert(pwrite(file, f, FRAME, 0) == FRAME);
        sent = timer_writes = 0;
        for (order = -1; order <= 0; ++order) assert(panel_standby_now(1, path, 0) == 1);
        reply(1, 0);
        reply(0, 0);
        assert(panel_standby_now(1, path, 1) == 2); /* release after a cached press */
        reply(1, 0);
        reply(1, 1);
        assert(panel_standby_now(1, path, 1) == 1);
        assert(panel_standby_now(1, path, 1) == 1); /* no fresh input */
        assert(!sent && !timer_writes);
        reply(0, 0);
        reply(1, 0);
        panel_standby_now(1, path, 1);
        f[103] = 1;
        seal(f);
        assert(sent == 1 && !memcmp(f, last, FRAME));
        panel_standby_now(1, path, 0); /* software request, no physical key */
        assert(sent == 2 && !memcmp(f, last, FRAME));
        assert(pwrite(file, f, FRAME, 0) == FRAME);
        panel_standby_now(1, path, 0); /* reject an already-latched input frame */
        assert(sent == 2);
    }
    close(link_fds[0]);
    close(link_fds[1]);
    close(file);
    unlink(path);
    puts("PASS standby frame, independent mute, POWER release, bad or stale RX, byte order and software request");
}
