/**
 * mj_rec - Motion JPEG AVI recorder for the 450D.
 *
 * Shared interface for the split sources:
 *   mj_rec.c          core lifecycle, polling and module registration
 *   mj_rec_log.c      card log, heap guard and trace snapshots
 *   mj_rec_avi.c      AVI format, writer task and frame append
 *   mj_rec_capture.c  LiveView capture: ROM hook, polling, LV qscale patch
 *   mj_rec_gui.c      LiveView entry and on-screen status
 *   mj_rec_menu.c     ML menu entries and callbacks
 *   mj_rec_dirs.c     card folder and 8.3 file name handling
 */

#ifndef _mj_rec_h_
#define _mj_rec_h_

#include <dryos.h>
#include <debug.h>
#include <mem.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <raw.h>
#include <shoot.h>
#include <zebra.h>
#include <beep.h>
#include <lens.h>
#include <focus.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <battery.h>
#include <powersave.h>
#include <patch.h>
#include <gui-common.h>
#include <propvalues.h>
#include <fio-ml.h>
#include <state-object.h>
#include <arm-mcr.h>

#include "../lv_rec/lv_rec.h"
#include "../mlv_rec/mlv.h"

#define MJ_TRACE(fmt, ...) ML_TRACE(2, "[MJREC] " fmt, ## __VA_ARGS__)

/* Single core, preemptive tasks: keep the queue handoff from being reordered
 * by the compiler around the ownership flag. */
#define MJ_BARRIER() __asm__ __volatile__("" ::: "memory")

#define LEDBLUE     *(volatile int*)0xC02200E8
#define LEDRED      *(volatile int*)0xC02200E0
#define LEDON   0x46
#define LEDOFF  0x44

/* Why the current clip failed, for the status bar. */
#define MJ_REC_FAIL_NONE    0
#define MJ_REC_FAIL_WRITE   1
#define MJ_REC_FAIL_SPLIT   2
#define MJ_REC_FAIL_CLOSE   3
#define MJ_REC_FAIL_TIMEOUT 4
#define MJ_REC_FAIL_START   5

/* ROM hook at the LiveView JPEG display path. */
#define MJ_REC_HOOK_ADDR 0xFFAD586Cu

/* Buffer size forced when the heap is tight. */
#define MJ_HEAP_TIGHT_BUF (384 * 1024)

/* Config variables (defined in mj_rec.c). */
extern int mj_rec_fps_index;
extern int mj_rec_size;
extern int mj_rec_buf_index;
extern int mj_rec_lvq_index;
extern int mj_rec_hook_enabled;
extern int mj_rec_delay_index;
extern int mj_rec_log_enabled;
extern int mj_rec_filecap_index;

/* AVI file format.  Packed to 2 bytes because the header is assembled by
 * writing fields at fixed offsets. */
#define HEADERBYTES     0x1000      /* 4k */
#define MAXSOFTDESC_SZ  30
#define MAXCOMMENT_SZ   64
#define MAXDATE_SZ      22

#define FILECAP_IDX_1GB 0
#define FILECAP_IDX_2GB 1
#define FILECAP_IDX_3GB 2
#define FILECAP_IDX_4GB 3

#pragma pack(push, 2)

struct AVIHeader
{
    uint32_t dwMicroSecPerFrame;
    uint32_t dwMaxBytesPerSec;
    uint32_t dwReserved1;           /* must be 0 */
    uint32_t dwFlags;               /* 0 ? */
    uint32_t dwTotalFrames;
    uint32_t dwInitialFrames;       /* must be 0 */
    uint32_t dwStreams;             /* number of streams */
    uint32_t dwSuggestedBufferSize;
    uint32_t dwWidth;
    uint32_t dwHeight;
    uint32_t dwReserved[4];         /* all must be 0 */
};

struct AVIStreamHeader
{
    uint32_t fccType;               /* 'vids' */
    uint32_t fccHandler;            /* 'mjpg' */
    uint32_t dwFlags;               /* here 0 */
    uint16_t wPriority;             /* here 0 */
    uint16_t wLanguage;             /* here 0 */
    uint32_t dwInitialFrames;       /* here 0 */
    uint32_t dwScale;               /* dwMicroSecPerFrame */
    uint32_t dwRate;                /* 1000000 */
    uint32_t dwStart;               /* here 0 */
    uint32_t dwLength;              /* dwTotalFrames */
    uint32_t dwSuggestedBufferSize; /* largest chunk in the stream */
    uint32_t dwQuality;             /* from 0 to 10000 */
    uint32_t dwSampleSize;          /* here 0 */
    struct                          /* here all fields zero */
    {
        uint16_t left;
        uint16_t top;
        uint16_t right;
        uint16_t bottom;
    } rcFrame;
};

