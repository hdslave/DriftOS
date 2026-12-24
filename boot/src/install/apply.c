/* Carries out the plan that plan.c wrote. Every step is a rename or a deletion, and a step that was done is passed over,
 * so a plan that a pulled stick cut off is finished at the next start. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <stdlib.h>
#include <string.h>

static char* plan_text(const char* stick)
{
    Path path;
    return join(path, stick, PLAN) == 0 ? read_text(path, 8 * 1024 * 1024, NULL) : NULL;
}

/* Nothing moves before the whole plan is on the drive, so one that is cut off never began and does not count. */
int plan_waits(const char* stick)
{
    Path path;
    char* text = plan_text(stick);
    if (! text)
        return join(path, stick, PLAN) == 0 && is_file(path);
    char* end = strstr(text, "\nend\t");
    char sum[HASH_TEXT] = "";
    if (end)
        text_hash(sum, text, (size_t) (++end - text));
    const int whole = end && ! strncmp(end + 4, sum, HASH_TEXT - 1) && ! strcmp(end + 4 + HASH_TEXT - 1, "\n");
    free(text);
    return whole;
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

/* ---- a rename that was cut off ----
 * FAT has no hard links: where the new name reached the drive and the old one was not gone yet, both are the same bytes,
 * and to delete either one empties the other. So the old name gets a copy of its own, and both old ones go together. */
static int separate(const char* stick, const char* a, const char* b, int keep_b, int need_a)
{
    Path one, two, fresh;
    if (join(one, stick, STAGING "/twins/1") != 0 || join(two, stick, STAGING "/twins/2") != 0 ||
        join(fresh, stick, STAGING "/fresh") != 0)
        return -1;
    boot_log("%s and %s are one after a cut", a, b);
    clear_away(STAGING "/fresh");
    int result = make_way(one) != 0 || (need_a && copy_all(b, fresh) != 0);
    result = result || move_file(a, one) != 0 || (need_a && move_file(fresh, a) != 0) || (! keep_b && move_file(b, two) != 0);
    return result ? -1 : 0;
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
    if (! exists(a))
        return 0; /* done before */
    const int old = ! strcmp(s->what, "old"), over = ! strcmp(s->what, "over");
    if (exists(b))
    {
        Path folder;
        if (same_content(a, b))
        {
            if (separate(stick, a, b, over, ! old) != 0)
                return -1;
        }
        else if (old) /* that was done before, and `a` is the new version */
            return 0;
        else if (! over) /* somebody put something there since: it keeps a place */
        {
            snprintf(folder, sizeof folder, "%s", b);
            *strrchr(folder, '/') = 0;
            if (free_name(folder, strdupa(folder), base_name(b)) != 0 || move_file(b, folder) != 0)
                return -1;
        }
    }
    if (exists(a) && (make_way(b) != 0 || move_file(a, b) != 0))
        return -1;
    clear_away(STAGING "/twins");
    drop_shadow(a);
    return 0;
}

int plan_apply(const char* stick, Notes* notes)
{
    Path path;
    Step step = {NULL, NULL, NULL}, before = step;
    int result = 0, ended = 0;
    char *text = plan_text(stick), *next = text;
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
        ended = ! strcmp(line, "end"); /* its sum was checked by plan_waits() */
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
    return join(path, stick, PLAN) == 0 ? remove_file(path) : -1;
}
