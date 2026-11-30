/**
 * doomtest - Phase 0 spike for a Doom port on the 450D.
 *
 * The game display target is the playback YUV surface used by pic_view, not
 * the 4-bit BMP plane.  This module:
 *   - enters playback from the Games menu,
 *   - draws a 360x240 8-bit test frame through a palette LUT into the Vram
 *     descriptor, exactly as the Doom presenter will,
 *   - reports fps and fill/present/cache-clean costs on screen and in
 *     ML/LOGS/DOOMTEST.LOG,
 *   - optionally loads a real WAD (or allocates 4 MB) to measure the module
 *     and memory budget.
 *
 * See README.md for the procedure.
 */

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
#include <fio-ml.h>
#include <exmem.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "dt_display.h"
#include "dt_log.h"

#define DT_TASK_PRIORITY     0x1b
#define DT_TASK_STACK        0x4000

extern int menu_redraw_blocked;
extern int GetFreeMemForAllocateMemory(void);
extern int GetFreeMemForMalloc(void);

static CONFIG_INT("doomtest.planes", dt_planes, 0);
static CONFIG_INT("doomtest.upload", dt_upload, 0);
static CONFIG_INT("doomtest.cache", dt_cacheable, 1);
static CONFIG_INT("doomtest.fps", dt_target_fps, 15);
static CONFIG_INT("doomtest.duration", dt_duration_s, 20);
static CONFIG_INT("doomtest.hold", dt_hold, 1);
static CONFIG_INT("doomtest.fast", dt_fast, 1);
static CONFIG_INT("doomtest.zonemb", dt_zone_mb, 6);

static volatile int dt_running;
static volatile int dt_keys_active;

static uint8_t *dt_load_buf;
static int dt_load_size;
static int dt_load_ms;
static int dt_load_from_file;
static int dt_load_running;
static uint32_t dt_free_alloc_before;
static uint32_t dt_free_alloc_after;
static uint32_t dt_free_malloc_before;
static uint32_t dt_free_malloc_after;

static int dt_shoot_free = -1;
static int dt_shoot_contig = -1;
static uint8_t *dt_zone_buf;
static int dt_zone_size;

static void dt_pool_query(void)
{
    struct memSuite *s = shoot_malloc_suite(0);
    dt_shoot_free = s ? s->size : -1;
    if (s) shoot_free_suite(s);

    s = shoot_malloc_suite_contig(0);
    dt_shoot_contig = s ? s->size : -1;
    if (s) shoot_free_suite(s);

    dt_logf("shoot free total=%d contig=%d",
            dt_shoot_free, dt_shoot_contig);
}

static void dt_load_task(void *unused)
{
    (void)unused;
    dt_load_running = 1;

    /* The worker is created from the menu; let the menu event finish and the
     * card go idle before the first FIO access. */
    msleep(1000);

    dt_free_alloc_before = (uint32_t)GetFreeMemForAllocateMemory();
    dt_free_malloc_before = (uint32_t)GetFreeMemForMalloc();

    static const char *paths[] =
    {
        "ML/DOOM/DOOM1.WAD",
        "ML/DOOM/DOOM.WAD",
        "ML/DOOM/DOOM2.WAD",
    };

    uint8_t *buf = 0;
    int size = 0;
    int from_file = 0;
    const char *used = "none";

    uint32_t t0 = (uint32_t)get_ms_clock_value();

    for (unsigned i = 0; i < COUNT(paths); i++)
    {
        uint32_t fsz = 0;
        if (FIO_GetFileSize(paths[i], &fsz) == 0 && fsz > 0)
        {
            int got = 0;
            uint8_t *p = read_entire_file(paths[i], &got);
            if (p && got > 0)
            {
                buf = p;
                size = got;
                from_file = 1;
                used = paths[i];
                break;
            }
            if (p) free(p);
        }
    }

    if (!buf)
    {
        size = 4 * 1024 * 1024;
        buf = malloc(size);
        if (buf)
        {
            memset(buf, 0xA5, size);
            used = "anonymous 4 MB";
        }
    }

    uint32_t t1 = (uint32_t)get_ms_clock_value();

    dt_free_alloc_after = (uint32_t)GetFreeMemForAllocateMemory();
    dt_free_malloc_after = (uint32_t)GetFreeMemForMalloc();

    if (dt_load_buf)
    {
        free(dt_load_buf);
        dt_load_buf = 0;
    }

    dt_load_buf = buf;
    dt_load_size = size;
    dt_load_ms = (int)(t1 - t0);
    dt_load_from_file = from_file;

    if (buf)
    {
        dt_logf("load '%s' file=%d size=%d addr=%08x ms=%d",
                used, from_file, size, (uint32_t)buf, dt_load_ms);
        dt_logf("free alloc %d -> %d, malloc %d -> %d",
                (int)dt_free_alloc_before, (int)dt_free_alloc_after,
                (int)dt_free_malloc_before, (int)dt_free_malloc_after);
        dt_pool_query();
    }
    else
    {
        dt_logf("load failed: no memory");
    }

    dt_load_running = 0;
}

