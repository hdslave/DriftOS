/* Reads ZIP files: stored and deflated, up to 2 GB, as macOS, Windows, Python and zip make them. Everything in a ZIP is
 * checked before it is used, because anybody may have made it. DriftOS, AGPL-3.0-only. */
#include "install.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define MOST_FILES 20000
#define END_SIZE 22
#define ENTRY_SIZE 46
#define LOCAL_SIZE 30
#define CUT_OFF "was not copied completely. Copy it to updates again."

static const char* error = "";

const char* zip_error(void)
{
    return error;
}

static unsigned u16(const uint8_t* p)
{
    return (unsigned) p[0] | (unsigned) p[1] << 8;
}
static unsigned u32(const uint8_t* p)
{
    return u16(p) | u16(p + 2) << 16;
}

static int read_at(int fd, long long at, void* to, size_t size)
{
    char* p = to;
    while (size)
    {
        const ssize_t n = pread(fd, p, size, (off_t) at);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n, at += n, size -= (size_t) n;
    }
    return 0;
}

static int refuse(Zip* zip, const char* why)
{
    zip_close(zip);
    error = why;
    return -1;
}

/* The path of an entry, or NULL for a folder and for what the computer added. Windows' own old ZIPs have backslashes. */
static char* entry_path(const uint8_t* name, unsigned size)
{
    char* path = malloc(size + 1);
    if (! path)
        return NULL;
    memcpy(path, name, size);
    path[size] = 0;
    for (char* p = path; *p; p++)
        if (*p == '\\')
            *p = '/';
    int junk = ! size || strlen(path) != size || path[size - 1] == '/';
    for (char *part = path, *slash; ! junk && part; part = slash ? slash + 1 : NULL)
    {
        slash = strchr(part, '/');
        if (slash)
            *slash = 0;
        junk = is_junk(part);
        if (slash)
            *slash = '/';
    }
    if (! junk)
        return path;
    free(path);
    return NULL;
}

int zip_open(Zip* zip, const char* path)
{
    static uint8_t tail[65536 + END_SIZE];
    struct stat st;
    zip->files = NULL, zip->count = 0;
    zip->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (zip->fd < 0 || fstat(zip->fd, &st) != 0)
        return refuse(zip, "cannot be read.");
    const long long size = (long long) st.st_size;
    if (size >= 1LL << 31)
        return refuse(zip, "is larger than 2 GB, which this menu cannot open.");
    const size_t looked = size < (long long) sizeof tail ? (size_t) size : sizeof tail;
    if (size < END_SIZE || read_at(zip->fd, size - (long long) looked, tail, looked) != 0)
        return refuse(zip, CUT_OFF);
    long end = (long) looked - END_SIZE; /* the table of contents is at the end */
    while (end >= 0 && ! (u32(tail + end) == 0x06054b50 && u16(tail + end + 20) == looked - (size_t) end - END_SIZE))
        end--;
    if (end < 0)
        return refuse(zip, CUT_OFF);
    const unsigned count = u16(tail + end + 10);
    const long long table_size = u32(tail + end + 12), table_at = u32(tail + end + 16);
    if (count == 0xffff || table_at == 0xffffffffLL || count > MOST_FILES)
        return refuse(zip, "holds too many files for this menu.");
    if (table_at + table_size > size || table_size > 16 * 1024 * 1024)
        return refuse(zip, "is damaged.");

    uint8_t* table = malloc((size_t) table_size + 1);
    zip->files = calloc((size_t) count + 1, sizeof *zip->files);
    if (! table || ! zip->files || read_at(zip->fd, table_at, table, (size_t) table_size) != 0)
    {
        free(table);
        return refuse(zip, "is damaged.");
    }
    Sha256 sum;
    sha256_start(&sum);
    sha256_add(&sum, table, (size_t) table_size);
    sha256_end(&sum, zip->table);
    zip->bytes = size;
    const char* why = NULL;
    long long at = 0;
    for (unsigned i = 0; i < count && ! why; i++)
    {
        const uint8_t* e = table + at;
        if (at + ENTRY_SIZE > table_size || u32(e) != 0x02014b50 || at + ENTRY_SIZE + u16(e + 28) > table_size)
        {
            why = "is damaged.";
            break;
        }
        ZipFile* file = &zip->files[zip->count];
        const unsigned name_size = u16(e + 28);
        file->method = (int) u16(e + 10), file->crc = u32(e + 16), file->packed = u32(e + 20), file->size = u32(e + 24);
        file->at = u32(e + 42);
        file->path = entry_path(e + ENTRY_SIZE, name_size);
        at += ENTRY_SIZE + name_size + u16(e + 30) + u16(e + 32);
        if (! file->path)
            continue;
        zip->count++;
        if (u16(e + 8) & 1)
            why = "is locked with a password.";
        else if ((file->method != 0 && file->method != 8) || (file->method == 0 && file->packed != file->size))
            why = "is packed in a way this menu cannot open.";
        else if (file->size >= 1LL << 31 || file->packed > size || file->at + LOCAL_SIZE > size)
            why = "is damaged.";
        else if ((u32(e + 38) >> 16 & 0170000) == 0120000)
            why = "holds links, which a stick cannot have.";
    }
    /* The count has 16 bits: with 65,537 files it says one */
    if (! why && at != table_size)
        why = at + 4 <= table_size && u32(table + at) == 0x02014b50 ? "holds too many files for this menu." : "is damaged.";
    free(table);
    return why ? refuse(zip, why) : 0;
}

