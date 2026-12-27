/* Decides where the checked files of a release go, and writes that down as a list of steps for apply.c:
 *
 *   say TEXT               what the user reads when it is done
 *   old A B                A, an old version, goes to B, so that its place is free
 *   new A B [FILE]         A, the new version, goes to B. FILE is in it, so B with it is the new version
 *   over A B               the file A replaces the file B in one step
 *   keep A B               what the user added to A, the old version of a folder, goes to B, the new one
 *   delete A BYTES SUM     A was installed and goes, if it is still that very file
 *   empty A                the folder A goes, and those in it, as far as nothing is in them
 *   tidy                   the manuals of earlier releases go (tidy.c)
 *   end SUM                the SHA-256 of all lines before it
 *
 * with tabs between and every path from the stick's top. The last line has a character for each step: `-`, or `x` once it
 * is done. An old version goes to the same path below data/bootmenu/replaced.
 *
 * DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct
{
    const char* stick;
    char* text;
    size_t size;
    int failed;
} Plan;

static char error[300];

const char* plan_error(void)
{
    return error;
}

static void fail(Plan* plan, const char* fmt, const char* what)
{
    if (! plan->failed)
        snprintf(error, sizeof error, fmt, what);
    plan->failed = 1;
}

static void add(Plan* plan, const char* text)
{
    const size_t n = strlen(text);
    char* more = plan->failed ? NULL : realloc(plan->text, plan->size + n + 1);
    if (! more)
    {
        fail(plan, "is too large for this menu.", "");
        return;
    }
    memcpy(more + plan->size, text, n + 1);
    plan->text = more, plan->size += n;
}

static void step(Plan* plan, const char* what, const char* a, const char* b)
{
    char line[2 * PATH_LEN + 16];
    if (strcmp(what, "say") && ((a && ! path_is_inside(a)) || (b && ! path_is_inside(b))))
        fail(plan, "has a path that this menu cannot use: %.100s", a); /* apply.c would refuse it at every start */
    snprintf(line, sizeof line, "%s%s%s%s%s\n", what, a ? "\t" : "", a ? a : "", b ? "\t" : "", b ? b : "");
    add(plan, line);
}

static void step_new_folder(Plan* plan, const char* new, const char* place, const char* file)
{
    if (! path_is_inside(new) || ! path_is_inside(place) || ! path_is_inside(file))
        fail(plan, "has a path that this menu cannot use: %.100s", place);
    add(plan, "new\t"), add(plan, new), add(plan, "\t"), add(plan, place), add(plan, "\t"), add(plan, file), add(plan, "\n");
}

static void step_delete(Plan* plan, const char* path, long long bytes, const Hash hash)
{
    char rest[HASH_TEXT + 32], sum[HASH_TEXT];
    hash_text(sum, hash);
    snprintf(rest, sizeof rest, "\t%lld\t%s\n", bytes, sum);
    if (! path_is_inside(path))
        fail(plan, "has a path that this menu cannot use: %.100s", path);
    add(plan, "delete\t"), add(plan, path), add(plan, rest);
}

static void path_of(Plan* plan, char* to, const char* folder, const char* name)
{
    if (join(to, folder, name) != 0)
        fail(plan, "has a path that is too long: %.100s", name);
}

static void on_stick(Plan* plan, char* to, const char* path)
{
    path_of(plan, to, plan->stick, path);
}

/* From here on it counts: the last line has the sum of all before it, so a plan that is not all on the drive is none. */
static int plan_write(Plan* plan)
{
    char sum[HASH_TEXT];
    size_t steps = 0;
    for (size_t i = 0; i < plan->size; i++)
        steps += plan->text[i] == '\n';
    text_hash(sum, plan->text ? plan->text : "", plan->size);
    add(plan, "end\t"), add(plan, sum), add(plan, "\n");
    char* marks = malloc(steps + 2);
    if (marks)
    {
        memset(marks, '-', steps), strcpy(marks + steps, "\n");
        add(plan, marks);
    }
    int result = -1;
    if (marks && ! plan->failed)
    {
        sync_stick(); /* everything that the plan speaks of comes first */
        result = plan_save(plan->stick, PLAN_COPY, plan->text) != 0 || plan_save(plan->stick, PLAN, plan->text) != 0;
    }
    if (result != 0) /* one copy would be a plan */
    {
        Path one, two;
        on_stick(plan, one, PLAN), on_stick(plan, two, PLAN_COPY);
        (void) (remove_file(one) | remove_file(two));
        fail(plan, "could not be written to the stick.", "");
    }
    free(marks);
    free(plan->text);
    return result != 0 ? -1 : 0;
}

