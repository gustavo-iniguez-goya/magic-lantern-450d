/* Menu editor for user Picture Style files. */

#include "ps_post.h"

/* Keep module_strings.h in ps_post.o only. */
#undef MODULE
#include <module.h>
#define MODULE

#include <dryos.h>
#include <menu.h>
#include <shoot.h>
#include <config.h>
#include <property.h>

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

static int edit_curve[5];
static int edit_r_gain;
static int edit_g_gain;
static int edit_b_gain;
static int edit_saturation;
static int edit_vibrance;
static int edit_split_balance;
static int edit_split_shadow[3];
static int edit_split_high[3];
static int edit_sharpness;
static int edit_sharp_threshold;
static int edit_mono;
static int edit_mr;
static int edit_mg;
static int edit_mb;
static int edit_mono_tone[3];
static int edit_wb_mode;
static int edit_wb_kelvin;
static int edit_wb_gm;
static int edit_wb_ba;
static int edit_wb_gain_r;
static int edit_wb_gain_g;
static int edit_wb_gain_b;
static int edit_iso;

static char edit_name[PS_NAME_LEN];
static char edit_code[PS_CODE_LEN];
static int edit_user_index = -1;
static char edit_status[64] = "new style";

static int ps_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void ps_edit_status_set(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(edit_status, sizeof(edit_status), fmt, ap);
    va_end(ap);
}

static void ps_edit_sync_from_ints(void)
{
    for (int i = 0; i < 5; i++)
        edit_curve[i] = ps_clampi(edit_curve[i], 0, 255);

    edit_r_gain = ps_clampi(edit_r_gain, 64, 512);
    edit_g_gain = ps_clampi(edit_g_gain, 64, 512);
    edit_b_gain = ps_clampi(edit_b_gain, 64, 512);
    edit_saturation = ps_clampi(edit_saturation, 0, 512);
    edit_vibrance = ps_clampi(edit_vibrance, -256, 256);
    edit_split_balance = ps_clampi(edit_split_balance, 0, 255);
    for (int i = 0; i < 3; i++)
    {
        edit_split_shadow[i] = ps_clampi(edit_split_shadow[i], -64, 64);
        edit_split_high[i] = ps_clampi(edit_split_high[i], -64, 64);
    }
    edit_sharpness = ps_clampi(edit_sharpness, 0, 7);
    edit_sharp_threshold = ps_clampi(edit_sharp_threshold, 0, 255);
    edit_mono = edit_mono ? 1 : 0;
    edit_mr = ps_clampi(edit_mr, 0, 256);
    edit_mg = ps_clampi(edit_mg, 0, 256);
    edit_mb = ps_clampi(edit_mb, 0, 256);
    for (int i = 0; i < 3; i++)
        edit_mono_tone[i] = ps_clampi(edit_mono_tone[i], -64, 64);
    edit_wb_mode = ps_clampi(edit_wb_mode, -1, 9);
    edit_wb_kelvin = ps_clampi(edit_wb_kelvin, 0, 15000);
    edit_wb_gm = ps_clampi(edit_wb_gm, WB_SHIFT_MIN, WB_SHIFT_MAX);
    edit_wb_ba = ps_clampi(edit_wb_ba, WB_SHIFT_MIN, WB_SHIFT_MAX);
    edit_wb_gain_r = ps_clampi(edit_wb_gain_r, 0, 8192);
    edit_wb_gain_g = ps_clampi(edit_wb_gain_g, 0, 8192);
    edit_wb_gain_b = ps_clampi(edit_wb_gain_b, 0, 8192);
    edit_iso = ps_clampi(edit_iso, -1, 1600);
}

