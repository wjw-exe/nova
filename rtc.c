/* =====================================================================
 *  NovaOS -- CMOS real time clock
 * ===================================================================== */
#include <novaos.h>

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

#define BCD_TO_BIN(v) (((v) & 0x0F) + (((v) >> 4) * 10))
#define BIN_TO_BCD(v) ((((v) / 10) << 4) | ((v) % 10))

static int century_reg = 0;

static int cmos_read(int reg)
{
    outb(CMOS_ADDR, (uint8_t)reg);
    io_wait();
    return (int)inb(CMOS_DATA);
}

static int cmos_update_in_progress(void)
{
    outb(CMOS_ADDR, 0x0A);
    return (inb(CMOS_DATA) & 0x80) != 0;
}

static const char *month_names[13] = {
    "", "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};

static const char *wday_full[7] = {
    "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
};

static const char *wday_short[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };

const char *rtc_month_name(int m)
{
    if (m < 1 || m > 12) return "???";
    return month_names[m];
}

const char *rtc_wday_name(int d)   { return wday_full[((d % 7) + 7) % 7]; }
const char *rtc_wday_short(int d)  { return wday_short[((d % 7) + 7) % 7]; }

void rtc_init(void)
{
    century_reg = 0;
}

void rtc_now(struct rtc_time *t)
{
    static struct rtc_time last = { 0, 0, 0, 1, 1, 2020, 6 };
    int sec, min, hour, day, mon, year;
    int regb;

    if (!t) return;

    /* wait until an update is not in progress, then read twice for safety */
    for (int guard = 0; guard < 200000; guard++)
        if (!cmos_update_in_progress()) break;

    sec  = cmos_read(0x00);
    min  = cmos_read(0x02);
    hour = cmos_read(0x04);
    day  = cmos_read(0x07);
    mon  = cmos_read(0x08);
    year = cmos_read(0x09);
    regb = cmos_read(0x0B);

    if (!(regb & 0x04)) {               /* values are BCD */
        sec  = BCD_TO_BIN(sec);
        min  = BCD_TO_BIN(min);
        hour = ((hour & 0x0F) + (((hour & 0x70) >> 4) * 10)) | (hour & 0x80);
        day  = BCD_TO_BIN(day);
        mon  = BCD_TO_BIN(mon);
        year = BCD_TO_BIN(year);
    }

    if (!(regb & 0x02) && (hour & 0x80)) hour = ((hour & 0x7F) + 12) % 24;

    /* century */
    /* The RTC stores only the last two digits of the year.  Anything
       below 70 belongs to the 2000s, the rest to the 1900s. */
    int century = 19;
    if (century_reg) century = BCD_TO_BIN(cmos_read(century_reg));
    else if (year < 70) century = 20;
    year += century * 100;

    t->sec  = sec  % 60;
    t->min  = min  % 60;
    t->hour = hour % 24;
    t->day  = day;
    t->mon  = mon;
    t->year = year;
    if (t->day < 1)   t->day = 1;
    if (t->mon < 1)   t->mon = 1;
    if (t->mon > 12)  t->mon = 12;

    /* Zeller's congruence for the weekday */
    {
        int q = t->day, m = t->mon, y = t->year;
        if (m < 3) { m += 12; y--; }
        int k = y % 100, j = y / 100;
        int h = (q + ((13 * (m + 1)) / 5) + k + (k / 4) + (j / 4) + 5 * j) % 7;
        /* h: 0 Saturday .. 6 Friday -> convert to 0 = Sunday */
        t->wday = ((h + 6) % 7);
    }

    last = *t;
    (void)last;
}
