/** \file
 * Entry points into the firmware image.
 *
 * These are the functions that we can call from our tasks
 * in the Canon 1.1.0 firmware for the 450D.
 *
 */
/*
 * Copyright (C) 2010 Magic Lantern Team
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the
 * Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301, USA.
 */

#include <stub.h>

.text

/** Startup **/
NSTUB(ROMBASEADDR, firmware_entry)                           /* ok   */
// NSTUB(???, cstart)                                     /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// 450D: real entry not identified; placeholder, never call. The card-boot build uses ml_init_task.
NSTUB(0xdeadbeef, init_task)
NSTUB(0x4154, additional_version)                            /* present on 7D.203, 500D.111, 60D.111, 5D3.113, 50D.109, 5D2.212, 600D.102, 550D.109, 1100D.105, 700D.113 */
// NSTUB(???, bzero32)                                    /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, create_init_task)                           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** File I/O **/   
NSTUB(0xFFCCD4B4, FIO_CloseFile)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD90C, FIO_FindClose)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCCE34, FIO_FindNextEx)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???0xFFD16A80, _FIO_ReadFile)                               /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD28C, FIO_ReadFile)   
// FIO_SeekSkipFile is implemented in dummy.c as a 32-bit wrapper around FIO_SeekFile.
// NSTUB(???0xFFD16B38, FIO_SeekSkipFile)                           /* present on 5D3.113, EOSM.202 */
// NSTUB(???0xFFD16BF0, __FIO_WriteFile)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD3FC, FIO_WriteFile)   
NSTUB(0xFFCCD6DC, _FIO_CreateDirectory)                        /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD104, _FIO_CreateFile)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCCCD0, _FIO_FindFirstEx)                            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD568, _FIO_GetFileSize)                            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD038, _FIO_OpenFile)                               /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD1C8, _FIO_RemoveFile)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// Not stubbed on 450D: FIO_RenameFile is emulated as copy + delete in src/fio-ml.c.
// NSTUB(???, _FIO_RenameFile)                             /* present on 60D.111, 6D.113, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCCD344, FIO_SeekFile)                               /* 32-bit seek primitive; FIO_SeekSkipFile wraps it */

/* FC catalog: rescan one file after an external change (450D only).
 * Wrapper at 0xFFBB5738 takes the packed file handle in r0, locks the
 * catalog, calls _FC_ReScanFile (0xFFBBDC9C), unlocks. */
NSTUB(0xFFBB5738, FC_ReScanFile)

/* FC catalog: direct file removal by packed handle (450D only).
 * FC_RemoveFile wraps _FC_RemoveFile (0xFFBBC80C); it does not free the
 * file's clusters.  FC_RemoveFileWithFreeCluster wraps
 * _FC_RemoveFileWithFreeCluster (0xFFBBCF0C) and is the variant used by
 * Canon's own erase path. */
NSTUB(0xFFBB50A0, FC_RemoveFile)
NSTUB(0xFFBB5898, FC_RemoveFileWithFreeCluster)

/* RSC file/thumbnail cache: drop the cached item for one packed FC handle
 * (450D only).  Canon's erase path calls this after the FC remove.  Returns
 * 0 on success, 1 when the handle has no cache item. */
NSTUB(0xFF858B6C, RemoveFileCacheItem)
   
