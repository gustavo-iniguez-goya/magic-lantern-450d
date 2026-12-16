/* Live-stack checkpoint format and recovery helpers. */

#ifndef _stacker_checkpoint_h_
#define _stacker_checkpoint_h_

#include "stacker.h"

#define STACKER_CHECKPOINT_MAGIC     0x53544B4Cu
#define STACKER_CHECKPOINT_VERSION   1u
#define STACKER_CHECKPOINT_HEADER    64

typedef struct
{
    int blend;
    int w;
    int h;
    int frames;
    int skipped;
    int hw_jpeg;
    int hw_scale;
    int hw_max_kb;
    int trail_decay;
    int last_folder;
    int last_fn;
} stacker_checkpoint_meta_t;

/* Probe only the headers; updates stacker_live_checkpoint_found/count.
 * Does not verify the payload checksum. */
void stacker_live_checkpoint_probe(void);

/* Save the raw accumulator into the alternating slot for `seq`.
 * Returns 1 on success; the previous slot stays valid until this completes. */
int stacker_live_checkpoint_save(const uint8_t* accum,
                                 const stacker_checkpoint_meta_t* meta,
                                 uint32_t seq);

/* Load the newest checksum-valid checkpoint.  Returns 1 on success (with
 * *accum allocated via yuv12_alloc), 0 when no valid checkpoint exists, and
 * -1 when allocation or I/O failed before a candidate could be validated. */
int stacker_live_checkpoint_load(uint8_t** accum,
                                 stacker_checkpoint_meta_t* meta,
                                 uint32_t* seq);

/* Remove both checkpoint slots and both viewable snapshot slots. */
void stacker_live_checkpoint_clear(void);

/* Write a viewable BMP or JPEG copy into alternating snapshot slot 0/1.
 * The format follows Output: JPEG when Output is JPEG/BMP+JPEG, else BMP. */
int stacker_live_snapshot_write(const uint8_t* accum, int w, int h, int slot);

#endif
