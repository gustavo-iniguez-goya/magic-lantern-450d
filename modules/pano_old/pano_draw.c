/**
 * pano_draw - LiveView ghost geometry, drawing and strip backup.
 *
 * The 450D shares one 4-bit BMP framebuffer with Canon's GUI.  The ghost is
 * drawn as sparse edge blocks, not a filled rectangle, and the affected strip
 * is saved before the first draw so it can be restored between frames.
 */

#include "pano.h"

/* On the VxWorks 4-bit framebuffer, each byte holds two horizontal pixels,
 * and BMPPITCH is in bytes.  BMP_W_PLUS is 721 on this port, so using it as an
 * inclusive x limit would address byte 360 of a 360-byte row. */
#ifdef CONFIG_VXWORKS
#define PANO_MAX_X              (BMPPITCH * 2 - 1)
#define PANO_MAX_Y              (BMP_H_PLUS - 1)
#define PANO_BACKUP_ROWS_MAX    (BMP_VRAM_SIZE / BMPPITCH)
#else
#define PANO_MAX_X              (BMP_W_PLUS - 1)
#define PANO_MAX_Y              (BMP_H_PLUS - 1)
#define PANO_BACKUP_ROWS_MAX    (BMP_VRAM_SIZE / BMPPITCH)
#endif

typedef struct
{
    int ax;
    int ay;
    int W;
    int H;
    int gx0;
    int gy0;
    int gx1;
    int gy1;
    int sx0;
    int sx1;
    int shift;
} pano_geom_t;

/* Output-position maps for the ghost.  The draw loop used one division per
 * row and one or two per edge pixel; at -Os each is a call to __aeabi_idiv
 * (PITFALLS 3.21).  Rebuilt only when the geometry changes. */
#define PANO_MAP_MAX_W  PANO_MAX_THUMB_W
#define PANO_MAP_MAX_H  PANO_MAX_THUMB_H
#ifdef FEATURE_ROM_JPEG_DECODER
#undef PANO_MAP_MAX_W
#undef PANO_MAP_MAX_H
#define PANO_MAP_MAX_W  PANO_HW_MAX_W
#define PANO_MAP_MAX_H  PANO_HW_MAX_H
#endif

static int16_t pano_map_x[PANO_MAP_MAX_W + 1];
static int16_t pano_map_y[PANO_MAP_MAX_H + 1];
static int16_t pano_map_xc[PANO_MAP_MAX_W];
static int16_t pano_map_yc[PANO_MAP_MAX_H];
static int pano_map_w = -1;
static int pano_map_h = -1;
static int pano_map_W = -1;
static int pano_map_H = -1;

static int pano_build_maps(int w, int h, int W, int H)
{
    if (w == pano_map_w && h == pano_map_h &&
        W == pano_map_W && H == pano_map_H)
        return 1;

    if (w <= 0 || h <= 0 || W <= 0 || H <= 0 ||
        w > PANO_MAP_MAX_W || h > PANO_MAP_MAX_H)
        return 0;

    ml_scale_edges_1d(pano_map_x, w, W);
    ml_scale_edges_1d(pano_map_y, h, H);

    for (int sx = 0; sx < w; sx++)
        pano_map_xc[sx] = (int16_t)((sx * W + W / 2) / w);
    for (int sy = 0; sy < h; sy++)
        pano_map_yc[sy] = (int16_t)((sy * H + H / 2) / h);

    pano_map_w = w;
    pano_map_h = h;
    pano_map_W = W;
    pano_map_H = H;
    return 1;
}

/* Display-position to fill-luma maps.  The BMP stores two horizontal pixels
 * per byte and two logical rows per physical row, so the fill is drawn in
 * physical pixels (720x240 on this port) rather than in 720x480 logical
 * coordinates.  Rebuilt only when the geometry or luma size changes. */
#define PANO_FILL_X_MAX  BMP_W_PLUS
#define PANO_FILL_Y_MAX  ((BMP_H_PLUS + 1) / 2)

static int16_t pano_fill_x[PANO_FILL_X_MAX];
static int16_t pano_fill_y[PANO_FILL_Y_MAX];
static int pano_fill_map_lw = -1;
static int pano_fill_map_lh = -1;
static int pano_fill_map_W = -1;
static int pano_fill_map_H = -1;
static int pano_fill_map_shift;
static int pano_fill_map_ax;
static int pano_fill_map_ay;