static void ps_edit_build_style(ps_style_t *out)
{
    if (!out)
        return;

    ps_edit_sync_from_ints();

    memset(out, 0, sizeof(*out));
    for (int i = 0; i < 5; i++)
        out->curve[i] = (uint8_t)edit_curve[i];
    out->r_gain = (int16_t)edit_r_gain;
    out->g_gain = (int16_t)edit_g_gain;
    out->b_gain = (int16_t)edit_b_gain;
    out->saturation = (int16_t)edit_saturation;
    out->vibrance = (int16_t)edit_vibrance;
    out->split_balance = (uint8_t)edit_split_balance;
    for (int i = 0; i < 3; i++)
    {
        out->split_shadow[i] = (int8_t)edit_split_shadow[i];
        out->split_high[i] = (int8_t)edit_split_high[i];
    }
    out->sharpness = (uint8_t)edit_sharpness;
    out->sharp_threshold = (uint8_t)edit_sharp_threshold;
    out->mono = (uint8_t)edit_mono;
    out->mono_r = (int16_t)edit_mr;
    out->mono_g = (int16_t)edit_mg;
    out->mono_b = (int16_t)edit_mb;
    for (int i = 0; i < 3; i++)
        out->mono_tone[i] = (int8_t)edit_mono_tone[i];
    out->wb_mode = (int16_t)edit_wb_mode;
    out->wb_kelvin = (int16_t)edit_wb_kelvin;
    out->wb_gm = (int8_t)edit_wb_gm;
    out->wb_ba = (int8_t)edit_wb_ba;
    out->wb_gain_r = (int16_t)edit_wb_gain_r;
    out->wb_gain_g = (int16_t)edit_wb_gain_g;
    out->wb_gain_b = (int16_t)edit_wb_gain_b;
    out->iso = (int16_t)edit_iso;

    if (out->mono && ((int)out->mono_r + out->mono_g + out->mono_b) == 0)
    {
        out->mono_r = 77;
        out->mono_g = 150;
        out->mono_b = 29;
    }
    out->name = edit_name;
    out->code = edit_code;
}

static void ps_edit_set_from_style(const ps_style_t *s)
{
    if (!s)
        return;

    for (int i = 0; i < 5; i++)
        edit_curve[i] = s->curve[i];
    edit_r_gain = s->r_gain;
    edit_g_gain = s->g_gain;
    edit_b_gain = s->b_gain;
    edit_saturation = s->saturation;
    edit_vibrance = s->vibrance;
    edit_split_balance = s->split_balance;
    for (int i = 0; i < 3; i++)
    {
        edit_split_shadow[i] = s->split_shadow[i];
        edit_split_high[i] = s->split_high[i];
    }
    edit_sharpness = s->sharpness;
    edit_sharp_threshold = s->sharp_threshold;
    edit_mono = s->mono;
    edit_mr = s->mono_r;
    edit_mg = s->mono_g;
    edit_mb = s->mono_b;
    for (int i = 0; i < 3; i++)
        edit_mono_tone[i] = s->mono_tone[i];
    edit_wb_mode = s->wb_mode;
    edit_wb_kelvin = s->wb_kelvin;
    edit_wb_gm = s->wb_gm;
    edit_wb_ba = s->wb_ba;
    edit_wb_gain_r = s->wb_gain_r;
    edit_wb_gain_g = s->wb_gain_g;
    edit_wb_gain_b = s->wb_gain_b;
    edit_iso = s->iso;

    /* Colour styles have no mono weights; give a usable default if the
     * user turns Mono on while editing. */
    if ((edit_mr + edit_mg + edit_mb) == 0)
    {
        edit_mr = 77;
        edit_mg = 150;
        edit_mb = 29;
    }
}

static int ps_edit_find_user_by_code(const char *code)
{
    if (!code || !code[0])
        return -1;

    for (int i = 0; i < ps_user_style_count; i++)
    {
        const char *c = ps_user_styles[i].code;
        if (c && !strcmp(c, code))
            return i;
    }
    return -1;
}

static int ps_edit_code_taken(const char *code)
{
    return ps_edit_find_user_by_code(code) >= 0;
}

static void ps_edit_auto_identity(void)
{
    int index = ps_user_style_count;
    if (index >= PS_MAX_USER_STYLES)
        index = PS_MAX_USER_STYLES - 1;

    snprintf(edit_name, sizeof(edit_name), "Custom %02d", index + 1);

    edit_code[0] = 0;
    for (int i = 1; i <= PS_MAX_USER_STYLES; i++)
    {
        char candidate[PS_CODE_LEN];
        snprintf(candidate, sizeof(candidate), "C%02d", i);
        if (!ps_edit_code_taken(candidate))
        {
            snprintf(edit_code, sizeof(edit_code), "%s", candidate);
            break;
        }
    }

    if (!edit_code[0])
        snprintf(edit_code, sizeof(edit_code), "C%02d", index + 1);
}

static void ps_edit_new(void)
{
    const ps_style_t *s = ps_style_get(0);
    if (!s)
        s = ps_default_style();

    ps_edit_set_from_style(s);
    ps_edit_auto_identity();
    edit_user_index = -1;
    ps_edit_status_set("new style");
}