/** GUI **/   
NSTUB(0xFF862020, GUI_ChangeMode)                             /* present on 7D.203, 500D.111, 6D.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 700D.113 */
NSTUB(0xFF861F8C, GUI_Control)                                /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???couldbe0xFF89A82C???, GUI_SetLvMode)              /* present on 500D.111, 50D.109, 5D2.212 */
// NSTUB(???, GUI_SetMovieSize_a)                         /* present on 50D.109 */
// NSTUB(???, GUI_SetMovieSize_b)                         /* present on 50D.109 */
// NSTUB(???, Gui_SetSoundRecord)                         /* present on 6D.113, 5D2.212 */
NSTUB(0xFF883E88, SetGUIRequestMode)                          /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF861538, gui_init_end)                               /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
// Canon's object starts at 0x17530. ML's struct gui_main_struct expects
// msg_queue at offset 0x30, so the exported symbol is deliberately 0x30 lower.
// platform/450D.110/gui.c bypasses this and uses 0x17530/0x17534 directly.
// Do not use this symbol as a raw Canon pointer.
NSTUB(0x17530-0x30, gui_main_struct)                            /* ML ABI shim; Canon base 0x17530 */
NSTUB(0xFF861A28, gui_main_task)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF862734, gui_massive_event_loop)                     /* present on 7D.203, 500D.111, 5D3.113, 50D.109, 5D2.212, 600D.102, 550D.109, 700D.113 */
NSTUB(0x4AF8, gui_task_list)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** ASIF - NO AUDIO **/   
// NSTUB(???, PowerAudioOutput)                           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, PowerMicAmp)                                /* present on 650D.104, EOSM.202, 700D.113 */
// NSTUB(???, SetASIFMode)                                /* present on 700D.113 */
// NSTUB(???, SetAudioVolumeIn)                           /* present on 6D.113 */
// NSTUB(???, SetAudioVolumeOut)                          /* present on 7D.203, 500D.111, 60D.111, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, SetNextASIFADCBuffer)                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 5D2.212, 600D.102, 650D.104, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, SetNextASIFDACBuffer)                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, SetSamplingRate)                            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, SoundDevActiveIn)                           /* present on 7D.203, 6D.113, 650D.104, EOSM.202, 700D.113 */
// NSTUB(???, SoundDevShutDownIn)                         /* present on 7D.203, 6D.113, 650D.104, EOSM.202, 700D.113 */
// NSTUB(???, StartASIFDMAADC)                            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, StartASIFDMADAC)                            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, StopASIFDMAADC)                             /* present on 7D.203, 6D.113, EOSM.202 */
// NSTUB(???, StopASIFDMADAC)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Audio - NO AUDIO **/   
// NSTUB(???, _audio_ic_read)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, _audio_ic_write)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, _audio_ic_write_bulk)                        /* present on 6D.116 */
// NSTUB(???, audio_thresholds)                           /* present on 7D.203, 60D.111, 6D.113, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, sounddev)                                   /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, sounddev_active_in)                         /* present on 7D.203, 500D.111, 60D.111, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, 700D.113 */
// NSTUB(???, sounddev_task)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Bitmap **/   
NSTUB(0x30A98, LCD_Palette)                                /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0x30A90, bmp_vram_info)                              /* 450D: single VRAM pointer, NOT ML's bmp_vram_info[]; core uses MEM(0x30970) */
   
/** CFN **/   
NSTUB(0xFF91E3BC, GetCFnData)                                 /* present on 7D.203, 500D.111, 60D.111, 6D.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF91E43C, SetCFnData)                                 /* present on 7D.203, 500D.111, 60D.111, 6D.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Camera interface? **/   
NSTUB(0xC0220000, camera_engine)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** DMA **/   
// NSTUB(???, dma_memcpy)                                 /* present on 7D.203, 6D.113, 50D.109, 600D.102, 650D.104, 1100D.105, EOSM.202, 700D.113 */
   
/** Debug messages **/   
NSTUB(0xFFD07654, DryosDebugMsg)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, dm_names)                                   /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???0xFFD4CB6C, _dm_set_store_level)                        /* Canon 40D argument are different, present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Dialog API **/   
NSTUB(0xFF95EF4C, dialog_redraw)                              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF8F0758, dialog_set_property_str)                    /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Dialog handlers **/   
// NSTUB(0xdeadbeef, ErrCardForLVApp_handler)                    /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF8D64DC, ErrForCamera_handler)                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, HideUnaviFeedBack_maybe)                    /* present on 60D.111, 6D.113, 5D3.113, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF8C2350, LiveViewApp_handler)                        /* 450D: handler passed to CreateDialogBox at 0xFF8C1E08 (literal at 0xFF8C1EA0) */
// NSTUB(???, LiveViewApp_handler_BL_JudgeBottomInfoDispTimerState)   /* present on 60D.111, 6D.113, 600D.102, 650D.104, 550D.109, 1100D.105, 700D.113 */
// NSTUB(???0xFF8E2AC4, LiveViewApp_handler_end)                    /* present on 60D.111, 600D.102, 650D.104, 550D.109, 1100D.105, 700D.113 */
// NSTUB(???, LiveViewLevelApp_handler)                   /* present on 5D3.113 */
// NSTUB(???, LiveViewShutterApp_handler)                 /* present on 6D.113, 650D.104, EOSM.202, 700D.113 */
// NSTUB(???, LiveViewWbApp_handler)                      /* present on 7D.203, 5D3.113, 5D2.212 */
// NSTUB(???, LiveViewWifiApp_handler)                    /* present on 6D.113 */
// NSTUB(???, PlayMain_handler)                           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, PlayMovieGuideApp_handler)                  /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF8BBA54, ShootOlcApp_handler)                        /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFF8A8C78, StartPlayProtectGuideApp)                   /* present on 7D.203, 5D2.212 */
NSTUB(0xFF8A9144, StopPlayProtectGuideApp)                    /* present on 7D.203, 5D2.212 */
   