/* Where an old version goes. A start that installs several things may have put one there already. */
static void aside(Plan* plan, char* to, const char* place)
{
    Path there, folder;
    path_of(plan, to, REPLACED, place), on_stick(plan, there, to);
    if (plan->failed || ! exists(there))
        return;
    snprintf(folder, sizeof folder, "%.*s", (int) (base_name(there) - there - 1), there);
    if (free_name(there, folder, base_name(to)) != 0)
        fail(plan, "cannot be installed: %.100s has no free name any more.", to);
    else
        memmove(to, there + strlen(plan->stick) + 1, strlen(there + strlen(plan->stick) + 1) + 1);
}

/* ---- folders that are replaced as a whole ---- */
static int fits_below(void* to, const char* file, long long size)
{
    Path path;
    (void) size;
    return join(path, to, file);
}

static int first_file(void* to, const char* file, long long size)
{
    (void) size;
    snprintf(to, PATH_LEN, "%s", file);
    return 1;
}

static void replace_folder(Plan* plan, const char* new, const char* place)
{
    Path there, path, old, file = "";
    on_stick(plan, there, place), on_stick(plan, path, new), aside(plan, old, place);
    if (plan->failed || same_name(new, place) || same_content(path, there))
        return;
    (void) walk(path, DEEPEST, first_file, file);
    if (is_folder(there))
    {
        on_stick(plan, path, old);
        if (walk(there, DEEPEST, fits_below, path) != 0) /* apply.c could not take the user's files along */
            fail(plan, "cannot be installed: the folders in %.100s are too deep.", place);
    }
    if (exists(there))
        step(plan, "old", place, old);
    step_new_folder(plan, new, place, file);
    if (is_folder(there))
        step(plan, "keep", old, place);
}

static void plan_programs(Plan* plan, const Checked* c)
{
    for (int i = 0; i < c->package->program_count; i++)
    {
        const PackageProgram* program = &c->package->programs[i];
        Path new, place, path, exe, old;
        path_of(plan, new, c->root, program->folder), path_of(plan, place, "apps", program->id);
        replace_folder(plan, new, place);

        /* DriftOS up to 0.0.7: one file at the top of the stick. The same program has the same app id in its note. */
        Program now, before;
        memset(&now, 0, sizeof now), memset(&before, 0, sizeof before);
        path_of(plan, path, new, program->id), on_stick(plan, exe, path), on_stick(plan, path, program->id);
        aside(plan, old, program->id);
        if (is_file(path) && program_note(path, &before) == 0 && *before.app_id && program_note(exe, &now) == 0 &&
            ! strcmp(now.app_id, before.app_id))
            step(plan, "old", program->id, old);
    }
}

static void plan_kernel(Plan* plan, const Checked* c)
{
    Path new, inner;
    for (int i = 0; i < c->package->count; i++)
    {
        const PackageFile* file = &c->package->files[i];
        if (file->place != PLACE_KERNEL)
            continue;
        snprintf(inner, sizeof inner, "%.*s", (int) (file->rest - file->path - 1), file->path);
        path_of(plan, new, c->root, inner);
        replace_folder(plan, new, "kernel"); /* the whole set in one step */
        return;
    }
}

/* ---- plug-ins ---- */
/* Every .clap in Plugins, from there: files, and the folders that a Mac's plug-ins are */
static void add_installed(Plan* plan, Names* names, const char* inner, int depth)
{
    Path folder, here;
    Names found = {NULL, 0};
    path_of(plan, folder, "Plugins", inner), on_stick(plan, here, folder);
    names_of(&found, here);
    for (int i = 0; i < found.count && ! plan->failed; i++)
    {
        Path path, file;
        if (join(path, inner, found.items[i]) != 0 || join(file, here, found.items[i]) != 0)
            continue;
        if (ends_with(path, ".clap"))
            (void) names_add(names, path);
        else if (depth > 0 && is_folder(file))
            add_installed(plan, names, path, depth - 1);
    }
    names_free(&found);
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
        fail(plan, "could not be written to the stick.", "");
        return;
    }
    for (int i = 0; i < had->count; i++)
    {
        char line[300];
        const int n = snprintf(line, sizeof line, "Plugins/%s\n", had->items[i]);
        if (out_write(&out, line, (size_t) n) != 0)
            fail(plan, "could not be written to the stick.", "");
    }
    if (out_close(&out) != 0)
        fail(plan, "could not be written to the stick.", "");
    Path there;
    Hash now, before;
    on_stick(plan, there, RECORD);
    if (hash_file(path, now, NULL) != 0 || hash_file(there, before, NULL) != 0 || memcmp(now, before, sizeof now))
        step(plan, "over", STAGING "/plugins.txt", RECORD);
}

