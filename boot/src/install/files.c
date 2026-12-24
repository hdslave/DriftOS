/* Files and folders on the stick: every step that changes the drive is here. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mntent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SYS_syncfs /* Linux has it since 2.6.39. The unit's own C library is older */
#define SYS_syncfs 373
#endif

#ifdef BM_HOST
/* The tests pull the stick before each change in turn: $BOOTMENU_PULL_AFTER changes are made. Of a file that was not
 * synced yet, only half is there afterwards. With $BOOTMENU_PULL_SYNCS the stick is also pulled before each sync: on a
 * real FAT drive a rename is then on it by half. */
static int unsynced = -1;
static void change(void)
{
    static int left = -2;
    if (left == -2)
        left = getenv("BOOTMENU_PULL_AFTER") ? atoi(getenv("BOOTMENU_PULL_AFTER")) : -1;
    if (left == 0)
    {
        struct stat st;
        if (unsynced >= 0 && fstat(unsynced, &st) == 0 && ftruncate(unsynced, st.st_size / 2) != 0)
            _exit(98);
        _exit(99);
    }
    if (left > 0)
        left--;
}
#define rename(from, to) (change(), rename(from, to))
#define unlink(path) (change(), unlink(path))
#define mkdir(path, mode) (change(), mkdir(path, mode))
#define rmdir(path) (change(), rmdir(path))
#define write(fd, data, size) (change(), write(fd, data, size))
#define pwrite(fd, data, size, at) (change(), pwrite(fd, data, size, at))
#define change_at_sync() ((void) (getenv("BOOTMENU_PULL_SYNCS") ? change() : (void) 0))
#define fsync(fd) (change_at_sync(), fsync(fd))
#define syscall(number, fd) (change_at_sync(), syscall(number, fd))
#define NOTE_UNSYNCED(fd) (unsynced = (fd))
#else
#define NOTE_UNSYNCED(fd) ((void) 0)
#endif

int join(char* to, const char* folder, const char* name)
{
    return snprintf(to, PATH_LEN, *folder && *name ? "%s/%s" : "%s%s", folder, name) < PATH_LEN ? 0 : -1;
}

