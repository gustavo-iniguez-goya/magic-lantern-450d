/*
 * lvfocus_draw - fast 4-bit BMP overlay drawing for lvfocus.
 *
 * The decode task publishes a 1-bit edge mask; this file keeps two masks
 * (front/back) and repaints the cached front mask every ~20 ms so Canon's
 * display refresh does not make the dots blink.
 */

#undef MODULE
#include "lvfocus.h"
#define MODULE

static uint8_t  lvfocus_mask[2][LVFOCUS_MASK_BYTES];
static int      lvfocus_mask_w[2];
static int      lvfocus_mask_h[2];
static volatile int lvfocus_mask_front = -1;
static volatile int lvfocus_mask_back;

static int      lvfocus_dirty_off[LVFOCUS_MAX_DIRTY];
static uint16_t lvfocus_dirty_val[LVFOCUS_MAX_DIRTY];
static int      lvfocus_dirty_count;
static uint8_t* lvfocus_dirty_bvram;

/* The focus box and bar are also drawn into the overlay, but they are not
 * part of the edge mask.  Record every byte they overwrite so they can be
 * restored on the next repaint and when the module is disabled. */
static int      lvfocus_ov_off[LVFOCUS_MAX_OVERLAY];
static uint8_t  lvfocus_ov_old[LVFOCUS_MAX_OVERLAY];
static uint8_t  lvfocus_ov_new[LVFOCUS_MAX_OVERLAY];
static int      lvfocus_ov_count;
static uint8_t* lvfocus_ov_bvram;

int lvfocus_last_thr = 0;

/* Output-position maps.  The draw loop used one division per row plus one per
 * edge pixel; at -Os a constant division is a call to __aeabi_idiv (PITFALLS
 * 3.21).  The mask is 1/8 scale, so the cost is normally small, but a noisy
 * scene fills the mask and Detail mode decodes at full size.  Precompute the
 * two maps once per geometry change. */
static int16_t lvfocus_map_x[LVFOCUS_MAX_LUMA_W];
static int16_t lvfocus_map_y[LVFOCUS_MAX_LUMA_H];
static int lvfocus_map_w = -1;
static int lvfocus_map_h = -1;
static int lvfocus_map_aw = -1;
static int lvfocus_map_ah = -1;

static int lvfocus_color_index(void)
{
    switch (lvfocus_color)
    {
        case 0:  return COLOR_RED;
        case 1:  return 7;          /* green */
        case 2:  return COLOR_BLUE;
        case 3:  return 5;          /* cyan */
        case 4:  return 14;         /* magenta */
        case 5:  return 15;         /* yellow */
        default: return COLOR_RED;
    }
}

void lvfocus_map_publish(const uint8_t* mask, int w, int h, int edges, int thr)
{
    if (!mask || w <= 0 || h <= 0 ||
        w > LVFOCUS_MAX_LUMA_W || h > LVFOCUS_MAX_LUMA_H)
        return;

    int bytes = (w * h + 7) / 8;
    int b = lvfocus_mask_back;

    memcpy(lvfocus_mask[b], mask, bytes);
    lvfocus_mask_w[b] = w;
    lvfocus_mask_h[b] = h;
    lvfocus_last_thr = thr;

    lvfocus_mask_front = b;
    lvfocus_mask_back = b ^ 1;
}

static void lvfocus_restore_dirty(void)
{
    if (!lvfocus_dirty_count)
        return;

    uint8_t* bvram = bmp_vram();
    if (!bvram || bvram != lvfocus_dirty_bvram)
    {
        lvfocus_dirty_count = 0;
        lvfocus_dirty_bvram = 0;
        return;
    }

    uint8_t* mirror = get_bvram_mirror();
    if (!mirror)
    {
        lvfocus_dirty_count = 0;
        lvfocus_dirty_bvram = 0;
        return;
    }

    BMP_LOCK(
        for (int i = 0; i < lvfocus_dirty_count; i++)
        {
            int off = lvfocus_dirty_off[i];
            uint8_t* bp = bvram + off;
            uint8_t* mp = mirror + off;
            uint8_t old0 = lvfocus_dirty_val[i] & 0xFF;
            uint8_t old1 = (lvfocus_dirty_val[i] >> 8) & 0xFF;

            if (bp[0] == mp[0] && bp[BMPPITCH] == mp[BMPPITCH])
            {
                bp[0] = mp[0] = old0;
                bp[BMPPITCH] = mp[BMPPITCH] = old1;
            }
        }
    )

    lvfocus_dirty_count = 0;
    lvfocus_dirty_bvram = 0;
}

void lvfocus_map_restore(void)
{
    lvfocus_restore_dirty();
    lvfocus_mask_front = -1;
}

static void lvfocus_ov_put(uint8_t* bvram, int off, uint8_t color4)
{
    if (off < 0 || off >= BMP_VRAM_SIZE)
        return;
    if (lvfocus_ov_count >= LVFOCUS_MAX_OVERLAY)
        return;

    uint8_t old = bvram[off];
    if (old == color4)
        return;

    lvfocus_ov_off[lvfocus_ov_count] = off;
    lvfocus_ov_old[lvfocus_ov_count] = old;
    lvfocus_ov_new[lvfocus_ov_count] = color4;
    lvfocus_ov_count++;
    bvram[off] = color4;
}

void lvfocus_overlay_restore(void)
{
    if (!lvfocus_ov_count)
        return;

    uint8_t* bvram = bmp_vram();
    if (bvram && bvram == lvfocus_ov_bvram)
    {
        BMP_LOCK(
            for (int i = 0; i < lvfocus_ov_count; i++)
            {
                int off = lvfocus_ov_off[i];
                if (bvram[off] == lvfocus_ov_new[i])
                    bvram[off] = lvfocus_ov_old[i];
            }
        )
    }

    lvfocus_ov_count = 0;
    lvfocus_ov_bvram = 0;
}