static int pano_build_fill_maps(const pano_frame_t* frame, const pano_geom_t* g)
{
    if (!frame || !g || !frame->luma || frame->lw <= 0 || frame->lh <= 0 ||
        frame->lw > PANO_FILL_MAX_W || frame->lh > PANO_FILL_MAX_H)
        return 0;

    int lw = frame->lw;
    int lh = frame->lh;

    if (lw == pano_fill_map_lw && lh == pano_fill_map_lh &&
        g->W == pano_fill_map_W && g->H == pano_fill_map_H &&
        g->shift == pano_fill_map_shift &&
        g->ax == pano_fill_map_ax && g->ay == pano_fill_map_ay)
        return 1;

    int16_t lmap_x[PANO_FILL_MAX_W + 1];
    int16_t lmap_y[PANO_FILL_MAX_H + 1];

    ml_scale_edges_1d(lmap_x, lw, g->W);
    ml_scale_edges_1d(lmap_y, lh, g->H);

    for (int i = 0; i < PANO_FILL_X_MAX; i++)
        pano_fill_x[i] = -1;
    for (int i = 0; i < PANO_FILL_Y_MAX; i++)
        pano_fill_y[i] = -1;

    for (int sx = 0; sx < lw; sx++)
    {
        int dx0 = g->ax + g->shift + lmap_x[sx];
        int dx1 = g->ax + g->shift + lmap_x[sx + 1];

        for (int x = dx0; x < dx1; x++)
            if (x >= 0 && x < PANO_FILL_X_MAX)
                pano_fill_x[x] = (int16_t)sx;
    }

    for (int sy = 0; sy < lh; sy++)
    {
        int dy0 = g->ay + lmap_y[sy];
        int dy1 = g->ay + lmap_y[sy + 1];

        for (int y = dy0; y < dy1; y++)
        {
            int py = y >> 1;
            if (py >= 0 && py < PANO_FILL_Y_MAX)
                pano_fill_y[py] = (int16_t)sy;
        }
    }

    pano_fill_map_lw = lw;
    pano_fill_map_lh = lh;
    pano_fill_map_W = g->W;
    pano_fill_map_H = g->H;
    pano_fill_map_shift = g->shift;
    pano_fill_map_ax = g->ax;
    pano_fill_map_ay = g->ay;
    return 1;
}

static uint8_t* pano_backup;
static int pano_backup_cols;
static int pano_backup_rows;
static int pano_backup_bx0;
static int pano_backup_by0;
static int pano_backup_gx0;
static int pano_backup_gy0;
static int pano_backup_gx1;
static int pano_backup_gy1;

static int pano_drawn;
static const pano_frame_t* pano_drawn_frame;
static const uint8_t* pano_drawn_edge;
static const uint8_t* pano_drawn_luma;
static int pano_drawn_overlap;
static int pano_drawn_direction;
static int pano_drawn_style = -1;
static int pano_drawn_fill = -1;

static int pano_status_drawn;
static uint32_t pano_status_last_draw;
static char pano_status_text[64];

static int pano_can_draw(void)
{
    if (!lv)
        return 0;
    if (PLAY_MODE)
        return 0;
    if (gui_menu_shown())
        return 0;
    if (!get_global_draw())
        return 0;
    if (is_intervalometer_running())
        return 0;
    return 1;
}

static void pano_backup_free(void)
{
    if (pano_backup)
    {
        free(pano_backup);
        pano_backup = 0;
    }
    pano_backup_cols = 0;
    pano_backup_rows = 0;
}

static void pano_backup_release_rect(void)
{
    pano_backup_bx0 = 0;
    pano_backup_by0 = 0;
    pano_backup_gx0 = 0;
    pano_backup_gy0 = 0;
    pano_backup_gx1 = 0;
    pano_backup_gy1 = 0;
}