/** Display **/   
// NSTUB(???, MirrorDisplay)                              /* present on 60D.111, 600D.102, 650D.104, 550D.109, 1100D.105, 700D.113 */
// NSTUB(???, NormalDisplay)                              /* present on 60D.111, 600D.102, 650D.104, 550D.109, 1100D.105, 700D.113 */
// NSTUB(???, ReverseDisplay)                             /* present on 60D.111, 600D.102, 650D.104, 550D.109, 1100D.105, 700D.113 */
   
/** EDMAC **/   
NSTUB(0xFFCADCDC, ConnectReadEDmac)                           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCADCC0, ConnectWriteEDmac)                          /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCADDD8, RegisterEDmacAbortCBR)                      /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCADDA0, RegisterEDmacCompleteCBR)                   /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCADE58, RegisterEDmacPopCBR)                        /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCADCA0, SetEDmac)                                   /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCAD2F4, StartEDmac)   
NSTUB(0xFFCADD00, AbortEDmac)                                 /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCADDC0, PopEDmac)   
NSTUB(0xFFCADE20, UnregisterEDmacAbortCBR)                    /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCADDC0, UnregisterEDmacCompleteCBR)                 /* same as PopEDmac; matches the 40D alias */
NSTUB(0xFFCADE78, UnregisterEDmacPopCBR)                      /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Electronic Level **/   
// NSTUB(???, GUI_SetRollingPitchingLevelStatus)          /* present on 7D.203, 60D.111, 6D.113, 5D3.113, 600D.102, 650D.104, 550D.109, 700D.113 */
   
/** Engio **/   
// NSTUB(???0xFFCF859C, EngDrvIn)                                    /* EngDrvIn - remove later */ 
// NSTUB(???0xFFCF8594, __EngDrvOut)                                 /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???0xFFCF8600, _engio_write)                                /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???0xffcf85dc, EngDrvOuts)   
// NSTUB(???0xFFCF85B8, EngDrvOuts_Jpeg_funcs)   
   
   
/** Eventprocs (???callbyname, )    **/
NSTUB(0xFFCF9788, call)                                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/* -- current positions of verification -- */   
   
/** Events **/   
NSTUB(0xFFD0A7A0, TryPostEvent)                               /* present on 6D.113, 650D.104, EOSM.202, 700D.113 */
NSTUB(0xFFD0A800, TryPostEvent_end)                           /* end-address marker for hooking; not a callable entry */
NSTUB(0xFFD1180C, TryPostStageEvent)                          /* present on 6D.113, 650D.104, EOSM.202, 700D.113 */
NSTUB(0xFFD1197C, TryPostStageEvent_end)                      /* end-address marker for hooking; not a callable entry */
   
