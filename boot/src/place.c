/* Puts away what the user dropped at the top of the stick, before the menu looks for programs:
 *
 *     <id>-app/              ->  apps/<id>/          a program's folder, as its ZIP brings it
 *     <Name>.clap, <Name>/   ->  Plugins/            a plug-in and its data folder
 *
 * A ZIP that carried apps/ or Plugins/ itself could not be dragged onto a stick on a Mac: Finder's Replace deletes the
 * folder of the same name with everything in it. So no ZIP has them, and the launcher does this instead.
 *
 * What holds for every step here:
 *   - Nothing moves before it is known to be whole: a program's files are compared with its list (package.txt), a
 *     plug-in's end must be there.
 *   - A file of the user's is never deleted. Only files that the old version's own list names, with the content that it
 *     names, and copies that this launcher put aside itself.
 *   - Every step is a rename on one drive, and the order on the drive is: the old name goes, then the new one comes. A
 *     stick pulled at any moment never has two names for the same data, and the next start finishes the work.
 *
 * DriftOS, AGPL-3.0-only. */
#include "boot.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

typedef char Path[PATH_LEN];

#ifdef BM_HOST
/* The tests pull the stick before each change in turn: $BOOTMENU_PULL_AFTER changes are made. */
static int change(void)
{
    static int left = -2;
    if (left == -2)
        left = getenv("BOOTMENU_PULL_AFTER") ? atoi(getenv("BOOTMENU_PULL_AFTER")) : -1;
    if (left == 0)
        _exit(99);
    return left > 0 ? left-- : 0;
}
#define rename(from, to) ((void) change(), rename(from, to))
#define unlink(path) ((void) change(), unlink(path))
#define mkdir(path, mode) ((void) change(), mkdir(path, mode))
#define rmdir(path) ((void) change(), rmdir(path))
#endif

static void (*show)(const char* what, int permille);
static char* notice; /* one line for the user, the first that comes up */
static size_t notice_size;
static Path stays[4];
static int stay_count;

static int join(char* to, const char* folder, const char* name) /* 0 when it fits */
{
    return snprintf(to, PATH_LEN, "%s/%s", folder, name) < PATH_LEN ? 0 : -1;
}

static void tell(const char* fmt, const char* what)
{
    char line[256];
    snprintf(line, sizeof line, fmt, what);
    boot_log("%s", line);
    if (notice && ! *notice)
        snprintf(notice, notice_size, "%s", line);
}

static int is_folder(const char* path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}
static int is_file(const char* path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode);
}
static int exists(const char* path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static void sync_folder(const char* path)
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    (void) fsync(fd);
    close(fd);
}

/* A rename whose old entry leaves the drive before the new one arrives. */
static int move(const char* from, const char* to)
{
    Path a, b;
    if (rename(from, to) != 0)
    {
        const int error = errno;
        boot_log("place: %s -> %s: %s", from, to, strerror(error));
        errno = error;
        return -1;
    }
    snprintf(a, sizeof a, "%s", from), snprintf(b, sizeof b, "%s", to);
    *strrchr(a, '/') = 0, *strrchr(b, '/') = 0;
    sync_folder(a);
    if (strcmp(a, b))
        sync_folder(b);
    return 0;
}

/* `name`, or "name 2", "name 3" ...: the first that is free in `folder`. An extension stays at the end. */
static int free_name(char* to, const char* folder, const char* name)
{
    const char* dot = strrchr(name, '.');
    const int stem = dot && dot != name ? (int) (dot - name) : (int) strlen(name);
    char other[256];
    if (join(to, folder, name) == 0 && ! exists(to))
        return 0;
    for (int n = 2; n < 1000; n++)
    {
        snprintf(other, sizeof other, "%.*s %d%s", stem, name, n, name + stem);
        if (join(to, folder, other) == 0 && ! exists(to))
            return 0;
    }
    return -1;
}

static int is_junk(const char* name) /* what macOS and Windows write beside the files they copy */
{
    return ! strncmp(name, "._", 2) || ! strcmp(name, ".DS_Store") || ! strcasecmp(name, "Thumbs.db") ||
           ! strcasecmp(name, "desktop.ini");
}

static void drop_junk(const char* folder)
{
    Path path;
    DIR* d = opendir(folder);
    struct dirent* e;
    if (! d)
        return;
    while ((e = readdir(d)) != NULL)
        if (is_junk(e->d_name) && join(path, folder, e->d_name) == 0 && is_file(path))
            unlink(path);
    closedir(d);
}

