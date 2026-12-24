/* The stick's `updates` folder: every ZIP or folder in it is checked in full, installed and then removed. One that is
 * damaged, incomplete or not for this menu stays where it is, with the reason on the screen. A new stick that holds a
 * release's unpacked files is set up the same way. install.h has the outline. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define LIST "package.txt"
#define MOST_LIST (4 * 1024 * 1024)
#define SPARE (2LL * 1024 * 1024)

typedef struct
{
    const char* stick;
    Progress progress;
    Notes* notes;
    int installed;
    Names asked; /* sample packs that the user put off */
} Updates;

/* The menu may ask for updates several times in one start. */
static int makes_room = 1;                /* what the last update replaced may go, but nothing that this start replaced */
static Names could_not_add = {NULL, 0};   /* sample packs: the menu would ask about them again at once */

/* One thing in `updates`, or the top of a new stick */
typedef struct
{
    Updates* updates;
    char name[256]; /* as the user knows it: "driftos-0.0.8.zip" */
    Path source;    /* from the stick's top; "" on a new stick */
    Path root;      /* where its files are, or will be */
    char pack[128]; /* what a sample pack is called */
    Zip zip;
    int zipped, set_up;
    Package package;
    Work work;
} Item;

/* ---- telling ---- */
static int problem(Item* item, const char* fmt, const char* what)
{
    char text[sizeof item->updates->notes->problem], name[91];
    copy_name(name, sizeof name, item->name);
    int n = snprintf(text, sizeof text, "%s ", name);
    snprintf(text + n, sizeof text - (size_t) n, fmt, what);
    boot_log("%s", text);
    if (! *item->updates->notes->problem)
        strcpy(item->updates->notes->problem, text);
    return -1;
}

static void show(const Work* work)
{
    if (work->progress)
        work->progress(work->what, work->total > 0 ? (int) (work->done * 1000 / work->total) : 0);
}

void work_add(Work* work, size_t bytes)
{
    if (! work)
        return;
    work->done += (long long) bytes;
    show(work);
}

int hash_file(const char* path, Hash hash, Work* work)
{
    static uint8_t block[256 * 1024];
    Sha256 sum;
    ssize_t n;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    sha256_start(&sum);
    while ((n = read(fd, block, sizeof block)) > 0)
        sha256_add(&sum, block, (size_t) n), work_add(work, (size_t) n);
    close(fd);
    sha256_end(&sum, hash);
    return n < 0 ? -1 : 0;
}

/* ---- the drive ---- */
static int on_stick(const Item* item, char* to, const char* path)
{
    return join(to, item->updates->stick, path);
}

/* What the last update replaced makes room first. */
static int has_room(Item* item, long long bytes)
{
    for (int second = 0; second < 2; second++)
    {
        struct statvfs drive;
        if (statvfs(item->updates->stick, &drive) != 0)
            return 0;
        const long long unit = (long long) drive.f_frsize ? (long long) drive.f_frsize : 32768;
        if ((long long) drive.f_bavail * unit >= bytes + SPARE)
            return 0;
        if (second || ! makes_room)
            break;
        clear_away(REPLACED);
    }
    char size[32];
    snprintf(size, sizeof size, "%lld", (bytes + SPARE) / 1000000 + 1);
    return problem(item, "needs %s MB of free space on the stick.", size);
}

/* ---- files out of a ZIP ---- */
typedef struct
{
    Out out;
    Sha256 sum;
    Work* work;
} Unpacked;

static int unpack_some(void* to, const void* data, size_t size)
{
    Unpacked* u = to;
    sha256_add(&u->sum, data, size);
    work_add(u->work, size);
    return out_write(&u->out, data, size);
}

static int unpack(Item* item, const ZipFile* file, const char* place, Hash hash)
{
    Path path, folder;
    Unpacked u;
    if (join(folder, item->root, place) != 0 || on_stick(item, path, folder) != 0)
        return problem(item, "has a path that is too long.", "");
    if (exists(path))
        return problem(item, "has two files that are one on a stick: %.100s", place);
    u.work = &item->work;
    sha256_start(&u.sum);
    if (make_way(path) != 0 || out_open(&u.out, path) != 0)
        return problem(item, "could not be written to the stick.", "");
    const int result = zip_read(&item->zip, file, unpack_some, &u);
    if (out_close(&u.out) != 0 && result == 0)
        return problem(item, "could not be written to the stick.", "");
    sha256_end(&u.sum, hash);
    return result == 0 ? 0 : problem(item, "%s", zip_error());
}

