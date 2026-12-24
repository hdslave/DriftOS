/* Which programs the stick holds, and what the launcher needs to know about each.
 *
 * Discovery, app.ini, bootmenu.conf and the choice file are EMBER16's (boot/ember16boot.c, Copyright (C) 2026 the EMBER16
 * authors, AGPL-3.0). DriftOS added single-file programs, the app-info note (the freesp16 boot menu's, docs/apps.md),
 * icons, the start animation and the checks for cut-off copies. */
#include "install/install.h"

#include <ctype.h>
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

static void ini_read(const char* path, IniLine use, void* to)
{
    char line[640];
    FILE* f = fopen(path, "r");
    if (! f)
        return;
    while (fgets(line, sizeof line, f))
    {
        size_t n = strlen(line);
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
        use(to, key, value);
    }
    fclose(f);
}

#define COPY(to, from) snprintf(to, sizeof(to), "%s", from)

static void settings_line(void* to, const char* k, const char* v)
{
    Settings* s = to;
    if (! strcmp(k, "default"))
        COPY(s->start, v);
    else if (! strcmp(k, "timeout"))
        s->timeout = atoi(v), s->timeout_set = 1;
    else if (! strcmp(k, "show_official") || ! strcmp(k, "show_stock"))
        s->show_official = atoi(v) != 0;
}


static void program_line(void* to, const char* k, const char* v)
{
    Program* a = to;
    if (! strcmp(k, "name"))
        COPY(a->name, v);
    else if (! strcmp(k, "description"))
        COPY(a->description, v);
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
    else if (! strcmp(k, "kernel"))
        a->other_system = strcmp(v, "stock") != 0;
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

/* `folder`: `path` is a program's own folder. Otherwise it is the program itself. 1: this unit can run it. 0: it can not.
 * -1: its end is missing. */
static int read_program(const char* path, const char* id, int folder, Program* a)
{
    char name[sizeof a->name] = "";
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
        ini_read(ini, program_line, a);
        COPY(name, a->name);
    }
    else
    {
        COPY(a->exe, path);
        COPY(a->dir, path);
        *strrchr(a->dir, '/') = 0;
    }
    if (a->official) /* exe=official: the unit's own software with this program's library or variables */
        COPY(a->exe, STOCK_EXE);
    int library = 0;
    const int arm = a->official       ? have_stock()
                    : a->other_system ? is_folder(path)
                                      : program_is_arm(a->exe, &a->size, &a->mtime, &library);
    if (arm != 1 || (library && ! folder))
        return arm < 0 ? -1 : 0;
    if (! a->official && ! a->other_system)
        (void) program_note(a->exe, a);
    if (*name) /* app.ini has the last word */
        COPY(a->name, name);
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
    return 1;
}

int program_in(const char* folder, const char* id, Program* p)
{
    return read_program(folder, id, 1, p) == 1 ? 0 : -1;
}

/* Settings live in data/<id>. A program that has them in the folder of an earlier layout, <id>-data, goes on there. One
 * without an app.ini was written to find a folder with its own name in /root/data, so it gets the one above. */
static void choose_data(const char* stick, Program* a, const char* id, int folder)
{
    Path now, older, ini;
    snprintf(now, sizeof now, "%s/data/%s", stick, id);
    snprintf(older, sizeof older, "%s/%s-data", stick, id);
    snprintf(ini, sizeof ini, "%s/app.ini", a->dir);
    const int has_ini = folder && is_file(ini);
    if (is_folder(older) && ! (has_ini && is_folder(now)))
        snprintf(a->data, sizeof a->data, "%s-data", id);
    else
        snprintf(a->data, sizeof a->data, has_ini ? "data/%s" : "data", id);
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
            boot_log("skip %s: %s", a->exe, good < 0 ? "not copied completely" : "no program for this unit");
        return;
    }
    if (! *a->data)
        choose_data(stick, a, id, folder);
    if (! a->hidden)
        program_count++;
}

