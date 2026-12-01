
#include "dryos.h"
#include "menu.h"
#include "console.h"
#include "libtcc.h"
#include "tcc-glue.h"
#include "module.h"
#include "boot-log.h"
#include "config.h"
#include "string.h"
#include "property.h"
#include "beep.h"
#include "bmp.h"
#include "patch.h"

#ifdef CONFIG_MODULE_LOAD_STATUS
#include "shoot.h"
#endif

#ifndef CONFIG_MODULES_MODEL_SYM
#error Not defined file name with symbols
#endif
#define MAGIC_SYMBOLS                 "ML/MODULES/"CONFIG_MODULES_MODEL_SYM

/* unloads TCC after linking the modules */
/* note: this breaks module_exec and ETTR */
#define CONFIG_TCC_UNLOAD

extern int sscanf(const char *str, const char *format, ...);

/* TCC's error text (tcc_error/tcc_error_noabort) normally goes to printf, i.e.
 * the hidden console, so a failed load shows only "ret=-1" in the boot trace.
 * Capture it for the trace, the Modules menu and the status message. */
static char module_tcc_error[160] = "";

static void module_tcc_error_cb(void* opaque, const char* msg)
{
    if (!msg)
        return;

    snprintf(module_tcc_error, sizeof(module_tcc_error), "%s", msg);
    boot_log("tcc: %s", msg);
}

/* src/tcc-glue.c: FIO failures seen while streaming a .mo into TCC. */
extern int tcc_io_errors;
extern int tcc_io_last_off;


static module_entry_t module_list[MODULE_COUNT_MAX];

#ifdef CONFIG_TCC_UNLOAD
static void* module_code = NULL;
#else
static TCCState *module_state = NULL;
#endif

static struct menu_entry module_submenu[];
static struct menu_entry module_menu[];

CONFIG_INT("module.autoload", module_autoload_disabled, 0);
CONFIG_INT("module.console", module_console_enabled, 0);
CONFIG_INT("module.ignore_crashes", module_ignore_crashes, 0);

/* Largest TCC relocate block this camera is known to carry while still leaving
 * room for boot-time temp buffers.  Platform value; 0 disables the check.
 * See PITFALLS 15.8a for the measurement method. */
#ifndef MODULE_RELOCATE_MAX_KB
#define MODULE_RELOCATE_MAX_KB 0
#endif
static CONFIG_INT("module.max_kb", module_max_relocate_kb, MODULE_RELOCATE_MAX_KB);

/* Measured size of the current relocate block (bytes), 0 before relocation. */
static uint32_t module_relocate_size = 0;

/* Estimated cost of every enabled module (bytes), from the ELF section headers. */
static uint32_t module_estimate_enabled(void);