static MENU_SELECT_FUNC(dt_load_select)
{
    if (dt_load_running)
    {
        beep();
        return;
    }

    dt_load_running = 1;

    if (!task_create("dtload", 0x1e, DT_TASK_STACK, dt_load_task, 0))
    {
        dt_load_running = 0;
        NotifyBox(2000, "doomtest: load task failed");
        return;
    }

    NotifyBox(1000, "Loading WAD / 4 MB...");
}

static MENU_SELECT_FUNC(dt_free_select)
{
    if (dt_load_running)
    {
        beep();
        return;
    }

    if (dt_load_buf)
    {
        free(dt_load_buf);
        dt_load_buf = 0;
        dt_load_size = 0;
        dt_logf("load buffer freed");
        dt_pool_query();
    }
    else
    {
        beep();
    }
}

static MENU_SELECT_FUNC(dt_pool_select)
{
    dt_pool_query();
    NotifyBox(2000, "shoot free %d KB, contig %d KB",
              dt_shoot_free / 1024, dt_shoot_contig / 1024);
}

static MENU_SELECT_FUNC(dt_zone_alloc_select)
{
    if (dt_zone_buf)
    {
        beep();
        return;
    }

    int size = dt_zone_mb * 1024 * 1024;
    if (size <= 0)
    {
        beep();
        return;
    }

    uint8_t *p = malloc(size);
    if (!p)
    {
        NotifyBox(2000, "zone alloc failed");
        return;
    }

    p[0] = 1;
    p[size - 1] = 2;
    dt_zone_buf = p;
    dt_zone_size = size;

    dt_logf("zone alloc size=%d addr=%08x", size, (uint32_t)p);
    dt_pool_query();
}

static MENU_SELECT_FUNC(dt_zone_free_select)
{
    if (!dt_zone_buf)
    {
        beep();
        return;
    }

    free(dt_zone_buf);
    dt_zone_buf = 0;
    dt_zone_size = 0;
    dt_logf("zone freed");
    dt_pool_query();
}

static MENU_SELECT_FUNC(dt_stop_select)
{
    if (!dt_running)
    {
        beep();
        return;
    }

    dt_keys_active = 0;
    dt_display_request_stop();
}

static void dt_display_task(void *unused)
{
    (void)unused;
    int err = 0;
    int derr = 0;

    /* gui_stop_menu() posts to the GUI task; wait for the menu to close. */
    for (int i = 0; i < 40 && gui_menu_shown(); i++)
        msleep(50);

    if (gui_menu_shown())
    {
        dt_logf("menu did not close");
        err = 1;
        goto done;
    }

    enter_play_mode();
    if (!PLAY_MODE)
    {
        dt_logf("play mode not reached gui_state=%d mode=%d display=%d",
                gui_state, CURRENT_GUI_MODE, DISPLAY_IS_ON);
        err = 2;
        goto done;
    }

    msleep(200);

    if (gui_menu_shown())
    {
        dt_logf("ML menu reopened before the run");
        err = 1;
        goto done;
    }

    if (!bmp_is_on()) bmp_on();
    clrscr();
    set_ml_palette();
    menu_redraw_blocked = 1;
    dt_keys_active = 1;

    dt_logf("play ok gui_state=%d mode=%d display=%d bmp=%d wad=%d zone=%d",
            gui_state, CURRENT_GUI_MODE, DISPLAY_IS_ON, bmp_is_on(),
            dt_load_size, dt_zone_size);
    dt_pool_query();

    derr = dt_display_run(dt_target_fps, dt_duration_s * 1000, dt_planes,
                          dt_upload, dt_cacheable, dt_hold, dt_fast);

    dt_keys_active = 0;
    clrscr();
    set_ml_palette();
    menu_redraw_blocked = 0;

done:
    dt_keys_active = 0;
    dt_display_request_stop();

    if (PLAY_MODE)
    {
        /* The raw key CBR must be inactive before sending the play key,
         * otherwise it blocks its own exit. */
        fake_simple_button(BGMT_PLAY);
        msleep(600);
    }

    menu_redraw_blocked = 0;

    if (!PLAY_MODE)
        redraw();

    dt_logf("exit err=%d derr=%d play=%d gui_state=%d mode=%d",
            err, derr, PLAY_MODE, gui_state, CURRENT_GUI_MODE);

    dt_running = 0;
    dt_log_flush_async();
}