void lvfocus_overlay_rect(uint8_t color4, int x0, int y0, int x1, int y1)
{
    uint8_t* bvram = bmp_vram();
    if (!bvram)
        return;

    x0 = COERCE(x0, BMP_W_MINUS, BMP_W_PLUS - 2);
    x1 = COERCE(x1, BMP_W_MINUS, BMP_W_PLUS - 2);
    y0 = COERCE(y0, BMP_H_MINUS, BMP_H_PLUS - 2);
    y1 = COERCE(y1, BMP_H_MINUS, BMP_H_PLUS - 2);
    if (x1 < x0 || y1 < y0)
        return;

    lvfocus_ov_bvram = bvram;

    int xl = x0 >> 1, xr = x1 >> 1;
    int yt = y0 >> 1, yb = y1 >> 1;

    BMP_LOCK(
        for (int bx = xl; bx <= xr; bx++)
        {
            lvfocus_ov_put(bvram, bx + yt * BMPPITCH, color4);
            lvfocus_ov_put(bvram, bx + yb * BMPPITCH, color4);
        }
        for (int by = yt; by <= yb; by++)
        {
            lvfocus_ov_put(bvram, xl + by * BMPPITCH, color4);
            lvfocus_ov_put(bvram, xr + by * BMPPITCH, color4);
        }
    )
}

void lvfocus_overlay_fill(uint8_t color4, int x0, int y0, int x1, int y1)
{
    uint8_t* bvram = bmp_vram();
    if (!bvram)
        return;

    x0 = COERCE(x0, BMP_W_MINUS, BMP_W_PLUS - 2);
    x1 = COERCE(x1, BMP_W_MINUS, BMP_W_PLUS - 2);
    y0 = COERCE(y0, BMP_H_MINUS, BMP_H_PLUS - 2);
    y1 = COERCE(y1, BMP_H_MINUS, BMP_H_PLUS - 2);
    if (x1 < x0 || y1 < y0)
        return;

    lvfocus_ov_bvram = bvram;

    int xl = x0 >> 1, xr = x1 >> 1;
    int yt = y0 >> 1, yb = y1 >> 1;

    BMP_LOCK(
        for (int by = yt; by <= yb; by++)
        {
            int row = by * BMPPITCH;
            for (int bx = xl; bx <= xr; bx++)
                lvfocus_ov_put(bvram, bx + row, color4);
        }
    )
}

void lvfocus_draw_map(void)
{
    /* Always erase the previous dots first. */
    lvfocus_restore_dirty();

    int front = lvfocus_mask_front;
    if (front < 0)
        return;

    int w = lvfocus_mask_w[front];
    int h = lvfocus_mask_h[front];
    const uint8_t* mask = lvfocus_mask[front];
    if (!mask || w <= 0 || h <= 0)
        return;

    uint8_t* bvram = bmp_vram();
    uint8_t* mirror = get_bvram_mirror();
    if (!bvram || !mirror)
        return;

    lvfocus_dirty_bvram = bvram;

    int color = lvfocus_color_index();
    uint8_t vcolor = (uint8_t)(D2V(color) & 0x0F);
    uint8_t color4 = (uint8_t)((vcolor << 4) | vcolor);

    int ax = os.x0;
    int ay = os.y0;
    int aw = os.x_ex;
    int ah = os.y_ex;
    if (aw <= 0 || ah <= 0)
        return;

    if (w > LVFOCUS_MAX_LUMA_W || h > LVFOCUS_MAX_LUMA_H)
        return;

    if (lvfocus_map_w != w || lvfocus_map_aw != aw)
    {
        ml_scale_map_1d(lvfocus_map_x, w, aw);
        lvfocus_map_w = w;
        lvfocus_map_aw = aw;
    }
    if (lvfocus_map_h != h || lvfocus_map_ah != ah)
    {
        ml_scale_map_1d(lvfocus_map_y, h, ah);
        lvfocus_map_h = h;
        lvfocus_map_ah = ah;
    }

    BMP_LOCK(
        for (int y = 0; y < h; y++)
        {
            int by = ay + (int)lvfocus_map_y[y];
            if (by < BMP_H_MINUS || by >= BMP_H_PLUS - 2)
                continue;

            for (int x = 0; x < w; x++)
            {
                int bit = y * w + x;
                if (!(mask[bit >> 3] & (1 << (bit & 7))))
                    continue;

                int bx = ax + (int)lvfocus_map_x[x];
                if (bx < BMP_W_MINUS || bx >= BMP_W_PLUS - 2)
                    continue;

                int off = (bx >> 1) + (by >> 1) * BMPPITCH;
                uint8_t* bp = bvram + off;
                uint8_t* mp = mirror + off;

                if ((mp[0] & 0x88) || (mp[BMPPITCH] & 0x88))
                    continue;

                if (lvfocus_dirty_count >= LVFOCUS_MAX_DIRTY)
                    goto done;

                lvfocus_dirty_off[lvfocus_dirty_count] = off;
                lvfocus_dirty_val[lvfocus_dirty_count] =
                    (uint16_t)(bp[0] | (bp[BMPPITCH] << 8));
                lvfocus_dirty_count++;

                bp[0] = bp[BMPPITCH] = color4;
                mp[0] = mp[BMPPITCH] = color4;
            }
        }
done:
        ;
    )
}
