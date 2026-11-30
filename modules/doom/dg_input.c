/**
 * 450D raw key -> Doom key queue.
 *
 * CBR_KEYPRESS_RAW runs in the GUI task; the Doom task polls dg_key_pop()
 * from DG_GetKey().  Press-only keys are queued as press+release pairs so
 * a single camera press produces one Doom action.
 */

#include <dryos.h>
#include <gui.h>

#include "doomkeys.h"
#include "dg_input.h"

#define DG_KEYQ_SIZE 64

static unsigned short dg_keyq[DG_KEYQ_SIZE];
static volatile int dg_keyq_head;
static volatile int dg_keyq_tail;

static void dg_push(int pressed, unsigned char key)
{
    uint32_t old = cli();
    int next = (dg_keyq_head + 1) % DG_KEYQ_SIZE;

    if (next != dg_keyq_tail)
    {
        dg_keyq[dg_keyq_head] = (unsigned short)((pressed ? 0x100 : 0) | key);
        dg_keyq_head = next;
    }

    sei(old);
}

static void dg_press_release(unsigned char key)
{
    dg_push(1, key);
    dg_push(0, key);
}

void dg_input_clear(void)
{
    uint32_t old = cli();
    dg_keyq_head = 0;
    dg_keyq_tail = 0;
    sei(old);
}

void dg_input_feed(int raw)
{
    switch (raw)
    {
        case BGMT_PRESS_LEFT:
            dg_push(1, KEY_LEFTARROW);
            break;
        case BGMT_UNPRESS_LEFT:
            dg_push(0, KEY_LEFTARROW);
            break;

        case BGMT_PRESS_RIGHT:
            dg_push(1, KEY_RIGHTARROW);
            break;
        case BGMT_UNPRESS_RIGHT:
            dg_push(0, KEY_RIGHTARROW);
            break;

        case BGMT_PRESS_UP:
            dg_push(1, KEY_UPARROW);
            break;
        case BGMT_UNPRESS_UP:
            dg_push(0, KEY_UPARROW);
            break;

        case BGMT_PRESS_DOWN:
            dg_push(1, KEY_DOWNARROW);
            break;
        case BGMT_UNPRESS_DOWN:
            dg_push(0, KEY_DOWNARROW);
            break;

        case BGMT_PRESS_SET:
            /* Menu select and in-game use. */
            dg_press_release(KEY_ENTER);
            dg_press_release(KEY_USE);
            break;

        case BGMT_PRESS_HALFSHUTTER:
            dg_press_release(KEY_FIRE);
            break;

        case 32: /* BGMT_UNPRESS_HALFSHUTTER, if it arrives */
            dg_push(0, KEY_FIRE);
            break;

        case BGMT_PRESS_ZOOM_IN:
            dg_push(1, KEY_STRAFE_R);
            break;
        case BGMT_UNPRESS_ZOOM_IN:
            dg_push(0, KEY_STRAFE_R);
            break;

        case BGMT_PRESS_ZOOM_OUT:
            dg_push(1, KEY_STRAFE_L);
            break;
        case BGMT_UNPRESS_ZOOM_OUT:
            dg_push(0, KEY_STRAFE_L);
            break;

        case BGMT_MENU:
        case BGMT_TRASH:
            dg_press_release(KEY_ESCAPE);
            break;

        case BGMT_INFO:
            dg_press_release(KEY_TAB);
            break;

        case BGMT_PICSTYLE:
            dg_press_release(KEY_RSHIFT);
            break;

        default:
            break;
    }
}

int dg_key_pop(int *pressed, unsigned char *key)
{
    uint32_t old = cli();

    if (dg_keyq_tail == dg_keyq_head)
    {
        sei(old);
        return 0;
    }

    unsigned short v = dg_keyq[dg_keyq_tail];
    dg_keyq_tail = (dg_keyq_tail + 1) % DG_KEYQ_SIZE;

    sei(old);

    *pressed = (v >> 8) & 1;
    *key = (unsigned char)(v & 0xFF);
    return 1;
}
