/* package.txt: what a release is and which files it has. docs/release-zip.md describes it for everyone who makes one.
 * DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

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

/* Names that every computer and FAT32 can hold, that nobody hides, and that never lead out of a folder. */
int good_path(const char* path)
{
    if (! *path || strlen(path) > 200)
        return 0;
    for (const char* part = path;; part++)
    {
        const size_t n = strcspn(part, "/");
        if (! n || *part == '.' || *part == ' ' || part[n - 1] == '.' || part[n - 1] == ' ')
            return 0;
        for (size_t i = 0; i < n; i++)
            if ((unsigned char) part[i] < 32 || part[i] == 127 || strchr("\\:*?\"<>|", part[i]))
                return 0;
        part += n;
        if (! *part)
            return 1;
    }
}

static const char* below(const char* path, const char* folder) /* "app/x" below "app" is "x" */
{
    const size_t n = strlen(folder);
    return ! strncasecmp(path, folder, n) && path[n] == '/' ? path + n + 1 : NULL;
}

static int is_text(const char* name)
{
    return ends_with(name, ".txt") || ends_with(name, ".md") || ends_with(name, ".pdf") || ends_with(name, ".html");
}

static int in_folder_of_plugin(const char* rest) /* X/..., the folder that a plug-in keeps its data in */
{
    return strchr(rest, '/') != NULL && ! ends_with(rest, ".clap");
}

static Place place_of(PackageType type, const char* path, const char** rest)
{
    *rest = path;
    if (! strchr(path, '/'))
    {
        if (type == APP && same_name(path, "autoexec.bin"))
            return PLACE_MENU;
        if (type == PLUGIN && ends_with(path, ".clap"))
            return PLACE_PLUGIN;
        return is_text(path) ? PLACE_TEXT : PLACE_NONE;
    }
    if (type == APP && below(path, "app"))
    {
        *rest = below(path, "app");
        return same_name(*rest, "package.txt") ? PLACE_NONE : PLACE_APP;
    }
    if (type == SAMPLES && below(path, "samples"))
    {
        *rest = below(path, "samples");
        return PLACE_SAMPLE;
    }
    if (type != SAMPLES && below(path, "plugins"))
        *rest = below(path, "plugins");
    else if (type != PLUGIN)
        return PLACE_NONE;
    if (! strchr(*rest, '/') && ends_with(*rest, ".clap"))
        return PLACE_PLUGIN;
    return type == PLUGIN && in_folder_of_plugin(*rest) ? PLACE_PLUGIN : PLACE_NONE;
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
        snprintf(package->name, sizeof package->name, "%s", value);
    else if (! strcmp(key, "version"))
        snprintf(package->version, sizeof package->version, "%s", value);
    else if (! strcmp(key, "launcher"))
        (void) sscanf(value, "%32s %d", package->launcher, &package->launcher_version);
}

static int by_path(const void* a, const void* b)
{
    return strcasecmp((*(const PackageFile* const*) a)->path, (*(const PackageFile* const*) b)->path);
}

