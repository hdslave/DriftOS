/* Which programs the stick holds, and what the launcher needs to know about each.
 *
 * Discovery, app.ini, bootmenu.conf and the choice file are EMBER16's (boot/ember16boot.c, Copyright (C) 2026 the EMBER16
 * authors, AGPL-3.0). DriftOS added single-file programs, the app-info note (the freesp16 boot menu's, docs/apps.md),
 * icons, the start animation and the checks for cut-off copies. */
#include "install/install.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

Program programs[MAX_PROGRAMS];
int program_count;
Settings settings;

/* ---- the two text formats: key=value lines, # for a comment ---- */
typedef void (*IniLine)(void* to, const char* key, const char* value);

#define LONGEST_VALUE 255

/* -1: a value is too long. That line is left out, never cut. */
static int ini_read(const char* path, IniLine use, void* to)
{
    char line[640];
    int result = 0, inside = 0, first = 1;
    FILE* f = fopen(path, "r");
    if (! f)
        return 0;
    while (fgets(line, sizeof line, f))
    {
        size_t n = strlen(line);
        const int whole = (n && line[n - 1] == '\n') || feof(f), rest = inside;
        inside = ! whole;
        if (first && ! strncmp(line, "\xef\xbb\xbf", 3)) /* what Windows' editor puts before a text */
            memmove(line, line + 3, (n -= 3) + 1);
        first = 0;
        if (rest || ! whole)
        {
            if (! rest && *line != '#')
                result = -1;
            continue;
        }
        while (n && isspace((unsigned char) line[n - 1]))
            line[--n] = 0;
        char *key = line, *value = strchr(line, '='), *p;
        if (! value)
            continue;
        *value++ = 0;
        while (isspace((unsigned char) *key))
            key++;
        for (p = key; islower((unsigned char) *p) || isdigit((unsigned char) *p) || *p == '_'; p++)
            ;
        while (*p == ' ' || *p == '\t')
            *p++ = 0;
        if (*p || ! *key)
            continue; /* a comment, or no key */
        while (isspace((unsigned char) *value))
            value++;
        if (strlen(value) > LONGEST_VALUE)
            result = -1;
        else
            use(to, key, value);
    }
    fclose(f);
    return result;
}

#define COPY(to, from) snprintf(to, sizeof(to), "%s", from)

/* A comment after a value of bootmenu.conf ("last   # last | none | ..."): from a # behind a tab or two spaces, or behind
 * one of the fixed words. A file name may hold " #". From the freesp16 boot menu. */
static size_t value_length(const char* v)
{
    for (const char* h = strchr(v, '#'); h; h = strchr(h + 1, '#'))
    {
        const char* e = h;
        while (e > v && (e[-1] == ' ' || e[-1] == '\t'))
            e--;
        const size_t n = (size_t) (e - v);
        if (n && e < h && (h - e > 1 || *e == '\t' || (n == 4 && (! strncmp(v, "last", 4) || ! strncmp(v, "none", 4))) ||
                           (n == 8 && ! strncmp(v, "official", 8))))
            return n;
    }
    return strlen(v);
}

static void settings_line(void* to, const char* k, const char* v)
{
    Settings* s = to;
    if (! strcmp(k, "default"))
        snprintf(s->start, sizeof s->start, "%.*s", (int) value_length(v), v);
    else if (! strcmp(k, "timeout"))
        s->timeout = atoi(v);
    else if (! strcmp(k, "power_on_timeout"))
        s->power_on_timeout = atoi(v);
    else if (! strcmp(k, "show_official") || ! strcmp(k, "show_stock"))
        s->show_official = atoi(v) != 0;
}

/* The words for a kernel: letters, digits and ._,:=/+- with spaces between */
static int good_words(const char* v)
{
    for (; *v; v++)
        if (! isalnum((unsigned char) *v) && ! strchr("._,:=/+- ", *v))
            return 0;
    return 1;
}

