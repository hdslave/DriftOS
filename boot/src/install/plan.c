/* Decides where the checked files of a release go, and writes that down as a list of steps for apply.c:
 *
 *   say TEXT       what the user reads when it is done
 *   old A B        A, an old version, goes to B, so that its place is free
 *   new A B        A, the new version, goes to B
 *   over A B       the file A replaces the file B in one step
 *   delete A       the user's ZIP or folder, once everything is in its place
 *   tidy           the manuals and empty folders of earlier releases go (tidy.c)
 *   end SUM        the SHA-256 of all lines before it
 *
 * with tabs between and every path from the stick's top. Each step can tell from the stick whether it was done, so a
 * plan that was cut off anywhere is simply run again.
 *
 * DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

typedef struct
{
    const char* stick;
    char* text;
    size_t size;
    int failed;
} Plan;

static void step(Plan* plan, const char* what, const char* a, const char* b)
{
    if (strcmp(what, "say") && ((a && ! path_is_inside(a)) || (b && ! path_is_inside(b))))
        plan->failed = 1; /* apply.c would refuse it at every start */
    char line[2 * PATH_LEN + 16];
    const int n = snprintf(line, sizeof line, "%s%s%s%s%s\n", what, a ? "\t" : "", a ? a : "", b ? "\t" : "", b ? b : "");
    char* more = plan->failed ? NULL : realloc(plan->text, plan->size + (size_t) n + 1);
    if (! more)
    {
        plan->failed = 1;
        return;
    }
    memcpy(more + plan->size, line, (size_t) n + 1);
    plan->text = more, plan->size += (size_t) n;
}

static void path_of(Plan* plan, char* to, const char* folder, const char* name)
{
    if (join(to, folder, name) != 0)
        plan->failed = 1;
}

static void on_stick(Plan* plan, char* to, const char* path)
{
    path_of(plan, to, plan->stick, path);
}

/* From here on it counts: the last line has the sum of all before it, so a plan that is not all on the drive is none. */
static int plan_write(Plan* plan)
{
    Path folder, path;
    Out out;
    char sum[HASH_TEXT];
    on_stick(plan, folder, STAGING), on_stick(plan, path, PLAN);
    text_hash(sum, plan->text ? plan->text : "", plan->size);
    step(plan, "end", sum, NULL);
    int result = plan->failed || make_folders(folder) != 0 || remove_file(path) != 0 ? -1 : 0;
    sync(); /* everything that the plan speaks of comes first */
    if (result == 0 && (result = out_open(&out, path)) == 0)
    {
        result = out_write(&out, plan->text, plan->size);
        result |= out_close(&out);
        if (result != 0)
            (void) remove_file(path);
    }
    free(plan->text);
    return result;
}

/* ---- a program's folder ---- */
/* What the old folder has and neither the old release nor the new one brought is the user's, like EMBER16's own Plugins
 * folder: it goes from `aside` into the new folder. Without a list of the old release that is all the new one lacks. */
static void keep_users_files(Plan* plan, const char* old, const char* new, const char* aside, const char* place, const Names* shipped,
                             const char* inner)
{
    Path here, path, a, b;
    Names names = {NULL, 0};
    path_of(plan, path, old, inner), on_stick(plan, here, path);
    names_of(&names, here);
    for (int i = 0; i < names.count; i++)
    {
        Path file;
        int came = 0; /* with the old release */
        path_of(plan, file, inner, names.items[i]);
        path_of(plan, a, here, names.items[i]);
        path_of(plan, path, new, file), on_stick(plan, b, path);
        if (plan->failed)
            break;
        const size_t n = strlen(file);
        for (int k = 0; k < shipped->count && ! came; k++)
            came = ! strncasecmp(shipped->items[k], file, n) && (! shipped->items[k][n] || shipped->items[k][n] == '/');
        if (is_folder(a) && (came || is_folder(b)))
            keep_users_files(plan, old, new, aside, place, shipped, file);
        else if (! came && ! exists(b) && strcmp(file, "package.txt"))
        {
            path_of(plan, a, aside, file), path_of(plan, b, place, file);
            step(plan, "new", a, b);
        }
    }
    names_free(&names);
}