static uint32_t module_rd32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t module_rd16(const uint8_t* p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* Estimate the bytes this module adds to the TCC relocate block, without
 * loading it: sum the .mo sections TCC copies there (SHF_ALLOC + REL/RELA +
 * SYMTAB/STRTAB), with section alignment.  Measured against hardware boot
 * logs this is -14%..+3% (PITFALLS 15.8a), so callers add a margin.
 * Returns 0 when the file is not a usable ELF32 (then no estimate is shown). */
#define MODULE_ELF_MAX_SECTIONS 32      /* .mo files here have <= 20 */

/* FIO/DMA can write up to a sector past the requested size (PITFALLS 15.2b),
 * so every buffer that FIO reads into is allocated/declared with slack. */
#define FIO_DMA_SLACK 512

static uint32_t module_estimate_relocate(const char* filename, uint32_t fsize)
{
    static uint8_t shdr[MODULE_ELF_MAX_SECTIONS * 40 + FIO_DMA_SLACK];
    static uint8_t hdr[52 + FIO_DMA_SLACK];
    uint32_t total = 0;

    if (!filename || fsize < 52)
        return 0;

    FILE* f = FIO_OpenFile(filename, O_RDONLY | O_SYNC);
    if (!f)
        return 0;

    if (FIO_ReadFile(f, (char*)hdr, 52) != 52)
        goto out;
    if (hdr[0] != 0x7F || hdr[1] != 'E' || hdr[2] != 'L' || hdr[3] != 'F')
        goto out;
    if (hdr[4] != 1 || hdr[5] != 1)          /* ELF32, little endian */
        goto out;

    uint32_t shoff    = module_rd32(hdr + 0x20);
    uint16_t shentsz  = module_rd16(hdr + 0x2E);
    uint16_t shnum    = module_rd16(hdr + 0x30);

    if (shentsz != 40 || shnum < 1 || shnum > MODULE_ELF_MAX_SECTIONS)
        goto out;
    if (shoff < 52 || shoff >= fsize)
        goto out;
    if ((uint32_t)shnum * shentsz > fsize - shoff)
        goto out;

    if (FIO_SeekSkipFile(f, (int64_t)shoff, SEEK_SET) < 0)
        goto out;
    if (FIO_ReadFile(f, (char*)shdr, shnum * shentsz) != (int)(shnum * shentsz))
        goto out;

    total = 0;
    for (int i = 0; i < shnum; i++)
    {
        uint8_t* s = shdr + i * shentsz;
        uint32_t type  = module_rd32(s + 4);
        uint32_t flags = module_rd32(s + 8);
        uint32_t size  = module_rd32(s + 20);
        uint32_t align = module_rd32(s + 32);

        if (align == 0) align = 1;
        if (align > 64) align = 64;

        /* SHF_ALLOC plus the relocation/symbol tables TCC keeps in the image */
        if ((flags & 2) || type == 2 || type == 3 || type == 4 || type == 9)
            total += (size + align - 1) / align * align;
    }

out:
    FIO_CloseFile(f);
    return total;
}

static uint32_t module_estimate_enabled(void)
{
    uint32_t total = 0;
    for (int i = 0; i < MODULE_COUNT_MAX; i++)
        if (module_list[i].enabled)
            total += module_list[i].relocate_est;
    return total;
}

char *module_lockfile = MODULE_PATH"LOADING.LCK";

/* Last module-loading stage, written into the lock file so the next boot can
 * report it after a freeze.  File I/O only; never call from memcheck.
 *
 * The lock file is written BEFORE the boot-log line: if a card write stalls,
 * BOOT.LOG keeps the previous line while LOADING.LCK already names the stage
 * that was being written, which tells an init hang from a trace-write hang. */
static void module_lock_set(const char* stage)
{
    if (!stage)
        return;

    FILE* f = FIO_CreateFile(module_lockfile);
    if (f)
    {
        FIO_WriteFile(f, stage, strlen(stage));
        FIO_CloseFile(f);
    }

    boot_log("lock: %s", stage);
}

static void module_lock_read(char* out, int size)
{
    if (!out || size <= 0)
        return;

    out[0] = 0;

    /* Read through a padded buffer: FIO may write past the requested size. */
    static char tmp[64 + FIO_DMA_SLACK];

    uint32_t fsize = 0;
    if (FIO_GetFileSize(module_lockfile, &fsize) != 0 || fsize == 0)
        return;

    if (fsize > sizeof(tmp) - 1)
        fsize = sizeof(tmp) - 1;

    FILE* f = FIO_OpenFile(module_lockfile, O_RDONLY | O_SYNC);
    if (!f)
        return;

    int r = FIO_ReadFile(f, tmp, (int)fsize);
    FIO_CloseFile(f);

    if (r > 0 && r <= (int)sizeof(tmp) - 1)
    {
        tmp[r] = 0;
        snprintf(out, size, "%s", tmp);
    }
}

static struct msg_queue * module_mq = 0;
// #define MSG_MODULE_LOAD_ALL 1
// #define MSG_MODULE_UNLOAD_ALL 2
#define MSG_MODULE_LOAD_OFFLINE_STRINGS 3 /* argument: module index in high half (FFFF0000) */
#define MSG_MODULE_UNLOAD_OFFLINE_STRINGS 4 /* same argument */

static int module_load_symbols(TCCState *s, char *filename)
{
    uint32_t size = 0;
    FILE* file = NULL;
    char *buf = NULL;
    uint32_t count = 0;
    uint32_t pos = 0;

    if( FIO_GetFileSize( filename, &size ) != 0 )
    {
        printf("Error loading '%s': File does not exist\n", filename);
        return -1;
    }
    buf = fio_malloc(size + FIO_DMA_SLACK);
    if(!buf)
    {
        printf("Error loading '%s': File too large\n", filename);
        return -1;
    }

    file = FIO_OpenFile(filename, O_RDONLY | O_SYNC);
    if (!file)
    {
        printf("Error loading '%s': File does not exist\n", filename);
        fio_free(buf);
        return -1;
    }
    if (FIO_ReadFile(file, buf, size) != (int)size)
    {
        printf("Error loading '%s': short read\n", filename);
        FIO_CloseFile(file);
        fio_free(buf);
        return -1;
    }
    FIO_CloseFile(file);
    buf[size] = 0;      /* the parser below stops on NUL, not on the size */

    while(buf[pos])
    {
        char address_buf[16];
        char symbol_buf[128];
        uint32_t length = 0;
        uint32_t address = 0;

        while(buf[pos + length] && buf[pos + length] != ' ' && length < sizeof(address_buf))
        {
            address_buf[length] = buf[pos + length];
            length++;
        }
        address_buf[length] = '\000';

        pos += length + 1;
        length = 0;

        while(buf[pos + length] && buf[pos + length] != '\r' && buf[pos + length] != '\n' && length < sizeof(symbol_buf))
        {
            symbol_buf[length] = buf[pos + length];
            length++;
        }
        symbol_buf[length] = '\000';

        pos += length + 1;
        length = 0;

        while(buf[pos + length] && (buf[pos + length] == '\r' || buf[pos + length] == '\n'))
        {
            pos++;
        }
        //~ sscanf(address_buf, "%x", &address);
        address = strtoul(address_buf, NULL, 16);

        if (tcc_guard_add_symbol(s, symbol_buf, (void*)address) < 0)
        {
            boot_log("tcc: add_symbol aborted at %s code=%d",
                     symbol_buf, tcc_exit_code_get());
            fio_free(buf);
            return -1;
        }
        count++;
    }
    
    fio_free(buf);
    return 0;
}

/* this is not perfect, as .Mo and .mO aren't detected. important? */
static int module_valid_filename(char* filename)
{
    int len = strlen(filename);
    
    if((len < 3) || (filename[0] == '.') || (filename[0] == '_'))
    {
        return 0;
    }
    
    if(!strcmp(&filename[len - 3], ".MO") || !strcmp(&filename[len - 3], ".mo") )
    {
        return 1;
    }
    
    return 0;
}

/* must be called before unloading TCC */
static void module_update_core_symbols(TCCState* state)
{
    printf("Updating symbols...\n");

    extern struct module_symbol_entry _module_symbols_start[];
    extern struct module_symbol_entry _module_symbols_end[];
    struct module_symbol_entry * module_symbol_entry = _module_symbols_start;

    for( ; module_symbol_entry < _module_symbols_end ; module_symbol_entry++ )
    {
        void* old_address = *(module_symbol_entry->address);
        void* new_address = (void*) tcc_get_symbol(state, (char*) module_symbol_entry->name);
        if (new_address)
        {
            if (new_address != module_symbol_entry->address)
            {
                *(module_symbol_entry->address) = new_address;
                printf("  [i] upd: %s %x => %x\n", module_symbol_entry->name, old_address, new_address);
            }
            else
            {
                /* you have declared a non-static MODULE_SYMBOL (or MODULE_FUNCTION), which got exported into the SYM file */
                /* this will not work; fix it by declaring it as static */
                console_show();
                printf("  [E] wtf: %s (should be static)\n", module_symbol_entry->name);
            }
        }
        else
        {
            printf("  [i] 404: %s %x\n", module_symbol_entry->name, old_address);
        }
    }
}

/* Fresh linker state with the core symbol table loaded.  Also used after a
 * failed tcc_add_file(): tcc_load_object_file() merges sections before it
 * validates relocations, so a rejected file leaves the sections and the
 * relocations it did not reach in the state; tcc_relocate() would then apply
 * those entries at the wrong offsets, inside the *other* modules' code and
 * data.  Such a state must never be relocated (PITFALLS 15.10). */
static TCCState* module_state_new(void)
{
    TCCState *state = tcc_guard_new();
    if (!state)
        return NULL;

    tcc_set_error_func(state, 0, module_tcc_error_cb);
    if (tcc_guard_set_options(state, "-nostdlib") < 0)
    {
        boot_log("tcc: set_options aborted code=%d err=%s",
                 tcc_exit_code_get(), module_tcc_error);
        tcc_delete(state);
        return NULL;
    }

    if (module_load_symbols(state, MAGIC_SYMBOLS) < 0)
    {
        boot_log("tcc: symbol load aborted code=%d err=%s",
                 tcc_exit_code_get(), module_tcc_error);
        tcc_delete(state);
        return NULL;
    }

    return state;
}

static void _module_load_all(uint32_t list_only)
{
    TCCState *state = NULL;
    uint32_t module_cnt = 0;
    struct fio_file file;
    uint32_t update_properties = 0;
    const char *load_abort_reason = "no linker state";

    if(module_console_enabled)
    {
        console_show();
    }
    else
    {
        console_hide();
    }

#ifdef CONFIG_TCC_UNLOAD
    if (module_code)
#else
    if (module_state)
#endif
    {
        printf("Modules already loaded.\n");
        beep();
        return;
    }

    /* initialize linker */
    state = module_state_new();
    if (!state)
    {
        NotifyBox(2000, "Missing symbol file: " MAGIC_SYMBOLS );
        console_show();
        return;
    }

    printf("Scanning modules...\n");
    struct fio_dirent * dirent = FIO_FindFirstEx( MODULE_PATH, &file );
    if( IS_ERROR(dirent) )
    {
        NotifyBox(2000, "Module dir missing" );
        tcc_delete(state); console_show();
        return;
    }

    do
    {
        if (file.mode & ATTR_DIRECTORY) continue; // is a directory
        if (module_valid_filename(file.name))
        {
            char module_name[MODULE_FILENAME_LENGTH];

            /* get filename, remove extension and append _init to get the init symbol */
            //printf("  [i] found: %s\n", file.name);
            
            /* ensure the buffer is null terminated */
            memset(module_name, 0x00, sizeof(module_name));
            strncpy(module_name, file.name, MODULE_NAME_LENGTH);
            strncpy(module_list[module_cnt].filename, file.name, MODULE_FILENAME_LENGTH);
            snprintf(module_list[module_cnt].long_filename, sizeof(module_list[module_cnt].long_filename), "%s%s", MODULE_PATH, module_list[module_cnt].filename);

            /* Estimated relocate cost, from the ELF section headers only.  Done
             * here (boot, module task) so the Modules menu never needs card
             * I/O to answer "does this still fit?". */
            uint32_t msize = 0;
            if (FIO_GetFileSize(module_list[module_cnt].long_filename, &msize) == 0)
            {
                module_list[module_cnt].relocate_est =
                    module_estimate_relocate(module_list[module_cnt].long_filename, msize);
            }


            uint32_t pos = 0;
            while(module_name[pos])
            {
                /* extension starting? terminate string */
                if(module_name[pos] == '.')
                {
                    module_name[pos] = '\000';
                    break;
                }
                else if(module_name[pos] >= 'A' && module_name[pos] <= 'Z')
                {
                    /* make lowercase */
                    module_name[pos] |= 0x20;
                }
                pos++;
            }
            strncpy(module_list[module_cnt].name, module_name, sizeof(module_list[module_cnt].name));
            
            /* check for a .en file that tells the module is enabled */
            char enable_file[MODULE_FILENAME_LENGTH];
            snprintf(enable_file, sizeof(enable_file), "%s%s.en", get_config_dir(), module_list[module_cnt].name);
            
            /* if enable-file is nonexistent, dont load module */
            if(!config_flag_file_setting_load(enable_file))
            {
                module_list[module_cnt].enabled = 0;
                snprintf(module_list[module_cnt].status, sizeof(module_list[module_cnt].status), "OFF");
                snprintf(module_list[module_cnt].long_status, sizeof(module_list[module_cnt].long_status), "Module disabled");
                //printf("  [i] %s\n", module_list[module_cnt].long_status);
            }
            else
            {
                module_list[module_cnt].enabled = 1;
            
                if(list_only)
                {
                    snprintf(module_list[module_cnt].status, sizeof(module_list[module_cnt].status), "");
                    snprintf(module_list[module_cnt].long_status, sizeof(module_list[module_cnt].long_status), "Module not loaded");
                }
                else
                {
                    snprintf(module_list[module_cnt].status, sizeof(module_list[module_cnt].status), "???");
                    snprintf(module_list[module_cnt].long_status, sizeof(module_list[module_cnt].long_status), "Seems linking failed. Unknown symbols?");
                }
            }

            module_cnt++;
            if (module_cnt >= MODULE_COUNT_MAX)
            {
                NotifyBox(2000, "Too many modules" );
                break;
            }
        }
    } while( FIO_FindNextEx( dirent, &file ) == 0);
    FIO_FindClose(dirent);
    
    /* sort modules */
    for (int i = 0; i < (int) module_cnt-1; i++)
    {
        for (int j = i+1; j < (int) module_cnt; j++)
        {
            if (
                    /* loaded modules first, then alphabetically */
                    (module_list[i].enabled == 0 && module_list[j].enabled) || 
                    (module_list[i].enabled == module_list[j].enabled && strcmp(module_list[i].name, module_list[j].name) > 0)
               )
            {
                module_entry_t aux = module_list[i];
                module_list[i] = module_list[j];
                module_list[j] = aux;
            }
        }
    }
    

    /* dont load anything, just return */
    if(list_only)
    {
        boot_log("load all: list only");
        tcc_delete(state);
        return;
    }

    boot_log("load all: count=%d", (int)module_cnt);
    for (uint32_t i = 0; i < module_cnt; i++)
    {
        uint32_t sz = 0;
        FIO_GetFileSize(module_list[i].long_filename, &sz);
        boot_log("  %s %s %d",
                 module_list[i].enabled ? "ON" : "off",
                 module_list[i].filename, (int)sz);
    }

    /* load modules.
     *
     * A failed tcc_add_file() cannot be recovered in place: the file's
     * sections are already merged and every relocation entry the parse did not
     * reach keeps its original r_offset/r_info, so tcc_relocate() would patch
     * the merged sections (i.e. the other modules) at the wrong places.  The
     * state is therefore thrown away and the pass is repeated without the
     * module that failed.  Each failure marks one module, so this terminates. */
    uint32_t load_restarts = 0;
load_modules:
    tcc_io_errors = 0;
    tcc_io_last_off = 0;
    printf("Load modules...\n");
    for (uint32_t mod = 0; mod < module_cnt; mod++)
    {
        if(module_list[mod].enabled && !module_list[mod].error)
        {
            printf("  [i] load: %s\n", module_list[mod].filename);
            boot_log("add start %s mfree=%d afree=%d", module_list[mod].filename,
                     (int)MALLOC_FREE_MEMORY, (int)GetFreeMemForAllocateMemory());
            char stage[64];
            snprintf(stage, sizeof(stage), "add %s", module_list[mod].filename);
            module_lock_set(stage);
            module_tcc_error[0] = 0;
            int ret = 0;
            if (tcc_guard_add_file(state, module_list[mod].long_filename, &ret) < 0)
            {
                /* TCC aborted internally (memory full, bad relocation, ...).
                 * The state is not safe to relocate; discard it and let the
                 * abort path below mark the enabled modules. */
                boot_log("tcc: add aborted %s code=%d err=%s",
                         module_list[mod].filename, tcc_exit_code_get(),
                         module_tcc_error);
                load_abort_reason = "TCC aborted";
                tcc_delete(state);
                state = NULL;
                break;
            }
            module_list[mod].valid = 1;
            boot_log("add end %s ret=%d ioerr=%d iopos=%d mfree=%d",
                     module_list[mod].filename, ret, tcc_io_errors,
                     tcc_io_last_off, (int)MALLOC_FREE_MEMORY);

            /* seems bad, disable it */
            if(ret < 0)
            {
                module_list[mod].error = 1;
                snprintf(module_list[mod].status, sizeof(module_list[mod].status), "FileErr");
                /* module_tcc_error holds TCC's own reason ("invalid object
                 * file", "memory full", ...); without a callback the console
                 * is the only place it appears. */
                snprintf(module_list[mod].long_status, sizeof(module_list[mod].long_status),
                         "Load failed: %s (ret %d)",
                         module_tcc_error[0] ? module_tcc_error : "unknown error",
                         (int)ret);
                printf("  [E] %s\n", module_list[mod].long_status);

                /* discard the half-merged state and start the pass over.
                 * Each failure marks one module, so the counter is only a
                 * backstop; if it ever trips, refuse to relocate the state. */
                if (load_restarts++ >= module_cnt)
                {
                    tcc_delete(state);
                    state = NULL;
                    break;
                }

                char restart[64];
                snprintf(restart, sizeof(restart), "restart without %s",
                         module_list[mod].name);
                module_lock_set(restart);
                boot_log("load restart without %s", module_list[mod].filename);

                for (uint32_t i = 0; i < module_cnt; i++)
                {
                    module_list[i].info = 0;
                    module_list[i].strings = 0;
                    module_list[i].prop_handlers = 0;
                    module_list[i].cbr = 0;
                    module_list[i].config = 0;
                }

                tcc_delete(state);
                state = module_state_new();
                if (!state)
                    break;      /* handled by the abort path below */
                goto load_modules;
            }
        }
    }

    if (!state)
    {
        /* no safe linker state (symbol load, module parse or relocation
         * aborted); refuse to relocate a partial state */
        boot_log("load aborted: %s err=%s", load_abort_reason, module_tcc_error);
        for (uint32_t i = 0; i < module_cnt; i++)
        {
            if (module_list[i].enabled)
            {
                module_list[i].error = 1;
                snprintf(module_list[i].status, sizeof(module_list[i].status), "Err");
                snprintf(module_list[i].long_status, sizeof(module_list[i].long_status),
                         "Load aborted: %s", load_abort_reason);
            }
        }
        module_lock_set("load aborted");
#ifdef CONFIG_MODULE_LOAD_STATUS
        statusbar_error_msg("Modules: aborted, see BOOT.LOG.");
#endif
        console_show();
        return;
    }

    printf("Linking..\n");
    boot_log("relocate start");
    module_lock_set("relocate");
#ifdef CONFIG_TCC_UNLOAD
    int size = 0;
    int reloc_status = -1;

    if (tcc_guard_relocate(state, NULL, &size) < 0)
    {
        boot_log("tcc: relocate(size) aborted code=%d", tcc_exit_code_get());
        size = -1;
    }
    
    if (size > 0)
    {
        /* Keep the module image 32-byte aligned.  The memcheck header sits
         * MEM_SEC_ZONE bytes before the malloc pointer; a non-aligned module
         * image shares a cache line with that header (the first module data
         * is pano_status), and a payload write can clobber the header.  The
         * 31 extra bytes are never freed: the relocate block lives until
         * reboot. */
        uint32_t alloc = (uint32_t)size + 32u;
        void* raw = (void*) malloc(alloc);

        /* The relocate block is a plain malloc: with a module set whose block
         * nearly fits the small Canon heap it lands in malloc/AllocateMemory
         * and leaves ML with almost no usable headroom.  Canon then takes the
         * rest during normal operation, and even a 10 KB config save or a
         * 295 KB file read has no allocator (PITFALLS 15.8a).  If this
         * placement would leave less than MODULE_RELOCATE_MIN_MALLOC_KB, move
         * the same block to the shoot pool.  Placement only; no limit changes.
         * Large module sets already need the ROM-hook trampolines (15.5). */
        if (raw && MALLOC_FREE_MEMORY < MODULE_RELOCATE_MIN_MALLOC_KB * 1024)
        {
            boot_log("relocate move alloc=%s mfree=%d",
                     mem_block_allocator_name(raw),
                     (int)MALLOC_FREE_MEMORY);
            free(raw);

            /* MEM_TEMPORARY makes the allocator prefer shoot_malloc while the
             * block itself lives until reboot.  Fall back if shoot is full. */
            raw = (void*) tmp_malloc(alloc);
            if (!raw)
                raw = (void*) malloc(alloc);
        }
        else if (!raw)
        {
            /* The small heap could not take it at all; try the shoot pool. */
            raw = (void*) tmp_malloc(alloc);
        }

        void* buf = raw
                  ? (void*)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u)
                  : NULL;

        if (buf)
        {
            /* Record where the block landed (PITFALLS 15.5/15.8): a block in
             * the low heap is within the ROM patch BL reach, one in the shoot
             * pool needs the trampoline. */
            boot_log("relocate buf=%x raw=%x alloc=%s mfree=%d",
                     (unsigned int)buf, (unsigned int)raw,
                     mem_block_allocator_name(raw),
                     (int)MALLOC_FREE_MEMORY);

            if (tcc_guard_relocate(state, buf, &reloc_status) < 0)
            {
                boot_log("tcc: relocate aborted code=%d", tcc_exit_code_get());
                reloc_status = -1;
                free(raw);      /* buf is an aligned offset inside raw */
                buf = NULL;
            }
            else
            {
                module_code = buf;
                module_relocate_size = (uint32_t)size;
            }
        }
    }
    boot_log("relocate end size=%d status=%d est=%d",
             (int)size, (int)reloc_status, (int)module_estimate_enabled());
    if(size < 0 || reloc_status < 0)
#else
    int ret = -1;
    if (tcc_guard_relocate(state, TCC_RELOCATE_AUTO, &ret) < 0)
    {
        boot_log("tcc: relocate aborted code=%d", tcc_exit_code_get());
        ret = -1;
    }
    boot_log("relocate end ret=%d", ret);
    if(ret < 0)
#endif
    {
        printf("  [E] failed to link modules\n");
        for (uint32_t mod = 0; mod < module_cnt; mod++)
        {
            if(module_list[mod].enabled)
            {
                module_list[mod].error = 1;
                snprintf(module_list[mod].status, sizeof(module_list[mod].status), "Err");
                snprintf(module_list[mod].long_status, sizeof(module_list[mod].long_status), "Linking failed");
            }
        }
        tcc_delete(state); console_show();
        return;
    }

    /* The relocate block lives in shoot_malloc for large module sets.  Probe
     * the allocator paths runtime code uses, but treat the result as a
     * prediction: it is logged only, and never raises the persistent status
     * warning.  The failed allocation itself is still recorded in BOOT.LOG
     * and Debug -> Free Memory by the allocator.
     *
     * 64 KB is the 4-64 KB read_entire_file() tier (rounded to 64 KB) and
     * shoot_malloc's minimum allocation.  Module configs are < 4 KB and use
     * the 4 KB AllocateMemory tier, so they are not covered by this probe. */
    mem_statusbar_warn_suspend(1);

    void* temp_probe = fio_malloc(64 * 1024);
    if (temp_probe)
    {
        fio_free(temp_probe);
    }
    else
    {
        boot_log("relocate leaves no 64 KB temp for 4-64 KB reads");
    }

    /* The menu backup, screenshot and (before the console cache lifetime fix)
     * full-console cache all need one BMP_VRAM_SIZE block.  Probe the same
     * malloc path the menu uses; the real lazy allocation failure is logged
     * from menu.c. */
    void* menu_probe = malloc(BMP_VRAM_SIZE);
    if (menu_probe)
    {
        free(menu_probe);
    }
    else
    {
        boot_log("relocate leaves no %d KB menu buffer", (int)(BMP_VRAM_SIZE / 1024));
    }

    mem_statusbar_warn_suspend(0);
    
    /* load modules symbols */
    printf("Register modules...\n");
    for (uint32_t mod = 0; mod < module_cnt; mod++)
    {
        if(module_list[mod].valid && module_list[mod].enabled && !module_list[mod].error)
        {
            char module_info_name[32];

            boot_log("register %s", module_list[mod].name);

            /* now check for info structure */
            snprintf(module_info_name, sizeof(module_info_name), "%s%s", STR(MODULE_INFO_PREFIX), module_list[mod].name);
            module_list[mod].info = tcc_get_symbol(state, module_info_name);
            snprintf(module_info_name, sizeof(module_info_name), "%s%s", STR(MODULE_STRINGS_PREFIX), module_list[mod].name);
            module_list[mod].strings = tcc_get_symbol(state, module_info_name);
            snprintf(module_info_name, sizeof(module_info_name), "%s%s", STR(MODULE_PROPHANDLERS_PREFIX), module_list[mod].name);
            module_list[mod].prop_handlers = tcc_get_symbol(state, module_info_name);
            snprintf(module_info_name, sizeof(module_info_name), "%s%s", STR(MODULE_CBR_PREFIX), module_list[mod].name);
            module_list[mod].cbr = tcc_get_symbol(state, module_info_name);
            snprintf(module_info_name, sizeof(module_info_name), "%s%s", STR(MODULE_CONFIG_PREFIX), module_list[mod].name);
            module_list[mod].config = tcc_get_symbol(state, module_info_name);

            /* check if the module symbol is defined. simple check for valid memory address just in case. */
            if((uint32_t)module_list[mod].info > 0x1000)
            {
                if(module_list[mod].info->api_magic == MODULE_MAGIC)
                {
                    if((module_list[mod].info->api_major == MODULE_MAJOR) && (module_list[mod].info->api_minor <= MODULE_MINOR))
                    {
                        /* this module seems to be sane */
                    }
                    else
                    {
                        module_list[mod].error = 1;
                        snprintf(module_list[mod].status, sizeof(module_list[mod].status), "OldAPI");
                        snprintf(module_list[mod].long_status, sizeof(module_list[mod].long_status), "Wrong version (v%d.%d, expected v%d.%d)\n", module_list[mod].info->api_major, module_list[mod].info->api_minor, MODULE_MAJOR, MODULE_MINOR);
                        printf("  [E] %s\n", module_list[mod].long_status);
                        
                        /* disable active stuff, since the results are unpredictable */
                        module_list[mod].cbr = 0;
                        module_list[mod].prop_handlers = 0;
                    }
                }
                else
                {
                    module_list[mod].error = 1;
                    snprintf(module_list[mod].status, sizeof(module_list[mod].status), "Magic");
                    snprintf(module_list[mod].long_status, sizeof(module_list[mod].long_status), "Invalid Magic (0x%X)\n", module_list[mod].info->api_magic);
                    printf("  [E] %s\n", module_list[mod].long_status);
                }
            }
            else
            {
                module_list[mod].error = 1;
                snprintf(module_list[mod].status, sizeof(module_list[mod].status), "noInfo");
                snprintf(module_list[mod].long_status, sizeof(module_list[mod].long_status), "No info structure found (addr 0x%X)\n", (uint32_t)module_list[mod].info);
                printf("  [E] %s\n", module_list[mod].long_status);
            }
        }
    }
    
    printf("Load configs...\n");
    for (uint32_t mod = 0; mod < module_cnt; mod++)
    {
        if(module_list[mod].enabled && module_list[mod].valid && !module_list[mod].error)
        {
            char filename[64];
            snprintf(filename, sizeof(filename), "%s%s.cfg", get_config_dir(), module_list[mod].name);
            boot_log("config %s", filename);
            module_config_load(filename, &module_list[mod]);

            /* Written before the matching trace line (like "initdone"): after a
             * freeze, LOADING.LCK = "configdone <name>" while BOOT.LOG ends at
             * "config <name>.cfg" means the load returned and the next trace
             * write stalled; without the marker the load itself stalled. */
            char cfgdone[64];
            snprintf(cfgdone, sizeof(cfgdone), "configdone %s", module_list[mod].name);
            module_lock_set(cfgdone);
        }
    }
    
    /* before we execute code, make sure a) data caches are drained and b) instruction caches are clean */
    int old = cli();
    sync_caches();
    reapply_cache_patches();
    sei(old);
    
    /* go through all modules and initialize them */
    printf("Init modules...\n");
    for (uint32_t mod = 0; mod < module_cnt; mod++)
    {
        if(module_list[mod].valid && module_list[mod].enabled && !module_list[mod].error)
        {
            printf("  [i] Init: '%s'\n", module_list[mod].name);
            boot_log("init %s", module_list[mod].name);
            char stage[64];
            snprintf(stage, sizeof(stage), "init %s", module_list[mod].name);
            module_lock_set(stage);
            if(0)
            {
                printf("  [i] info    at: 0x%08X\n", (uint32_t)module_list[mod].info);
                printf("  [i] strings at: 0x%08X\n", (uint32_t)module_list[mod].strings);
                printf("  [i] props   at: 0x%08X\n", (uint32_t)module_list[mod].prop_handlers);
                printf("  [i] cbr     at: 0x%08X\n", (uint32_t)module_list[mod].cbr);
                printf("  [i] config  at: 0x%08X\n", (uint32_t)module_list[mod].config);
                printf("-----------------------------\n");
            }
            
            /* initialize module */
            if(module_list[mod].info->init)
            {
                int err = module_list[mod].info->init();
                /* Marker written before the trace line: if the boot trace ever
                 * stalls on the card, LOADING.LCK says the init had already
                 * returned. */
                char done[64];
                snprintf(done, sizeof(done), "initdone %s", module_list[mod].name);
                module_lock_set(done);
                boot_log("init done %s err=%d", module_list[mod].name, err);
                boot_log_flush();

                if (err)
                {
                    module_list[mod].error = err;

                    snprintf(module_list[mod].status, sizeof(module_list[mod].status), "Err");
                    snprintf(module_list[mod].long_status, sizeof(module_list[mod].long_status), "Module init failed");

                    /* disable active stuff, since the results are unpredictable */
                    module_list[mod].cbr = 0;
                    module_list[mod].prop_handlers = 0;
                }
            }
            
            /* register property handlers */
            if(module_list[mod].prop_handlers && !module_list[mod].error)
            {
                module_prophandler_t **props = module_list[mod].prop_handlers;
                while(*props != NULL)
                {
                    update_properties = 1;
                    printf("  [i] prop %s\n", (*props)->name);
                    prop_add_handler((*props)->property, (*props)->handler);
                    props++;
                }
            }
            
            if(0)
            {
                printf("-----------------------------\n");
            }
            if (!module_list[mod].error)
            {
                snprintf(module_list[mod].status, sizeof(module_list[mod].status), "OK");
                snprintf(module_list[mod].long_status, sizeof(module_list[mod].long_status), "Module loaded successfully");
            }
        }
    }
    
    
    if(update_properties)
    {
        prop_update_registration();
    }

    boot_log("update core symbols");
    module_update_core_symbols(state);
    
    #ifdef CONFIG_TCC_UNLOAD
    tcc_delete(state);
    #else
    module_state = state;
    #endif
    
    boot_log("modules loaded");
    printf("Modules loaded\n");
}