/* The file that macOS puts beside a file or folder on a FAT32 drive, once that has moved. */
static void drop_shadow(const char* folder, const char* name)
{
    Path path;
    char shadow[260];
    unsigned char magic[4] = {0};
    snprintf(shadow, sizeof shadow, "._%s", name);
    if (join(path, folder, shadow) != 0)
        return;
    FILE* f = fopen(path, "rb");
    if (! f)
        return;
    const int ours = fread(magic, 1, 4, f) == 4 && magic[0] == 0 && magic[1] == 5 && magic[2] == 0x16 && magic[3] == 7;
    fclose(f);
    if (ours)
        unlink(path);
}

/* ---- checksums ---- */
typedef struct
{
    const char* what;
    double done, total;
} Work;

static int checksum(const char* path, unsigned long* crc, long* size, Work* work)
{
    static unsigned char block[256 * 1024];
    size_t n;
    FILE* f = fopen(path, "rb");
    if (! f)
        return -1;
    *crc = crc32(0, NULL, 0);
    *size = 0;
    while ((n = fread(block, 1, sizeof block, f)) > 0)
    {
        *crc = crc32(*crc, block, (unsigned) n);
        *size += (long) n;
        if (work && work->total > 0)
        {
            work->done += (double) n;
            if (show)
                show(work->what, (int) (work->done * 1000 / work->total));
        }
    }
    const int ok = ! ferror(f);
    fclose(f);
    return ok ? 0 : -1;
}

/* ---- a program's list of files, package.txt ---- */
typedef struct
{
    unsigned long crc;
    long size;
    int work; /* the program itself changes or uses up this one */
    char path[200];
} Item;
typedef struct
{
    Item* items;
    int count;
} List;

/* Lines of "file <crc32> <size> <path>" or "work ...", with tabs between, and "end" last: a list without it was not
 * copied completely. tools/stick-package.py writes it. 1: no list at all, -1: one that is no use. */
static int read_list(const char* folder, List* list)
{
    Path path;
    char line[320];
    int ended = 0, bad = 0;
    list->items = NULL, list->count = 0;
    if (join(path, folder, "package.txt") != 0)
        return -1;
    FILE* f = fopen(path, "r");
    if (! f)
        return errno == ENOENT ? 1 : -1;
    while (! bad && ! ended && fgets(line, sizeof line, f))
    {
        line[strcspn(line, "\r\n")] = 0;
        if (! strcmp(line, "end"))
            ended = 1;
        else if (*line && *line != '#')
        {
            Item item = {0};
            char kind[8];
            if (sscanf(line, "%7[a-z]\t%8lx\t%ld\t%199[^\t]", kind, &item.crc, &item.size, item.path) != 4 || item.path[0] == '/' ||
                item.path[0] == '.' || strstr(item.path, "..") || strstr(item.path, "/.") || item.size < 0)
                bad = 1;
            item.work = ! strcmp(kind, "work");
            Item* more = bad || list->count >= 4096 ? NULL : realloc(list->items, (size_t) (list->count + 1) * sizeof item);
            if (! more)
                bad = 1;
            else
                list->items = more, list->items[list->count++] = item;
        }
    }
    fclose(f);
    if (! bad && ended && list->count > 0)
        return 0;
    free(list->items);
    list->items = NULL, list->count = 0;
    return -1;
}

static int is_whole(const char* folder, const List* list, const char* what)
{
    Path path;
    Work work = {what, 0, 0};
    for (int i = 0; i < list->count; i++)
    {
        struct stat st;
        if (join(path, folder, list->items[i].path) != 0 || stat(path, &st) != 0 || (long) st.st_size != list->items[i].size)
        {
            boot_log("place: %s is missing or not whole", path);
            return 0;
        }
        work.total += (double) st.st_size;
    }
    for (int i = 0; i < list->count; i++)
    {
        unsigned long crc;
        long size;
        (void) join(path, folder, list->items[i].path);
        if (checksum(path, &crc, &size, &work) != 0 || crc != list->items[i].crc || size != list->items[i].size)
        {
            boot_log("place: %s is damaged", path);
            return 0;
        }
    }
    return 1;
}

/* Deletes from an earlier version what its own list names and nobody has changed. package.txt goes last, so a clean-up
 * that is interrupted starts again. What is left is the user's, and stays. */
