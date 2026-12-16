/**
 * stacker - module lifecycle, worker and small helpers.
 */

#include <module.h>
#include <yuv12.h>
#include "stacker.h"

#ifdef FEATURE_ROM_JPEG_DECODER
#define STACKER_DEFAULT_SOURCE   STACKER_SOURCE_FULL
#define STACKER_DEFAULT_HW_JPEG  1
#else
#define STACKER_DEFAULT_SOURCE   STACKER_SOURCE_THUMB
#define STACKER_DEFAULT_HW_JPEG  0
#endif

CONFIG_INT("stacker.frames", stacker_frames, 20);
CONFIG_INT("stacker.source", stacker_source, STACKER_DEFAULT_SOURCE);
CONFIG_INT("stacker.output", stacker_output, STACKER_OUTPUT_BMP);
CONFIG_INT("stacker.blend",  stacker_blend,  STACKER_BLEND_MAX);
CONFIG_INT("stacker.auto",   stacker_auto,   0);
CONFIG_INT("stacker.log",    stacker_log,    0);
CONFIG_INT("stacker.focus.crop", stacker_focus_crop, STACKER_FOCUS_CROP_AUTO);
CONFIG_INT("stacker.focus.margin", stacker_focus_margin, 2);
CONFIG_INT("stacker.trail.decay", stacker_trail_decay,
           STACKER_TRAIL_DECAY_DEFAULT);
CONFIG_INT("stacker.live.auto", stacker_live_auto, 1);
CONFIG_INT("stacker.live.checkpoint", stacker_live_checkpoint_frames,
           STACKER_LIVE_CHECKPOINT_DEFAULT);
CONFIG_INT("stacker.live.snapshot", stacker_live_snapshot, 0);
#ifdef FEATURE_ROM_JPEG_DECODER
CONFIG_INT("stacker.hw_jpeg", stacker_hw_jpeg, STACKER_DEFAULT_HW_JPEG);
CONFIG_INT("stacker.hw_quality", stacker_hw_quality, STACKER_HW_FAST);
CONFIG_INT("stacker.rom_defaults_v1", stacker_rom_defaults_v1, 0);
CONFIG_INT("stacker.hw_scale", stacker_hw_scale, 0);
CONFIG_INT("stacker.hw_max_kb", stacker_hw_max_kb, 4096);
#else
int stacker_hw_jpeg;
int stacker_hw_quality;
int stacker_hw_scale;
int stacker_hw_max_kb;
#endif

volatile int stacker_request;
volatile int stacker_busy;
volatile int stacker_shutdown;
volatile int stacker_poll_alive;
volatile int stacker_worker_alive;
volatile int stacker_progress_current;
volatile int stacker_progress_total;
volatile int stacker_state = STACKER_STATE_IDLE;
volatile int stacker_phase = STACKER_PHASE_IDLE;
volatile int stacker_auto_armed;

char stacker_status[64] = "idle";
char stacker_warning[64];
volatile int stacker_warn_level;

volatile int stacker_live_state = STACKER_LIVE_STATE_IDLE;
volatile int stacker_live_start_request;
volatile int stacker_live_start_mode = STACKER_LIVE_MODE_START;
volatile int stacker_live_checkpoint_found;
volatile int stacker_live_checkpoint_count;
volatile int stacker_live_stop_request;
volatile int stacker_live_worker_alive;
volatile int stacker_live_shot_seq;
volatile int stacker_live_processed;
volatile int stacker_live_skipped;
char stacker_live_status[64] = "live: idle";
char stacker_live_warning[64];
volatile int stacker_live_warn_level;

static volatile int stacker_log_busy;

static void stacker_ensure_extension(char* path, int size, const char* ext)
{
    if (!path || !path[0] || !ext || !ext[0])
        return;

    char* base = strrchr(path, '/');
    base = base ? base + 1 : path;

    char* dot = strrchr(base, '.');
    if (dot && dot[1])
        return;                 /* already has a non-empty extension */

    if (dot)
        *dot = 0;               /* drop a trailing dot */

    int n = strlen(path);
    if (n > 0 && n + 1 + strlen(ext) < (size_t)size)
    {
        path[n] = '.';
        strcpy(path + n + 1, ext);
    }
}

const char* stacker_drive_letter(void)
{
    struct card_info* card = get_shooting_card();
    if (card && card->drive_letter && card->drive_letter[0])
        return card->drive_letter;
    return "B";
}

void stacker_set_status(const char* fmt, ...)
{
    if (!fmt)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(stacker_status, sizeof(stacker_status), fmt, ap);
    va_end(ap);
}

void stacker_set_warning(int level, const char* fmt, ...)
{
    if (!fmt || level <= 0)
        return;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(stacker_warning, sizeof(stacker_warning), fmt, ap);
    va_end(ap);
    stacker_warn_level = level;
}

void stacker_clear_warning(void)
{
    stacker_warning[0] = 0;
    stacker_warn_level = 0;
}

void stacker_logf(const char* fmt, ...)
{
    if (!fmt || !stacker_log || gui_menu_shown() || stacker_log_busy)
        return;

    stacker_log_busy = 1;

    char line[240];
    va_list ap;

    int n = snprintf(line, sizeof(line), "[STACKER] ");
    if (n < 0 || n >= (int)sizeof(line))
    {
        stacker_log_busy = 0;
        return;
    }

    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    int len = strlen(line);
    if (len < (int)sizeof(line) - 2)
    {
        line[len++] = '\n';
        line[len] = 0;
    }

    char path[40];
    int p = snprintf(path, sizeof(path), "%s:/ML/LOGS/STACKER.LOG",
                     stacker_drive_letter());
    if (p >= 0 && p < (int)sizeof(path))
    {
        /* FIO/DMA may not cope with a cacheable stack buffer.  Use a small
         * DMA-safe bounce buffer for the append. */
        uint8_t* bounce = fio_malloc(len);
        if (bounce)
        {
            memcpy(bounce, line, len);

            FILE* f = FIO_CreateFileOrAppend(path);
            if (f)
            {
                FIO_WriteFile(f, bounce, len);
                FIO_CloseFile(f);
            }

            fio_free(bounce);
        }
    }

    stacker_log_busy = 0;
}

int stacker_wait_menu_closed(void)
{
    if (!gui_menu_shown())
        return 1;

    STACKER_TRACE("card I/O paused while ML menu is shown");

    while (gui_menu_shown())
    {
        if (stacker_shutdown)
            return 0;
        msleep(100);
    }

    STACKER_TRACE("ML menu closed, resuming card I/O");
    return 1;
}

static void stacker_statusbar_progress(int cur, int total)
{
    char msg[64];
    snprintf(msg, sizeof(msg), "Stacker: working %d/%d", cur, total);
    statusbar_message(msg, 0);
}

static void stacker_statusbar_aligning(int cur, int total)
{
    char msg[64];
    snprintf(msg, sizeof(msg), "Stacker: aligning %d/%d", cur, total);
    statusbar_message(msg, 0);
}

static int stacker_focus_crop_start(void)
{
    switch (stacker_focus_crop)
    {
        case STACKER_FOCUS_CROP_75: return 75;
        case STACKER_FOCUS_CROP_50: return 50;
        default:                    return 100;
    }
}

static int stacker_focus_crop_is_auto(void)
{
    return stacker_focus_crop == STACKER_FOCUS_CROP_AUTO;
}

/* A failed allocation raises a persistent red line in the shared status strip
 * (mem_statusbar_warn -> statusbar_error_msg).  That is useful while a blend
 * is running or after a failure, but it must not outlive a successful run:
 * remember it and let the completion notice replace it. */
static volatile int stacker_mem_warned;

static void stacker_note_mem_failure(void)
{
    stacker_mem_warned = 1;
}

static void stacker_clear_mem_warning(void)
{
    if (!stacker_mem_warned)
        return;

    stacker_mem_warned = 0;
    statusbar_error_clear();
}

/* Measure translation between the reference frame and the other frames on a
 * 1/8-scale DC-only decode.  The alignment runs before the large focus
 * buffers are allocated, so it does not change peak memory. */
static int stacker_decode_align_luma(int hw, const char* path,
                                     uint8_t** luma, int* lw, int* lh,
                                     int* fw, int* fh)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (hw)
        return stacker_decode_hw_luma8(path, luma, lw, lh, fw, fh);
#else
    (void)hw;
#endif
    return stacker_decode_jpeg8_luma(path, luma, lw, lh, fw, fh);
}

