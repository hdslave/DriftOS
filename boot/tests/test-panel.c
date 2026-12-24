/* The link to the panel (boot/src/panel.c): POWER in the menu, and the frames that mute it and switch the unit off. Made-up
 * frames and a socket pair, never a real panel. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int link_fds[2], order = 1, sent, timer_writes, busy, real_clock;
static uint8_t last[128];

static int test_open(const char *path, int flags) {
    (void)path;
    (void)flags;
    return dup(link_fds[0]);
}
static int test_ioctl(int fd, unsigned long req, void *arg);
/* The thread that ends a menu which hangs goes by the clock, so only test_hung has it. */
static int test_thread(pthread_t *t, const pthread_attr_t *a, void *(*run)(void *), void *arg) {
    return real_clock ? pthread_create(t, a, run, arg) : EAGAIN;
}
#define HUNG_S 1
#define HUNG_POWER_S 1
#define open test_open
#define ioctl test_ioctl
#define pthread_create test_thread
#include "panel.c"
#undef ioctl
#undef pthread_create
#undef open

void boot_log(const char *fmt, ...) { (void)fmt; }
double boot_now(void) {
    static double clock;
    struct timespec t;
    if (!real_clock) return clock += 21; /* ends the retry loop after the first transmission */
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static int test_ioctl(int fd, unsigned long req, void *arg) {
    (void)fd;
    switch (req) {
    case REQ_GET_BITS: *(uint16_t *)arg = 32; break;
    case REQ_GET_BYTES: *(uint32_t *)arg = FRAME; break;
    case REQ_GET_INTERVAL: *(uint32_t *)arg = 3; break;
    case REQ_GET_TIMER: *(uint8_t *)arg = 1; break;
    case REQ_GET_ENDIAN:
        if (order < 0) return -1;
        *(uint8_t *)arg = (uint8_t)order;
        break;
    case REQ_MESSAGE: {
        struct transfer *t = arg;
        assert(t->bytes == FRAME && t->part_num == 1);
        memcpy(last, (const void *)(uintptr_t)t->tx_buf, FRAME);
        assert(crc_x25(last, 124) == (last[124] | last[125] << 8));
        ++sent;
        break;
    }
    case REQ_SET_TIMER: ++timer_writes; break;
    case REQ_SET_BITS:
        if (busy > 0) return --busy, errno = EBUSY, -1;
        break;
    case REQ_SET_ENDIAN: case REQ_SET_BYTES: case REQ_SET_INTERVAL: break;
    default: assert(0 && "unexpected request");
    }
    return 0;
}

static void seal(uint8_t *f) {
    uint16_t crc = crc_x25(f, 124);
    f[124] = (uint8_t)crc;
    f[125] = (uint8_t)(crc >> 8);
}
/* times replies of the panel with POWER off or on */
static void reply(int off, int times) {
    for (int i = 0; i < times; i++) {
        uint8_t f[FRAME] = {1};
        f[5] = off ? 0 : 0x10;
        seal(f);
        assert(write(link_fds[1], f, FRAME) == FRAME);
    }
}
static void damaged(int off) {
    uint8_t f[FRAME] = {1};
    f[5] = off ? 0 : 0x10;
    seal(f);
    f[124] ^= 1;
    assert(write(link_fds[1], f, FRAME) == FRAME);
}
static void drain(void) {
    uint8_t f[FRAME];
    while (recv(link_fds[0], f, FRAME, MSG_DONTWAIT) > 0) {}
}
static int powers(void) { /* how often the menu is told of POWER */
    InputEvent e[16];
    int n = 0;
    for (int k = 0; k < 4; k++)
        for (int i = 0, got = panel_poll(e, 16); i < got; i++) n += e[i].kind == IN_POWER;
    return n;
}
static void menu(const char *mark) { /* a new one */
    char info[200];
    if (P.fd >= 0) panel_close();
    drain();
    memset(&P, 0, sizeof P);
    P.fd = -1;
    panel_power_mark(mark);
    assert(panel_open(info, sizeof info) == 0);
}

static void test_standby(int file, const char *path) {
    for (int mute = 0; mute <= 1; ++mute) {
        /* USB CONNECT may be lit when DriftOS hands the frame to the launcher. */
        uint8_t f[FRAME] = {2, 74, 12, 3, [99] = 32, [101] = (uint8_t)!mute, [102] = (uint8_t)mute, [110] = 4, [119] = 0xaa};
        seal(f);
        assert(pwrite(file, f, FRAME, 0) == FRAME);
        sent = timer_writes = 0;
        for (order = -1; order <= 0; ++order) assert(panel_standby_now(1, path, 0) == 1);
        order = 1;
        reply(1, 1), reply(0, 4);
        assert(panel_standby_now(1, path, 1) == 2); /* back on after a cached "off" */
        reply(1, 3);
        assert(panel_standby_now(1, path, 1) == 1); /* too few to say */
        for (int i = 0; i < 3; i++) reply(1, 1), damaged(1);
        assert(panel_standby_now(1, path, 1) == 1); /* damaged ones do not count */
        assert(panel_standby_now(1, path, 1) == 1); /* nothing comes */
        assert(!sent && !timer_writes);
        reply(0, 1), reply(1, 4);
        panel_standby_now(1, path, 1);
        f[103] = 1;
        seal(f);
        assert(sent == 1 && !memcmp(f, last, FRAME));
        panel_standby_now(1, path, 0); /* asked for on the screen, not with the switch */
        assert(sent == 2 && !memcmp(f, last, FRAME));
        assert(pwrite(file, f, FRAME, 0) == FRAME);
        panel_standby_now(1, path, 0); /* one that already has the bit is not the sampler's */
        assert(sent == 2);
    }
    /* The launcher's own: off with the switch without a mute, as the unit's own software does it */
    drain(), sent = 0;
    reply(1, 5);
    panel_standby_now(0, NULL, 1);
    assert(sent == 1 && last[0] == 2 && last[102] == 0 && last[103] == 1 && last[110] == 4 && last[119] == 0xaa);
    panel_standby_now(0, NULL, 0);
    assert(sent == 2 && last[102] == 1 && last[103] == 1);
    puts("PASS standby: the frame, the mute, POWER back on, damaged and stale replies, the byte order");
}

static void test_power(const char *mark) {
    menu(mark);
    reply(0, 3), reply(1, 1);
    assert(powers() == 1 && access(mark, F_OK) == 0); /* switched off, and seen on before */
    reply(1, 60);
    assert(powers() == 0 && !panel_power_off()); /* told once */
    reply(0, 1), reply(1, 1);
    assert(powers() == 1);

    menu(mark); /* a later menu, with POWER off from its first reply on */
    reply(1, 39), reply(0, 1);
    assert(powers() == 0);
    menu(mark);
    reply(1, 39);
    assert(powers() == 0);
    reply(1, 1);
    assert(powers() == 1);

    unlink(mark);
    menu(mark); /* never seen on: the menu itself waits a second */
    reply(1, 60);
    assert(powers() == 0 && panel_power_off() && access(mark, F_OK) != 0);
    reply(0, 1);
    assert(powers() == 0 && !panel_power_off());

    unlink(mark);
    menu(mark);
    damaged(0), damaged(1), damaged(0), damaged(1);
    assert(powers() == 0 && access(mark, F_OK) != 0);
    panel_close();

    reply(1, 5);
    assert(panel_power_state() == 0);
    drain(), reply(1, 1), reply(0, 4);
    assert(panel_power_state() == 2);
    drain();
    assert(panel_power_state() == 1);
    puts("PASS POWER: off and on in the menu, off before it came up, stale and damaged replies");
}

static void test_mute_and_set_up(void) {
    char info[200];
    sent = 0;
    assert(panel_mute() == 0 && sent == 1 && last[102] == 1 && last[103] == 0 && panel_is_open());
    panel_close();
    busy = 3; /* a transfer was under way */
    assert(panel_open(info, sizeof info) == 0 && busy == 0);
    panel_close();
    busy = 99;
    assert(panel_open(info, sizeof info) != 0 && !panel_is_open());
    busy = 0;
    puts("PASS the mute, and a link that is busy at first");
}

/* The menu hangs on a stick that does not answer, and POWER goes off */
static void test_hung(const char *mark) {
    char hung[300];
    int status;
    snprintf(hung, sizeof hung, "%s.hung", mark);
    fflush(stdout);
    drain();
    const pid_t child = fork();
    if (child == 0) {
        alarm(20);
        real_clock = 1;
        menu(mark);
        reply(0, 2);
        powers();
        for (;;) drain(), reply(1, 60), usleep(100000);
    }
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == EXIT_POWER);
    assert(access(hung, F_OK) == 0);
    unlink(hung);
    puts("PASS a menu that hangs is ended when POWER goes off");
}

int main(void) {
    char path[] = "/tmp/panel-test-XXXXXX", mark[64];
    int file = mkstemp(path);
    assert(file >= 0);
    snprintf(mark, sizeof mark, "%s.on", path);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, link_fds) == 0);
    test_standby(file, path);
    test_power(mark);
    test_mute_and_set_up();
    test_hung(mark);
    close(file);
    unlink(path);
    unlink(mark);
    return 0;
}