static void program_line(void* to, const char* k, const char* v)
{
    Program* a = to;
    if (! strcmp(k, "name"))
        COPY(a->name, v);
    else if (! strcmp(k, "description"))
        COPY(a->description, v);
    else if (! strcmp(k, "version"))
        COPY(a->version, v);
    else if (! strcmp(k, "args"))
        COPY(a->args, v);
    else if (! strcmp(k, "data") && good_path(v))
        COPY(a->data, v);
    else if (! strcmp(k, "run_from"))
        COPY(a->run_from, strcmp(v, "stick") ? "ram" : "stick");
    else if (! strcmp(k, "conf") && good_path(v))
        COPY(a->conf, v);
    else if (! strcmp(k, "prefix"))
        COPY(a->prefix, v);
    else if (! strcmp(k, "hidden"))
        a->hidden = atoi(v) != 0;
    else if (! strcmp(k, "preload") && good_path(v))
        snprintf(a->preload, sizeof a->preload, "%s/%s", a->dir, v);
    else if (! strcmp(k, "icon") && good_path(v))
        snprintf(a->icon_file, sizeof a->icon_file, "%s/%s", a->dir, v);
    else if (! strcmp(k, "animation") && good_path(v))
        COPY(a->animation, v);
    else if (! strcmp(k, "splash") && good_path(v))
        COPY(a->splash, v);
    else if (! strcmp(k, "kernel"))
        a->kernel = ! *v || ! strcmp(v, "stock") ? KERNEL_STOCK : ! strcmp(v, "6.12") ? KERNEL_612 : KERNEL_UNKNOWN;
    else if (! strcmp(k, "image") && good_path(v))
        COPY(a->image, v);
    else if (! strcmp(k, "cmdline") && good_words(v))
        COPY(a->cmdline, v);
    else if (! strcmp(k, "exe"))
    {
        if (! strcmp(v, "official"))
            a->official = 1;
        else if (good_path(v))
            snprintf(a->exe, sizeof a->exe, "%s/%s", a->dir, v);
    }
    else if (! strcmp(k, "env")) /* one VARIABLE=value a line, any number of lines */
    {
        const size_t n = strlen(a->env);
        if (n + strlen(v) + 2 < sizeof a->env)
            snprintf(a->env + n, sizeof a->env - n, "%s%s", n ? "\n" : "", v);
        else
            boot_log("%s: too many env= lines, left out: %.40s", a->id, v);
    }
}

/* ---- programs ---- */
static uint32_t le32(const uint8_t* p)
{
    return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}
static uint32_t le16(const uint8_t* p)
{
    return (uint32_t) p[0] | (uint32_t) p[1] << 8;
}
static int read_at(FILE* f, long at, void* to, size_t n)
{
    return at >= 0 && fseek(f, at, SEEK_SET) == 0 && fread(to, 1, n, f) == n;
}

/* 1: a program or library this unit can run. 0: something else. -1: one whose end is missing, so not copied whole.
 * `library` is set for a file that only another program can load. */
int program_is_arm(const char* path, long* size, long* mtime, int* library)
{
    uint8_t h[52], part[32], names[40], last;
    struct stat st;
    if (stat(path, &st) || ! S_ISREG(st.st_mode))
        return 0;
    FILE* f = fopen(path, "rb");
    if (! f)
        return 0;
    int result = 0, interpreter = 0;
#ifdef BM_HOST /* the tests' programs are shell scripts */
    if (read_at(f, 0, h, 2) && ! memcmp(h, "#!", 2))
        result = 1, interpreter = 1;
#endif
    /* 32-bit, little-endian, ARM, an executable or a shared object */
    if (read_at(f, 0, h, sizeof h) && ! memcmp(h, "\177ELF\1\1", 6) && le16(h + 18) == 40 && (h[16] == 2 || h[16] == 3))
    {
        const uint32_t sections = le32(h + 32), count = le16(h + 48), names_at = le16(h + 50);
        result = le32(h + 36) & 0x400 ? 0 : 1; /* built for another kind of ARM system (hard float) */
        for (uint32_t i = 0; i < le16(h + 44) && i < 32; i++)
            if (! read_at(f, (long) (le32(h + 28) + i * 32), part, sizeof part))
                result = -1;
            else if (le32(part) == 3)
                interpreter = 1;
        if (sections && count && le16(h + 46) == 40) /* linkers write the section table last */
        {
            if (! read_at(f, (long) (sections + (count - 1) * 40 + 39), &last, 1))
                result = -1;
            /* a copy that reserved its size and then stopped has zeros here */
            else if (names_at < count && (! read_at(f, (long) (sections + names_at * 40), names, 40) || le32(names + 4) != 3))
                result = -1;
        }
    }
    fclose(f);
    if (size)
        *size = (long) st.st_size;
    if (mtime)
        *mtime = (long) st.st_mtime;
    if (library)
        *library = h[16] == 3 && ! interpreter;
    return result;
}

