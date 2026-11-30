/**
 * Doom for the Canon EOS 450D.
 *
 * doomgeneric is vendored under doomgeneric/.  The game renders at 360x240
 * in 8 bits and is presented on playback descriptor 1 (dg_yuv.c).
 *
 * Order matters on this port: the WAD (4 MB DMA block) and the engine zone
 * are allocated in photo mode, before enter_play_mode().  The shoot pool is
 * fragmented/locked in playback (the Phase 0 log showed 40 MB free but only
 * 2 MB contiguous), so doing either allocation after entering playback
 * fails.  The engine's I_ZoneBase uses the preallocated zone.
 *
 * One run per module load: doomgeneric's globals are not reinitialised, so
 * the menu refuses a second start until the camera is rebooted.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <setjmp.h>

#include <module.h>
#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <mem.h>
#include <beep.h>
#include <gui-common.h>
#include <gui.h>
#include <shoot.h>
#include <propvalues.h>
#include <powersave.h>
#include <fio-ml.h>

#include "dg_yuv.h"
#include "dg_input.h"
#include "dg_log.h"

#define DOOM_TASK_PRIORITY 0x1b
#define DOOM_TASK_STACK    0x8000

extern int menu_redraw_blocked;
extern uint8_t *dg_zone_base;
extern unsigned char dg_palette_rgb[256 * 3];

/* doomgeneric interface (pixel_t is uint8_t with CMAP256) */
extern uint8_t *DG_ScreenBuffer;
extern void doomgeneric_Create(int argc, char **argv);
extern void doomgeneric_Tick(void);

/* filled by the vfprintf shim for engine I_Error/I_Quit messages */
char dg_last_error[256];

/* allocated in photo mode, consumed by I_ZoneBase() */
uint8_t *dg_zone_prealloc;
int dg_zone_prealloc_size;

static CONFIG_INT("doom.zonemb", doom_zone_mb, 6);

/* Optional bring-up log (B:/ML/LOGS/DOOM.LOG).  Off by default.  The module
 * used to log unconditionally, so merely loading it (and shutting down) created
 * the file; keep this gate in sync with dg_log.c. */
CONFIG_INT("doom.log", doom_log_enabled, 0);

static volatile int doom_running;
static volatile int doom_used;
static volatile int doom_keys_active;
static volatile int doom_quit;

static int doom_last_err;
static int doom_last_jumped;

jmp_buf dg_exit_jmp;

uint8_t *dg_wad_data;
unsigned int dg_wad_size;

static uint8_t *dg_wad_buf;
static int dg_wad_buf_size;
static char dg_wad_path[64];

static int doom_find_wad(void)
{
    static const char *paths[] =
    {
        "ML/DOOM/DOOM1.WAD",
        "ML/DOOM/DOOM.WAD",
        "ML/DOOM/DOOM2.WAD",
    };

    for (unsigned i = 0; i < COUNT(paths); i++)
    {
        uint32_t size = 0;
        if (FIO_GetFileSize(paths[i], &size) == 0 && size > 0)
        {
            snprintf(dg_wad_path, sizeof(dg_wad_path), "%s", paths[i]);
            return 1;
        }
    }

    return 0;
}

static void doom_keypress(unsigned int ev)
{
    struct event *e = (struct event*)ev;

    if (!doom_keys_active || !e)
        return;

    if (e->param == BGMT_PLAY)
    {
        doom_quit = 1;
        return;
    }

    dg_input_feed(e->param);
}

static unsigned int doom_keypress_cbr(unsigned int ev)
{
    if (!doom_keys_active)
        return 1;

    doom_keypress(ev);
    return 0;
}

static void doom_cleanup(void)
{
    doom_keys_active = 0;
    doom_quit = 1;

    if (DG_ScreenBuffer)
    {
        free(DG_ScreenBuffer);
        DG_ScreenBuffer = 0;
    }

    if (dg_zone_base)
    {
        free(dg_zone_base);
        dg_zone_base = 0;
    }
    else if (dg_zone_prealloc)
    {
        free(dg_zone_prealloc);
    }

    dg_zone_prealloc = 0;
    dg_zone_prealloc_size = 0;

    if (dg_wad_buf)
    {
        free(dg_wad_buf);
        dg_wad_buf = 0;
        dg_wad_buf_size = 0;
        dg_wad_data = 0;
        dg_wad_size = 0;
    }
}