static int stacker_focus_align_frames(stacker_frame_t* frames, int n, int hw)
{
    if (!frames || n < 2)
        return n < 0 ? 0 : n;

    for (int i = 0; i < n; i++)
    {
        frames[i].align_dx = 0;
        frames[i].align_dy = 0;
        frames[i].align_ok = 0;
    }

    int start = n / 2;
    uint8_t* roi = 0;
    int rw = 0, rh = 0, rx = 0, ry = 0;
    int ref_lw = 0, ref_lh = 0;
    int full_w = 0, full_h = 0;
    int ref = -1;

    stacker_phase = STACKER_PHASE_ALIGN;
    stacker_progress_total = n;
    stacker_progress_current = 0;
    stacker_set_status("aligning 0/%d", n);
    stacker_statusbar_aligning(0, n);

    /* Pick a reference frame whose central ROI has enough texture.  The
     * middle frame is usually focused somewhere inside the bracket. */
    for (int k = 0; k < n && !stacker_shutdown; k++)
    {
        int idx = (start + k) % n;
        uint8_t* luma = 0;
        int lw = 0, lh = 0, fw = 0, fh = 0;
        int r = stacker_decode_align_luma(hw, frames[idx].path, &luma,
                                          &lw, &lh, &fw, &fh);
        if (r)
        {
            stacker_logf("align: reference decode failed %s: %d",
                         frames[idx].path, r);
            if (r == STACKER_ENOMEM)
                stacker_note_mem_failure();
            if (luma) free(luma);
            continue;
        }

        uint8_t* cand_roi = 0;
        int crw = 0, crh = 0, crx = 0, cry = 0;
        int usable = (stacker_make_ref_roi_luma(luma, lw, lh,
                                                STACKER_ALIGN_SEARCH,
                                                &cand_roi, &crw, &crh,
                                                &crx, &cry) == 0) &&
                     (stacker_roi_gradient(cand_roi, crw, crh) >= 1);

        if (usable)
        {
            roi = cand_roi;
            rw = crw; rh = crh; rx = crx; ry = cry;
            ref_lw = lw; ref_lh = lh;
            full_w = fw; full_h = fh;
            ref = idx;
            free(luma);
            break;
        }

        if (cand_roi) free(cand_roi);
        free(luma);
        stacker_logf("align: reference ROI unusable %s", frames[idx].path);
    }

    if (!roi || ref < 0)
    {
        stacker_logf("align: no usable reference; focus stack is unaligned");
        return 0;
    }

    frames[ref].align_ok = 1;
    frames[ref].align_dx = 0;
    frames[ref].align_dy = 0;

    int aligned = 1;

    for (int i = 0; i < n && !stacker_shutdown; i++)
    {
        if (i != ref)
        {
            uint8_t* luma = 0;
            int lw = 0, lh = 0, fw = 0, fh = 0;
            int r = stacker_decode_align_luma(hw, frames[i].path, &luma,
                                              &lw, &lh, &fw, &fh);

            if (r == 0 && lw == ref_lw && lh == ref_lh &&
                fw == full_w && fh == full_h)
            {
                int dx_q8 = 0, dy_q8 = 0;
                if (stacker_align_correlation_luma(luma, lw, lh,
                                                   roi, rw, rh,
                                                   rx, ry,
                                                   STACKER_ALIGN_SEARCH,
                                                   &dx_q8, &dy_q8) == 0)
                {
                    frames[i].align_dx =
                        stacker_align_scale_shift(dx_q8, full_w, lw);
                    frames[i].align_dy =
                        stacker_align_scale_shift(dy_q8, full_h, lh);
                    frames[i].align_ok = 1;
                    aligned++;
                    stacker_logf("align %s: %d,%d",
                                 frames[i].path,
                                 frames[i].align_dx, frames[i].align_dy);
                }
                else
                {
                    stacker_logf("align failed %s: correlation",
                                 frames[i].path);
                }
            }
            else
            {
                stacker_logf("align failed %s: decode %d %dx%d vs %dx%d",
                             frames[i].path, r, lw, lh, ref_lw, ref_lh);
                if (r == STACKER_ENOMEM)
                    stacker_note_mem_failure();
            }

            if (luma) free(luma);
        }

        stacker_progress_current = i + 1;
        stacker_set_status("aligning %d/%d", i + 1, n);
        stacker_statusbar_aligning(i + 1, n);
        msleep(5);
    }

    free(roi);

    if (stacker_shutdown)
        return STACKER_EFAIL;

    if (aligned < n)
    {
        stacker_logf("align: %d/%d frames aligned", aligned, n);
        stacker_set_warning(MENU_WARN_INFO,
                            "Focus: %d/%d frames aligned.",
                            aligned, n);
    }

    /* The reference must be decoded first so the first full frame covers the
     * whole output. */
    if (ref != 0)
    {
        stacker_frame_t tmp = frames[0];
        frames[0] = frames[ref];
        frames[ref] = tmp;
    }

    return aligned;
}

/* Decode the full-resolution frames and select the sharpest pixel.  The first
 * successful frame defines the output coordinates; later frames are shifted
 * by their alignment offset relative to it. */
static int stacker_run_full_focus(stacker_frame_t* frames, int n,
                                  uint8_t** accum, uint8_t** focus_map,
                                  int* aw, int* ah, int crop_pct,
                                  int hw, int hw_scale, int hw_max_kb,
                                  int* blended_out)
{
    int blended = 0;
    int base_set = 0;
    int base_dx = 0;
    int base_dy = 0;

#ifndef FEATURE_ROM_JPEG_DECODER
    (void)hw;
    (void)hw_scale;
    (void)hw_max_kb;
#endif

    stacker_progress_total = n;
    stacker_progress_current = 0;

    for (int i = 0; i < n; i++)
    {
        if (stacker_shutdown)
            return STACKER_ECANCEL;

        int dx = base_set ? (frames[i].align_dx - base_dx) : 0;
        int dy = base_set ? (frames[i].align_dy - base_dy) : 0;
        int force = (blended == 0);

        int r;
#ifdef FEATURE_ROM_JPEG_DECODER
        if (hw)
            r = stacker_process_full_focus_hw(frames[i].path, accum,
                                              focus_map, aw, ah, force,
                                              crop_pct, dx, dy,
                                              hw_scale, hw_max_kb);
        else
#endif
        {
            r = stacker_process_full_focus(frames[i].path, accum, focus_map,
                                           aw, ah, force, crop_pct, dx, dy);
        }

        if (r == 0)
        {
            if (!base_set)
            {
                base_dx = frames[i].align_dx;
                base_dy = frames[i].align_dy;
                base_set = 1;
            }

            blended++;
            stacker_logf("focus frame %d/%d shift=%d,%d crop=%d%%",
                         i + 1, n, dx, dy, crop_pct);
        }
        else
        {
            stacker_logf("focus decode failed %s: %d", frames[i].path, r);

            if (r == STACKER_ENOMEM)
            {
                stacker_note_mem_failure();
                stacker_state = STACKER_STATE_ERROR;
                stacker_set_status("out of memory");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Focus buffer allocation failed.");
                return STACKER_ENOMEM;
            }

            if (r == STACKER_ECANCEL)
                return STACKER_ECANCEL;

            /* These errors happen before pixels are written, so the next
             * frame can still be used. */
            if (r == STACKER_ESIZE || r == STACKER_EREAD ||
                r == STACKER_ETHUMB || r == STACKER_ELAYOUT ||
                r == STACKER_EIMAGE)
                continue;

            stacker_state = STACKER_STATE_ERROR;
            stacker_set_status("full decode failed");
            stacker_set_warning(MENU_WARN_ADVICE,
                                "A full-res JPEG failed to decode; "
                                "composite aborted.");
            return STACKER_EFAIL;
        }

        stacker_progress_current = i + 1;
        stacker_set_status("working %d/%d", i + 1, n);
        stacker_statusbar_progress(i + 1, n);
        msleep(10);
    }

    *blended_out = blended;
    return 0;
}

static const char* stacker_blend_name(int blend)
{
    switch (blend)
    {
        case STACKER_BLEND_AVERAGE:  return "average";
        case STACKER_BLEND_MEDIAN:   return "median";
        case STACKER_BLEND_FOCUS:    return "focus";
        case STACKER_BLEND_ZONES:    return "zones";
        case STACKER_BLEND_FUSE:     return "hdr";
        case STACKER_BLEND_MIN:      return "min";
        case STACKER_BLEND_SUM:      return "sum";
        case STACKER_BLEND_SCREEN:   return "screen";
        case STACKER_BLEND_TRAILS:   return "trails";
        case STACKER_BLEND_SHARPEST: return "sharpest";
        case STACKER_BLEND_ROBUST:   return "robust";
        default:                     return "max";
    }
}

/* Gradient energy of a reduced luma plane.  Cheap and scene-independent
 * enough to rank the frames of a burst for Blend = Sharpest. */
