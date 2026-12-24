/* Takes the manuals of earlier releases off the stick: they are a download of their own now. Only what a release brought
 * goes: files with a manual's usual name in the folders that releases used, and what those files mention, like their
 * pictures. Anything else in these folders is the user's and stays, and so do licences, unless apps/driftos/LICENSES.txt
 * has them. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define DRIFTOS_DOCS "driftos-data/driftos-docs"

static int is_manual(const char* name)
{
    static const char* const names[] = {"README", "INSTALL",   "MANUAL",     "THIRD_PARTY", "CHANGELOG",
                                        "BOOTMENU", "MIDI-GUIDE", "PLUGINS", "LICENSING"};
    static const char* const ends[] = {".md", ".txt", ".pdf", ".html"};
    char whole[32];
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        for (size_t k = 0; k < sizeof ends / sizeof *ends; k++)
        {
            snprintf(whole, sizeof whole, "%s%s", names[i], ends[k]);
            if (same_name(name, whole))
                return 1;
        }
    return 0;
}

static int is_licence(const char* path)
{
    static const char* const starts[] = {"license", "licence", "copying", "notice", "ofl"};
    for (const char* part = path; part; part = strchr(part, '/') ? strchr(part, '/') + 1 : NULL)
        for (size_t i = 0; i < sizeof starts / sizeof *starts; i++)
            if (! strncasecmp(part, starts[i], strlen(starts[i])))
                return 1;
    return 0;
}

static int add_path(void* to, const char* path, long long size)
{
    (void) size;
    return names_add(to, path);
}

static void remove_empty_folders(const char* folder)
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

/* `covered`: its licences are in apps/driftos/LICENSES.txt too. `list`: a file that has to stay for now. */
static void tidy_folder(const char* folder, int covered, const char* list)
{
    Names files = {NULL, 0};
    char* said = calloc(1, 1); /* all the text of the manuals found so far */
    size_t length = 0;
    int found = 0, before;
    (void) walk(folder, 6, add_path, &files);
    /* Those found move to the front of the list, in the order they were found. */
    do
    {
        before = found;
        for (int i = found; said && i < files.count; i++)
        {
            Path path;
            size_t size;
            char *file = files.items[i], *text, *more;
            const char* name = base_name(file);
            if (is_licence(file) && ! is_manual(name) ? ! covered : ! is_manual(name) && ! strstr(said, name))
                continue;
            files.items[i] = files.items[found], files.items[found++] = file;
            if ((! ends_with(name, ".md") && ! ends_with(name, ".txt")) || join(path, folder, file) != 0 ||
                ! (text = read_text(path, 2 * 1024 * 1024, &size)))
                continue;
            if ((more = realloc(said, length + size + 1)) != NULL)
                said = more, memcpy(said + length, text, size + 1), length += size;
            free(text);
        }
    } while (found > before);
    free(said);
    /* The last found goes first, so what is left after an interruption is recognized again. */
    for (int i = found - 1; i >= 0; i--)
    {
        Path path;
        if (same_name(files.items[i], list) || join(path, folder, files.items[i]) != 0)
            continue;
        drop_shadow(path);
        (void) remove_file(path);
    }
    if (found)
        boot_log("%d files of earlier manuals removed from %s", found, folder);
    names_free(&files);
    remove_empty_folders(folder);
}

void tidy_manuals(const char* stick)
{
    Path folder, inner, path;
    Names names = {NULL, 0};
    const int has_licences = join(path, stick, "apps/driftos/LICENSES.txt") == 0 && is_file(path);
    char* list = join(path, stick, DRIFTOS_DOCS "/PLUGINS.txt") == 0 ? read_text(path, 1024 * 1024, NULL) : NULL;
    if (join(folder, stick, "PluginDocs") == 0 && is_folder(folder))
    {
        names_of(&names, folder);
        for (int i = 0; i < names.count; i++)
        {
            char named[300];
            snprintf(named, sizeof named, "PluginDocs/%s/", names.items[i]);
            if (ends_with(names.items[i], "-docs") && join(inner, folder, names.items[i]) == 0 && is_folder(inner))
                tidy_folder(inner, has_licences && list && strstr(list, named) != NULL, "");
        }
        names_free(&names);
        (void) remove_empty(folder);
    }
    free(list);
    if (join(folder, stick, "Plugins") == 0) /* Plugins/<Name>/docs */
    {
        names_of(&names, folder);
        for (int i = 0; i < names.count; i++)
            if (join(path, names.items[i], "docs") == 0 && join(inner, folder, path) == 0 && is_folder(inner))
                tidy_folder(inner, 0, "");
        names_free(&names);
    }
    /* PLUGINS.txt says which plug-ins came with a release. It goes once the launcher has that in a list of its own. */
    const int has_record = join(path, stick, RECORD) == 0 && is_file(path);
    if (join(folder, stick, DRIFTOS_DOCS) == 0 && is_folder(folder))
        tidy_folder(folder, has_licences, has_record ? "" : "PLUGINS.txt");
    static const char* const older[] = {"driftos-data", "hdslaveos-sp16-data"};
    for (int i = 0; i < 2; i++)
        if (join(folder, stick, older[i]) == 0 && is_folder(folder))
            (void) remove_empty(folder);
}