struct AVIStreamFormat
{
    uint32_t biSize;                /* must be 40 */
    int32_t  biWidth;
    int32_t  biHeight;
    uint16_t biPlanes;              /* must be 1 */
    uint16_t biBitCount;            /* here 24 */
    uint32_t biCompression;         /* 'MJPG' or 0x47504A4D */
    uint32_t biSizeImage;           /* size of the image in bytes */
    int32_t  biXPelsPerMeter;       /* here 0 */
    int32_t  biYPelsPerMeter;       /* here 0 */
    uint32_t biClrUsed;             /* here 0 */
    uint32_t biClrImportant;        /* here 0 */
};

struct AVIIndexChunk
{
    uint32_t ckID;
    uint32_t flags;
    uint32_t offset;                /* offset from 'movi' to frame chunk */
    uint32_t size;                  /* size of frame chunk */
};

typedef struct
{
    FILE* fd;
    uint32_t realHeaderSize;
    uint32_t frames;
    double fps;
    unsigned char* index;
    uint32_t index_curpos;
    uint32_t* pindex_real_size;
    uint32_t index_size;
    unsigned char* header;
    uint32_t* pFileSize;
    uint32_t* pDataSize;
    struct AVIHeader* aviheader;
    struct AVIStreamHeader* avistreamheader;
    struct AVIStreamFormat* avistreamformat;
    char* pSoftStr;
    char* pCommentStr;
    char* pDateStr;
    unsigned char* cache;
    unsigned int cache_sz;
    unsigned int cache_pos;
} RIFFFILE;

#pragma pack(pop)

/* Cross-file state.  Volatile flags are polled by tasks or the LV callback. */
extern RIFFFILE* mjpeg;

extern volatile int mj_rec_started;
extern volatile int mj_rec_lowmem;
extern volatile int mj_rec_limit_hit;
extern volatile int mj_rec_write_error;
extern volatile int mj_rec_write_partial;
extern volatile int mj_rec_fail_reason;
extern volatile int write_done;
extern volatile int mj_rec_quit;
extern volatile int mj_rec_poll_running;
extern volatile int mj_rec_writer_running;

extern int mj_rec_start_request;
extern int mj_rec_stop_request;

extern int FioTime;
extern int OldFioTime;
extern volatile int len;
extern int mj_last_write_size;
extern uint32_t lvsize;

extern char* pFioBuf[2];
extern char* fiobuf[2];
extern int FrameCount;
extern int mj_rec_total_written;
extern int max_frame_size;
extern int chunk_size[2];
extern int CurrentBufIndex;
extern volatile int FioBufIndex;
extern int DropCount;
extern volatile int FioBufFull[2];

extern int mj_rec_active_bufsz;
extern int mj_rec_active_w;
extern int mj_rec_active_h;
extern int mj_rec_active_fps;
extern int mj_rec_active_delay;

extern uint32_t mj_rec_next_capture_ms;
extern uint32_t mj_rec_movi_pos;

extern volatile int mj_rec_patched;
extern volatile int mj_rec_hook_busy;
extern uint32_t mj_rec_last_flush;
extern uint32_t mj_rec_start_time;

extern int mj_rec_lvq_instr_patched;

/* src/dm-spy.c; writes the current ML trace ring without resetting it. */
extern void ml_trace_snapshot(void);
extern int ml_trace_enabled(void);

/* mj_rec_log.c */
void mj_logf(const char* fmt, ...);
void mj_mem_trace(const char* where);
int mj_heap_level(void);
int mj_heap_stop_now(void);
void mj_heap_log(const char* where);
void mj_trace_snapshot_now(void);

/* mj_rec.c: settings getters */
int mj_rec_get_delay(void);
int mj_rec_get_fps(void);
int mj_rec_buf_size(void);
uint32_t mj_rec_filecap_bytes(void);
const char* mj_rec_fail_message(void);
void mj_rec_get_size(int* w, int* h);

/* mj_rec_avi.c */
void* mjpegCreateFile(const char* fname);
int mjpegSetup(void* p, int fwidth, int fheight, double fps, int quality);
int mjpegSetInfo(void* p, const char* software, const char* comment,
                 const char* date);
void mj_rec_avi_set_info(void* p);
int mjpegSetMaxChunkSize(void* p, unsigned int sz);
int mjpegCloseFile(void* p);
void mj_mark_full(int idx);
void mj_rec_append_frame(char* src, uint32_t size, int use_dma);
void mj_rec_writer_task(void* unused);

/* mj_rec_capture.c */
void mj_rec_capture_frame(void);
int mj_rec_lvq_value(void);
void mj_rec_lvq_apply(void);
void mj_rec_lvq_restore(void);
int mj_rec_hook_install(void);
int mj_rec_hook_remove(void);

/* mj_rec_gui.c */
void mj_rec_draw_status(void);
int mj_rec_enter_lv(void);

/* mj_rec_menu.c */
void mj_rec_menu_register(void);

/* mj_rec_dirs.c */
char* mj_rec_get_name(void);
char* mj_rec_get_next_name(void);

/* mj_rec.c */
int mj_rec_start(int force);
void mj_rec_stop(void);
void mj_rec_free_buffers(void);

#endif