static uint32_t stacker_luma_sharpness(const uint8_t* luma, int w, int h)
{
    if (!luma || w < 3 || h < 3)
        return 0;

    uint32_t score = 0;

    for (int y = 0; y < h; y++)
    {
        const uint8_t* row = luma + (size_t)y * w;
        const uint8_t* next = (y + 1 < h) ? row + w : 0;

        for (int x = 0; x < w - 1; x++)
        {
            int d = (int)row[x + 1] - (int)row[x];
            score += (uint32_t)(d < 0 ? -d : d);

            if (next)
            {
                d = (int)next[x] - (int)row[x];
                score += (uint32_t)(d < 0 ? -d : d);
            }
        }
    }

    return score;
}

/* Same score on a small RGB thumbnail, using the green channel. */
static uint32_t stacker_rgb_sharpness(const uint8_t* rgb, int w, int h)
{
    if (!rgb || w < 3 || h < 3)
        return 0;

    uint32_t score = 0;

    for (int y = 0; y < h; y++)
    {
        const uint8_t* row = rgb + (size_t)y * w * 3;
        const uint8_t* next = (y + 1 < h) ? row + w * 3 : 0;

        for (int x = 0; x < w - 1; x++)
        {
            int d = (int)row[(x + 1) * 3 + 1] - (int)row[x * 3 + 1];
            score += (uint32_t)(d < 0 ? -d : d);

            if (next)
            {
                d = (int)next[x * 3 + 1] - (int)row[x * 3 + 1];
                score += (uint32_t)(d < 0 ? -d : d);
            }
        }
    }

    return score;
}

/* Score each frame on its 1/8-scale luma and keep the best index in
 * *best_out.  Returns the number of frames scored. */
static int stacker_score_sharpest(stacker_frame_t* frames, int n, int hw,
                                  int* best_out)
{
    if (best_out)
        *best_out = -1;

    if (!frames || n <= 0)
        return 0;

    int scored = 0;
    int best = -1;
    uint32_t best_score = 0;

    stacker_phase = STACKER_PHASE_ALIGN;
    stacker_progress_total = n;
    stacker_progress_current = 0;

    for (int i = 0; i < n; i++)
    {
        if (stacker_shutdown)
            break;

        uint8_t* luma = 0;
        int lw = 0, lh = 0, fw = 0, fh = 0;
        int r = stacker_decode_align_luma(hw, frames[i].path, &luma,
                                          &lw, &lh, &fw, &fh);

        frames[i].sharp_score = 0;

        if (r == 0 && luma && lw > 2 && lh > 2)
        {
            frames[i].sharp_score = stacker_luma_sharpness(luma, lw, lh);
            scored++;

            stacker_logf("sharpest: %s score=%u", frames[i].path,
                         (unsigned)frames[i].sharp_score);

            if (best < 0 || frames[i].sharp_score > best_score)
            {
                best = i;
                best_score = frames[i].sharp_score;
            }
        }
        else
        {
            stacker_logf("sharpest: score decode failed %s: %d",
                         frames[i].path, r);
            if (r == STACKER_ENOMEM)
                stacker_note_mem_failure();
        }

        if (luma)
            free(luma);

        stacker_progress_current = i + 1;
        stacker_set_status("scoring %d/%d", i + 1, n);
        {
            char msg[64];
            snprintf(msg, sizeof(msg), "Stacker: scoring %d/%d", i + 1, n);
            statusbar_message(msg, 0);
        }
        msleep(5);
    }

    if (best_out)
        *best_out = best;

    return scored;
}

/* ------------------------------------------------------------------------- */
/* worker                                                                    */
/* ------------------------------------------------------------------------- */

static void stacker_free_accum(uint8_t** p, int yuv)
{
    if (!*p)
        return;
    if (yuv)
        yuv12_free(*p);
    else
        free(*p);
    *p = 0;
}

static void stacker_worker_task(void* unused)
{
    (void)unused;

    stacker_worker_alive = 1;
    stacker_frame_t* frames = 0;
    uint8_t* accum = 0;
    uint8_t* samples = 0;
    uint8_t* focus_map = 0;
    uint8_t* weight_map = 0;

    /* Let the task settle and give the menu a chance to close.  Card I/O
     * from a freshly created module task can block on this port. */
    msleep(300);

    if (!stacker_wait_menu_closed())
        goto done;

    /* Give Canon time to publish the last JPEG after the intervalometer
     * stops; a manually pressed "Create stack" can race the write queue. */
    msleep(1000);

    if (stacker_shutdown)
        goto done;

    if (is_intervalometer_running())
    {
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("intervalometer running");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Stop the intervalometer before blending.");
        goto done;
    }

    int source = stacker_source;
    int blend = stacker_blend;
    if (source < STACKER_SOURCE_THUMB || source > STACKER_SOURCE_FULL)
        source = STACKER_SOURCE_THUMB;
    if (blend < STACKER_BLEND_MAX || blend > STACKER_BLEND_LAST)
        blend = STACKER_BLEND_MAX;

#ifdef FEATURE_ROM_JPEG_DECODER
    if (stacker_hw_jpeg)
    {
        if (source != STACKER_SOURCE_FULL)
        {
            stacker_state = STACKER_STATE_ERROR;
            stacker_set_status("HW JPEG needs Full source");
            stacker_set_warning(MENU_WARN_ADVICE,
                                "Hardware JPEG requires Source = Full JPEG.");
            goto done;
        }
    }
#else
    if (stacker_hw_jpeg)
    {
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("HW JPEG needs native build");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Rebuild with ML_JPEG_DECODER=rom to use "
                            "Hardware JPEG.");
        goto done;
    }
#endif

    int want = stacker_frames;
    if (want < 2) want = 2;
    if (want > STACKER_MAX_FRAMES) want = STACKER_MAX_FRAMES;

    /* Median needs all samples in memory; keep it bounded. */
    if (blend == STACKER_BLEND_MEDIAN && want > STACKER_MEDIAN_MAX)
        want = STACKER_MEDIAN_MAX;

    /* Zones always uses exactly the three newest frames. */
    if (blend == STACKER_BLEND_ZONES)
        want = STACKER_ZONES;

    /* HDR fusion is slow; keep an accidental large bracket bounded. */
    if (blend == STACKER_BLEND_FUSE && want > STACKER_FUSE_MAX)
        want = STACKER_FUSE_MAX;

#ifdef FEATURE_ROM_JPEG_DECODER
    int hw_jpeg = stacker_hw_jpeg;
    int hw_scale = stacker_hw_scale;
    int hw_max_kb = stacker_hw_max_kb;
    if (hw_jpeg)
    {
        switch (stacker_hw_quality)
        {
            case STACKER_HW_FAST:
                hw_scale = 4;
                hw_max_kb = 4096;
                break;
            case STACKER_HW_GOOD:
                hw_scale = 2;
                hw_max_kb = 8192;
                break;
            case STACKER_HW_BETTER:
                hw_scale = 1;
                hw_max_kb = 16384;
                break;
            default:
                break;
        }
    }
#else
    int hw_jpeg = 0;
    int hw_scale = 0;
    int hw_max_kb = 0;
