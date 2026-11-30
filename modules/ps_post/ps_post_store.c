/* User style files in B:/ML/PSTYLES, extension PST. */

#include "ps_post.h"

#include <stdio.h>
#include <string.h>

#include <dryos.h>
#include <fio-ml.h>
#include <mem.h>
#include <property.h>

ps_style_t ps_user_styles[PS_MAX_USER_STYLES];
int ps_user_style_count;
int ps_style_load_skipped;

static char ps_user_names[PS_MAX_USER_STYLES][PS_NAME_LEN];
static char ps_user_codes[PS_MAX_USER_STYLES][PS_CODE_LEN];

static const char *ps_store_drive(void)
{
    struct card_info *card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

static int ps_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static char *ps_trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;

    char *e = s + strlen(s);
    while (e > s && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
        *--e = 0;

    return s;
}

static void ps_sanitize_code(char *dst, const char *src)
{
    int n = 0;

    while (src && *src && n < 4)
    {
        char c = *src++;
        if (c >= 'a' && c <= 'z')
            c -= 'a' - 'A';
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            dst[n++] = c;
    }

    dst[n] = 0;
}

static void ps_auto_name(char *name, int index)
{
    snprintf(name, PS_NAME_LEN, "Custom %02d", index + 1);
}

static void ps_auto_code(char *code, int index)
{
    snprintf(code, PS_CODE_LEN, "C%02d", index + 1);
}

static int ps_parse_one_int(const char **pp, int *out)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t')
        p++;

    int sign = 1;
    if (*p == '-')
    {
        sign = -1;
        p++;
    }
    else if (*p == '+')
    {
        p++;
    }

    if (*p < '0' || *p > '9')
        return 0;

    int v = 0;
    while (*p >= '0' && *p <= '9')
    {
        if (v < 100000)
        {
            v = v * 10 + (*p - '0');
            if (v > 100000)
                v = 100000;
        }
        p++;
    }

    *out = sign * v;
    *pp = p;
    return 1;
}

static int ps_parse_ints(const char *value, int *out, int count,
                         int min, int max)
{
    const char *p = value;

    for (int i = 0; i < count; i++)
    {
        int v = 0;
        if (!ps_parse_one_int(&p, &v))
            return 0;

        out[i] = ps_clampi(v, min, max);

        while (*p == ' ' || *p == '\t')
            p++;

        if (i + 1 < count)
        {
            if (*p != ',')
                return 0;
            p++;
        }
    }

    return 1;
}

static int ps_code_used(const char *code, int upto)
{
    for (int i = 0; i < upto; i++)
    {
        if (!strcmp(ps_user_codes[i], code))
            return 1;
    }
    return 0;
}

static void ps_make_unique_code(char *code, int index)
{
    if (code[0] && !ps_code_used(code, index))
        return;

    for (int i = 0; i < PS_MAX_USER_STYLES; i++)
    {
        char candidate[PS_CODE_LEN];
        snprintf(candidate, sizeof(candidate), "C%02d", i + 1);
        if (!ps_code_used(candidate, index))
        {
            snprintf(code, PS_CODE_LEN, "%s", candidate);
            return;
        }
    }

    ps_auto_code(code, index);
}