int is_folder(const char* path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}
int is_file(const char* path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode);
}
int exists(const char* path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

int same_name(const char* a, const char* b)
{
    return ! strcasecmp(a, b);
}

int ends_with(const char* name, const char* end)
{
    const size_t n = strlen(name), m = strlen(end);
    return n > m && same_name(name + n - m, end);
}

const char* base_name(const char* path)
{
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

int is_junk(const char* name)
{
    return ! strncmp(name, "._", 2) || ! strcmp(name, ".DS_Store") || ! strcmp(name, "__MACOSX") || same_name(name, "Thumbs.db") ||
           same_name(name, "desktop.ini");
}

/* ---- the drive ----
 * A FAT drive has the names, with each file's place and size, and one table of which space is whose. Linux writes them in
 * any order, and what a pulled stick then says of a file can be wrong. So here: first the table, then a new name, and
 * when something goes, first the name, then the table.
 *
 * A name that is longer than 8.3 has several entries, and only the last one has the place and the size. If just that one
 * gets there, the file has a name that nobody gave it. So a new name is on the drive with all its entries before it stands
 * for anything. */
static Path stick_path;

void use_stick(const char* stick)
{
    snprintf(stick_path, sizeof stick_path, "%s", stick);
}

/* From its line in /proc/mounts. statvfs() would count the free space first, which takes many seconds on a large stick. */
static int is_closed(unsigned long* options)
{
    static const struct
    {
        char name[12];
        unsigned long flag;
    } kept[] = {{"nosuid", MS_NOSUID}, {"nodev", MS_NODEV}, {"noexec", MS_NOEXEC}, {"noatime", MS_NOATIME}, {"nodiratime", MS_NODIRATIME}};
    struct mntent* m;
    int closed = 0;
    FILE* f = setmntent("/proc/mounts", "r");
    while (f && (m = getmntent(f)) != NULL)
        if (! strcmp(m->mnt_dir, stick_path)) /* the last one is on top */
        {
            closed = hasmntopt(m, "ro") != NULL, *options = 0;
            for (size_t i = 0; i < sizeof kept / sizeof *kept; i++)
                *options |= hasmntopt(m, kept[i].name) ? kept[i].flag : 0;
        }
    if (f)
        (void) endmntent(f);
    return closed;
}

int stick_is_closed(void)
{
    unsigned long options;
    return is_closed(&options);
}

/* A program makes the stick read-only so that it can be pulled. Linux does it when it finds an error on the drive, and then
 * only the drive is marked. A program marks a folder where the drive is mounted too: the stick, or its own below that.
 * /proc/self/mountinfo has both marks. */
static int is_closed_by_linux(void)
{
    char *line = NULL, stick[24] = "", drive[24], at[PATH_LEN], how[8];
    size_t size = 0;
    int by_program = 0;
    FILE* f = fopen("/proc/self/mountinfo", "r");
    for (int pass = 0; f && pass < 2; pass++, rewind(f))
        while (getline(&line, &size, f) > 0)
            if (sscanf(line, "%*s %*s %23s %*s %511s %7[^, ]", drive, at, how) == 3)
            {
                if (! pass && ! strcmp(at, stick_path))
                    strcpy(stick, drive);
                else if (pass && ! strcmp(drive, stick) && ! strcmp(how, "ro"))
                    by_program = 1;
            }
    if (f)
        fclose(f);
    free(line);
    return *stick && ! by_program && stick_is_closed();
}

/* What a cut left half done looks like an error to Linux: one file with two names, or one without its end. Only while
 * exactly that is put right does the stick open again after an error. */
static int repairs;

void repair(int begins)
{
    repairs += begins ? 1 : -1;
}

int stick_has_errors(void)
{
    return ! repairs && is_closed_by_linux();
}

int stay_writable(void)
{
    unsigned long options = 0;
    if (! is_closed(&options) || stick_has_errors())
        return 0;
    const int result = mount("none", stick_path, NULL, MS_REMOUNT | options, NULL);
    boot_log("the stick was read-only: %s", result ? strerror(errno) : "it is open for writing again");
    return result == 0;
}

static int once_more(void) /* after a change that failed */
{
    const int error = errno;
    const int result = error == EROFS && stay_writable();
    errno = error;
    return result;
}

static void sync_path(const char* path) /* a file or a folder */
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    (void) fsync(fd);
    close(fd);
}

static void sync_table(void) /* what a sync of any file does at its end, and with this one it is all */
{
    Path menu;
    if (join(menu, stick_path, "autoexec.bin") == 0)
        sync_path(menu);
}

/* All that waits for the stick. Linux writes by itself what has waited for some seconds, and in any order. After this nothing
 * has waited. */
void sync_stick(void)
{
    const int fd = open(stick_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || syscall(SYS_syncfs, fd) != 0)
        sync();
    if (fd >= 0)
        close(fd);
}

static void sync_parent(const char* path)
{
    Path folder;
    snprintf(folder, sizeof folder, "%s", path);
    char* slash = strrchr(folder, '/');
    if (slash && slash > folder)
        *slash = 0, sync_path(folder);
}

static int new_folder(const char* path)
{
    if (mkdir(path, 0777) != 0 && (! once_more() || mkdir(path, 0777) != 0))
        return -1;
    sync_table(), sync_parent(path), sync_path(path);
    return 0;
}

static int new_file(const char* path) /* open for writing */
{
    const int how = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC;
    int fd = open(path, how, 0666);
    if (fd < 0 && once_more())
        fd = open(path, how, 0666);
    if (fd < 0)
        boot_log("cannot write %s: %s", path, strerror(errno));
    return fd;
}

int make_folders(const char* path)
{
    Path part;
    if (is_folder(path))
        return 0;
    snprintf(part, sizeof part, "%s", path);
    for (char* p = part + 1;; p++)
        if (*p == '/' || ! *p)
        {
            const char end = *p;
            *p = 0;
            if (! exists(part))
                (void) new_folder(part);
            if (! end)
                break;
            *p = end;
        }
    return is_folder(path) ? 0 : -1;
}

int make_way(const char* path)
{
    Path folder;
    snprintf(folder, sizeof folder, "%s", path);
    *strrchr(folder, '/') = 0;
    return make_folders(folder);
}

int move_file(const char* from, const char* to)
{
    const int is_new = exists(from) && ! exists(to), folder = is_folder(from);
    if (is_new && folder && new_folder(to) != 0)
        boot_log("cannot make %s: %s", to, strerror(errno));
    else if (is_new && ! folder)
    {
        const int fd = new_file(to);
        if (fd >= 0)
            close(fd);
    }
    sync_stick(); /* the rename is alone on its way */
    /* What `to` was stays whole until it is something else on the drive: what is open is not freed. */
    const int before = open(to, O_RDONLY | O_CLOEXEC);
    const int result = rename(from, to) == 0 || (once_more() && rename(from, to) == 0) ? 0 : -1;
    if (result == 0) /* `to` is still what it was until its own sync: its size and place are beside its name */
        sync_table(), sync_path(to), sync_parent(to), sync_parent(from);
    else
        boot_log("%s -> %s: %s", from, to, strerror(errno));
    if (before >= 0)
        close(before);
    if (result != 0 && is_new)
        (void) (folder ? remove_folder(to) : remove_file(to));
    return result;
}

int remove_file(const char* path)
{
    if (unlink(path) == 0 || (once_more() && unlink(path) == 0))
    {
        sync_parent(path);
        return 0;
    }
    if (errno == ENOENT)
        return 0;
    boot_log("cannot delete %s: %s", path, strerror(errno));
    return -1;
}

int remove_folder(const char* path)
{
    if (rmdir(path) != 0 && (! once_more() || rmdir(path) != 0))
        return -1;
    sync_parent(path);
    return 0;
}

int remove_tree(const char* path)
{
    if (! is_folder(path))
        return remove_file(path);
    for (int left = 1; left;) /* a FAT folder that changes while it is read can skip entries: read it again */
    {
        Path inner;
        struct dirent* e;
        DIR* d = opendir(path);
        if (! d)
            return -1;
        left = 0;
        while ((e = readdir(d)) != NULL)
        {
            if (! strcmp(e->d_name, ".") || ! strcmp(e->d_name, ".."))
                continue;
            /* Linux finds no way into a folder whose place on the drive is lost, not even to delete it. */
            if (join(inner, path, e->d_name) != 0 || ! exists(inner) || remove_tree(inner) != 0)
            {
                closedir(d);
                return -1;
            }
            left = 1;
        }
        closedir(d);
    }
    return remove_folder(path);
}

void clear_away(const char* inner)
{
    Path path, own, damaged;
    if (join(path, stick_path, inner) != 0 || ! exists(path) || remove_tree(path) == 0)
        return;
    boot_log("%s cannot be deleted. Repair the stick on a computer.", inner);
    if (join(own, stick_path, OWN) == 0 && free_name(damaged, own, "damaged") == 0)
        (void) move_file(path, damaged);
}

void drop_junk(const char* folder, int deep)
{
    Path path;
    DIR* d = opendir(folder);
    struct dirent* e;
    if (! d)
        return;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && join(path, folder, e->d_name) == 0)
        {
            if (is_folder(path))
            {
                if (deep)
                    drop_junk(path, deep);
            }
            else if (is_junk(e->d_name))
                (void) remove_file(path);
        }
    closedir(d);
}

