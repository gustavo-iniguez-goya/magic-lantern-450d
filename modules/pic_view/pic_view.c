/** Simple picture viewer **/
/** Integrates with ML file browser (file_man) */

#include <module.h>
#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include "../file_man/file_man.h"
#include "raw.h"
#include "imgconv.h"
#include "pic_view_jpeg.h"

#define T_BYTE      1
#define T_ASCII     2
#define T_SHORT     3
#define T_LONG      4
#define T_RATIONAL  5
#define T_SBYTE     6
#define T_UNDEFINED 7
#define T_SSHORT    8
#define T_SLONG     9
#define T_SRATIONAL 10
#define T_FLOAT     11
#define T_DOUBLE    12

/* TIFF tags parsed by tif_parse_ifd().  These are DNG/TIFF metadata, not
 * JPEG markers, so they stay local to this module. */
#define TIF_TAG_NEW_SUBFILE_TYPE  0x00FE
#define TIF_TAG_IMAGE_WIDTH       0x0100
#define TIF_TAG_IMAGE_LENGTH      0x0101
#define TIF_TAG_STRIP_OFFSETS     0x0111
#define TIF_TAG_SUB_IFD           0x014A
#define TIF_TAG_BLACK_LEVEL       0xC61A
#define TIF_TAG_WHITE_LEVEL       0xC61D
#define TIF_TAG_ACTIVE_AREA       0xC68D

/* TIFF entry field widths; the active area is four LONGs. */
#define TIF_SHORT_BYTES           2
#define TIF_LONG_BYTES            4
#define TIF_ACTIVE_AREA_VALUES    4

/* SubIFD recursion id step (debug only). */
#define TIF_SUBIFD_ID_STEP        10

/* DNG header layout (see dng_show()). */
#define DNG_HEADER_BUF_SIZE       65536
#define DNG_MAGIC_II42            0x002A4949   /* "II*\0", little endian */
#define DNG_IFD0_OFFSET           8            /* byte offset of IFD0 */
#define DNG_BITS_PER_PIXEL        14

static int tif_parse_ifd(int id, char* buf, int off, int* strip_offset)
{
    int entries = *(short*)(buf+off); off += TIF_SHORT_BYTES;
    //~ printf("ifd %d: (%d)\n", id, entries);
    int imagetype = -1;
    for (int i = 0; i < entries; i++)
    {
        unsigned int tag = *(unsigned short*)(buf+off); off += TIF_SHORT_BYTES;
        unsigned int type = *(unsigned short*)(buf+off); off += TIF_SHORT_BYTES; (void)type;
        unsigned int count = *(unsigned int*)(buf+off); off += TIF_LONG_BYTES; (void)count;
        unsigned int data = *(unsigned int*)(buf+off); off += TIF_LONG_BYTES;
        //~ printf("%x %x %x %d\n", tag, type, count, data);
        
        switch (tag)
        {
            case TIF_TAG_NEW_SUBFILE_TYPE:
                imagetype = data;
                break;
            
            case TIF_TAG_SUB_IFD:
                //~ printf("subifd: %x\n", data);
                tif_parse_ifd(id + TIF_SUBIFD_ID_STEP, buf, data, strip_offset);
                break;
        }
        
        if (imagetype == 0) /* NewSubFileType: Main Image */
        {
            switch (tag)
            {
                case TIF_TAG_IMAGE_WIDTH:
                    //~ printf("width: %d\n", data);
                    raw_info.width = data;
                    break;
                case TIF_TAG_IMAGE_LENGTH:
                    //~ printf("height: %d\n", data);
                    raw_info.height = data;
                    break;
                case TIF_TAG_STRIP_OFFSETS:
                    //~ printf("buffer offset: %d\n", data);
                    *strip_offset = data;
                    break;
                case TIF_TAG_BLACK_LEVEL:
                    //~ printf("black: %d\n", data);
                    raw_info.black_level = data;
                    break;
                case TIF_TAG_WHITE_LEVEL:
                    //~ printf("white: %d\n", data);
                    raw_info.white_level = data;
                    break;
                case TIF_TAG_ACTIVE_AREA:
                {
                    int* area = (void*)buf + data;
                    //~ printf("crop: %d %d %d %d\n", area[0], area[1], area[2], area[3]);
                    memcpy(&raw_info.active_area, area,
                           TIF_ACTIVE_AREA_VALUES * TIF_LONG_BYTES);
                    break;
                }
            }
        }
    }
    unsigned int next = *(unsigned int*)(buf+off); off += TIF_LONG_BYTES;
    return next;
}

