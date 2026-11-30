/**
 * doomgeneric platform backend for the 450D.
 */

#include <stdint.h>

#include <dryos.h>
#include <bmp.h>

extern unsigned char *DG_ScreenBuffer;

#include "dg_yuv.h"
#include "dg_input.h"

static uint32_t dg_fps_last;
static int dg_fps_frames;

static void dg_fps_tick(void)
{
    dg_fps_frames++;

    uint32_t now = (uint32_t)get_ms_clock_value();
    if (!dg_fps_last)
    {
        dg_fps_last = now;
        return;
    }

    if ((uint32_t)(now - dg_fps_last) < 1000)
        return;

    int fps = (dg_fps_frames * 1000) / (int)(now - dg_fps_last);
    dg_fps_last = now;
    dg_fps_frames = 0;

    set_ml_palette();
    BMP_LOCK(
        bmp_fill(COLOR_BG, 0, 0, 280, 30);
        bmp_printf(FONT(FONT_SANS_23, COLOR_WHITE, COLOR_BG), 6, 2,
                   "DOOM %d fps", fps);
    )
}

void DG_Init(void)
{
}

void DG_DrawFrame(void)
{
    dg_yuv_present(DG_ScreenBuffer);
    dg_fps_tick();
}

void DG_SleepMs(uint32_t ms)
{
    if (ms)
        msleep((int)ms);
}

uint32_t DG_GetTicksMs(void)
{
    return (uint32_t)get_ms_clock_value();
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    return dg_key_pop(pressed, key);
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;
}