int remove_empty(const char* path)
{
    Names names = {NULL, 0};
    if (! is_folder(path))
        return -1;
    names_of(&names, path);
    const int count = names.count;
    names_free(&names);
    if (count)
        return -1;
    drop_junk(path, 0);
    return remove_folder(path);
}

void remove_empty_folders(const char* folder)
{
    Path inner;
    Names names = {NULL, 0};
    names_of(&names, folder);
    for (int i = 0; i < names.count; i++)
        if (join(inner, folder, names.items[i]) == 0 && is_folder(inner))
            remove_empty_folders(inner);
    names_free(&names);
    (void) remove_empty(folder);
}

void drop_shadow(const char* path)
{
    Path shadow;
    unsigned char magic[4] = {0};
    const char* name = base_name(path);
    if (snprintf(shadow, sizeof shadow, "%.*s._%s", (int) (name - path), path, name) >= (int) sizeof shadow)
        return;
    FILE* f = fopen(shadow, "rb");
    if (! f)
        return;
    const int ours = fread(magic, 1, 4, f) == 4 && magic[0] == 0 && magic[1] == 5 && magic[2] == 0x16 && magic[3] == 7;
    fclose(f);
    if (ours)
        (void) remove_file(shadow);
}

int free_name(char* to, const char* folder, const char* name)
{
    const char* dot = strrchr(name, '.');
    const int stem = dot && dot != name ? (int) (dot - name) : (int) strlen(name);
    char other[300];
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

int give_way(const char* path)
{
    Path folder, free_one;
    snprintf(folder, sizeof folder, "%s", path);
    *strrchr(folder, '/') = 0;
    return free_name(free_one, folder, base_name(path)) != 0 ? -1 : move_file(path, free_one);
}

int real_name(char* to, size_t size, const char* folder, const char* name)
{
    DIR* d = opendir(folder);
    struct dirent* e;
    int found = 0;
    while (d && ! found && (e = readdir(d)) != NULL)
        if (same_name(e->d_name, name) && strlen(e->d_name) < size)
            strcpy(to, e->d_name), found = 1;
    if (d)
        closedir(d);
    return found ? 0 : -1;
}

typedef struct
{
    const char *from, *to;
    int count;
} Pair;

static int compare_one(void* to, const char* file, long long size)
{
    Pair* pair = to;
    Path a, b;
    Hash one, other;
    struct stat st;
    pair->count++;
    return join(a, pair->from, file) != 0 || join(b, pair->to, file) != 0 || stat(b, &st) != 0 || (long long) st.st_size != size ||
           hash_file(a, one, NULL) != 0 || hash_file(b, other, NULL) != 0 || memcmp(one, other, sizeof one) != 0;
}

static int count_one(void* to, const char* file, long long size)
{
    (void) file, (void) size;
    ++*(int*) to;
    return 0;
}

int same_content(const char* a, const char* b)
{
    Pair pair = {a, b, 0};
    struct stat st;
    int count = 0;
    if (! is_folder(a))
        return is_file(a) && is_file(b) && stat(a, &st) == 0 && compare_one(&pair, "", (long long) st.st_size) == 0;
    return is_folder(b) && walk(a, DEEPEST, compare_one, &pair) == 0 && walk(b, DEEPEST, count_one, &count) == 0 && count == pair.count;
}

/* ---- contents ---- */
int out_open(Out* out, const char* path)
{
    snprintf(out->path, sizeof out->path, "%s", path);
    out->fd = new_file(path);
    NOTE_UNSYNCED(out->fd);
    return out->fd < 0 ? -1 : 0;
}

int out_write(Out* out, const void* data, size_t size)
{
    const char* p = data;
    while (size)
    {
        const ssize_t n = write(out->fd, p, size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
        {
            boot_log("cannot write %s: %s", out->path, n ? strerror(errno) : "nothing written");
            return -1;
        }
        p += n, size -= (size_t) n;
    }
    return 0;
}

int out_close(Out* out)
{
    sync_table();
    const int synced = fsync(out->fd);
    NOTE_UNSYNCED(-1);
    const int closed = close(out->fd);
    out->fd = -1;
    return synced == 0 && closed == 0 ? 0 : -1;
}

int copy_file(const char* from, const char* to)
{
    static char block[256 * 1024];
    ssize_t n;
    Out out;
    const int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return -1;
    int result = out_open(&out, to);
    if (result == 0)
    {
        sync_parent(to);
        while (result == 0 && (n = read(in, block, sizeof block)) != 0)
            result = n < 0 ? -1 : out_write(&out, block, (size_t) n);
        result |= out_close(&out);
        if (result != 0)
            (void) remove_file(to);
    }
    close(in);
    return result;
}

int put_byte(const char* path, long at, char byte)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0 && once_more())
        fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    const int written = pwrite(fd, &byte, 1, at) == 1, synced = fsync(fd) == 0;
    return close(fd) == 0 && written && synced ? 0 : -1;
}

