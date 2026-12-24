/* What puts updates on the stick. updates.c runs it, in this order for each thing in the stick's `updates` folder:
 *
 *   zip.c, package.c   read it and its list, package.txt, and check every file against the list
 *   plan.c             decide where each file goes and write that down in full (the plan)
 *   apply.c            carry the plan out: renames only. A plan that was cut off is finished at the next start
 *
 * Nothing on the stick changes before the plan is complete, so a stick pulled at any moment starts either the old version
 * or the new one. files.c has the steps on the drive, tidy.c the move from older layouts and the release manuals.
 *
 * DriftOS, AGPL-3.0-only. */
#ifndef INSTALL_H
#define INSTALL_H

#include "../boot.h"

#include <stdio.h>

typedef char Path[PATH_LEN];

#define OWN "data/bootmenu"         /* the launcher's own folder on the stick */
#define UPDATES "updates"           /* where the user puts what is new */
#define STAGING OWN "/update"       /* a ZIP's checked files, and the plan */
#define FILES STAGING "/files"
#define PLAN STAGING "/plan.txt"
#define REPLACED OWN "/replaced"    /* what the last update replaced */
#define RECORD OWN "/plugins.txt"   /* the plug-ins that programs brought: one that is gone since was removed by the user */

/* ---- files.c ---- */
void use_stick(const char* stick); /* first of all */
int stay_writable(void);            /* 1 when the stick was closed for writing, and is open again */
int join(char* to, const char* folder, const char* name); /* 0 when it fits */
int is_folder(const char* path);
int is_file(const char* path);
int exists(const char* path);
int same_name(const char* a, const char* b); /* as FAT32 compares them */
int ends_with(const char* name, const char* end);
const char* base_name(const char* path);
int is_junk(const char* name); /* what macOS and Windows write beside the files they copy */
int make_folders(const char* path);
int make_way(const char* path); /* the folders above it */
int move_file(const char* from, const char* to); /* a file or a folder; on the drive the new name comes first */
int remove_file(const char* path);
int remove_tree(const char* path);
void clear_away(const char* inner); /* one of the launcher's own folders; what cannot be deleted gets out of the way */
int remove_empty(const char* path);              /* the folder, when nothing but junk is in it */
void drop_junk(const char* folder, int deep);
void drop_shadow(const char* path);              /* the "._name" that macOS puts beside a file on FAT32 */
int free_name(char* to, const char* folder, const char* name); /* `name`, else "name 2", "name 3" ... */
int real_name(char* to, size_t size, const char* folder, const char* name); /* as it is spelled on the drive */
typedef struct
{
    int fd;
    Path path;
} Out;
int out_open(Out* out, const char* path); /* a new file */
int out_write(Out* out, const void* data, size_t size);
int out_close(Out* out); /* 0: all of it is on the drive */
int copy_file(const char* from, const char* to);
int copy_all(const char* from, const char* to); /* a file or a folder */
int same_content(const char* a, const char* b);
char* read_text(const char* path, size_t most, size_t* size); /* free() it; NULL when it is not there or larger */

/* Every file below a folder, junk left out. `use` gets the path from there; other than 0 ends the walk. */
typedef int (*FileUse)(void* to, const char* path, long long size);
int walk(const char* folder, int depth, FileUse use, void* to);

typedef struct
{
    char** items;
    int count;
} Names;
int names_add(Names* names, const char* name);
int names_have(const Names* names, const char* name);
void names_free(Names* names);
void names_of(Names* names, const char* folder); /* what is in a folder, junk left out, in order */

/* ---- sha256.c ---- */
typedef struct
{
    uint32_t state[8];
    uint64_t size;
    uint8_t block[64];
} Sha256;
typedef uint8_t Hash[32];
void sha256_start(Sha256* s);
void sha256_add(Sha256* s, const void* data, size_t size);
void sha256_end(Sha256* s, Hash hash);
#define HASH_TEXT 65
void text_hash(char* to, const char* text, size_t size); /* HASH_TEXT characters */

/* ---- zip.c ---- */
typedef struct
{
    char* path;
    long long size, packed, at;
    unsigned crc;
    int method;
} ZipFile;
typedef struct
{
    int fd;
    ZipFile* files; /* folders and junk left out */
    int count;
} Zip;
int zip_open(Zip* zip, const char* path); /* 0, else -1 with a reason in zip_error() */
int zip_read(const Zip* zip, const ZipFile* file, int (*use)(void* to, const void* data, size_t size), void* to);
const char* zip_error(void);
void zip_close(Zip* zip);

/* ---- package.c: package.txt, docs/release-zip.md ---- */
typedef enum
{
    APP,
    PLUGIN,
    SAMPLES
} PackageType;
typedef enum
{
    PLACE_NONE,    /* not allowed there */
    PLACE_APP,     /* app/...: the program's folder */
    PLACE_PLUGIN,  /* plugins/...: Plugins */
    PLACE_SAMPLE,  /* samples/... */
    PLACE_MENU,    /* autoexec.bin */
    PLACE_TEXT     /* a text for the computer: not installed */
} Place;
typedef struct
{
    char* path;       /* in the package */
    const char* rest; /* in its place: `path` without app/, plugins/ or samples/ */
    long long size;
    Hash hash;
    Place place;
} PackageFile;
typedef struct
{
    char* name; /* the plug-in's file name then */
    Hash hash;
    int file; /* the one that replaces it */
} EarlierFile;
typedef struct
{
    PackageType type;
    char id[33], name[64], version[25], launcher[33];
    int launcher_version;
    PackageFile* files;
    int count;
    EarlierFile* earlier;
    int earlier_count;
    int listed; /* 0: made from a ZIP that has no package.txt */
} Package;
int package_parse(Package* package, char* text); /* 0, else -1 with a reason in package_error() */
int package_from_zip(Package* package, const Zip* zip); /* an older ZIP with no list: 0, or -1 when it is no program or plug-in */
const char* package_error(void);
void package_free(Package* package);
int good_id(const char* id);
int good_path(const char* path);

/* ---- updates.c ---- */
typedef struct
{
    const char* stick;
    Progress progress;
    char what[128];         /* "Installing DriftOS 0.0.8" */
    long long done, total;
} Work;
void work_add(Work* work, size_t bytes);
int hash_file(const char* path, Hash hash, Work* work);

/* ---- plan.c ---- */
typedef struct
{
    const char* stick;
    Path root;    /* where the checked files are, from the stick's top; "" is the top itself */
    Path source;  /* what the user put there, to delete at the end; "" when the files were at the stick's top */
    const Package* package;
    char label[96]; /* "DriftOS 0.0.8" */
} Checked;
int plan_package(const Checked* checked);
int plan_samples(const Checked* checked, const char* folder, const char* name); /* `folder` becomes Samples/`name` */
int plan_older_settings(const char* stick); /* settings from where DriftOS 0.0.7 and before had them */

/* ---- apply.c ---- */
int path_is_inside(const char* path); /* for a path of a plan: it never leads out of the stick */
int plan_waits(const char* stick);
int plan_apply(const char* stick, Notes* notes); /* 0 done, -1 not finished: the next start goes on */

/* ---- tidy.c ---- */
void tidy_manuals(const char* stick);
#endif