static void clean_old(const char* folder)
{
    Path path;
    List list;
    if (read_list(folder, &list) != 0)
        return;
    for (int i = 0; i < list.count; i++)
    {
        const Item* item = &list.items[i];
        unsigned long crc;
        long size;
        if (join(path, folder, item->path) != 0 || ! is_file(path))
            continue;
        if (item->work || (checksum(path, &crc, &size, NULL) == 0 && crc == item->crc && size == item->size))
            unlink(path);
    }
    for (int i = 0; i < list.count; i++) /* the folders that are empty now, innermost first */
    {
        char* slash;
        (void) join(path, folder, list.items[i].path);
        while ((slash = strrchr(path, '/')) != NULL && slash > path + strlen(folder))
        {
            *slash = 0;
            drop_junk(path);
            if (rmdir(path) != 0)
                break;
        }
    }
    free(list.items);
    drop_junk(folder);
    if (join(path, folder, "package.txt") == 0)
        unlink(path);
    if (rmdir(folder) != 0)
        boot_log("place: files that did not come with the program stay in %s", folder);
}

/* ---- programs ---- */
static int place_program(const char* stick, const char* from_folder, const char* dropped)
{
    Path from, apps, to, old, loose;
    char id[48], what[96];
    List list;
    int result = 0;
    snprintf(id, sizeof id, "%.*s", (int) strlen(dropped) - 4, dropped);
    if (join(from, from_folder, dropped) || join(apps, stick, "apps") || join(to, apps, id) || join(loose, stick, id))
        return 0;

    Program program;
    Path exe;
    const int listed = read_list(from, &list);
    memset(&program, 0, sizeof program);
    if (join(exe, from, id) == 0)
        (void) program_note(exe, &program);
    snprintf(what, sizeof what, "Installing %s", *program.name ? program.name : id);
    if (listed == 1) /* some other folder with such a name, or a program that brings no list */
    {
        Path ini;
        if (join(ini, from, "app.ini") == 0 && is_file(ini) && stay_count < 4)
            snprintf(stays[stay_count++], PATH_LEN, "%s", from);
        return 0;
    }
    if (show)
        show(what, 0);
    if (listed != 0 || ! is_whole(from, &list, what))
    {
        tell("%s was not copied completely. Copy the ZIP's files to the stick again.", *program.name ? program.name : id);
        free(list.items);
        return 0;
    }
    /* A version from before apps/: one file at the top of the stick. The new one is whole, so it can go. */
    if (is_file(loose) && *program.app_id)
    {
        Program before;
        memset(&before, 0, sizeof before);
        if (program_note(loose, &before) == 0 && ! strcmp(before.app_id, program.app_id) && unlink(loose) == 0)
        {
            boot_log("place: the earlier %s at the top of the stick is gone", id);
            drop_shadow(stick, id);
        }
    }
    if (mkdir(apps, 0777) == 0)
        sync_folder(stick);
    char old_name[64];
    snprintf(old_name, sizeof old_name, "%s-old", id);
    const int replaces = exists(to);
    if (! is_folder(apps) || (replaces && (free_name(old, apps, old_name) != 0 || move(to, old) != 0)))
        goto here;
    if (move(from, to) != 0)
    {
        if (replaces)
            (void) move(old, to);
        goto here;
    }
    boot_log("place: %s is in apps/%s now", dropped, id);
    drop_shadow(from_folder, dropped);
    result = 1;
    if (show)
        show(what, 1000);
    if (replaces && is_folder(old))
        clean_old(old);
    free(list.items);
    return result;
here:
    if (stay_count < 4)
        snprintf(stays[stay_count++], PATH_LEN, "%s", from);
    tell("%s runs from where it is: it could not be moved into apps.", *program.name ? program.name : id);
    free(list.items);
    return 0;
}

int place_stays(const char* path)
{
    for (int i = 0; i < stay_count; i++)
        if (! strcmp(stays[i], path))
            return 1;
    return 0;
}

/* Work that a pulled stick interrupted. */
static void finish_programs(const char* stick)
{
    Path apps, old, to;
    struct dirent* e;
    if (join(apps, stick, "apps") != 0)
        return;
    DIR* d = opendir(apps);
    if (! d)
        return;
    while ((e = readdir(d)) != NULL)
    {
        const char* end = strstr(e->d_name, "-old");
        char id[48];
        const int numbered = end && end[4] == ' ' && atoi(end + 5) > 1; /* one of several */
        if (! end || end == e->d_name || (end[4] && ! numbered) || end - e->d_name >= (int) sizeof id || join(old, apps, e->d_name) != 0 ||
            ! is_folder(old))
            continue;
        snprintf(id, sizeof id, "%.*s", (int) (end - e->d_name), e->d_name);
        if (join(to, apps, id) != 0)
            continue;
        if (exists(to))
            clean_old(old);
        else if (! numbered && move(old, to) == 0)
            boot_log("place: the earlier %s is back", id);
    }
    closedir(d);
}

