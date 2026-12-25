// SM0TGY 2.50: all clock handling in one place. The system clock and TimeLib run in UTC.
// Rule: never add or subtract a float to/from time_t. A float holds 24 bits, so an epoch time
// (about 1.8e9) is rounded to steps of 128 s, once when converted and once after the sum: at UTC+1
// that set the clock 80 s slow to 48 s fast in 1.0-2.49.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include <math.h>

// UTC offset given in hours (may be fractional) as whole seconds
static inline int32_t forkOffsetSec(float hours) { return (int32_t)lroundf(hours * 3600.0f); }
// a local time entered by hand -> UTC
static inline time_t forkUtcFromLocal(time_t local, float hours) { return local - (time_t)forkOffsetSec(hours); }

// Clock sources (/diag and the diagnostic log)
enum { CLK_TRACKER_LOG = 1, CLK_IGATE_LOG, CLK_DIGI_LOG, CLK_WX_LOG, CLK_GPS_SYNC, CLK_NTP, CLK_MANUAL };

time_t forkGpsUtc();                  // GPS time (UTC, incl. its age), 0 unless it came with a fix
void forkClockFromGps(uint8_t src);   // set the clock from GPS if it differs and is due
void forkClockManual(time_t utc);     // set by hand (web page, AT+TIME)
bool forkClockDue(uint8_t src);
void forkClockDone(uint8_t src);
void forkClockNoteDelta(int32_t d, uint8_t src);
size_t forkClockHistJson(char *b, size_t cap); // [[uptime s, source, change s],...], oldest first

extern volatile uint32_t clkSetCount, clkSetLastUp;
extern volatile int32_t clkSetLastDelta, clkSetMaxDelta;
extern volatile uint8_t clkSetLastSrc;
