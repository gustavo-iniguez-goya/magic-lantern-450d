/* PPM screenshots */

#include "dryos.h"
#include "bmp.h"
#include "imgconv.h"
#include "beep.h"
#include "propvalues.h"
#include "screenshot.h"

#ifdef FEATURE_SCREENSHOT

#ifndef CONFIG_VXWORKS
int take_screenshot( char* filename, uint32_t mode )
{
    /* image buffers */
    uint8_t * rgb = 0;
    uint8_t * bmp_copy = 0;
    uint32_t * yuv_copy = 0;
    
    beep();
    info_led_on();
    
    /* what to save? */
    int save_bmp = mode & SCREENSHOT_BMP;
    int save_yuv = mode & SCREENSHOT_YUV;
    
    uint8_t* bvram = bmp_vram();
    uint32_t* lvram = (uint32_t*) get_yuv422_vram()->vram;
    
    if (!lvram)
    {
        /* can we save the YUV buffer? (it might be uninitialized, e.g. in photo mode before going to LV) */
        save_yuv = 0;
    }

    /* do a fast temporary copy of the VRAMs to minimize motion artifacts (tearing) */
    if (!bvram) goto err;
    bmp_copy = tmp_malloc(720 * 480);
    if (!bmp_copy) goto err;

    if (save_yuv)
    {
        /* The buffer size is height * pitch, not width * pitch: the pitch
         * already includes the full row stride. */
        size_t yuv_size = (size_t) vram_lv.height * vram_lv.pitch;
        yuv_copy = tmp_malloc(yuv_size);
        if (yuv_copy)
        {
            memcpy(yuv_copy, lvram, yuv_size);
        }
        else
        {
            /* YUV is optional; keep the BMP-only screenshot. */
            save_yuv = 0;
        }
    }

    for (int y = 0; y < 480; y++)
    {
        memcpy(bmp_copy + y*720, &bvram[BM(0,y)], 720);
    }

    /* setup output buffer */
    /* todo: support HDMI resolutions? */
    rgb = fio_malloc(720 * 480 * 3);
    if (!rgb) goto err;
    
    /* fill it with data */
    for (int y = 0; y < 480; y++)
    {
        for (int x = 0; x < 720; x++)
        {
            int p = 0;
            uint8_t Y = 0; int8_t U = 0; int8_t V = 0;
            uint32_t pal = 0; uint8_t opacity = 0;
            
            if (save_bmp)
            {
                /* get pixel at (x,y) */
                p = bmp_copy[x + y*720];
                
                /* get palette entry (including our DIGIC pokes, if any) */
                pal = shamem_read(LCD_Palette[3*p]);
                if (!pal) pal = LCD_Palette[3*p + 2];
                opacity = (pal >> 24) & 0xFF;
                Y = (pal >> 16) & 0xFF;
                U = (pal >>  8) & 0xFF;
                V = (pal >>  0) & 0xFF;
            }
            else
            {
                /* don't save BMP overlay => just pretend the entire palette is transparent */
                pal = 0x00FF0000;
            }
            
            uint32_t uyvy = 0;

            /* handle transparency (incomplete, needs more reverse engineering) */
            if (pal == 0x00FF0000) /* fully transparent */
            {
                if (save_yuv)
                {
                    uyvy = yuv422_get_pixel(yuv_copy, BM2LV(x,y)/2);
                }
                Y = UYVY_GET_AVG_Y(uyvy);
                U = UYVY_GET_U(uyvy);
                V = UYVY_GET_V(uyvy);
            }
            else if (opacity == 0 || opacity == 1)  /* semi-transparent? */
            {
                if (save_yuv)
                {
                    uyvy = yuv422_get_pixel(yuv_copy, BM2LV(x,y)/2);
                }
                uint8_t Y2 = UYVY_GET_AVG_Y(uyvy);
                int8_t U2 = UYVY_GET_U(uyvy);
                int8_t V2 = UYVY_GET_V(uyvy);
                
                Y = ((int)Y + (int)Y2) / 2;
                U = ((int)U + (int)U2) / 2;
                V = ((int)V + (int)V2) / 2;
            }
            /* other transparency codes? */
            
            /* convert to RGB */
            int R,G,B;
            yuv2rgb(Y, U, V, &R, &G, &B);
            
            /* copy to our buffer */
            rgb[(y*720 + x)*3    ] = R;
            rgb[(y*720 + x)*3 + 1] = G;
            rgb[(y*720 + x)*3 + 2] = B;
        }
    }
    info_led_off();

    /* no longer needed, output image created */
    free(bmp_copy); bmp_copy = 0;
    free(yuv_copy); yuv_copy = 0;

    /* output filename */
    char path[100];
    
    if (filename == SCREENSHOT_FILENAME_AUTO)
    {
        get_numbered_file_name("VRAM%d.PPM", 9999, path, sizeof(path));
    }
    else
    {
        if (strchr(filename, '%'))
        {
            get_numbered_file_name(filename, 9999, path, sizeof(path));
        }
        else
        {
            snprintf(path, sizeof(path), "%s", filename);
        }
    }

    FILE *f = FIO_CreateFile(path);
    if (!f)
    {
        goto err;
    }
    
    /* 8-bit RGB */
    my_fprintf(f, "P6\n720 480\n255\n");
    FIO_WriteFile(f, rgb, 720*480*3);
    FIO_CloseFile(f);
    free(rgb);
    return 1;

err:
    if (rgb) free(rgb);
    if (bmp_copy) free(bmp_copy);
    if (yuv_copy) free(yuv_copy);
    info_led_off();
    return 0;
}

