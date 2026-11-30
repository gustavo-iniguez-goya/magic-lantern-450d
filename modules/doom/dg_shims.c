/**
 * Minimal C library shims for doomgeneric on the 450D.
 *
 * The module is linked against ML's exported symbols.  Doom needs a few
 * libc calls that ML does not export, plus a fake stdio layer: the WAD is
 * read through w_file_mem.c, configuration files are not used, and errors
 * are sent to the DryOS debug log.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <setjmp.h>
#include <stdint.h>

#include <fio-ml.h>

#include "dg_log.h"
#include "dg_format.h"

extern jmp_buf dg_exit_jmp;
extern char dg_last_error[256];
extern void DryosDebugMsg(int level, int msg, const char *fmt, ...);

#undef stdin
#undef stdout
#undef stderr
#undef feof
#undef ferror
#undef clearerr
#undef fgetc
#undef fputc
#undef ungetc
#undef abs
#undef isprint

FILE *stdin  = (FILE*)0;
FILE *stdout = (FILE*)1;
FILE *stderr = (FILE*)2;

/* Only savegame files are backed by the card.  Everything else keeps the
 * old stub behaviour (the WAD is served from memory). */
static int dg_is_savegame(const char *path)
{
    size_t n;

    if (!path)
        return 0;

    n = strlen(path);
    return n >= 4 && !strcasecmp(path + n - 4, ".dsg");
}

static int dg_is_real_stream(FILE *f)
{
    return (uintptr_t)f > 2;
}

/* Savegames are written one byte at a time by p_saveg.c, so a direct
 * FIO_WriteFile per byte would make saving unusably slow.  Keep a small
 * stdio-style buffer per open savegame stream. */
#define DG_STREAM_BUFSIZE 1024

typedef struct
{
    FILE *fio;
    int writing;
    int error;
    int eof;
    long pos;
    int buf_len;
    int buf_pos;
    unsigned char buf[DG_STREAM_BUFSIZE];
} dg_stream_t;

static int dg_stream_flush(dg_stream_t *s)
{
    int n;

    if (!s->writing || s->buf_len == 0)
    {
        s->buf_len = 0;
        s->buf_pos = 0;
        return 0;
    }

    n = FIO_WriteFile(s->fio, s->buf, s->buf_len);
    if (n != s->buf_len)
    {
        s->error = 1;
        s->buf_len = 0;
        s->buf_pos = 0;
        return -1;
    }

    s->buf_len = 0;
    s->buf_pos = 0;
    return 0;
}

FILE *fopen(const char *path, const char *mode)
{
    if (!path) return NULL;

    if (dg_is_savegame(path))
    {
        dg_stream_t *s;
        FILE *fio;
        int reading = mode && mode[0] == 'r';

        fio = reading ? FIO_OpenFile(path, O_RDONLY)
                      : FIO_CreateFile(path);

        if (!fio)
            return NULL;

        s = malloc(sizeof(*s));
        if (!s)
        {
            FIO_CloseFile(fio);
            return NULL;
        }

        memset(s, 0, sizeof(*s));
        s->fio = fio;
        s->writing = !reading;

        return (FILE *)s;
    }

    /* The engine only needs to see that an IWAD path exists; the actual
     * data is served by w_file_mem.c from the preloaded buffer. */
    size_t n = strlen(path);
    if (n >= 4 &&
        (!strcasecmp(path + n - 4, ".wad")))
    {
        return (FILE*)1;
    }

    return NULL;
}

int fclose(FILE *f)
{
    dg_stream_t *s;
    int rc = 0;

    if (!dg_is_real_stream(f))
        return 0;

    s = (dg_stream_t *)f;

    if (dg_stream_flush(s) < 0)
        rc = EOF;

    FIO_CloseFile(s->fio);
    free((void *)f);

    return rc;
}