/* ---- plug-ins ---- */
#define KEPT ".replaced"
#define KEPT_LIST "list.txt"

/* Whether this launcher itself put the file with this content under this name in Plugins/.replaced. */
static int put_aside_before(const char* kept, const char* name, unsigned long crc, long size)
{
    Path path;
    char line[600], want[600];
    int found = 0;
    FILE* f = join(path, kept, KEPT_LIST) == 0 ? fopen(path, "r") : NULL;
    if (! f)
        return 0;
    snprintf(want, sizeof want, "%08lx\t%ld\t%s\n", crc, size, name);
    while (! found && fgets(line, sizeof line, f))
        found = ! strcmp(line, want);
    fclose(f);
    return found;
}

/* Moves a file that a newer one replaces to Plugins/.replaced/`name`. The version kept there earlier makes room, but only
 * when it got there this way: anything else of that name stays and the new one gets a number. */
static int put_aside(const char* plugins, const char* file, const char* name)
{
    Path kept, to, path;
    unsigned long crc, there_crc;
    long size, there_size;
    if (join(kept, plugins, KEPT) != 0 || join(to, kept, name) != 0 || checksum(file, &crc, &size, NULL) != 0)
        return -1;
    (void) mkdir(kept, 0777);
    for (char* p = to + strlen(kept) + 1; (p = strchr(p, '/')) != NULL; p++) /* the folders on the way */
    {
        *p = 0;
        (void) mkdir(to, 0777);
        *p = '/';
    }
    if (exists(to))
    {
        if (is_file(to) && checksum(to, &there_crc, &there_size, NULL) == 0 &&
            put_aside_before(kept, name, there_crc, there_size))
            unlink(to);
        else
        {
            char folder[PATH_LEN], base[256];
            snprintf(folder, sizeof folder, "%s", to);
            char* slash = strrchr(folder, '/');
            snprintf(base, sizeof base, "%s", slash + 1);
            *slash = 0;
            if (free_name(to, folder, base) != 0)
                return -1;
        }
    }
    if (! put_aside_before(kept, to + strlen(kept) + 1, crc, size))
    {
        FILE* f = join(path, kept, KEPT_LIST) == 0 ? fopen(path, "a") : NULL;
        if (! f)
            return -1;
        fprintf(f, "%08lx\t%ld\t%s\n", crc, size, to + strlen(kept) + 1);
        (void) fflush(f);
        (void) fsync(fileno(f));
        fclose(f);
    }
    return move(file, to);
}

typedef struct
{
    Path files[8];
    int count;
} Found;

static void find_plugin(const char* folder, const char* name, int depth, Found* found)
{
    Path path;
    struct dirent* e;
    DIR* d = opendir(folder);
    if (! d)
        return;
    while ((e = readdir(d)) != NULL)
    {
        const size_t n = strlen(e->d_name);
        if (e->d_name[0] == '.' || join(path, folder, e->d_name) != 0)
            continue;
        if (is_folder(path))
        {
            if (depth < 4 && ! (n > 5 && ! strcasecmp(e->d_name + n - 5, ".clap")))
                find_plugin(path, name, depth + 1, found);
        }
        else if (! strcasecmp(e->d_name, name) && is_file(path) && found->count < 8)
            memcpy(found->files[found->count++], path, sizeof path);
    }
    closedir(d);
}

/* The files of a dropped data folder join the ones that are there. Returns 0 when all did. */
static int join_folder(const char* plugins, const char* from, const char* to, const char* name)
{
    int result = 0;
    if (! exists(to))
        return move(from, to);
    if (! is_folder(to))
        return -1;
    drop_junk(from);
    DIR* d = opendir(from);
    struct dirent* e;
    if (! d)
        return -1;
    while ((e = readdir(d)) != NULL)
    {
        Path a, b, inner;
        unsigned long crc_a, crc_b;
        long size_a, size_b;
        if (! strcmp(e->d_name, ".") || ! strcmp(e->d_name, ".."))
            continue;
        if (join(a, from, e->d_name) || join(b, to, e->d_name) || join(inner, name, e->d_name))
            result = -1;
        else if (is_folder(a))
            result |= join_folder(plugins, a, b, inner);
        else if (! exists(b))
            result |= move(a, b);
        else if (! is_file(b) || checksum(a, &crc_a, &size_a, NULL) || checksum(b, &crc_b, &size_b, NULL))
            result = -1;
        else if (crc_a == crc_b && size_a == size_b)
            result |= unlink(a);
        else if (put_aside(plugins, b, inner) != 0)
            result = -1;
        else
            result |= move(a, b);
    }
    closedir(d);
    return result == 0 ? rmdir(from) : -1;
}