static const ZipFile* in_zip(const Zip* zip, const char* path)
{
    for (int i = 0; i < zip->count; i++)
        if (same_name(zip->files[i].path, path))
            return &zip->files[i];
    return NULL;
}

/* A ZIP made of a folder has everything in that folder. */
static int strip_wrapper(Zip* zip, char* name, size_t size)
{
    const size_t n = zip->count ? strcspn(zip->files[0].path, "/") : 0;
    if (! n || ! zip->files[0].path[n] || n >= size)
        return 0;
    snprintf(name, size, "%.*s", (int) n, zip->files[0].path);
    for (int i = 0; i < zip->count; i++)
        if (strncmp(zip->files[i].path, name, n) || zip->files[i].path[n] != '/')
            return 0;
    for (int i = 0; i < zip->count; i++)
        memmove(zip->files[i].path, zip->files[i].path + n + 1, strlen(zip->files[i].path + n + 1) + 1);
    return 1;
}

typedef struct
{
    char* text;
    size_t size;
} Text;
static int add_text(void* to, const void* data, size_t size)
{
    Text* text = to;
    memcpy(text->text + text->size, data, size);
    text->text[text->size += size] = 0;
    return 0;
}

/* ---- checking a release ---- */
static int by_path(const void* a, const void* b)
{
    return strcasecmp((*(const PackageFile* const*) a)->path, (*(const PackageFile* const*) b)->path);
}

typedef struct
{
    const Package* package;
    const PackageFile** sorted;
    Path extra;
} Listed;

static int only_listed(void* to, const char* path, long long size)
{
    Listed* listed = to;
    const PackageFile key = {.path = (char*) path, .rest = path, .size = size}, *k = &key;
    int ours = same_name(path, LIST);
    for (int i = 0; i < listed->package->program_count && ! ours; i++) /* the copy that keep_list() made */
        ours = same_name(base_name(path), LIST) && strlen(path) == strlen(listed->package->programs[i].folder) + sizeof LIST &&
               ! strncasecmp(path, listed->package->programs[i].folder, strlen(listed->package->programs[i].folder));
    if (ours ||
        bsearch(&k, listed->sorted, (size_t) listed->package->count, sizeof k, by_path))
        return 0;
    snprintf(listed->extra, sizeof listed->extra, "%s", path);
    return 1;
}

/* Everything on the list has to be there, whole, and nothing else. */
static int check_against_list(Item* item)
{
    const Package* package = &item->package;
    Listed listed = {package, malloc((size_t) package->count * sizeof *listed.sorted), ""};
    Path path, file;
    int result = 0;
    if (! listed.sorted)
        return -1;
    for (int i = 0; i < package->count; i++)
        listed.sorted[i] = &package->files[i];
    qsort(listed.sorted, (size_t) package->count, sizeof *listed.sorted, by_path);
    if (item->zipped)
        for (int i = 0; i < item->zip.count && ! *listed.extra; i++)
            (void) only_listed(&listed, item->zip.files[i].path, 0);
    else if (*item->source && on_stick(item, path, item->root) == 0)
        (void) walk(path, DEEPEST, only_listed, &listed);
    free(listed.sorted);
    if (*listed.extra)
        return problem(item, "has a file that its list does not name: %.100s", listed.extra);
    for (int i = 0; i < package->count && result == 0; i++)
    {
        const PackageFile* want = &package->files[i];
        struct stat st;
        long long size = -1;
        const ZipFile* zipped = item->zipped ? in_zip(&item->zip, want->path) : NULL;
        if (zipped)
            size = zipped->size;
        else if (! item->zipped && join(path, item->root, want->path) == 0 && on_stick(item, file, path) == 0 && stat(file, &st) == 0)
            size = (long long) st.st_size;
        if (! *item->source && want->place == PLACE_TEXT)
            continue; /* somebody who sets up a stick may leave a text out */
        if (size != want->size)
            result = problem(item, "is not complete: %.100s is missing or cut off. Copy it again.", want->path);
    }
    return result;
}

