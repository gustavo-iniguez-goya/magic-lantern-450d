/*
 * Path-length validation for the 450D CFS/FSU layer.
 *
 * Canon's FSU path parser (ROM1 0xFFCEB698) rejects any path component longer
 * than 20 characters and any full path longer than 254 characters, returning
 * CFS error 0x1000000c.  It is NOT an 8.3 limit: PANO_0001.TXT (13) works,
 * while video_25_native_000001.avi (26) does not.
 *
 * fio-ml.c checks every created file through this helper when
 * CONFIG_FIO_PATH_LIMITS_450D is set, so a bad name fails with a clear [FIO]
 * message instead of the opaque CFS error.
 */

#include "dryos.h"
#include "string.h"
#include "fio-ml.h"

#define FIO_PATH_MAX_COMPONENT 20
#define FIO_PATH_MAX_TOTAL     254

int fio_path_is_valid(const char *path)
{
    if (!path || !path[0])
        return 0;

    if ((int)strlen(path) > FIO_PATH_MAX_TOTAL)
        return 0;

    const char *p = path;
    while (*p)
    {
        while (*p == '/' || *p == '\\')
            p++;

        const char *start = p;
        while (*p && *p != '/' && *p != '\\')
            p++;

        int len = (int)(p - start);
        if (len > FIO_PATH_MAX_COMPONENT)
            return 0;
    }

    return 1;
}