size_t fread(void *ptr, size_t size, size_t count, FILE *f)
{
    dg_stream_t *s;
    size_t total;
    size_t done = 0;
    unsigned char *p = ptr;

    if (!dg_is_real_stream(f) || !ptr || !size || !count)
        return 0;

    s = (dg_stream_t *)f;
    if (s->writing || s->error)
        return 0;

    total = size * count;

    while (done < total)
    {
        int avail;
        int need;
        int n;

        if (s->buf_pos >= s->buf_len)
        {
            int want = DG_STREAM_BUFSIZE;

            if (total - done < (size_t)want)
                want = (int)(total - done);

            n = FIO_ReadFile(s->fio, s->buf, want);
            if (n <= 0)
            {
                s->eof = 1;
                break;
            }

            s->buf_len = n;
            s->buf_pos = 0;
        }

        avail = s->buf_len - s->buf_pos;
        need = (int)(total - done);
        n = avail < need ? avail : need;

        memcpy(p + done, s->buf + s->buf_pos, n);
        s->buf_pos += n;
        s->pos += n;
        done += n;
    }

    if (size == 1)
        return done;

    return done / size;
}

size_t fwrite(const void *ptr, size_t size, size_t count, FILE *f)
{
    dg_stream_t *s;
    size_t total;
    size_t done = 0;
    const unsigned char *p = ptr;

    if (!dg_is_real_stream(f) || !ptr || !size || !count)
        return 0;

    s = (dg_stream_t *)f;
    if (!s->writing || s->error)
        return 0;

    total = size * count;

    while (done < total)
    {
        int space = DG_STREAM_BUFSIZE - s->buf_len;
        size_t need = total - done;
        int n = need < (size_t)space ? (int)need : space;

        memcpy(s->buf + s->buf_len, p + done, n);
        s->buf_len += n;
        s->pos += n;
        done += n;

        if (s->buf_len == DG_STREAM_BUFSIZE && dg_stream_flush(s) < 0)
            break;
    }

    if (size == 1)
        return done;

    return done / size;
}

int fseek(FILE *f, long offset, int whence)
{
    dg_stream_t *s;
    int64_t target;
    int64_t got;

    if (!dg_is_real_stream(f))
        return -1;

    s = (dg_stream_t *)f;

    if (dg_stream_flush(s) < 0)
        return -1;

    switch (whence)
    {
        case SEEK_SET:
            target = offset;
            break;

        case SEEK_CUR:
            target = s->pos + offset;
            break;

        case SEEK_END:
            got = FIO_SeekSkipFile(s->fio, 0, SEEK_END);
            if (got < 0)
                return -1;
            target = got + offset;
            break;

        default:
            return -1;
    }

    if (target < 0)
        return -1;

    got = FIO_SeekSkipFile(s->fio, target, SEEK_SET);
    if (got < 0)
        return -1;

    s->pos = (long)got;
    s->buf_len = 0;
    s->buf_pos = 0;
    s->eof = 0;

    return 0;
}

long ftell(FILE *f)
{
    if (!dg_is_real_stream(f))
        return -1;

    return ((dg_stream_t *)f)->pos;
}

char *fgets(char *s, int size, FILE *f)
{
    (void)s; (void)size; (void)f;
    return NULL;
}

int fgetc(FILE *f)
{
    (void)f;
    return EOF;
}

int fputc(int c, FILE *f)
{
    (void)f;
    return c;
}

int ungetc(int c, FILE *f)
{
    (void)c; (void)f;
    return EOF;
}

int feof(FILE *f)
{
    (void)f;
    return 1;
}

int ferror(FILE *f)
{
    (void)f;
    return 0;
}

void clearerr(FILE *f)
{
    (void)f;
}

int fflush(FILE *f)
{
    (void)f;
    return 0;
}

int setvbuf(FILE *f, char *buf, int mode, size_t size)
{
    (void)f; (void)buf; (void)mode; (void)size;
    return 0;
}

int fputs(const char *s, FILE *f)
{
    (void)s; (void)f;
    return 0;
}

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    char buf[200];
    int n;

    (void)f;

    char fixed[256];
    if (dg_fix_format(fmt, fixed, sizeof(fixed)) > 0)
        fmt = fixed;

    n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    buf[sizeof(buf) - 1] = 0;
    if (n > 0)
    {
        strncpy(dg_last_error, buf, sizeof(dg_last_error) - 1);
        dg_last_error[sizeof(dg_last_error) - 1] = 0;
        DryosDebugMsg(0, 3, buf);
        printf("DOOM: %s\n", buf);
        dg_logf("engine: %s", buf);
    }
    return n;
}