int replace_text(const char* path, const char* text)
{
    Path next;
    Out out;
    if (snprintf(next, sizeof next, "%s.new", path) >= (int) sizeof next)
        return -1;
    repair(1); /* one that is there is from a cut */
    const int left = finish_move(next, path) < 0 || remove_file(next) != 0;
    repair(0);
    if (left || out_open(&out, next) != 0)
        return -1;
    sync_parent(next);
    int result = out_write(&out, text, strlen(text));
    result |= out_close(&out);
    if (result != 0)
        (void) remove_file(next);
    return result != 0 ? -1 : move_file(next, path);
}

char* read_text(const char* path, size_t most, size_t* size)
{
    struct stat st;
    FILE* f = fopen(path, "rb");
    if (! f)
        return NULL;
    char* text = fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) && (size_t) st.st_size <= most ? malloc((size_t) st.st_size + 1) : NULL;
    if (text)
    {
        const size_t n = fread(text, 1, (size_t) st.st_size, f);
        text[n] = 0;
        if (size)
            *size = n;
    }
    fclose(f);
    return text;
}

/* ---- lists of names ---- */
int names_add(Names* names, const char* name)
{
    if (names->count % 64 == 0)
    {
        char** more = realloc(names->items, (size_t) (names->count + 64) * sizeof *more);
        if (! more)
            return -1;
        names->items = more;
    }
    char* copy = strdup(name);
    if (! copy)
        return -1;
    names->items[names->count++] = copy;
    return 0;
}