static int damaged(Item* item, const char* path)
{
    return problem(item, "is damaged: %.100s is not what its list says. Download it and copy it again.", path);
}

/* The files as they are needed in one place: a ZIP is unpacked beside everything, a folder is checked where it is. */
static int prepare_files(Item* item)
{
    Package* package = &item->package;
    long long room = 0;
    const int texts = ! item->zipped && ! package->listed; /* they are deleted at the end, but only as they are now */
    for (int i = 0; i < package->count; i++)
        if (package->files[i].place != PLACE_TEXT || texts)
        {
            item->work.total += package->files[i].size;
            room += item->zipped ? (package->files[i].size + 32767) / 32768 * 32768 : 0;
        }
    if (has_room(item, room) != 0)
        return -1;
    for (int i = 0; i < package->count; i++)
    {
        PackageFile* file = &package->files[i];
        Path inner, path;
        Hash hash;
        if (file->place == PLACE_TEXT && ! texts)
            continue;
        if (item->zipped ? unpack(item, in_zip(&item->zip, file->path), file->path, hash) != 0
                         : join(inner, item->root, file->path) != 0 || on_stick(item, path, inner) != 0 ||
                               hash_file(path, hash, &item->work) != 0)
            return item->zipped ? -1 : damaged(item, file->path);
        if (package->listed && memcmp(hash, file->hash, sizeof hash))
            return damaged(item, file->path);
        memcpy(file->hash, hash, sizeof hash);
    }
    return 0;
}

/* The list stays with each program, so that the next update knows which files are the user's. */
static int keep_list(Item* item)
{
    for (int i = 0; item->package.listed && i < item->package.program_count; i++)
    {
        Path place, inner, path, list;
        Hash hash;
        if (join(place, item->package.programs[i].folder, LIST) != 0 || join(inner, item->root, place) != 0 ||
            on_stick(item, path, inner) != 0 || remove_file(path) != 0)
            return -1;
        if (item->zipped ? unpack(item, in_zip(&item->zip, LIST), place, hash) != 0
                         : join(inner, item->root, LIST) != 0 || on_stick(item, list, inner) != 0 || copy_file(list, path) != 0)
            return -1;
    }
    return 0;
}

/* A whole file can still be one for another machine. */
static int check_programs(Item* item)
{
    const Package* package = &item->package;
    Path inner, path;
    for (int i = 0; i < package->count; i++)
    {
        const PackageFile* file = &package->files[i];
        int library = 0;
        if ((file->place != PLACE_APP && file->place != PLACE_PLUGIN) || join(inner, item->root, file->path) != 0 ||
            on_stick(item, path, inner) != 0)
            continue;
        const int arm = program_is_arm(path, NULL, NULL, &library);
        if (arm < 0)
            return problem(item, "is damaged: %.100s is cut off.", file->path);
        if (is_plugin(file) && (arm != 1 || ! library))
            return problem(item, "is not for the SP-16: %.100s", file->path);
    }
    for (int i = 0; i < package->program_count; i++)
    {
        Program program;
        if (join(inner, item->root, package->programs[i].folder) != 0 || on_stick(item, path, inner) != 0 ||
            program_in(path, package->programs[i].id, &program) != 0)
            return problem(item, package->program_count > 1 ? "has no program for the SP-16 in %s." : "has no program for the SP-16.",
                           package->programs[i].folder);
    }
    return 0;
}

/* The new Linux is started from what is in kernel/, so nothing damaged gets there: each file with a .sha256 is compared. */
static int check_kernel(Item* item)
{
    const Package* package = &item->package;
    for (int i = 0; i < package->count; i++)
    {
        const PackageFile *sums = &package->files[i], *file;
        Path inner, path;
        char sum[HASH_TEXT];
        if (sums->place != PLACE_KERNEL || ! ends_with(sums->rest, ".sha256"))
            continue;
        snprintf(path, sizeof path, "%.*s", (int) strlen(sums->rest) - 7, sums->rest);
        if (! (file = package_file(package, PLACE_KERNEL, path)))
            continue;
        char* text = join(inner, item->root, sums->path) == 0 && on_stick(item, path, inner) == 0 ? read_text(path, 4096, NULL) : NULL;
        hash_text(sum, file->hash);
        const int good = text && ! strncasecmp(text, sum, HASH_TEXT - 1) && ! strchr("0123456789abcdefABCDEF_", text[HASH_TEXT - 1] ? text[HASH_TEXT - 1] : ' ');
        free(text);
        if (! good || ! file->size)
            return problem(item, "is damaged: %.100s is not what its .sha256 says. Download it and copy it again.", file->path);
    }
    return 0;
}