static void shipped_files(const char* folder, Names* names)
{
    Path path;
    Package package;
    char* text = join(path, folder, "package.txt") == 0 ? read_text(path, 4 * 1024 * 1024, NULL) : NULL;
    if (! text)
        return;
    if (package_parse(&package, text) == 0)
        for (int i = 0; i < package.count; i++)
            if (package.files[i].place == PLACE_APP)
                (void) names_add(names, package.files[i].rest);
    package_free(&package);
    free(text);
}

static void replace_folder(Plan* plan, const char* new, const char* place, const char* aside, int has_list)
{
    Path there, path;
    Names shipped = {NULL, 0};
    on_stick(plan, there, place), on_stick(plan, path, new);
    if (same_content(path, there)) /* apply.c tells an old version from a new one by what is in it */
    {
        step(plan, "delete", new, NULL);
        return;
    }
    const int replaces = exists(there);
    if (replaces)
        step(plan, "old", place, aside);
    step(plan, "new", new, place);
    if (replaces && is_folder(there))
    {
        if (has_list)
            shipped_files(there, &shipped);
        keep_users_files(plan, place, new, aside, place, &shipped, "");
    }
    names_free(&shipped);
}

static void plan_program(Plan* plan, const Checked* c)
{
    Path new, place, path, inner;
    const PackageFile* first = c->package->files;
    while (first->place != PLACE_APP)
        first++;
    snprintf(inner, sizeof inner, "%.*s", (int) (first->rest - first->path - 1), first->path); /* app, or apps/<id> */
    path_of(plan, new, c->root, inner), path_of(plan, place, "apps", c->package->id);
    replace_folder(plan, new, place, REPLACED "/app", 1);

    /* DriftOS up to 0.0.7: one file at the top of the stick. The same program has the same app id in its note. */
    Program now, before;
    Path exe;
    memset(&now, 0, sizeof now), memset(&before, 0, sizeof before);
    path_of(plan, inner, new, c->package->id), on_stick(plan, exe, inner), on_stick(plan, path, c->package->id);
    if (is_file(path) && program_note(path, &before) == 0 && *before.app_id && program_note(exe, &now) == 0 &&
        ! strcmp(now.app_id, before.app_id))
        step(plan, "old", c->package->id, REPLACED "/program");
}

/* ---- plug-ins ---- */
typedef struct
{
    Names files; /* every .clap in Plugins, from there */
} Installed;

static int add_installed(void* to, const char* path, long long size)
{
    (void) size;
    if (ends_with(path, ".clap"))
        (void) names_add(&((Installed*) to)->files, path);
    return 0;
}

/* Which plug-ins earlier releases brought: the launcher's record, and before that DriftOS's own list. */
static void read_record(Plan* plan, Names* had)
{
    static const char* const lists[] = {RECORD, "driftos-data/driftos-docs/PLUGINS.txt"};
    for (int i = 0; i < 2; i++)
    {
        Path path;
        on_stick(plan, path, lists[i]);
        char* text = read_text(path, 1024 * 1024, NULL);
        for (char* line = text ? strtok(text, "\r\n") : NULL; line; line = strtok(NULL, "\r\n"))
        {
            char* end = strstr(line, ".clap");
            if (! end || strncmp(line, "Plugins/", 8))
                continue;
            end[5] = 0;
            if (! names_have(had, line + 8))
                (void) names_add(had, line + 8);
        }
        free(text);
    }
}

static void write_record(Plan* plan, const Names* had)
{
    Path folder, path;
    Out out;
    on_stick(plan, folder, STAGING), on_stick(plan, path, STAGING "/plugins.txt");
    if (plan->failed || make_folders(folder) != 0 || remove_file(path) != 0 || out_open(&out, path) != 0)
    {
        plan->failed = 1;
        return;
    }
    for (int i = 0; i < had->count; i++)
    {
        char line[300];
        const int n = snprintf(line, sizeof line, "Plugins/%s\n", had->items[i]);
        if (out_write(&out, line, (size_t) n) != 0)
            plan->failed = 1;
    }
    if (out_close(&out) != 0)
        plan->failed = 1;
    Path there;
    Hash now, before;
    on_stick(plan, there, RECORD);
    if (hash_file(path, now, NULL) != 0 || hash_file(there, before, NULL) != 0 || memcmp(now, before, sizeof now))
        step(plan, "over", STAGING "/plugins.txt", RECORD);
}

/* A program's plug-in replaces the copy that an earlier release brought, wherever in Plugins the user keeps it. Any other
 * version is the user's own and stays. One that the user removed stays away. A plug-in's own release replaces every copy. */