static int ps_load_one(const char *path, int index)
{
    uint32_t size = 0;
    if (FIO_GetFileSize(path, &size) != 0 || size < 4 ||
        size > PS_STYLE_FILE_MAX)
        return -1;

    uint8_t *raw = fio_malloc(size + 1);
    if (!raw)
        return -2;

    FILE *f = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!f)
    {
        fio_free(raw);
        return -3;
    }

    int total = 0;
    while (total < (int)size)
    {
        int r = FIO_ReadFile(f, raw + total, (int)size - total);
        if (r <= 0)
            break;
        total += r;
    }
    FIO_CloseFile(f);

    if (total != (int)size)
    {
        fio_free(raw);
        return -4;
    }

    ((char *)raw)[size] = 0;
    const char *data = (const char *)ml_dma_snapshot(raw);

    ps_style_t s = *ps_default_style();
    s.name = ps_user_names[index];
    s.code = ps_user_codes[index];
    ps_user_names[index][0] = 0;
    ps_user_codes[index][0] = 0;

    char *p = (char *)data;
    while (*p)
    {
        char *line = p;
        while (*p && *p != '\n')
            p++;
        if (*p)
            *p++ = 0;

        line = ps_trim(line);
        if (!line[0] || line[0] == '#')
            continue;
        if (!strcmp(line, "PST1"))
            continue;

        char *eq = strchr(line, '=');
        if (!eq)
            continue;

        *eq = 0;
        char *key = ps_trim(line);
        char *val = ps_trim(eq + 1);

        if (!strcmp(key, "name"))
        {
            snprintf(ps_user_names[index], PS_NAME_LEN, "%s", val);
        }
        else if (!strcmp(key, "code"))
        {
            ps_sanitize_code(ps_user_codes[index], val);
        }
        else if (!strcmp(key, "curve"))
        {
            int v[5];
            if (ps_parse_ints(val, v, 5, 0, 255))
            {
                for (int i = 0; i < 5; i++)
                    s.curve[i] = (uint8_t)v[i];
            }
        }
        else if (!strcmp(key, "gains"))
        {
            int v[3];
            if (ps_parse_ints(val, v, 3, 64, 512))
            {
                s.r_gain = (int16_t)v[0];
                s.g_gain = (int16_t)v[1];
                s.b_gain = (int16_t)v[2];
            }
        }
        else if (!strcmp(key, "saturation"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 512))
                s.saturation = (int16_t)v;
        }
        else if (!strcmp(key, "vibrance"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, -256, 256))
                s.vibrance = (int16_t)v;
        }
        else if (!strcmp(key, "split_balance"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 255))
                s.split_balance = (uint8_t)v;
        }
        else if (!strcmp(key, "split_shadow"))
        {
            int v[3];
            if (ps_parse_ints(val, v, 3, -64, 64))
            {
                s.split_shadow[0] = (int8_t)v[0];
                s.split_shadow[1] = (int8_t)v[1];
                s.split_shadow[2] = (int8_t)v[2];
            }
        }
        else if (!strcmp(key, "split_highlight"))
        {
            int v[3];
            if (ps_parse_ints(val, v, 3, -64, 64))
            {
                s.split_high[0] = (int8_t)v[0];
                s.split_high[1] = (int8_t)v[1];
                s.split_high[2] = (int8_t)v[2];
            }
        }
        else if (!strcmp(key, "sharpness"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 7))
                s.sharpness = (uint8_t)v;
        }
        else if (!strcmp(key, "sharp_threshold"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 255))
                s.sharp_threshold = (uint8_t)v;
        }
        else if (!strcmp(key, "mono"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 1))
                s.mono = (uint8_t)v;
        }
        else if (!strcmp(key, "mono_weights"))
        {
            int v[3];
            if (ps_parse_ints(val, v, 3, 0, 256))
            {
                /* 256 is a valid weight; a uint8_t would wrap it to 0. */
                s.mono_r = (int16_t)v[0];
                s.mono_g = (int16_t)v[1];
                s.mono_b = (int16_t)v[2];
            }
        }
        else if (!strcmp(key, "mono_tone"))
        {
            int v[3];
            if (ps_parse_ints(val, v, 3, -64, 64))
            {
                s.mono_tone[0] = (int8_t)v[0];
                s.mono_tone[1] = (int8_t)v[1];
                s.mono_tone[2] = (int8_t)v[2];
            }
        }
        else if (!strcmp(key, "wb_mode"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, -1, 9))
                s.wb_mode = (int16_t)v;
        }
        else if (!strcmp(key, "wb_kelvin"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 15000))
                s.wb_kelvin = (int16_t)v;
        }
        else if (!strcmp(key, "wb_gm"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, WB_SHIFT_MIN, WB_SHIFT_MAX))
                s.wb_gm = (int8_t)v;
        }
        else if (!strcmp(key, "wb_ba"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, WB_SHIFT_MIN, WB_SHIFT_MAX))
                s.wb_ba = (int8_t)v;
        }
        else if (!strcmp(key, "wb_gain_r"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 8192))
                s.wb_gain_r = (int16_t)v;
        }
        else if (!strcmp(key, "wb_gain_g"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 8192))
                s.wb_gain_g = (int16_t)v;
        }
        else if (!strcmp(key, "wb_gain_b"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, 0, 8192))
                s.wb_gain_b = (int16_t)v;
        }
        else if (!strcmp(key, "iso"))
        {
            int v = 0;
            if (ps_parse_ints(val, &v, 1, -1, 1600))
                s.iso = (int16_t)v;
        }
    }

    fio_free(raw);

    if (!ps_user_names[index][0])
        ps_auto_name(ps_user_names[index], index);

    ps_sanitize_code(ps_user_codes[index], ps_user_codes[index]);
    if (ps_user_codes[index][0] &&
        ps_code_used(ps_user_codes[index], index))
    {
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        printf("[PS] duplicate code %s in %s; skipped\n",
               ps_user_codes[index], base);
        ps_style_load_skipped++;
        return -5;
    }

    if (!ps_user_codes[index][0])
        ps_auto_code(ps_user_codes[index], index);
    ps_make_unique_code(ps_user_codes[index], index);

    s.name = ps_user_names[index];
    s.code = ps_user_codes[index];
    s.sharpness = (uint8_t)ps_clampi(s.sharpness, 0, 7);
    s.sharp_threshold = (uint8_t)ps_clampi(s.sharp_threshold, 0, 255);
    s.saturation = (int16_t)ps_clampi(s.saturation, 0, 512);
    s.vibrance = (int16_t)ps_clampi(s.vibrance, -256, 256);
    s.split_balance = (uint8_t)ps_clampi(s.split_balance, 0, 255);
    for (int i = 0; i < 3; i++)
    {
        s.split_shadow[i] = (int8_t)ps_clampi(s.split_shadow[i], -64, 64);
        s.split_high[i] = (int8_t)ps_clampi(s.split_high[i], -64, 64);
    }
    for (int i = 0; i < 3; i++)
        s.mono_tone[i] = (int8_t)ps_clampi(s.mono_tone[i], -64, 64);
    s.mono_r = (int16_t)ps_clampi(s.mono_r, 0, 256);
    s.mono_g = (int16_t)ps_clampi(s.mono_g, 0, 256);
    s.mono_b = (int16_t)ps_clampi(s.mono_b, 0, 256);
    s.wb_mode = (int16_t)ps_clampi(s.wb_mode, -1, 9);
    if (s.wb_mode == 7)
    {
        ps_log("style %s: wb_mode=7 is undefined; leaving WB unchanged",
               s.name ? s.name : "?");
        s.wb_mode = -1;     /* undefined Canon WB mode */
    }
    s.wb_kelvin = (int16_t)ps_clampi(s.wb_kelvin, 0, 15000);
    s.wb_gm = (int8_t)ps_clampi(s.wb_gm, WB_SHIFT_MIN, WB_SHIFT_MAX);
    s.wb_ba = (int8_t)ps_clampi(s.wb_ba, WB_SHIFT_MIN, WB_SHIFT_MAX);
    s.wb_gain_r = (int16_t)ps_clampi(s.wb_gain_r, 0, 8192);
    s.wb_gain_g = (int16_t)ps_clampi(s.wb_gain_g, 0, 8192);
    s.wb_gain_b = (int16_t)ps_clampi(s.wb_gain_b, 0, 8192);
    s.iso = (int16_t)ps_clampi(s.iso, -1, 1600);
    s.mono = s.mono ? 1 : 0;

    if (s.mono && ((int)s.mono_r + s.mono_g + s.mono_b) == 0)
    {
        s.mono_r = 77;
        s.mono_g = 150;
        s.mono_b = 29;
    }

    ps_user_styles[index] = s;
    return 0;
}

