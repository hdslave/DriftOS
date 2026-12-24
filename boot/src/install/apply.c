/* Carries out the plan that plan.c wrote. Every step is a rename or a deletion, and a step that was done is passed over,
 * so a plan that a pulled stick cut off is finished at the next start. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <stdlib.h>
#include <string.h>

int plan_waits(const char* stick)
{
    Path path;
    return join(path, stick, PLAN) == 0 && is_file(path);
}

int path_is_inside(const char* path)
{
    if (! *path)
        return 0;
    for (const char* part = path;; part++)
    {
        const size_t n = strcspn(part, "/");
        if (! n || ! strncmp(part, "..", n > 2 ? n : 2) || (n == 1 && *part == '.') || strcspn(part, "\t\r\n") < n)
            return 0;
        part += n;
        if (! *part)
            return 1;
    }
}

static int place_for(const char* path) /* the folders on the way to it */
{
    Path folder;
    snprintf(folder, sizeof folder, "%s", path);
    *strrchr(folder, '/') = 0;
    return make_folders(folder);
}

typedef struct
{
    const char *what, *from, *to;
} Step;

static int run(const char* stick, const Step* s, Notes* notes)
{
    Path a, b;
    if (! strcmp(s->what, "say"))
    {
        snprintf(notes->news, sizeof notes->news, "%s", s->from ? s->from : "");
        return 0;
    }
    if (! strcmp(s->what, "tidy"))
        return tidy_manuals(stick), 0;
    if (! s->from || ! path_is_inside(s->from) || join(a, stick, s->from) != 0)
        return -1;
    if (! strcmp(s->what, "delete"))
    {
        drop_shadow(a);
        return remove_tree(a);
    }
    if (! s->to || ! path_is_inside(s->to) || join(b, stick, s->to) != 0)
        return -1;
    const int done = ! strcmp(s->what, "old") ? ! exists(a) || exists(b) : ! exists(a);
    if (done)
        return 0;
    if (place_for(b) != 0 || move_file(a, b) != 0)
        return -1;
    drop_shadow(a);
    return 0;
}

int plan_apply(const char* stick, Notes* notes)
{
    Path path;
    Step step = {NULL, NULL, NULL}, before = step;
    int result = 0, ended = 0;
    char *text = join(path, stick, PLAN) == 0 ? read_text(path, 8 * 1024 * 1024, NULL) : NULL, *next = text;
    if (! text)
        return -1;
    while (result == 0 && ! ended && next && *next)
    {
        char* line = next;
        next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        char* a = strchr(line, '\t');
        if (a)
            *a++ = 0;
        char* b = a ? strchr(a, '\t') : NULL;
        if (b)
            *b++ = 0;
        step = (Step) {line, a, b};
        ended = ! strcmp(line, "end");
        result = ended ? 0 : run(stick, &step, notes);
        if (result != 0 && ! strcmp(line, "new") && b && before.to && ! strcmp(before.what, "old") && ! strcmp(before.from, b))
        {
            /* the old version runs until this works: the next start tries again */
            Path from, to;
            if (join(from, stick, before.to) == 0 && join(to, stick, before.from) == 0 && ! exists(to))
                (void) move_file(from, to);
        }
        if (result != 0)
            boot_log("could not finish: %s %s %s", line, a ? a : "", b ? b : "");
        before = step;
    }
    free(text);
    if (result != 0 || ! ended)
    {
        *notes->news = 0;
        snprintf(notes->problem, sizeof notes->problem, "An update is not finished. Leave the stick in and push HOME to try again.");
        return -1;
    }
    boot_log("%s", *notes->news ? notes->news : "settings are in data now");
    result = remove_file(path);
    sync_folder(join(path, stick, STAGING) == 0 ? path : stick);
    return result;
}
