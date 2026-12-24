/* Carries out the plan that plan.c wrote. Behind its last line the plan has a mark for each step, which is set when the
 * step is done and on the drive. So after a cut only the first step without a mark is in doubt: it has not begun, it is
 * done, or a rename was cut in half (twins.c). DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SPLIT STAGING "/split" /* the content of a folder that a cut left with two names */
#define FAILED (-1)
#define LOST (-2) /* what the step moves is gone */

/* Nothing moves before the whole plan is on the drive, so one that is cut off never began and does not count. The marks
 * begin at `*marks`. */
static char* whole_plan(const char* stick, const char* file, size_t* marks)
{
    Path path;
    char sum[HASH_TEXT];
    size_t size = 0, steps = 0;
    char* text = join(path, stick, file) == 0 ? read_text(path, 8 * 1024 * 1024, &size) : NULL;
    char* end = text ? strstr(text, "\nend\t") : NULL;
    if (end)
    {
        *marks = (size_t) (++end - text) + 4 + HASH_TEXT;
        text_hash(sum, text, (size_t) (end - text));
        for (const char* p = text; p < end; p++)
            steps += *p == '\n';
        if (size == *marks + steps + 1 && ! strncmp(end + 4, sum, HASH_TEXT - 1) && strspn(text + *marks, "-x") == steps)
            return text;
    }
    free(text);
    return NULL;
}

/* There are two copies. A stick that loses its power can damage the very block that it was writing, and that is most often
 * a mark. The step is done when one of them says so. */
static char* read_plan(const char* stick, size_t* marks, int* copies)
{
    size_t marks_two = 0;
    char *text = whole_plan(stick, PLAN, marks), *two = whole_plan(stick, PLAN_COPY, &marks_two);
    *copies = (text != NULL) + (two != NULL);
    if (! text)
        *marks = marks_two, text = two, two = NULL;
    for (size_t i = *marks; two && i < marks_two + strlen(two + marks_two) && text[i]; i++)
        if (two[i] == 'x')
            text[i] = 'x';
    free(two);
    return text;
}

int plan_waits(const char* stick)
{
    size_t marks;
    int copies;
    char* text = read_plan(stick, &marks, &copies);
    free(text);
    return text != NULL;
}

int plan_save(const char* stick, const char* file, const char* text)
{
    Path path;
    Out out;
    if (join(path, stick, file) != 0 || make_way(path) != 0 || remove_file(path) != 0 || out_open(&out, path) != 0)
        return -1;
    const int result = out_write(&out, text, strlen(text));
    return out_close(&out) != 0 || result != 0 ? -1 : 0;
}