static void _module_unload_all(void)
{
    /* unloading is not yet clean, we can end up with tasks running from freed memory or stuff like that */
    /* we will just call the "deinit" routine for now */
    /* for experiments on module unloading, see the module-unloading branch */
    for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
    {
        if(module_list[mod].valid && module_list[mod].enabled && !module_list[mod].error)
        {
            if(module_list[mod].info && module_list[mod].info->deinit)
            {
                module_list[mod].info->deinit();
                module_list[mod].valid = 0;
            }
        }
    }
}

void* module_load(char *filename)
{
    int ret = -1;
    TCCState *state = NULL;

    state = module_state_new();
    if (!state)
    {
        NotifyBox(2000, "Missing symbol file: " MAGIC_SYMBOLS );
        return NULL;
    }

    if (tcc_guard_add_file(state, filename, &ret) < 0)
    {
        boot_log("tcc: add aborted %s code=%d", filename, tcc_exit_code_get());
        tcc_delete(state);
        return NULL;
    }
    if(ret < 0)
    {
        tcc_delete(state);
        return NULL;
    }

    if (tcc_guard_relocate(state, TCC_RELOCATE_AUTO, &ret) < 0)
    {
        boot_log("tcc: relocate aborted %s code=%d", filename, tcc_exit_code_get());
        tcc_delete(state);
        return NULL;
    }
    if(ret < 0)
    {
        tcc_delete(state);
        return NULL;
    }

    return (void*)state;
}