/** ExMem **/   
NSTUB(0xFFD037FC, AddMemoryChunk)                             /* NEW! present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD17E6C, AllocateContinuousMemoryResource)           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD17E18, AllocateMemoryResource)                     /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD030D8, CreateMemoryChunk)                          /* NEW! present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD03258, CreateMemorySuite)                          /* NEW! present on 6D.113, 5D3.113, 650D.104, EOSM.202, 700D.113 */
NSTUB(0xFFD03304, DeleteMemorySuite)                          /* NEW! present on 6D.113, 5D3.113, 650D.104, EOSM.202, 700D.113 */
NSTUB(0xFFD17EC0, FreeMemoryResource)                         /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD03548, GetFirstChunkFromSuite)                     /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD031B4, GetMemoryAddressOfMemoryChunk)              /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD03600, GetNextMemoryChunk)                         /* NEW! present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, SRM_AllocateMemoryResourceFor1stJob)        /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, SRM_FreeMemoryResourceFor1stJob)            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** GUI for old cameras **/   
NSTUB(0xFF8646A4, gui_change_lcd_state_post)                  /* present on 7D.203, 500D.111, 50D.109, 5D2.212 */
NSTUB(0xFF863B18, gui_change_mode)                            /* present on 7D.203, 500D.111, 50D.109, 5D2.212, 600D.102, 550D.109, 1100D.105 */
NSTUB(0xFF8645E4, gui_change_shoot_type_post)                 /* present on 7D.203, 500D.111, 50D.109, 5D2.212 */
NSTUB(0xFF8B3268, gui_init_event)                             /* present on 7D.203, 500D.111, 50D.109, 5D2.212 */
NSTUB(0xFF863EE4, gui_local_post)                             /* present on 7D.203, 500D.111, 50D.109, 5D2.212, 600D.102, 550D.109, 1100D.105 */
NSTUB(0xFF864380, gui_other_post)                             /* present on 7D.203, 500D.111, 50D.109, 5D2.212, 600D.102, 550D.109, 1100D.105 */
NSTUB(0xFF864514, gui_post_10000062)   
NSTUB(0xFFCFD6F4, gui_timer_something)                        /* present on 7D.203, 500D.111, 50D.109, 5D2.212 */
// NSTUB(???, gui_timer_struct)   
   
/** GUI timers **/   
NSTUB(0xFF89D698, CancelDateTimer)                            /* 450D: [GUI] StopDateTimer, cancels 0x4294 (DateUpdate); 0xFF89D938 stops QuickReview */
NSTUB(0xFFD06BC8, CancelTimer)                                /* NEW! present on 650D.104 */
NSTUB(0xFFD0705C, SetHPTimerAfterNow)                         /* NEW! not 100% sure must test, present on 7D.203, 5D3.113, 600D.102, 650D.104, EOSM.202 */
NSTUB(0xFFD07238, SetHPTimerNextTick)                         /* NEW! not 100% sure must test, present on 7D.203, 5D3.113, 600D.102, EOSM.202 */
NSTUB(0xFFD06FCC, SetTimerAfter)                              /* NEW! present on 650D.104 */
// NSTUB(???0xFFD4DB10, SetTimerNextTick)   
   
/** H264 Encoder - NO ENCODER **/   
// NSTUB(???, mvrFixQScale)                               /* present on 7D.203, 500D.111, 60D.111, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, mvrSetDefQScale)                            /* present on 7D.203, 500D.111, 60D.111, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, mvrSetFullHDOptSize)                        /* present on 500D.111, 50D.109, 600D.102, 550D.109, 1100D.105 */
// NSTUB(???, mvrSetGopOptSizeFULLHD)                     /* present on 600D.102, 550D.109, 1100D.105 */
// NSTUB(???, mvr_config)                                 /* present on 7D.203, 500D.111, 60D.111, 6D.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Interrupts **/   
// NSTUB(???, pre_isr_hook)   
// NSTUB(???, isr_table_handler)   
// NSTUB(???, isr_table_param)   
// NSTUB(???, post_isr_hook)                              /* present on 7D.203, 6D.113, 5D3.113, EOSM.202 */
// NSTUB(???0xFFD4DB10, is_isr_context)                             /* called in all task_ functions as one of the first functions */
NSTUB(0xFFCFDC18, register_interrupt)   
NSTUB(0xFFD0ADA4, sei_restore)   
NSTUB(0xFFD2073C, cli_save)   
   
/** LCD Sensor **/   
// NSTUB(???, DispSensorStart)                            /* present on 500D.111, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 700D.113 */
// NSTUB(???, LightMeasure_n_Callback_r0)                 /* present on 7D.203, 5D2.212 */
   