static void doom_show_error(int err, int jumped)
{
    if (!err && !jumped) return;

    set_ml_palette();
    BMP_LOCK(
        bmp_fill(COLOR_BLACK, 0, 0, 720, 180);
        bmp_printf(FONT(FONT_SANS_23, COLOR_WHITE, COLOR_BLACK), 20, 12,
                   "Doom error %d/%d", err, jumped);
        if (dg_last_error[0])
            bmp_printf(FONT(FONT_SANS_23, COLOR_WHITE, COLOR_BLACK), 20, 48,
                       "%s", dg_last_error);
        bmp_printf(FONT(FONT_SANS_23, COLOR_WHITE, COLOR_BLACK), 20, 120,
                   "Log: B:/ML/LOGS/DOOM.LOG");
    )

    msleep(5000);
}

static void doom_task(void *unused)
{
    (void)unused;
    volatile int err = 0;
    volatile int jumped = 0;

    dg_log_reset();
    dg_logf("start");

    for (int i = 0; i < 40 && gui_menu_shown(); i++)
        msleep(50);

    if (gui_menu_shown())
    {
        err = 1;
        goto done;
    }

    msleep(1000);

    /* Loading text on the normal photo-mode screen. */
    set_ml_palette();
    BMP_LOCK(
        bmp_fill(COLOR_BG, 0, 0, 500, 30);
        bmp_printf(FONT(FONT_SANS_23, COLOR_WHITE, COLOR_BG), 20, 4,
                   "Doom: loading WAD...");
    )

    dg_logf("menu closed; loading WAD");

    if (!doom_find_wad())
    {
        dg_logf("WAD not found");
        err = 3;
        goto done;
    }

    dg_logf("WAD path %s", dg_wad_path);

    dg_wad_buf = read_entire_file(dg_wad_path, &dg_wad_buf_size);
    if (!dg_wad_buf || dg_wad_buf_size <= 0)
    {
        dg_logf("WAD read failed");
        err = 3;
        goto done;
    }

    dg_wad_data = (uint8_t*)ml_dma_snapshot(dg_wad_buf);
    dg_wad_size = (unsigned int)dg_wad_buf_size;
    dg_logf("WAD loaded size=%d addr=%08x", dg_wad_buf_size,
            (uint32_t)dg_wad_buf);

    dg_zone_prealloc_size = doom_zone_mb * 1024 * 1024;
    dg_zone_prealloc = malloc(dg_zone_prealloc_size);
    if (!dg_zone_prealloc)
    {
        dg_logf("zone prealloc %d failed", dg_zone_prealloc_size);
        err = 5;
        goto done;
    }
    dg_logf("zone prealloc size=%d addr=%08x", dg_zone_prealloc_size,
            (uint32_t)dg_zone_prealloc);

    dg_logf("entering playback");
    enter_play_mode();
    if (!PLAY_MODE)
    {
        dg_logf("play mode not reached gui_state=%d mode=%d display=%d",
                gui_state, CURRENT_GUI_MODE, DISPLAY_IS_ON);
        err = 2;
        goto done;
    }

    msleep(200);

    if (gui_menu_shown())
    {
        dg_logf("ML menu reopened");
        err = 1;
        goto done;
    }

    if (!bmp_is_on()) bmp_on();
    clrscr();
    set_ml_palette();
    menu_redraw_blocked = 1;
    doom_keys_active = 1;
    dg_input_clear();

    dg_logf("play ok gui_state=%d mode=%d display=%d", gui_state,
            CURRENT_GUI_MODE, DISPLAY_IS_ON);

    if (dg_yuv_init() != 0)
    {
        dg_logf("display descriptor invalid");
        err = 4;
        goto done;
    }

    clrscr();
    dg_logf("engine start");

    if ((jumped = setjmp(dg_exit_jmp)) == 0)
    {
        char mb[16];
        snprintf(mb, sizeof(mb), "%d", doom_zone_mb);

        char *argv[] =
        {
            "doom",
            "-iwad", dg_wad_path,
            "-mb", mb,
            NULL
        };

        doomgeneric_Create(5, argv);

        while (!doom_quit)
            doomgeneric_Tick();
    }

    dg_logf("engine exit jumped=%d quit=%d last_error=%s",
            jumped, doom_quit, dg_last_error[0] ? dg_last_error : "(none)");

done:
    doom_keys_active = 0;
    doom_last_err = err;
    doom_last_jumped = jumped;

    if (err || jumped)
    {
        dg_logf("error err=%d jumped=%d play=%d", err, jumped, PLAY_MODE);
        doom_show_error(err, jumped);
    }

    doom_cleanup();

    clrscr();
    set_ml_palette();
    menu_redraw_blocked = 0;

    if (PLAY_MODE)
    {
        fake_simple_button(BGMT_PLAY);
        msleep(600);
    }

    if (!PLAY_MODE)
        redraw();

    dg_logf("exit err=%d jumped=%d play=%d", err, jumped, PLAY_MODE);
    printf("DOOM: exit err=%d jumped=%d play=%d\n", err, jumped, PLAY_MODE);

    /* Pre-engine failures can be retried; once doomgeneric started its
     * globals cannot be reset. */
    doom_used = (err == 0 || jumped != 0) ? 1 : 0;
    doom_running = 0;
    dg_log_flush_async();
}

