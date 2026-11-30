/**
 * Memory-backed WAD file class.
 *
 * The module preloads the WAD into a shoot-pool buffer and exposes the
 * cacheable alias here.  No per-lump card I/O is needed during play.
 */

#include <string.h>

#include "doomtype.h"
#include "w_file.h"
#include "z_zone.h"

extern byte *dg_wad_data;
extern unsigned int dg_wad_size;

extern wad_file_class_t stdc_wad_file;

static wad_file_t *W_Mem_OpenFile(char *path)
{
    wad_file_t *result;

    (void)path;
    if (!dg_wad_data || !dg_wad_size)
        return NULL;

    result = Z_Malloc(sizeof(wad_file_t), PU_STATIC, 0);
    result->file_class = &stdc_wad_file;
    result->mapped = dg_wad_data;
    result->length = dg_wad_size;

    return result;
}

static void W_Mem_CloseFile(wad_file_t *wad)
{
    Z_Free(wad);
}

static size_t W_Mem_Read(wad_file_t *wad, unsigned int offset,
                         void *buffer, size_t buffer_len)
{
    if (!wad || !buffer || offset >= wad->length)
        return 0;

    if (buffer_len > wad->length - offset)
        buffer_len = wad->length - offset;

    memcpy(buffer, (byte*)wad->mapped + offset, buffer_len);
    return buffer_len;
}

wad_file_class_t stdc_wad_file =
{
    W_Mem_OpenFile,
    W_Mem_CloseFile,
    W_Mem_Read,
};
