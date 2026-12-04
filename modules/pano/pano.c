/**
 * pano - multi-frame panorama merge.
 *
 * Capture with the normal shutter, then run "Stitch last N" for the newest
 * 2-6 JPEGs under B:/DCIM.  The worker runs in photo mode.
 */

#include "pano.h"
#include "pano_align.h"
#include <module.h>

#ifdef FEATURE_ROM_JPEG_DECODER
#include <jpeg-rom-decode.h>
#endif

volatile int pano_shutdown;
volatile int pano_busy;
char pano_status[64] = "idle";
char pano_warning[64];
volatile int pano_warn_level;

static volatile int pano_worker_alive;
static volatile int pano_request;
static volatile int pano_aligning;
static volatile int pano_led_alive;

/* ------------------------------------------------------------------------- */
/* status                                                                    */
/* ------------------------------------------------------------------------- */

static void pano_set_status(const char* fmt, ...)
{
    if (!fmt)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pano_status, sizeof(pano_status), fmt, ap);
    va_end(ap);
}

/* Photo-mode status line, so a long decode is not silent. */
static void pano_statusbar(const char* fmt, ...)
{
    if (!fmt)
        return;

    char msg[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    statusbar_message(msg, 0);
}

void pano_set_warning(int level, const char* fmt, ...)
{
    if (!fmt || level <= 0)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(pano_warning, sizeof(pano_warning), fmt, ap);
    va_end(ap);
    pano_warn_level = level;
}

static void pano_clear_warning(void)
{
    pano_warning[0] = 0;
    pano_warn_level = 0;
}

static const char* pano_error_text(int r)
{
    switch (r)
    {
        case P2_ERR_ARG:            return "invalid argument";
        case P2_ERR_SIZE:           return "bad image size";
        case P2_ERR_TOO_LARGE:      return "image too large";
        case P2_ERR_READ:           return "cannot read file";
        case P2_ERR_OPEN:           return "cannot open file";
        case P2_ERR_SHORT_READ:     return "short read";
        case P2_ERR_JPEG_LAYOUT:    return "unsupported JPEG layout";
        case P2_ERR_JPEG_TRUNCATED: return "truncated JPEG";
        case P2_ERR_NO_MEMORY:      return "out of memory";
        case P2_ERR_CANCELLED:      return "cancelled";
        case P2_ERR_ROM_NOT_BUILT:  return "ROM decoder not built";
        case P2_ERR_SCAN_DIR:       return "no DCIM folder";
        case P2_ERR_SCAN_OPEN:      return "cannot open the card folder";
        case P2_ERR_SCAN_PATH:      return "scan path too long";
        case P2_ERR_OUTPUT_PATH:    return "cannot build output path";
        case P2_ERR_SIZE_MISMATCH:  return "frames have different sizes";
        case P2_ERR_CANVAS:         return "canvas too large";
        case P2_ERR_NO_FOCAL:       return "set Focal (mm)";
        case P2_ERR_NO_OVERLAP:     return "no usable overlap";
        case P2_ERR_EXIF_ABI:       return "reinstall ML (EXIF ABI)";
    }

#ifdef FEATURE_ROM_JPEG_DECODER
    switch (r)
    {
        case JPEG_ROM_DECODE_ESWITCH:  return "decoder backend conflict";
        case JPEG_ROM_DECODE_EBUSY:    return "decoder busy";
        case JPEG_ROM_DECODE_EUNSAFE:  return "decoder not safe yet";
        case JPEG_ROM_DECODE_ETIMEOUT: return "decoder timeout";
        case JPEG_ROM_DECODE_EMEM:     return "out of memory";
    }
#endif

    return r < 0 ? "JPEG decode failed" : "failed";
}

static void pano_beep_error(void)
{
    beep();
}

/* ------------------------------------------------------------------------- */
/* worker                                                                    */
/* ------------------------------------------------------------------------- */

static void pano_free_frames(pano_image_t* frames, int count)
{
    if (!frames)
        return;

    for (int i = 0; i < count; i++)
        pano_image_free(&frames[i]);
}

/* A 4-frame 1/2 attempt is gated by the menu Overlap hint.  When that hint
 * says it does not fit, decode the same frames at 1/4 and run the normal
 * alignment there: the measured shift tells us the real canvas width at 1/2
 * for a few seconds, instead of forcing 1/4 or risking a blind 1/2 attempt.
 * 5-6 frames are hard-capped to 1/4: six 1/2 frames alone are 26.1 MB and
 * the real shoot pool is about 27 MB.  1/4, not 1/8: the ROM 1/8 output
 * writes beyond its nominal buffer and is not safe. */
static int pano_probe_half_dx(char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                               int count, int orientation,
                               int model, int vertical,
                               int focal_mm, int sensor_um,
                               long* out_sum)
{
    *out_sum = 0;

    if (!pano_align || count < 4 || model != P2_MODEL_TRANSLATION ||
        !pano_decoder_is_rom())
        return 0;

    pano_image_t frames[P2_MAX_FRAMES];
    memset(frames, 0, sizeof(frames));

    pano_set_status("measuring");
    pano_statusbar("Pano: measuring overlap...");
    uint32_t t0 = get_ms_clock_value();

    for (int i = 0; i < count; i++)
    {
        uint32_t df0 = get_ms_clock_value();
        int r = pano_decode(paths[i], P2_SCALE_QUARTER, orientation,
                            &frames[i]);
        if (r)
        {
            pano_logf("probe decode %d/%d failed r=%d", i + 1, count, r);
            pano_log_flush();
            pano_free_frames(frames, count);
            return 0;
        }

        pano_logf("probe decode %d/%d %dms", i + 1, count,
                   (int)(get_ms_clock_value() - df0));
        pano_log_flush();

        if (pano_shutdown)
        {
            pano_free_frames(frames, count);
            return 0;
        }
    }

    pano_pair_t pair[P2_MAX_FRAMES];
    int min_match = 100;
    pano_logf("probe align %d frames at 1/4", count);
    int r = pano_align_plan(frames, count, model, pano_overlap_percent(), 1,
                             focal_mm, sensor_um,
                             model == P2_MODEL_TRANSLATION
                                 ? pano_plane : P2_PLANE_FOREGROUND,
                             vertical, pair, &min_match);
    if (r)
    {
        pano_logf("probe align failed r=%d", r);
        pano_free_frames(frames, count);
        return 0;
    }

    long sum4 = 0;

    for (int i = 0; i < count - 1; i++)
    {
        if (pair[i].match <= 0)
        {
            pano_logf("probe pair %d weak; no estimate", i + 1);
            pano_free_frames(frames, count);
            return 0;
        }
        sum4 += vertical ? pair[i].dy : pair[i].dx;
    }

    long sum = sum4 * (P2_SCALE_QUARTER / P2_SCALE_HALF);
    pano_free_frames(frames, count);
    *out_sum = sum;

    pano_logf("probe 1/4 sum_dx=%d -> 1/2 %d in %dms",
              (int)sum4, (int)sum, (int)(get_ms_clock_value() - t0));
    return 1;
}

static int pano_decode_all(char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                            int count, int scale, int orientation,
                            pano_image_t* frames)
{
    memset(frames, 0, sizeof(pano_image_t) * P2_MAX_FRAMES);

    for (int i = 0; i < count; i++)
    {
        pano_set_status("decoding %d/%d", i + 1, count);
        pano_statusbar("Pano (1/%d): decoding %d/%d...", scale, i + 1, count);

        uint32_t df0 = get_ms_clock_value();
        int r = pano_decode(paths[i], scale, orientation, &frames[i]);
        uint32_t df_ms = get_ms_clock_value() - df0;
        if (r)
        {
            pano_set_status("decode %d/%d: %s", i + 1, count,
                             pano_error_text(r));
            pano_statusbar("Pano: decode failed");
            pano_logf("decode %d/%d failed r=%d", i + 1, count, r);
            pano_free_frames(frames, count);
            return r;
        }

        pano_logf("decode %d/%d %dms", i + 1, count, (int)df_ms);
        pano_log_flush();

        if (pano_shutdown)
        {
            pano_free_frames(frames, count);
            return P2_ERR_CANCELLED;
        }
    }

    return 0;
}

static int pano_attempt(char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                         int count, int scale, int orientation,
                         int model, int vertical, int focal, int sensor_um,
                         pano_image_t* out, pano_geom_t* geom)
{
    pano_image_t frames[P2_MAX_FRAMES];

    uint32_t td0 = get_ms_clock_value();
    int r = pano_decode_all(paths, count, scale, orientation, frames);
    if (r)
        return r;
    uint32_t decode_ms = get_ms_clock_value() - td0;

    pano_logf("decoded %d frames scale=%d in %dms",
               count, scale, (int)decode_ms);
    pano_log_flush();

    pano_set_status("aligning");
    pano_statusbar("Pano (1/%d): aligning %d frames...", scale, count);

    pano_aligning = 1;
    memset(geom, 0, sizeof(*geom));
    uint32_t ts0 = get_ms_clock_value();
    r = pano_stitch(frames, count, model, pano_overlap_percent(),
                     pano_align, focal, sensor_um, pano_seam,
                     pano_crop, vertical, out, geom);
    uint32_t stitch_ms = get_ms_clock_value() - ts0;
    pano_aligning = 0;

    pano_logf("stitch scale=%d %dms", scale, (int)stitch_ms);
    pano_log_flush();

    pano_free_frames(frames, count);
    return r;
}

static void pano_reverse_frames(char paths[P2_MAX_FRAMES][P2_MAX_PATH],
                                 char names[P2_MAX_FRAMES][P2_MAX_NAME],
                                 int count)
{
    for (int i = 0; i < count / 2; i++)
    {
        int j = count - 1 - i;

        char tmp_path[P2_MAX_PATH];
        char tmp_name[P2_MAX_NAME];

        snprintf(tmp_path, sizeof(tmp_path), "%s", paths[i]);
        snprintf(tmp_name, sizeof(tmp_name), "%s", names[i]);
        snprintf(paths[i], P2_MAX_PATH, "%s", paths[j]);
        snprintf(names[i], P2_MAX_NAME, "%s", names[j]);
        snprintf(paths[j], P2_MAX_PATH, "%s", tmp_path);
        snprintf(names[j], P2_MAX_NAME, "%s", tmp_name);
    }
}

/* Worst-case live memory for one attempt, from the EXIF dimensions and either
 * the configured overlap or a measured sum_dx (>= 0).  Used to avoid the 1/2
 * attempt that exhausts the shoot pool and slides into srm. */
static long pano_estimate_peak(int count, int scale, int orientation,
                                int vertical,
                                int pixel_w, int pixel_h,
                                int overlap_percent, long sum_dx)
{
    if (pixel_w <= 0 || pixel_h <= 0)
    {
        pixel_w = 4272;     /* 450D L, used when EXIF is unavailable */
        pixel_h = 2848;
    }

    int rw = pixel_w;
    int rh = pixel_h;
    if (orientation >= 5 && orientation <= 8)
    {
        rw = pixel_h;
        rh = pixel_w;
    }

    int dw = (rw + scale - 1) / scale;
    int dh = (rh + scale - 1) / scale;
    if (dw <= 0 || dh <= 0)
        return P2_SHOOT_BUDGET_BYTES + 1;

    long stride = (((long)dw + 3) & ~3L) * 3 / 2;
    long frame = stride * dh;
    long frames = frame * count;
    long temp_rgb = (long)dw * dh * 3;

    long canvas_w = dw;
    long canvas_h = dh;

    if (vertical)
    {
        long sum;

        if (sum_dx >= 0)
        {
            /* Measured by the probe: already in output pixels. */
            sum = sum_dx;
        }
        else
        {
            int ov = overlap_percent;
            if (ov < 5) ov = 5;
            if (ov > 95) ov = 95;
            sum = (long)(count - 1) * dh * (100 - ov) / 100;
        }

        canvas_h = (long)dh + sum;
    }
    else
    {
        if (sum_dx >= 0)
        {
            /* Measured by the 1/8 probe: sum_dx is in output pixels. */
            canvas_w = (long)dw + sum_dx;
        }
        else
        {
            int ov = overlap_percent;
            if (ov < 5) ov = 5;
            if (ov > 95) ov = 95;

            canvas_w = (long)dw +
                       (long)(count - 1) * dw * (100 - ov) / 100;
        }
    }

    if (canvas_w < dw) canvas_w = dw;
    if (canvas_h < dh) canvas_h = dh;
    if (canvas_w > P2_MAX_CANVAS_DIM)
        canvas_w = P2_MAX_CANVAS_DIM;
    if (canvas_h > P2_MAX_CANVAS_DIM)
        canvas_h = P2_MAX_CANVAS_DIM;

    long canvas_stride = (((long)canvas_w + 3) & ~3L) * 3 / 2;
    long canvas = canvas_stride * canvas_h;
    long cover = ((long)((canvas_w + 7) / 8)) * canvas_h;

    /* ROM landscape: the decoder's YUV is copied straight into the cacheable
     * frame, so the decode peak is one source plus the new frame.  Keep the
     * pico path (file + RGB temporary) as the conservative estimate because
     * the decoder can still fall back. */
    long decode_rom = frames + frame;
    long decode_pico = frames - frame + temp_rgb + P2_EST_FILE_BYTES;
    long decode_peak = decode_rom > decode_pico ? decode_rom : decode_pico;

    /* Luma is freed when the plan finishes, before the canvas is allocated. */
    long stitch_peak = frames + canvas + cover;

    long peak = decode_peak;
    if (stitch_peak > peak) peak = stitch_peak;
    peak += P2_MEM_MARGIN_BYTES + P2_MODULE_HEADROOM_BYTES;

    /* A canvas that would reach the srm pool is never attempted, even when
     * the byte total alone looks acceptable. */
    if (canvas + P2_ALLOC_PAD + 1024 >= P2_SRM_MIN_ALLOC_BYTES &&
        peak <= P2_SHOOT_BUDGET_BYTES)
        return P2_SHOOT_BUDGET_BYTES + 1;

    return peak;
}

static void pano_run(void)
{
    uint32_t t0 = get_ms_clock_value();

    pano_busy = 1;
    pano_clear_warning();

    int count = pano_frame_count();
    int vertical = pano_direction_vertical();
    int model = pano_model;

    char paths[P2_MAX_FRAMES][P2_MAX_PATH];
    char names[P2_MAX_FRAMES][P2_MAX_NAME];

    pano_set_status("scanning");
    pano_statusbar("Pano: scanning...");
    int n = pano_scan_last(count, paths, names);
    if (n < 0)
    {
        pano_set_status("scan: %s", pano_error_text(n));
        pano_statusbar("Pano: card scan failed");
        pano_logf("scan failed r=%d", n);
        goto out;
    }
    if (n < count)
    {
        pano_set_status("need %d JPEGs (found %d)", count, n);
        pano_statusbar("Pano: need %d JPEGs", count);
        pano_logf("scan found %d, want %d", n, count);
        goto out;
    }

    /* Read metadata before the direction reversal: pano_scan_last() returns
     * the newest frame first, so the reference is the newest usable record. */
    pano_meta_t meta[P2_MAX_FRAMES];
    int mr = pano_collect_exif_meta(paths, names, count, meta);
    if (mr)
    {
        pano_set_status("meta: %s", pano_error_text(mr));
        pano_statusbar("Pano: %s", pano_error_text(mr));
        pano_logf("meta failed r=%d", mr);
        pano_beep_error();
        goto out;
    }

    if (pano_direction_reversed())
        pano_reverse_frames(paths, names, count);

    for (int i = 0; i < count; i++)
        pano_logf("source %d/%d=%s", i + 1, count, names[i]);

    pano_logf("scan+meta %dms", (int)(get_ms_clock_value() - t0));

    int orientation = pano_exif_orientation;
    if (orientation < 1 || orientation > 8)
        orientation = 1;

    int focal = pano_effective_focal_mm();
    int sensor_um = pano_effective_sensor_um();

    /* A 90/270-degree reorientation swaps the image axes: the rotated frame
     * width then corresponds to the short sensor side. */
    if ((orientation == 5 || orientation == 6 ||
         orientation == 7 || orientation == 8))
    {
        if (pano_exif_pixel_w > 0 && pano_exif_pixel_h > 0)
            sensor_um = sensor_um * pano_exif_pixel_h /
                        pano_exif_pixel_w;
        else
            sensor_um = P2_SENSOR_HEIGHT_UM;
    }

    /* Cylindrical is a yaw model, so a vertical pan uses translation. */
    if (vertical && model == P2_MODEL_CYLINDRICAL)
    {
        pano_logf("vertical pan: cylindrical unsupported; using translation");
        pano_set_warning(MENU_WARN_INFO, "Vertical pan uses Translation.");
        model = P2_MODEL_TRANSLATION;
    }

    if (model == P2_MODEL_CYLINDRICAL && focal <= 0)
    {
        pano_set_status("set Focal (mm)");
        pano_statusbar("Pano: set Focal (mm)");
        pano_logf("no focal length");
        goto out;
    }

    pano_logf("model=%s frames=%d axis=%s orientation=%d focal=%dmm exif=%d "
               "lens=%d sensor=%dum decoder=%s",
               model == P2_MODEL_CYLINDRICAL ? "cyl" : "trans",
               count, vertical ? "v" : "h",
               orientation, focal, pano_exif_focal_mm,
               (int)lens_info.focal_len, sensor_um, pano_decoder_name());

    int scale = P2_SCALE_QUARTER;
    if (pano_quality == P2_QUALITY_EIGHTH)
        scale = P2_SCALE_EIGHTH;
    else if (pano_quality == P2_QUALITY_HALF)
        scale = P2_SCALE_HALF;

    if (scale == P2_SCALE_EIGHTH && pano_decoder_is_rom())
    {
        pano_logf("ROM 1/8 decode unsafe; using 1/4");
        pano_set_warning(MENU_WARN_INFO,
                          "ROM 1/8 unsafe; using 1/4.");
        scale = P2_SCALE_QUARTER;
    }

    /* Six 1/2 frames are 26.1 MB before the canvas; the real shoot pool is
     * about 27 MB.  Five or six frames can only run at 1/4. */
    if (count >= 5 && scale == P2_SCALE_HALF)
    {
        pano_logf("5-6 frames: 1/2 needs ~36MB; using 1/4");
        pano_set_warning(MENU_WARN_INFO,
                          "5-6 frames: 1/2 uses too much; using 1/4.");
        scale = P2_SCALE_QUARTER;
    }

    if (scale == P2_SCALE_HALF)
    {
        long est = pano_estimate_peak(count, scale, orientation, vertical,
                                       pano_exif_pixel_w,
                                       pano_exif_pixel_h,
                                       pano_overlap_percent(), -1);
        pano_logf("1/2 estimate=%dMB budget=%dMB",
                   (int)(est >> 20),
                   (int)(P2_SHOOT_BUDGET_BYTES >> 20));

        if (est > P2_SHOOT_BUDGET_BYTES)
        {
            long probe_sum = 0;

            if (pano_probe_half_dx(paths, count, orientation, model,
                                    vertical, focal, sensor_um, &probe_sum))
            {
                long est2 = pano_estimate_peak(count, scale, orientation,
                                                vertical,
                                                pano_exif_pixel_w,
                                                pano_exif_pixel_h,
                                                pano_overlap_percent(),
                                                probe_sum);
                pano_logf("1/2 probe estimate=%dMB (sum_dx=%d)",
                           (int)(est2 >> 20), (int)probe_sum);

                if (est2 <= P2_SHOOT_BUDGET_BYTES)
                {
                    pano_logf("1/2 probe fits; keeping 1/2");
                    pano_set_warning(MENU_WARN_INFO,
                                      "Overlap probe: 1/2 fits (~%dMB).",
                                      (int)(est2 >> 20));
                    est = est2;
                }
                else
                {
                    pano_logf("1/2 probe does not fit; using 1/4");
                    pano_set_warning(MENU_WARN_INFO,
                                      "1/2 needs ~%dMB; using 1/4.",
                                      (int)(est2 >> 20));
                    scale = P2_SCALE_QUARTER;
                }
            }
            else
            {
                pano_logf("1/2 does not fit; using 1/4");
                pano_set_warning(MENU_WARN_INFO,
                                  "1/2 needs ~%dMB; using 1/4.",
                                  (int)(est >> 20));
                scale = P2_SCALE_QUARTER;
            }
        }
    }

    pano_log_flush();

    pano_image_t out;
    pano_geom_t geom;
    memset(&out, 0, sizeof(out));
    memset(&geom, 0, sizeof(geom));

    int r = pano_attempt(paths, count, scale, orientation, model, vertical,
                          focal, sensor_um, &out, &geom);

    if (r == P2_ERR_NO_MEMORY && scale == P2_SCALE_HALF)
    {
        pano_logf("1/2 out of memory; retrying at 1/4");
        pano_set_warning(MENU_WARN_ADVICE,
                          "1/2 did not fit; saving at 1/4.");
        scale = P2_SCALE_QUARTER;
        r = pano_attempt(paths, count, scale, orientation, model, vertical,
                          focal, sensor_um, &out, &geom);
    }

    if (r == P2_ERR_NO_MEMORY && scale == P2_SCALE_QUARTER)
    {
        if (pano_decoder_is_rom())
        {
            pano_logf("1/4 out of memory; ROM 1/8 unsafe, not retrying");
        }
        else
        {
            pano_logf("1/4 out of memory; retrying at 1/8");
            pano_set_warning(MENU_WARN_ADVICE,
                              "1/4 did not fit; saving at 1/8.");
            scale = P2_SCALE_EIGHTH;
            r = pano_attempt(paths, count, scale, orientation, model, vertical,
                              focal, sensor_um, &out, &geom);
        }
    }


    if (r)
    {
        pano_set_status("merge: %s", pano_error_text(r));
        pano_statusbar("Pano: merge failed");
        pano_logf("stitch failed r=%d", r);
        pano_beep_error();
        goto out;
    }

    pano_logf("canvas %dx%d model=%s axis=%s frames=%d dx=%d dy=%d "
               "theta=%dmdeg seam=%d match=%d pct scale=%d",
               out.w, out.h,
               geom.model == P2_MODEL_CYLINDRICAL ? "cyl" : "trans",
               geom.vertical ? "v" : "h",
               geom.frames, geom.dx, geom.dy, geom.theta_mdeg,
               geom.seam_x, geom.match_pct, scale);
    pano_log_flush();

    if (pano_align && geom.match_pct > 0 && geom.match_pct < 15)
    {
        pano_set_warning(MENU_WARN_ADVICE,
                          "Weak overlap match (%d%%); check the shots.",
                          geom.match_pct);
    }

    const char* newest = pano_direction_reversed()
                       ? paths[0] : paths[count - 1];

    int use_jpeg = (pano_output != P2_OUTPUT_BMP);
    int use_bmp = (pano_output != P2_OUTPUT_JPEG);

    char jpg_path[P2_MAX_PATH] = "";
    char bmp_path[P2_MAX_PATH] = "";

    if (use_jpeg &&
        pano_output_path(newest, "JPG", jpg_path, sizeof(jpg_path)) <= 0)
        use_jpeg = 0;
    if (use_bmp &&
        pano_output_path(newest, "BMP", bmp_path, sizeof(bmp_path)) <= 0)
        use_bmp = 0;

    if (!use_jpeg && !use_bmp)
    {
        pano_set_status("cannot build output path");
        pano_image_free(&out);
        goto out;
    }

    int bmp_ok = 1;
    int jpg_ok = 1;

    pano_set_status("saving");
    pano_statusbar("Pano: saving...");

    if (use_bmp)
    {
        uint32_t tb0 = get_ms_clock_value();
        bmp_ok = pano_write_bmp(bmp_path, &out);
        pano_logf("bmp %s ok=%d %dms", bmp_path, bmp_ok,
                  (int)(get_ms_clock_value() - tb0));
    }

    if (use_jpeg)
    {
        uint32_t tj0 = get_ms_clock_value();
        jpg_ok = pano_write_jpeg(jpg_path, &out);
        pano_logf("jpeg %s ok=%d %dms", jpg_path, jpg_ok,
                  (int)(get_ms_clock_value() - tj0));
    }


    if (bmp_ok && jpg_ok)
    {
        if (geom.model == P2_MODEL_CYLINDRICAL)
        {
            pano_set_status("saved %dx%d %dfr th=%d.%d %dms",
                             out.w, out.h, geom.frames,
                             geom.theta_mdeg / 1000,
                             (geom.theta_mdeg % 1000) / 100,
                             (int)(get_ms_clock_value() - t0));
        }
        else if (geom.vertical)
        {
            pano_set_status("saved %dx%d %dfr dy=%d %dms",
                             out.w, out.h, geom.frames, geom.dy,
                             (int)(get_ms_clock_value() - t0));
        }
        else
        {
            pano_set_status("saved %dx%d %dfr dx=%d %dms",
                             out.w, out.h, geom.frames, geom.dx,
                             (int)(get_ms_clock_value() - t0));
        }
        pano_statusbar("Pano: saved %dx%d", out.w, out.h);
    }
    else if (use_bmp && use_jpeg && (bmp_ok || jpg_ok))
    {
        pano_set_status("only %s saved", bmp_ok ? "BMP" : "JPEG");
        pano_set_warning(MENU_WARN_ADVICE, "One output format failed.");
        pano_statusbar("Pano: incomplete save");
    }
    else
    {
        pano_set_status("save failed");
        pano_statusbar("Pano: save failed");
        pano_beep_error();
    }

    pano_image_free(&out);

out:
    pano_busy = 0;
    pano_logf("done %dms", (int)(get_ms_clock_value() - t0));
    pano_log_flush();
}

static void pano_worker_task(void* unused)
{
    (void)unused;

    /* Let the module loader settle before any card work. */
    msleep(3000);

    while (!pano_shutdown)
    {
        if (pano_request)
        {
            if (gui_menu_shown())
            {
                pano_set_status("queued; close the menu");
            }
            else if (lv)
            {
                pano_set_status("exit LiveView to stitch");
            }
            else if (PLAY_MODE)
            {
                pano_set_status("exit playback to stitch");
            }
            else if (is_intervalometer_running())
            {
                pano_set_status("stop the intervalometer");
            }
            else
            {
                pano_request = 0;
                pano_run();
            }
        }

        msleep(100);
    }

    pano_worker_alive = 0;
}

void pano_request_stitch(void)
{
    if (pano_busy)
    {
        pano_set_status("already working");
        return;
    }

    pano_request = 1;
    pano_clear_warning();
    pano_set_status("queued; close the menu");
    pano_statusbar(lv ? "Pano: close menu, exit LV"
                       : "Pano: queued; close menu");
}

/* ------------------------------------------------------------------------- */
/* aligning LED                                                              */
/* ------------------------------------------------------------------------- */

/* The worker blocks inside pano_stitch(), so a separate low-priority task
 * owns the blue LED.  This is the same non-blocking pattern used by the
 * stacker and bolt_det poll tasks. */
static void pano_led_task(void* unused)
{
    (void)unused;

    int on = 0;
    uint32_t next = 0;

    while (!pano_shutdown)
    {
        uint32_t now = get_ms_clock_value();

        if (pano_aligning)
        {
            if ((int32_t)(now - next) >= 0)
            {
                on = !on;
                if (on)
                    info_led_on();
                else
                    info_led_off();
                next = now + 250;
            }
        }
        else if (on)
        {
            info_led_off();
            on = 0;
        }

        msleep(150);
    }

    info_led_off();
    pano_led_alive = 0;
}

/* ------------------------------------------------------------------------- */
/* module init / deinit                                                      */
/* ------------------------------------------------------------------------- */

static unsigned int pano_init(void)
{
    pano_menu_add();

    pano_shutdown = 0;
    pano_busy = 0;
    pano_request = 0;
    pano_aligning = 0;
    pano_worker_alive = 1;
    pano_led_alive = 1;
    pano_set_status("idle");
    pano_clear_warning();

    struct task* t = task_create("Pano_Worker", 0x1b, 0x4000,
                                 pano_worker_task, 0);
    if (!t)
    {
        pano_worker_alive = 0;
        pano_set_status("task start failed");
    }

    struct task* lt = task_create("Pano_LED", 0x1a, 0x2000,
                                  pano_led_task, 0);
    if (!lt)
        pano_led_alive = 0;

    return 0;
}

static unsigned int pano_deinit(void)
{
    pano_shutdown = 1;

    for (int i = 0; i < 200 && pano_worker_alive; i++)
        msleep(50);
    for (int i = 0; i < 40 && pano_led_alive; i++)
        msleep(50);

    info_led_off();
    pano_log_flush();
    statusbar_clear();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(pano_init)
    MODULE_DEINIT(pano_deinit)
    MODULE_LONGNAME("Panoramas")
MODULE_INFO_END()

MODULE_CBRS_START()
    /* Polled from pano_worker_task. */
MODULE_CBRS_END()