static int no_path_twice(const Package* package)
{
    int good = 1;
    const PackageFile** sorted = malloc((size_t) package->count * sizeof *sorted);
    if (! sorted)
        return 0;
    for (int i = 0; i < package->count; i++)
        sorted[i] = &package->files[i];
    qsort(sorted, (size_t) package->count, sizeof *sorted, by_path);
    for (int i = 1; i < package->count; i++)
        good &= ! same_name(sorted[i - 1]->path, sorted[i]->path);
    free(sorted);
    return good;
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
        const char* rest;
        if (! path || (! is_old && strcmp(words[0], "file")) || ! typed)
            return wrong("has a list that this menu cannot read. It may need a newer start menu.", "");
        if (! good_path(path))
            return wrong("has a file with a name that is not allowed: %.100s", path);
        const Place place = place_of(package->type, path, &rest);
        if (is_old)
        {
            if (! package->count || package->files[package->count - 1].place != PLACE_PLUGIN || place != PLACE_PLUGIN || strchr(rest, '/') ||
                add_earlier(package, rest, words[1]) != 0)
                return wrong("has a list that is damaged.", "");
            continue;
        }
        char* digits_end;
        const long long size = strtoll(words[2], &digits_end, 10);
        if (*digits_end || digits_end == words[2] || size < 0 || size >= 1LL << 31)
            return wrong("has a list that is damaged.", "");
        if (place == PLACE_NONE)
            return wrong("has a file that belongs nowhere: %.100s", path);
        PackageFile* file = add_file(package, path, size);
        if (! file || read_hash(words[1], file->hash) != 0)
            return wrong("has a list that is damaged.", "");
        file->place = place;
        file->rest = file->path + (rest - path);
    }
    if (! ended)
        return wrong("was not copied completely. Copy it again.", "");
    if (package->type != PLUGIN && ! good_id(package->id) && package->type == APP)
        return wrong("has no usable id in its list.", "");
    int apps = 0, plugins = 0, samples = 0;
    for (int i = 0; i < package->count; i++)
    {
        const PackageFile* file = &package->files[i];
        apps += file->place == PLACE_APP;
        plugins += file->place == PLACE_PLUGIN && ! strchr(file->rest, '/');
        samples += file->place == PLACE_SAMPLE;
    }
    if (package->type == APP ? ! apps : package->type == PLUGIN ? ! plugins : ! samples)
        return wrong("holds nothing to install.", "");
    return no_path_twice(package) ? 0 : wrong("names a file twice in its list.", "");
}

/* ZIPs from before package.txt: apps/<id>/ with an app.ini, or plug-ins (alone, or in Plugins), with their manuals. */
int package_from_zip(Package* package, const Zip* zip)
{
    int apps = 0, plugins = 0;
    memset(package, 0, sizeof *package);
    package->type = PLUGIN;
    for (int i = 0; i < zip->count; i++) /* the program, when there is one */
    {
        const char* in_apps = below(zip->files[i].path, "apps");
        const char* slash = in_apps ? strchr(in_apps, '/') : NULL;
        if (! slash || strcmp(slash, "/app.ini"))
            continue;
        snprintf(package->id, sizeof package->id, "%.*s", (int) (slash - in_apps < 33 ? slash - in_apps : 0), in_apps);
        package->type = APP;
        if (! good_id(package->id) || apps++)
            return -1;
    }
    for (int i = 0; i < zip->count; i++)
    {
        const char *path = zip->files[i].path, *name = base_name(path), *rest = path;
        const char *in_apps = below(path, "apps"), *in_plugins = below(path, "Plugins");
        const char* in_app = in_apps ? below(in_apps, package->id) : NULL;
        Place place = PLACE_NONE;
        if (package->type == APP && in_app)
            place = PLACE_APP, rest = in_app;
        else if (below(path, "PluginDocs") || below(path, "docs") || strstr(path, "/docs/") ||
                 (! strchr(path, '/') && (is_text(name) || same_name(name, "autoexec.bin") || same_name(name, "bootmenu.conf") ||
                                          ! strncasecmp(name, "LICEN", 5))))
            continue; /* manuals, and another menu with its settings */
        else if (in_plugins || package->type == PLUGIN)
        {
            rest = in_plugins ? in_plugins : path;
            if (! strchr(rest, '/') && ends_with(rest, ".clap"))
                place = PLACE_PLUGIN, plugins++;
            else if (in_folder_of_plugin(rest))
            {
                Path plugin; /* the data folder of a plug-in in the same ZIP */
                snprintf(plugin, sizeof plugin, "%.*s%.*s.clap", (int) (rest - path), path, (int) strcspn(rest, "/"), rest);
                for (int k = 0; k < zip->count && place == PLACE_NONE; k++)
                    if (same_name(zip->files[k].path, plugin))
                        place = PLACE_PLUGIN;
            }
        }
        PackageFile* file = place != PLACE_NONE && good_path(path) ? add_file(package, path, zip->files[i].size) : NULL;
        if (! file)
            return -1;
        file->place = place;
        file->rest = file->path + (rest - path);
    }
    return (package->type == APP || plugins) && no_path_twice(package) ? 0 : -1;
}

void package_free(Package* package)
{
    for (int i = 0; i < package->count; i++)
        free(package->files[i].path);
    for (int i = 0; i < package->earlier_count; i++)
        free(package->earlier[i].name);
    free(package->files);
    free(package->earlier);
    memset(package, 0, sizeof *package);
}
