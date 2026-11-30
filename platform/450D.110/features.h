// Small feature set, we'll just define each one 
// look in all_features.h

#define CONFIG_RAW_LIVEVIEW

/* Canon ImagePlayer type-7 hardware JPEG encoder (12bpp packed YUV input).
 * Implemented in platform/450D.110/jpeg-rom.c.  Modules use this only when
 * the macro is defined; otherwise they keep their software/BMP fallback. */
#define FEATURE_ROM_JPEG_ENCODER

/* Memory-corruption diagnostics: the periodic memcheck guard sweep
 * ("mem.sweep" config) and the enlarged tracking table.  The memcheck
 * correctness fixes (header magic, alias-coherent access, origin recovery,
 * refused-free accounting) are NOT gated: they are correct on every port.
 * Enabled here because the 450D small heap makes leaked blocks and phantom
 * reports matter; see docs/investigations/memcheck-leak-bug/README.md. */
#define FEATURE_MEMCHECK_SWEEP

/** Overlay menu **/
#define FEATURE_GLOBAL_DRAW
//~ #define FEATURE_ZEBRA
//~ #define FEATURE_ZEBRA_FAST
/* Not usable on this port: the LV YUV buffers and the BMP overlay are not
 * image sources here.  Use the lvfocus module instead (PITFALLS 3.18). */
//~ #define FEATURE_FOCUS_PEAK
//~ #define FEATURE_FOCUS_PEAK_DISP_FILTER // too slow
//~ #define FEATURE_MAGIC_ZOOM
//~ #define FEATURE_CROPMARKS
//~ #define FEATURE_GHOST_IMAGE
#define FEATURE_SPOTMETER
#define FEATURE_COLOR_SCHEME                // 
//~ #define FEATURE_FALSE_COLOR
#define FEATURE_HISTOGRAM
// #define FEATURE_WAVEFORM
#define FEATURE_VECTORSCOPE

// #define FEATURE_EXPSIM                      // ok but feature not completed

/* Expo menu */
#define FEATURE_EXPO_ISO_DIGIC              //
#define FEATURE_EXPO_LOCK                   //
#define FEATURE_EXPO_ISO                    //
#define FEATURE_EXPO_SHUTTER                //
#define FEATURE_EXPO_APERTURE               //
#define FEATURE_EXPO_PRESET                 //
#define FEATURE_EXPO_OVERRIDE               //
#define FEATURE_PICSTYLE                    //
#define FEATURE_REC_PICSTYLE                //
#define FEATURE_WHITE_BALANCE               //

    
// #define FEATURE_OVERLAYS_IN_PLAYBACK_MODE

#define FEATURE_DONT_CLICK_ME
#define FEATURE_SCREEN_LAYOUT               // 
    
/** Focus menu **/

#define FEATURE_AF_PATTERNS

/* Spike: enable ML's core focus-bracket capture on the 450D.
 * This only uses LiveView lens focus, the normal shutter release and
 * Canon properties; it does not touch ROM, bootflags or raw NVRAM. */
#define FEATURE_FOCUS_STACKING

/** Shoot menu **/

/* Advanced Bracket (HDR stills bracketing).  The generic dependency is
 * CONFIG_PROP_REQUEST_CHANGE, but the 450D now sets Tv, ISO and aperture
 * through its own direct _prop_request_change() helpers, so the feature can
 * be enabled without enabling the generic wrapper.  Exposure bracketing is
 * intended for M mode; the AE-compensation path (Av/Tv/P) and flash bracket
 * still need direct helpers. */
#define FEATURE_HDR_BRACKETING

#define FEATURE_INTERVALOMETER

/* Bulb timer: the 450D uses PROP_REMOTE_BULB_RELEASE_START/END and the
 * 0x80030025 bulb-time counter.  The generic dependency is
 * CONFIG_PROP_REQUEST_CHANGE, which is disabled on this port. */
#define FEATURE_BULB_TIMER

/* Show module load milestones on the 450D photo-mode status line. */
#define CONFIG_MODULE_LOAD_STATUS
#define FEATURE_LV_DISPLAY_GAIN
#undef FEATURE_FLEXINFO

// #undef CONFIG_RAW_LIVEVIEW
// #define CONFIG_RAW_LIVEVIEW
// #undef FEATURE_OVERLAYS_IN_PLAYBACK_MODE

// anything else working? no idea
#define FEATURE_SCREENSHOT
#define FEATURE_SHOW_GUI_EVENTS
#define FEATURE_SHOW_TASKS
#define FEATURE_SHOW_EDMAC_INFO
#define FEATURE_SHOW_IMAGE_BUFFERS_INFO

#define FEATURE_SHOW_CMOS_TEMPERATURE
#define FEATURE_SHOW_FREE_MEMORY

/* The FSU path parser on this port rejects components longer than 20
 * characters and paths longer than 254, returning CFS error 0x1000000c;
 * fio-ml.c checks this flag and reports a clear [FIO] error instead. */
#define CONFIG_FIO_PATH_LIMITS_450D