static int is_stick_folder(const char* name)
{
    static const char* const names[] = {"apps",    "Projects", "Samples",            "Plugins",
                                        "Presets", "docs",     "PIONEER DJ SAMPLER", "TORAIZ"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (! strcasecmp(name, names[i]))
            return 1;
    return 0;
}

static int place_plugin(const char* stick, const char* name)
{
    Path from, plugins, folder, to, data, docs, data_to;
    char stem[256], what[300];
    int library = 0;
    if (join(from, stick, name) || join(plugins, stick, "Plugins") || ! is_file(from))
        return 0;
    const int arm = program_is_arm(from, NULL, NULL, &library);
    if (arm < 0)
        tell("%s was not copied completely. Copy it to the stick again.", name);
    if (arm <= 0 || ! library)
    {
        if (arm >= 0)
            boot_log("place: %s is no plug-in for this unit and stays where it is", name);
        return 0;
    }
    snprintf(what, sizeof what, "Installing %s", name);
    if (show)
        show(what, 0);
    snprintf(stem, sizeof stem, "%.*s", (int) strlen(name) - 5, name);
    if (mkdir(plugins, 0777) == 0)
        sync_folder(stick);

    static Found found;
    unsigned long crc, there_crc;
    long size, there_size;
    int current = 0;
    found.count = 0;
    find_plugin(plugins, name, 0, &found);
    if (! is_folder(plugins) || checksum(from, &crc, &size, NULL) != 0)
        goto failed;
    snprintf(folder, sizeof folder, "%s", plugins);
    if (found.count > 0) /* where the user keeps it */
    {
        snprintf(folder, sizeof folder, "%s", found.files[0]);
        *strrchr(folder, '/') = 0;
    }
    /* The data folder first: as long as the .clap is still at the top, the next start knows what the folder is. */
    if (join(data, stick, stem) == 0 && is_folder(data) && ! is_stick_folder(stem) && join(docs, data, "docs") == 0 &&
        is_folder(docs) && join(data_to, folder, stem) == 0)
    {
        if (join_folder(plugins, data, data_to, stem) != 0)
            goto failed;
        drop_shadow(stick, stem);
    }
    for (int i = 0; i < found.count; i++)
        if (checksum(found.files[i], &there_crc, &there_size, NULL) != 0)
            goto failed;
        else if (there_crc == crc && there_size == size)
            current = 1;
        else if (put_aside(plugins, found.files[i], strrchr(found.files[i], '/') + 1) != 0)
            goto failed;
    if (current)
    {
        if (unlink(from) != 0)
            goto failed;
        sync_folder(stick);
        boot_log("place: %s was in Plugins already", name);
    }
    else if (join(to, folder, name) != 0 || move(from, to) != 0)
        goto failed;
    else
        boot_log("place: %s is in %s now", name, folder + strlen(stick) + 1);
    drop_shadow(stick, name);
    if (show)
        show(what, 1000);
    return 1;
failed:
    tell("%s could not be moved into Plugins. Move it there on a computer.", name);
    return 0;
}

int place_all(const char* stick, void (*progress)(const char* what, int permille), char* message, size_t message_len)
{
    char names[64][256];
    int moved = 0;
    show = progress, notice = message, notice_size = message_len, stay_count = 0;
    if (message && message_len)
        *message = 0;
    for (int pass = 0; pass < 3; pass++) /* programs at the top, programs dropped into apps, plug-ins at the top */
    {
        Path folder;
        int count = 0;
        struct dirent* e;
        const char* end = pass < 2 ? "-app" : ".clap";
        snprintf(folder, sizeof folder, pass == 1 ? "%s/apps" : "%s", stick);
        DIR* d = opendir(folder);
        if (! d)
            continue;
        while (count < 64 && (e = readdir(d)) != NULL)
        {
            Path path;
            const size_t n = strlen(e->d_name), m = strlen(end);
            if (e->d_name[0] != '.' && n > m && n < 256 && ! strcasecmp(e->d_name + n - m, end) && (pass == 2 || n < 48) &&
                join(path, folder, e->d_name) == 0 && (pass == 2 || is_folder(path)))
                snprintf(names[count++], sizeof names[0], "%s", e->d_name);
        }
        closedir(d);
        for (int i = 0; i < count; i++)
            moved += pass < 2 ? place_program(stick, folder, names[i]) : place_plugin(stick, names[i]);
        if (pass == 1)
            finish_programs(stick);
    }
    if (moved)
        sync();
    return moved;
}
