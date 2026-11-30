/** \file
 * Dialog test code
 * Based on http://code.google.com/p/400plus/source/browse/trunk/menu_developer.c
 */
#include "dryos.h"
#include "bmp.h"
#include "tasks.h"
#include "debug.h"
#include "menu.h"
#include "property.h"
#include "config.h"
#include "gui.h"
#include "lens.h"

/* the dialog object itself (needed to temporarily replace its handler) */
struct dialog* get_current_dialog()
{
    struct gui_task * current = gui_task_list.current;
    if (!current) return 0;
    return current->priv;
}

void* get_current_dialog_handler()
{
    struct dialog * dialog = get_current_dialog();
    return dialog ? (void*) dialog_get_handler(dialog) : 0;
}

static void print_dialog_handler_stack()
{
    int x = 50;
    int y = 50;
    struct gui_task * current = gui_task_list.current;
    while (current)
    {
        struct dialog * dialog = current->priv;
        bmp_printf(FONT_MED, x, y, "%8x", (unsigned) dialog_get_handler(dialog));
        y += font_med.height;
        if (y > 450) break;
        current = current->next;
    }
}

static void trace_front_buffer(const char* where, int disabled)
{
    static int last = -1;
    if (disabled == last) return;
    last = disabled;
    ML_TRACE(1, "[ML] front_buffer %s: disabled=%d raw=%d lv=%d gui=%d mode=%d",
             where, disabled, WINSYS_BMP_DIRTY_BIT_NEG, lv, gui_state, CURRENT_GUI_MODE);
}

void canon_gui_disable_front_buffer()
{
#ifndef CONFIG_5DC
BMP_LOCK(
    if (WINSYS_BMP_DIRTY_BIT_NEG == 0)
    {
        WINSYS_BMP_DIRTY_BIT_NEG = 1;
    }
    trace_front_buffer("disable", WINSYS_BMP_DIRTY_BIT_NEG);
)
#endif
}

void canon_gui_enable_front_buffer(int also_redraw)
{
#ifndef CONFIG_5DC
BMP_LOCK(
    if (WINSYS_BMP_DIRTY_BIT_NEG)
    {
        WINSYS_BMP_DIRTY_BIT_NEG = 0;
        if (also_redraw) redraw();
    }
    trace_front_buffer("enable", WINSYS_BMP_DIRTY_BIT_NEG);
)
#endif
}

int canon_gui_front_buffer_disabled() { return WINSYS_BMP_DIRTY_BIT_NEG; }