/* The app-info note in a program's own file: name, version, id and icon (tools/gen/gen_app_info.py). */
int program_note(const char* path, Program* p)
{
    uint8_t h[52], part[32], note[20 + 132];
    FILE* f = fopen(path, "rb");
    int found = 0;
    if (! f)
        return -1;
    if (read_at(f, 0, h, sizeof h) && ! memcmp(h, "\177ELF\1\1", 6))
        for (uint32_t i = 0; ! found && i < le16(h + 44) && i < 32; i++)
        {
            if (! read_at(f, (long) (le32(h + 28) + i * 32), part, sizeof part) || le32(part) != 4)
                continue;
            const long end = (long) le32(part + 4) + (long) le32(part + 16);
            for (long at = (long) le32(part + 4); at + 20 <= end && read_at(f, at, note, 12);)
            {
                const uint32_t name = le32(note), size = le32(note + 4);
                if (name > 4096 || size > 1024 * 1024)
                    break;
                if (name == 8 && le32(note + 8) == 1 && size >= 128 && read_at(f, at, note, sizeof note) &&
                    ! memcmp(note + 12, "APPINFO", 8) && ! memcmp(note + 20, "AINF", 4) && le16(note + 24) == 1)
                {
                    const uint8_t* d = note + 20;
                    const uint32_t header = le16(d + 6), w = le16(d + 120), tall = le16(d + 122);
                    snprintf(p->name, sizeof p->name, "%.48s", (const char*) d + 8);
                    snprintf(p->version, sizeof p->version, "%.24s", (const char*) d + 56);
                    snprintf(p->app_id, sizeof p->app_id, "%.40s", (const char*) d + 80);
                    if (header >= 128 && w >= 16 && w <= 256 && w == tall && le32(d + 124) == 1 && size >= header + w * w * 4)
                        p->icon_w = p->icon_h = (int) w, p->icon_at = at + 20 + (long) header;
                    p->frame_receipt = header >= 132 && ! memcmp(d + 128, "FRM1", 4);
                    found = 1;
                    break;
                }
                at += 12 + (long) ((name + 3) & ~3u) + (long) ((size + 3) & ~3u);
            }
        }
    fclose(f);
    return found ? 0 : -1;
}

static int have_stock(void)
{
#ifdef BM_HOST
    return getenv("BOOTMENU_NO_STOCK") == NULL;
#else
    return access(STOCK_EXE, X_OK) == 0;
#endif
}

static int is_script(const char* path)
{
    char start[3] = "";
    FILE* f = ends_with(path, ".sh") ? fopen(path, "rb") : NULL;
    if (f)
    {
        if (fread(start, 1, 2, f) != 2)
            *start = 0;
        fclose(f);
    }
    return ! strcmp(start, "#!");
}

/* `folder`: `path` is a program's own folder. Otherwise it is the program itself. 1: this unit can run it. 0: it can not.
 * -1: its end is missing. -2: its app.ini has a line that is too long. */