unsigned int module_get_symbol(void *module, char *symbol)
{
#ifndef CONFIG_TCC_UNLOAD
    if (module == NULL) module = module_state;
#endif
    if (module == NULL) return 0;
    
    TCCState *state = (TCCState *)module;
    
    return (int) tcc_get_symbol(state, symbol);
}

int module_exec(void *module, char *symbol, int count, ...)
{
    int ret = -1;
#ifndef CONFIG_TCC_UNLOAD
    if (module == NULL) module = module_state;
#endif
    if (module == NULL) return ret;
    
    TCCState *state = (TCCState *)module;
    void *start_symbol = NULL;
    va_list args;
    va_start(args, count);

    start_symbol = tcc_get_symbol(state, symbol);

    /* check if the module symbol is defined. simple check for valid memory address just in case. */
    if((uint32_t)start_symbol > 0x1000)
    {
        /* no parameters, special case */
        if(count == 0)
        {
            uint32_t (*exec)() = start_symbol;
            ret = exec();
        }
        else
        {
            uint32_t (*exec)(uint32_t parm1, ...) = start_symbol;

            uint32_t parms[10];
            for(int parm = 0; parm < count; parm++)
            {
                parms[parm] = va_arg(args,uint32_t);
            }

            switch(count)
            {
                case 1:
                    ret = exec(parms[0]);
                    break;
                case 2:
                    ret = exec(parms[0], parms[1]);
                    break;
                case 3:
                    ret = exec(parms[0], parms[1], parms[2]);
                    break;
                case 4:
                    ret = exec(parms[0], parms[1], parms[2], parms[3]);
                    break;
                case 5:
                    ret = exec(parms[0], parms[1], parms[2], parms[3], parms[4]);
                    break;
                case 6:
                    ret = exec(parms[0], parms[1], parms[2], parms[3], parms[4], parms[5]);
                    break;
                case 7:
                    ret = exec(parms[0], parms[1], parms[2], parms[3], parms[4], parms[5], parms[6]);
                    break;
                case 8:
                    ret = exec(parms[0], parms[1], parms[2], parms[3], parms[4], parms[5], parms[6], parms[7]);
                    break;
                default:
                    /* so many parameters?! */
                    NotifyBox(2000, "Passing too many parameters to '%s'", symbol );
                    break;
            }
        }
    }
    va_end(args);
    return ret;
}


