/* Starts a program that brings Linux 6.12 (kernel=6.12 in its app.ini). The unit's own Linux loads the new kernel from RAM
 * and jumps into it; nothing is written inside the unit, and switching it off and on brings its own Linux back.
 *
 * The files, the order of the steps and the words for the kernel are those of the boot contract that EMBER16 and the 6.12
 * kernel share (BOOT-CONTRACT.md 0.4, sections 2 and 6, (C) 2026 the EMBER16 authors, MIT), as of labestiaroot/newkernel
 * 8a6311e64b3e. How the picture is kept through the change is from its bootmenu/boot/launch612.sh (AGPL-3.0-only).
 * DriftOS, AGPL-3.0-only. */
#include "animation/animation.h"
#include "install/install.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <unistd.h>

#define UNITS_LINUX "3.0.101" /* what the loader is made for */
#define MOST_IMAGE (64 << 20)
#define MOST_LOADER (4 << 20)
#define MOST_WORDS 960 /* the loader takes 1023 and adds some of its own */

/* On a PC nothing of the computer's is touched: /sys is below $BOOTMENU_ROOT, and the loader's parameters go to a file. */
#ifdef BM_HOST
static const char* sys_root(void)
{
    const char* root = getenv("BOOTMENU_ROOT");
    return root ? root : "/nowhere";
}
static int fails(const char* what)
{
    const char* step = getenv("BOOTMENU_FAILS");
    return step && ! strcmp(step, what);
}
#define DRIVES "/dev/loop"
#else
#define sys_root() ""
#define DRIVES "/dev/sd"
#endif

static const Animation* animation;
static int keeps_picture; /* the new kernel shows the program's splash as it comes up */
static int flash_drives;  /* what the unit's own Linux keeps in its internal flash: a newer loader wants to be told how many */
static Moment moment = {0, -1, 0, "Loading"};
static double begun;

static void show(int permille, const char* text)
{
    moment.age = boot_now() - begun, moment.permille = permille, moment.text = text;
    animation->draw(&moment);
}