static int carry_out(Item* item)
{
    makes_room = 0;
    if (plan_apply(item->updates->stick, 0, item->updates->notes) != 0)
        return plan_waits(item->updates->stick) ? -1 : problem(item, "could not be installed, and nothing was changed.", "");
    item->updates->installed++;
    return 0;
}

static int install_release(Item* item)
{
    Package* package = &item->package;
    Path label;
    Checked checked = {item->updates->stick, "", "", item->zipped ? &item->zip : NULL, package, ""};
    snprintf(checked.root, sizeof checked.root, "%s", item->root);
    snprintf(checked.source, sizeof checked.source, "%s", item->source);
    snprintf(label, sizeof label, "%s%s%s", *package->name ? package->name : item->pack, *package->version ? " " : "", package->version);
    copy_name(checked.label, sizeof checked.label, label);
    snprintf(item->work.what, sizeof item->work.what, item->set_up ? "Setting up %s" : "Installing %s", checked.label);
    show(&item->work);
    if ((package->listed && check_against_list(item) != 0) || prepare_files(item) != 0 || check_programs(item) != 0 ||
        check_kernel(item) != 0)
        return -1;
    if (makes_room)
        clear_away(REPLACED);
    if (keep_list(item) != 0)
        return problem(item, "could not be written to the stick.", "");
    if (plan_package(&checked) != 0)
        return problem(item, "%s", plan_error());
    return carry_out(item);
}

/* ---- sample packs: only sounds, and only after the user said yes ---- */
static int is_sound(const char* name)
{
    return ends_with(name, ".wav") || ends_with(name, ".aif") || ends_with(name, ".aiff") || ends_with(name, ".flac") ||
           ends_with(name, ".mp3");
}

typedef struct
{
    int sounds, others; /* others: what a program or plug-in would have */
} Content;
static int look_at(void* to, const char* path, long long size)
{
    Content* c = to;
    (void) size;
    c->sounds += is_sound(path);
    c->others += ends_with(path, ".clap") || ends_with(path, ".bin") || ends_with(path, ".so") || ends_with(path, ".sixteen") ||
                 same_name(base_name(path), "app.ini") || same_name(path, LIST);
    return 0;
}

static int put_off(Item* item, int yes)
{
    if (yes)
        return 0;
    if (! names_have(&item->updates->asked, item->name) && ! *item->updates->notes->samples)
    {
        snprintf(item->updates->notes->samples, sizeof item->updates->notes->samples, "%s", item->name);
        snprintf(item->updates->notes->pack, sizeof item->updates->notes->pack, "%s", item->pack);
    }
    return 1;
}

