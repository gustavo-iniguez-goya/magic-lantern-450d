/**
 * lvstack JPEG decode and 4x4-binned running average.
 *
 * picojpeg decodes the 848x560 LiveView JPEG MCU by MCU.  Luma is averaged
 * over each 4x4 source block and folded into an 8-bit exponential moving
 * average.  That is enough for the camera's 4-bit / 720x240 overlay and keeps
 * both memory (about 30 KB for 848x560) and CPU low.
 *
 * The decoder scaffold (memory source, validation, MCU loop) is shared:
 * modules/3rdparty/jpeg-common.
 */

#include "lvstack.h"
#include "picojpeg.h"
#include "jpeg_common.h"
#include <yuv12.h>

/* Number of frames folded into the current accumulator.  Kept separate from
 * the global lvstack_frames counter so a dimension change does not disturb
 * the status/FPS display. */
static int lvstack_acc_frames;

int lvstack_decode_accumulate(const uint8_t* data, int size)
{
    if (!data || size <= 0 || !lvstack_accum)
        return -1;

    jpeg_dec_t d;
    int r = jpeg_open(&d, data, size, 1);
    if (r != 0)
        return r;

    if (d.info.m_width > LVSTACK_MAX_W || d.info.m_height > LVSTACK_MAX_H)
        return -2;

    /* reduce=1 returns one DC sample per 8x8 block.  For 848x560 4:2:0 that
     * is 106x70, which is coarse but fast: full IDCT took about 2 s on this
     * camera.  Keep it for the "live" preview. */
    int aw = d.info.m_MCUSPerRow * d.blocks_x;
    int ah = d.info.m_MCUSPerCol * d.blocks_y;

    if (aw <= 0 || ah <= 0 ||
        aw > LVSTACK_ACC_MAX_W || ah > LVSTACK_ACC_MAX_H)
        return -2;

    if (aw != lvstack_acc_w || ah != lvstack_acc_h)
    {
        lvstack_acc_w = aw;
        lvstack_acc_h = ah;
        memset(lvstack_accum, 0, (size_t)aw * ah);
        lvstack_acc_frames = 0;
    }

    int first = (lvstack_acc_frames == 0);
    int shift = lvstack_get_shift();
    if (shift < 1) shift = 1;
    if (shift > 7) shift = 7;
    int half = 1 << (shift - 1);

    while ((r = jpeg_next(&d)) == 1)
    {
        for (int by = 0; by < d.blocks_y; by++)
        {
            for (int bx = 0; bx < d.blocks_x; bx++)
            {
                const uint8_t* R = jpeg_block(&d, by, bx, 0);
                const uint8_t* G = (d.info.m_comps == 1)
                                 ? R : jpeg_block(&d, by, bx, 1);
                const uint8_t* B = (d.info.m_comps == 1)
                                 ? R : jpeg_block(&d, by, bx, 2);
                if (!R || !G || !B)
                    continue;

                int luma = yuv12_luma(R[0], G[0], B[0]);

                int ax = d.mx * d.blocks_x + bx;
                int ay = d.my * d.blocks_y + by;
                if (ax >= aw || ay >= ah)
                    continue;

                int idx = ay * aw + ax;

                if (first)
                {
                    lvstack_accum[idx] = (uint8_t)luma;
                }
                else
                {
                    int delta = luma - lvstack_accum[idx];
                    lvstack_accum[idx] += (delta + half) >> shift;
                }
            }
        }
    }

    if (r < 0)
        return r;
    if (jpeg_finish(&d) != 0)
        return -4;

    lvstack_acc_frames++;
    lvstack_frames++;
    return 0;
}