/* apps/<id>/ and apps/<file>, and a program file at the top of the stick, as DriftOS up to 0.0.7 was */
static void add_folder(const char* stick, const char* folder, int top)
{
    Names names = {NULL, 0};
    names_of(&names, folder);
    for (int i = 0; i < names.count; i++)
    {
        const char* name = names.items[i];
        Path path;
        if (*name == '.' || strlen(name) >= sizeof programs[0].id || join(path, folder, name) != 0)
            continue;
        if (is_folder(path) ? ! top : is_file(path) && ! ends_with(name, ".bin") && ! ends_with(name, ".clap") && ! ends_with(name, ".so"))
            add(stick, path, name, is_folder(path));
    }
    names_free(&names);
}

static int by_name(const void* a, const void* b)
{
    return strcasecmp(((const Program*) a)->name, ((const Program*) b)->name);
}

void programs_find(const char* stick)
{
    char path[PATH_LEN];
    memset(&settings, 0, sizeof settings);
    settings.show_official = 1;
    snprintf(path, sizeof path, "%s/bootmenu.conf", stick);
    ini_read(path, settings_line, &settings);
    program_count = 0;
    snprintf(path, sizeof path, "%s/apps", stick);
    add_folder(stick, path, 0);
    add_folder(stick, stick, 1);
    qsort(programs, (size_t) program_count, sizeof programs[0], by_name);
    if (settings.show_official && program_count < MAX_PROGRAMS)
    {
        Program* a = &programs[program_count];
        memset(a, 0, sizeof *a);
        if (have_stock())
        {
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
}

int programs_resolve(const char* spec)
{
    if (! spec || ! *spec || ! strcmp(spec, "none"))
        return -1;
    if (! strcmp(spec, "default"))
        return strcmp(settings.start, "default") ? programs_resolve(settings.start) : -1;
    const size_t n = strcspn(spec, "@");
    for (int i = 0; i < program_count; i++)
        if (strlen(programs[i].id) == n && ! strncasecmp(programs[i].id, spec, n) &&
            (! spec[n] || ! strcmp(spec + n + 1, programs[i].source) || ! strcmp(spec + n + 1, "embedded")))
            return i;
    return -1;
}

/* ---- the choice, for boot/runner.sh ---- */
static void put(FILE* f, const char* key, const char* value) /* KEY='value' for the shell */
{
    fprintf(f, "%s='", key);
    for (; *value; value++)
        fputs(*value == '\'' ? "'\\''" : (const char[2]) {*value, 0}, f);
    fputs("'\n", f);
}

int programs_choose(int index, const char* stick, const char* out)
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
        put(f, "BM_KIND", ! strcmp(a->source, "official") ? "official" : "app");
        put(f, "BM_ID", a->id), put(f, "BM_NAME", a->name), put(f, "BM_EXE", a->exe), put(f, "BM_DIR", a->dir);
        put(f, "BM_ARGS", a->args), put(f, "BM_DATA", a->data), put(f, "BM_CONF", a->conf), put(f, "BM_PREFIX", a->prefix);
        put(f, "BM_RUN_FROM", a->run_from), put(f, "BM_ENV", a->env), put(f, "BM_PRELOAD", a->preload);
        put(f, "BM_OFFICIAL_EXE", a->official ? "1" : "0"), put(f, "BM_ANIMATION", a->animation);
        put(f, "BM_ICON", a->icon_file), put(f, "BM_FRAME_RECEIPT", a->frame_receipt ? "1" : "0");
        snprintf(text, sizeof text, "%ld %ld", a->size, a->mtime), put(f, "BM_STAMP", text);
        if (fclose(f) != 0 || rename(path, out) != 0)
        {
            boot_log("cannot write %s: %s", out, strerror(errno));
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
        snprintf(path, sizeof path, "%s/" LAUNCHER_FOLDER "/last", stick);
        char* before = read_text(path, sizeof now, NULL);
        FILE* f = ! before || strcmp(before, now) ? fopen(path, "w") : NULL;
        if (f)
        {
            fputs(now, f);
            fclose(f);
        }
        free(before);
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