static int install_samples_from(Item* item)
{
    Checked checked = {item->updates->stick, "", "", item->zipped ? &item->zip : NULL, &item->package, ""};
    Path from;
    snprintf(item->work.what, sizeof item->work.what, "Adding %s", item->pack);
    snprintf(from, sizeof from, "%s", item->root);
    show(&item->work);
    if (item->package.count) /* it has a list */
    {
        if (check_against_list(item) != 0 || prepare_files(item) != 0 || join(from, item->root, "samples") != 0)
            return -1;
    }
    else if (item->zipped)
    {
        long long room = 0;
        for (int i = 0; i < item->zip.count; i++)
            item->work.total += item->zip.files[i].size, room += (item->zip.files[i].size + 32767) / 32768 * 32768;
        if (has_room(item, room) != 0)
            return -1;
        for (int i = 0; i < item->zip.count; i++)
        {
            Path place, path, folder, inner;
            Hash hash;
            snprintf(place, sizeof place, "%s", item->zip.files[i].path);
            clean_name(place);
            if (! good_path(place))
                return problem(item, "has a file with a name that is not allowed: %.100s", place);
            /* Names that are one on a stick, or became one just now, get a number */
            if (join(inner, item->root, place) == 0 && on_stick(item, path, inner) == 0 && exists(path))
            {
                const size_t n = (size_t) (base_name(place) - place);
                snprintf(folder, sizeof folder, "%.*s", (int) (base_name(path) - path - 1), path);
                if (free_name(path, folder, base_name(place)) != 0)
                    return problem(item, "has a file with a name that is not allowed: %.100s", place);
                snprintf(place + n, sizeof place - n, "%s", base_name(path));
            }
            if (unpack(item, &item->zip.files[i], place, hash) != 0)
                return -1;
        }
    }
    else
    {
        Path path;
        if (has_room(item, 0) != 0)
            return -1;
        if (on_stick(item, path, from) == 0)
            drop_junk(path, 1);
    }
    snprintf(checked.source, sizeof checked.source, "%s", item->source);
    snprintf(checked.root, sizeof checked.root, "%s", item->root);
    for (char* p = item->pack; (p = strchr(p, '/')) != NULL;) /* it is one name, not a path */
        *p = '_';
    clean_name(item->pack);
    if (plan_samples(&checked, from, item->pack) != 0)
        return problem(item, "%s", plan_error());
    return carry_out(item);
}

/* ---- one thing in `updates` ---- */
static int read_list(Item* item, char* text)
{
    if (text && package_parse(&item->package, text) == 0)
        return 0;
    return problem(item, "%s", text ? package_error() : "is damaged.");
}

static int install_listed(Item* item, int yes)
{
    if (item->package.type != SAMPLES)
        return install_release(item);
    if (*item->package.name)
        copy_name(item->pack, sizeof item->pack, item->package.name);
    return put_off(item, yes) ? 0 : install_samples_from(item);
}

static char* text_of(Item* item, const ZipFile* file) /* free() it */
{
    Path inner, path;
    if (! item->zipped)
        return join(inner, item->root, file->path) == 0 && on_stick(item, path, inner) == 0 ? read_text(path, MOST_LIST, NULL) : NULL;
    Text text = {file->size <= MOST_LIST ? calloc(1, (size_t) file->size + 1) : NULL, 0};
    if (text.text && zip_read(&item->zip, file, add_text, &text) == 0)
        return text.text;
    free(text.text);
    return NULL;
}

/* item->zip has the files, of a ZIP or of a folder */
static int install_files(Item* item, int yes)
{
    char wrapper[sizeof item->pack] = "";
    for (int stripped = 0;; stripped = 1)
    {
        const ZipFile* list = in_zip(&item->zip, LIST);
        if (list)
        {
            char* text = text_of(item, list);
            const int result = read_list(item, text);
            free(text);
            return result == 0 ? install_listed(item, yes) : -1;
        }
        const int found = package_from_zip(&item->package, &item->zip);
        if (found <= 0)
            return found == 0 ? install_release(item) : problem(item, "%s", package_error());
        package_free(&item->package);
        if (stripped)
            break;
        if (! strip_wrapper(&item->zip, wrapper, sizeof wrapper))
        {
            *wrapper = 0;
            break;
        }
        if (! item->zipped && join(item->root, item->source, wrapper) != 0)
            return problem(item, "has a path that is too long.", "");
    }
    Path path;
    Content content = {0, 0};
    for (int i = 0; i < item->zip.count; i++)
        (void) look_at(&content, item->zip.files[i].path, 0);
    if (! item->zip.count && ! item->zipped && on_stick(item, path, item->source) == 0 && remove_empty(path) == 0)
        return 0;
    if (content.others && ! item->zipped)
        return problem(item, "has no package.txt. Put the ZIP itself in updates.", "");
    if (! content.sounds || content.others)
        return problem(item, "is nothing this menu can install: it has no package.txt.", "");
    if (! item->zipped)
        strcpy(item->root, item->source);
    else if (*wrapper)
        copy_name(item->pack, sizeof item->pack, wrapper);
    return put_off(item, yes) ? 0 : install_samples_from(item);
}