int ps_styles_load(void)
{
    ps_user_style_count = 0;
    ps_style_load_skipped = 0;

    char dir[32];
    int n = snprintf(dir, sizeof(dir), "%s:/ML/PSTYLES", ps_store_drive());
    if (n <= 0 || n >= (int)sizeof(dir))
        return 0;

    struct fio_file file;
    struct fio_dirent *dirent = FIO_FindFirstEx(dir, &file);
    if (IS_ERROR(dirent) || !dirent)
        return 0;

    do
    {
        file.name[sizeof(file.name) - 1] = 0;
        if (file.name[0] == 0 || file.name[0] == '.')
            continue;
        if (file.mode & ATTR_DIRECTORY)
            continue;

        int len = (int)strlen(file.name);
        if (len < 5)
            continue;
        char e0 = file.name[len - 3];
        char e1 = file.name[len - 2];
        char e2 = file.name[len - 1];
        if (e0 >= 'a' && e0 <= 'z') e0 -= 'a' - 'A';
        if (e1 >= 'a' && e1 <= 'z') e1 -= 'a' - 'A';
        if (e2 >= 'a' && e2 <= 'z') e2 -= 'a' - 'A';
        if (file.name[len - 4] != '.' ||
            e0 != 'P' || e1 != 'S' || e2 != 'T')
            continue;

        if (ps_user_style_count >= PS_MAX_USER_STYLES)
            break;

        char path[128];
        int r = snprintf(path, sizeof(path), "%s/%s", dir, file.name);
        if (r <= 0 || r >= (int)sizeof(path))
            continue;

        int idx = ps_user_style_count;
        if (ps_load_one(path, idx) == 0)
            ps_user_style_count++;
    }
    while (FIO_FindNextEx(dirent, &file) == 0);

    FIO_FindClose(dirent);

    printf("[PS] loaded %d user styles from %s%s",
           ps_user_style_count, dir,
           ps_style_load_skipped ? " (duplicates skipped)\n" : "\n");
    return ps_user_style_count;
}