static int failed(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static int failed(const char* fmt, ...) /* the runner shows this in the menu */
{
    char text[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    boot_log("linux: %s", text);
    printf("failed %s\n", text);
    fflush(stdout);
    return 1;
}

/* ---- the files ---- */
/* The check sum in FILE.sha256, as sha256sum writes it */
static int wanted_hash(const char* file, char text[HASH_TEXT])
{
    Path path;
    if (snprintf(path, sizeof path, "%s.sha256", file) >= (int) sizeof path)
        return -1;
    char* line = read_text(path, 4096, NULL);
    const size_t n = line ? strspn(line, "0123456789abcdefABCDEF") : 0;
    if (n == HASH_TEXT - 1)
        for (size_t i = 0; i <= n; i++)
            text[i] = (char) (i == n ? 0 : line[i] | 0x20); /* A to a, digits stay */
    free(line);
    return n == HASH_TEXT - 1 ? 0 : -1;
}

/* Reads FILE to memory, or to the file `to` in RAM, and checks what arrived there. */
static uint8_t* load_file(const char* file, const char* to, long most, size_t* size)
{
    char want[HASH_TEXT], have[HASH_TEXT];
    size_t n = 0;
    char* data = read_text(file, (size_t) most, &n);
    if (! data || n == 0)
        return free(data), failed("%s cannot be read", file), NULL;
    show(to ? 400 : 900, "Loading");
    if (wanted_hash(file, want) != 0)
        return free(data), failed("%s.sha256 is not right", file), NULL;
    text_hash(have, data, n);
    if (strcmp(have, want) != 0)
        return free(data), failed("%s is damaged. Copy it to the stick again", file), NULL;
    if (to)
    {
        Out out;
        (void) remove_file(to);
        int bad = out_open(&out, to) != 0;
        if (! bad)
            bad = out_write(&out, data, n) != 0, bad |= out_close(&out) != 0;
        if (bad)
            return free(data), failed("no room in RAM for %s", file), NULL;
    }
    *size = n;
    return (uint8_t*) data;
}

/* ---- the words for the new kernel ---- */
static char words[MOST_WORDS + 2];
static void add_word(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void add_word(const char* fmt, ...)
{
    const size_t n = strlen(words);
    va_list args;
    va_start(args, fmt);
    vsnprintf(words + n, sizeof words - n, fmt, args);
    va_end(args);
}

/* Where the stick is, as another kernel finds it: the drive, and the folder on it */
static int place_of(const char* stick, const char** source, const char** folder)
{
    char line[1024], drive[256], at[PATH_LEN];
    size_t best = 0;
    FILE* f = fopen("/proc/mounts", "r");
    while (f && fgets(line, sizeof line, f))
    {
        if (sscanf(line, "%255s %511s", drive, at) != 2)
            continue;
        const size_t n = strlen(at);
        if (n < best || strncmp(stick, at, n) != 0 || (stick[n] && stick[n] != '/') || strncmp(drive, "/dev/", 5) != 0)
            continue;
        best = n, *source = strncmp(drive, "/dev/mmcblk", 11) ? "usb" : "emmc", *folder = stick + n + (stick[n] == '/');
    }
    if (f)
        fclose(f);
    return best ? 0 : -1;
}

/* What the kernel is to know of the network. It never goes into the log: that is a file on the stick. */
static void add_network(void)
{
    struct ifreq r;
    unsigned mac[6];
    char path[PATH_LEN];
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "eth0");
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0 && ioctl(s, SIOCGIFADDR, &r) == 0)
    {
        const struct in_addr own = ((struct sockaddr_in*) (void*) &r.ifr_addr)->sin_addr;
        if (own.s_addr && ioctl(s, SIOCGIFNETMASK, &r) == 0)
        {
            const uint32_t mask = ntohl(((struct sockaddr_in*) (void*) &r.ifr_netmask)->sin_addr.s_addr);
            add_word(" sp16_ip=%s/%d", inet_ntoa(own), __builtin_popcount(mask));
        }
    }
    if (s >= 0)
        close(s);
    snprintf(path, sizeof path, "%s/sys/class/net/eth0/address", sys_root());
    char* text = read_text(path, 4096, NULL);
    if (text && sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x", mac, mac + 1, mac + 2, mac + 3, mac + 4, mac + 5) == 6)
        add_word(" fec.macaddr=0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    free(text);
}

static int plain(const char* path) /* nothing in it that the kernel's command line would cut */
{
    return *path && ! path[strspn(path, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._/+-")];
}

static int make_words(const Program* p, const char* stick)
{
    const char *source = "", *folder = "";
    const size_t n = strlen(stick);
    char splash[PATH_LEN * 2];
    if (place_of(stick, &source, &folder) != 0 || (*folder && ! plain(folder)))
        return failed("the kernel cannot be told where %s is", stick);
    add_word("nohz_full=3 rcu_nocbs=3 panic=10 sp16_app=%s sp16_source=%s sp16_folder=%s sp16_contract=0.2", p->id, source, folder);
    snprintf(splash, sizeof splash, "%s/%s", strncmp(p->dir, stick, n) ? "" : p->dir + n + 1, p->splash);
    if (*p->splash && ends_with(p->splash, ".bmp") && plain(splash) && *splash != '/')
    {
        /* The display and its light stay as they are until the program draws, for 4 s at most, and only errors are printed */
        add_word(" sp16_splash=%s imx_ipu_v3.boot_display_hold_ms=4000 pwm_bl.keep_running=1 loglevel=5", splash);
        keeps_picture = 1;
    }
    if (*p->cmdline)
        add_word(" %s", p->cmdline);
    boot_log("linux: %s", words);
    add_network();
    return strlen(words) > MOST_WORDS ? failed("too many words in cmdline= of its app.ini") : 0;
}

/* ---- what has to rest while the kernels change, and wakes again when it does not come to that ---- */
#define MOST_DRIVES 16
static struct
{
    Path at;
    unsigned long flags;
} closed[MOST_DRIVES];
static int closed_count, cpus_off[8], network_off;

static int is_drive(const char* source) /* never the unit's own flash: that is not ours to touch */
{
    return ! strncmp(source, "/dev/mmcblk", 11) || ! strncmp(source, DRIVES, strlen(DRIVES));
}

/* Makes each drive read-only, once: `change` is 1, or 2 for another try. The number that still can be written, -1 when
 * that cannot be told. */
static int close_drives(int change)
{
    static const struct
    {
        const char* name;
        unsigned long flag;
    } kept[] = {{"nosuid", MS_NOSUID}, {"nodev", MS_NODEV}, {"noexec", MS_NOEXEC}, {"noatime", MS_NOATIME}, {"nodiratime", MS_NODIRATIME}};
    char line[1024], source[256], at[PATH_LEN], options[512];
    int open_ones = 0;
    FILE* f = fopen("/proc/mounts", "r");
    if (! f)
        return -1;
    while (fgets(line, sizeof line, f))
    {
        if (sscanf(line, "%255s %511s %*s %511s", source, at, options) != 3 || ! is_drive(source))
            continue;
        unsigned long flags = 0;
        int writable = 0;
        for (char *rest = options, *word; (word = strsep(&rest, ",")) != NULL;)
        {
            writable |= ! strcmp(word, "rw");
            for (size_t i = 0; i < sizeof kept / sizeof *kept; i++)
                flags |= strcmp(word, kept[i].name) ? 0 : kept[i].flag;
        }
        if (! writable)
            continue;
        if (! change || closed_count >= MOST_DRIVES)
        {
            open_ones++;
            continue;
        }
        if (mount("none", at, NULL, MS_REMOUNT | MS_RDONLY | flags, NULL) != 0)
        {
            if (change == 1)
                boot_log("linux: %s stays writable: %s", at, strerror(errno));
            open_ones++;
            continue;
        }
        snprintf(closed[closed_count].at, sizeof closed[0].at, "%s", at);
        closed[closed_count++].flags = flags;
    }
    fclose(f);
    return open_ones;
}

static int set_cpu(int cpu, int on)
{
    char path[PATH_LEN];
    snprintf(path, sizeof path, "%s/sys/devices/system/cpu/cpu%d/online", sys_root(), cpu);
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    const int result = fd >= 0 && write(fd, on ? "1" : "0", 1) == 1 ? 0 : -1;
    if (fd >= 0)
        close(fd);
    return result;
}

static int cpu_is_on(int cpu) /* -1: there is no such file, as for the first one */
{
    char path[PATH_LEN];
    snprintf(path, sizeof path, "%s/sys/devices/system/cpu/cpu%d/online", sys_root(), cpu);
    char* text = read_text(path, 4096, NULL);
    const int on = text ? *text == '1' : -1;
    free(text);
    return on;
}

static int rest_cpus(void) /* 0: only the first one runs */
{
    int running = 0;
    for (int i = 1; i < 8; i++)
        if (cpu_is_on(i) == 1 && set_cpu(i, 0) == 0)
            cpus_off[i] = 1;
    for (int i = 1; i < 8; i++)
        running += cpu_is_on(i) == 1;
    return running;
}

static void set_network(int up)
{
#ifndef BM_HOST
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "eth0");
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0 && ioctl(s, SIOCGIFFLAGS, &r) == 0 && ! (r.ifr_flags & IFF_UP) == ! ! up)
    {
        r.ifr_flags = (short) (up ? r.ifr_flags | IFF_UP : r.ifr_flags & ~IFF_UP);
        if (ioctl(s, SIOCSIFFLAGS, &r) == 0)
            network_off = ! up;
    }
    if (s >= 0)
        close(s);
#else
    network_off = ! up;
#endif
}

static void wake_everything(void)
{
    if (network_off)
        set_network(1);
    for (int i = 1; i < 8; i++)
        if (cpus_off[i] && set_cpu(i, 1) != 0)
            boot_log("linux: processor %d stays off", i);
    for (int i = closed_count - 1; i >= 0; i--)
        if (mount("none", closed[i].at, NULL, MS_REMOUNT | closed[i].flags, NULL) != 0)
            boot_log("linux: %s stays read-only: %s", closed[i].at, strerror(errno));
    panel_close(); /* the sound comes back with it */
}

/* The unit's own software can give the internal drive to a computer, and then it is in no list of ours. The computer would
 * lose it in the middle of a write. This Linux does not say whether one is connected. */
static int drive_is_shared(void)
{
    Path path;
    snprintf(path, sizeof path, "%s/sys/module/g_mass_storage2", sys_root());
    return exists(path);
}

static int power_went_off(void)
{
    static int off;
    InputEvent events[16] = {{IN_TURN, 0, 0, 0}};
    const int n = panel_poll(events, 16);
    for (int i = 0; i < n; i++)
        off |= events[i].kind == IN_POWER;
#ifdef BM_HOST
    Path path;
    snprintf(path, sizeof path, "%s/power-off", sys_root());
    off |= fails("power") || exists(path);
#endif
    return off;
}

/* Two programs must not ask the panel at once: the one that ends first stops its timer for both. The runner does it while
 * the files are read, because a stick that stalls holds this program up. It hears "loaded", and FOLDER/panel is there when
 * it has stopped. From then on POWER is read here, and nothing here waits for the stick. */
static int take_panel(const char* folder)
{
    Path mine;
    snprintf(mine, sizeof mine, "%s/panel", folder);
    puts("loaded");
    fflush(stdout);
    for (int i = 0; i < 3000 && ! exists(mine); i++) /* it can be asking the panel, a few times */
        usleep(10000);
    if (! exists(mine))
        return failed("the launcher does not answer");
#ifdef BM_HOST
    snprintf(mine, sizeof mine, "%s/panel", sys_root());
    FILE* f = fopen(mine, "w");
    if (f)
        fclose(f);
#else
    if (panel_mute() != 0) /* or the outputs would crack at the jump */
        return failed("the outputs cannot be muted");
#endif
    return 0;
}

static double since_power_on(void) /* read_text() goes by a file's size, which is 0 in /proc */
{
    Path path;
    double seconds = 1e9;
    snprintf(path, sizeof path, "%s/proc/uptime", sys_root());
    FILE* f = fopen(path, "r");
    if (f && fscanf(f, "%lf", &seconds) != 1)
        seconds = 1e9;
    if (f)
        fclose(f);
    return seconds;
}

/* EMBER16's start menu can also be inside the unit. Its starter there adds one to a number at each power-on and sets it
 * back to 0 half a minute after the unit's own software opened the panel, or after it has looked for that for a minute:
 * this launcher ends that software soon after. Three power-ons without the 0, and it never starts again. A jump to the
 * other Linux ends it, so the number gets the time to go back. LAST_COUNT is when that is over in every case. Nothing is
 * written there. Returns 0, or EXIT_POWER. */
#define LAST_COUNT 150
static int wait_for_counter(void)
{
    Path path;
    const double from = boot_now();
    snprintf(path, sizeof path, "%s/mnt/emmc/sp16boot/bootfail", sys_root());
    for (int first = 1;; first = 0)
    {
        char* text = read_text(path, 200, NULL);
        const int count = text ? atoi(text) : 0;
        free(text);
        if (count == 0 || since_power_on() > LAST_COUNT)
        {
            if (count != 0 || ! first)
                boot_log("linux: the start menu inside the unit counts %d, after %.0f s", count, boot_now() - from);
            return 0;
        }
        show(1000, "Waiting for the SP-16 to finish starting");
        for (int i = 0; i < 20; i++, usleep(10000))
            if (power_went_off())
                return EXIT_POWER;
    }
}

/* A setting that the loader does not know makes the unit's Linux refuse it, so it is only given what it names itself. */
static int loader_takes(const uint8_t* loader, size_t size, const char* setting)
{
    char name[40];
    const int n = snprintf(name, sizeof name, "parm=%s:", setting);
    return memmem(loader, size, name, (size_t) n) != NULL;
}

static int count_flash_drives(void) /* ubi7 and ubi11 on an SP-16, not what is on them (ubi7_0) */
{
    char path[PATH_LEN];
    int n = 0;
    snprintf(path, sizeof path, "%s/sys/class/ubi", sys_root());
    DIR* folder = opendir(path);
    for (const struct dirent* e; folder && (e = readdir(folder));)
        n += ! strncmp(e->d_name, "ubi", 3) && e->d_name[3] && ! e->d_name[3 + strspn(e->d_name + 3, "0123456789")];
    if (folder)
        closedir(folder);
    return n;
}

/* Does not come back when it works. */
static int jump(const uint8_t* loader, size_t size, const char* image)
{
    static char parameters[MOST_WORDS + PATH_LEN + 100];
    int n = snprintf(parameters, sizeof parameters, "image_path=%s atags_addr=0 cmdline=\"%s\" wdt_timeout_sec=60", image, words);
    if (flash_drives > 0)
        n += snprintf(parameters + n, sizeof parameters - (size_t) n, " ubi_devices=%d", flash_drives);
    if (keeps_picture && loader_takes(loader, size, "fb_handover")) /* it puts our picture where the new kernel shows it */
        snprintf(parameters + n, sizeof parameters - (size_t) n, " fb_handover=1");
    else if (keeps_picture && loader_takes(loader, size, "bands")) /* or at least does not paint its colours over it */
        snprintf(parameters + n, sizeof parameters - (size_t) n, " bands=0");
#ifdef BM_HOST
    char path[PATH_LEN];
    snprintf(path, sizeof path, "%s/loaded", sys_root());
    FILE* f = fopen(path, "w");
    if (f)
        fprintf(f, "%zu\n%s\n", size, parameters), fclose(f);
    while (! fails("load")) /* the unit's own Linux is gone now */
        pause();
    errno = ENOEXEC;
    return -1;
#else
    return (int) syscall(__NR_init_module, loader, (unsigned long) size, parameters);
#endif
}

/* bootmenu linux STICK FOLDER, with the choice file's variables in the environment. Prints "loaded" when it has read all it
 * needs from the stick and waits for FOLDER/panel, then "ready" when only the jump is left and waits for FOLDER/go: the
 * runner writes the log out until then. Does not come back when it works. Otherwise everything is as before, and it prints
 * "failed" and why, or ends with 76 because POWER went off. */
int linux_start(int argc, char** argv)
{
    if (argc < 2)
        return 2;
    const char *stick = argv[0], *folder = argv[1];
    Path image, loader_file, in_ram, mark, go;
    struct utsname system;
    size_t image_size = 0, loader_size = 0;
    Program p;
    program_of_choice(&p);
    snprintf(image, sizeof image, "%s/%s", *p.image ? p.dir : stick, *p.image ? p.image : KERNEL_IMAGE);
    snprintf(loader_file, sizeof loader_file, "%s/" KERNEL_LOADER, stick);
    snprintf(in_ram, sizeof in_ram, "%s/run/linux.img", session_folder());
    snprintf(mark, sizeof mark, "%s/power.on", session_folder());
    snprintf(go, sizeof go, "%s/go", folder);
    panel_power_mark(mark);
    (void) screen_open();
    animation = animation_open(&p), begun = boot_now();
    show(0, "Loading");

    int rc = 1;
    uint8_t *data = NULL, *loader = NULL;
    memset(&system, 0, sizeof system);
#ifdef BM_HOST
    snprintf(system.release, sizeof system.release, "%s", fails("system") ? "6.1.0" : UNITS_LINUX "-test");
#else
    (void) uname(&system);
#endif
    if (strncmp(system.release, UNITS_LINUX, strlen(UNITS_LINUX)) != 0)
        failed("this unit has Linux %.60s, not " UNITS_LINUX, system.release);
    else if (drive_is_shared())
        failed("a computer uses the storage. Eject it, switch off and on");
    else if ((data = load_file(image, in_ram, MOST_IMAGE, &image_size)) != NULL &&
             (loader = load_file(loader_file, NULL, MOST_LOADER, &loader_size)) != NULL && make_words(&p, stick) == 0)
    {
        if (! loader_takes(loader, loader_size, "ubi_devices") || (flash_drives = count_flash_drives()) > 0)
            rc = 0;
        else
            failed("the unit's internal flash was not found");
    }
    free(data);
    if (rc == 0)
    {
        boot_log("linux: %s, %zu bytes, and its loader, %zu bytes, are good", image, image_size, loader_size);
#ifdef BM_HOST
        if (fails("slow"))
            sleep(5);
#endif
        rc = take_panel(folder);
        if (rc == 0)
            rc = wait_for_counter();
        show(1000, "Starting Linux 6.12");
    }
    if (rc == 0)
    {
        puts("ready");
        fflush(stdout);
        for (int i = 0; i < 6000 && ! exists(go) && ! power_went_off(); i++) /* a minute: a slow stick is written out */
            usleep(10000);
        if (power_went_off()) /* the new Linux would come up with the switch off */
            rc = EXIT_POWER;
        else if (! exists(go))
            rc = failed("the stick did not take the log");
    }
    if (rc == 0)
    {
#ifdef BM_HOST
        if (fails("stall"))
            sleep(60);
#endif
        sync();
        int still_open = close_drives(1);
        for (int i = 0; i < 20 && still_open > 0; i++) /* a file can be open for a moment longer, as after losetup -d */
        {
            usleep(100000);
            still_open = close_drives(2);
        }
        if (still_open != 0 || close_drives(0) != 0)
            rc = failed("a drive is still being written to");
        else if (boot_log("linux: %d drives are read-only", closed_count), rest_cpus() != 0)
            rc = failed("the other processors do not stop");
        else if (power_went_off())
            rc = EXIT_POWER;
        else
        {
            set_network(0);
            boot_log("linux: %s starts", p.id);
            (void) jump(loader, loader_size, in_ram);
            rc = failed("the kernel's loader did not work: %s", strerror(errno));
        }
        wake_everything();
    }
    else
        panel_close();
    screen_close(0); /* our picture stays up through the jump. When it did not come to that, the menu draws over it */
    animation->close();
    free(loader);
    unlink(in_ram);
    return rc;
}