static int pano_backup_take(uint8_t* vram, const pano_geom_t* g)
{
#ifdef CONFIG_VXWORKS
    int bx0 = g->gx0 / 2;
    int bx1 = g->gx1 / 2;
    int by0 = g->gy0 / 2;
    int by1 = g->gy1 / 2;
#else
    int bx0 = g->gx0;
    int bx1 = g->gx1;
    int by0 = g->gy0;
    int by1 = g->gy1;
#endif

    int cols = bx1 - bx0 + 1;
    int rows = by1 - by0 + 1;

    if (!vram || cols <= 0 || rows <= 0 ||
        cols > BMPPITCH || rows > PANO_BACKUP_ROWS_MAX)
        return 0;

    pano_backup_free();
    pano_backup = malloc(cols * rows);
    if (!pano_backup)
        return 0;

    for (int r = 0; r < rows; r++)
        memcpy(pano_backup + r * cols, vram + (by0 + r) * BMPPITCH + bx0, cols);

    pano_backup_cols = cols;
    pano_backup_rows = rows;
    pano_backup_bx0 = bx0;
    pano_backup_by0 = by0;
    pano_backup_gx0 = g->gx0;
    pano_backup_gy0 = g->gy0;
    pano_backup_gx1 = g->gx1;
    pano_backup_gy1 = g->gy1;
    return 1;
}

static void pano_backup_restore(uint8_t* vram)
{
    if (!vram || !pano_backup || pano_backup_cols <= 0 ||
        pano_backup_rows <= 0)
        return;

    for (int r = 0; r < pano_backup_rows; r++)
        memcpy(vram + (pano_backup_by0 + r) * BMPPITCH + pano_backup_bx0,
               pano_backup + r * pano_backup_cols,
               pano_backup_cols);
}

static int pano_compute_geom(const pano_frame_t* frame, int overlap,
                             int direction, pano_geom_t* g)
{
    if (!frame || !frame->edge || frame->w <= 0 || frame->h <= 0 || !g)
        return 0;

    /* Refresh the display rectangle. */
    get_yuv422_vram();

    int W = os.x_ex;
    int H = os.y_ex;
    if (W <= 0 || H <= 0)
    {
        W = 720;
        H = 480;
    }

    g->ax = os.x0;
    g->ay = os.y0;
    g->W = W;
    g->H = H;

    if (overlap < 1)
        overlap = 1;
    if (overlap > 100)
        overlap = 100;

    int oW = W * overlap / 100;
    if (oW < 1)
        oW = 1;
    if (oW > W)
        oW = W;

    int strip_src = oW * frame->w / W;
    if (strip_src < 1)
        strip_src = 1;
    if (strip_src > frame->w)
        strip_src = frame->w;

    if (direction == PANO_DIR_LR)
    {
        /* L to R: put the ghost on the left side.  The previous frame's
         * right overlap strip is what the next left-side LiveView content
         * must match. */
        g->shift = -(W - oW);
        g->sx0 = frame->w - strip_src;
        g->sx1 = frame->w - 1;
    }
    else
    {
        /* R to L: mirror the strip to the right side. */
        g->shift = W - oW;
        g->sx0 = 0;
        g->sx1 = strip_src - 1;
    }

    int x0 = g->ax + g->shift + g->sx0 * W / frame->w;
    int x1 = g->ax + g->shift + (g->sx1 + 1) * W / frame->w - 1;
    int y0 = g->ay;
    int y1 = g->ay + H - 1;

    if (x0 > x1)
    {
        int t = x0;
        x0 = x1;
        x1 = t;
    }

    if (x0 < g->ax)
        x0 = g->ax;
    if (x1 > g->ax + W - 1)
        x1 = g->ax + W - 1;
    if (y0 < g->ay)
        y0 = g->ay;
    if (y1 > g->ay + H - 1)
        y1 = g->ay + H - 1;

    if (x0 < BMP_W_MINUS)
        x0 = BMP_W_MINUS;
    if (y0 < BMP_H_MINUS)
        y0 = BMP_H_MINUS;
    if (x1 > PANO_MAX_X)
        x1 = PANO_MAX_X;
    if (y1 > PANO_MAX_Y)
        y1 = PANO_MAX_Y;

    if (x1 < x0 || y1 < y0)
        return 0;

    g->gx0 = x0;
    g->gy0 = y0;
    g->gx1 = x1;
    g->gy1 = y1;
    return 1;
}

static void pano_draw_block(uint8_t* vram, int x0, int y0, int x1, int y1,
                            int color)
{
    if (!vram)
        return;

    if (x0 < BMP_W_MINUS) x0 = BMP_W_MINUS;
    if (y0 < BMP_H_MINUS) y0 = BMP_H_MINUS;
    if (x1 > PANO_MAX_X) x1 = PANO_MAX_X;
    if (y1 > PANO_MAX_Y) y1 = PANO_MAX_Y;
    if (x1 < x0 || y1 < y0)
        return;

    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            bmp_putpixel_fast(vram, x, y, color);
}

