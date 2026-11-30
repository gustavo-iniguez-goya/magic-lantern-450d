# Timelapse video module
#
# The directory is named timelapse_video, but ML module names are limited to
# 8 characters, so the loadable module is tl_video.mo.

TOP_DIR=../..

MODULE_NAME=tl_video
MODULE_OBJS=tl_video.o tl_video_util.o tl_video_scan.o tl_video_avi.o tl_video_output.o tl_video_convert.o tl_video_after.o tl_video_direct.o tl_video_menu.o

include $(TOP_DIR)/modules/Makefile.modules

-include $(MODULE_OBJS:.o=.d)
