#include <dryos.h>
#include <lens.h>
#include <property.h>
#include <bmp.h>
#include <config.h>

int get_prop_picstyle_from_index(int index)
{
	switch(index)
	{
		case 1: return 0x87; // auto
		case 2: return 0x81;
		case 3: return 0x82;
		case 4: return 0x83;
		case 5: return 0x84;
		case 6: return 0x85;
		case 7: return 0x86;
		case 8: return 0x21;
		case 9: return 0x22;
		case 10: return 0x23;
	}
	return 0;
}

int get_prop_picstyle_index(int pic_style)
{
	switch(pic_style)
	{
		case 0x87: return 1; // auto
		case 0x81: return 2; // std
		case 0x82: return 3; // portrait
		case 0x83: return 4; // landscape
		case 0x84: return 5; // neutral
		case 0x85: return 6; // faithful
		case 0x86: return 7; // mono
		case 0x21: return 8; // user 1
		case 0x22: return 9; // user 2
		case 0x23: return (NUM_PICSTYLES >= 10) ? 10 : 0; // user 3 only on newer bodies
	}
	return 0;
}


PROP_HANDLER(PROP_PICTURE_STYLE)
{
	if (len < 4) return;
	const uint32_t raw = *(uint32_t *) buf;
	lens_info.raw_picstyle = raw;
	lens_info.picstyle = get_prop_picstyle_index(raw);
}

struct prop_picstyle_settings picstyle_settings[NUM_PICSTYLES + 1];

/*
 * PROP_PICSTYLE_SETTINGS_* carry a 24-byte struct.  On this port the property
 * may be missing or shorter, and USERDEF3 only exists on bodies with 10
 * picture styles.  The old code memcpy'd unconditionally, writing 24 bytes
 * past picstyle_settings[] for USERDEF3 on a 9-style camera.
 */
#define PICSTYLE_SETTINGS_HANDLER(id, idx) \
PROP_HANDLER(id) { \
	if (len >= 24 && (idx) >= 0 && (idx) <= NUM_PICSTYLES) \
		memcpy(&picstyle_settings[idx], buf, 24); \
}

PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_AUTO, 1 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_STANDARD, 2 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_PORTRAIT, 3 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_LANDSCAPE, 4 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_NEUTRAL, 5 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_FAITHFUL, 6 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_MONOCHROME, 7 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_USERDEF1, 8 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_USERDEF2, 9 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_USERDEF3, 10 )