static int read_program(const char* path, const char* id, int folder, Program* a)
{
    char name[sizeof a->name] = "", version[sizeof a->version] = "";
    memset(a, 0, sizeof *a);
    COPY(a->id, id);
    COPY(a->source, "stick");
    COPY(a->run_from, "ram");
    if (folder)
    {
        COPY(a->dir, path);
        snprintf(a->exe, sizeof a->exe, "%s/%s", path, id);
        char ini[PATH_LEN + 16];
        snprintf(ini, sizeof ini, "%s/app.ini", path);
        if (ini_read(ini, program_line, a) != 0)
            return -2;
        COPY(name, a->name), COPY(version, a->version);
    }
    else
    {
        COPY(a->exe, path);
        COPY(a->dir, path);
        *strrchr(a->dir, '/') = 0;
    }
    if (a->official) /* exe=official: the unit's own software with this program's library or variables */
        COPY(a->exe, STOCK_EXE);
    int library = 0, arm = a->official ? have_stock() : program_is_arm(a->exe, &a->size, &a->mtime, &library);
    if (! arm && ! a->official && is_file(a->exe) && (a->kernel != KERNEL_STOCK || is_script(a->exe)))
        arm = 1; /* what another Linux can run is its own affair */
    if (arm != 1 || (library && ! folder))
        return arm < 0 ? -1 : 0;
    if (! a->official)
        (void) program_note(a->exe, a);
    if (is_script(a->exe)) /* it looks for its files where it is */
        COPY(a->run_from, "stick");
    if (*name) /* app.ini has the last word */
        COPY(a->name, name);
    if (*version)
        COPY(a->version, version);
    if (! *a->name)
        COPY(a->name, id);
    if (! *a->conf)
        snprintf(a->conf, sizeof a->conf, "%s.conf", id);
    if (! *a->prefix)
        snprintf(a->prefix, sizeof a->prefix, "%s_", id);
    for (char* p = a->prefix; *p; p++)
        *p = isalnum((unsigned char) *p) ? (char) toupper((unsigned char) *p) : '_';
    if (folder && ! *a->icon_file)
    {
        snprintf(a->icon_file, sizeof a->icon_file, "%s/icon.png", path);
        if (access(a->icon_file, R_OK) != 0)
            *a->icon_file = 0;
    }
    if (folder && ! *a->splash)
    {
        static const char* const names[] = {"splash.bmp", "splash.png"};
        Path own;
        for (int i = 0; i < 2 && ! *a->splash; i++)
            if (join(own, path, names[i]) == 0 && is_file(own))
                COPY(a->splash, names[i]);
    }
    return 1;
}

int program_in(const char* folder, const char* id, Program* p)
{
    return read_program(folder, id, 1, p) == 1 ? 0 : -1;
}

/* Anything but logs and hidden files */
static int has_settings(const char* folder)
{
    DIR* d = opendir(folder);
    int found = 0;
    for (struct dirent* e; d && ! found && (e = readdir(d));)
    {
        const size_t n = strlen(e->d_name);
        found = *e->d_name != '.' && ! (n > 4 && strcasecmp(e->d_name + n - 4, ".log") == 0);
    }
    if (d)
        closedir(d);
    return found;
}

/* Settings live in data/<id>, and in earlier layouts in <id>-data: two names for one place. Whichever of them a program
 * names, it goes on in the earlier one for as long as that has settings, so they never seem to be gone. EMBER16 writes a
 * log to sp16app-data on every stick, and EMBER16 on Linux 6.12 names data/sp16app to share the settings.
 * A program without an app.ini was written to find a folder with its own name in /root/data, so it gets the one above. */
static void choose_data(const char* stick, Program* a, const char* id, int folder)
{
    char now[sizeof a->data], older[sizeof a->data];
    Path at, ini;
    const size_t n = strlen(a->data);
    snprintf(ini, sizeof ini, "%s/app.ini", a->dir);
    if (n == 0)
    {
        snprintf(now, sizeof now, folder && is_file(ini) ? "data/%s" : "data", id);
        snprintf(older, sizeof older, "%s-data", id);
    }
    else if (strncmp(a->data, "data/", 5) == 0 && n > 5 && ! strchr(a->data + 5, '/'))
    {
        COPY(now, a->data);
        snprintf(older, sizeof older, "%.*s-data", (int) sizeof older - 6, a->data + 5);
    }
    else if (n > 5 && strcmp(a->data + n - 5, "-data") == 0 && ! strchr(a->data, '/'))
    {
        COPY(older, a->data);
        snprintf(now, sizeof now, "data/%.*s", (int) n - 5, a->data);
    }
    else
        return;
    snprintf(at, sizeof at, "%s/%s", stick, older);
    if (has_settings(at))
        COPY(a->data, older);
    else if (snprintf(at, sizeof at, "%s/%s", stick, now), n == 0 || is_folder(at))
        COPY(a->data, now);
}

