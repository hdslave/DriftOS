/* package.txt: what a release is and which files it has. docs/release-zip.md describes it for everyone who makes one.
 * DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MOST_FILES 20000

static char error[300];

const char* package_error(void)
{
    return error;
}

static int wrong(const char* fmt, const char* what)
{
    snprintf(error, sizeof error, fmt, what);
    return -1;
}

int good_id(const char* id)
{
    const size_t n = strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_-");
    return n > 0 && n <= 32 && ! id[n] && strcmp(id, "bootmenu") && strcmp(id, "presets");
}

/* ---- names ---- */
/* How many bytes the letter has in UTF-8, or 0 when this is not UTF-8. The stick takes nothing else. */
static size_t letter(const char* text)
{
    static const unsigned least[] = {0, 0, 0x80, 0x800, 0x10000};
    const unsigned char* p = (const unsigned char*) text;
    const size_t n = *p < 0x80 ? 1 : (*p & 0xe0) == 0xc0 ? 2 : (*p & 0xf0) == 0xe0 ? 3 : (*p & 0xf8) == 0xf0 ? 4 : 0;
    unsigned code = n > 1 ? *p & (0x7fu >> n) : 0;
    for (size_t i = 1; i < n; i++)
    {
        if ((p[i] & 0xc0) != 0x80)
            return 0;
        code = code << 6 | (p[i] & 0x3f);
    }
    return n > 1 && (code < least[n] || code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) ? 0 : n;
}

void copy_name(char* to, size_t size, const char* from)
{
    size_t n = strlen(from);
    if (n >= size)
        for (n = size - 1; n && (from[n] & 0xc0) == 0x80;)
            n--;
    memmove(to, from, n);
    to[n] = 0;
}

static int is_bad(const char* path, const char* p) /* the character at `p`, in a path */
{
    const int first = p == path || p[-1] == '/', last = ! p[1] || p[1] == '/';
    return (unsigned char) *p < 32 || *p == 127 || strchr("\\:*?\"<>|", *p) || ((first || last) && (*p == '.' || *p == ' '));
}

void clean_name(char* name)
{
    for (char* p = name; *p;)
    {
        const size_t n = letter(p);
        if (! n || (n == 1 && is_bad(name, p)))
            *p++ = '_';
        else
            p += n;
    }
}

/* Names that every computer and FAT32 can hold, that nobody hides, and that never lead out of a folder. */
int good_path(const char* path)
{
    size_t n;
    if (! *path || strlen(path) > 200)
        return 0;
    for (const char* p = path; *p; p += n)
        if (! (n = letter(p)) || (n == 1 && is_bad(path, p)) || (*p == '/' && (p == path || p[1] == '/' || ! p[1])))
            return 0;
    return 1;
}

/* ---- places ---- */
static const char* below(const char* path, const char* folder) /* "app/x" below "app" is "x" */
{
    const size_t n = strlen(folder);
    return ! strncasecmp(path, folder, n) && path[n] == '/' ? path + n + 1 : NULL;
}

static int is_text(const char* name)
{
    return ends_with(name, ".txt") || ends_with(name, ".md") || ends_with(name, ".pdf") || ends_with(name, ".html");
}

int is_plugin(const PackageFile* file)
{
    return file->place == PLACE_PLUGIN && ends_with(file->rest, ".clap");
}

size_t plugin_folder(const PackageFile* file)
{
    const size_t n = strcspn(file->rest, "/");
    return file->place == PLACE_PLUGIN && file->rest[n] ? n : 0;
}

/* app/x, or apps/<id>/x in a package with several programs: which one, or -1 */
static int program_of(Package* package, const char* path, const char** rest)
{
    PackageProgram program = {"", "app"};
    const char* inner = below(path, "app");
    if (! inner)
    {
        const char* in_apps = below(path, "apps");
        const size_t n = in_apps ? strcspn(in_apps, "/") : 0;
        if (! n || ! in_apps[n] || n >= sizeof program.id)
            return -1;
        snprintf(program.folder, sizeof program.folder, "%.*s", (int) (in_apps - path + (long) n), path);
        for (size_t i = 0; i < n; i++)
            program.id[i] = (char) tolower((unsigned char) in_apps[i]);
        inner = in_apps + n + 1;
    }
    *rest = inner;
    for (int i = 0; i < package->program_count; i++)
        if (same_name(package->programs[i].folder, program.folder))
            return i;
    PackageProgram* more = realloc(package->programs, (size_t) (package->program_count + 1) * sizeof *more);
    if (! more)
        return -1;
    package->programs = more;
    more[package->program_count] = program;
    return package->program_count++;
}