int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

int sscanf(const char *s, const char *fmt, ...)
{
    (void)s; (void)fmt;
    return 0;
}

int fscanf(FILE *f, const char *fmt, ...)
{
    (void)f; (void)fmt;
    return EOF;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    int n;
    char fixed[256];

    if (dg_fix_format(fmt, fixed, sizeof(fixed)) > 0)
        fmt = fixed;

    va_start(ap, fmt);
    n = vsnprintf(buf, 1023, fmt, ap);
    va_end(ap);
    return n;
}

int snprintf(char *buf, size_t len, const char *fmt, ...)
{
    va_list ap;
    int n;
    char fixed[256];

    if (dg_fix_format(fmt, fixed, sizeof(fixed)) > 0)
        fmt = fixed;

    va_start(ap, fmt);
    n = vsnprintf(buf, len ? len - 1 : 0, fmt, ap);
    va_end(ap);

    if (len)
        buf[len - 1] = 0;

    return n;
}

int system(const char *cmd)
{
    (void)cmd;
    return -1;
}

char *getenv(const char *name)
{
    (void)name;
    return NULL;
}

int remove(const char *path)
{
    if (!dg_is_savegame(path))
        return -1;

    return FIO_RemoveFile(path);
}

int rename(const char *oldpath, const char *newpath)
{
    if (!dg_is_savegame(oldpath) || !dg_is_savegame(newpath))
        return -1;

    return FIO_RenameFile((char *)oldpath, (char *)newpath);
}

int isprint(int c)
{
    return c >= 32 && c < 127;
}

int isalnum(int c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isgraph(int c) { return c > 32 && c < 127; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int ispunct(int c) { return c > 32 && c < 127 && !isalnum(c); }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c; }
int toupper(int c) { return (c >= 'a' && c <= 'z') ? c - ('a' - 'A') : c; }

int putchar(int c)
{
    (void)c;
    return c;
}

char *strstr(const char *haystack, const char *needle)
{
    if (!*needle) return (char*)haystack;

    for (; *haystack; haystack++)
    {
        const char *h = haystack;
        const char *n = needle;
        while (*h && *n && *h == *n) { h++; n++; }
        if (!*n) return (char*)haystack;
    }

    return NULL;
}

void *calloc(size_t nmemb, size_t size)
{
    size_t len = nmemb * size;
    if (size && len / size != nmemb) return NULL;
    void *p = __mem_malloc(len, 0, __FILE__, __LINE__);
    if (p) memset(p, 0, len);
    return p;
}

char *strdup(const char *s)
{
    size_t len = strlen(s) + 1;
    char *p = __mem_malloc(len, 0, __FILE__, __LINE__);
    if (p) memcpy(p, s, len);
    return p;
}

int mkdir(const char *path, int mode)
{
    (void)path; (void)mode;
    return -1;
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    while (n--)
    {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
        if (!ca) return 0;
    }
    return 0;
}

int abs(int x)
{
    return x < 0 ? -x : x;
}

double fabs(double x)
{
    return x < 0 ? -x : x;
}

double atof(const char *s)
{
    double v = 0;
    int sign = 1;
    int frac = 0;
    double scale = 1;

    while (*s == ' ' || *s == '\t' || *s == '\n') s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;

    while (*s >= '0' && *s <= '9')
    {
        v = v * 10 + (*s - '0');
        s++;
    }

    if (*s == '.')
    {
        s++;
        while (*s >= '0' && *s <= '9')
        {
            scale /= 10;
            v += (*s - '0') * scale;
            frac = 1;
            s++;
        }
    }

    (void)frac;
    return sign * v;
}

long strtol(const char *s, char **end, int base)
{
    long v = 0;
    int sign = 1;

    while (*s == ' ' || *s == '\t' || *s == '\n') s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;

    if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (base == 0)
    {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0') { base = 8; s++; }
        else base = 10;
    }

    while (*s)
    {
        int c = (unsigned char)*s;
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d;
        s++;
    }

    if (end) *end = (char*)s;
    return sign * v;
}

void exit(int code)
{
    longjmp(dg_exit_jmp, code ? code : 1);
    __builtin_unreachable();
}