int module_unload(void *module)
{
    TCCState *state = (TCCState *)module;
    tcc_delete(state);
    return 0;
}


/* execute all callback routines of given type. maybe it will get extended to support varargs */
int FAST module_exec_cbr(unsigned int type)
{
    for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
    {
        module_cbr_t *cbr = module_list[mod].cbr;
        if(module_list[mod].valid && cbr)
        {
            while(cbr->name)
            {
                if(cbr->type == type)
                {
                    int ret = cbr->handler(cbr->ctx);
                    
                    if (ret != CBR_RET_CONTINUE)
                    {
                        return ret;
                    }
                }
                cbr++;
            }
        }
    }
    
    return CBR_RET_CONTINUE;
}

/* translate camera specific key to portable module key */
#define MODULE_TRANSLATE_KEY(in,out,dest) if(dest == MODULE_KEY_PORTABLE) { if(in != -1){ if(key == in) { return out; } }} else {if(out != -1){ if(key == out) { return in; } }}

/* these are to ensure that the checked keys are defined. we have to ensure they're defined before using. are there better ways to ensure? */
#if !defined(BGMT_WHEEL_UP)
#define BGMT_WHEEL_UP -1
#endif
#if !defined(BGMT_WHEEL_DOWN)
#define BGMT_WHEEL_DOWN -1
#endif
#if !defined(BGMT_WHEEL_LEFT)
#define BGMT_WHEEL_LEFT -1
#endif
#if !defined(BGMT_WHEEL_RIGHT)
#define BGMT_WHEEL_RIGHT -1
#endif
#if !defined(BGMT_PRESS_SET)
#define BGMT_PRESS_SET -1
#endif
#if !defined(BGMT_UNPRESS_SET)
#define BGMT_UNPRESS_SET -1
#endif
#if !defined(BGMT_MENU)
#define BGMT_MENU -1
#endif
#if !defined(BGMT_INFO)
#define BGMT_INFO -1
#endif
#if !defined(BGMT_PLAY)
#define BGMT_PLAY -1
#endif
#if !defined(BGMT_TRASH)
#define BGMT_TRASH -1
#endif
#if !defined(BGMT_PRESS_DP)
#define BGMT_PRESS_DP -1
#endif
#if !defined(BGMT_UNPRESS_DP)
#define BGMT_UNPRESS_DP -1
#endif
#if !defined(BGMT_RATE)
#define BGMT_RATE -1
#endif
#if !defined(BGMT_REC)
#define BGMT_REC -1
#endif
#if !defined(BGMT_PRESS_ZOOM_IN)
#define BGMT_PRESS_ZOOM_IN -1
#endif
#if !defined(BGMT_LV)
#define BGMT_LV -1
#endif
#if !defined(BGMT_Q)
#define BGMT_Q -1
#endif
#if !defined(BGMT_PICSTYLE)
#define BGMT_PICSTYLE -1
#endif
#if !defined(BGMT_JOY_CENTER)
#define BGMT_JOY_CENTER -1
#endif
#if !defined(BGMT_PRESS_UP)
#define BGMT_PRESS_UP -1
#endif
#if !defined(BGMT_PRESS_UP_RIGHT)
#define BGMT_PRESS_UP_RIGHT -1
#endif
#if !defined(BGMT_PRESS_UP_LEFT)
#define BGMT_PRESS_UP_LEFT -1
#endif
#if !defined(BGMT_PRESS_RIGHT)
#define BGMT_PRESS_RIGHT -1
#endif
#if !defined(BGMT_PRESS_LEFT)
#define BGMT_PRESS_LEFT -1
#endif
#if !defined(BGMT_PRESS_DOWN_RIGHT)
#define BGMT_PRESS_DOWN_RIGHT -1
#endif
#if !defined(BGMT_PRESS_DOWN_LEFT)
#define BGMT_PRESS_DOWN_LEFT -1
#endif
#if !defined(BGMT_PRESS_DOWN)
#define BGMT_PRESS_DOWN -1
#endif
#if !defined(BGMT_UNPRESS_UDLR)
#define BGMT_UNPRESS_UDLR -1
#endif
#if !defined(BGMT_PRESS_HALFSHUTTER)
#define BGMT_PRESS_HALFSHUTTER -1
#endif
#if !defined(BGMT_UNPRESS_HALFSHUTTER)
#define BGMT_UNPRESS_HALFSHUTTER -1
#endif
#if !defined(BGMT_PRESS_FULLSHUTTER)
#define BGMT_PRESS_FULLSHUTTER -1
#endif
#if !defined(BGMT_UNPRESS_FULLSHUTTER)
#define BGMT_UNPRESS_FULLSHUTTER -1
#endif
#if !defined(BGMT_PRESS_FLASH_MOVIE)
#define BGMT_PRESS_FLASH_MOVIE -1
#endif
#if !defined(BGMT_UNPRESS_FLASH_MOVIE)
#define BGMT_UNPRESS_FLASH_MOVIE -1
#endif
#if !defined(BGMT_TOUCH_1_FINGER)
#define BGMT_TOUCH_1_FINGER -1
#endif
#if !defined(BGMT_UNTOUCH_1_FINGER)
#define BGMT_UNTOUCH_1_FINGER -1
#endif
#if !defined(BGMT_TOUCH_2_FINGER)
#define BGMT_TOUCH_2_FINGER -1
#endif
#if !defined(BGMT_UNTOUCH_2_FINGER)
#define BGMT_UNTOUCH_2_FINGER -1
#endif
int module_translate_key(int key, int dest)
{
    MODULE_TRANSLATE_KEY(BGMT_WHEEL_UP             , MODULE_KEY_WHEEL_UP             , dest);
    MODULE_TRANSLATE_KEY(BGMT_WHEEL_DOWN           , MODULE_KEY_WHEEL_DOWN           , dest);
    MODULE_TRANSLATE_KEY(BGMT_WHEEL_LEFT           , MODULE_KEY_WHEEL_LEFT           , dest);
    MODULE_TRANSLATE_KEY(BGMT_WHEEL_RIGHT          , MODULE_KEY_WHEEL_RIGHT          , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_SET            , MODULE_KEY_PRESS_SET            , dest);
    MODULE_TRANSLATE_KEY(BGMT_UNPRESS_SET          , MODULE_KEY_UNPRESS_SET          , dest);
    MODULE_TRANSLATE_KEY(BGMT_MENU                 , MODULE_KEY_MENU                 , dest);
    MODULE_TRANSLATE_KEY(BGMT_INFO                 , MODULE_KEY_INFO                 , dest);
    MODULE_TRANSLATE_KEY(BGMT_PLAY                 , MODULE_KEY_PLAY                 , dest);
    MODULE_TRANSLATE_KEY(BGMT_TRASH                , MODULE_KEY_TRASH                , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_DP             , MODULE_KEY_PRESS_DP             , dest);
    MODULE_TRANSLATE_KEY(BGMT_UNPRESS_DP           , MODULE_KEY_UNPRESS_DP           , dest);
    MODULE_TRANSLATE_KEY(BGMT_RATE                 , MODULE_KEY_RATE                 , dest);
    MODULE_TRANSLATE_KEY(BGMT_REC                  , MODULE_KEY_REC                  , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_ZOOM_IN   , MODULE_KEY_PRESS_ZOOMIN         , dest);
    MODULE_TRANSLATE_KEY(BGMT_LV                   , MODULE_KEY_LV                   , dest);
    MODULE_TRANSLATE_KEY(BGMT_PICSTYLE             , MODULE_KEY_PICSTYLE             , dest);
    MODULE_TRANSLATE_KEY(BGMT_JOY_CENTER           , MODULE_KEY_JOY_CENTER           , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_UP             , MODULE_KEY_PRESS_UP             , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_UP_RIGHT       , MODULE_KEY_PRESS_UP_RIGHT       , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_UP_LEFT        , MODULE_KEY_PRESS_UP_LEFT        , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_RIGHT          , MODULE_KEY_PRESS_RIGHT          , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_LEFT           , MODULE_KEY_PRESS_LEFT           , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_DOWN_RIGHT     , MODULE_KEY_PRESS_DOWN_RIGHT     , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_DOWN_LEFT      , MODULE_KEY_PRESS_DOWN_LEFT      , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_DOWN           , MODULE_KEY_PRESS_DOWN           , dest);
    MODULE_TRANSLATE_KEY(BGMT_UNPRESS_UDLR         , MODULE_KEY_UNPRESS_UDLR         , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_HALFSHUTTER    , MODULE_KEY_PRESS_HALFSHUTTER    , dest);
    MODULE_TRANSLATE_KEY(BGMT_UNPRESS_HALFSHUTTER  , MODULE_KEY_UNPRESS_HALFSHUTTER  , dest);
    MODULE_TRANSLATE_KEY(BGMT_PRESS_FULLSHUTTER    , MODULE_KEY_PRESS_FULLSHUTTER    , dest);
    MODULE_TRANSLATE_KEY(BGMT_UNPRESS_FULLSHUTTER  , MODULE_KEY_UNPRESS_FULLSHUTTER  , dest);
    MODULE_TRANSLATE_KEY(BGMT_TOUCH_1_FINGER       , MODULE_KEY_TOUCH_1_FINGER       , dest);
    MODULE_TRANSLATE_KEY(BGMT_UNTOUCH_1_FINGER     , MODULE_KEY_UNTOUCH_1_FINGER     , dest);
    MODULE_TRANSLATE_KEY(BGMT_TOUCH_2_FINGER       , MODULE_KEY_TOUCH_2_FINGER       , dest);
    MODULE_TRANSLATE_KEY(BGMT_UNTOUCH_2_FINGER     , MODULE_KEY_UNTOUCH_2_FINGER     , dest);
    MODULE_TRANSLATE_KEY(BGMT_Q                    , MODULE_KEY_Q                    , dest);
    /* these are not simple key codes, so they will not work with MODULE_TRANSLATE_KEY */
    //~ MODULE_TRANSLATE_KEY(BGMT_PRESS_FLASH_MOVIE    , MODULE_KEY_PRESS_FLASH_MOVIE    , dest);
    //~ MODULE_TRANSLATE_KEY(BGMT_UNPRESS_FLASH_MOVIE  , MODULE_KEY_UNPRESS_FLASH_MOVIE  , dest);
    
    return 0;
}
#undef MODULE_TRANSLATE_KEY