static MENU_SELECT_FUNC(dt_start_select)
{
    if (dt_running)
    {
        beep();
        return;
    }

    if (lv)
    {
        NotifyBox(2000, "Stop LiveView first");
        return;
    }

    dt_keys_active = 0;
    dt_running = 1;

    gui_stop_menu();

    if (!task_create("doomtest", DT_TASK_PRIORITY, DT_TASK_STACK,
                     dt_display_task, 0))
    {
        dt_running = 0;
        NotifyBox(2000, "doomtest: task_create failed");
    }
}

static unsigned int dt_keypress(unsigned int ev)
{
    if (!dt_keys_active)
        return 1;

    struct event *e = (struct event*)ev;
    if (!e)
        return 1;

    dt_display_note_key(e->param);

    if (e->param == BGMT_MENU || e->param == BGMT_PLAY)
        dt_display_request_stop();

    /* Swallow every key while the test owns the screen. */
    return 0;
}

static MENU_SELECT_FUNC(dt_log_select)
{
    dt_log_flush_async();
    NotifyBox(2000, "Log written after closing the menu");
}

static MENU_UPDATE_FUNC(dt_status_update)
{
    const struct dt_stats *s = dt_display_stats();

    if (dt_running && s->active)
    {
        MENU_SET_VALUE("%d.%d fps  %d frames",
            s->fps_x10 / 10, s->fps_x10 % 10, s->frames);
        MENU_SET_WARNING(MENU_WARN_INFO,
            "%d.%d fill, %d.%d present, %d.%d clean ms",
            s->fill_ms_x10 / 10, s->fill_ms_x10 % 10,
            s->present_ms_x10 / 10, s->present_ms_x10 % 10,
            s->clean_ms_x10 / 10, s->clean_ms_x10 % 10);
    }
    else if (s->frames || s->error)
    {
        MENU_SET_VALUE("%d.%d fps  %d frames",
            s->fps_x10 / 10, s->fps_x10 % 10, s->frames);
        MENU_SET_WARNING(s->error ? MENU_WARN_NOT_WORKING : MENU_WARN_INFO,
            "err %d, %d.%d fill, %d.%d present, %d.%d clean ms",
            s->error,
            s->fill_ms_x10 / 10, s->fill_ms_x10 % 10,
            s->present_ms_x10 / 10, s->present_ms_x10 % 10,
            s->clean_ms_x10 / 10, s->clean_ms_x10 % 10);
    }
    else
    {
        MENU_SET_VALUE("idle");
    }
}

static MENU_UPDATE_FUNC(dt_detail_update)
{
    const struct dt_stats *s = dt_display_stats();

    if (!s->base[0] && !s->base[1])
    {
        MENU_SET_VALUE("no data");
        return;
    }

    MENU_SET_VALUE("d1 %08x m%d c%d",
        (unsigned)s->base[1], (int)s->mode[1], s->base_changes[1]);

    MENU_SET_WARNING(MENU_WARN_INFO,
        "d0 %08x m%d c%d  hold %d/%d%s  key %d",
        (unsigned)s->base[0], (int)s->mode[0], s->base_changes[0],
        s->hold_diff, s->hold_samples,
        s->hold_base_changed ? " base!" : "",
        s->last_key);
}

static MENU_UPDATE_FUNC(dt_memory_update)
{
    MENU_SET_VALUE("wad %d KB, zone %d KB",
        dt_load_buf ? dt_load_size / 1024 : 0,
        dt_zone_buf ? dt_zone_size / 1024 : 0);

    if (dt_shoot_free >= 0)
    {
        MENU_SET_WARNING(MENU_WARN_INFO,
            "shoot free %d KB, contig %d KB",
            dt_shoot_free / 1024, dt_shoot_contig / 1024);
    }
    else
    {
        MENU_SET_WARNING(MENU_WARN_INFO,
            "free alloc %d KB, malloc %d KB",
            GetFreeMemForAllocateMemory() / 1024,
            GetFreeMemForMalloc() / 1024);
    }
}