static void pano_draw_selected(const pano_frame_t* frame, const pano_geom_t* g,
                               uint8_t* vram, int color)
{
    if (!frame || !frame->edge || !g || !vram ||
        frame->w < 1 || frame->h < 1)
        return;

    int w = frame->w;
    int h = frame->h;
    int sx0 = g->sx0;
    int sx1 = g->sx1;

    if (sx0 < 0) sx0 = 0;
    if (sx1 >= w) sx1 = w - 1;
    if (sx0 > sx1)
        return;

    if (!pano_build_maps(w, h, g->W, g->H))
        return;

    for (int sy = 0; sy < h; sy++)
    {
        int y0 = g->ay + (int)pano_map_y[sy];
        int y1 = g->ay + (int)pano_map_y[sy + 1] - 1;
        if (y1 < y0)
            y1 = y0;
        if (y1 < g->gy0 || y0 > g->gy1)
            continue;

        if (y0 < g->gy0) y0 = g->gy0;
        if (y1 > g->gy1) y1 = g->gy1;

        int yc = g->ay + (int)pano_map_yc[sy];

        for (int sx = sx0; sx <= sx1; sx++)
        {
            int idx = sy * w + sx;
            if (!(frame->edge[idx >> 3] & (1 << (idx & 7))))
                continue;

            int dx0, dx1, dy0, dy1;

            if (pano_style == PANO_STYLE_THIN)
            {
                int xc = g->ax + g->shift + (int)pano_map_xc[sx];

                dx0 = xc;
                dx1 = xc + 1;
                dy0 = yc;
                dy1 = yc + 1;
            }
            else
            {
                dx0 = g->ax + g->shift + (int)pano_map_x[sx];
                dx1 = g->ax + g->shift + (int)pano_map_x[sx + 1] - 1;
                if (dx1 < dx0)
                    dx1 = dx0;
                dy0 = y0;
                dy1 = y1;
            }

            if (dx1 < g->gx0 || dx0 > g->gx1 ||
                dy1 < g->gy0 || dy0 > g->gy1)
                continue;

            if (dx0 < g->gx0) dx0 = g->gx0;
            if (dx1 > g->gx1) dx1 = g->gx1;
            if (dy0 < g->gy0) dy0 = g->gy0;
            if (dy1 > g->gy1) dy1 = g->gy1;

            pano_draw_block(vram, dx0, dy0, dx1, dy1, color);
        }
    }
}

/* Faint stippled preview of the previous frame, drawn under the edges.
 * There is no alpha in the 4-bit BMP, so the fill is an ordered luma dither:
 * brighter pixels get more dots.  Faint is a light stipple; Normal is about
 * twice as dense.  Only set pixels are touched, so the LV image stays
 * visible and other overlays are preserved. */
static void pano_draw_fill_selected(const pano_frame_t* frame,
                                    const pano_geom_t* g,
                                    uint8_t* vram, int color)
{
    if (!frame || !frame->luma || !g || !vram ||
        frame->lw < 1 || frame->lh < 1)
        return;

    if (!pano_build_fill_maps(frame, g))
        return;

    static const uint8_t bayer[4][4] =
    {
        {  0,  8,  2, 10 },
        { 12,  4, 14,  6 },
        {  3, 11,  1,  9 },
        { 15,  7, 13,  5 },
    };

    int shift = (pano_fill == PANO_FILL_NORMAL) ? 5 : 6;
    uint8_t col = (uint8_t)(D2V(color) & 0x0F);

    int py0 = g->gy0 >> 1;
    int py1 = g->gy1 >> 1;
    if (py0 < 0) py0 = 0;
    if (py1 >= PANO_FILL_Y_MAX) py1 = PANO_FILL_Y_MAX - 1;

    int x0 = g->gx0;
    int x1 = g->gx1;
    if (x0 < 0) x0 = 0;
    if (x1 >= PANO_FILL_X_MAX) x1 = PANO_FILL_X_MAX - 1;

    for (int py = py0; py <= py1; py++)
    {
        int sy = pano_fill_y[py];
        if (sy < 0)
            continue;

        const uint8_t* lrow = frame->luma + sy * frame->lw;
        uint8_t* brow = vram + py * BMPPITCH;

        for (int x = x0; x <= x1; x++)
        {
            int sx = pano_fill_x[x];
            if (sx < 0)
                continue;

            /* +1 keeps a faint floor so dark areas still show something. */
            int t = (lrow[sx] >> shift) + 1;
            if (bayer[py & 3][x & 3] >= t)
                continue;

            uint8_t* p = brow + (x >> 1);
            uint8_t b = *p;

            if (x & 1)
                b = (b & 0x0F) | (uint8_t)(col << 4);
            else
                b = (b & 0xF0) | col;

            *p = b;
        }
    }
}