static MENU_SELECT_FUNC(doom_start_select)
{
    if (doom_running)
    {
        beep();
        return;
    }

    if (doom_used)
    {
        NotifyBox(3000, "Reboot the camera to play Doom again");
        return;
    }

    if (lv)
    {
        NotifyBox(2000, "Stop LiveView first");
        return;
    }

    doom_quit = 0;
    doom_keys_active = 0;
    doom_last_err = 0;
    doom_last_jumped = 0;
    dg_last_error[0] = 0;
    doom_running = 1;

    gui_stop_menu();

    if (!task_create("doom", DOOM_TASK_PRIORITY, DOOM_TASK_STACK,
                     doom_task, 0))
    {
        doom_running = 0;
        NotifyBox(2000, "Doom: task_create failed");
    }
}

static MENU_SELECT_FUNC(doom_stop_select)
{
    if (!doom_running)
    {
        beep();
        return;
    }

    doom_quit = 1;
}

static MENU_UPDATE_FUNC(doom_status_update)
{
    if (doom_running)
    {
        MENU_SET_VALUE("running");
        MENU_SET_WARNING(MENU_WARN_INFO,
            "wad %s, %d KB, zone %d MB",
            dg_wad_path, dg_wad_size / 1024, doom_zone_mb);
    }
    else if (doom_last_err || doom_last_jumped)
    {
        MENU_SET_VALUE("error %d/%d", doom_last_err, doom_last_jumped);
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "%s",
            dg_last_error[0] ? dg_last_error : "see B:/ML/LOGS/DOOM.LOG");
    }
    else if (doom_used)
    {
        MENU_SET_VALUE("finished");
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
            "reboot the camera to start Doom again");
    }
    else
    {
        MENU_SET_VALUE("ready");
        MENU_SET_WARNING(MENU_WARN_INFO,
            "PLAY exits, MENU/TRASH opens the Doom menu");
    }
}

static struct menu_entry doom_menu[] =
{
    {
        .name = "Doom",
        .select = menu_open_submenu,
        .help = "Doom on the 450D playback YUV surface.",
        .children = (struct menu_entry[])
        {
            {
                .name = "Start game",
                .select = doom_start_select,
                .help = "Load the WAD, enter playback and run Doom.",
                .help2 = "PLAY exits; MENU/TRASH opens the Doom menu.",
            },
            {
                .name = "Stop",
                .select = doom_stop_select,
                .help = "Stop a running game.",
            },
            {
                .name = "Zone MB",
                .priv = &doom_zone_mb,
                .min = 4,
                .max = 16,
                .help = "Doom zone size (default 6 MiB).",
            },
            {
                .name = "Log",
                .priv = &doom_log_enabled,
                .max = 1,
                .choices = CHOICES("Off", "On"),
                .help = "Write B:/ML/LOGS/DOOM.LOG (default Off).",
                .help2 = "Bring-up diagnostics only; no file is created while Off.",
            },
            {
                .name = "Status",
                .update = doom_status_update,
                .help = "WAD, zone, last error and engine state.",
            },
            MENU_EOL
        }
    }
};

static unsigned int doom_init(void)
{
    menu_add("Games", doom_menu, COUNT(doom_menu));
    printf("DOOM: module init\n");
    return 0;
}

static unsigned int doom_deinit(void)
{
    doom_quit = 1;
    doom_keys_active = 0;

    for (int i = 0; i < 100 && doom_running; i++)
        msleep(50);

    if (!doom_running)
        doom_cleanup();

    dg_logf("module deinit running=%d", doom_running);
    dg_log_flush_async();
    dg_log_wait();
    printf("DOOM: module deinit running=%d\n", doom_running);
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(doom_init)
    MODULE_DEINIT(doom_deinit)
    MODULE_LONGNAME("Doom (doomgeneric)")
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS_RAW, doom_keypress_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(doom_zone_mb)
    MODULE_CONFIG(doom_log_enabled)
MODULE_CONFIGS_END()