/* `file` has its path. This finds its place. */
static Place place_of(Package* package, PackageFile* file)
{
    const PackageType type = package->type;
    const char *path = file->path, *rest = path;
    file->rest = path;
    if (! strchr(path, '/'))
    {
        if (type == APP && same_name(path, "autoexec.bin"))
            return PLACE_MENU;
        if (type == PLUGIN && ends_with(path, ".clap"))
            return PLACE_PLUGIN;
        return is_text(path) ? PLACE_TEXT : PLACE_NONE;
    }
    if (type == APP && (file->program = program_of(package, path, &file->rest)) >= 0)
        return same_name(file->rest, "package.txt") ? PLACE_NONE : PLACE_APP;
    if ((type == APP || type == KERNEL) && (rest = below(path, "kernel")) != NULL)
        return file->rest = rest, PLACE_KERNEL;
    if (type == SAMPLES && (rest = below(path, "samples")) != NULL)
        return file->rest = rest, PLACE_SAMPLE;
    if ((type == APP || type == PLUGIN) && (rest = below(path, "plugins")) != NULL)
        file->rest = rest;
    else if (type != PLUGIN)
        return PLACE_NONE;
    /* Beside X.clap a plug-in's own release may have a folder with its data */
    const int in_folder = strchr(file->rest, '/') != NULL, clap = ends_with(file->rest, ".clap");
    return in_folder ? (type == PLUGIN && ! clap ? PLACE_PLUGIN : PLACE_NONE) : clap ? PLACE_PLUGIN : PLACE_NONE;
}

static int read_hash(const char* text, Hash hash)
{
    for (int i = 0; i < 64; i++)
    {
        const char* digits = "0123456789abcdef";
        const char* at = text[i] ? strchr(digits, tolower((unsigned char) text[i])) : NULL;
        if (! at)
            return -1;
        hash[i / 2] = (uint8_t) (hash[i / 2] << 4 | (at - digits));
    }
    return text[64] ? -1 : 0;
}

static PackageFile* add_file(Package* package, const char* path, long long size)
{
    if (package->count >= MOST_FILES)
        return NULL;
    if (package->count % 64 == 0)
    {
        PackageFile* more = realloc(package->files, (size_t) (package->count + 64) * sizeof *more);
        if (! more)
            return NULL;
        package->files = more;
    }
    PackageFile* file = &package->files[package->count];
    memset(file, 0, sizeof *file);
    file->path = strdup(path), file->size = size;
    if (! file->path)
        return NULL;
    file->rest = file->path;
    package->count++;
    return file;
}

static int add_earlier(Package* package, const char* name, const char* hash)
{
    EarlierFile* more = realloc(package->earlier, (size_t) (package->earlier_count + 1) * sizeof *more);
    if (! more)
        return -1;
    package->earlier = more;
    EarlierFile* earlier = &more[package->earlier_count];
    memset(earlier, 0, sizeof *earlier);
    if (read_hash(hash, earlier->hash) != 0 || ! (earlier->name = strdup(name)))
        return -1;
    earlier->file = package->count - 1;
    package->earlier_count++;
    return 0;
}

static void read_key(Package* package, const char* key, const char* value)
{
    if (! strcmp(key, "id"))
        snprintf(package->id, sizeof package->id, "%s", good_id(value) ? value : "");
    else if (! strcmp(key, "name"))
        copy_name(package->name, sizeof package->name, value);
    else if (! strcmp(key, "version"))
        copy_name(package->version, sizeof package->version, value);
    else if (! strcmp(key, "launcher"))
        (void) sscanf(value, "%32s %d", package->launcher, &package->launcher_version);
}

static int by_path(const void* a, const void* b)
{
    return strcasecmp((*(const PackageFile* const*) a)->path, (*(const PackageFile* const*) b)->path);
}

/* A stick has one file for two names that differ only in capitals. */
static const char* path_twice(const Package* package)
{
    const char* twice = NULL;
    const PackageFile** sorted = malloc((size_t) package->count * sizeof *sorted);
    if (! sorted)
        return "";
    for (int i = 0; i < package->count; i++)
        sorted[i] = &package->files[i];
    qsort(sorted, (size_t) package->count, sizeof *sorted, by_path);
    for (int i = 1; i < package->count && ! twice; i++)
        if (same_name(sorted[i - 1]->path, sorted[i]->path))
            twice = sorted[i]->path;
    free(sorted);
    return twice;
}

/* The one folder that a plug-in's release may have is beside the plug-in, whatever its name. With more than one, or with
 * several plug-ins, only the names can say what belongs together. */