int module_send_keypress(int module_key)
{
    int key = module_translate_key(module_key, MODULE_KEY_CANON);
    fake_simple_button(key);
    return 0;
}

int handle_module_keys(struct event * event)
{
    int count = 1;
    
    if (event->param == BGMT_WHEEL_UP || event->param == BGMT_WHEEL_DOWN || event->param == BGMT_WHEEL_LEFT ||  event->param == BGMT_WHEEL_RIGHT)
    {
        /* on newer cameras, scrollwheel events may come up grouped in a single event */
        /* since we only pass single key events to modules, we have to ungroup these events */
        /* (that is, call the handler as many times as needed) */
        count = MAX(count, event->arg);
    }
    
    while (count--)
    {
        for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
        {
            module_cbr_t *cbr = module_list[mod].cbr;
            if(module_list[mod].valid && cbr)
            {
                while(cbr->name)
                {
                    if(cbr->type == CBR_KEYPRESS)
                    {
                        /* key got handled? */
                        if(!cbr->handler(module_translate_key(event->param, MODULE_KEY_PORTABLE)))
                        {
                            return 0;
                        }
                    }
                    if(cbr->type == CBR_KEYPRESS_RAW)
                    {
                        /* key got handled? */
                        if(!cbr->handler((int)event))
                        {
                            return 0;
                        }
                    }
                    cbr++;
                }
            }
        }
    }
    
    /* noone handled */
    return 1;
}

int module_display_filter_enabled()
{
#ifdef CONFIG_DISPLAY_FILTERS
    for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
    {
        module_cbr_t *cbr = module_list[mod].cbr;
        if(module_list[mod].valid && cbr)
        {
            while(cbr->name)
            {
                if(cbr->type == CBR_DISPLAY_FILTER)
                {
                    /* arg=0: should this display filter run? */
                    cbr->ctx = cbr->handler(0);
                    if (cbr->ctx)
                        return 1;
                }
                cbr++;
            }
        }
    }
#endif
    return 0;
}

int module_display_filter_update()
{
#ifdef CONFIG_DISPLAY_FILTERS
    for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
    {
        module_cbr_t *cbr = module_list[mod].cbr;
        if(module_list[mod].valid && cbr)
        {
            while(cbr->name)
            {
                /* run the first module display filter that returned 1 in module_display_filter_enabled */ 
                if(cbr->type == CBR_DISPLAY_FILTER && cbr->ctx)
                {
                    /* arg!=0: draw the filtered image in these buffers */
                    struct display_filter_buffers buffers;
                    display_filter_get_buffers((uint32_t**)&(buffers.src_buf), (uint32_t**)&(buffers.dst_buf));
                    
                    /* do not call the CBR with invalid arguments */
                    if (buffers.src_buf && buffers.dst_buf)
                    {
                        cbr->handler((intptr_t) &buffers);
                    }
                    
                    /* do not allow other display filters to run */
                    return 1;
                }
                cbr++;
            }
        }
    }
#endif
    return 0;
}

static MENU_SELECT_FUNC(module_menu_update_select)
{
    char enable_file[MODULE_FILENAME_LENGTH];
    int mod_number = (int) priv;

    if (!module_list[mod_number].enabled)
    {
        /* About to enable: predict the relocate growth.  The size of the set
         * loaded in this boot is measured; only this module's share has to be
         * estimated (the ELF estimate is -14%..+3%, so add 15%). */
        int used = (int)(module_relocate_size ? module_relocate_size
                                              : module_estimate_enabled());
        int add  = (int)module_list[mod_number].relocate_est;
        int predicted = used + add + add / 6;
        int max = module_max_relocate_kb * 1024;

        if (max > 0 && add > 0 && predicted > max)
        {
            beep();
            snprintf(module_list[mod_number].long_status,
                     sizeof(module_list[mod_number].long_status),
                     "Would need ~%d KB, budget %d KB (PITFALLS 15.8a)",
                     predicted / 1024, module_max_relocate_kb);
            return;
        }
    }

    module_list[mod_number].enabled = !module_list[mod_number].enabled;
    snprintf(enable_file, sizeof(enable_file), "%s%s.en", get_config_dir(), module_list[mod_number].name);
    config_flag_file_setting_save(enable_file, module_list[mod_number].enabled);
}

static const char* module_get_string(int mod_number, const char* name);

static int startswith(const char* str, const char* prefix)
{
    const char* s = str;
    const char* p = prefix;
    for (; *p; s++,p++)
        if (*s != *p) return 0;
    return 1;
}

/* used if we don't have any module strings */
static module_strpair_t module_default_strings [] = {
    {0, 0}
};

static MENU_UPDATE_FUNC(module_menu_update_entry)
{
    int mod_number = (int) entry->priv;

    if(module_list[mod_number].valid)
    {
        if(module_list[mod_number].info && module_list[mod_number].info->long_name)
        {
            MENU_SET_NAME(module_list[mod_number].info->long_name);
        }
        else
        {
            MENU_SET_NAME(module_list[mod_number].name);
        }

        if (!module_list[mod_number].enabled)
        {
            MENU_SET_ICON(MNI_NEUTRAL, 0);
            MENU_SET_ENABLED(0);
            MENU_SET_VALUE("OFF, will not load");
            MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "This module will no longer be loaded at next reboot.");
        }
        else
        {
            MENU_SET_ICON(MNI_ON, 0);
            MENU_SET_ENABLED(1);
            MENU_SET_VALUE(module_list[mod_number].status);
            if (module_list[mod_number].error)
            {
                MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "%s.", module_list[mod_number].long_status);
            }
            else
            {
                MENU_SET_WARNING(MENU_WARN_INFO, "%s. Press %s for more info.", module_list[mod_number].long_status, Q_BTN_NAME);
            }
        }
    }
    else if(strlen(module_list[mod_number].filename))
    {
        MENU_SET_NAME(module_list[mod_number].filename);
        str_make_lowercase(info->name);
        if (module_list[mod_number].enabled)
        {
            MENU_SET_ICON(MNI_ON, 0);
            MENU_SET_ENABLED(0);
            MENU_SET_VALUE("ON, will load");
            MENU_SET_WARNING(MENU_WARN_ADVICE, "This module will be loaded at next reboot.");
        }
        else
        {
            MENU_SET_ICON(MNI_OFF, 0);
            MENU_SET_ENABLED(1);
            MENU_SET_VALUE(module_list[mod_number].status);
            if (module_list[mod_number].strings && module_list[mod_number].strings != module_default_strings)
            {
                MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "%s. Press %s for more info.", module_list[mod_number].long_status, Q_BTN_NAME);
            }
            else
            {
                MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "%s.", module_list[mod_number].long_status);
            }
        }
    }
    else
    {
        MENU_SET_NAME("");
        MENU_SET_ICON(MNI_NONE, 0);
        MENU_SET_ENABLED(1);
        MENU_SET_VALUE("(nonexistent)");
        MENU_SET_HELP("You should never see this");
    }

    static int last_menu_activity_time = 0;
    static void* prev_selected = 0;
    if (entry->selected && entry != prev_selected)
    {
        last_menu_activity_time = get_ms_clock_value();
        prev_selected = entry;
    }

    if (entry->selected)
    {
        if (!module_list[mod_number].valid && !module_list[mod_number].strings)
        {
            char* fn = module_list[mod_number].long_filename;
            if (fn)
            {
                msg_queue_post(module_mq, MSG_MODULE_LOAD_OFFLINE_STRINGS | (mod_number << 16));
            }
        }
    }

    /* clean up offline strings if the module menu is no longer used */
    if (!entry->selected && get_ms_clock_value() > 3000 + last_menu_activity_time)
    {
        if (
                !module_list[mod_number].valid &&
                module_list[mod_number].strings && 
                module_list[mod_number].strings != module_default_strings
            )
        {
            /* module strings loaded from elf, module not loaded, clean them up */
            msg_queue_post(module_mq, MSG_MODULE_UNLOAD_OFFLINE_STRINGS | (mod_number << 16));
        }
    }

    /* show info based on module strings metadata */
    if (module_list[mod_number].strings)
    {
        const char* summary = module_get_string(mod_number, "Summary");
        if (summary)
        {
            int has_dot = summary[strlen(summary)-1] == '.';
            MENU_SET_HELP("%s%s", summary, has_dot ? "" : ".");
        }

        if (module_list[mod_number].valid == module_list[mod_number].enabled)
        {
            const char* name = module_get_string(mod_number, "Name");
            if (name)
            {
                int fg = COLOR_GRAY(40);
                int bg = COLOR_BLACK;
                int fnt = SHADOW_FONT(FONT(FONT_MED_LARGE, fg, bg));
                bmp_printf(fnt | FONT_ALIGN_RIGHT | FONT_TEXT_WIDTH(320), 680, info->y+2, "%s", name);
            }
        }
    }
}