/* What a cut off copy leaves: nothing, or the beginning of the new file, perhaps with zeros behind it */
static int is_begun_copy(const char* path, const char* whole)
{
    FILE *a = fopen(path, "rb"), *b = fopen(whole, "rb");
    int c, same = 1, result = a && b;
    while (result && (c = getc(a)) != EOF)
    {
        same = same && c == getc(b);
        result = same || c == 0;
    }
    result = result && ! ferror(a);
    if (a)
        fclose(a);
    if (b)
        fclose(b);
    return result;
}

typedef struct
{
    Names installed; /* every .clap in Plugins, from there */
    Names had;       /* those that earlier releases brought */
    Names stems, folders; /* for each plug-in of the package: its name without .clap, and the folder it goes to */
} Plugins;

/* A program's plug-in replaces the copy that an earlier release brought, wherever in Plugins the user keeps it. Any other
 * version is the user's own and stays. One that the user removed stays away. A plug-in's own release replaces every copy. */
static void plan_plugin(Plan* plan, const Checked* c, int index, Plugins* plugins)
{
    const Package* package = c->package;
    const PackageFile* file = &package->files[index];
    const char* own = base_name(file->rest);
    const int bundled = package->type == APP;
    const size_t inside = plugin_folder(file); /* Plugins/X/Y.clap */
    Path new, new_path, target, path, old, folder;
    int current = 0, users = 0, replaced = 0, known = names_have(&plugins->had, file->rest);
    path_of(plan, new, c->root, file->path), on_stick(plan, new_path, new);
    path_of(plan, folder, "Plugins", "");
    if (inside && bundled)
        snprintf(folder, sizeof folder, "Plugins/%.*s", (int) inside, file->rest);
    for (int pass = 0; pass < 2; pass++) /* what is there first, then the steps */
        for (int i = 0; i < plugins->installed.count && ! plan->failed; i++)
        {
            const char *there = plugins->installed.items[i], *name = base_name(there);
            int is_ours = same_name(name, own), library = 0, came = 0;
            Hash hash;
            for (int k = 0; k < package->earlier_count; k++)
                is_ours |= package->earlier[k].file == index && same_name(name, package->earlier[k].name);
            path_of(plan, target, "Plugins", there), on_stick(plan, path, target);
            if (! is_ours || same_name(target, new)) /* at its place already, on a stick set up by hand */
                continue;
            if (inside && ! bundled && ! strncasecmp(there, file->rest, inside + 1)) /* replaced with its folder */
                continue;
            if (! is_folder(path))
            {
                const int whole = program_is_arm(path, NULL, NULL, &library);
                if (hash_file(path, hash, NULL) != 0)
                {
                    fail(plan, "cannot be installed: %.100s cannot be read. Repair the stick on a computer.", target);
                    return;
                }
                if (! memcmp(hash, file->hash, sizeof hash))
                {
                    if (! current++ && ! replaced)
                        snprintf(folder, sizeof folder, "%.*s", (int) (base_name(target) - target - 1), target);
                    continue;
                }
                for (int k = 0; k < package->earlier_count && ! came; k++)
                    came = package->earlier[k].file == index && ! memcmp(package->earlier[k].hash, hash, sizeof hash);
                came = came || whole < 0 || is_begun_copy(path, new_path);
            }
            if (bundled && ! came)
            {
                if (! users++)
                    boot_log("%s is the user's own and stays", target);
                continue;
            }
            if (pass == 0)
            {
                if (! replaced++ && ! current)
                    snprintf(folder, sizeof folder, "%.*s", (int) (base_name(target) - target - 1), target);
                continue;
            }
            aside(plan, old, target);
            step(plan, "old", target, old);
        }
    for (int k = 0; k < package->earlier_count; k++)
        known |= package->earlier[k].file == index && names_have(&plugins->had, package->earlier[k].name);
    path_of(plan, target, folder, own);
    const int removed = bundled && known && ! replaced, with_folder = inside && ! bundled;
    if (! current && ! users && ! removed && ! with_folder && ! same_name(target, new))
        step(plan, "new", new, target);
    if (bundled && ! names_have(&plugins->had, file->rest))
        (void) names_add(&plugins->had, file->rest);
    snprintf(path, sizeof path, "%.*s", (int) (with_folder ? inside : strlen(own) - 5), with_folder ? file->rest : own);
    (void) names_add(&plugins->stems, path);
    (void) names_add(&plugins->folders, with_folder ? "Plugins" : folder);
}