static int check_folders(const Package* package)
{
    static const char* const taken[] = {"apps",    "data",    "kernel",   "updates",            "Plugins", "PluginDocs",
                                        "Presets", "Samples", "Projects", "PIONEER DJ SAMPLER", "TORAIZ"};
    const PackageFile* other = NULL;
    for (int i = 0; i < package->count; i++)
    {
        const PackageFile* file = &package->files[i];
        const size_t n = plugin_folder(file);
        int owned = ! n || is_plugin(file) || (other && ! strncasecmp(other->rest, file->rest, n + 1));
        for (int k = 0; k < package->count && ! owned; k++)
        {
            const PackageFile* plugin = &package->files[k];
            const size_t stem = strlen(plugin->rest) - 5;
            owned = is_plugin(plugin) && ! strncasecmp(plugin->rest, file->rest, n) && (stem == n || plugin->rest[n] == '/');
        }
        for (size_t k = 0; n && package->type == PLUGIN && k < sizeof taken / sizeof *taken; k++)
            if (strlen(taken[k]) == n && ! strncasecmp(taken[k], file->rest, n))
                return wrong("has a file that belongs nowhere: %.100s", file->path);
        if (! owned && other)
            return wrong("has a folder that belongs to none of its plug-ins: %.100s", file->path);
        if (! owned)
            other = file;
    }
    return 0;
}

const PackageFile* package_file(const Package* package, Place place, const char* rest)
{
    for (int i = 0; i < package->count; i++)
        if (package->files[i].place == place && same_name(package->files[i].rest, rest))
            return &package->files[i];
    return NULL;
}

/* What the files are together. The list and an older ZIP have the same rules here. */
static int check_whole(Package* package)
{
    int places[PLACE_TEXT + 1] = {0};
    static const char* const kernel[] = {KERNEL_FILES};
    for (int i = 0; i < package->count; i++)
        places[package->files[i].place]++;
    if (! places[package->type == APP       ? PLACE_APP
                 : package->type == PLUGIN  ? PLACE_PLUGIN
                 : package->type == SAMPLES ? PLACE_SAMPLE
                                            : PLACE_KERNEL])
        return wrong("holds nothing to install.", "");
    for (int i = 0; i < package->program_count; i++)
    {
        PackageProgram* program = &package->programs[i];
        if (! *program->id)
            strcpy(program->id, package->id);
        if (! good_id(program->id))
            return wrong(*program->id ? "has a program with an id that is not allowed: %s" : "has no usable id in its list.", program->id);
        for (int k = 0; k < i; k++)
            if (! strcmp(package->programs[k].id, program->id))
                return wrong("holds two programs with the id %s.", program->id);
    }
    for (size_t i = 0; places[PLACE_KERNEL] && i < sizeof kernel / sizeof *kernel; i++)
        if (! package_file(package, PLACE_KERNEL, kernel[i]))
            return wrong("brings a kernel without kernel/%s.", kernel[i]);
    const char* twice = path_twice(package);
    return twice ? wrong("has two files that are one on a stick: %.100s", twice) : check_folders(package);
}

int package_parse(Package* package, char* text)
{
    int ended = 0, typed = 0, line_number = 0;
    char* next = text;
    memset(package, 0, sizeof *package);
    package->listed = 1;
    *error = 0;
    while (! ended && next && *next)
    {
        char *line = next, *words[4] = {NULL}, *p;
        next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        line_number++;
        for (p = line + strlen(line); p > line && isspace((unsigned char) p[-1]);)
            *--p = 0;
        if (! *line || *line == '#')
            continue;
        if (! strcmp(line, "end"))
        {
            ended = 1;
            continue;
        }
        const size_t key = strspn(line, "abcdefghijklmnopqrstuvwxyz_");
        if (line[key] == '=')
        {
            line[key] = 0;
            const char* value = line + key + 1;
            if (! strcmp(line, "type"))
            {
                typed = 1;
                if (! strcmp(value, "app"))
                    package->type = APP;
                else if (! strcmp(value, "plugin"))
                    package->type = PLUGIN;
                else if (! strcmp(value, "samples"))
                    package->type = SAMPLES;
                else if (! strcmp(value, "kernel"))
                    package->type = KERNEL;
                else
                    return wrong("holds \"%s\", which needs a newer start menu.", value);
            }
            else
                read_key(package, line, value);
            continue;
        }
        /* file HASH SIZE PATH, or old HASH PATH: words with spaces or tabs between, the path to the end of the line */
        const int is_old = ! strncmp(line, "old", key), parts = is_old ? 3 : 4;
        p = line;
        for (int i = 0; i < parts && *p; i++)
        {
            words[i] = p;
            if (i == parts - 1)
                break;
            p += strcspn(p, " \t");
            if (*p)
                *p++ = 0;
            p += strspn(p, " \t");
        }
        const char* path = words[parts - 1];
        if (! path || (! is_old && strcmp(words[0], "file")) || ! typed)
            return wrong("has a list that this menu cannot read. It may need a newer start menu.", "");
        if (! good_path(path))
            return wrong("has a file with a name that is not allowed: %.100s", path);
        if (is_old)
        {
            const char* name = below(path, "plugins") ? below(path, "plugins") : path;
            if (! package->count || ! is_plugin(&package->files[package->count - 1]) || strchr(name, '/') || ! ends_with(name, ".clap") ||
                add_earlier(package, name, words[1]) != 0)
                return wrong("has a list that is damaged.", "");
            continue;
        }
        char* digits_end;
        const long long size = strtoll(words[2], &digits_end, 10);
        if (*digits_end || digits_end == words[2] || size < 0 || size >= 1LL << 31)
            return wrong("has a list that is damaged.", "");
        PackageFile* file = add_file(package, path, size);
        if (! file || read_hash(words[1], file->hash) != 0)
            return wrong("has a list that is damaged.", "");
        file->place = place_of(package, file);
        if (file->place == PLACE_NONE)
            return wrong("has a file that belongs nowhere: %.100s", file->path);
    }
    if (! ended)
        return wrong("was not copied completely. Copy it again.", "");
    return check_whole(package);
}