#else
/* Canon EOS 450D (VxWorks): the BMP overlay is a 720x480 4-bit surface
 * stored as 360x240 bytes.  Each byte holds two horizontally adjacent
 * pixels (even x = low nibble, odd x = high nibble) and covers two screen
 * rows, so the same byte row is shown twice vertically. */
extern uint32_t LCD_Palette[];
#ifdef CONFIG_450D
extern int PB_Palette[];
#endif

struct screenshot_pal_entry
{
    uint8_t alpha;
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

/* The 450D BMP palette block is write-only on this port; PB_Palette[]
 * is the software mirror written by Canon and set_ml_palette(). */

/* Snapshot the active BMP palette once per capture. */
static void screenshot_build_palette(struct screenshot_pal_entry *lut)
{
    uint32_t pal[16];

#ifdef CONFIG_450D
    int valid = 0;

    /* The palette registers are write-only on this port, but PB_Palette[]
     * is the software mirror kept in sync by Canon and set_ml_palette(). */
    for (int i = 0; i < 16; i++)
    {
        uint32_t p = (uint32_t) PB_Palette[3*i + 2];
        pal[i] = p;

        /* ML/Canon palette entries use alpha 0..3.  Zero is the
         * transparent entry; 0xFFFFFFFF means the mirror is not populated. */
        if (p && p != 0xFFFFFFFF && ((p >> 24) & 0xFF) <= 3)
            valid++;
    }

    if (valid < 8)
    {
        /* PB mirror not populated - keep the old fallback. */
        for (int i = 0; i < 16; i++)
        {
            uint32_t p = shamem_read(LCD_Palette[3*i]);
            if (!p) p = LCD_Palette[3*i + 2];
            pal[i] = p;
        }
    }
#else
    /* Other VxWorks ports keep the previous palette source. */
    for (int i = 0; i < 16; i++)
    {
        uint32_t p = shamem_read(LCD_Palette[3*i]);
        if (!p) p = LCD_Palette[3*i + 2];
        pal[i] = p;
    }
#endif

    for (int i = 0; i < 16; i++)
    {
        uint32_t p = pal[i];

        int Y = (p >> 16) & 0xFF;
        int U = (p >>  8) & 0xFF;
        int V = (p >>  0) & 0xFF;
        int r, g, b;
        yuv2rgb(Y, U, V, &r, &g, &b);

        lut[i].alpha = (p >> 24) & 0xFF;
        lut[i].r = r;
        lut[i].g = g;
        lut[i].b = b;
    }
}

int take_screenshot( char* filename, uint32_t mode )
{
    /* image buffers */
    uint8_t * rgb = 0;
    uint8_t * bmp_copy = 0;
    uint32_t * yuv_copy = 0;

    beep();
    info_led_on();

    /* what to save? */
    int save_bmp = mode & SCREENSHOT_BMP;
    int save_yuv = mode & SCREENSHOT_YUV;

#ifdef CONFIG_450D
    /* bmp_vram() may install ML's palette; hold it so the capture matches
     * the screen the user was looking at. */
    int old_palette_hold = 0;
    int palette_held = 0;
#endif

    /* The YUV surface is only meaningful while LiveView is active.  In
     * photo mode the LV buffer is stale or idle, and playback uses a
     * different descriptor surface (see PLAYBACK_YUV_DESCRIPTORS.md). */
    int merge_yuv = 0;
    if (save_yuv && lv)
    {
        struct vram_info *vi = get_yuv422_vram();
        uint32_t *lvram = (uint32_t*) vi->vram;
        if (lvram && vi->height > 0 && vi->pitch > 0)
        {
            size_t yuv_size = (size_t) vi->height * vi->pitch;

            /* Snapshot the DMA-written LV buffer once; do not read it
             * through a stale cacheable alias. */
            yuv_copy = tmp_malloc(yuv_size);
            if (yuv_copy)
            {
                memcpy(yuv_copy, ml_dma_snapshot(lvram), yuv_size);
                merge_yuv = 1;
            }
        }
    }

    /* Snapshot the BMP overlay.  Only the 16 palette entries of the
     * 4-bit surface are needed. */
    struct screenshot_pal_entry pal_lut[16];
    if (save_bmp)
    {
#ifdef CONFIG_450D
        old_palette_hold = bmp_palette_hold;
        bmp_palette_hold = 1;
        palette_held = 1;
#endif

        uint8_t *bvram = bmp_vram();
        if (!bvram) goto err;

        bmp_copy = tmp_malloc(BMP_VRAM_SIZE);
        if (!bmp_copy) goto err;

        BMP_LOCK(
            screenshot_build_palette(pal_lut);
            for (int y = 0; y < BMP_VRAM_SIZE / BMPPITCH; y++)
                memcpy(bmp_copy + y*BMPPITCH, bvram + y*BMPPITCH, BMPPITCH);
        )

#ifdef CONFIG_450D
        bmp_palette_hold = old_palette_hold;
        palette_held = 0;
#endif
    }

    /* setup output buffer */
    /* todo: support HDMI resolutions? */
    rgb = fio_malloc(720 * 480 * 3);
    if (!rgb) goto err;

    /* fill it with data */
    for (int y = 0; y < 480; y++)
    {
        int bmp_row = (y >> 1) * BMPPITCH;
        int lv_row = merge_yuv ? BM2LV_Y(y) * vram_lv.pitch : 0;

        for (int x = 0; x < 720; x++)
        {
            int use_yuv = 0;
            int p = 0;
            int R = 0, G = 0, B = 0;

            if (save_bmp)
            {
                uint8_t b = bmp_copy[bmp_row + (x >> 1)];
                p = (x & 1) ? (b >> 4) : (b & 0x0F);
                /* Alpha 0 is transparent on this port (palette 0 and 8);
                 * the opaque colours use alpha 3. */
                use_yuv = (pal_lut[p].alpha == 0);
            }
            else
            {
                /* BMP not requested: the whole image comes from YUV. */
                use_yuv = 1;
            }

            if (use_yuv && merge_yuv)
            {
                int pixoff = (lv_row + (BM2LV_X(x) << 1)) >> 1;
                uint32_t uyvy = yuv422_get_pixel(yuv_copy, pixoff);
                yuv2rgb(UYVY_GET_AVG_Y(uyvy),
                        UYVY_GET_U(uyvy),
                        UYVY_GET_V(uyvy), &R, &G, &B);
            }
            else if (!use_yuv)
            {
                R = pal_lut[p].r;
                G = pal_lut[p].g;
                B = pal_lut[p].b;
            }
            /* transparent without a usable YUV surface => black */

            rgb[(y*720 + x)*3    ] = R;
            rgb[(y*720 + x)*3 + 1] = G;
            rgb[(y*720 + x)*3 + 2] = B;
        }
    }
    info_led_off();

    /* no longer needed, output image created */
    free(bmp_copy); bmp_copy = 0;
    free(yuv_copy); yuv_copy = 0;

    /* output filename */
    char path[100];

    if (filename == SCREENSHOT_FILENAME_AUTO)
    {
        get_numbered_file_name("VRAM%d.PPM", 9999, path, sizeof(path));
    }
    else
    {
        if (strchr(filename, '%'))
        {
            get_numbered_file_name(filename, 9999, path, sizeof(path));
        }
        else
        {
            snprintf(path, sizeof(path), "%s", filename);
        }
    }

    FILE *f = FIO_CreateFile(path);
    if (!f)
    {
        goto err;
    }

    /* 8-bit RGB */
    my_fprintf(f, "P6\n720 480\n255\n");
    FIO_WriteFile(f, rgb, 720*480*3);
    FIO_CloseFile(f);
    free(rgb);
    return 1;

err:
#ifdef CONFIG_450D
    if (palette_held) bmp_palette_hold = old_palette_hold;
#endif
    if (rgb) free(rgb);
    if (bmp_copy) free(bmp_copy);
    if (yuv_copy) free(yuv_copy);
    info_led_off();
    return 0;
}
#endif
#endif
