/**
 * mj_rec - ML menu entries and callbacks.
 */

#include "mj_rec.h"

static MENU_SELECT_FUNC(mj_rec_start_select)
{
    mj_rec_start_request = 1;
    MJ_TRACE("start requested (menu select)");
}

static MENU_SELECT_FUNC(mj_rec_stop_select)
{
    mj_rec_stop_request = 1;
    MJ_TRACE("stop requested (menu select)");
}

static MENU_UPDATE_FUNC(mj_rec_delay_display)
{
    MENU_SET_VALUE("%ds", mj_rec_get_delay());
}

static MENU_UPDATE_FUNC(mj_rec_fps_display)
{
    MENU_SET_VALUE("%d fps", mj_rec_get_fps());
}

static MENU_UPDATE_FUNC(mj_rec_size_display)
{
    MENU_SET_VALUE(mj_rec_size == 2 ? "720p (upscaled)" :
                   mj_rec_size == 1 ? "480p (upscaled)" : "Native 848x560");
}

static MENU_UPDATE_FUNC(mj_rec_lvq_display)
{
    int q = mj_rec_lvq_value();
    if (q < 2)
        MENU_SET_VALUE("Canon");
    else
        MENU_SET_VALUE("%d%s", q, mj_rec_lvq_instr_patched ? " (on)" : "");
}

static MENU_UPDATE_FUNC(mj_rec_start_display)
{
    MENU_SET_VALUE(mj_rec_started ? "recording..." : "ready");
}

static MENU_UPDATE_FUNC(mj_rec_stop_display)
{
    MENU_SET_VALUE(mj_rec_started ? "stop" : "not recording");
}

static MENU_UPDATE_FUNC(mj_rec_buffer_display)
{
    static const char* names[] = { "512 KB", "1 MB", "1.5 MB", "2 MB" };
    int i = mj_rec_buf_index;
    if (i < 0 || i > 3) i = 1;
    MENU_SET_VALUE("%s each", names[i]);
}

static MENU_UPDATE_FUNC(mj_rec_log_display)
{
    MENU_SET_VALUE(mj_rec_log_enabled ? "On" : "Off");
}

static MENU_UPDATE_FUNC(mj_rec_filecap_display)
{
    static const char* caps[] = { "1 GB", "2 GB", "3 GB", "4 GB" };
    int i = mj_rec_filecap_index;
    if (i < FILECAP_IDX_1GB || i > FILECAP_IDX_4GB) i = FILECAP_IDX_2GB;
    MENU_SET_VALUE("%s", caps[i]);
}

static MENU_UPDATE_FUNC(mj_rec_hook_display)
{
    MENU_SET_VALUE(mj_rec_hook_enabled ? "On (ROM)" : "Off (polling)");
}

static struct menu_entry mjrec_menu[] = {
    {
        .name = "Start recording",
        .select = menu_open_submenu,
        .help = "Start/stop MJPEG recording with the selected settings.",
        .children = (struct menu_entry[]) {
            {
                .name = "Start",
                .select = mj_rec_start_select,
                .update = mj_rec_start_display,
                .help = "Close the menu, enter LiveView if needed, and start recording.",
            },{
                .name = "Stop",
                .select = mj_rec_stop_select,
                .update = mj_rec_stop_display,
                .help = "Finalize and close the current AVI.",
            },{
                .name = "Delay",
                .priv = &mj_rec_delay_index,
                .max = 5,
                .choices = CHOICES("0", "1", "2", "3", "5", "10"),
                .update = mj_rec_delay_display,
                .help = "Delay recording in seconds.",
                .help2 = "",
            }, {
                .name = "FPS",
                .priv = &mj_rec_fps_index,
                .max = 4,
                .choices = CHOICES("24", "25", "30", "15", "20"),
                .update = mj_rec_fps_display,
                .help = "Output frame rate.",
                .help2 = "15/20 reduce the card data rate; use them if 24 drops frames.",
            },
            {
                .name = "Size",
                .priv = &mj_rec_size,
                .max = 2,
                .choices = CHOICES("Native 848x560", "480p (upscaled)", "720p (upscaled)"),
                .update = mj_rec_size_display,
                .help = "Native is the real JPEG size.",
                .help2 = "480p/720p only change the AVI header and are upscaled.",
            },
            {
                .name = "JPEG quality",
                .priv = &mj_rec_lvq_index,
                .max = 8,
                .choices = CHOICES("Canon", "87", "79", "72", "61", "50", "38", "26", "17"),
                .update = mj_rec_lvq_display,
                .help = "Lower the LiveView encoder qscale while recording.",
                .help2 = "Patches 0xFFBFA110 to move a table value into the qscale register; the table pointer is never touched. LV only, restored on Stop. Try 87, then 79/72/61.",
            },
            {
                .name = "Buffer",
                .priv = &mj_rec_buf_index,
                .max = 3,
                .choices = CHOICES("512 KB", "1 MB", "1.5 MB", "2 MB"),
                .update = mj_rec_buffer_display,
                .help = "Size of each of the two FIO buffers.",
                .help2 = "Larger buffers reduce SD write overhead but use more Canon heap. Applied on the next Start.",
            },
            {
                .name = "File size cap",
                .priv = &mj_rec_filecap_index,
                .max = 3,
                .choices = CHOICES("1 GB", "2 GB", "3 GB", "4 GB"),
                .update = mj_rec_filecap_display,
                .help = "Split to a new AVI at this size.",
                .help2 = "1-2 GB are safe; 3-4 GB are for testing.",
            },
            {
                .name = "Hook",
                .priv = &mj_rec_hook_enabled,
                .max = 1,
                .choices = CHOICES("Off (polling)", "On (ROM)"),
                .update = mj_rec_hook_display,
                .help = "Patch the LiveView JPEG path for per-frame capture.",
                .help2 = "Off uses polling; slower, but avoids the ROM patch/cache. Use it if Start crashes with many modules.",
            },
            {
                .name = "Log",
                .priv = &mj_rec_log_enabled,
                .max = 1,
                .choices = CHOICES("Off", "On"),
                .update = mj_rec_log_display,
                .help = "Write B:/MJREC.LOG.",
                .help2 = "Off by default to avoid card I/O from the poll task; ML_TRACE is controlled by Debug -> DebugMsg Log.",
            },
            MENU_EOL,
        },
    },
};

void mj_rec_menu_register(void)
{
    menu_add("Movie", mjrec_menu, COUNT(mjrec_menu));
}
