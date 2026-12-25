// SM0TGY 2.50: clock setting. See include/forktime.h.
#include <Arduino.h>
#include <sys/time.h>
#include <TimeLib.h>
#include <TinyGPS++.h>
#include "forktime.h"

extern TinyGPSPlus gps;

volatile uint32_t clkSetCount = 0, clkSetLastUp = 0;
volatile int32_t clkSetLastDelta = 0, clkSetMaxDelta = 0;
volatile uint8_t clkSetLastSrc = 0;

#define CLK_HIST 8
static struct { uint32_t up; int32_t d; uint8_t src; } hist[CLK_HIST];

void forkClockNoteDelta(int32_t d, uint8_t src)
{
    uint32_t up = millis() / 1000;
    hist[clkSetCount % CLK_HIST] = {up, d, src};
    clkSetCount = clkSetCount + 1;
    clkSetLastDelta = d;
    if (abs(d) > abs((int32_t)clkSetMaxDelta))
        clkSetMaxDelta = d;
    clkSetLastSrc = src;
    clkSetLastUp = up;
}

size_t forkClockHistJson(char *b, size_t cap)
{
    uint32_t total = clkSetCount, first = total > CLK_HIST ? total - CLK_HIST : 0;
    size_t n = 0;
    n += snprintf(b, cap, "[");
    for (uint32_t i = first; i < total && n + 40 < cap; i++)
        n += snprintf(b + n, cap - n, "%s[%lu,%u,%ld]", i > first ? "," : "", (unsigned long)hist[i % CLK_HIST].up,
                      (unsigned)hist[i % CLK_HIST].src, (long)hist[i % CLK_HIST].d);
    if (n + 2 <= cap)
        n += snprintf(b + n, cap - n, "]");
    return n;
}

// GPS may set the clock only if nothing has set it within 24 h, and never while NTP did so within
// 25 h; NTP once per 24 h.
static bool clkEverSet = false, clkEverNtp = false;
static uint32_t clkLastSetMs = 0, clkLastNtpMs = 0;

bool forkClockDue(uint8_t src)
{
    if (src == CLK_NTP)
        return !clkEverNtp || (uint32_t)(millis() - clkLastNtpMs) >= 86400000UL;
    if (clkEverNtp && (uint32_t)(millis() - clkLastNtpMs) < 90000000UL)
        return false;
    return !clkEverSet || (uint32_t)(millis() - clkLastSetMs) >= 86400000UL;
}

void forkClockDone(uint8_t src)
{
    clkEverSet = true;
    clkLastSetMs = millis();
    if (src == CLK_NTP)
    {
        clkEverNtp = true;
        clkLastNtpMs = clkLastSetMs;
    }
}

// TinyGPS++ commits the time from every RMC/GGA sentence, fix or not. A fix commits time and
// location from the same sentence, so their ages are equal.
static bool gpsTimeWithFix()
{
    if (!gps.location.isValid() || !gps.time.isValid() || !gps.date.isValid())
        return false;
    uint32_t la = gps.location.age(), ta = gps.time.age();
    if (la > 1500)
        return false;
    return (la > ta ? la - ta : ta - la) < 100;
}

time_t forkGpsUtc()
{
    if (!gpsTimeWithFix() || gps.date.year() < 2020)
        return 0;
    tmElements_t ti;
    ti.Year = gps.date.year() - 1970;
    ti.Month = gps.date.month();
    ti.Day = gps.date.day();
    ti.Hour = gps.time.hour();
    ti.Minute = gps.time.minute();
    ti.Second = gps.time.second();
    return (time_t)makeTime(ti) + (time_t)((gps.time.age() + 500) / 1000);
}

static void clockSet(time_t utc, uint8_t src)
{
    forkClockNoteDelta((int32_t)(utc - time(NULL)), src);
    forkClockDone(src);
    timeval tv = {utc, 0};
    settimeofday(&tv, NULL);
    setTime(utc); // TimeLib now() in UTC as well
}

void forkClockFromGps(uint8_t src)
{
    time_t utc = forkGpsUtc();
    if (utc > 1700000000 && llabs((long long)(utc - time(NULL))) > 2 && forkClockDue(src))
        clockSet(utc, src);
}

void forkClockManual(time_t utc) { clockSet(utc, CLK_MANUAL); }