static void FAST reverse_bytes_order(char* buf, int count)
{
    short* buf16 = (short*) buf;
    int i;
    for (i = 0; i < count/2; i++)
    {
        short x = buf16[i];
        buf[2*i+1] = x;
        buf[2*i] = x >> 8;
    }
}

static int dng_show(char* filename)
{
    uint32_t size;
    if( FIO_GetFileSize( filename, &size ) != 0 ) return 0;

    FILE* f = FIO_OpenFile(filename, O_RDONLY | O_SYNC);
    void* buf = 0;

    /* should be big enough for the header */
    int header_maxsize = DNG_HEADER_BUF_SIZE;
    int* header = fio_malloc(header_maxsize);
    if (!header) return 0;

    int rc = FIO_ReadFile(f, header, header_maxsize);
    if( rc != header_maxsize ) goto err;

    if (header[0] != DNG_MAGIC_II42 && header[1] != DNG_IFD0_OFFSET)
    {
        bmp_printf(FONT_MED, 0, 0, "Not a CHDK DNG");
        goto err;
    }

    raw_info.width = 0;
    raw_info.height = 0;
    
    int strip_offset = 0;

    int off = DNG_IFD0_OFFSET;
    for (int ifd = 0; off; ifd++)
        off = tif_parse_ifd(ifd, (void*)header, off, &strip_offset);

    fio_free(header); header = 0;

    if (!strip_offset) goto err;
    if (!raw_info.width) goto err;
    if (!raw_info.height) goto err;

    int raw_size = raw_info.width * raw_info.height * DNG_BITS_PER_PIXEL / 8;
    buf = fio_malloc(raw_size);
    if (!buf) goto err;
    
    FIO_SeekSkipFile(f, strip_offset, SEEK_SET);
    rc = FIO_ReadFile(f, buf, raw_size);
    if (rc != raw_size) goto err;
    FIO_CloseFile(f); f = 0;

    info_led_on();
    /* fixme: this step is really slow */
    reverse_bytes_order(buf, raw_size);
    info_led_off();
    raw_info.buffer = buf;

    raw_set_geometry(raw_info.width, raw_info.height, raw_info.active_area.x1, raw_info.width - raw_info.active_area.x2, raw_info.active_area.y1, raw_info.height - raw_info.active_area.y2);
    raw_force_aspect_ratio_1to1();

    vram_clear_lv();
    raw_preview_fast_ex((void*)-1, (void*)-1, -1, -1, RAW_PREVIEW_COLOR_HALFRES);
    fio_free(buf); buf = 0;
    raw_set_dirty();
    
    bmp_printf(FONT_MED, 600, 460, " %dx%d ", raw_info.jpeg.width, raw_info.jpeg.height);
    return 1;
err:
    if (f) FIO_CloseFile(f);
    if (header) fio_free(header);
    if (buf) fio_free(buf);
    raw_set_dirty();
    return 0;
}

static int bmp_show(char* file)
{
    void* bmp = bmp_load(file, 1);
    if (!bmp) return 0;
    bmp_draw_scaled_ex(bmp, 0, 0, BMP_SCREEN_WIDTH, BMP_SCREEN_HEIGHT, 0);
    free(bmp);
    return 1;
}