#endif

    /* Median keeps every sample and needs the ROM decoder for Full JPEG.
     * Robust streams a sum/min/max state, so Full JPEG stays one-pass on
     * the hardware path; without the ROM decoder it uses thumbnails. */
    int retain_frames = (blend == STACKER_BLEND_MEDIAN);
    int full = (source == STACKER_SOURCE_FULL) &&
               !(retain_frames && !hw_jpeg) &&
               !(blend == STACKER_BLEND_ROBUST && !hw_jpeg);

    /* Pointwise modes and Robust accumulate packed YUV12.  Sharpest copies
     * one frame, so it is also YUV12 when full. */
    int stream_yuv = (blend == STACKER_BLEND_MAX ||
                      blend == STACKER_BLEND_MIN ||
                      blend == STACKER_BLEND_AVERAGE ||
                      blend == STACKER_BLEND_SUM ||
                      blend == STACKER_BLEND_SCREEN ||
                      blend == STACKER_BLEND_TRAILS ||
                      blend == STACKER_BLEND_ZONES ||
                      blend == STACKER_BLEND_SHARPEST ||
                      blend == STACKER_BLEND_ROBUST);
    int acc_yuv = (full && stream_yuv) ||
                  (hw_jpeg && retain_frames);

    const char* source_name = hw_jpeg ? "full JPEG (HW)"
                            : full ? "full JPEG" : "thumbnail";
    const char* blend_name = stacker_blend_name(blend);

    stacker_logf("mode: source=%s blend=%s frames=%d", source_name,
                 blend_name, want);
    if (hw_jpeg)
        stacker_logf("hw quality=%d scale=%d max_kb=%d",
                     stacker_hw_quality, hw_scale, hw_max_kb);

    if ((retain_frames || blend == STACKER_BLEND_ROBUST) &&
        source == STACKER_SOURCE_FULL && !hw_jpeg)
        stacker_logf("%s: full JPEG unsupported, using thumbnails",
                     blend_name);

    /* 200 frame descriptors are too large for the 16 KB worker stack. */
    frames = malloc(sizeof(stacker_frame_t) * STACKER_MAX_FRAMES);
    if (!frames)
    {
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("out of memory");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Cannot allocate the frame list.");
        goto done;
    }

    stacker_clear_warning();
    stacker_phase = STACKER_PHASE_SCAN;
    stacker_set_status("scanning...");
    statusbar_message("Stacker: scanning...", 0);
    stacker_progress_current = 0;
    stacker_progress_total = 0;

    int n = stacker_scan_latest(frames, STACKER_MAX_FRAMES, want);
    stacker_logf("scan: requested=%d found=%d", want, n);

    if (stacker_shutdown)
        goto done;

    if (n < 0)
    {
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("cannot read B:/DCIM");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Cannot read B:/DCIM.");
        goto done;
    }

    if (n == 0)
    {
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("no JPEGs found");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "No JPEGs found in B:/DCIM.");
        goto done;
    }

    if (blend == STACKER_BLEND_ZONES && n < STACKER_ZONES)
    {
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("zones needs 3 JPEGs");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Zones needs 3 JPEGs; found %d.", n);
        goto done;
    }

    int focus_aligned = n;
    if (full && blend == STACKER_BLEND_FOCUS && n > 1)
    {
        int a = stacker_focus_align_frames(frames, n, hw_jpeg);
        if (a >= 0)
            focus_aligned = a;
    }

    /* Sharpest ranks the frames on reduced luma, then decodes only the
     * winner.  The thumbnail path scores inline instead. */
    int sharp_best = -1;
    if (full && blend == STACKER_BLEND_SHARPEST)
    {
        if (n > 1)
        {
            int scored = stacker_score_sharpest(frames, n, hw_jpeg,
                                                &sharp_best);
            stacker_logf("sharpest: scored %d/%d best=%d",
                         scored, n, sharp_best);
        }
        else
        {
            sharp_best = 0;
        }

        if (sharp_best < 0)
        {
            stacker_state = STACKER_STATE_ERROR;
            stacker_set_status("no sharp frame");
            stacker_set_warning(MENU_WARN_ADVICE,
                                "Sharpest: no frame could be scored.");
            goto done;
        }
    }

    stacker_progress_current = 0;
    stacker_progress_total = n;
    stacker_phase = STACKER_PHASE_BLEND;
    stacker_set_status("working 0/%d", n);
    stacker_statusbar_progress(0, n);

    int aw = 0, ah = 0;
    int blended = 0;
    int blend_failed = 0;
    int focus_crop_used = 100;

    if (full && blend == STACKER_BLEND_FOCUS)
    {
        int crop_pct = stacker_focus_crop_start();

        for (;;)
        {
            if (accum)
            {
                stacker_free_accum(&accum, acc_yuv);
            }
            if (focus_map)
            {
                free(focus_map);
                focus_map = 0;
            }

            aw = 0;
            ah = 0;
            blended = 0;

            int r = stacker_run_full_focus(frames, n, &accum, &focus_map,
                                           &aw, &ah, crop_pct,
                                           hw_jpeg, hw_scale, hw_max_kb,
                                           &blended);

            if (r == 0)
            {
                focus_crop_used = crop_pct;
                break;
            }

            if (r == STACKER_ECANCEL)
                break;

            if (r == STACKER_ENOMEM && stacker_focus_crop_is_auto() && crop_pct > 50)
            {
                crop_pct = (crop_pct == 100) ? 75 : 50;
                stacker_clear_warning();
                stacker_state = STACKER_STATE_RUNNING;
                stacker_set_status("oom; retry %d%% crop", crop_pct);
                stacker_statusbar_progress(0, n);
                {
                    char msg[64];
                    snprintf(msg, sizeof(msg),
                             "Stacker: out of memory; retry %d%% crop",
                             crop_pct);
                    statusbar_message(msg, 0);
                }
                stacker_logf("focus: out of memory; retrying at %d%% crop",
                             crop_pct);
                continue;
            }

            blend_failed = 1;
            break;
        }
    }
#ifdef FEATURE_ROM_JPEG_DECODER
    else if (hw_jpeg && retain_frames)
    {
        int used = 0;
        int r = stacker_process_median_hw(frames, n, &accum, &aw, &ah,
                                          hw_scale, hw_max_kb, &used);

        if (r == 0)
        {
            blended = used;
            stacker_logf("hw %s: %d/%d frames, %dx%d",
                         blend_name, used, n, aw, ah);
        }
        else
        {
            blend_failed = 1;
            stacker_state = STACKER_STATE_ERROR;

            if (r == STACKER_ENOMEM)
            {
                stacker_note_mem_failure();
                stacker_set_status("out of memory");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Hardware %s needs more memory; "
                                    "use HW quality Fast or fewer frames.",
                                    blend_name);
            }
            else if (r == STACKER_ECANCEL)
            {
                stacker_set_status("cancelled");
            }
            else
            {
                stacker_set_status("%s failed", blend_name);
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Hardware %s failed; check the "
                                    "JPEGs and HW quality.", blend_name);
            }
        }
    }
#endif
#ifdef FEATURE_ROM_JPEG_DECODER
    else if (blend == STACKER_BLEND_ROBUST && hw_jpeg)
    {
        uint8_t* rob_state = 0;
        int rob_w = 0, rob_h = 0, rob_count = 0;
        int rob_fail = 0;

        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            int r = stacker_process_robust_hw(frames[i].path, &rob_state,
                                              &rob_w, &rob_h, &rob_count,
                                              hw_scale, hw_max_kb);
            if (r == 0)
            {
                blended = rob_count;
            }
            else if (r == STACKER_ECANCEL)
            {
                break;
            }
            else if (r == STACKER_ENOMEM)
            {
                stacker_note_mem_failure();
                stacker_state = STACKER_STATE_ERROR;
                stacker_set_status("out of memory");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "HW Robust needs more memory; use "
                                    "HW quality Fast or fewer frames.");
                rob_fail = 1;
                break;
            }
            else if (r == STACKER_ESIZE || r == STACKER_EIMAGE ||
                     r == STACKER_ELAYOUT || r == STACKER_EBACKEND)
            {
                stacker_logf("hw robust skip %s: %d", frames[i].path, r);
                continue;
            }
            else
            {
                stacker_state = STACKER_STATE_ERROR;
                stacker_set_status("robust failed");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Hardware Robust failed; check the "
                                    "JPEGs and HW quality.");
                rob_fail = 1;
                break;
            }

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);
            msleep(10);
        }

        if (!rob_fail && !stacker_shutdown && rob_count > 0)
        {
            int r = stacker_finalize_robust_hw(&rob_state, rob_w, rob_h,
                                               rob_count, &accum);
            if (r == 0)
            {
                aw = rob_w;
                ah = rob_h;
                blended = rob_count;
                stacker_logf("hw robust: %d/%d frames, %dx%d",
                             rob_count, n, aw, ah);
            }
            else
            {
                if (r == STACKER_ENOMEM)
                {
                    stacker_note_mem_failure();
                    stacker_set_status("out of memory");
                    stacker_set_warning(MENU_WARN_ADVICE,
                                        "HW Robust output allocation failed.");
                }
                else if (r != STACKER_ECANCEL)
                {
                    stacker_state = STACKER_STATE_ERROR;
                    stacker_set_status("robust failed");
                    stacker_set_warning(MENU_WARN_ADVICE,
                                        "Hardware Robust finalization failed.");
                }
                if (r != STACKER_ECANCEL)
                    rob_fail = 1;
            }
        }

        if (rob_state)
            free(rob_state);
        if (rob_fail)
            blend_failed = 1;
    }
