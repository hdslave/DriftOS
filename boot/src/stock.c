/* The unit's own software: stopping it, and hiding the pointer that its X server shows.
 * From EMBER16's boot menu (boot/ember16boot.c, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0). */
#include "boot.h"

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define QUIET_S 0.5   /* no file is open for writing: a save of several files has short gaps */
#define STILL_S 3     /* or some are, and nothing happens to them: files that it always keeps open */
#define MOST_S 10     /* and then in any case */

static int stock_pids(int *pids, int max)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    int n = 0;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL && n < max) {
        char path[64], comm[64] = "", st[256] = "";
        FILE *f;
        const int pid = atoi(e->d_name);
        if (pid <= 1) continue;
        snprintf(path, sizeof path, "/proc/%d/comm", pid);
        if (!(f = fopen(path, "r"))) continue;
        if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0;
        fclose(f);
        if (strcmp(comm, "EP085_Main_R")) continue;
        snprintf(path, sizeof path, "/proc/%d/stat", pid);
        if ((f = fopen(path, "r"))) {
            if (fgets(st, sizeof st, f)) { const char *p = strrchr(st, ')'); if (p && p[1] == ' ' && p[2] == 'Z') { fclose(f); continue; } }
            fclose(f);
        }
        pids[n++] = pid;
    }
    closedir(d);
    return n;
}

int stock_running(void)
{
    int pid;
    return stock_pids(&pid, 1) > 0;
}

/* The files that it has open for writing where a user's work is. `sum` changes when one is opened, written or closed. */
static int files_written(const int *pids, int n, unsigned *sum)
{
    static const char *const work[] = {"/mnt/emmc/", "/media/", "/root/data/"};
    int i, count = 0;
    *sum = 2166136261u;
    for (i = 0; i < n; i++) {
        char path[80], at[PATH_LEN], all[PATH_LEN + 100];
        struct dirent *e;
        DIR *d;
        snprintf(path, sizeof path, "/proc/%d/fd", pids[i]);
        if (!(d = opendir(path))) continue;
        while ((e = readdir(d)) != NULL) {
            const int fd = atoi(e->d_name);
            long long pos = 0;
            unsigned flags = 0, k;
            struct stat st;
            const char *c;
            FILE *f;
            snprintf(path, sizeof path, "/proc/%d/fd/%d", pids[i], fd);
            const ssize_t len = readlink(path, at, sizeof at - 1);
            if (e->d_name[0] == '.' || len <= 0) continue;
            at[len] = 0;
            for (k = 0; k < 3 && strncmp(at, work[k], strlen(work[k])); k++) {}
            if (k == 3) continue;
            if (stat(path, &st)) st.st_size = 0;
            snprintf(path, sizeof path, "/proc/%d/fdinfo/%d", pids[i], fd);
            if (!(f = fopen(path, "r"))) continue;
            if (fscanf(f, "pos: %lld flags: %o", &pos, &flags) == 2 && (flags & O_ACCMODE) != O_RDONLY) {
                count++;
                snprintf(all, sizeof all, "%d %d %s %lld %lld;", pids[i], fd, at, pos, (long long)st.st_size);
                for (c = all; *c; c++) *sum = (*sum ^ (unsigned char)*c) * 16777619u;
            }
            fclose(f);
        }
        closedir(d);
    }
    return count;
}

/* A save takes the place of the old file from its first byte on: cut off there, both are gone. The stick can come in just
 * then. */
static void let_it_save(const int *pids, int n)
{
    const double from = boot_now();
    double since = from, now = from;
    unsigned sum, last;
    int open_ones = files_written(pids, n, &last);
    while (now - since < (open_ones ? STILL_S : QUIET_S) && now - from < MOST_S) {
        usleep(50000);
        open_ones = files_written(pids, n, &sum);
        now = boot_now();
        if (sum != last) last = sum, since = now;
    }
    if (now - from > 1) boot_log("stock: waited %.1f s for its files, %d still open", now - from, open_ones);
}

int stock_stop(void)
{
    int pids[16], n = stock_pids(pids, 16), i, t;
    if (n == 0) return 0;
    let_it_save(pids, n);
    n = stock_pids(pids, 16); /* a number can belong to something else by now */
    for (i = 0; i < n; i++) { boot_log("stock: SIGKILL pid %d", pids[i]); kill(pids[i], SIGKILL); }   /* never SIGTERM */
    for (t = 0; t < 200 && stock_pids(pids, 16) > 0; t++) usleep(10000);
    if (stock_pids(pids, 16) > 0) { boot_log("stock: still there after 2 s"); return -1; }
    return n;
}

typedef struct { unsigned long pixel; unsigned short red, green, blue; char flags, pad; } XColour;

int cursor_hide(int seconds)
{
    void *lib = dlopen("libX11.so.6", RTLD_NOW);
    void *(*open_)(const char *); int (*screen_)(void *); unsigned long (*root_)(void *, int);
    unsigned long (*pixmap_)(void *, unsigned long, unsigned, unsigned, unsigned);
    unsigned long (*pcursor_)(void *, unsigned long, unsigned long, XColour *, XColour *, unsigned, unsigned);
    int (*define_)(void *, unsigned long, unsigned long); int (*flush_)(void *); int (*close_)(void *); int (*mode_)(void *, int);
    int (*tree_)(void *, unsigned long, unsigned long *, unsigned long *, unsigned long **, unsigned *); int (*free_)(void *);
    void *d; unsigned long root, pix, cur; XColour black; double t0;
    int n = 0;
    if (!lib) { boot_log("cursor: no libX11"); return 1; }
    open_ = dlsym(lib, "XOpenDisplay"); screen_ = dlsym(lib, "XDefaultScreen"); root_ = dlsym(lib, "XRootWindow");
    pixmap_ = dlsym(lib, "XCreatePixmap"); pcursor_ = dlsym(lib, "XCreatePixmapCursor"); define_ = dlsym(lib, "XDefineCursor");
    flush_ = dlsym(lib, "XFlush"); close_ = dlsym(lib, "XCloseDisplay"); mode_ = dlsym(lib, "XSetCloseDownMode");
    tree_ = dlsym(lib, "XQueryTree"); free_ = dlsym(lib, "XFree");
    if (!open_ || !screen_ || !root_ || !pixmap_ || !pcursor_ || !define_ || !flush_ || !close_ || !mode_ || !tree_ || !free_) return 1;
    if (!(d = open_(":0"))) { boot_log("cursor: no X display"); return 1; }
    root = root_(d, screen_(d));
    pix = pixmap_(d, root, 1, 1, 1);
    memset(&black, 0, sizeof black);
    cur = pcursor_(d, pix, pix, &black, &black, 0, 0);
    mode_(d, 1);                                       /* RetainPermanent: the blank cursor outlives this client */
    t0 = boot_now();
    do {                                               /* the root + every top-level window (the app's appears later) */
        unsigned long r2, par, *kids = NULL; unsigned nk = 0, i;
        define_(d, root, cur);
        if (tree_(d, root, &r2, &par, &kids, &nk)) { for (i = 0; i < nk; i++) define_(d, kids[i], cur); if (kids) free_(kids); }
        flush_(d); n++;
        if (boot_now() - t0 < seconds) usleep(500000);
    } while (boot_now() - t0 < seconds);
    close_(d);
    boot_log("cursor: hidden (%d passes)", n);
    return 0;
}