/* The folder that a plug-in's own release brings for its data goes beside the plug-in. */
static void plan_plugin_data(Plan* plan, const Checked* c, const Plugins* plugins)
{
    Names seen = {NULL, 0};
    for (int i = 0; i < c->package->count; i++)
    {
        const PackageFile* file = &c->package->files[i];
        const size_t n = plugin_folder(file);
        Path inner, new, target;
        int owner = 0;
        snprintf(inner, sizeof inner, "%.*s", (int) (file->rest - file->path + (long) n), file->path);
        if (! n || names_have(&seen, inner))
            continue;
        (void) names_add(&seen, inner);
        for (int k = 0; k < plugins->stems.count; k++)
            if (same_name(plugins->stems.items[k], base_name(inner)))
                owner = k;
        path_of(plan, new, c->root, inner), path_of(plan, target, plugins->folders.items[owner], base_name(inner));
        replace_folder(plan, new, target);
    }
    names_free(&seen);
}

static void plan_plugins(Plan* plan, const Checked* c)
{
    Plugins plugins = {0};
    int scanned = 0;
    for (int i = 0; i < c->package->count; i++)
    {
        if (! is_plugin(&c->package->files[i]))
            continue;
        /* An app like EMBER16 brings no plug-ins. Only walk the stick's library at the first one. */
        if (! scanned)
        {
            add_installed(plan, &plugins.installed, "", 4);
            read_record(plan, &plugins.had);
            scanned = 1;
        }
        plan_plugin(plan, c, i, &plugins);
    }
    if (plugins.stems.count && c->package->type == PLUGIN)
        plan_plugin_data(plan, c, &plugins);
    if (plugins.stems.count && c->package->type == APP)
        write_record(plan, &plugins.had);
    /* A new stick has the ZIP's own `plugins` folder. FAT32 changes only the case of a name by way of another one. */
    char name[32];
    if (! *c->root && real_name(name, sizeof name, plan->stick, "Plugins") == 0 && strcmp(name, "Plugins"))
        step(plan, "new", name, "Plugins.new"), step(plan, "new", "Plugins.new", "Plugins");
    names_free(&plugins.installed), names_free(&plugins.had);
    names_free(&plugins.stems), names_free(&plugins.folders);
}

/* ---- the start menu ---- */
static void plan_menu(Plan* plan, const Checked* c)
{
    const Package* package = c->package;
    for (int i = 0; i < package->count; i++)
    {
        Path from, there, kept, folder;
        Hash hash;
        if (package->files[i].place != PLACE_MENU || ! *c->root)
            continue;
        if (strcmp(package->launcher, LAUNCHER) || package->launcher_version < LAUNCHER_VERSION)
        {
            boot_log("the start menu in %s is another one or older, and stays out", c->label);
            continue;
        }
        path_of(plan, from, c->root, package->files[i].path);
        on_stick(plan, there, "autoexec.bin"), on_stick(plan, folder, REPLACED);
        if (plan->failed || hash_file(there, hash, NULL) != 0 || ! memcmp(hash, package->files[i].hash, sizeof hash))
            continue;
        if (make_folders(folder) != 0 || free_name(kept, folder, "autoexec.bin") != 0 || copy_file(there, kept) != 0)
            boot_log("no copy of the old start menu, so it stays");
        else
            step(plan, "over", from, "autoexec.bin");
    }
}

/* ---- settings from before the stick had one folder for them ---- */
static int used(void* to, const char* path, long long size)
{
    (void) to, (void) size; /* a log is no setting, and the two tables came with DriftOS, which passes over its own copies */
    return ! ends_with(path, ".log") && ! same_name(path, "MIDI/presets.tsv") && ! same_name(path, "Chords/MIDI.tsv");
}

static int in_use(Plan* plan, const char* folder)
{
    Path path;
    on_stick(plan, path, folder);
    return walk(path, DEEPEST, used, NULL) != 0;
}