#endif
    else if (full)
    {
        int sharp_mode = (blend == STACKER_BLEND_SHARPEST);

        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            /* Sharpest decodes only the winning frame; copy it whole. */
            if (sharp_mode && i != sharp_best)
                continue;

            int call_blend = sharp_mode ? STACKER_BLEND_MAX : blend;
            int call_blended = sharp_mode ? 0 : blended;

            int r;
#ifdef FEATURE_ROM_JPEG_DECODER
            if (hw_jpeg)
            {
                if (call_blend == STACKER_BLEND_FUSE)
                {
                    r = stacker_process_full_fuse_hw(frames[i].path, &accum,
                                                     &weight_map, &aw, &ah,
                                                     call_blended == 0, n,
                                                     hw_scale, hw_max_kb);
                }
                else
                {
                    int zone = STACKER_ZONES - 1 - i;
                    r = stacker_process_full_jpeg_hw(frames[i].path, &accum,
                                                     &aw, &ah, call_blend,
                                                     call_blended, zone,
                                                     hw_scale, hw_max_kb);
                }
            }
            else
#endif
            if (call_blend == STACKER_BLEND_FUSE)
            {
                r = stacker_process_full_fuse(frames[i].path, &accum,
                                              &weight_map, &aw, &ah,
                                              call_blended == 0, n);
            }
            else
            {
                /* frames[] is newest first: newest -> right, oldest -> left. */
                int zone = STACKER_ZONES - 1 - i;
                r = stacker_process_full_jpeg(frames[i].path, &accum,
                                              &aw, &ah, call_blend,
                                              call_blended, zone);
            }

            if (r == 0)
            {
                blended++;
            }
            else
            {
                stacker_logf("full decode failed %s: %d", frames[i].path, r);

                if (r == STACKER_ENOMEM)
                {
                    stacker_note_mem_failure();
                    stacker_state = STACKER_STATE_ERROR;
                    stacker_set_status("out of memory");
                    stacker_set_warning(MENU_WARN_ADVICE,
                                        "Full-res buffer allocation failed; "
                                        "use Thumbnail source.");
                    blend_failed = 1;
                    break;
                }

                if (r == STACKER_EBACKEND)
                {
                    stacker_state = STACKER_STATE_ERROR;
                    stacker_set_status("hardware decode failed");
                    stacker_set_warning(MENU_WARN_ADVICE,
                                        "Hardware JPEG failed; reboot before "
                                        "retrying or switching to picojpeg.");
                    blend_failed = 1;
                    break;
                }

                if (r == STACKER_ECANCEL)
                    break;

                /* These errors happen before any pixels are written into the
                 * accumulator, so the next frame can still be used. */
                if (r == STACKER_ESIZE || r == STACKER_EREAD ||
                    r == STACKER_ETHUMB || r == STACKER_ELAYOUT ||
                    r == STACKER_EIMAGE)
                    continue;

                /* A decode error in the middle of a frame may have updated
                 * part of the accumulator; abort rather than produce a
                 * subtly wrong composite. */
                stacker_state = STACKER_STATE_ERROR;
                stacker_set_status("full decode failed");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "A full-res JPEG failed to decode; "
                                    "composite aborted.");
                blend_failed = 1;
                break;
            }

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);

            /* Full-res decode is CPU-heavy; yield to Canon. */
            msleep(10);
        }

        if (sharp_mode && blended > 0)
        {
            stacker_progress_current = n;
            stacker_set_status("working %d/%d", n, n);
            stacker_statusbar_progress(n, n);
            stacker_logf("sharpest: using frame %d/%d score=%u",
                         sharp_best + 1, n,
                         (unsigned)frames[sharp_best].sharp_score);
        }
    }
    else if (retain_frames)
    {
        int frame_bytes = 0;
        int k = 0;
        int max_samples = want;
        if (max_samples > STACKER_MEDIAN_MAX)
            max_samples = STACKER_MEDIAN_MAX;

        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            uint8_t* rgb = 0;
            int w = 0, h = 0;
            int r = stacker_decode_thumbnail_rgb(frames[i].path, &rgb, &w, &h);

            if (r == 0 && rgb && w > 0 && h > 0)
            {
                if (!samples)
                {
                    frame_bytes = w * h * 3;
                    samples = malloc((size_t)frame_bytes * max_samples);
                    if (!samples)
                    {
                        stacker_note_mem_failure();
                        free(rgb);
                        stacker_state = STACKER_STATE_ERROR;
                        stacker_set_status("out of memory");
                        stacker_set_warning(MENU_WARN_ADVICE,
                                            "Cannot allocate the %s "
                                            "sample buffer.", blend_name);
                        break;
                    }

                    aw = w;
                    ah = h;
                }

                if (w == aw && h == ah && k < max_samples)
                {
                    memcpy(samples + (size_t)k * frame_bytes, rgb, frame_bytes);
                    k++;
                }
                else if (w != aw || h != ah)
                {
                    stacker_logf("skip %s: thumbnail %dx%d != %dx%d",
                                 frames[i].path, w, h, aw, ah);
                }
            }
            else
            {
                stacker_logf("decode failed %s: %d", frames[i].path, r);
            }

            if (rgb)
                free(rgb);

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);
            msleep(20);
        }

        if (k > 0 && !stacker_shutdown)
        {
            accum = malloc((size_t)frame_bytes);
            if (!accum)
            {
                stacker_note_mem_failure();
                stacker_state = STACKER_STATE_ERROR;
                stacker_set_status("out of memory");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Cannot allocate the %s output.",
                                    blend_name);
            }
            else
            {
                int npix = aw * ah;

                for (int p = 0; p < npix; p++)
                {
                    if ((p & 0xFFF) == 0 && stacker_shutdown)
                        break;

                    for (int c = 0; c < 3; c++)
                    {
                        uint8_t vals[STACKER_MEDIAN_MAX];
                        int m = 0;

                        for (int j = 0; j < k; j++)
                        {
                            vals[m++] = samples[(size_t)j * frame_bytes +
                                                p * 3 + c];
                        }

                        /* k is at most STACKER_MEDIAN_MAX (32). */
                        for (int a = 1; a < m; a++)
                        {
                            uint8_t v = vals[a];
                            int b = a - 1;
                            while (b >= 0 && vals[b] > v)
                            {
                                vals[b + 1] = vals[b];
                                b--;
                            }
                            vals[b + 1] = v;
                        }

                        uint8_t med;
                        if (m & 1)
                        {
                            med = vals[m / 2];
                        }
                        else
                        {
                            med = (uint8_t)(((int)vals[m / 2 - 1] +
                                             vals[m / 2] + 1) / 2);
                        }

                        accum[p * 3 + c] = med;
                    }
                }

                blended = k;
            }
        }

        if (samples)
        {
            free(samples);
            samples = 0;
        }
    }
    else if (blend == STACKER_BLEND_ROBUST)
    {
        int k = 0;
        size_t nvals = 0;
        uint32_t* sums = 0;
        uint8_t* mins = 0;
        uint8_t* maxs = 0;

        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            uint8_t* rgb = 0;
            int w = 0, h = 0;
            int r = stacker_decode_thumbnail_rgb(frames[i].path, &rgb, &w, &h);

            if (r == 0 && rgb && w > 0 && h > 0)
            {
                if (!samples)
                {
                    nvals = (size_t)w * (size_t)h * 3u;
                    samples = malloc(nvals * 4u + nvals * 2u);
                    if (!samples)
                    {
                        stacker_note_mem_failure();
                        free(rgb);
                        stacker_state = STACKER_STATE_ERROR;
                        stacker_set_status("out of memory");
                        stacker_set_warning(MENU_WARN_ADVICE,
                                            "Cannot allocate the Robust "
                                            "accumulator.");
                        break;
                    }

                    sums = (uint32_t*)samples;
                    mins = samples + nvals * 4u;
                    maxs = mins + nvals;
                    aw = w;
                    ah = h;
                }

                if (w == aw && h == ah)
                {
                    int first = (k == 0);
                    for (size_t p = 0; p < nvals; p++)
                    {
                        uint8_t v = rgb[p];
                        if (first)
                        {
                            sums[p] = v;
                            mins[p] = v;
                            maxs[p] = v;
                        }
                        else
                        {
                            sums[p] += v;
                            if (v < mins[p]) mins[p] = v;
                            if (v > maxs[p]) maxs[p] = v;
                        }
                    }
                    k++;
                }
                else
                {
                    stacker_logf("skip %s: thumbnail %dx%d != %dx%d",
                                 frames[i].path, w, h, aw, ah);
                }
            }
            else
            {
                stacker_logf("decode failed %s: %d", frames[i].path, r);
            }

            if (rgb)
                free(rgb);

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);
            msleep(20);
        }

        if (k > 0 && !stacker_shutdown)
        {
            accum = malloc(nvals);
            if (!accum)
            {
                stacker_note_mem_failure();
                stacker_state = STACKER_STATE_ERROR;
                stacker_set_status("out of memory");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Cannot allocate the Robust output.");
            }
            else
            {
                int trim = (k >= 3);
                int denom = trim ? k - 2 : k;
                uint32_t step = (65536u + (uint32_t)(denom / 2)) /
                                (uint32_t)denom;

                for (size_t p = 0; p < nvals; p++)
                {
                    int32_t total = (int32_t)sums[p];
                    if (trim)
                        total -= (int32_t)mins[p] + (int32_t)maxs[p];
                    int32_t v = (total * (int32_t)step + 32768) >> 16;
                    if (v < 0) v = 0;
                    if (v > 255) v = 255;
                    accum[p] = (uint8_t)v;
                }
                blended = k;
            }
        }

        if (samples)
        {
            free(samples);
            samples = 0;
        }
    }
    else if (blend == STACKER_BLEND_FOCUS)
    {
        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            uint8_t* rgb = 0;
            int w = 0, h = 0;
            int r = stacker_decode_thumbnail_rgb(frames[i].path, &rgb, &w, &h);

            if (r == 0 && rgb && w > 0 && h > 0)
            {
                if (!accum)
                {
                    accum = malloc((size_t)w * h * 3);
                    focus_map = malloc((size_t)w * h);
                    if (!accum || !focus_map)
                    {
                        stacker_note_mem_failure();
                        free(rgb);
                        stacker_state = STACKER_STATE_ERROR;
                        stacker_set_status("out of memory");
                        stacker_set_warning(MENU_WARN_ADVICE,
                                            "Cannot allocate the focus "
                                            "buffers.");
                        blend_failed = 1;
                        break;
                    }

                    aw = w;
                    ah = h;
                    memset(accum, 0, (size_t)aw * ah * 3);
                    memset(focus_map, 0, (size_t)aw * ah);
                }

                if (w == aw && h == ah)
                {
                    uint8_t* luma = malloc((size_t)w * h);
                    if (!luma)
                    {
                        stacker_note_mem_failure();
                        free(rgb);
                        stacker_state = STACKER_STATE_ERROR;
                        stacker_set_status("out of memory");
                        stacker_set_warning(MENU_WARN_ADVICE,
                                            "Cannot allocate the focus "
                                            "luma buffer.");
                        blend_failed = 1;
                        break;
                    }

                    int npix = w * h;
                    for (int p = 0; p < npix; p++)
                    {
                        int o = p * 3;
                        luma[p] = (uint8_t)((77 * rgb[o + 0] +
                                             150 * rgb[o + 1] +
                                             29 * rgb[o + 2]) >> 8);
                    }

                    int force = (blended == 0);

                    for (int y = 0; y < h; y++)
                    {
                        for (int x = 0; x < w; x++)
                        {
                            int idx = y * w + x;
                            int m = luma[idx];
                            int a = (y > 0) ? luma[idx - w] : m;
                            int b = (y + 1 < h) ? luma[idx + w] : m;
                            int l = (x > 0) ? luma[idx - 1] : m;
                            int rr = (x + 1 < w) ? luma[idx + 1] : m;
                            int lap = 4 * m - l - rr - a - b;
                            if (lap < 0)
                                lap = -lap;

                            uint8_t sharp = (lap > 255) ? 255 : (uint8_t)lap;

                            if (force || sharp > focus_map[idx])
                            {
                                focus_map[idx] = sharp;
                                accum[idx * 3 + 0] = rgb[idx * 3 + 0];
                                accum[idx * 3 + 1] = rgb[idx * 3 + 1];
                                accum[idx * 3 + 2] = rgb[idx * 3 + 2];
                            }
                        }
                    }

                    free(luma);
                    blended++;
                }
                else
                {
                    stacker_logf("skip %s: thumbnail %dx%d != %dx%d",
                                 frames[i].path, w, h, aw, ah);
                }
            }
            else
            {
                stacker_logf("decode failed %s: %d", frames[i].path, r);
            }

            if (rgb)
                free(rgb);

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);
            msleep(20);
        }
    }
    else if (blend == STACKER_BLEND_FUSE)
    {
        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            uint8_t* rgb = 0;
            int w = 0, h = 0;
            int r = stacker_decode_thumbnail_rgb(frames[i].path, &rgb, &w, &h);

            if (r == 0 && rgb && w > 0 && h > 0)
            {
                int fr = stacker_fuse_thumbnail_rgb(rgb, w, h,
                                                    &accum, &weight_map,
                                                    &aw, &ah,
                                                    blended == 0, n);
                if (fr == 0)
                {
                    blended++;
                }
                else if (fr == STACKER_ESIZE)
                {
                    stacker_logf("skip %s: thumbnail %dx%d != %dx%d",
                                 frames[i].path, w, h, aw, ah);
                }
                else
                {
                    stacker_logf("hdr fuse failed %s: %d", frames[i].path, fr);
                    if (fr == STACKER_ENOMEM)
                        stacker_note_mem_failure();
                    stacker_state = STACKER_STATE_ERROR;
                    stacker_set_status(fr == STACKER_ENOMEM ? "out of memory"
                                                 : "hdr fuse failed");
                    stacker_set_warning(MENU_WARN_ADVICE,
                                        fr == STACKER_ENOMEM
                                        ? "Cannot allocate the HDR buffers."
                                        : "HDR fusion failed; check the JPEGs.");
                    blend_failed = 1;
                }
            }
            else
            {
                stacker_logf("decode failed %s: %d", frames[i].path, r);
            }

            if (rgb)
                free(rgb);

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);

            if (blend_failed)
                break;

            msleep(20);
        }
    }
    else if (blend == STACKER_BLEND_SHARPEST)
    {
        uint8_t* best_rgb = 0;
        int best_w = 0, best_h = 0;
        uint32_t best_score = 0;

        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            uint8_t* rgb = 0;
            int w = 0, h = 0;
            int r = stacker_decode_thumbnail_rgb(frames[i].path, &rgb, &w, &h);

            if (r == 0 && rgb && w > 2 && h > 2)
            {
                uint32_t score = stacker_rgb_sharpness(rgb, w, h);
                stacker_logf("sharpest: %s score=%u", frames[i].path,
                             (unsigned)score);

                if (!best_rgb || score > best_score)
                {
                    if (best_rgb)
                        free(best_rgb);
                    best_rgb = rgb;
                    best_w = w;
                    best_h = h;
                    best_score = score;
                    rgb = 0;
                }
            }
            else
            {
                stacker_logf("decode failed %s: %d", frames[i].path, r);
            }

            if (rgb)
                free(rgb);

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);
            msleep(20);
        }

        if (best_rgb)
        {
            accum = best_rgb;
            aw = best_w;
            ah = best_h;
            blended = 1;
            stacker_logf("sharpest: using best of %d, score=%u",
                         n, (unsigned)best_score);
        }
    }
    else
    {
        for (int i = 0; i < n; i++)
        {
            if (stacker_shutdown)
                break;

            uint8_t* rgb = 0;
            int w = 0, h = 0;
            int r = stacker_decode_thumbnail_rgb(frames[i].path, &rgb, &w, &h);

            if (r == 0 && rgb && w > 0 && h > 0)
            {
                if (!accum)
                {
                    accum = malloc((size_t)w * h * 3);
                    if (!accum)
                    {
                        stacker_note_mem_failure();
                        free(rgb);
                        stacker_state = STACKER_STATE_ERROR;
                        stacker_set_status("out of memory");
                        stacker_set_warning(MENU_WARN_ADVICE,
                                            "Cannot allocate the blend buffer.");
                        break;
                    }

                    aw = w;
                    ah = h;
                    memset(accum, 0, (size_t)aw * ah * 3);
                }

                if (w == aw && h == ah)
                {
                    int npix = aw * ah * 3;

                    if (blend == STACKER_BLEND_ZONES)
                    {
                        /* frames[] is newest first: newest -> right third. */
                        int zone = STACKER_ZONES - 1 - i;
                        int x0 = (blended == 0)
                               ? 0 : (aw * zone) / STACKER_ZONES;
                        int x1 = (blended == 0)
                               ? aw : (aw * (zone + 1)) / STACKER_ZONES;

                        for (int y = 0; y < ah; y++)
                        {
                            memcpy(accum + ((size_t)y * aw + x0) * 3,
                                   rgb + ((size_t)y * aw + x0) * 3,
                                   (size_t)(x1 - x0) * 3);
                        }
                    }
                    else if (blend == STACKER_BLEND_MAX)
                    {
                        for (int p = 0; p < npix; p++)
                        {
                            if (rgb[p] > accum[p])
                                accum[p] = rgb[p];
                        }
                    }
                    else if (blend == STACKER_BLEND_MIN)
                    {
                        for (int p = 0; p < npix; p++)
                        {
                            if (rgb[p] < accum[p])
                                accum[p] = rgb[p];
                        }
                    }
                    else if (blend == STACKER_BLEND_SUM)
                    {
                        for (int p = 0; p < npix; p++)
                        {
                            int v = accum[p] + rgb[p];
                            accum[p] = (uint8_t)(v > 255 ? 255 : v);
                        }
                    }
                    else if (blend == STACKER_BLEND_SCREEN)
                    {
                        for (int p = 0; p < npix; p++)
                        {
                            int v = accum[p] + rgb[p] -
                                    (accum[p] * rgb[p] + 127) / 255;
                            accum[p] = (uint8_t)(v > 255 ? 255 : v);
                        }
                    }
                    else if (blend == STACKER_BLEND_TRAILS)
                    {
                        int decay = stacker_trail_decay;
                        if (decay < 0) decay = 0;
                        if (decay > 100) decay = 100;
                        int d = decay * 255 / 100;

                        for (int p = 0; p < npix; p++)
                        {
                            int v = accum[p] * d / 255;
                            if (rgb[p] > v)
                                v = rgb[p];
                            accum[p] = (uint8_t)v;
                        }
                    }
                    else
                    {
                        int n1 = blended + 1;
                        for (int p = 0; p < npix; p++)
                        {
                            int cur = accum[p];
                            accum[p] = (uint8_t)
                                ((cur * blended + rgb[p] + n1 / 2) / n1);
                        }
                    }

                    blended++;
                }
                else
                {
                    stacker_logf("skip %s: thumbnail %dx%d != %dx%d",
                                 frames[i].path, w, h, aw, ah);
                }
            }
            else
            {
                stacker_logf("decode failed %s: %d", frames[i].path, r);
            }

            if (rgb)
                free(rgb);

            stacker_progress_current = i + 1;
            stacker_set_status("working %d/%d", i + 1, n);
            stacker_statusbar_progress(i + 1, n);

            /* Yield to Canon and let a menu-open request pause the next FIO. */
            msleep(20);
        }
    }

    if (stacker_shutdown)
    {
        stacker_free_accum(&accum, acc_yuv);
        goto done;
    }

    if (blend_failed)
    {
        stacker_free_accum(&accum, acc_yuv);
        goto done;
    }

    if (blended <= 0 || !accum)
    {
        stacker_free_accum(&accum, acc_yuv);

        /* Keep a more specific error set by the full-res/median paths. */
        if (stacker_state != STACKER_STATE_ERROR)
        {
            stacker_state = STACKER_STATE_ERROR;
            stacker_set_status("no decodable frames");
            stacker_set_warning(MENU_WARN_ADVICE,
                                "No decodable JPEG frames in the selection.");
        }

        goto done;
    }

    /* The weight map is no longer needed while the BMP is written. */
    if (weight_map)
    {
        free(weight_map);
        weight_map = 0;
    }

    /* The blend succeeded; a recoverable allocator warning from this run is
     * now stale.  Replace it with the completion notice. */
    stacker_clear_mem_warning();

    stacker_phase = STACKER_PHASE_WAIT_SAVE;
    stacker_set_status("finished; close menu to save");
    statusbar_message("Stacker: finished; close menu to save", 0);

    if (!stacker_wait_menu_closed() || stacker_shutdown)
    {
        stacker_free_accum(&accum, acc_yuv);
        goto done;
    }

    stacker_phase = STACKER_PHASE_SAVE;
    stacker_set_status("saving...");
    statusbar_message("Stacker: saving...", 0);

    if (is_intervalometer_running())
    {
        stacker_free_accum(&accum, acc_yuv);
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("intervalometer running");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Stop the intervalometer before writing the output.");
        goto done;
    }

    const char* prefix = (blend == STACKER_BLEND_FUSE) ? "HDR" : "STK";
    const char* fallback = (blend == STACKER_BLEND_FUSE) ? "HDR" : "STACKER";
    stacker_save_result_t saved;
    int ok = stacker_save_composite(prefix, fallback, accum, aw, ah,
                                    acc_yuv, &saved);
    const char* out_label = (saved.use_bmp && saved.use_jpg) ? "BMP+JPEG"
                           : (saved.use_jpg ? "JPEG" : "BMP");

    int bmp_ok = saved.bmp_ok;
    int jpg_ok = saved.jpg_ok;

    if (!ok && saved.use_bmp && saved.use_jpg && (bmp_ok || jpg_ok))
    {
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Only %s was written.", bmp_ok ? "BMP" : "JPEG");
    }

    stacker_free_accum(&accum, acc_yuv);

    if (ok)
    {
        const char* path = saved.path;
        const char* base = strrchr(path, '/');
        base = base ? base + 1 : path;

        stacker_state = STACKER_STATE_DONE;
        stacker_set_status("saved %s (%d)", base, blended);
        {
            char msg[64];
            snprintf(msg, sizeof(msg), "Stacker: saved %s (%d)", base, blended);
            statusbar_message(msg, 5000);
        }
        if (blend == STACKER_BLEND_ZONES && blended < STACKER_ZONES)
        {
            stacker_set_warning(MENU_WARN_ADVICE,
                                "Zones: only %d/3 frames decoded; "
                                "a zone is a fallback.", blended);
        }
        else if (blend == STACKER_BLEND_FUSE && blended < 2)
        {
            stacker_set_warning(MENU_WARN_ADVICE,
                                "HDR: only %d frame decoded; no fusion.",
                                blended);
        }
        else if (blend == STACKER_BLEND_FOCUS && focus_aligned < n)
        {
            stacker_set_warning(MENU_WARN_ADVICE,
                                "Focus: %d/%d aligned; %d%% crop.",
                                focus_aligned, n, focus_crop_used);
        }
        else if (blend == STACKER_BLEND_FOCUS && focus_crop_used < 100)
        {
            stacker_set_warning(MENU_WARN_INFO,
                                "Blended %d frames (focus, %d%% crop) "
                                "into %dx%d %s.",
                                blended, focus_crop_used, aw, ah,
                                out_label);
        }
        else if (blend == STACKER_BLEND_SHARPEST && sharp_best >= 0 &&
                 sharp_best < n)
        {
            stacker_set_warning(MENU_WARN_INFO,
                                "Sharpest: frame %d/%d, score %u.",
                                sharp_best + 1, n,
                                (unsigned)frames[sharp_best].sharp_score);
        }
        else if (blend == STACKER_BLEND_MEDIAN && hw_jpeg && blended < n)
        {
            stacker_set_warning(MENU_WARN_ADVICE,
                                "HW Median: used %d/%d frames (memory).",
                                blended, n);
        }
        else
        {
            stacker_set_warning(MENU_WARN_INFO,
                                "Blended %d frames (%s, %s) into %dx%d %s.",
                                blended, source_name, blend_name, aw, ah,
                                out_label);
        }
        if (blend == STACKER_BLEND_FOCUS)
            stacker_logf("saved %s frames=%d source=%s blend=%s "
                         "size=%dx%d crop=%d%% aligned=%d/%d",
                         path, blended, source_name, blend_name,
                         aw, ah, focus_crop_used, focus_aligned, n);
        else
            stacker_logf("saved %s frames=%d source=%s blend=%s size=%dx%d",
                         path, blended, source_name, blend_name, aw, ah);
    }
    else
    {
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("write failed");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Cannot write the stacked image.");
        stacker_logf("write failed: %s", saved.path);
    }