static void plan_plugin(Plan* plan, const Checked* c, int index, const Installed* installed, Names* had)
{
    const Package* package = c->package;
    const PackageFile* file = &package->files[index];
    Path new, target, path, aside;
    char folder[PATH_LEN] = "Plugins";
    int current = 0, users = 0, replaced = 0, known = names_have(had, file->rest);
    path_of(plan, new, c->root, file->path);
    for (int pass = 0; pass < 2; pass++) /* what is there first, then the steps */
        for (int i = 0; i < installed->files.count; i++)
        {
            const char *there = installed->files.items[i], *name = base_name(there);
            int is_ours = same_name(name, file->rest), library = 0, came = 0;
            Hash hash;
            for (int k = 0; k < package->earlier_count; k++)
                is_ours |= package->earlier[k].file == index && same_name(name, package->earlier[k].name);
            path_of(plan, target, "Plugins", there), on_stick(plan, path, target);
            if (! is_ours || plan->failed || same_name(target, new)) /* at its place already, on a stick set up by hand */
                continue;
            const int whole = program_is_arm(path, NULL, NULL, &library);
            if (hash_file(path, hash, NULL) != 0)
            {
                plan->failed = 1;
                return;
            }
            if (! memcmp(hash, file->hash, sizeof hash))
            {
                current = 1;
                continue;
            }
            for (int k = 0; k < package->earlier_count && ! came; k++)
                came = package->earlier[k].file == index && ! memcmp(package->earlier[k].hash, hash, sizeof hash);
            if (package->type == APP && whole >= 0 && ! came)
            {
                users = 1;
                continue;
            }
            if (pass == 0)
            {
                if (! replaced++)
                    snprintf(folder, sizeof folder, "%.*s", (int) (base_name(target) - target - 1), target);
                continue;
            }
            path_of(plan, aside, REPLACED "/plugins", there);
            step(plan, "old", target, aside);
        }
    for (int k = 0; k < package->earlier_count; k++)
        known |= package->earlier[k].file == index && names_have(had, package->earlier[k].name);
    path_of(plan, target, folder, file->rest);
    const int removed = package->type == APP && known && ! replaced;
    if (! current && ! users && ! removed && ! same_name(target, new))
        step(plan, "new", new, target);
    if (package->type == APP && ! names_have(had, file->rest))
        (void) names_add(had, file->rest);

    /* The folder that a plug-in's own release brings for its data */
    const size_t stem = strlen(file->rest) - 5;
    for (int i = 0; package->type == PLUGIN && i < package->count; i++)
    {
        const PackageFile* data = &package->files[i];
        if (data->place != PLACE_PLUGIN || strncasecmp(data->rest, file->rest, stem) || data->rest[stem] != '/')
            continue;
        Path inner;
        snprintf(inner, sizeof inner, "%.*s", (int) (data->rest - data->path + (long) stem), data->path);
        path_of(plan, new, c->root, inner);
        path_of(plan, target, folder, base_name(inner)), path_of(plan, aside, REPLACED "/plugins", target);
        if (! same_name(target, new))
            replace_folder(plan, new, target, aside, 0);
        break;
    }
}

static void plan_plugins(Plan* plan, const Checked* c)
{
    Path folder;
    char name[32];
    Installed installed = {{NULL, 0}};
    Names had = {NULL, 0};
    int any = 0;
    on_stick(plan, folder, "Plugins");
    (void) walk(folder, 4, add_installed, &installed);
    read_record(plan, &had);
    for (int i = 0; i < c->package->count; i++)
        if (c->package->files[i].place == PLACE_PLUGIN && ! strchr(c->package->files[i].rest, '/'))
            plan_plugin(plan, c, i, &installed, &had), any = 1;
    if (any && c->package->type == APP)
        write_record(plan, &had);
    /* A new stick has the ZIP's own `plugins` folder. FAT32 changes only the case of a name by way of another one. */
    if (! *c->root && real_name(name, sizeof name, plan->stick, "Plugins") == 0 && strcmp(name, "Plugins"))
        step(plan, "new", name, STAGING "/Plugins"), step(plan, "new", STAGING "/Plugins", "Plugins");
    names_free(&installed.files);
    names_free(&had);
}