static int yuv422_show(char* filename)
{
    uint32_t size;
    if( FIO_GetFileSize( filename, &size ) != 0 ) return 0;
    uint32_t * buf = fio_malloc(size);
    if (!buf) return 0;

    clrscr();
    bmp_printf(FONT_MED, 600, 460, "%d", size);

    int w,h;
    // auto-generated code from 422-jpg.py

         if (size == 1120 *  746 * 2) { w = 1120; h =  746; } 
    else if (size == 1872 * 1080 * 2) { w = 1872; h = 1080; } 
    else if (size == 1024 *  680 * 2) { w = 1024; h =  680; } 
    else if (size == 1560 *  884 * 2) { w = 1560; h =  884; } 
    else if (size ==  944 *  632 * 2) { w =  944; h =  632; } 
    else if (size ==  928 *  616 * 2) { w =  928; h =  616; } 
    else if (size == 1576 * 1048 * 2) { w = 1576; h = 1048; } 
    else if (size == 1576 *  632 * 2) { w = 1576; h =  632; } 
    else if (size ==  720 *  480 * 2) { w =  720; h =  480; } 
    else if (size == 1056 *  704 * 2) { w = 1056; h =  704; } 
    else if (size == 1720 *  974 * 2) { w = 1720; h =  974; } 
    else if (size == 1280 *  580 * 2) { w = 1280; h =  580; } 
    else if (size ==  640 *  480 * 2) { w =  640; h =  480; } 
    else if (size == 1024 *  680 * 2) { w = 1024; h =  680; } 
    else if (size == 1056 *  756 * 2) { w = 1056; h =  756; } 
    else if (size == 1728 *  972 * 2) { w = 1728; h =  972; } 
    else if (size == 1680 *  945 * 2) { w = 1680; h =  945; } 
    else if (size == 1280 *  560 * 2) { w = 1280; h =  560; } 
    else if (size == 1152 *  768 * 2) { w = 1152; h =  768; } 
    else if (size == 1904 * 1274 * 2) { w = 1904; h = 1274; } 
    else if (size == 1620 * 1080 * 2) { w = 1620; h = 1080; } 
    else if (size == 1280 *  720 * 2) { w = 1280; h =  720; } 
	else if (size == 1808 * 1206 * 2) { w = 1808; h = 1206; } // 6D Movie
	else if (size == 1816 * 1210 * 2) { w = 1816; h = 1210; } // 6D Photo
	else if (size == 1104 *  736 * 2) { w = 1104; h =  736; } // 6D Zoom
	else if (size == 1680 *  952 * 2) { w = 1680; h =  952; } // 600D
	else if (size == 1728 *  972 * 2) { w = 1728; h =  972; } // 600D Crop
    else if (size == 960  *  639 * 2) { w =  960; h =  639; } // 650D LV STDBY
    else if (size == 1729 * 1151 * 2) { w = 1728; h = 1151; } // 650D 1080p/480p recording
    else if (size == 1280 * 689  * 2) { w = 1280; h =  689; } // 650D 720p recording
    else goto err;

    bmp_printf(FONT_MED, 600, 460, " %dx%d ", w, h);

    size_t rc = read_file( filename, buf, size );
    if( rc != size ) goto err;

#ifdef CONFIG_450D
    /* The 450D playback display is the packed YUV descriptor, not the LV
     * buffer.  Convert UYVY to RGB and reuse the JPEG viewer's draw path. */
    {
        static int yuv_ready;
        if (!yuv_ready)
        {
            precompute_yuv2rgb();
            yuv_ready = 1;
        }

        const uint8_t* src = (const uint8_t*)ml_dma_snapshot(buf);
        uint8_t* rgb = malloc((size_t)w * h * 3);
        if (!rgb) goto err;

        for (int y = 0; y < h; y++)
        {
            for (int x = 0; x < w; x += 2)
            {
                int i = (y * w + x) * 2;
                int u = src[i];
                int y0 = src[i + 1];
                int v = src[i + 2];
                int y1 = src[i + 3];
                int R, G, B;

                yuv2rgb(y0, u, v, &R, &G, &B);
                int o = (y * w + x) * 3;
                rgb[o + 0] = R;
                rgb[o + 1] = G;
                rgb[o + 2] = B;

                yuv2rgb(y1, u, v, &R, &G, &B);
                rgb[o + 3] = R;
                rgb[o + 4] = G;
                rgb[o + 5] = B;
            }
        }

        int ok = pic_view_draw_rgb(rgb, w, h);
        free(rgb);
        fio_free(buf);
        return ok;
    }
#else
    {
        struct vram_info* vram = get_yuv422_vram();
        if (!vram->vram) goto err;

        yuv_resize(buf, w, h, (uint32_t*)vram->vram,
                   vram->width, vram->height);
        /* commit the cacheable YUV alias so the display engine sees it */
        ml_dma_commit(vram->vram);
        fio_free(buf);
        return 1;
    }
#endif

err:
    fio_free(buf);
    return 0;
}

static int ppm_show(char* filename)
{
    uint32_t size;
    if( FIO_GetFileSize( filename, &size ) != 0 ) return 0;
    char * buf = fio_malloc(size);

    size_t rc = read_file( filename, buf, size );
    if( rc != size ) goto err;

    /* only ML screenshots are supported for now, to keep things simple */
    char* ml_header = "P6\n720 480\n255\n";
    if (strncmp(buf, ml_header, strlen(ml_header)))
        goto err;

    char* rgb = buf + strlen(ml_header);

#ifdef CONFIG_450D
    /* The 450D playback display is the packed YUV descriptor, not the LV
     * buffer.  Reuse the JPEG viewer's RGB draw path. */
    int ok = pic_view_draw_rgb(
        (const uint8_t*)ml_dma_snapshot(rgb), 720, 480);
    fio_free(buf);
    return ok;
#else
    struct vram_info * vram = get_yuv422_vram();
    uint32_t * lvram = (uint32_t *)vram->vram;
    if (!lvram) goto err;

    for (int y = 0; y < 480; y++)
    {
        for (int x = 0; x < 720; x++)
        {
            int R = rgb[(y*720 + x)*3    ];
            int G = rgb[(y*720 + x)*3 + 1];
            int B = rgb[(y*720 + x)*3 + 2];
            uint32_t uyvy = rgb2yuv422(R, G, B);

            int pixoff_dst = LV(x,y) / 2;
            uint32_t* dst = &lvram[pixoff_dst / 2];
            uint32_t mask = (pixoff_dst % 2 ? 0xffFF00FF : 0x00FFffFF);
            *(dst) = (uyvy & mask) | (*(dst) & ~mask);
        }
    }

    /* commit the cacheable YUV alias so the display engine sees the image */
    ml_dma_commit(lvram);

    fio_free(buf);
    return 1;
#endif

err:
    fio_free(buf);
    return 0;
}

