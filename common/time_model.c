#include "time_model.h"
#include "civil_date.h"

#include <string.h>

/* ---- MJD(TAI) ---- */

void mjd_tai(const clock_model_t *m, int64_t *day, int64_t *frac_1e7)
{
    int64_t tai_ms  = m->unix_ms + (int64_t)m->tai_minus_utc_s * 1000LL;
    int64_t mjd_ms  = MJD_EPOCH_UNIX_MS + tai_ms;
    *day            = mjd_ms / 86400000LL;
    int64_t rem_ms  = mjd_ms % 86400000LL;
    if (rem_ms < 0) { rem_ms += 86400000LL; (*day)--; }
    /* 7 fractional decimal digits of a day */
    *frac_1e7 = rem_ms * 10000000LL / 86400000LL;
}

/* ---- GPS week / TOW ---- */

void gps_week_tow(const clock_model_t *m, int64_t *week, int64_t *tow)
{
    int64_t unix_s = m->unix_ms / 1000LL;
    int64_t gps_s  = unix_s - UNIX_TO_GPS_EPOCH_S + m->tai_minus_utc_s - TAI_MINUS_GPS_SECONDS;
    *week = gps_s / 604800LL;
    *tow  = gps_s % 604800LL;
}

/* ---- civil fields ---- */

/* Convert unix seconds to Y/M/D/h/m/s for a given UTC offset (minutes). */
void civil_fields(const clock_model_t *m, int tz_offset_min, civil_time_t *out)
{
    int64_t local_s = m->unix_ms / 1000LL + tz_offset_min * 60LL;
    int64_t days = civil_floor_div(local_s, 86400LL);
    int64_t rem = local_s - days * 86400LL;
    civil_from_days(days, &out->year, &out->month, &out->day);
    out->weekday = civil_weekday(days);
    out->hour   = (int)(rem / 3600LL);
    out->minute = (int)((rem % 3600LL) / 60LL);
    out->second = (int)(rem % 60LL);
}

/* ---- ISO week date ---- */

static int day_of_year(int year, int month, int day)
{
    static const int doy[] = {0,31,59,90,120,151,181,212,243,273,304,334};
    int d = doy[month-1] + day;
    if (civil_is_leap_year(year) && month > 2) d++;
    return d;
}

/* An ISO year has 53 weeks iff 1 January is Thursday, or Wednesday in a
 * leap year. jan1_iwd uses the ISO weekday convention (Mon=1..Sun=7). */
static int iso_weeks_in_year(int year, int jan1_iwd)
{
    return jan1_iwd == 4 || (jan1_iwd == 3 && civil_is_leap_year(year)) ? 53 : 52;
}

void iso_week_date(const clock_model_t *m, int *iso_year, int *iso_week, int *iso_weekday)
{
    /* Use UTC date for ISO week to stay scale-consistent. */
    int64_t days = civil_floor_div(m->unix_ms / 1000LL, 86400LL);
    int y, mo, d;
    civil_from_days(days, &y, &mo, &d);

    int doy  = day_of_year(y, mo, d);
    int iwd  = civil_weekday(days) + 1;       /* 1..7, Mon=1 */
    int week = (doy - iwd + 10) / 7;
    int jan1_iwd = ((iwd - 1 - ((doy - 1) % 7) + 7) % 7) + 1;

    if (week < 1) {
        /* belongs to previous year's last week */
        int py = y - 1;
        int py_days = civil_is_leap_year(py) ? 366 : 365;
        int py_jan1_iwd = ((jan1_iwd - 1 - (py_days % 7) + 7) % 7) + 1;
        *iso_year = py;
        *iso_week = iso_weeks_in_year(py, py_jan1_iwd);
    } else if (week > iso_weeks_in_year(y, jan1_iwd)) {
        *iso_year = y + 1;
        *iso_week = 1;
    } else {
        *iso_year = y;
        *iso_week = week;
    }
    *iso_weekday = iwd;
}