static int install_zip(Item* item, int yes)
{
    Path path;
    if (on_stick(item, path, item->source) != 0 || zip_open(&item->zip, path) != 0)
        return problem(item, "%s", zip_error());
    item->zipped = 1;
    snprintf(item->root, sizeof item->root, "%s", FILES);
    return install_files(item, yes);
}

static int add_to_zip(void* to, const char* path, long long size)
{
    Zip* zip = to;
    if (zip->count % 64 == 0)
    {
        ZipFile* more = realloc(zip->files, (size_t) (zip->count + 64) * sizeof *more);
        if (! more)
            return -1;
        zip->files = more;
    }
    ZipFile* file = &zip->files[zip->count];
    memset(file, 0, sizeof *file);
    file->size = size;
    if (! (file->path = strdup(path)))
        return -1;
    zip->count++;
    return 0;
}

static int install_folder(Item* item, int yes)
{
    Path path;
    snprintf(item->root, sizeof item->root, "%s", item->source);
    if (on_stick(item, path, item->root) != 0 || walk(path, DEEPEST, add_to_zip, &item->zip) != 0)
        return problem(item, "cannot be read.", "");
    return install_files(item, yes);
}

static void install_item(Updates* updates, const char* name, int yes)
{
    Item item;
    Path path;
    memset(&item, 0, sizeof item);
    item.updates = updates, item.zip.fd = -1;
    item.work.progress = updates->progress;
    copy_name(item.name, sizeof item.name, name);
    copy_name(item.pack, sizeof item.pack, name);
    if (join(item.source, UPDATES, name) != 0 || on_stick(&item, path, item.source) != 0)
        return;
    if (! good_path(name))
        (void) problem(&item, "has a name this menu cannot use. Give it another one.", "");
    else if (ends_with(name, ".download") || ends_with(name, ".crdownload") || ends_with(name, ".part"))
        (void) problem(&item, "is a download that did not finish.", "");
    else if (is_folder(path))
        (void) install_folder(&item, yes);
    else if (ends_with(name, ".zip"))
    {
        snprintf(path, sizeof path, "%.*s", (int) strlen(name) - 4, name);
        copy_name(item.pack, sizeof item.pack, path);
        (void) install_zip(&item, yes);
    }
    else if (ends_with(name, ".clap"))
        (void) problem(&item, "belongs in Plugins. Copy it there.", "");
    else if (is_sound(name))
        (void) problem(&item, "is a single sound. Put your sounds in a folder, and that folder in updates.", "");
    else
        (void) problem(&item, "is nothing this menu can install.", "");
    package_free(&item.package);
    zip_close(&item.zip);
    if (! plan_waits(updates->stick))
        clear_away(STAGING);
}

/* A new stick: the release's own files are at its top. */
static void set_up_stick(Updates* updates)
{
    Item item;
    Path path;
    memset(&item, 0, sizeof item);
    item.updates = updates, item.zip.fd = -1, item.set_up = 1;
    item.work.progress = updates->progress;
    snprintf(item.name, sizeof item.name, "What was copied to the stick");
    char* text = on_stick(&item, path, LIST) == 0 ? read_text(path, MOST_LIST, NULL) : NULL;
    if (read_list(&item, text) == 0)
    {
        if (item.package.type == SAMPLES)
            (void) problem(&item, "is a sample pack. Put its ZIP in updates.", "");
        else
            (void) install_release(&item);
    }
    free(text);
    package_free(&item.package);
    if (! plan_waits(updates->stick))
        clear_away(STAGING);
}

/* ---- for main.c ---- */
static void read_asked(const char* stick, Names* asked)
{
    Path path;
    char* text = join(path, stick, OWN "/asked.txt") == 0 ? read_text(path, 65536, NULL) : NULL;
    for (char* line = text ? strtok(text, "\n") : NULL; line; line = strtok(NULL, "\n"))
        (void) names_add(asked, line);
    free(text);
}