done:
    stacker_phase = STACKER_PHASE_IDLE;

    if (stacker_state == STACKER_STATE_ERROR)
    {
        char msg[64];
        snprintf(msg, sizeof(msg), "Stacker: %s", stacker_status);
        statusbar_message(msg, 5000);
    }

    if (focus_map)
        free(focus_map);
    if (weight_map)
        free(weight_map);
    if (samples)
        free(samples);
    if (frames)
        free(frames);
    stacker_progress_current = 0;
    stacker_progress_total = 0;
    stacker_busy = 0;
    stacker_worker_alive = 0;
}

static void stacker_start_worker(void)
{
    if (stacker_busy || stacker_shutdown || stacker_live_worker_alive)
        return;

    stacker_busy = 1;
    stacker_worker_alive = 1;
    stacker_state = STACKER_STATE_RUNNING;
    stacker_progress_current = 0;
    stacker_progress_total = 0;
    stacker_clear_warning();
    /* Drop a red allocator warning left by an earlier run, so it cannot mask
     * this run's progress. */
    stacker_clear_mem_warning();
    stacker_set_status("starting...");
    statusbar_message("Stacker: starting...", 0);

    struct task* t = task_create("Stacker_Work", 0x1b, 0x4000,
                                 stacker_worker_task, 0);
    if (!t)
    {
        stacker_busy = 0;
        stacker_worker_alive = 0;
        stacker_state = STACKER_STATE_ERROR;
        stacker_set_status("cannot start task");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Cannot start the stacker worker.");
        statusbar_message("Stacker: cannot start task", 5000);
        info_led_blink(4, 100, 100);
        STACKER_TRACE("worker task_create failed");
    }
}

