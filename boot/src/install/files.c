/* Files and folders on the stick: every step that changes the drive is here. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef BM_HOST
/* The tests pull the stick before each change in turn: $BOOTMENU_PULL_AFTER changes are made. Of a file that was not
 * synced yet, only half is there afterwards. */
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

void sync_folder(const char* path)
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    (void) fsync(fd);
    close(fd);
}

static void sync_parent(const char* path)
{
    Path folder;
    snprintf(folder, sizeof folder, "%s", path);
    char* slash = strrchr(folder, '/');
    if (slash && slash > folder)
        *slash = 0, sync_folder(folder);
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
            if (! exists(part) && mkdir(part, 0777) == 0)
                sync_parent(part);
            if (! end)
                break;
            *p = end;
        }
    return is_folder(path) ? 0 : -1;
}

int move_file(const char* from, const char* to)
{
    if (rename(from, to) != 0)
    {
        const int error = errno;
        boot_log("%s -> %s: %s", from, to, strerror(error));
        errno = error;
        return -1;
    }
    sync_parent(from);
    sync_parent(to);
    return 0;
}

int remove_file(const char* path)
{
    if (unlink(path) == 0 || errno == ENOENT)
        return 0;
    boot_log("cannot delete %s: %s", path, strerror(errno));
    return -1;
}

int remove_tree(const char* path)
{
    if (! is_folder(path))
        return exists(path) ? remove_file(path) : 0;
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
            if (join(inner, path, e->d_name) != 0 || remove_tree(inner) != 0)
            {
                closedir(d);
                return -1;
            }
            left = 1;
        }
        closedir(d);
    }
    return rmdir(path);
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
                (void) unlink(path);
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
    return rmdir(path);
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
        (void) unlink(shadow);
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

/* ---- contents ---- */
int out_open(Out* out, const char* path)
{
    snprintf(out->path, sizeof out->path, "%s", path);
    out->fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (out->fd < 0)
        boot_log("cannot write %s: %s", path, strerror(errno));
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
        while (result == 0 && (n = read(in, block, sizeof block)) != 0)
            result = n < 0 ? -1 : out_write(&out, block, (size_t) n);
        result |= out_close(&out);
        if (result != 0)
            (void) remove_file(to);
    }
    close(in);
    return result;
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

void names_of(Names* names, const char* folder)
{
    DIR* d = opendir(folder);
    struct dirent* e;
    if (! d)
        return;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && ! is_junk(e->d_name))
            (void) names_add(names, e->d_name);
    closedir(d);
    if (names->count)
        qsort(names->items, (size_t) names->count, sizeof *names->items, in_order);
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
            result = depth > 0 ? walk_from(folder, file, depth - 1, use, to) : 0;
        else if (S_ISREG(st.st_mode))
            result = use(to, file, (long long) st.st_size);
    names_free(&names);
    return result;
}

int walk(const char* folder, int depth, FileUse use, void* to)
{
    return walk_from(folder, "", depth, use, to);
}