static struct menu_entry doomtest_menu[] =
{
    {
        .name = "Doom test",
        .select = menu_open_submenu,
        .help = "Playback YUV display and memory test for a Doom port.",
        .children = (struct menu_entry[])
        {
            {
                .name = "Start display test",
                .select = dt_start_select,
                .help = "Close the menu, enter playback and draw a full-colour pattern.",
                .help2 = "MENU or PLAY stops it and returns to photo mode.",
            },
            {
                .name = "Stop",
                .select = dt_stop_select,
                .help = "Ask the running test to stop.",
            },
            {
                .name = "Load WAD / 4 MB",
                .select = dt_load_select,
                .help = "Read ML/DOOM/DOOM1.WAD (or allocate 4 MB) and report memory.",
                .help2 = "Runs in a low-priority worker task.",
            },
            {
                .name = "Free loaded buffer",
                .select = dt_free_select,
                .help = "Release the buffer allocated by the load test.",
            },
            {
                .name = "Pool free",
                .select = dt_pool_select,
                .help = "Query the shoot pool free and largest contiguous block.",
            },
            {
                .name = "Zone MB",
                .priv = &dt_zone_mb,
                .min = 1,
                .max = 16,
                .help = "Size for Alloc zone (simulates Doom's zone memory).",
            },
            {
                .name = "Alloc zone",
                .select = dt_zone_alloc_select,
                .help = "Allocate and hold the zone while the display test runs.",
            },
            {
                .name = "Free zone",
                .select = dt_zone_free_select,
                .help = "Release the held zone.",
            },
            {
                .name = "Planes",
                .priv = &dt_planes,
                .min = 0,
                .max = 2,
                .help = "0 = both descriptors, 1 = descriptor 1, 2 = descriptor 0.",
            },
            {
                .name = "Upload",
                .priv = &dt_upload,
                .min = 0,
                .max = 1,
                .help = "0 = convert into each plane, 1 = convert once and copy.",
            },
            {
                .name = "Write path",
                .priv = &dt_cacheable,
                .min = 0,
                .max = 1,
                .help = "0 = raw descriptor base, 1 = cacheable alias plus clean.",
            },
            {
                .name = "Fast present",
                .priv = &dt_fast,
                .min = 0,
                .max = 1,
                .help = "1 = 32-bit packed stores (four source pixels = 12 bytes).",
            },
            {
                .name = "FPS",
                .priv = &dt_target_fps,
                .min = 5,
                .max = 30,
                .help = "Target frame rate for the display test.",
            },
            {
                .name = "Duration",
                .priv = &dt_duration_s,
                .min = 5,
                .max = 60,
                .help = "Seconds before the test stops itself.",
            },
            {
                .name = "Hold test",
                .priv = &dt_hold,
                .min = 0,
                .max = 1,
                .help = "Freeze one frame for 800 ms and detect Canon writes.",
            },
            {
                .name = "Status",
                .update = dt_status_update,
                .help = "Frame rate and per-stage timings.",
            },
            {
                .name = "Detail",
                .update = dt_detail_update,
                .help = "Descriptor addresses, changes and hold-test result.",
            },
            {
                .name = "Memory",
                .update = dt_memory_update,
                .help = "WAD, zone, and shoot-pool free memory.",
            },
            {
                .name = "Write log",
                .select = dt_log_select,
                .help = "Write ML/LOGS/DOOMTEST.LOG after the menu closes.",
            },
            MENU_EOL
        }
    }
};

static unsigned int doomtest_init(void)
{
    menu_add("Games", doomtest_menu, COUNT(doomtest_menu));
    dt_logf("init");
    return 0;
}

static unsigned int doomtest_deinit(void)
{
    dt_keys_active = 0;
    dt_display_request_stop();

    for (int i = 0; i < 100 && dt_running; i++)
        msleep(50);

    for (int i = 0; i < 100 && dt_load_running; i++)
        msleep(50);

    if (dt_zone_buf)
    {
        free(dt_zone_buf);
        dt_zone_buf = 0;
        dt_zone_size = 0;
    }

    if (dt_load_buf && !dt_load_running)
    {
        free(dt_load_buf);
        dt_load_buf = 0;
        dt_load_size = 0;
    }

    dt_logf("deinit running=%d load=%d", dt_running, dt_load_running);
    dt_log_flush_async();
    dt_log_wait();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(doomtest_init)
    MODULE_DEINIT(doomtest_deinit)
    MODULE_LONGNAME("Doom playback YUV test")
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS_RAW, dt_keypress, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(dt_planes)
    MODULE_CONFIG(dt_upload)
    MODULE_CONFIG(dt_cacheable)
    MODULE_CONFIG(dt_target_fps)
    MODULE_CONFIG(dt_duration_s)
    MODULE_CONFIG(dt_hold)
    MODULE_CONFIG(dt_fast)
    MODULE_CONFIG(dt_zone_mb)
MODULE_CONFIGS_END()
