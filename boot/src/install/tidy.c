/* Takes the manuals of earlier releases off the stick: they are a download of their own now. Only a file with the very
 * content of a released one goes (manuals.h), and only from the two folders that DriftOS's releases used. Anything else
 * there is the user's, and so is what a plug-in has in Plugins/<Name>/docs. DriftOS, AGPL-3.0-only. */
#include "install.h"
#include "manuals.h"

#include <string.h>

#define DRIFTOS_DOCS "driftos-data/driftos-docs"

static int is_manual(const char* path)
{
    Hash hash;
    uint64_t start = 0;
    size_t low = 0, high = sizeof manuals / sizeof *manuals;
    if (hash_file(path, hash, NULL) != 0)
        return 0;
    for (int i = 0; i < 8; i++)
        start = start << 8 | hash[i];
    while (low < high)
    {
        const size_t middle = (low + high) / 2;
        if (manuals[middle] == start)
            return 1;
        if (manuals[middle] < start)
            low = middle + 1;
        else
            high = middle;
    }
    return 0;
}

typedef struct
{
    const char *folder, *keep; /* keep: a file that has to stay for now */
    int count;
} Manuals;

static int remove_manual(void* to, const char* file, long long size)
{
    Manuals* m = to;
    Path path;
    (void) size;
    if (same_name(file, m->keep) || join(path, m->folder, file) != 0 || ! is_manual(path))
        return 0;
    drop_shadow(path);
    m->count += remove_file(path) == 0;
    return 0;
}

static void tidy_folder(const char* folder, const char* keep)
{
    Manuals m = {folder, keep, 0};
    (void) walk(folder, DEEPEST, remove_manual, &m);
    if (m.count)
        boot_log("%d files of earlier manuals removed from %s", m.count, folder);
    remove_empty_folders(folder);
}

void tidy_manuals(const char* stick)
{
    static const char* const older[] = {"driftos-data", "hdslaveos-sp16-data"};
    Path folder, inner, path;
    /* Licences are among them. They go once the program has them all in one file. */
    if (join(path, stick, "apps/driftos/LICENSES.txt") == 0 && is_file(path))
    {
        Names names = {NULL, 0};
        if (join(folder, stick, "PluginDocs") == 0 && is_folder(folder))
        {
            names_of(&names, folder);
            for (int i = 0; i < names.count; i++)
                if (ends_with(names.items[i], "-docs") && join(inner, folder, names.items[i]) == 0 && is_folder(inner))
                    tidy_folder(inner, "");
            names_free(&names);
            (void) remove_empty(folder);
        }
        /* PLUGINS.txt says which plug-ins came with a release. It goes once the launcher has that in a list of its own. */
        const int has_record = join(path, stick, RECORD) == 0 && is_file(path);
        if (join(folder, stick, DRIFTOS_DOCS) == 0 && is_folder(folder))
            tidy_folder(folder, has_record ? "" : "PLUGINS.txt");
    }
    for (int i = 0; i < 2; i++)
        if (join(folder, stick, older[i]) == 0 && is_folder(folder))
            (void) remove_empty(folder);
}