static void ps_edit_current(void)
{
    int idx = ps_style_idx;
    const ps_style_t *s = ps_style_get(idx);

    if (s)
    {
        ps_edit_set_from_style(s);
        edit_user_index = idx;
        snprintf(edit_name, sizeof(edit_name), "%s", s->name);
        snprintf(edit_code, sizeof(edit_code), "%s", s->code);
        ps_edit_status_set("editing %s", edit_name);
    }
    else
    {
        ps_edit_set_from_style(ps_default_style());
        ps_edit_auto_identity();
        edit_user_index = -1;
        ps_edit_status_set("new style");
    }
}

static int ps_edit_save(void)
{
    ps_style_t s;
    ps_edit_build_style(&s);

    int r = ps_style_save(&s);
    if (r)
    {
        ps_edit_status_set("save failed %d", r);
        return -1;
    }

    ps_styles_load();
    ps_styles_refresh_menu();

    int found = ps_edit_find_user_by_code(edit_code);

    if (found >= 0)
    {
        edit_user_index = found;
        ps_set_style_index(found);
        ps_edit_status_set("saved %s", edit_code);
        return found;
    }

    ps_edit_status_set("saved, reload failed");
    return -1;
}

static MENU_SELECT_FUNC(ps_edit_new_select)
{
    ps_edit_new();
}

static MENU_SELECT_FUNC(ps_edit_current_select)
{
    ps_edit_current();
}

static MENU_SELECT_FUNC(ps_edit_save_select)
{
    ps_edit_save();
}

static MENU_SELECT_FUNC(ps_edit_delete_select)
{
    int user = ps_edit_find_user_by_code(edit_code);
    if (user < 0)
    {
        ps_edit_status_set("not a saved user style");
        return;
    }

    int r = ps_style_delete_user(user);
    if (r)
    {
        ps_edit_status_set("delete failed %d", r);
        return;
    }

    edit_user_index = -1;
    ps_styles_load();
    ps_styles_refresh_menu();
    ps_edit_status_set("deleted %s", edit_code);
}

static MENU_SELECT_FUNC(ps_edit_reload_select)
{
    int n = ps_styles_load();
    ps_styles_refresh_menu();

    int user = ps_edit_find_user_by_code(edit_code);
    if (user >= 0)
    {
        edit_user_index = user;
        const ps_style_t *s = ps_style_get(user);
        if (s)
        {
            ps_edit_set_from_style(s);
            snprintf(edit_name, sizeof(edit_name), "%s", ps_user_styles[user].name);
            snprintf(edit_code, sizeof(edit_code), "%s", ps_user_styles[user].code);
        }
    }
    else
    {
        edit_user_index = -1;
    }

    ps_edit_status_set("reloaded %d user styles", n);
}

static MENU_SELECT_FUNC(ps_edit_apply_select)
{
    int idx = ps_edit_save();
    if (idx < 0)
        return;

    run_in_separate_task(ps_apply_task, 0);
}

static MENU_UPDATE_FUNC(ps_edit_name_display)
{
    MENU_SET_VALUE("%s", edit_name);
}

static MENU_UPDATE_FUNC(ps_edit_code_display)
{
    MENU_SET_VALUE("%s", edit_code);
}

static MENU_UPDATE_FUNC(ps_edit_status_display)
{
    MENU_SET_VALUE("%s", edit_status);
}

MENU_SELECT_FUNC(ps_editor_open)
{
    ps_styles_load();
    ps_styles_refresh_menu();

    /* A new style created before the first load may now collide with an
     * existing file (C01, C02, ...).  Assign a free identity. */
    if (edit_user_index < 0 && ps_edit_code_taken(edit_code))
        ps_edit_auto_identity();

    menu_open_submenu(priv, delta);
}