/** Making the card bootable **/   
NSTUB(0x314F8, cf_device)                                     /* present on 7D.203, 500D.111, 60D.111, 50D.109, 5D2.212, 550D.109, 1100D.105 */
// NSTUB(???, cf_device_ptr)                              /* present on 5D3.113 */
// NSTUB(???, fsuDecodePartitionTable)                    /* present on 7D.203, 500D.111, 60D.111, 6D.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, sd_device)                                  /* present on 500D.111, 60D.111, 6D.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Memory allocation **/   
// NSTUB(???0xFFD56D2C, _free_dma_memory)                            /* ok,  present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD120B4, _free_dma_memory)   
NSTUB(0xFFD120B4, free_dma_memory)   
NSTUB(0xFFD16E84, GetMemoryInformation)                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD16E68, GetSizeOfMaxRegion)                         /* NEW! present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// 450D: free/malloc are aliases for Canon's VxWorks allocator, not the C
// library heap. Same workaround as the 40D port; do not assume libc semantics.
NSTUB(0xFFD16D74, _AllocateMemory)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD16D74, AllocateMemory)   
NSTUB(0xFFD16DB4, _FreeMemory)                                 /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD16DB4, FreeMemory)   
NSTUB(0xFFD12088, _alloc_dma_memory)                           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD12088, alloc_dma_memory)   
NSTUB(0xFFD16DB4, _free)                                       /* ok,  present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD16DB4, free)   
NSTUB(0xFFD16D74, _malloc)                                     /* ok,  present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD16D74, malloc)   
   
/** Message queues **/   
NSTUB(0xFFCFE888, msg_queue_count)                            /* NEW! present on 7D.203, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD06204, msg_queue_create)                           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCFE720, msg_queue_post)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCFE03C, msg_queue_receive)                         /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** PTP **/   
NSTUB(0xFFB1E530, ptpPropSetUILock)                           /* NEW! present on 650D.104, 700D.113 */
NSTUB(0xFFB4AB18, ptp_register_handler)                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFB42198, ptp_register_handlers_0x9800)      
   
/** Properties **/   
// NSTUB(???, PROPAD_GetPropertyData)                     /* present on 7D.203, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 550D.109 */
NSTUB(0xFFC35324, _prop_cleanup)                               /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???0xFFC88000, __prop_request_change)                      /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFC353AC, _prop_request_change)   
NSTUB(0xFFC35144, prop_deliver)                               /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFC35200, prop_register_slave)                        /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, prop_unregister_slave)                      /* present on 7D.203 */
NSTUB(0xFFC35458, prop_get_value)   
   
/** RPC (???for7D, )    **/
// NSTUB(???, RegisterRPCHandler)   
// NSTUB(???, RequestRPC)   
// NSTUB(???, BulkInIPCTransfer)                          /* present on 7D.203 */
// NSTUB(???, BulkOutIPCTransfer)                         /* present on 7D.203 */
// NSTUB(???, QuickOutIPCTransfer)                        /* present on 7D.203 */
   
/** Recursive locks **/   
NSTUB(0xFFCFEBD4, AcquireRecursiveLock)                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFD065B8, CreateRecursiveLock)                        /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCFECFC, ReleaseRecursiveLock)                       /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** ResLock **/   
NSTUB(0xFFCC1338, CreateResLockEntry)                        /* present on 7D.203, 60D.111, 6D.113, 5D3.113, 50D.109, 650D.104, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???0xFFD0B518, FreeResLockEntry)                          /* present on 7D.203, 60D.111, 6D.113, 5D3.113, 50D.109, 650D.104, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCC156C, LockEngineResources)                       /* present on 7D.203, 60D.111, 6D.113, 5D3.113, 50D.109, 650D.104, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCC167C, UnLockEngineResources)                     /* present on 7D.203, 60D.111, 6D.113, 5D3.113, 50D.109, 650D.104, 1100D.105, EOSM.202, 700D.113 */
   
/** Semaphores **/   
NSTUB(0xFFCFEE00, create_named_semaphore)                     /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0xFFCFF390, give_semaphore)                             /* give ? bad name - should be release */
NSTUB(0xFFCFF1F4, take_semaphore)                             /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Task info **/   
NSTUB(0xFFD28528, get_current_task)                           /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, get_obj_attr)                               /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
NSTUB(0x355C0, current_task)   
// NSTUB(???, is_taskid_valid)                            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, task_max)                                   /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
NSTUB(0xFFCFF768, msleep)   
   