/* ------------------------------------------------------------------------- */
/* poll task                                                                 */
/* ------------------------------------------------------------------------- */

static void stacker_poll_task(void* unused)
{
    (void)unused;

    msleep(500);

    /* If the module is loaded while a sequence is already running, arm the
     * automatic mode so the stop edge is still handled. */
    int prev_running = is_intervalometer_running();
    int prev_auto = stacker_auto;
    int prev_busy = 0;
    int led_on = 0;
    uint32_t led_next = 0;
    uint32_t probe_next = 0;
    stacker_auto_armed = stacker_auto && prev_running;

    while (!stacker_shutdown)
    {
        int running = is_intervalometer_running();
        int auto_mode = stacker_auto;
        uint32_t now = get_ms_clock_value();

        /* Look for an unfinished live checkpoint while the card is idle.
         * Menu updates cannot do card I/O, so cache the result here. */
        if (!stacker_live_worker_alive && !stacker_busy &&
            !stacker_live_checkpoint_found && !gui_menu_shown() &&
            (int32_t)(now - probe_next) >= 0)
        {
            stacker_live_checkpoint_probe();
            probe_next = now + 10000;
        }

        /* Blink the blue LED while a stack is running.  Keep this
         * non-blocking; completion/error blinks are done on the edge. */
        if (stacker_busy)
        {
            if ((int32_t)(now - led_next) >= 0)
            {
                led_on = !led_on;
                if (led_on) info_led_on(); else info_led_off();
                led_next = now + 500;
            }
        }
        else if (led_on)
        {
            info_led_off();
            led_on = 0;
        }

        if (prev_busy && !stacker_busy)
        {
            info_led_off();
            led_on = 0;
            if (stacker_state == STACKER_STATE_DONE)
                info_led_blink(2, 100, 100);
            else if (stacker_state == STACKER_STATE_ERROR)
                info_led_blink(4, 100, 100);
        }
        prev_busy = stacker_busy;

        if (!auto_mode)
        {
            stacker_auto_armed = 0;
        }
        else if (running && (!prev_running || !prev_auto))
        {
            /* Rising edge, or auto was enabled while a sequence was running. */
            stacker_auto_armed = 1;
            stacker_set_status("auto: waiting for stop");
            stacker_logf("auto: armed");
        }

        if (auto_mode && !running && prev_running && stacker_auto_armed)
        {
            stacker_auto_armed = 0;

            if (stacker_live_worker_alive)
            {
                stacker_set_status("auto: live stack active, skipped");
                stacker_logf("auto: skipped while live stack active");
            }
            else if (stacker_busy)
            {
                stacker_set_status("auto: busy, skipped");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Auto stack skipped: worker was busy.");
                statusbar_message("Stacker: auto skipped (busy)", 3000);
                stacker_logf("auto: sequence stopped while busy");
            }
            else
            {
                stacker_request = 1;
                stacker_set_status("auto: waiting for card");
                stacker_logf("auto: sequence stopped, queued");
            }
        }

        if (stacker_live_start_request && !stacker_live_worker_alive)
        {
            if (gui_menu_shown())
            {
                snprintf(stacker_live_status, sizeof(stacker_live_status),
                         "live: queued, close menu");
            }
            else if (stacker_busy)
            {
                stacker_live_start_request = 0;
                stacker_live_state = STACKER_LIVE_STATE_ERROR;
                stacker_live_warn_level = MENU_WARN_ADVICE;
                snprintf(stacker_live_status, sizeof(stacker_live_status),
                         "live: offline busy");
                snprintf(stacker_live_warning, sizeof(stacker_live_warning),
                         "Wait for the current stack to finish.");
            }
            else
            {
                stacker_live_start_worker();
            }
        }

        if (stacker_request && !stacker_busy)
        {
            if (gui_menu_shown())
            {
                stacker_set_status("queued: close menu");
            }
            else if (is_intervalometer_running())
            {
                stacker_request = 0;
                stacker_set_status("intervalometer running");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Stop the intervalometer before blending.");
                statusbar_clear();
            }
            else if (stacker_live_worker_alive)
            {
                stacker_request = 0;
                stacker_set_status("live stack active");
                stacker_set_warning(MENU_WARN_ADVICE,
                                    "Stop live stacking first.");
                statusbar_clear();
            }
            else
            {
                stacker_request = 0;
                stacker_start_worker();
            }
        }

        prev_running = running;
        prev_auto = auto_mode;
        msleep(100);
    }

    stacker_auto_armed = 0;
    info_led_off();
    stacker_poll_alive = 0;
}

