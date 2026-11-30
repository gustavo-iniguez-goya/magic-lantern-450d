// battery info

#include <dryos.h>
#include <property.h>
#include <bmp.h>
#include <config.h>
#include <consts.h>
#include <lens.h>
#include <version.h>
#include <debug.h>

#ifdef CONFIG_BATTERY_INFO

#define DISPLAY_BATTERY_LEVEL_1 60 //%
#define DISPLAY_BATTERY_LEVEL_2 20 //%

struct battery_info {
    int num_of_batt; // 1 if battery is in the body, ? if grip attached
    int level;       // 0-100%
    int performance; // battery performancee 0?,1,2,3
    int expo;        // expo taken with this charge
    uint32_t serial; // serial number
    int num_of_hist; // number of registered batterys
    int act_hist;    // the actual one from the registered, 0: if the battery is not registered
    char name[6];    // LP-E6, ???
};

struct battery_history {
  uint32_t serial;   // serial number
  int level;         // 0-100%
  int year;          // year-1900  |
  int month;         // month-1    | the date when the camera last sees the battery
  int day;           // day        |
};

static struct battery_history bat_hist[6];
static struct battery_info bat_info;
static int bat_info_bars;
static int bat_info_raw;

static CONFIG_INT("battery.drain.rate.rev", battery_seconds_same_level_ok, 108); // initial estimation: 3 hours battery life
static int battery_seconds_same_level_tmp = 0;
static int battery_level_transitions = 0;

PROP_HANDLER(PROP_BATTERY_REPORT) // also in memory address 7D.203: 7AF60, length 96 bytes
{
    int raw_level = buf[1] & 0xff;
    bat_info_raw = raw_level;

#ifdef CONFIG_BATTERY_LEVEL_BARS
    /*
     * The 450D (LP-E5) reports charge bars, not a percentage: 0..3, where 3
     * is a full Canon battery icon.  Treating 3 as 3% made the debug menu say
     * "3%, 0h05m" and the time estimate was nonsense.
     */
    int bars = raw_level;
    if (bars < 0) bars = 0;
    if (bars > 3) bars = 3;
    bat_info_bars = bars;
    bat_info.level = bars * 100 / 3;
#else
    bat_info_bars = -1;
    bat_info.level = raw_level;
#endif

    bat_info.performance = (buf[1] >> 8) & 0xff;
    bat_info.serial = (buf[5] & 0xff000000) + SWAP_ENDIAN(buf[6] << 8);
    bat_info.num_of_batt = buf[0];
    bat_info.expo = (buf[2] >> 8) & 0xffff; //expo taken with the battery 
    for (int i=0;i<MIN(bat_info.num_of_hist,6);i++) 
       if (bat_hist[i].serial == bat_info.serial) bat_info.act_hist = i+1;
    // from buf[2] >> 24 : battery name (byte 11-...) LP-E6 or ???
}

PROP_HANDLER(PROP_BATTERY_HISTORY) // also in memory address 7D.203: 7AFC0, length 76 bytes
{
    bat_info.num_of_hist = buf[0];
    bat_info.act_hist = 0;
    for (int i=0;i<MIN(bat_info.num_of_hist,6);i++) 
    {
        bat_hist[i].serial = buf[1+i*3];
        if (bat_hist[i].serial == bat_info.serial) bat_info.act_hist = i+1;
        bat_hist[i].level = buf[2+i*3] & 0xffff;
        bat_hist[i].year = (buf[2+i*3] >> 16);
        bat_hist[i].month = buf[3+i*3] & 0xffff;
        bat_hist[i].day = (buf[3+i*3] >> 16);
    }
}

int GetBatteryLevel()
{
    return bat_info.level;
}

/* Charge bars: 0..3. */
int GetBatteryLevelBars()
{
#ifdef CONFIG_BATTERY_LEVEL_BARS
    return bat_info_bars;
#else
    return (bat_info.level * 3 + 50) / 100;
#endif
}
int GetBatteryPerformance()
{
    return bat_info.performance;
}
int GetBatteryHist()
{
   return bat_info.act_hist;
}

/* Seconds per percent.  A learned value of 0 (possible when the level flips
 * before the counter accumulates) or a bad persisted config value must not
 * be used as a divisor.  The 108 s default is the 3-hour initial estimate. */
static int battery_seconds_per_percent()
{
#ifdef CONFIG_BATTERY_LEVEL_BARS
    /* A 3-bar body cannot learn a 1% interval; ignore a bad persisted value. */
    return battery_seconds_same_level_ok > 30
        ? battery_seconds_same_level_ok
        : 108;
#else
    return battery_seconds_same_level_ok > 0
        ? battery_seconds_same_level_ok
        : 108;
#endif
}

int GetBatterySecondsPerPercent()
{
    return battery_seconds_per_percent();
}

int GetBatteryTimeRemaining()
{
    return battery_seconds_per_percent() * bat_info.level;
}
int GetBatteryDrainRate() // percents per hour
{
    return 3600 / battery_seconds_per_percent();
}

// called every second
void RefreshBatteryLevel_1Hz()
{
    static int k = 0;
    k++;
    
    if (k % 10 == 0 &&
        lens_info.job_state == 0) // who knows what race conditions are here... I smell one :)
    {
        int x = 31;
        prop_request_change(PROP_BATTERY_REPORT, &x, 1); // see PROP_Request PROP_BATTERY_REPORT
    }
    
    msleep(50);
    
    // check how many seconds battery indicator was at the same percentage
    // this is a rough indication of how fast the battery is draining
    static int old_battery_level = -1;
    if (bat_info.level == old_battery_level)
    {
        battery_seconds_same_level_tmp++;
    }
    else
    {
        battery_level_transitions++;
        
        // first transition is at startup
        // second transition will overestimate the battery drain rate
        // subsequent transitions are OK
        
#ifndef CONFIG_BATTERY_LEVEL_BARS
        /* A 3-bar battery cannot measure 1% steps; keep the fixed estimate. */
        if (battery_level_transitions > 2)
            battery_seconds_same_level_ok = battery_seconds_same_level_tmp;
#endif
        battery_seconds_same_level_tmp = 0;
    }
    old_battery_level = bat_info.level;

    static int logged_level = -1;
    static int logged_divisor = -1;
    int s = GetBatterySecondsPerPercent();
    if (bat_info.level != logged_level || s != logged_divisor)
    {
        logged_level = bat_info.level;
        logged_divisor = s;
        ML_TRACE(1, "[BATT] raw=%d bars=%d level=%d s=%d drain=%d remain=%d",
                 bat_info_raw, GetBatteryLevelBars(), bat_info.level,
                 s, GetBatteryDrainRate(), GetBatteryTimeRemaining());
    }
}

MENU_UPDATE_FUNC(batt_display)
{
    int l = GetBatteryLevel();
    int r = GetBatteryTimeRemaining();
    int d = GetBatteryDrainRate();
    int s = GetBatterySecondsPerPercent();
    MENU_SET_VALUE(
        "%d%%, %dh%02dm, %d%%/h (s=%d)",
        l, r / 3600, (r % 3600) / 60, d, s
    );
    MENU_SET_ICON(MNI_PERCENT, l);
}
#endif