/** Tasks **/   
NSTUB(0xFFCFFAB4, task_create)   
// NSTUB(???, current_task_ctx)                           /* present on 7D.203 */
// NSTUB(???, next_task_ctx)                              /* present on 7D.203 */
// NSTUB(???, task_dispatch_hook)                         /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, task_trampoline)                            /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
/** Misc **/   
// NSTUB(???, EnableImagePhysicalScreenParameter)         /* present on 7D.203, 50D.109, 5D2.212 */
NSTUB(0xFFCF3C34, LoadCalendarFromRTC)                        /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
// NSTUB(???, PtpDps_remote_release_SW1_SW2_worker)       /* present on 7D.203, 5D2.212 */
// NSTUB(???, lv_path_struct)                             /* present on 60D.111, 600D.102, 550D.109, 1100D.105 */
NSTUB(0xFFD08758, vsnprintf)                                  /* present on 7D.203, 500D.111, 60D.111, 6D.113, 5D3.113, 50D.109, 5D2.212, 600D.102, 650D.104, 550D.109, 1100D.105, EOSM.202, 700D.113 */
   
// This is for bulb    
// NSTUB(???0xFFB674D4, RemoteRelease)                        	    /* sarch for "%s RemoteRelease Timeout [%x]" */
   
// this is for halfshutter   
// NSTUB(???0xFF85C1EC, GUI_Unknown)   
   
// Wrong address but needed inorder to compile ..    
NSTUB(0xFF8A6A04, PlayMain_handler)   
   
   
   
/* more functions */   
// NSTUB(???0xFFCF85B8, aligned_uint32_memcpy)   
// NSTUB(???0x0001C804, lvGetResourcesStructPtr)   
// NSTUB(???0xFFB3023C, lvGetResources)   
// NSTUB(???0x00007628, __vram)    
// NSTUB(???0xFFCF8184, edmac_dst)      /* return dst address from channel x */
   
/** more FIO functions **/   
// NSTUB(???0xFFD15B5C, FIO_SetFileAttributes)   
// NSTUB(???0xFFD16D8C, FIO_GetFileAttributes)   
// NSTUB(???0xFFD16DBC, FIO_GetFileTime)   
// NSTUB(???0xFFD16DEC, FIO_setFileTime)   
// NSTUB(???0xFFD17244, FIO_GetDeviceName)   
// NSTUB(???0xFFD15D74, FIO_GetFileInfo)   
// NSTUB(???0xFFD17458, FIO_GetCardInfo)   
// NSTUB(???0xFFD1737C, FIO_Format)   
// NSTUB(???0xFFD171C0, FIO_Init)   
   
/** string functions  **/   
// NSTUB(???0xFFD7D1BC, x_strchr)   
// NSTUB(???0xFFD7D238, x_strncpy)   
// NSTUB(???0xFFD7D339, x_strlen)   
// NSTUB(???0xFFD7D298, x_strncmp)   
// NSTUB(???0xFFD7D66C, x_strcmp)   
// NSTUB(???0xFFD7D4E4, x_strcpy)   
// NSTUB(???0xFFD7D2E4, x_strnat)    
// NSTUB(???0xFFD7D154, x_strpbrk_maybe)    
   
/** Palette Stuff **/   
NSTUB(0xFF8F08C4, ChangeColorPalette)   
// NSTUB(???0xFF867B40, PushColorPalette)   
// NSTUB(???0xFF867BBC, PopColorPalette)   
// NSTUB(???0xFF867C00, ClearColorPalette)   
NSTUB(0x30AD8, RGB_Palette)   
NSTUB(0x309C8, PB_Palette)   
   
/** CF stuff **/   
// NSTUB(???0xFFD1D0AC, CF_DecideTiming)   
// NSTUB(???0xFFD3C9DC, CF_GetBaseAddress)   
// NSTUB(???0xFFD1CF04, CF_GetFirstTuple)   
// NSTUB(???0xFFD1CCD8, CF_GetTupleData)   
// NSTUB(???0xFFD1B7E0, CF_ReleaseConfiguration)   
// NSTUB(???0xFFD19450, CF_RequestConfiguration)   
// NSTUB(???0xFFD1B898, CF_ResumeConfiguration)   
// NSTUB(???0xFFD1CAA8, CF_SearchTuple)   
// NSTUB(???0xFFD18F60, CF_SetTiming)   
// NSTUB(???0xFFD19200, CF_ResetCard)   
// NSTUB(???0xFFD1922C, CF_SoftReset)   
// NSTUB(???0xFFD3C3FC, CF_TimingGenerator)    // no clues to udma here only pio modes
   