static MENU_SELECT_FUNC(module_menu_select_empty)
{
}


/* check which modules are loaded and hide others */
static void module_menu_update()
{
    int mod_number = 0;
    struct menu_entry * entry = module_menu;

    while (entry)
    {
        /* only update those which display module information */
        if(entry->update == module_menu_update_entry)
        {
            if(module_list[mod_number].valid)
            {
                MENU_SET_SHIDDEN(0);
            }
            else if(strlen(module_list[mod_number].filename))
            {
                MENU_SET_SHIDDEN(0);
            }
            else
            {
                MENU_SET_SHIDDEN(1);
            }
            mod_number++;
        }
        entry = entry->next;
    }
}

/* check which modules are loaded and hide others */
static void module_submenu_update(int mod_number)
{
    /* set autoload menu's priv to module id */
    module_submenu[0].priv = (void*)mod_number;
};

/* Relocate-budget summary, shown at the top of the Modules menu. */
static MENU_UPDATE_FUNC(module_budget_update)
{
    uint32_t used = module_relocate_size ? module_relocate_size
                                         : module_estimate_enabled();
    int max = module_max_relocate_kb;

    MENU_SET_NAME("Modules memory");
    MENU_SET_VALUE("%s%dKB", module_relocate_size ? "" : "~",
                   (int)((used + 512) / 1024));

    if (max > 0)
    {
        int pct = (int)((uint64_t)used * 100 / ((uint32_t)max * 1024));
        if (used > (uint32_t)max * 1024)
        {
            MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                "Over budget: %d KB used, %d KB allowed. Temp buffers may fail.",
                (int)((used + 512) / 1024), max);
        }
        else
        {
            MENU_SET_WARNING(MENU_WARN_INFO,
                "Budget %d KB, %d%% used. Enabling a module above it is refused.",
                max, pct);
        }
    }
    else
    {
        MENU_SET_WARNING(MENU_WARN_INFO,
            "No budget (module.max_kb=0): no enable-time check.");
    }

    MENU_SET_HELP("Size of the TCC relocate block: measured at boot, estimated "
                  "(~) before relocation. This is the memory that competes with "
                  "shoot_malloc temp buffers. PITFALLS 15.8a.");
}

static int module_info_type = 0;

static MENU_SELECT_FUNC(module_info_toggle)
{
    module_info_type++;
    if (module_info_type > 1)
    {
        module_info_type = 0;
        menu_close_submenu();
    }
}

static const char* module_get_string(int mod_number, const char* name)
{
    module_strpair_t *strings = module_list[mod_number].strings;

    if (strings)
    {
        for ( ; strings->name != NULL; strings++)
        {
            if (streq(strings->name, name))
            {
                return strings->value;
            }
        }
    }
    return 0;
}

static int module_is_special_string(const char* name)
{
    if (
            streq(name, "Name") ||
            streq(name, "Description") ||
            streq(name, "Build user") ||
            streq(name, "Build date") ||
            streq(name, "Last update") ||
            streq(name, "Summary") ||
            streq(name, "Forum") ||
            startswith(name, "Help page") ||
        0)
            return 1;
    return 0;
}

static int module_show_about_page(int mod_number)
{
    module_strpair_t *strings = module_list[mod_number].strings;

    if (strings)
    {
        int max_width = 0;
        int max_width_value = 0;
        int num_extra_strings = 0;
        for ( ; strings->name != NULL; strings++)
        {
            if (!module_is_special_string(strings->name))
            {
                max_width = MAX(max_width, strlen(strings->name) + strlen(strings->value) + 3);
                max_width_value = MAX(max_width_value, strlen(strings->value) + 2);
                num_extra_strings++;
            }
        }

        const char* desc = module_get_string(mod_number, "Description");
        const char* name = module_get_string(mod_number, "Name");
        const char* module_build_user = module_get_string(mod_number, "Build user");
        const char* module_build_date = module_get_string(mod_number, "Build date");
        const char* module_last_update = module_get_string(mod_number, "Last update");

        if (name && desc)
        {
            bmp_fill(COLOR_BLACK, 0, 0, 720, 480);

            int fnt_special = FONT(FONT_MED, COLOR_CYAN, COLOR_BLACK);

            bmp_printf(FONT_LARGE, 10, 10, "%s", name);
            big_bmp_printf(FONT_MED | FONT_ALIGN_JUSTIFIED | FONT_TEXT_WIDTH(690), 10, 60, "%s", desc);

            int xm = 710 - max_width_value * font_med.width;
            int xl = 710 - max_width * font_med.width;
            xm = xm - xl + 10;
            xl = 10;
            
            int lines_for_update_msg = strchr(module_last_update, '\n') ? 3 : 2;

            int yr = 480 - (num_extra_strings + lines_for_update_msg) * font_med.height;

            for (strings = module_list[mod_number].strings ; strings->name != NULL; strings++)
            {
                if (!module_is_special_string(strings->name))
                {
                    bmp_printf(fnt_special, xl, yr, "%s", strings->name);
                    bmp_printf(fnt_special, xm, yr, ": %s", strings->value);
                    yr += font_med.height;
                }
            }
            
            if (module_build_date && module_build_user)
            {
                bmp_printf(fnt_special, 10, 480-font_med.height, "Built on %s by %s.", module_build_date, module_build_user);
            }
            
            if (module_last_update)
            {
                bmp_printf(fnt_special, 10, 480-font_med.height * lines_for_update_msg, "Last update: %s", module_last_update);
            }
            
            return 1;
        }
    }

    return 0;
}

static MENU_UPDATE_FUNC(module_menu_info_update)
{
    int mod_number = (int) module_submenu[0].priv;
    
    int x = info->x;
    int y = info->y;
    int x_val = info->x_val;
    if (!x || !y)
        return;

    info->custom_drawing = CUSTOM_DRAW_THIS_MENU;

    if (module_info_type == 0 && strlen(module_list[mod_number].long_filename))
    {
        /* try to show an About page for the module */
        if (module_show_about_page(mod_number))
            return;
    }
     
    /* make sure this module is being used */
    if(module_list[mod_number].valid && !module_list[mod_number].error)
    {
        module_strpair_t *strings = module_list[mod_number].strings;
        module_cbr_t *cbr = module_list[mod_number].cbr;
        module_prophandler_t **props = module_list[mod_number].prop_handlers;

        if (strings)
        {
            y += 10;
            bmp_printf(FONT_MED, x - 32, y, "Information:");
            y += font_med.height;
            for ( ; strings->name != NULL; strings++)
            {
                if (strchr(strings->value, '\n'))
                {
                    continue; /* don't display multiline strings here */
                }
                
                int is_short_string = strlen(strings->value) * font_med.width + x_val < 710;
                
                if (module_is_special_string(strings->name) && !is_short_string)
                {
                    continue; /* don't display long strings that are already shown on the info page */
                }
                
                bmp_printf(FONT_MED, x, y, "%s", strings->name);
                if (is_short_string)
                {
                    /* short string */
                    bmp_printf(FONT_MED, x_val, y, "%s", strings->value);
                }
                else
                {
                    /* long string */
                    if ((strlen(strings->name) + strlen(strings->value)) * font_med.width > 710)
                    {
                        /* doesn't fit? print on the next line */
                        y += font_med.height;
                    }
                    
                    /* right-align if possible */
                    int new_x = MAX(x, 710 - strlen(strings->value) * font_med.width);
                    bmp_printf(FONT_MED, new_x, y, "%s", strings->value);
                }
                y += font_med.height;
            }
        }
         
        if (props && *props)
        {
            y += 10;
            bmp_printf(FONT_MED, x - 32, y, 
                #if defined(CONFIG_UNREGISTER_PROP)
                "Properties:"
                #else
                "Properties (no support):"
                #endif
            );
            y += font_med.height;
            for (; *props != NULL; props++)
            {
                bmp_printf(FONT_MED, x, y, "%s", (*props)->name);
                y += font_med.height;
            }
        }

        if (cbr)
        {
            y += 10;
            bmp_printf(FONT_MED, x - 32, y, "Callbacks:");
            y += font_med.height;

            for ( ; cbr->name != NULL; cbr++)
            {
                bmp_printf(FONT_MED, x, y, "%s", cbr->name);
                bmp_printf(FONT_MED, x_val, y, "%s", cbr->symbol);
                y += font_med.height;
            }
        }
    }
    else
    {
        bmp_printf(FONT_MED, x - 32, y, "%s", module_list[mod_number].long_filename);
        y += font_med.height;
        bmp_printf(FONT_MED, x - 32, y, "More info after you load this module.");
    }
}