/* ---- ZIPs without a list ---- */
/* Manuals, optional MIDI guides and another start menu with its settings */
static int is_left_out(PackageType type, const char* path)
{
    /* Most of EMBER16 1.1.3's files are optional MIDI guides. Leave the player's library alone. */
    if (type == APP)
    {
        const char* guide = below(path, "PIONEER DJ SAMPLER/MIDI/Guides");
        if (guide && (ends_with(guide, ".csv") || same_name(guide, "README-GUIDES.txt") || same_name(guide, "LICENSE-midi.guide.txt")))
            return 1;
        if (below(path, "LICENSES") && is_text(path))
            return 1;
    }
    const char *in_plugins = below(path, "Plugins"), *inner = in_plugins ? in_plugins : path;
    const size_t n = strcspn(inner, "/");
    if (inner[n] && n > 5 && ! strncasecmp(inner + n - 5, "-docs", 5))
        return 1;
    if (strchr(path, '/'))
        return below(path, "PluginDocs") || below(path, "docs") || (type != PLUGIN && strstr(path, "/docs/"));
    return is_text(path) || same_name(path, "autoexec.bin") || same_name(path, "bootmenu.conf") || ! strncasecmp(path, "LICEN", 5);
}

/* One or more programs in apps/<id>/, plug-ins (at the top or in Plugins/), or a kernel */
int package_from_zip(Package* package, const Zip* zip)
{
    static const char* const kernel[] = {KERNEL_FILES};
    int apps = 0, plugins = 0, kernels = 0;
    memset(package, 0, sizeof *package);
    *error = 0;
    for (int i = 0; i < zip->count; i++)
    {
        const char *path = zip->files[i].path, *in_apps = below(path, "apps"), *in_plugins = below(path, "Plugins"), *in_kernel = below(path, "kernel");
        apps += in_apps && strchr(in_apps, '/');
        plugins += ends_with(path, ".clap") && (in_plugins || ! strchr(path, '/'));
        for (size_t k = 0; in_kernel && k < sizeof kernel / sizeof *kernel; k++)
            kernels += same_name(in_kernel, kernel[k]);
    }
    if (! apps && ! plugins && ! kernels)
        return 1;
    package->type = apps ? APP : plugins ? PLUGIN : KERNEL;
    for (int i = 0; i < zip->count; i++)
    {
        const char* path = zip->files[i].path;
        if (! good_path(path))
            return wrong("has a file with a name that is not allowed: %.100s", path);
        PackageFile* file = add_file(package, path, zip->files[i].size);
        if (! file)
            return wrong("holds too many files for this menu.", "");
        const int in_app = below(path, "apps") != NULL;
        file->place = ! in_app && is_left_out(package->type, path) ? PLACE_TEXT : place_of(package, file);
        /* Plugins/<Folder>/<File>.clap: how some releases have it (sp16plugins' SPEC.md, 2.5) */
        if (file->place == PLACE_NONE && package->type != KERNEL && ends_with(path, ".clap") && below(path, "Plugins") &&
            strchr(file->rest, '/') == strrchr(file->rest, '/'))
            file->place = PLACE_PLUGIN;
        if (file->place == PLACE_NONE)
            return wrong("has a file that belongs nowhere: %.100s", path);
    }
    return check_whole(package);
}

void package_free(Package* package)
{
    for (int i = 0; i < package->count; i++)
        free(package->files[i].path);
    for (int i = 0; i < package->earlier_count; i++)
        free(package->earlier[i].name);
    free(package->files);
    free(package->programs);
    free(package->earlier);
    memset(package, 0, sizeof *package);
}