static void add(const char* stick, const char* path, const char* id, int folder)
{
    if (program_count == MAX_PROGRAMS)
        return;
    for (int i = 0; i < program_count; i++)
        if (same_name(programs[i].id, id))
        {
            boot_log("skip %s: %s is used instead", path, programs[i].dir);
            return;
        }
    Program* a = &programs[program_count];
    const int good = read_program(path, id, folder, a);
    if (good != 1)
    {
        if (folder || good < 0)
            boot_log("skip %s: %s", *a->exe ? a->exe : path, good == -2 ? "a line of its app.ini is too long"
                                                             : good < 0  ? "not copied completely"
                                                                         : "no program for this unit");
        return;
    }
    choose_data(stick, a, id, folder);
    program_count++;
}

/* The name of a program's folder is its id: ^[a-z0-9_-]{1,32}$. FAT32 does not tell A from a, so neither does this. */
static int folder_id(char* id, size_t size, const char* name)
{
    static const char* const taken[] = {"default", "last", "none", "menu", "official", "stock"};
    if (strlen(name) > 32 || strlen(name) >= size)
        return -1;
    for (size_t i = 0; i <= strlen(name); i++)
        id[i] = (char) tolower((unsigned char) name[i]);
    if (! *id || id[strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_-")])
        return -1;
    for (size_t i = 0; i < sizeof taken / sizeof *taken; i++)
        if (! strcmp(id, taken[i]))
            return -1;
    return 0;
}

/* apps/<id>/ and apps/<file>, and a program file at the top of the stick, as DriftOS up to 0.0.7 was */
static void add_folder(const char* stick, const char* folder, int top)
{
    Names names = {NULL, 0};
    names_of(&names, folder);
    for (int i = 0; i < names.count; i++)
    {
        const char* name = names.items[i];
        char id[sizeof programs[0].id];
        Path path;
        if (*name == '.' || join(path, folder, name) != 0)
            continue;
        if (is_folder(path) && ! top)
        {
            if (folder_id(id, sizeof id, name) == 0)
                add(stick, path, id, 1);
            else
                boot_log("skip %s: a program's folder has up to 32 of a-z, 0-9, _ and - for a name", path);
        }
        else if (is_file(path) && strlen(name) < sizeof id && ! ends_with(name, ".bin") && ! ends_with(name, ".clap") &&
                 ! ends_with(name, ".so"))
            add(stick, path, name, 0);
    }
    names_free(&names);
}

static int by_name(const void* a, const void* b) /* the hidden ones last */
{
    const Program *x = a, *y = b;
    return x->hidden != y->hidden ? x->hidden - y->hidden : strcasecmp(x->name, y->name);
}

static int hidden_count;

void programs_find(const char* stick)
{
    char path[PATH_LEN], left[PATH_LEN + 8];
    memset(&settings, 0, sizeof settings);
    settings.show_official = 1, settings.timeout = 8, settings.power_on_timeout = -1;
    snprintf(path, sizeof path, "%s/bootmenu.conf", stick);
    snprintf(left, sizeof left, "%s.new", path); /* settings_save() lost its power between its last two steps */
    if (! exists(path) && exists(left))
        (void) move_file(left, path);
    (void) ini_read(path, settings_line, &settings);
    if (settings.timeout < 0)
        settings.timeout = 0;
    if (settings.power_on_timeout < 0)
        settings.power_on_timeout = settings.timeout;
    program_count = hidden_count = 0;
    snprintf(path, sizeof path, "%s/apps", stick);
    add_folder(stick, path, 0);
    add_folder(stick, stick, 1);
    qsort(programs, (size_t) program_count, sizeof programs[0], by_name);
    for (int i = 0; i < program_count; i++)
        hidden_count += programs[i].hidden;
    program_count -= hidden_count;
    if (settings.show_official && have_stock() && program_count + hidden_count < MAX_PROGRAMS)
    {
        Program* a = &programs[program_count];
        memmove(a + 1, a, (size_t) hidden_count * sizeof *a);
        memset(a, 0, sizeof *a);
        COPY(a->id, "official");
        COPY(a->name, "Pioneer DJ software");
        COPY(a->description, "What the sampler came with");
        COPY(a->source, "official");
        COPY(a->exe, STOCK_EXE);
        COPY(a->dir, "/root/pdj");
        COPY(a->data, "none");
        COPY(a->run_from, "stick");
        a->official = 1;
        program_count++;
    }
}

int programs_resolve(const char* spec)
{
    const size_t n = strcspn(spec, "@");
    for (int i = 0; n && i < program_count + hidden_count; i++)
        if (strlen(programs[i].id) == n && ! strncasecmp(programs[i].id, spec, n) &&
            (! spec[n] || ! strcmp(spec + n + 1, programs[i].source) || ! strcmp(spec + n + 1, "embedded")))
            return i;
    return -1;
}

int programs_first(const char* stick, int* alone, int* missing)
{
    static const char* const files[] = {LAUNCHER_FOLDER "/last", "bootmenu.last"}; /* the second: EMBER16's menu */
    const int last = ! *settings.start || ! strcmp(settings.start, "last") || ! strcmp(settings.start, "default");
    int i = -1, own = 0;
    *missing = *alone = 0;
    if (! last && strcmp(settings.start, "none"))
    {
        i = programs_resolve(settings.start);
        *missing = i < 0 || i >= program_count;
        if (! *missing)
        {
            *alone = 1;
            return i;
        }
    }
    for (int k = 0; k < 2 && (i < 0 || i >= program_count); k++)
    {
        Path path;
        char* text = join(path, stick, files[k]) == 0 ? read_text(path, 80, NULL) : NULL;
        if (text)
            text[strcspn(text, "\r\n")] = 0, i = programs_resolve(text);
        free(text);
    }
    for (int k = 0; k < program_count; k++)
        own += ! programs[k].official || strcmp(programs[k].source, "official");
    /* A stick with a choice waits for the first one. With one program, or none, there is none to make. */
    *alone = last && (own < 2 || (i >= 0 && i < program_count));
    return i >= 0 && i < program_count ? i : 0;
}

/* ---- bootmenu.conf: what the menu's settings page changes ---- */
/* One line of the file with its value replaced: the text around it, a comment behind it and the line end stay. */
static void put_value(FILE* out, const char* line, const char* value)
{
    const char* v = strchr(line, '=') + 1;
    while (*v == ' ' || *v == '\t')
        v++;
    char old[640];
    snprintf(old, sizeof old, "%.*s", (int) strcspn(v, "\r\n"), v);
    fprintf(out, "%.*s%s%s", (int) (v - line), line, value, v + value_length(old));
}

/* Lines that it does not know stay as they are. From the freesp16 boot menu, with its way to survive a power cut. */
int settings_save(const char* stick, const Settings* new, char* why, size_t size)
{
    static const char* const keys[] = {"default", "timeout", "power_on_timeout"};
    char value[3][80], line[640], path[PATH_LEN], next[PATH_LEN + 8];
    const char* eol = "\n";
    int done[3] = {0, 0, 0}, inside = 0;
    snprintf(value[0], sizeof value[0], "%s", *new->start ? new->start : "last");
    snprintf(value[1], sizeof value[1], "%d", new->timeout);
    snprintf(value[2], sizeof value[2], "%d", new->power_on_timeout);
    snprintf(path, sizeof path, "%s/bootmenu.conf", stick), snprintf(next, sizeof next, "%s.new", path);
    (void) stay_writable();
    FILE* in = fopen(path, "r");
    int error = in || errno == ENOENT ? 0 : errno;
    FILE* out = error ? NULL : fopen(next, "w");
    if (! error && ! out)
        error = errno;
    while (out && in && fgets(line, sizeof line, in))
    {
        const int start = ! inside;
        const size_t n = strlen(line);
        int k = 3;
        inside = ! (n && line[n - 1] == '\n');
        if (n > 1 && ! strcmp(line + n - 2, "\r\n"))
            eol = "\r\n";
        const char* key = line + strspn(line, " \t");
        if (start && strchr(key, '='))
            for (k = 0; k < 3; k++)
                if (! strncmp(key, keys[k], strlen(keys[k])) && key[strlen(keys[k]) + strspn(key + strlen(keys[k]), " \t")] == '=')
                    break;
        if (k < 3)
            put_value(out, line, value[k]), done[k] = 1;
        else
            fputs(line, out);
    }
    if (out)
    {
        if (inside)
            fputs(eol, out);
        for (int k = 0; k < 3; k++)
            if (! done[k])
                fprintf(out, "%s=%s%s", keys[k], value[k], eol);
        if (in && ferror(in))
            error = EIO;
        if (! error && (fflush(out) != 0 || ferror(out) || fsync(fileno(out)) != 0))
            error = errno;
        if (fclose(out) != 0 && ! error)
            error = errno;
        if (! error && rename(next, path) != 0)
            error = errno;
        if (error)
            unlink(next);
    }
    if (in)
        fclose(in);
    snprintf(why, size, "%s", error == EROFS ? "the stick is read-only" : error == ENOSPC ? "the stick is full" : error ? strerror(error) : "");
    boot_log("bootmenu.conf: %s%s", error ? "not saved: " : "saved", why);
    return error ? -1 : 0;
}

/* ---- the choice, for boot/runner.sh ---- */
static void put(FILE* f, const char* key, const char* value) /* KEY='value' for the shell */
{
    fprintf(f, "%s='", key);
    for (; *value; value++)
        fputs(*value == '\'' ? "'\\''" : (const char[2]) {*value, 0}, f);
    fputs("'\n", f);
}

/* A small file whose old version stays when the new one cannot be written. */
static int put_text(const char* stick, const char* name, const char* text)
{
    Path path, next;
    Out out;
    if (join(path, stick, name) != 0 || snprintf(next, sizeof next, "%s.new", path) >= (int) sizeof next)
        return -1;
    char* before = read_text(path, 200, NULL);
    const int same = before && ! strcmp(before, text);
    free(before);
    if (same)
        return 0;
    (void) remove_file(next);
    if (out_open(&out, next) != 0)
        return -1;
    int result = out_write(&out, text, strlen(text));
    result |= out_close(&out);
    if (result == 0)
        result = rename(next, path);
    if (result != 0)
        (void) remove_file(next);
    return result;
}

/* ---- Linux 6.12 ---- */
/* How often it was started without anybody there since it last came up well. It resets this to 0 itself, and so does a
 * choice by hand. After three the menu waits: a kernel that does not come up would restart the unit for ever. */
#define BOOTS "k612.boots"
#define MOST_BOOTS 3
static int boots(const char* stick)
{
    Path path;
    char* text = join(path, stick, BOOTS) == 0 ? read_text(path, 16, NULL) : NULL;
    const int n = text ? atoi(text) : 0;
    free(text);
    return n;
}

const char* programs_refusal(int index, const char* stick, int alone)
{
    static char text[256];
    const Program* a = &programs[index];
    const char* const files[] = {*a->image ? a->image : KERNEL_IMAGE, KERNEL_LOADER};
    if (a->kernel == KERNEL_UNKNOWN)
        return snprintf(text, sizeof text, "%.60s needs a Linux that this menu does not know.", a->name), text;
    if (a->kernel != KERNEL_612)
        return "";
    for (int i = 0; i < 4; i++) /* each has its check sum beside it */
    {
        Path path;
        char name[256];
        snprintf(name, sizeof name, "%s%s", files[i / 2], i % 2 ? ".sha256" : "");
        if (join(path, i < 2 && *a->image ? a->dir : stick, name) != 0 || ! is_file(path))
            return snprintf(text, sizeof text, "%.60s needs %.100s, which is not on this stick.", a->name, name), text;
    }
    if (alone && boots(stick) >= MOST_BOOTS)
        return snprintf(text, sizeof text, "%.60s did not come up %d times. Choose it to try again.", a->name, MOST_BOOTS), text;
    return "";
}

int programs_choose(int index, const char* stick, const char* out, int alone)
{
    const Program* a = &programs[index];
    char path[PATH_LEN], text[64];
    if (out && *out)
    {
        snprintf(path, sizeof path, "%s.tmp", out);
        FILE* f = fopen(path, "w");
        if (! f)
        {
            boot_log("cannot write %s: %s", path, strerror(errno));
            return -1;
        }
        put(f, "BM_KIND", ! strcmp(a->source, "official") ? "official" : a->kernel == KERNEL_612 ? "linux" : "app");
        put(f, "BM_ID", a->id), put(f, "BM_NAME", a->name), put(f, "BM_EXE", a->exe), put(f, "BM_DIR", a->dir);
        put(f, "BM_ARGS", a->args), put(f, "BM_DATA", a->data), put(f, "BM_CONF", a->conf), put(f, "BM_PREFIX", a->prefix);
        put(f, "BM_RUN_FROM", a->run_from), put(f, "BM_ENV", a->env), put(f, "BM_PRELOAD", a->preload);
        put(f, "BM_OFFICIAL_EXE", a->official ? "1" : "0"), put(f, "BM_ANIMATION", a->animation);
        put(f, "BM_SPLASH", a->splash), put(f, "BM_IMAGE", a->image), put(f, "BM_CMDLINE", a->cmdline);
        put(f, "BM_ICON", a->icon_file), put(f, "BM_FRAME_RECEIPT", a->frame_receipt ? "1" : "0");
        snprintf(text, sizeof text, "%ld %ld", a->size, a->mtime), put(f, "BM_STAMP", text);
        if (fclose(f) != 0 || rename(path, out) != 0)
        {
            boot_log("cannot write %s: %s", out, strerror(errno));
            return -1;
        }
    }
    if (a->kernel == KERNEL_612)
    {
        snprintf(text, sizeof text, "%d\n", alone ? boots(stick) + 1 : 0);
        if (put_text(stick, BOOTS, text) != 0 && alone)
        {
            boot_log("%s cannot start by itself: the stick does not take " BOOTS, a->id);
            return -1;
        }
    }
    /* Remembered only where it decides something: a stick with two programs or more. */
    int others = 0;
    for (int i = 0; i < program_count; i++)
        others += strcmp(programs[i].source, "official") != 0;
    snprintf(path, sizeof path, "%s/" LAUNCHER_FOLDER, stick);
    if (others > 1 && make_folders(path) == 0)
    {
        char now[80];
        snprintf(now, sizeof now, "%s@%s\n", a->id, a->source);
        (void) put_text(stick, LAUNCHER_FOLDER "/last", now);
        snprintf(path, sizeof path, "%s/bootmenu.last", stick); /* where EMBER16's menu keeps it */
        (void) remove_file(path);
    }
    boot_log("choice: %s@%s (%s)", a->id, a->source, a->exe);
    return 0;
}

/* ---- icons ---- */
Picture* program_icon(const Program* p)
{
    if (*p->icon_file)
    {
        Picture* own = png_load(p->icon_file);
        if (own)
            return own;
    }
    if (p->icon_w <= 0)
        return NULL;
    const size_t n = (size_t) p->icon_w * (size_t) p->icon_h;
    Picture* icon = malloc(sizeof *icon);
    uint8_t* bytes = malloc(n * 4);
    FILE* f = fopen(p->exe, "rb");
    if (icon)
        icon->px = malloc(n * 4);
    if (icon && icon->px && bytes && f && read_at(f, p->icon_at, bytes, n * 4))
    {
        icon->w = p->icon_w, icon->h = p->icon_h;
        for (size_t i = 0; i < n; i++)
            icon->px[i] = (uint32_t) bytes[i * 4 + 3] << 24 | (uint32_t) bytes[i * 4] << 16 | (uint32_t) bytes[i * 4 + 1] << 8 |
                          bytes[i * 4 + 2];
    }
    else
    {
        picture_free(icon);
        icon = NULL;
    }
    free(bytes);
    if (f)
        fclose(f);
    return icon;
}

/* The icon, or a tile with the name's first letter for a program that has none. */
void draw_icon(const Program* p, Picture* icon, int x, int y, int size)
{
    if (icon)
    {
        const int w = icon->w >= icon->h ? size : size * icon->w / icon->h, h = icon->h >= icon->w ? size : size * icon->h / icon->w;
        draw_picture(icon, x + (size - w) / 2, y + (size - h) / 2, w, h);
        return;
    }
    const char letter[2] = {(char) toupper((unsigned char) p->name[0]), 0};
    const int font = size > 40 ? FONT_TITLE : FONT_NAME;
    draw_box(x, y, size, size, size / 5, 0xff343a46);
    draw_text(font, letter, x + size / 2, y + (size + text_capital(font)) / 2, 0, 1, 0xe6e8ec);
}
