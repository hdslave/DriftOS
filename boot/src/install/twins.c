/* A rename that a pulled stick cut in half. FAT writes the new name first and takes the old one away second. A cut between
 * the two leaves both names, and both stand for the same place on the drive: whoever deletes one empties the other, and
 * nothing can take only a name away. So what they hold first gets a new place under one name, and then the other names
 * go while their files are open: Linux gives the space back when the last of them is closed, after all the names are gone.
 *
 * Each step here can be cut off as well, and is then simply run again. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MOST_TWINS 16

static int hold(const char* path)
{
    return open(path, O_RDONLY | O_CLOEXEC);
}

static void let_go(const int* held, int count)
{
    for (int i = 0; i < count; i++)
        if (held[i] >= 0)
            close(held[i]);
    (void) stay_writable(); /* Linux takes it for an error when the same space is given back twice */
}

/* `to` is whole on the drive at every moment. `from` goes last: as long as it is there, this has to be run again. */
static int part_two_files(const char* from, const char* to)
{
    Path copy[MOST_TWINS];
    int held[MOST_TWINS + 2], count = 0, tries = 0;
    boot_log("%s and %s are one after a cut", from, to);
    for (;; tries++) /* the copies of earlier runs may have become twins too, so this one gets a name of its own */
    {
        if (tries == MOST_TWINS || snprintf(copy[tries], sizeof copy[0], "%s.twin%d", to, tries + 1) >= (int) sizeof copy[0])
            return -1;
        if (! exists(copy[tries]))
            break;
    }
    if (copy_file(to, copy[tries]) != 0)
        return -1;
    held[count++] = hold(from), held[count++] = hold(to);
    for (int i = 0; i < tries; i++)
        held[count++] = hold(copy[i]);
    int result = held[0] < 0 || held[1] < 0 ? -1 : move_file(copy[tries], to);
    for (int i = tries - 1; i >= 0 && result == 0; i--)
        result = remove_file(copy[i]);
    if (result == 0)
        result = remove_file(from);
    let_go(held, count);
    return result;
}

static int part_files(const char* from, const char* to)
{
    repair(1);
    const int result = part_two_files(from, to);
    repair(0);
    return result;
}

/* Each file of a folder gets its place in another one. Only a file can be there twice after a cut, never a folder. */
static int pour(const char* from, const char* to)
{
    Names names = {NULL, 0};
    int result = make_folders(to);
    all_names_of(&names, from, 1);
    for (int i = 0; i < names.count && result == 0; i++)
    {
        Path a, b;
        if (join(a, from, names.items[i]) != 0 || join(b, to, names.items[i]) != 0)
            result = -1;
        else if (is_folder(a))
            result = pour(a, b) != 0 ? -1 : remove_folder(a);
        else if ((result = finish_move(a, b)) >= 0)
            result = result ? 0 : move_there(a, b);
    }
    names_free(&names);
    return result;
}

static int part_two_folders(const char* from, const char* to, const char* aside)
{
    if (exists(from))
    {
        boot_log("%s and %s are one after a cut", from, to);
        if (pour(from, aside) != 0)
            return -1;
        const int held[2] = {hold(from), hold(to)};
        /* If they were one, `to` is empty now as well. If not, somebody else put it there. */
        int result = exists(to) && remove_folder(to) != 0 ? give_way(to) : 0;
        if (result == 0)
            result = remove_folder(from);
        let_go(held, 2);
        if (result != 0)
            return -1;
    }
    return pour(aside, to) != 0 ? -1 : remove_folder(aside);
}

int part_folders(const char* from, const char* to, const char* aside)
{
    repair(1);
    const int result = part_two_folders(from, to, aside);
    repair(0);
    return result;
}

/* By their names and the files directly in them. Folders inside are left alone: Linux 3.0 crashes when it deletes a folder
 * that it has met on the way through both names. */
static int folders_are_one(const char* from, const char* to)
{
    Names a = {NULL, 0}, b = {NULL, 0};
    all_names_of(&a, from, 1), all_names_of(&b, to, 1);
    int same = a.count == b.count;
    for (int i = 0; i < a.count && same; i++)
    {
        Path one, two;
        same = ! strcmp(a.items[i], b.items[i]) && join(one, from, a.items[i]) == 0 && join(two, to, b.items[i]) == 0 &&
               (is_folder(one) || same_content(one, two));
    }
    names_free(&a), names_free(&b);
    return same;
}

int are_twins(const char* from, const char* to)
{
    if (is_folder(from))
        return is_folder(to) && folders_are_one(from, to);
    return is_file(from) && is_file(to) && same_content(from, to);
}

int finish_move(const char* from, const char* to)
{
    if (! is_file(from) || ! are_twins(from, to))
        return 0;
    return part_files(from, to) == 0 ? 1 : -1;
}

/* A name that move_file() made, and had nothing to put there yet, goes. */
int drop_nothing(const char* path)
{
    struct stat st;
    if (is_folder(path))
        return remove_empty(path) == 0;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0 && remove_file(path) == 0;
}

int move_there(const char* from, const char* to)
{
    if (exists(to) && ! drop_nothing(to) && give_way(to) != 0)
        return -1;
    return make_way(to) != 0 ? -1 : move_file(from, to);
}
