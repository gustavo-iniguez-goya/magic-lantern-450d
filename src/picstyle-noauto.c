#include <dryos.h>
#include <lens.h>
#include <property.h>
#include <bmp.h>
#include <config.h>


int get_prop_picstyle_from_index(int index)
{
	switch(index)
	{
		case 1: return 0x81;
		case 2: return 0x82;
		case 3: return 0x83;
		case 4: return 0x84;
		case 5: return 0x85;
		case 6: return 0x86;
		case 7: return 0x21;
		case 8: return 0x22;
		case 9: return 0x23;
	}
	return 0;
}

int get_prop_picstyle_index(int pic_style)
{
	switch(pic_style)
	{
		case 0x81: return 1;
		case 0x82: return 2;
		case 0x83: return 3;
		case 0x84: return 4;
		case 0x85: return 5;
		case 0x86: return 6;
		case 0x21: return 7;
		case 0x22: return 8;
		case 0x23: return 9;
	}
	return 0;
}

struct prop_picstyle_settings picstyle_settings[10];

/* PROP_PICSTYLE_SETTINGS_* carry a 24-byte struct.  Check the property
 * length instead of reading past a short/missing buffer. */
#define PICSTYLE_SETTINGS_HANDLER(id, idx) \
PROP_HANDLER(id) { \
	if (len >= 24 && (idx) >= 0 && (idx) < (int)COUNT(picstyle_settings)) \
		memcpy(&picstyle_settings[idx], buf, 24); \
}

PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_STANDARD, 1 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_PORTRAIT, 2 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_LANDSCAPE, 3 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_NEUTRAL, 4 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_FAITHFUL, 5 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_MONOCHROME, 6 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_USERDEF1, 7 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_USERDEF2, 8 )
PICSTYLE_SETTINGS_HANDLER( PROP_PICSTYLE_SETTINGS_USERDEF3, 9 )