/* ---- the start menu ---- */
static void plan_menu(Plan* plan, const Checked* c)
{
    const Package* package = c->package;
    for (int i = 0; i < package->count; i++)
    {
        Path from, there, kept, path;
        Hash hash;
        if (package->files[i].place != PLACE_MENU || ! *c->root)
            continue;
        if (strcmp(package->launcher, LAUNCHER) || package->launcher_version < LAUNCHER_VERSION)
        {
            boot_log("the start menu in %s is another one or older, and stays out", c->label);
            continue;
        }
        path_of(plan, from, c->root, package->files[i].path);
        on_stick(plan, there, "autoexec.bin"), on_stick(plan, kept, REPLACED "/autoexec.bin"), on_stick(plan, path, REPLACED);
        if (plan->failed || hash_file(there, hash, NULL) != 0 || ! memcmp(hash, package->files[i].hash, sizeof hash))
            continue;
        if (make_folders(path) != 0 || copy_file(there, kept) != 0)
            boot_log("no copy of the old start menu, so it stays");
        else
            step(plan, "over", from, "autoexec.bin");
    }
}

/* ---- settings from before the stick had one folder for them ---- */
static int used(void* to, const char* path, long long size)
{
    (void) size; /* these two came with DriftOS, which knows its own copies and passes over them */
    return *(int*) to = strcasecmp(path, "MIDI/presets.tsv") != 0 && strcasecmp(path, "Chords/MIDI.tsv") != 0;
}

static int in_use(Plan* plan, const char* folder)
{
    Path path;
    int result = 0;
    on_stick(plan, path, folder);
    (void) walk(path, 8, used, &result);
    return result;
}

static int plan_settings(Plan* plan)
{
    static const char* const now[] = {"data/driftos", "data/hdslaveos-sp16"}; /* DriftOS's first name */
    static const char* const before[] = {"driftos-data/driftos", "hdslaveos-sp16-data/hdslaveos-sp16"};
    Path path;
    if (in_use(plan, now[0]) || in_use(plan, now[1]))
        return 0;
    const int i = ! in_use(plan, before[0]) && in_use(plan, before[1]);
    on_stick(plan, path, before[i]);
    if (! is_folder(path))
        return 0;
    on_stick(plan, path, now[i]);
    if (exists(path))
        step(plan, "old", now[i], REPLACED "/settings");
    step(plan, "new", before[i], now[i]);
    return 1;
}

int plan_older_settings(const char* stick)
{
    Plan plan = {stick, NULL, 0, 0};
    if (! plan_settings(&plan))
        return 0;
    step(&plan, "tidy", NULL, NULL);
    return plan_write(&plan) == 0;
}

/* ---- the whole ---- */
int plan_package(const Checked* c)
{
    Plan plan = {c->stick, NULL, 0, 0};
    char said[140];
    snprintf(said, sizeof said, "%s is installed", c->label);
    step(&plan, "say", said, NULL);
    if (c->package->type == APP)
        plan_program(&plan, c);
    plan_plugins(&plan, c);
    plan_menu(&plan, c);
    if (c->package->type == APP && ! strcmp(c->package->id, "driftos"))
        (void) plan_settings(&plan);
    step(&plan, "tidy", NULL, NULL);
    if (*c->source)
        step(&plan, "delete", c->source, NULL);
    else /* what else the ZIP has at the top of a new stick. autoexec.bin stays there. */
    {
        for (int i = 0; i < c->package->count; i++)
            if (c->package->files[i].place == PLACE_TEXT)
                step(&plan, "delete", c->package->files[i].path, NULL);
        step(&plan, "delete", "package.txt", NULL);
    }
    return plan_write(&plan);
}

int plan_samples(const Checked* c, const char* folder, const char* name)
{
    Plan plan = {c->stick, NULL, 0, 0};
    Path samples, there, place;
    char said[140];
    snprintf(place, sizeof place, "%s", "PIONEER DJ SAMPLER/Samples");
    on_stick(&plan, samples, place);
    if (plan.failed || free_name(there, samples, name) != 0)
        return -1;
    snprintf(said, sizeof said, "%.90s is in Samples now", base_name(there));
    step(&plan, "say", said, NULL);
    path_of(&plan, there, place, strcpy(samples, base_name(there)));
    step(&plan, "new", folder, there);
    if (strcmp(c->source, folder))
        step(&plan, "delete", c->source, NULL);
    return plan_write(&plan);
}