FILETYPE_HANDLER(bmp_filehandler)
{
    switch(cmd)
    {
        case FILEMAN_CMD_VIEW_IN_MENU:
            return bmp_show(filename) ? 1 : -1;
    }
    return 0;
}

FILETYPE_HANDLER(yuv422_filehandler)
{
    extern int gui_state;
    switch(cmd)
    {
        case FILEMAN_CMD_VIEW_IN_MENU:
            if (!menu_request_image_backend()) return 2;
            if (gui_state != GUISTATE_PLAYMENU) return 2;
            return yuv422_show(filename) ? 1 : -1;
    }
    return 0;
}

FILETYPE_HANDLER(dng_filehandler)
{
    extern int gui_state;
    switch(cmd)
    {
        case FILEMAN_CMD_VIEW_IN_MENU:
            if (!menu_request_image_backend()) return 2;
            if (gui_state != GUISTATE_PLAYMENU) return 2;
            return dng_show(filename) ? 1 : -1;
    }
    return 0;
}

FILETYPE_HANDLER(ppm_filehandler)
{
    extern int gui_state;
    switch(cmd)
    {
        case FILEMAN_CMD_VIEW_IN_MENU:
            if (!menu_request_image_backend()) return 2;
            if (gui_state != GUISTATE_PLAYMENU) return 2;
            return ppm_show(filename) ? 1 : -1;
    }
    return 0;
}

FILETYPE_HANDLER(jpeg_filehandler)
{
    extern int gui_state;
    switch(cmd)
    {
        case FILEMAN_CMD_VIEW_IN_MENU:
            if (!menu_request_image_backend()) return 2;
            if (gui_state != GUISTATE_PLAYMENU) return 2;
            /* pic_view_jpeg_show() draws its own error message.  Status 2
             * means a slow preview is still being decoded; retry on the
             * next redraw. */
            {
                int st = pic_view_jpeg_show(filename);
                return (st == 2) ? 2 : 1;
            }
    }
    return 0;
}

#ifdef FEATURE_ROM_JPEG_DECODER
/* The native set uses imgview for JPEG/CR2.  Keep a handler registered so
 * the file manager does not fall through to the text viewer. */
FILETYPE_HANDLER(imgview_hint_handler)
{
    if (cmd != FILEMAN_CMD_VIEW_IN_MENU)
        return 0;

    bmp_fill(COLOR_BLACK, 0, 0, BMP_SCREEN_WIDTH, BMP_SCREEN_HEIGHT);
    bmp_printf(FONT_MED, 0, 200, "Use Image Viewer for JPEG/CR2");
    return 1;
}
#endif

static unsigned int pic_view_init()
{
    fileman_register_type("BMP", "Bitmap image", bmp_filehandler);
    fileman_register_type("422", "YUV422 image", yuv422_filehandler);
    fileman_register_type("DNG", "DNG image", dng_filehandler);
    fileman_register_type("PPM", "PPM image", ppm_filehandler);
#ifdef FEATURE_ROM_JPEG_DECODER
    /* Native set: JPEG/CR2 belong to imgview. */
    fileman_register_type("JPG", "JPEG image", imgview_hint_handler);
    fileman_register_type("JPEG", "JPEG image", imgview_hint_handler);
    fileman_register_type("CR2", "RAW image", imgview_hint_handler);
#else
    fileman_register_type("JPG", "JPEG image", jpeg_filehandler);
    fileman_register_type("JPEG", "JPEG image", jpeg_filehandler);
    fileman_register_type("CR2", "RAW image", jpeg_filehandler);
#endif
    return 0;
}

static unsigned int pic_view_deinit()
{
    pic_view_jpeg_cancel();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(pic_view_init)
    MODULE_DEINIT(pic_view_deinit)
MODULE_INFO_END()

//~ MODULE_CBRS_START()
//~ MODULE_CBRS_END()