/* ------------------------------------------------------------------------- */
/* menu request                                                              */
/* ------------------------------------------------------------------------- */

void stacker_request_run(void)
{
    if (stacker_shutdown)
        return;

    if (stacker_busy || stacker_live_worker_alive)
    {
        stacker_set_status("busy");
        stacker_set_warning(MENU_WARN_ADVICE,
                            stacker_live_worker_alive
                            ? "Stop live stacking first."
                            : "A blend is already running.");
        return;
    }

    if (is_intervalometer_running())
    {
        stacker_set_status("intervalometer running");
        stacker_set_warning(MENU_WARN_ADVICE,
                            "Stop the intervalometer before blending.");
        return;
    }

    stacker_clear_warning();
    stacker_state = STACKER_STATE_IDLE;
    stacker_request = 1;
    stacker_set_status("queued: close menu");
    statusbar_message("Stacker: queued; close menu", 0);
}

/* ------------------------------------------------------------------------- */
/* module init / deinit                                                      */
/* ------------------------------------------------------------------------- */

static unsigned int stacker_init(void)
{
#ifdef FEATURE_ROM_JPEG_DECODER
    if (!stacker_rom_defaults_v1)
    {
        stacker_hw_jpeg = 1;
        stacker_source = STACKER_SOURCE_FULL;
        stacker_rom_defaults_v1 = 1;
    }
#endif
    stacker_menu_add();

    /* Keep init light: no card I/O and no large allocations here. */
    stacker_shutdown = 0;
    stacker_request = 0;
    stacker_busy = 0;
    stacker_worker_alive = 0;
    stacker_progress_current = 0;
    stacker_progress_total = 0;
    stacker_state = STACKER_STATE_IDLE;
    stacker_phase = STACKER_PHASE_IDLE;
    stacker_auto_armed = 0;
    stacker_live_state = STACKER_LIVE_STATE_IDLE;
    stacker_live_start_request = 0;
    stacker_live_start_mode = STACKER_LIVE_MODE_START;
    stacker_live_checkpoint_found = 0;
    stacker_live_checkpoint_count = 0;
    stacker_live_stop_request = 0;
    stacker_live_worker_alive = 0;
    stacker_live_shot_seq = 0;
    stacker_live_processed = 0;
    stacker_live_skipped = 0;
    stacker_live_warn_level = 0;
    snprintf(stacker_live_status, sizeof(stacker_live_status), "live: idle");
    stacker_live_warning[0] = 0;
    stacker_set_status("ready");
    stacker_clear_warning();
    statusbar_clear();
    stacker_poll_alive = 1;

    struct task* t = task_create("Stacker_Poll", 0x1a, 0x2000,
                                 stacker_poll_task, 0);
    if (!t)
    {
        stacker_poll_alive = 0;
        STACKER_TRACE("poll task_create failed");
    }

    return 0;
}

static unsigned int stacker_deinit(void)
{
    stacker_shutdown = 1;
    stacker_request = 0;

    for (int i = 0; i < STACKER_MAX_FRAMES &&
         (stacker_poll_alive || stacker_worker_alive ||
          stacker_live_worker_alive); i++)
        msleep(50);

    if (stacker_poll_alive || stacker_worker_alive ||
        stacker_live_worker_alive)
        STACKER_TRACE("deinit: tasks still running (poll=%d worker=%d live=%d)",
                    stacker_poll_alive, stacker_worker_alive,
                    stacker_live_worker_alive);

    statusbar_clear();
    info_led_off();

    /* Do not free the decode buffers under a still-running worker. */
    if (!stacker_worker_alive && !stacker_live_worker_alive)
        stacker_release_buffers();

    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(stacker_init)
    MODULE_DEINIT(stacker_deinit)
    MODULE_LONGNAME("Stacker")
MODULE_INFO_END()

static unsigned int stacker_interval_cbr(unsigned int ctx)
{
    (void)ctx;
    stacker_live_notify_shot();
    return 0;
}

MODULE_CBRS_START()
    /* Polled from stacker_poll_task; CBR_SHOOT_TASK does not fire on this port. */
    MODULE_CBR(CBR_INTERVALOMETER, stacker_interval_cbr, 0)
MODULE_CBRS_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(stacker_frames)
    MODULE_CONFIG(stacker_source)
    MODULE_CONFIG(stacker_output)
    MODULE_CONFIG(stacker_blend)
    MODULE_CONFIG(stacker_auto)
    MODULE_CONFIG(stacker_log)
    MODULE_CONFIG(stacker_focus_crop)
    MODULE_CONFIG(stacker_focus_margin)
    MODULE_CONFIG(stacker_trail_decay)
    MODULE_CONFIG(stacker_live_auto)
    MODULE_CONFIG(stacker_live_checkpoint_frames)
    MODULE_CONFIG(stacker_live_snapshot)
#ifdef FEATURE_ROM_JPEG_DECODER
    MODULE_CONFIG(stacker_hw_jpeg)
    MODULE_CONFIG(stacker_hw_quality)
    MODULE_CONFIG(stacker_hw_scale)
    MODULE_CONFIG(stacker_hw_max_kb)
#endif
MODULE_CONFIGS_END()