static int mark(const char* stick, long at, char how)
{
    Path one, two;
    return join(one, stick, PLAN) != 0 || join(two, stick, PLAN_COPY) != 0 || put_byte(one, at, how) != 0 || put_byte(two, at, how) != 0;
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

/* ---- one step ---- */
typedef struct
{
    const char *what, *from, *to, *last;
} Step;

typedef char Line[3 * PATH_LEN + 128];

/* Returns the next line, or NULL when there is no step in this one. */
static const char* read_step(Step* step, const char* line, Line copy)
{
    char* words[4] = {copy, NULL, NULL, NULL};
    if (! strncmp(line, "end\t", 4))
        return NULL;
    snprintf(copy, sizeof(Line), "%.*s", (int) strcspn(line, "\n"), line);
    for (int i = 1; i < 4 && (words[i] = strchr(words[i - 1], '\t')) != NULL; i++)
        *words[i]++ = 0;
    *step = (Step) {words[0], words[1], words[2], words[3]};
    return strchr(line, '\n') + 1;
}

/* What the user added to the old version's folder moves to the new one's. That is worked out now and not in the plan,
 * because between the two the stick may have been in a computer. */
typedef struct
{
    const char *old, *new;
    Package list; /* of the old version. Without one, all that the new version lacks counts as added */
    int program, doubt;
} Keep;

static int came_with_it(const Keep* keep, const char* file, const char* path, long long size)
{
    Hash hash;
    for (int i = 0; i < keep->list.count; i++)
    {
        const PackageFile* was = &keep->list.files[i];
        if (was->place == PLACE_APP && was->program == keep->program && same_name(was->rest, file))
            return was->size == size && hash_file(path, hash, NULL) == 0 && ! memcmp(hash, was->hash, sizeof hash);
    }
    return same_name(file, "package.txt");
}

static int keep_one(void* to, const char* file, long long size)
{
    const Keep* keep = to;
    Path a, b;
    if (join(a, keep->old, file) != 0 || join(b, keep->new, file) != 0)
        return FAILED;
    if (came_with_it(keep, file, a, size))
        return 0;
    if (keep->doubt && is_file(b)) /* it may have got only its name before the cut, or all of it */
    {
        const int finished = finish_move(a, b);
        if (finished != 0)
            return finished < 0 ? FAILED : 0;
        (void) drop_nothing(b);
    }
    return exists(b) ? 0 : move_there(a, b);
}

static int keep_added(const char* old, const char* new, int doubt)
{
    Path path;
    Keep keep = {old, new, {0}, -1, doubt};
    if (! is_folder(old))
        return 0;
    char* text = join(path, old, "package.txt") == 0 ? read_text(path, 4 * 1024 * 1024, NULL) : NULL;
    if (text && package_parse(&keep.list, text) != 0)
        package_free(&keep.list);
    for (int i = 0; i < keep.list.program_count; i++)
        if (same_name(keep.list.programs[i].id, base_name(new)))
            keep.program = i;
    const int result = walk(old, DEEPEST, keep_one, &keep);
    package_free(&keep.list);
    free(text);
    return result != 0 ? FAILED : 0;
}

/* Only the very file that was installed: somebody may have put another one there since. */
static int delete_same(const char* path, const char* size, const char* sum)
{
    char now[HASH_TEXT];
    long long bytes;
    if (! exists(path))
        return 0;
    if (! size || ! sum || file_sum(path, &bytes, now) != 0 || bytes != atoll(size) || strcmp(now, sum) != 0)
    {
        boot_log("%s is not what was installed, and stays", path);
        return 0;
    }
    drop_shadow(path);
    return remove_file(path);
}

/* What a `new` brought, and not something that somebody put there since */
static int has_come(const char* to, const char* file)
{
    Path path;
    return ! drop_nothing(to) && (file ? join(path, to, file) == 0 && exists(path) : exists(to));
}

static int run(const char* stick, const Step* s, int doubt)
{
    Path a, b, split;
    if (! strcmp(s->what, "tidy"))
        return tidy_manuals(stick), 0;
    if (! s->from || ! path_is_inside(s->from) || join(a, stick, s->from) != 0)
        return FAILED;
    if (! strcmp(s->what, "delete"))
        return delete_same(a, s->to, s->last);
    if (! strcmp(s->what, "empty"))
        return remove_empty_folders(a), 0;
    if (! s->to || ! path_is_inside(s->to) || join(b, stick, s->to) != 0 || join(split, stick, SPLIT) != 0)
        return FAILED;
    if (! strcmp(s->what, "keep"))
        return keep_added(a, b, doubt);

    if (doubt && (exists(split) || (is_folder(a) && are_twins(a, b))))
        return part_folders(a, b, split);
    const int finished = doubt ? finish_move(a, b) : 0, is_old = ! strcmp(s->what, "old");
    if (finished != 0)
        return finished < 0 ? FAILED : 0;
    if (! exists(a))
        return is_old || has_come(b, s->last) ? 0 : LOST;
    /* The place for an old version was free. If one is there it has moved, and `a` is something newer. */
    if (is_old && doubt && exists(b) && ! drop_nothing(b))
        return 0;
    if (! strcmp(s->what, "over") && is_file(b) ? move_file(a, b) != 0 : move_there(a, b) != 0)
        return FAILED;
    drop_shadow(a);
    return 0;
}

/* ---- the plan ---- */
/* Nothing of a move is on the drive yet, not even by half. A name that was made for it goes. */
static int has_not_begun(const char* stick, const Step* s)
{
    Path a, b, split;
    if (! s->to || ! strcmp(s->what, "delete"))
        return 1;
    if (join(split, stick, SPLIT) != 0 || join(a, stick, s->from) != 0 || join(b, stick, s->to) != 0 || exists(split) || are_twins(a, b))
        return 0;
    if (! exists(b))
        return 1;
    /* The place for an old version was free. If something is there, it has moved, and `a` is what somebody put there since. */
    return exists(a) && (drop_nothing(b) || strcmp(s->what, "old") != 0);
}

/* An old version went aside for a new one that does not come: it comes back. `marked`: the step has to be done again. */
static int undo(const char* stick, const Step* old, long marked)
{
    Path from, to;
    if (strcmp(old->what, "old") || join(from, stick, old->to) != 0 || join(to, stick, old->from) != 0 || ! exists(from) ||
        (exists(to) && ! drop_nothing(to)))
        return 0;
    return (marked && mark(stick, marked, '-') != 0) || move_file(from, to) != 0 ? -1 : 1;
}

/* What cannot go back stays for good. The next update deletes `replaced` and nothing else. */
static int keep_replaced(const char* stick)
{
    Path aside;
    if (join(aside, stick, REPLACED) != 0 || ! exists(aside))
        return 0;
    remove_empty_folders(aside);
    return exists(aside) ? give_way(aside) : 0;
}

int plan_apply(const char* stick, int resumed, Notes* notes)
{
    Path one, two;
    Line copy, copy_before;
    Step step, before = {"", NULL, NULL, NULL};
    size_t marks = 0;
    int result = 0, copies, count = 0, doubt = resumed, drop = 0;
    char* text = read_plan(stick, &marks, &copies);
    const char *line = text, *next;
    if (! text)
        return -1;
    if (resumed)
        repair(1), (void) stay_writable();
    if (copies < 2 && (plan_save(stick, PLAN_COPY, text) != 0 || plan_save(stick, PLAN, text) != 0))
    {
        if (resumed)
            repair(0);
        return free(text), -1;
    }
    /* Somebody else's sync() writes the two names of a rename in any order. So runner.sh makes none while there is a plan,
     * and one that has just begun is over after this. */
    sync();
    const char* last = strrchr(text + marks, 'x');
    const long done = last ? (long) (last - text) : -1; /* all steps up to here */
    for (long at = (long) marks; result == 0 && (next = read_step(&step, line, copy)) != NULL; at++, line = next)
    {
        if (! strcmp(step.what, "say"))
            snprintf(notes->news, sizeof notes->news, "%s", step.from ? step.from : "");
        else if (at > done)
        {
            /* What is in `updates` may be another one by now. If nothing was done yet, it is checked again. */
            if (doubt && ! count && (! strcmp(step.what, "old") || ! strcmp(step.what, "new")) && has_not_begun(stick, &step))
                result = LOST;
            else
                result = run(stick, &step, doubt);
            if (doubt)
                repair(0);
            doubt = 0;
            if (result == 0 && mark(stick, at, 'x') != 0)
                result = FAILED;
            else if (result != 0)
                boot_log("%s: %s %s %s", result == LOST ? "not possible any more" : "could not finish", step.what, step.from ? step.from : "",
                         step.to ? step.to : "");
            if (result == FAILED && ! strcmp(step.what, "new") && has_not_begun(stick, &step) && ! strcmp(before.what, "old") &&
                ! strcmp(before.from, step.to))
                count -= undo(stick, &before, at - 1) == 1; /* the old version runs until this works */
        }
        if (result != 0)
            break;
        count += strcmp(step.what, "say") != 0;
        (void) read_step(&before, line, copy_before);
    }
    if (doubt)
        repair(0);
    if (result == FAILED)
        drop = ! count && has_not_begun(stick, &step);
    else if (result == LOST)
    {
        int stays = 0;
        drop = 1;
        for (line = text; (line = read_step(&step, line, copy)) != NULL;)
        {
            drop &= undo(stick, &step, 0) >= 0;
            stays |= ! strcmp(step.what, "old") && join(one, stick, step.to) == 0 && exists(one);
        }
        if (stays && keep_replaced(stick) != 0)
            drop = 0;
    }
    if (result == 0)
        boot_log("%s", *notes->news ? notes->news : "settings are in data now");
    else
        *notes->news = 0;
    if (result != 0 && ! drop)
        snprintf(notes->problem, sizeof notes->problem, "An update is not finished. Leave the stick in and push HOME to try again.");
    if (result == 0 || drop)
        result |= join(one, stick, PLAN) | join(two, stick, PLAN_COPY) | remove_file(one) | remove_file(two);
    free(text);
    return result != 0 ? -1 : 0;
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
 * done, and nobody knows which. So they are undone as far as that goes. */
void plan_drop_damaged(const char* stick)
{
    Path plan, other, aside;
    if (join(plan, stick, PLAN) != 0 || join(other, stick, PLAN_COPY) != 0 || join(aside, stick, REPLACED) != 0)
        return;
    if (exists(plan) && exists(aside))
    {
        boot_log("the plan of an update is damaged. What it replaced goes back, or stays in " OWN);
        put_back(aside, stick, 1);
        if (keep_replaced(stick) != 0)
            return;
    }
    if (exists(plan))
        (void) remove_file(plan);
    if (exists(other))
        (void) remove_file(other);
}