int zip_read(const Zip* zip, const ZipFile* file, int (*use)(void* to, const void* data, size_t size), void* to)
{
    static uint8_t in[128 * 1024], out[256 * 1024];
    uint8_t head[LOCAL_SIZE];
    error = "is damaged.";
    if (read_at(zip->fd, file->at, head, sizeof head) != 0 || u32(head) != 0x04034b50)
        return -1;
    long long at = file->at + LOCAL_SIZE + u16(head + 26) + u16(head + 28), packed = file->packed, size = 0;
    uLong crc = crc32(0, NULL, 0);
    z_stream z;
    int state = Z_OK;
    memset(&z, 0, sizeof z);
    if (file->method == 8 && inflateInit2(&z, -MAX_WBITS) != Z_OK)
        return -1;
    while (packed > 0 && state == Z_OK)
    {
        const size_t n = packed < (long long) sizeof in ? (size_t) packed : sizeof in;
        if (read_at(zip->fd, at, in, n) != 0)
            break;
        at += (long long) n, packed -= (long long) n;
        z.next_in = in, z.avail_in = (uInt) n;
        do
        {
            const uint8_t* data = in;
            size_t got = n;
            if (file->method == 8)
            {
                z.next_out = out, z.avail_out = sizeof out;
                state = inflate(&z, Z_NO_FLUSH);
                if (state == Z_BUF_ERROR)
                    state = Z_OK;
                data = out, got = sizeof out - z.avail_out;
            }
            size += (long long) got;
            if ((state != Z_OK && state != Z_STREAM_END) || size > file->size)
                state = Z_DATA_ERROR;
            else
            {
                crc = crc32(crc, data, (uInt) got);
                if (got && use(to, data, got) != 0)
                    state = Z_ERRNO, error = "could not be written to the stick.";
            }
        } while (state == Z_OK && file->method == 8 && z.avail_out == 0);
    }
    if (file->method == 8)
        (void) inflateEnd(&z);
    if (state == Z_ERRNO || size != file->size || crc != file->crc || (file->method == 8 && size && state != Z_STREAM_END))
        return -1;
    error = "";
    return 0;
}

void zip_close(Zip* zip)
{
    for (int i = 0; i < zip->count; i++)
        free(zip->files[i].path);
    free(zip->files);
    if (zip->fd >= 0)
        close(zip->fd);
    zip->files = NULL, zip->count = 0, zip->fd = -1;
}

int file_sum(const char* path, long long* bytes, char* sum)
{
    Zip zip;
    Hash hash;
    struct stat st;
    if (stat(path, &st) != 0 || ! S_ISREG(st.st_mode))
        return -1;
    *bytes = (long long) st.st_size;
    if (ends_with(path, ".zip") && zip_open(&zip, path) == 0) /* much faster than to read all of it */
        memcpy(hash, zip.table, sizeof hash), zip_close(&zip);
    else if (hash_file(path, hash, NULL) != 0)
        return -1;
    hash_text(sum, hash);
    return 0;
}