int pano_draw_ghost(const pano_frame_t* frame, int overlap, int direction,
                    int force)
{
    if (!frame || !frame->edge || !pano_can_draw())
        return 0;

    pano_geom_t g;
    if (!pano_compute_geom(frame, overlap, direction, &g))
    {
        pano_draw_restore();
        return 0;
    }

    int geometry_changed =
        !pano_drawn ||
        g.gx0 != pano_backup_gx0 || g.gy0 != pano_backup_gy0 ||
        g.gx1 != pano_backup_gx1 || g.gy1 != pano_backup_gy1;

    if (pano_drawn &&
        (force || geometry_changed ||
         frame != pano_drawn_frame || frame->edge != pano_drawn_edge ||
         frame->luma != pano_drawn_luma ||
         overlap != pano_drawn_overlap || direction != pano_drawn_direction ||
         pano_style != pano_drawn_style || pano_fill != pano_drawn_fill))
    {
        pano_draw_restore();
    }

    int took_backup = 0;

    BMP_LOCK(
        uint8_t* vram = bmp_vram();
        if (vram && !pano_drawn)
        {
            took_backup = pano_backup_take(vram, &g);
            pano_drawn = 1;
        }
        if (vram)
        {
            if (pano_fill)
                pano_draw_fill_selected(frame, &g, vram, COLOR_GREEN1);
            if (pano_ghost)
                pano_draw_selected(frame, &g, vram, COLOR_GREEN1);
        }
    )

    pano_drawn_frame = frame;
    pano_drawn_edge = frame->edge;
    pano_drawn_luma = frame->luma;
    pano_drawn_overlap = overlap;
    pano_drawn_direction = direction;
    pano_drawn_style = pano_style;
    pano_drawn_fill = pano_fill;

    if (!took_backup && !pano_backup)
    {
        /* Without a backup we can still draw, but restore will have to ask
         * ML to repaint the screen. */
        pano_drawn = 1;
    }

    return 1;
}

void pano_draw_restore(void)
{
    int need_full_redraw = pano_drawn && !pano_backup;

    if (pano_backup)
    {
        BMP_LOCK(
            uint8_t* vram = bmp_vram();
            pano_backup_restore(vram);
        )
        pano_backup_free();
    }

    pano_backup_release_rect();
    pano_drawn = 0;
    pano_drawn_frame = 0;
    pano_drawn_edge = 0;
    pano_drawn_luma = 0;
    pano_drawn_style = -1;
    pano_drawn_fill = -1;
    pano_status_drawn = 0;

    /* A failed backup allocation must not leave unrecoverable ghost pixels. */
    if (need_full_redraw)
        redraw();
}

void pano_draw_discard(void)
{
    pano_backup_free();
    pano_backup_release_rect();
    pano_drawn = 0;
    pano_drawn_frame = 0;
    pano_drawn_edge = 0;
    pano_drawn_luma = 0;
    pano_drawn_style = -1;
    pano_drawn_fill = -1;
    pano_status_drawn = 0;
}

void pano_draw_status(const char* text)
{
    if (!text || !text[0] || !pano_can_draw())
        return;

    uint32_t now = get_ms_clock_value();
    int changed = !pano_status_drawn || strcmp(text, pano_status_text) != 0;

    if (!changed && now - pano_status_last_draw < 250)
        return;

    snprintf(pano_status_text, sizeof(pano_status_text), "%s", text);
    pano_status_last_draw = now;
    pano_status_drawn = 1;

    int x = os.x0 + 10;
    int y = os.y0 + 8;
    if (x < BMP_W_MINUS) x = BMP_W_MINUS;
    if (y < BMP_H_MINUS) y = BMP_H_MINUS;
    if (x > PANO_MAX_X) x = PANO_MAX_X;
    if (y > PANO_MAX_Y) y = PANO_MAX_Y;

    BMP_LOCK(
        bmp_printf(FONT(FONT_MONO_20, COLOR_YELLOW, 0), x, y, "%s", text);
    )
}