int names_have(const Names* names, const char* name)
{
    for (int i = 0; i < names->count; i++)
        if (same_name(names->items[i], name))
            return 1;
    return 0;
}

void names_free(Names* names)
{
    for (int i = 0; i < names->count; i++)
        free(names->items[i]);
    free(names->items);
    names->items = NULL, names->count = 0;
}

static int in_order(const void* a, const void* b) /* "0.0.9" before "0.0.10" */
{
    return strverscmp(*(char* const*) a, *(char* const*) b);
}

void all_names_of(Names* names, const char* folder, int junk)
{
    DIR* d = opendir(folder);
    struct dirent* e;
    if (! d)
        return;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && (junk || ! is_junk(e->d_name)))
            (void) names_add(names, e->d_name);
    closedir(d);
    if (names->count)
        qsort(names->items, (size_t) names->count, sizeof *names->items, in_order);
}

void names_of(Names* names, const char* folder)
{
    all_names_of(names, folder, 0);
}

static int walk_from(const char* folder, const char* inner, int depth, FileUse use, void* to)
{
    Path here, path, file;
    struct stat st;
    Names names = {NULL, 0};
    int result = join(here, folder, inner);
    if (result == 0)
        names_of(&names, here);
    for (int i = 0; result == 0 && i < names.count; i++)
        if (join(path, here, names.items[i]) != 0 || join(file, inner, names.items[i]) != 0)
            result = -1;
        else if (lstat(path, &st) != 0)
            continue;
        else if (S_ISDIR(st.st_mode))
            result = depth > 0 ? walk_from(folder, file, depth - 1, use, to) : -1; /* never leave out a file and say nothing */
        else if (S_ISREG(st.st_mode))
            result = use(to, file, (long long) st.st_size);
    names_free(&names);
    return result;
}

int walk(const char* folder, int depth, FileUse use, void* to)
{
    return walk_from(folder, "", depth, use, to);
}
