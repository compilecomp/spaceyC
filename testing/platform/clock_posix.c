/*
 * testing/platform/clock_posix.c — clocks, timestamps, environment,
 * and the harness process id behind the platform boundary.
 *
 * platform_format_utc_stamp performs its own civil-date conversion:
 * gmtime is not used (no stdio, no struct tm dependency, and the
 * algorithm stays explicit and testable). The conversion is Howard
 * Hinnant's era-based days-to-civil algorithm (public domain):
 *
 *   z      = days_since_epoch + 719468        (shift to 1970-03-01)
 *   era    = floor(z / 146097)                (400 year Gregorian era)
 *   doe    = z - era * 146097                 (day of era, [0,146096])
 *   yoe    = (doe - doe/1460 + doe/36524 - doe/146096) / 365
 *   y      = yoe + era * 400                  (year of the era start)
 *   doy    = doe - (365*yoe + yoe/4 - yoe/100) (day of year, Mar 1)
 *   mp     = (5*doy + 2) / 153                (month index, Mar=0)
 *   d      = doy - (153*mp + 2)/5 + 1         (day of month)
 *   m      = mp + (mp < 10 ? 3 : -9)          (calendar month)
 *   y     += (m <= 2)                         (Jan/Feb belong to the
 *                                              next civil year)
 *
 * All arithmetic uses signed 64 bit values; the floor division is
 * expressed explicitly because C division truncates toward zero.
 */

#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "testing/include/platform.h"
#include "testing/platform/platform_internal.h"

#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Clocks                                                              */
/* ------------------------------------------------------------------ */

static uint64_t clk_timespec_ms(const struct timespec *ts)
{
    return (uint64_t)ts->tv_sec * 1000u
         + (uint64_t)ts->tv_nsec / 1000000u;
}

uint64_t clk_monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return clk_timespec_ms(&ts);
}

uint64_t clk_epoch_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0u;
    }
    return clk_timespec_ms(&ts);
}

/* ------------------------------------------------------------------ */
/* UTC stamp                                                           */
/* ------------------------------------------------------------------ */

/* Writes value as two decimal digits (value < 100). */
static void clk_two_digits(char *out, uint32_t value)
{
    out[0] = (char)('0' + (value / 10u) % 10u);
    out[1] = (char)('0' + value % 10u);
}

/* Writes value as four decimal digits (value < 10000). */
static void clk_four_digits(char *out, uint32_t value)
{
    out[0] = (char)('0' + (value / 1000u) % 10u);
    out[1] = (char)('0' + (value / 100u) % 10u);
    out[2] = (char)('0' + (value / 10u) % 10u);
    out[3] = (char)('0' + value % 10u);
}

/* Signed floor division and modulus for the civil-date algorithm. */
static int64_t clk_floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    int64_t r = a % b;

    if (r != 0 && ((r < 0) != (b < 0))) {
        --q;
    }
    return q;
}

size_t clk_format_utc_stamp(uint64_t epoch_ms, char *buffer,
                            size_t capacity)
{
    /* "YYYYMMDD-HHMMSS" plus the terminator. */
    static const size_t needed = 16u;
    char text[15];
    int64_t days = (int64_t)(epoch_ms / 86400000u);
    uint64_t ms_of_day = epoch_ms % 86400000u;
    int64_t z = days + 719468;
    int64_t era = clk_floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp + (mp < 10 ? 3 : -9);
    uint32_t hour = (uint32_t)(ms_of_day / 3600000u);
    uint32_t minute = (uint32_t)((ms_of_day / 60000u) % 60u);
    uint32_t second = (uint32_t)((ms_of_day / 1000u) % 60u);
    size_t i;

    if (m <= 2) {
        ++y;
    }

    clk_four_digits(text + 0, (uint32_t)y);
    clk_two_digits(text + 4, (uint32_t)m);
    clk_two_digits(text + 6, (uint32_t)d);
    text[8] = '-';
    clk_two_digits(text + 9, hour);
    clk_two_digits(text + 11, minute);
    clk_two_digits(text + 13, second);

    if (buffer == NULL || capacity < needed) {
        /*
         * The stamp needs 15 text bytes plus the terminator = 16
         * (review board W4-R2 F3: the previous loop wrote the NUL at
         * index capacity, one past any buffer smaller than 16 — the
         * header's "12 needed" invited exactly that). A too small
         * buffer writes nothing; the needed size is still returned
         * so callers can size and retry.
         */
        return needed;
    }
    for (i = 0u; i + 1u < needed; ++i) {
        buffer[i] = text[i];
    }
    buffer[i] = '\0';
    return needed;
}

/* ------------------------------------------------------------------ */
/* Environment and process id                                          */
/* ------------------------------------------------------------------ */

const char *clk_getenv(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return NULL;
    }
    return getenv(name);
}

uint64_t clk_process_id(void)
{
    return (uint64_t)getpid();
}