static MENU_SELECT_FUNC(module_open_submenu)
{
    int mod_number = (int)priv;
    module_submenu_update(mod_number);
    menu_open_submenu();
}

static MENU_SELECT_FUNC(console_toggle)
{
    module_console_enabled = !module_console_enabled;
    if (module_console_enabled)
        console_show();
    else
        console_hide();
}

static MENU_SELECT_FUNC(clear_load_lock)
{
    FIO_RemoveFile(module_lockfile);
    boot_log("lock cleared by user");
    NotifyBox(2000, "Module load lock cleared");
}

static struct menu_entry module_submenu[] = {
        {
            .name = "Module info",
            .update = module_menu_info_update,
            .select = module_info_toggle,
            .icon_type = IT_ACTION,
        },
        MENU_EOL
};

#define MODULE_ENTRY(i) \
        { \
            .name = "Module", \
            .priv = (void*)i, \
            .select = module_menu_update_select, \
            .select_Q = module_open_submenu, \
            .update = module_menu_update_entry, \
            .submenu_width = 700, \
            .submenu_height = 400, \
            .children = module_submenu, \
        },

static struct menu_entry module_menu[] = {
    {
        .name = "Modules memory",
        .update = module_budget_update,
        .icon_type = IT_ALWAYS_ON,
        .help = "TCC relocate block size, measured with the current module set.",
    },
    MODULE_ENTRY(0)
    MODULE_ENTRY(1)
    MODULE_ENTRY(2)
    MODULE_ENTRY(3)
    MODULE_ENTRY(4)
    MODULE_ENTRY(5)
    MODULE_ENTRY(6)
    MODULE_ENTRY(7)
    MODULE_ENTRY(8)
    MODULE_ENTRY(9)
    MODULE_ENTRY(10)
    MODULE_ENTRY(11)
    MODULE_ENTRY(12)
    MODULE_ENTRY(13)
    MODULE_ENTRY(14)
    MODULE_ENTRY(15)
    MODULE_ENTRY(16)
    MODULE_ENTRY(17)
    MODULE_ENTRY(18)
    MODULE_ENTRY(19)
    MODULE_ENTRY(20)
    MODULE_ENTRY(21)
    MODULE_ENTRY(22)
    MODULE_ENTRY(23)
    MODULE_ENTRY(24)
    MODULE_ENTRY(25)
    MODULE_ENTRY(26)
    MODULE_ENTRY(27)
    MODULE_ENTRY(28)
    MODULE_ENTRY(29)
    MODULE_ENTRY(30)
    MODULE_ENTRY(31)
};

static struct menu_entry module_debug_menu[] = {
    {
        .name = "Modules debug",
        .select = menu_open_submenu,
        .submenu_width = 710,
        .help = "Diagnostic options for modules.",
        .children =  (struct menu_entry[]) {
            {
                 .name = "Disable all modules",
                 .priv = &module_autoload_disabled,
                 .max = 1,
                 .help = "For troubleshooting.",
            },
            {
                .name = "Load modules after crash",
                .priv = &module_ignore_crashes,
                .max = 1,
                .help = "Load modules even after camera crashed and you took battery out.",
            },
            {
                .name = "Clear load lock",
                .select = clear_load_lock,
                .help = "Clear ML/MODULES/LOADING.LCK without rebooting.",
            },
            {
                .name = "Show console",
                .priv = &module_console_enabled,
                .select = console_toggle,
                .max = 1,
                .help = "Keep console shown after modules were loaded",
            },
            MENU_EOL,
        },
    },
};

struct config_var * module_get_config_var(const char * name)
{
    for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
    {
        module_config_t * config = module_list[mod].config;
        if(module_list[mod].valid && config)
        {
            for (module_config_t * mconfig = config; mconfig && mconfig->name; mconfig++)
            {
                if (streq(mconfig->ref->name, name))
                    return (struct config_var *) mconfig->ref;
            }
        }
    }
    return 0;
}

struct config_var* module_config_var_lookup(int* ptr)
{
    for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
    {
        module_config_t * config = module_list[mod].config;
        if(module_list[mod].valid && config)
        {
            for (module_config_t * mconfig = config; mconfig && mconfig->name; mconfig++)
            {
                if (mconfig->ref->value == ptr)
                    return (struct config_var *) mconfig->ref;
            }
        }
    }
    return 0;
}

static void module_init()
{
    module_mq = (struct msg_queue *) msg_queue_create("module_mq", 10);
    menu_add("Modules", module_menu, COUNT(module_menu));
    menu_add("Debug", module_debug_menu, COUNT(module_debug_menu));
    module_menu_update();
}

static void module_load_offline_strings(int mod_number)
{
    if (!module_list[mod_number].strings)
    {
        /* default value, if it won't work */
        module_list[mod_number].strings = module_default_strings;
        
        char* fn = module_list[mod_number].long_filename;
        
        /* we should free this one after we are done with it */
        extern void* tcc_load_offline_section(char* filename, char* section_name);
        module_strpair_t * strings = tcc_load_offline_section(fn, ".module_strings");
 
        if (strings)
        {
            int looks_ok = 1;
            
            /* relocate strings from the unprocessed elf section */
            /* question: is the string structure always at the very beginning of the section? */
            for (module_strpair_t * str = strings; str->name != NULL; str++)
            {
                if ((intptr_t)str->name < 10000) /* does it look like a non-relocated pointer? */
                {
                    str->name = (void*) str->name + (intptr_t) strings;
                    str->value = (void*) str->value + (intptr_t) strings;
                }
                else
                {
                    looks_ok = 0;
                    break;
                }
            }
            
            if (looks_ok)
            {
                /* use as module strings */
                module_list[mod_number].strings = strings;
            }
        }
    }
}

static void module_unload_offline_strings(int mod_number)
{
    if (module_list[mod_number].strings)
    {
        free(module_list[mod_number].strings);
        module_list[mod_number].strings = 0;
    }
}

static void module_load_task(void* unused) 
{
    char *lockstr = "If you can read this, ML crashed last time. To save from faulty modules, autoload gets disabled.";

    boot_log_init();
    boot_log("module task: autoload_disabled=%d ignore_crashes=%d",
             module_autoload_disabled, module_ignore_crashes);

    if(!module_autoload_disabled)
    {
        uint32_t size;
        if(!module_ignore_crashes && FIO_GetFileSize( module_lockfile, &size ) == 0 )
        {
            /* uh, it seems the camera didnt shut down cleanly, skip module loading this time */
            char last[64];
            module_lock_read(last, sizeof(last));
            boot_log("lock present: '%s'", last);
            msleep(1000);
            NotifyBox(10000, "Camera was not shut down cleanly.\r\n"
                             "Skipping module loading.\r\nLast step: %s",
                      last[0] ? last : "unknown");
        }
        else
        {
            FILE *handle = FIO_CreateFile(module_lockfile);
            if (handle)
            {
                FIO_WriteFile(handle, lockstr, strlen(lockstr));
                FIO_CloseFile(handle);
            }
            module_lock_set("load start");
            boot_log("lock created");
            
            /* now load modules */
#ifdef CONFIG_MODULE_LOAD_STATUS
            statusbar_message("Loading modules, wait...", 0);
#endif
            _module_load_all(0);
            module_lock_set("loaded");
            module_menu_update();
#ifdef CONFIG_MODULE_LOAD_STATUS
            statusbar_message("Modules loaded", 5000);
#endif
        }
    }
    else
    {
        /* only list modules */
        boot_log("autoload disabled: list only");
        _module_load_all(1);
        module_menu_update();
    }

    /* main loop, also wait until clean shutdown */
    TASK_LOOP
    {
        boot_log_flush();
        int msg;
        int err = msg_queue_receive(module_mq, (struct event**)&msg, 200);
        if (err) continue;
        
        switch(msg & 0xFFFF)
        {
            case MSG_MODULE_LOAD_OFFLINE_STRINGS:
            {
                int mod_number = msg >> 16;
                module_load_offline_strings(mod_number);
                break;
            }
            
            case MSG_MODULE_UNLOAD_OFFLINE_STRINGS:
            {
                int mod_number = msg >> 16;
                module_unload_offline_strings(mod_number);
                break;
            }
            
            default:
                printf("invalid msg: %d\n", msg);
        }
    }
}

void module_save_configs()
{
    /* save configuration */
    ML_TRACE(2, "[ML] module_save_configs");
    for(int mod = 0; mod < MODULE_COUNT_MAX; mod++)
    {
        if(module_list[mod].valid && module_list[mod].enabled && !module_list[mod].error && module_list[mod].config)
        {
            /* save config */
            char filename[64];
            snprintf(filename, sizeof(filename), "%s%s.cfg", get_config_dir(), module_list[mod].name);

            uint32_t ret = module_config_save(filename, &module_list[mod]);
            if(ret)
            {
                /* keep this out of console.log: printf() would force another
                 * FAT update in the middle of the config save. */
                ML_TRACE(1, "[ML] config_save %s error %d", filename, ret);
            }
        }
    }
}

/* clean shutdown, unlink lockfile */
int module_shutdown()
{
    boot_log("module shutdown");
    _module_unload_all();
    
    if(!module_autoload_disabled)
    {
        /* remove lockfile */
        FIO_RemoveFile(module_lockfile);
    }
    return 0;
}

TASK_CREATE("module_task", module_load_task, 0, 0x1e, 0x4000 );

INIT_FUNC(__FILE__, module_init);