struct menu_entry ps_editor_children[] =
{
    {
        .name = "Name",
        .update = ps_edit_name_display,
        .help = "Automatic style name.",
    },
    {
        .name = "Code",
        .update = ps_edit_code_display,
        .help = "File is B:/ML/PSTYLES/CODE.PST.",
    },
    {
        .name = "Tone 0",
        .priv = &edit_curve[0],
        .min = 0,
        .max = 255,
    },
    {
        .name = "Tone 64",
        .priv = &edit_curve[1],
        .min = 0,
        .max = 255,
    },
    {
        .name = "Tone 128",
        .priv = &edit_curve[2],
        .min = 0,
        .max = 255,
    },
    {
        .name = "Tone 192",
        .priv = &edit_curve[3],
        .min = 0,
        .max = 255,
    },
    {
        .name = "Tone 255",
        .priv = &edit_curve[4],
        .min = 0,
        .max = 255,
    },
    {
        .name = "Red gain",
        .priv = &edit_r_gain,
        .min = 64,
        .max = 512,
    },
    {
        .name = "Green gain",
        .priv = &edit_g_gain,
        .min = 64,
        .max = 512,
    },
    {
        .name = "Blue gain",
        .priv = &edit_b_gain,
        .min = 64,
        .max = 512,
    },
    {
        .name = "Saturation",
        .priv = &edit_saturation,
        .min = 0,
        .max = 512,
    },
    {
        .name = "Vibrance",
        .priv = &edit_vibrance,
        .min = -256,
        .max = 256,
        .help = "Q8: 0 = neutral, positive protects saturated colours.",
    },
    {
        .name = "Split balance",
        .priv = &edit_split_balance,
        .min = 0,
        .max = 255,
    },
    {
        .name = "Shadow R",
        .priv = &edit_split_shadow[0],
        .min = -64,
        .max = 64,
    },
    {
        .name = "Shadow G",
        .priv = &edit_split_shadow[1],
        .min = -64,
        .max = 64,
    },
    {
        .name = "Shadow B",
        .priv = &edit_split_shadow[2],
        .min = -64,
        .max = 64,
    },
    {
        .name = "Highlight R",
        .priv = &edit_split_high[0],
        .min = -64,
        .max = 64,
    },
    {
        .name = "Highlight G",
        .priv = &edit_split_high[1],
        .min = -64,
        .max = 64,
    },
    {
        .name = "Highlight B",
        .priv = &edit_split_high[2],
        .min = -64,
        .max = 64,
    },
    {
        .name = "Sharpness",
        .priv = &edit_sharpness,
        .min = 0,
        .max = 7,
    },
    {
        .name = "Sharp threshold",
        .priv = &edit_sharp_threshold,
        .min = 0,
        .max = 255,
        .help = "Skip sharpening below this luma delta; 0 = always apply.",
    },
    {
        .name = "Mono",
        .priv = &edit_mono,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
    },
    {
        .name = "Mono red",
        .priv = &edit_mr,
        .min = 0,
        .max = 256,
    },
    {
        .name = "Mono green",
        .priv = &edit_mg,
        .min = 0,
        .max = 256,
    },
    {
        .name = "Mono blue",
        .priv = &edit_mb,
        .min = 0,
        .max = 256,
    },
    {
        .name = "Tone red",
        .priv = &edit_mono_tone[0],
        .min = -64,
        .max = 64,
        .help = "Mono toning tint, proportional to luma; 0 = neutral; used when Mono is ON.",
    },
    {
        .name = "Tone green",
        .priv = &edit_mono_tone[1],
        .min = -64,
        .max = 64,
    },
    {
        .name = "Tone blue",
        .priv = &edit_mono_tone[2],
        .min = -64,
        .max = 64,
    },
    {
        .name = "New",
        .select = ps_edit_new_select,
        .help = "Start a new style from Standard.",
    },
    {
        .name = "Edit current",
        .select = ps_edit_current_select,
        .help = "Load the style selected in Picture Styles.",
        .help2 = "A user style is edited in place; a built-in becomes a copy.",
    },
    {
        .name = "Save",
        .select = ps_edit_save_select,
        .help = "Write B:/ML/PSTYLES/CODE.PST and reload.",
    },
    {
        .name = "Delete",
        .select = ps_edit_delete_select,
        .help = "Delete the user style currently being edited.",
    },
    {
        .name = "Reload",
        .select = ps_edit_reload_select,
        .help = "Rescan B:/ML/PSTYLES.",
    },
    {
        .name = "Apply to last JPEG",
        .select = ps_edit_apply_select,
        .help = "Save, select this style, then process the newest JPG.",
    },
    {
        .name = "Status",
        .update = ps_edit_status_display,
        .help = "Editor result. Warnings are shown here only.",
    },
    MENU_EOL,
};

void ps_editor_init(void)
{
    ps_edit_new();
}