static void ps_style_path(const char *code, char *path, int path_len)
{
    snprintf(path, path_len, "%s:/ML/PSTYLES/%s.PST", ps_store_drive(), code);
}

int ps_style_save(const ps_style_t *style)
{
    if (!style || !style->code || !style->code[0])
        return -1;

    char code[PS_CODE_LEN];
    ps_sanitize_code(code, style->code);
    if (!code[0])
        return -1;

    char path[64];
    ps_style_path(code, path, sizeof(path));

    FILE *f = FIO_CreateFile(path);
    if (!f)
        return -2;

    char line[128];
    int ok = 1;
    int n;

    n = snprintf(line, sizeof(line), "PST1\n");
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "name=%s\n", style->name ? style->name : "Custom");
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "code=%s\n", code);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "curve=%d,%d,%d,%d,%d\n",
                 style->curve[0], style->curve[1], style->curve[2],
                 style->curve[3], style->curve[4]);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "gains=%d,%d,%d\n",
                 style->r_gain, style->g_gain, style->b_gain);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "saturation=%d\n", style->saturation);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "vibrance=%d\n", (int)style->vibrance);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "split_balance=%d\n",
                 (int)style->split_balance);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "split_shadow=%d,%d,%d\n",
                 (int)style->split_shadow[0], (int)style->split_shadow[1],
                 (int)style->split_shadow[2]);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "split_highlight=%d,%d,%d\n",
                 (int)style->split_high[0], (int)style->split_high[1],
                 (int)style->split_high[2]);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "sharpness=%d\n", style->sharpness);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "sharp_threshold=%d\n",
                 (int)style->sharp_threshold);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "mono=%d\n", style->mono);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "mono_weights=%d,%d,%d\n",
                 style->mono_r, style->mono_g, style->mono_b);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "mono_tone=%d,%d,%d\n",
                 (int)style->mono_tone[0], (int)style->mono_tone[1],
                 (int)style->mono_tone[2]);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "wb_mode=%d\n", (int)style->wb_mode);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "wb_kelvin=%d\n", (int)style->wb_kelvin);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "wb_gm=%d\n", (int)style->wb_gm);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "wb_ba=%d\n", (int)style->wb_ba);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "wb_gain_r=%d\n", (int)style->wb_gain_r);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "wb_gain_g=%d\n", (int)style->wb_gain_g);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "wb_gain_b=%d\n", (int)style->wb_gain_b);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    n = snprintf(line, sizeof(line), "iso=%d\n", (int)style->iso);
    if (FIO_WriteFile(f, line, n) != n) ok = 0;

    FIO_CloseFile(f);

    if (!ok)
    {
        FIO_RemoveFile(path);
        return -3;
    }

    return 0;
}

int ps_style_delete_user(int user_index)
{
    if (user_index < 0 || user_index >= ps_user_style_count)
        return -1;

    const char *code = ps_user_styles[user_index].code;
    if (!code || !code[0])
        return -1;

    char path[64];
    ps_style_path(code, path, sizeof(path));
    return FIO_RemoveFile(path) == 0 ? 0 : -2;
}

int ps_total_style_count(void)
{
    int total = ps_user_style_count;
    if (total > PS_MAX_STYLES)
        total = PS_MAX_STYLES;
    return total;
}

const ps_style_t *ps_style_get(int index)
{
    if (index < 0 || index >= ps_user_style_count)
        return 0;

    return &ps_user_styles[index];
}