/** Gui stuff */   
NSTUB(0xFF8DA640, GuiEdLedOn)   
NSTUB(0xFF8DA670, GuiEdLedOff)   
NSTUB(0xFF8DA6A0, GuiEdLedBlink)   
NSTUB(0xFF95BC58, gui_task_create)   
NSTUB(0xFF95BDA8, gui_task_destroy)   
NSTUB(0xFF892FBC, GUI_GetFirmVersion)   
// NSTUB(???0xFF860278, GUI_SetMultiPos)   
// NSTUB(???0xFF8602E0, GUI_SetMultiPos)   
// NSTUB(???0xFF89A8EC, GUI_SetLvTimer)   
   
/** True/False/Nop function **/   
// NSTUB(???0xFFD3C9CC, ReturnFalse)   
// NSTUB(???0xFFD3C9D4, ReturnTrue)   
// NSTUB(???0xFFD3C664, ReturnVoid)   
   
/** More Tasks functions  **/   
NSTUB(0xFFCFFCC0, DeleteTask)   
NSTUB(0xFFD0068C, QueryTaskByName)   
NSTUB(0xFFD282EC, get_task_info)   
NSTUB(0xFFD29C10, get_active_task_list)   
   
/* canon debug functions - usefull */   
// NSTUB(???0xFFB26F64, dump_cmos_registers_to_debuglog)   
// NSTUB(???0xFFB26EF8, dump_cmos_registers_to_disk)   
// NSTUB(???0xFFB26E58, dump_afe_registers_to_debuglog)   
// NSTUB(???0xFFB26DEC, dump_afe_registers_to_disk)   
// NSTUB(???0xFFB26D4C, dump_dfe_registers_to_debuglog)   
// NSTUB(???0xFFB26CE0, dump_dfe_registers_to_disk)   
// NSTUB(???0xFFB26B64, dump_adtg_registers_to_debuglog)   
// NSTUB(???0xFFB26A88, dump_adtg_registers_to_disk)   
// NSTUB(???0xFFB27070, dump_head_registers_to_debuglog)   
// NSTUB(???0xFFB27004, dump_head_registers_to_disk)   
   
/** time **/   
// NSTUB(???0xFFFF59D4, tick)    // return timer 0 current value 
   
/** other from old stubs.S **/   
NSTUB(0x00030528, vram_info)   
// NSTUB(0x00030528, vram_info_1)   
// NSTUB(???0x1E024, vram_info_2)   
NSTUB(0xFF81594C, bindGUISwitchCBR)   
NSTUB(0xFF84C384, FA_Release)   
NSTUB(0xFF8D560C, OlcAFFrameApp_handler)   
NSTUB(0xFF95D554, CreateDialogBox)   
NSTUB(0xFF97D5C4, RedrawDisplay)   
NSTUB(0xFFC3B55C, MREQ_ISR)   
NSTUB(0xFFC3B624, SIO3_ISR)   
NSTUB(0xFFC63A88, SetParameterToBitmapDisplayDevice)   
NSTUB(0xFFC64BE8, SetRGBPaletteToDisplayDevice)   
NSTUB(0xFFC6D1EC, EnableBitmapVBufferForPlayBackAndWaiting)   
NSTUB(0xFFC6DD48, MuteOff_0)   
NSTUB(0xFFC6DDC4, MuteOn_0)   
NSTUB(0xFFC6B660, BmpDDev_take_semaphore)   
NSTUB(0xFFC6B6B0, BmpDDev_give_semaphore)   
NSTUB(0xFFCF98C4, register_func)   
NSTUB(0xFFD07654, DM_TryPostEvent)                             /* same as DryosDebugMsg; matches the 40D alias */
NSTUB(0xFFD0A0D4, create_task_cmd_shell)   

 
