/**
 * mj_rec - LiveView entry and on-screen status.
 */

#include "mj_rec.h"

void mj_rec_draw_status(void)
{
    if (!lv || !DISPLAY_IS_ON || gui_menu_shown())
        return;

    static uint32_t last = 0;
    uint32_t now = get_ms_clock_value();
    if (now - last < 500)
        return;
    last = now;

    if (!mj_rec_started)
        bmp_printf(FONT_MED, 10, 10, "1/2 press to start video                       ");
    else
        bmp_printf(FONT_MED, 10, 10, "REC %d frames - 1/2 press to stop           ", FrameCount);

    bmp_printf(FONT_MED, 10, 30, "%d fps %s%s          ",
               mj_rec_get_fps(),
               mj_rec_size == 2 ? "720p" : mj_rec_size == 1 ? "480p" : "native",
               mj_rec_started ? " REC" : "");
}

int mj_rec_enter_lv(void)
{
    int tries;

    /* 1. Close ML's menu and give the GUI task time to run menu_close(). */
    if (gui_menu_shown())
    {
        gui_stop_menu();
        for (int i = 0; i < 40 && gui_menu_shown(); i++)
            msleep(50);
    }
    msleep(300);

    /* 2. Leave PLAY if needed. */
    if (PLAY_MODE)
    {
        fake_simple_button(BGMT_PLAY);
        for (int i = 0; i < 40 && PLAY_MODE; i++)
            msleep(50);
    }

    /* 3. ML's menu_close() leaves Canon's menu open when close_canon_menu()
     *    bails out on gui_state == GUISTATE_MENUDISP.  That is exactly the
     *    state the camera stayed in after the first Start.  Close it with the
     *    MENU button (and SetGUIRequestMode(0) as a fallback), checking after
     *    every attempt so we never toggle it back open. */
    for (tries = 0; tries < 3; tries++)
    {
        if (gui_state != GUISTATE_MENUDISP && CURRENT_GUI_MODE != GUIMODE_MENU)
            break;

        MJ_TRACE("closing Canon menu: state=%d mode=%d try=%d",
                 gui_state, CURRENT_GUI_MODE, tries);

        SetGUIRequestMode(0);
        msleep(150);

        if (gui_state != GUISTATE_MENUDISP && CURRENT_GUI_MODE != GUIMODE_MENU)
            break;

        fake_simple_button(BGMT_MENU);
        for (int i = 0; i < 20; i++)
        {
            if (gui_state != GUISTATE_MENUDISP && CURRENT_GUI_MODE != GUIMODE_MENU)
                break;
            msleep(50);
        }
    }
    msleep(200);

    /* 4. Enter LiveView, retrying if the first request was ignored. */
    for (tries = 0; tries < 3 && !lv; tries++)
    {
        MJ_TRACE("entering LV: state=%d mode=%d try=%d",
                 gui_state, CURRENT_GUI_MODE, tries);
        force_liveview();
        for (int i = 0; i < 60 && !lv; i++)
            msleep(50);
    }

    MJ_TRACE("enter LV result: lv=%d state=%d mode=%d",
             lv, gui_state, CURRENT_GUI_MODE);
    return lv;
}