static int plan_settings(Plan* plan)
{
    static const char* const now[] = {"data/driftos", "data/hdslaveos-sp16"}; /* DriftOS's first name */
    static const char* const before[] = {"driftos-data/driftos", "hdslaveos-sp16-data/hdslaveos-sp16"};
    Path path, old;
    if (in_use(plan, now[0]) || in_use(plan, now[1]))
        return 0;
    const int i = ! in_use(plan, before[0]) && in_use(plan, before[1]);
    on_stick(plan, path, before[i]);
    if (! is_folder(path))
        return 0;
    on_stick(plan, path, now[i]), aside(plan, old, now[i]);
    if (exists(path))
        step(plan, "old", now[i], old);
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
/* Files that the user unpacked: those that are not in their place now go, each only while it is what the release had. */
static void delete_unpacked(Plan* plan, const Checked* c)
{
    static const char* const places[] = {[PLACE_PLUGIN] = "Plugins", [PLACE_KERNEL] = "kernel", [PLACE_MENU] = "", [PLACE_TEXT] = NULL};
    const Package* package = c->package;
    Names folders = {NULL, 0};
    Path path, place;
    for (int i = 0; i < package->count; i++)
    {
        const PackageFile* file = &package->files[i];
        path_of(plan, path, c->root, file->path);
        if (file->place == PLACE_APP)
            snprintf(place, sizeof place, "apps/%s/%s", package->programs[file->program].id, file->rest);
        else
            path_of(plan, place, places[file->place] ? places[file->place] : "", file->rest);
        if (same_name(path, place) && file->place != PLACE_TEXT)
            continue;
        step_delete(plan, path, file->size, file->hash);
        if (! *c->root && strchr(path, '/'))
        {
            path[strcspn(path, "/")] = 0;
            if (! names_have(&folders, path))
                (void) names_add(&folders, path);
        }
    }
    for (int i = -1; package->listed && i < package->program_count; i++) /* the list, and its copies for the programs */
    {
        Path inner, there;
        Hash hash;
        struct stat st;
        path_of(plan, inner, i < 0 ? "" : package->programs[i].folder, "package.txt"), path_of(plan, path, c->root, inner);
        on_stick(plan, there, path);
        if (i >= 0)
        {
            path_of(plan, place, "apps", package->programs[i].id), path_of(plan, inner, place, "package.txt");
            if (same_name(path, inner))
                continue;
        }
        if (stat(there, &st) == 0 && hash_file(there, hash, NULL) == 0)
            step_delete(plan, path, (long long) st.st_size, hash);
    }
    for (int i = 0; i < folders.count; i++)
        step(plan, "empty", folders.items[i], NULL);
    if (*c->source)
        step(plan, "empty", c->source, NULL);
    names_free(&folders);
}

int plan_package(const Checked* c)
{
    Plan plan = {c->stick, NULL, 0, 0};
    char said[140];
    snprintf(said, sizeof said, "%s is installed", c->label);
    step(&plan, "say", said, NULL);
    plan_kernel(&plan, c);
    plan_programs(&plan, c);
    plan_plugins(&plan, c);
    plan_menu(&plan, c);
    for (int i = 0; i < c->package->program_count; i++)
        if (! strcmp(c->package->programs[i].id, "driftos"))
            (void) plan_settings(&plan);
    step(&plan, "tidy", NULL, NULL);
    if (c->zip)
        step_delete(&plan, c->source, c->zip->bytes, c->zip->table);
    else
        delete_unpacked(&plan, c);
    return plan_write(&plan);
}

int plan_samples(const Checked* c, const char* folder, const char* name)
{
    Plan plan = {c->stick, NULL, 0, 0};
    Path samples, there, place;
    char said[140], shown[91];
    snprintf(place, sizeof place, "%s", "PIONEER DJ SAMPLER/Samples");
    on_stick(&plan, samples, place);
    if (! *name || strchr(name, '/') || plan.failed || free_name(there, samples, name) != 0)
        return fail(&plan, "could not be added.", ""), -1;
    copy_name(shown, sizeof shown, base_name(there));
    snprintf(said, sizeof said, "%s is in Samples now", shown);
    step(&plan, "say", said, NULL);
    path_of(&plan, there, place, strcpy(samples, base_name(there)));
    step(&plan, "new", folder, there);
    if (c->zip)
        step_delete(&plan, c->source, c->zip->bytes, c->zip->table);
    else if (strcmp(c->source, folder))
        delete_unpacked(&plan, c);
    return plan_write(&plan);
}
