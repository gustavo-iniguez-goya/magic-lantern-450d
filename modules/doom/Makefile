# Doom module for the Canon EOS 450D (platform 450D.110).
#
# The engine is doomgeneric (GPLv2), vendored under doomgeneric/.
# The display is the playback packed-YUV descriptor used by pic_view.

TOP_DIR=../..

MODULE_NAME=doom
DG_DIR=doomgeneric

# Root doomgeneric source list, minus the platform backend and the stdio
# WAD class.  w_file_mem.o replaces w_file_stdc.o and reads the preloaded
# WAD buffer.
DG_OBJS= \
    $(DG_DIR)/dummy.o \
    $(DG_DIR)/am_map.o \
    $(DG_DIR)/doomdef.o \
    $(DG_DIR)/doomstat.o \
    $(DG_DIR)/dstrings.o \
    $(DG_DIR)/d_event.o \
    $(DG_DIR)/d_items.o \
    $(DG_DIR)/d_iwad.o \
    $(DG_DIR)/d_loop.o \
    $(DG_DIR)/d_main.o \
    $(DG_DIR)/d_mode.o \
    $(DG_DIR)/d_net.o \
    $(DG_DIR)/f_finale.o \
    $(DG_DIR)/f_wipe.o \
    $(DG_DIR)/g_game.o \
    $(DG_DIR)/hu_lib.o \
    $(DG_DIR)/hu_stuff.o \
    $(DG_DIR)/info.o \
    $(DG_DIR)/i_cdmus.o \
    $(DG_DIR)/i_endoom.o \
    $(DG_DIR)/i_joystick.o \
    $(DG_DIR)/i_scale.o \
    $(DG_DIR)/i_sound.o \
    $(DG_DIR)/i_system.o \
    $(DG_DIR)/i_timer.o \
    $(DG_DIR)/memio.o \
    $(DG_DIR)/m_argv.o \
    $(DG_DIR)/m_bbox.o \
    $(DG_DIR)/m_cheat.o \
    $(DG_DIR)/m_config.o \
    $(DG_DIR)/m_controls.o \
    $(DG_DIR)/m_fixed.o \
    $(DG_DIR)/m_menu.o \
    $(DG_DIR)/m_misc.o \
    $(DG_DIR)/m_random.o \
    $(DG_DIR)/p_ceilng.o \
    $(DG_DIR)/p_doors.o \
    $(DG_DIR)/p_enemy.o \
    $(DG_DIR)/p_floor.o \
    $(DG_DIR)/p_inter.o \
    $(DG_DIR)/p_lights.o \
    $(DG_DIR)/p_map.o \
    $(DG_DIR)/p_maputl.o \
    $(DG_DIR)/p_mobj.o \
    $(DG_DIR)/p_plats.o \
    $(DG_DIR)/p_pspr.o \
    $(DG_DIR)/p_saveg.o \
    $(DG_DIR)/p_setup.o \
    $(DG_DIR)/p_sight.o \
    $(DG_DIR)/p_spec.o \
    $(DG_DIR)/p_switch.o \
    $(DG_DIR)/p_telept.o \
    $(DG_DIR)/p_tick.o \
    $(DG_DIR)/p_user.o \
    $(DG_DIR)/r_bsp.o \
    $(DG_DIR)/r_data.o \
    $(DG_DIR)/r_draw.o \
    $(DG_DIR)/r_main.o \
    $(DG_DIR)/r_plane.o \
    $(DG_DIR)/r_segs.o \
    $(DG_DIR)/r_sky.o \
    $(DG_DIR)/r_things.o \
    $(DG_DIR)/sha1.o \
    $(DG_DIR)/sounds.o \
    $(DG_DIR)/statdump.o \
    $(DG_DIR)/st_lib.o \
    $(DG_DIR)/st_stuff.o \
    $(DG_DIR)/s_sound.o \
    $(DG_DIR)/tables.o \
    $(DG_DIR)/v_video.o \
    $(DG_DIR)/wi_stuff.o \
    $(DG_DIR)/w_checksum.o \
    $(DG_DIR)/w_file.o \
    $(DG_DIR)/w_main.o \
    $(DG_DIR)/w_wad.o \
    $(DG_DIR)/z_zone.o \
    $(DG_DIR)/i_input.o \
    $(DG_DIR)/i_video.o \
    $(DG_DIR)/doomgeneric.o

MODULE_OBJS=doom.o dg_backend.o dg_yuv.o dg_input.o dg_shims.o dg_log.o dg_format.o w_file_mem.o $(DG_OBJS)

MODULE_CFLAGS += -I$(DG_DIR) -DCMAP256 \
                 -DDOOMGENERIC_RESX=360 -DDOOMGENERIC_RESY=240 \
                 -include dg_preinclude.h -fno-builtin

include $(TOP_DIR)/modules/Makefile.modules

# Hot paths: the presenter and the renderer.
dg_yuv.o: CFLAGS += -O2
$(DG_DIR)/r_bsp.o $(DG_DIR)/r_draw.o $(DG_DIR)/r_main.o \
$(DG_DIR)/r_plane.o $(DG_DIR)/r_segs.o $(DG_DIR)/r_things.o: CFLAGS += -O2

-include $(MODULE_OBJS:.o=.d)
