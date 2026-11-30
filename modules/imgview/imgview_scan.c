/* DCIM scanning for imgview.
 *
 * The viewer walks the current Canon folder on demand: one scan to find the
 * newest file on entry, one scan per LEFT/RIGHT to find the adjacent name.
 * There is no path list, no frame cap and no recent-files configuration.
 */

#include <dryos.h>
#include <shoot.h>
#include <fio-ml.h>
#include <string.h>
#include <stdio.h>

#include "imgview.h"

static int imgview_ext_ok(const char* name)
{
    if (!name)
        return 0;

    int n = (int)strlen(name);
    if (n < 5 || name[n - 4] != '.')
        return 0;

    char a = name[n - 3];
    char b = name[n - 2];
    char c = name[n - 1];

    if ((a == 'j' || a == 'J') && (b == 'p' || b == 'P') &&
        (c == 'g' || c == 'G'))
        return 1;

    if ((a == 'c' || a == 'C') && (b == 'r' || b == 'R') &&
        (c == '2' || c == '2'))
        return 1;

    return 0;
}

static int imgview_is_canon_dir(const char* name)
{
    static const char suffix[] = "CANON";
    int n = name ? (int)strlen(name) : 0;

    if (n < (int)sizeof(suffix) - 1)
        return 0;

    const char* p = name + n - (sizeof(suffix) - 1);
    for (int i = 0; i < (int)sizeof(suffix) - 1; i++)
    {
        char a = p[i];
        char b = suffix[i];
        if (a >= 'a' && a <= 'z')
            a -= 'a' - 'A';
        if (a != b)
            return 0;
    }

    return 1;
}

int imgview_dir_of(const char* path, char* dir, int size)
{
    if (!path || !dir || size <= 0)
        return -1;

    int n = (int)strlen(path);
    int cut = -1;

    for (int i = n - 1; i >= 0; i--)
    {
        if (path[i] == '/')
        {
            cut = i;
            break;
        }
    }

    if (cut <= 0)
    {
        snprintf(dir, size, ".");
        return 0;
    }

    if (cut >= size)
        cut = size - 1;

    memcpy(dir, path, cut);
    dir[cut] = 0;
    return 0;
}

typedef void (*imgview_scan_visit_t)(const char* path, void* ctx);

/* Visit every JPEG/CR2 file directly inside dir.  Returns the number of
 * files seen, or -1 if the directory cannot be opened. */
static int imgview_scan_each(const char* dir, imgview_scan_visit_t visit,
                             void* ctx)
{
    if (!dir || !dir[0])
        return -1;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
        return -1;

    int count = 0;

    do
    {
        if (imgview_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;
        if (!imgview_ext_ok(file.name))
            continue;

        char path[IMGVIEW_MAX_PATH];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, file.name);
        if (n < 0 || n >= (int)sizeof(path))
            continue;

        count++;
        if (visit)
            visit(path, ctx);
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
    return count;
}

typedef struct
{
    char* out;
    int size;
    int found;
} imgview_newest_ctx_t;

static void imgview_newest_visit(const char* path, void* priv)
{
    imgview_newest_ctx_t* ctx = (imgview_newest_ctx_t*)priv;

    if (!ctx || !ctx->out || ctx->size <= 0)
        return;

    if (!ctx->found || strcmp(path, ctx->out) > 0)
    {
        snprintf(ctx->out, ctx->size, "%s", path);
        ctx->found = 1;
    }
}

int imgview_scan_newest(const char* dir, char* out, int size)
{
    imgview_newest_ctx_t ctx = { out, size, 0 };

    if (!out || size <= 0)
        return -1;

    if (imgview_scan_each(dir, imgview_newest_visit, &ctx) < 0)
        return -1;

    return ctx.found ? 1 : 0;
}

typedef struct
{
    const char* current;
    int delta;
    char* out;
    int size;
    int found;
} imgview_adjacent_ctx_t;

static void imgview_adjacent_visit(const char* path, void* priv)
{
    imgview_adjacent_ctx_t* ctx = (imgview_adjacent_ctx_t*)priv;

    if (!ctx || !ctx->current || !ctx->out || ctx->size <= 0)
        return;

    int cmp = strcmp(path, ctx->current);

    if (ctx->delta > 0)
    {
        if (cmp > 0 && (!ctx->found || strcmp(path, ctx->out) < 0))
        {
            snprintf(ctx->out, ctx->size, "%s", path);
            ctx->found = 1;
        }
    }
    else if (ctx->delta < 0)
    {
        if (cmp < 0 && (!ctx->found || strcmp(path, ctx->out) > 0))
        {
            snprintf(ctx->out, ctx->size, "%s", path);
            ctx->found = 1;
        }
    }
}

int imgview_scan_adjacent(const char* dir, const char* current, int delta,
                          char* out, int size)
{
    imgview_adjacent_ctx_t ctx = { current, delta, out, size, 0 };

    if (!current || !out || size <= 0 || delta == 0)
        return -1;

    if (imgview_scan_each(dir, imgview_adjacent_visit, &ctx) < 0)
        return -1;

    return ctx.found ? 1 : 0;
}

int imgview_scan_newest_canon(const char* dcim_root, char* out, int size)
{
    if (!dcim_root || !dcim_root[0] || !out || size <= 0)
        return -1;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(dcim_root, &file);
    if (IS_ERROR(dirent) || !dirent)
        return -1;

    int found = 0;

    do
    {
        if (imgview_shutdown)
            break;

        file.name[sizeof(file.name) - 1] = 0;

        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (!(file.mode & ATTR_DIRECTORY))
            continue;
        if (!imgview_is_canon_dir(file.name))
            continue;

        char sub[IMGVIEW_MAX_PATH];
        int n = snprintf(sub, sizeof(sub), "%s/%s", dcim_root, file.name);
        if (n < 0 || n >= (int)sizeof(sub))
            continue;

        char candidate[IMGVIEW_MAX_PATH];
        if (imgview_scan_newest(sub, candidate, sizeof(candidate)) > 0)
        {
            if (!found || strcmp(candidate, out) > 0)
            {
                snprintf(out, size, "%s", candidate);
                found = 1;
            }
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
    return found ? 1 : 0;
}
