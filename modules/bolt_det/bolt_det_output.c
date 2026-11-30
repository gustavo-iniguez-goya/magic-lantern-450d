/* Safe copy/move output, destination naming and card log. */

#include "bolt_det.h"

static unsigned char* bolt_copy_buf;
static char bolt_output_dir[BOLT_MAX_PATH];

/* The 450D FSU rejects any path component longer than 20 characters.  A
 * folder-prefixed name such as "100CANON_IMG_8013.JPG" is already 21, so the
 * old code could never create a destination even though the source was read
 * correctly.  Also reject characters that FAT cannot store, which keeps a
 * broken Canon prefix like ".*s" out of the destination path. */
static int bolt_valid_component(const char* name)
{
    if (!name || !name[0])
        return 0;

    int len = 0;

    for (const char* p = name; *p; p++, len++)
    {
        unsigned char c = (unsigned char)*p;

        if (len >= BOLT_MAX_NAME_COMPONENT)
            return 0;
        if (c < 0x20 || c == 0x7f ||
            c == '\\' || c == '/' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return 0;
    }

    return 1;
}

static int bolt_make_output_path(const char* base, int suffix, const char* ext,
                                 char* out, int len)
{
    if (!base || !base[0] || !ext || !ext[0] || !out || len <= 0 ||
        !bolt_output_dir[0])
        return 0;

    char name[BOLT_MAX_DEST_NAME];
    int n;

    if (suffix > 0)
        n = snprintf(name, sizeof(name), "%s_%d.%s", base, suffix, ext);
    else
        n = snprintf(name, sizeof(name), "%s.%s", base, ext);

    if (n < 0 || n >= (int)sizeof(name) || !bolt_valid_component(name))
        return 0;

    int written = snprintf(out, len, "%s/%s", bolt_output_dir, name);
    if (written < 0 || written >= len)
        return 0;

    return 1;
}

static void bolt_dest_name(const char* folder, const char* src_name,
                           int suffix, const char* ext,
                           char* out, int len)
{
    if (!out || len <= 0)
        return;

    out[0] = 0;

    if (!src_name || !src_name[0] || !ext || !ext[0] ||
        !bolt_output_dir[0])
        return;

    const char* dot = strrchr(src_name, '.');
    int base_len = dot ? (int)(dot - src_name) : (int)strlen(src_name);

    /* Refuse silently truncated names instead of creating a wrong file. */
    if (base_len <= 0 || base_len >= BOLT_MAX_DEST_NAME)
        return;

    /* Do not use "%.*s" here: Canon's vsnprintf on this port does not
     * implement the '*' precision and emits the literal ".*s" instead. */
    char src_base[BOLT_MAX_DEST_NAME];
    if (base_len >= (int)sizeof(src_base))
        return;

    memcpy(src_base, src_name, base_len);
    src_base[base_len] = 0;

    /* Prefer the folder-qualified name to avoid collisions between
     * 100CANON and 101CANON.  Fall back to the original name when the
     * folder prefix would exceed the 20-character component limit. */
    if (folder && folder[0])
    {
        char prefixed[BOLT_MAX_DEST_NAME];
        int n = snprintf(prefixed, sizeof(prefixed), "%s_%s",
                         folder, src_base);

        if (n > 0 && n < (int)sizeof(prefixed) &&
            bolt_make_output_path(prefixed, suffix, ext, out, len))
            return;
    }

    if (!bolt_make_output_path(src_base, suffix, ext, out, len))
        out[0] = 0;
}

static int bolt_copy_file(const char* src, const char* dst)
{
    if (!src || !dst || !src[0] || !dst[0] || !bolt_copy_buf)
        return BOLT_OUT_ERR_INVALID;

    if (!bolt_wait_menu_closed())
        return BOLT_OUT_ERR_ABORTED;

    uint32_t size = 0;
    if (FIO_GetFileSize(src, &size) != 0)
        return BOLT_OUT_ERR_FILE_SIZE;

    /* A zero-length file is either still being created or corrupt.  Never
     * copy it as "success", and never let Move remove it afterwards. */
    if (size == 0)
        return BOLT_OUT_ERR_EMPTY_SRC;

    FILE* in = FIO_OpenFile(src, O_RDONLY | O_SYNC);
    if (!in)
        return BOLT_OUT_ERR_OPEN_SRC;

    FILE* out = FIO_CreateFile(dst);
    if (!out)
    {
        FIO_CloseFile(in);
        return BOLT_OUT_ERR_CREATE_DST;
    }

    uint32_t left = size;
    int ok = 1;

    while (left > 0)
    {
        uint32_t want = left > BOLT_COPY_BUF_SIZE ? BOLT_COPY_BUF_SIZE : left;
        int r = FIO_ReadFile(in, bolt_copy_buf, want);

        if (r <= 0 || (uint32_t)r > want)
        {
            ok = 0;
            break;
        }

        int w = FIO_WriteFile(out, bolt_copy_buf, r);
        if (w != r)
        {
            ok = 0;
            break;
        }

        left -= (uint32_t)r;

        if (bolt_shutdown || bolt_cancel)
        {
            ok = 0;
            break;
        }
    }

    FIO_CloseFile(in);
    FIO_CloseFile(out);

    if (ok)
    {
        /* The source must not have grown while it was being copied; Canon
         * may still be flushing a RAW/JPEG when a scan starts. */
        uint32_t source_now = 0;
        if (FIO_GetFileSize(src, &source_now) != 0 || source_now != size)
            ok = 0;
    }

    if (ok)
    {
        uint32_t written = 0;
        if (FIO_GetFileSize(dst, &written) != 0 || written != size)
            ok = 0;
    }

    if (!ok)
    {
        FIO_RemoveFile(dst);
        return BOLT_OUT_ERR_COPY;
    }

    return 0;
}

static int bolt_make_raw_path(const char* jpg, char* out, int len)
{
    if (!jpg || !out || len <= 0)
        return 0;

    int n = snprintf(out, len, "%s", jpg);
    if (n < 0 || n >= len)
        return 0;

    char* dot = strrchr(out, '.');
    if (!dot)
        return 0;

    if ((int)(dot - out) + 4 >= len)
        return 0;

    strcpy(dot, ".CR2");
    return 1;
}

/* is_dir() uses FIO_FindFirstEx() on the directory itself.  On this port that
 * can report an error for an existing but empty directory, so check the
 * parent directory entries instead. */
static int bolt_dir_exists(const char* path)
{
    if (!path || !path[0])
        return 0;

    if (!bolt_wait_menu_closed() || bolt_shutdown)
        return 0;

    const char* slash = strrchr(path, '/');
    if (!slash || !slash[1])
        return 0;

    char parent[BOLT_MAX_PATH];
    int plen = (int)(slash - path);

    if (plen == 2 && path[1] == ':')
    {
        int n = snprintf(parent, sizeof(parent), "%c:/", path[0]);
        if (n < 0 || n >= (int)sizeof(parent))
            return 0;
    }
    else
    {
        if (plen <= 0 || plen >= (int)sizeof(parent))
            return 0;
        memcpy(parent, path, plen);
        parent[plen] = 0;
    }

    const char* name = slash + 1;

    struct fio_file file;
    struct fio_dirent* dirent = FIO_FindFirstEx(parent, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    int found = 0;

    do
    {
        file.name[sizeof(file.name) - 1] = 0;

        if ((file.mode & ATTR_DIRECTORY) &&
            strcasecmp(file.name, name) == 0)
        {
            found = 1;
            break;
        }
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);
    return found;
}

static int bolt_make_dir(const char* path)
{
    if (!path || !path[0])
        return 0;

    if (bolt_dir_exists(path))
        return 1;

    if (!bolt_wait_menu_closed() || bolt_shutdown)
        return 0;

    int rc = FIO_CreateDirectory(path);
    if (rc == 0 || bolt_dir_exists(path))
        return 1;

    /* FIO_CreateDirectory() is not recursive.  Create the parent first, then
     * retry the requested directory once. */
    const char* slash = strrchr(path, '/');
    if (!slash || !slash[1])
        return 0;

    int plen = (int)(slash - path);
    if (plen <= 0 || plen >= BOLT_MAX_PATH)
        return 0;

    if (plen == 2 && path[1] == ':')
        return 0;               /* drive root always exists */

    char parent[BOLT_MAX_PATH];
    memcpy(parent, path, plen);
    parent[plen] = 0;

    if (!bolt_make_dir(parent))
        return 0;

    rc = FIO_CreateDirectory(path);
    return (rc == 0 || bolt_dir_exists(path));
}

const char* bolt_output_current_dir(void)
{
    return bolt_output_dir;
}

/* Report-only mode writes the accepted paths to B:/DCIM/BOLT_DET.TXT. */
static char bolt_report_path[BOLT_MAX_PATH];

static int bolt_report_append(const char* text, int len)
{
    if (!bolt_report_path[0] || !text || len <= 0)
        return 0;

    if (!bolt_wait_menu_closed() || bolt_shutdown || bolt_cancel)
        return 0;

    FILE* f = FIO_CreateFileOrAppend(bolt_report_path);
    if (!f)
        return 0;

    int ok = (FIO_WriteFile(f, text, len) == len);
    FIO_CloseFile(f);
    return ok;
}

int bolt_report_begin(void)
{
    bolt_report_path[0] = 0;

    if (!bolt_wait_menu_closed() || bolt_shutdown || bolt_cancel)
        return 0;

    int p = snprintf(bolt_report_path, sizeof(bolt_report_path),
                     "%s:/DCIM/BOLT_DET.TXT", bolt_drive_letter());
    if (p < 0 || p >= (int)sizeof(bolt_report_path))
    {
        bolt_report_path[0] = 0;
        return 0;
    }

    FILE* f = FIO_CreateFile(bolt_report_path);       /* truncate/create */
    if (!f)
    {
        BOLT_TRACE("cannot create %s", bolt_report_path);
        bolt_report_path[0] = 0;
        return 0;
    }

    const char* hdr = "BoltDet detections\n";
    FIO_WriteFile(f, hdr, strlen(hdr));
    FIO_CloseFile(f);

    BOLT_TRACE("report file: %s", bolt_report_path);
    return 1;
}

void bolt_report_frame(const char* path)
{
    if (!path || !path[0])
        return;

    int len = strlen(path);
    if (len <= 0 || len > 200)
        return;

    char line[224];
    int n = snprintf(line, sizeof(line), "%s\n", path);
    if (n > 0 && n < (int)sizeof(line))
        bolt_report_append(line, n);
}

void bolt_report_end(int found)
{
    char line[64];
    int n = snprintf(line, sizeof(line), "matches: %d\n", found);
    if (n > 0 && n < (int)sizeof(line))
        bolt_report_append(line, n);

    bolt_report_path[0] = 0;
}

int bolt_output_begin(void)
{
    bolt_output_dir[0] = 0;

    if (!bolt_wait_menu_closed() || bolt_shutdown)
        return 0;

    const char* drive = bolt_drive_letter();
    const char* tail;

    switch (bolt_det_dest)
    {
        case 1:  tail = "DCIM/LIGHTNING"; break;
        case 2:  tail = "ML/LIGHTNING"; break;
        default: tail = "DCIM"; break;
    }

    int dir_len = snprintf(bolt_output_dir, sizeof(bolt_output_dir),
                           "%s:/%s", drive, tail);
    if (dir_len < 0 || dir_len >= (int)sizeof(bolt_output_dir))
    {
        bolt_output_dir[0] = 0;
        return 0;
    }

    if (!bolt_make_dir(bolt_output_dir))
    {
        BOLT_TRACE("cannot create %s", bolt_output_dir);
        bolt_logf("cannot create %s", bolt_output_dir);
        return 0;               /* keep the path for the status row */
    }

    if (!bolt_copy_buf)
    {
        bolt_copy_buf = fio_malloc(BOLT_COPY_BUF_SIZE);
        if (!bolt_copy_buf)
        {
            BOLT_TRACE("cannot allocate copy buffer");
            bolt_logf("cannot allocate %d-byte copy buffer",
                      BOLT_COPY_BUF_SIZE);
            return 0;
        }
    }

    BOLT_TRACE("output ready: %s", bolt_output_dir);
    return 1;
}

void bolt_output_end(void)
{
    if (bolt_copy_buf)
    {
        fio_free(bolt_copy_buf);
        bolt_copy_buf = 0;
    }

    bolt_output_dir[0] = 0;
}

int bolt_output_frame(const bolt_frame_t* frame, int save_raw, int action)
{
    if (!frame || !frame->path[0] || !bolt_output_dir[0] || !bolt_copy_buf)
        return BOLT_OUT_ERR_INVALID;

    if (!bolt_wait_menu_closed() || bolt_shutdown || bolt_cancel)
        return BOLT_OUT_ERR_ABORTED;

    const char* slash = strrchr(frame->path, '/');
    const char* src_name = slash ? slash + 1 : frame->path;
    if (!src_name[0])
        return BOLT_OUT_ERR_INVALID;

    int main_is_raw = frame->is_raw;
    const char* main_ext = main_is_raw ? "CR2" : "JPG";

    char side_src[BOLT_MAX_PATH];
    int has_side = 0;

    side_src[0] = 0;

    if (!main_is_raw && save_raw)
    {
        if (bolt_make_raw_path(frame->path, side_src, sizeof(side_src)) &&
            is_file(side_src))
        {
            has_side = 1;
        }
        else
        {
            side_src[0] = 0;
            bolt_logf("%s: RAW missing, copying JPEG only", frame->path);
            BOLT_TRACE("RAW missing for %s", frame->path);
        }
    }

    char main_dst[BOLT_MAX_PATH];
    char side_dst[BOLT_MAX_PATH];

    main_dst[0] = 0;
    side_dst[0] = 0;

    int suffix = -1;
    int name_bad = 0;

    for (int s = 0; s <= BOLT_MAX_COLLISION; s++)
    {
        if (!bolt_wait_menu_closed())
            return BOLT_OUT_ERR_ABORTED;

        bolt_dest_name(frame->folder, src_name, s, main_ext,
                       main_dst, sizeof(main_dst));
        if (!main_dst[0])
        {
            if (s == 0)
                name_bad = 1;
            continue;
        }

        if (has_side)
        {
            bolt_dest_name(frame->folder, src_name, s, "CR2",
                           side_dst, sizeof(side_dst));
            if (!side_dst[0])
            {
                if (s == 0)
                    name_bad = 1;
                continue;
            }
        }

        if (!is_file(main_dst) && (!has_side || !is_file(side_dst)))
        {
            suffix = s;
            break;
        }
    }

    if (suffix < 0)
    {
        if (name_bad)
        {
            bolt_logf("%s: cannot build a valid destination name",
                      frame->path);
            BOLT_TRACE("invalid destination name for %s", frame->path);
        }
        else
        {
            bolt_logf("%s: no free destination name after %d tries",
                      frame->path, BOLT_MAX_COLLISION);
            BOLT_TRACE("destination collision limit for %s", frame->path);
        }
        return BOLT_OUT_ERR_NO_NAME;
    }

    int ok = 1;

    int rc = bolt_copy_file(frame->path, main_dst);
    if (rc != 0)
    {
        bolt_logf("%s -> %s: copy failed (%d)", frame->path, main_dst, rc);
        BOLT_TRACE("copy failed (%d): %s -> %s", rc, frame->path, main_dst);
        ok = 0;
    }
    else if (has_side)
    {
        rc = bolt_copy_file(side_src, side_dst);
        if (rc != 0)
        {
            bolt_logf("%s -> %s: RAW copy failed (%d)",
                      side_src, side_dst, rc);
            BOLT_TRACE("RAW copy failed (%d): %s -> %s",
                       rc, side_src, side_dst);
            ok = 0;
        }
    }

    if (!ok)
    {
        /* Never leave a half-pair behind: remove this frame's destinations.
         * The sources stay untouched, including in Move mode. */
        if (is_file(main_dst))
            FIO_RemoveFile(main_dst);
        if (has_side && is_file(side_dst))
            FIO_RemoveFile(side_dst);

        bolt_logf("%s: output aborted, sources kept", frame->path);
        return BOLT_OUT_ERR_WRITE;
    }

    if (main_is_raw)
        bolt_logf("%s -> %s: raw-only copy ok", frame->path, main_dst);
    else
        bolt_logf("%s -> %s%s: copy ok", frame->path,
                  main_dst, has_side ? " (+CR2)" : "");

    if (action == BOLT_ACTION_MOVE)
    {
        int failed = 0;

        if (!bolt_wait_menu_closed() || FIO_RemoveFile(frame->path) != 0)
            failed++;

        if (has_side &&
            (!bolt_wait_menu_closed() || FIO_RemoveFile(side_src) != 0))
            failed++;

        if (failed)
        {
            bolt_logf("%s: move: %d source file(s) not removed",
                      frame->path, failed);
            BOLT_TRACE("move: %d remove failures for %s",
                       failed, frame->path);
        }
    }

    return 0;
}