/* What was put aside goes back where nothing took its place. A program goes back as a whole or not at all. */
static void put_back(const char* aside, const char* place, int is_top)
{
    Names names = {NULL, 0};
    Path from, to;
    names_of(&names, aside);
    for (int i = 0; i < names.count; i++)
    {
        const char* name = names.items[i];
        if (join(from, aside, name) != 0 || join(to, place, name) != 0)
            continue;
        if (! exists(to))
            (void) move_there(from, to);
        else if (is_top && (same_name(name, "apps") || same_name(name, "Plugins")))
            put_back(from, to, 0);
    }
    names_free(&names);
}

/* Renames begin only when both copies of the plan are on the drive. If plan.txt is there and neither is whole, some may be
 * done, and nobody knows which. So they are undone as far as that goes, and the next update does not delete the rest. */
static void drop_damaged_plan(const char* stick)
{
    Path plan, other, aside;
    if (join(plan, stick, PLAN) != 0 || join(other, stick, PLAN_COPY) != 0 || join(aside, stick, REPLACED) != 0)
        return;
    if (exists(plan) && exists(aside))
    {
        boot_log("the plan of an update is damaged. What it replaced goes back, or stays in " OWN);
        put_back(aside, stick, 1);
        remove_empty_folders(aside);
        if (exists(aside) && give_way(aside) != 0)
            return;
    }
    if (exists(plan))
        (void) remove_file(plan);
    if (exists(other))
        (void) remove_file(other);
}

void install_all(const char* stick, int ask_again, Progress progress, Notes* notes)
{
    Updates updates = {stick, progress, notes, 0, {NULL, 0}};
    Names names = {NULL, 0};
    Path path;
    memset(notes, 0, sizeof *notes);
    use_stick(stick);
    /* A program may have made the stick read-only so that it can be pulled. Then only something to install opens it. */
    const int closed = stick_is_closed();
    if (! closed && join(path, stick, UPDATES) == 0)
        (void) make_folders(path);
    if (plan_waits(stick))
    {
        if (progress)
            progress("Finishing an update", 0);
        makes_room = 0;
        if (plan_apply(stick, 1, notes) == 0)
            updates.installed += *notes->news != 0;
        else if (plan_waits(stick))
        {
            (void) stay_writable();
            return;
        }
        else
            makes_room = 1; /* it had not begun: the same update is checked again below */
    }
    else
        drop_damaged_plan(stick);
    clear_away(STAGING); /* what an update that was cut off before its plan was unpacking */
    if (join(path, stick, LIST) == 0 && is_file(path))
        set_up_stick(&updates);
    if (! ask_again)
    {
        read_asked(stick, &updates.asked);
        for (int i = 0; i < could_not_add.count; i++)
            (void) names_add(&updates.asked, could_not_add.items[i]);
    }
    if (join(path, stick, UPDATES) == 0)
        names_of(&names, path);
    for (int i = 0; i < names.count && ! plan_waits(stick); i++)
        install_item(&updates, names.items[i], 0);
    if (! plan_waits(stick) && join(path, stick, "apps/driftos/app.ini") == 0 && is_file(path) && plan_older_settings(stick))
        (void) plan_apply(stick, 0, notes);
    if (updates.installed > 1)
        snprintf(notes->news, sizeof notes->news, "%d updates are installed", updates.installed);
    names_free(&names);
    names_free(&updates.asked);
    if (! closed || updates.installed)
        (void) stay_writable();
}

void install_samples(const char* stick, int yes, Progress progress, Notes* notes)
{
    char name[sizeof notes->samples];
    Updates updates = {stick, progress, notes, 0, {NULL, 0}};
    strcpy(name, notes->samples);
    *notes->samples = 0;
    if (yes)
    {
        install_item(&updates, name, 1);
        if (! updates.installed)
            (void) names_add(&could_not_add, name);
        (void) stay_writable();
        return;
    }
    Path path;
    read_asked(stick, &updates.asked);
    if (! names_have(&updates.asked, name) && join(path, stick, OWN) == 0 && make_folders(path) == 0 &&
        join(path, stick, OWN "/asked.txt") == 0)
    {
        char* before = read_text(path, 65536, NULL);
        char* text = malloc((before ? strlen(before) : 0) + strlen(name) + 2);
        if (text)
            sprintf(text, "%s%s\n", before ? before : "", name), (void) replace_text(path, text);
        free(before);
        free(text);
    }
    names_free(&updates.asked);
}
