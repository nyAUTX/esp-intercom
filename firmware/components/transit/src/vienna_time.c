#include <ctype.h>
#include <stdlib.h>
#include "vienna_time.h"

// Days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's algorithm).
static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int year_from_days(int64_t z)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    return (int)(yoe + era * 400 + (m <= 2));
}

int64_t vt_utc_from_civil(int year, int month, int day, int hour, int min, int sec)
{
    return days_from_civil(year, month, day) * 86400 + hour * 3600 + min * 60 + sec;
}

// 01:00 UTC on the last Sunday of a 31-day month (March or October).
static int64_t last_sunday_0100_utc(int year, int month)
{
    const int64_t d = days_from_civil(year, month, 31);
    const int64_t weekday = (d + 4) % 7;  // 1970-01-01 was a Thursday; 0 = Sunday
    return (d - weekday) * 86400 + 3600;
}

bool vt_is_eu_summer_time(int64_t utc)
{
    const int64_t days = utc >= 0 ? utc / 86400 : (utc - 86399) / 86400;
    const int year = year_from_days(days);
    return utc >= last_sunday_0100_utc(year, 3) && utc < last_sunday_0100_utc(year, 10);
}

int64_t vt_vienna_to_utc(int year, int month, int day, int hour, int min)
{
    const int64_t local = vt_utc_from_civil(year, month, day, hour, min, 0);
    const int64_t as_cest = local - 2 * 3600;
    return vt_is_eu_summer_time(as_cest) ? as_cest : local - 3600;
}

static bool read_int(const char **p, int digits, int *out)
{
    int v = 0;
    for (int i = 0; i < digits; i++) {
        if (!isdigit((unsigned char)**p)) {
            return false;
        }
        v = v * 10 + (**p - '0');
        (*p)++;
    }
    *out = v;
    return true;
}

static bool expect(const char **p, char c)
{
    if (**p != c) {
        return false;
    }
    (*p)++;
    return true;
}

bool vt_parse_iso8601(const char *s, int64_t *out_utc)
{
    if (s == NULL) {
        return false;
    }
    const char *p = s;
    int y, mo, d, h, mi, se = 0;
    if (!read_int(&p, 4, &y) || !expect(&p, '-') || !read_int(&p, 2, &mo) || !expect(&p, '-') ||
        !read_int(&p, 2, &d) || !expect(&p, 'T') || !read_int(&p, 2, &h) || !expect(&p, ':') ||
        !read_int(&p, 2, &mi)) {
        return false;
    }
    if (*p == ':' && !(p++, read_int(&p, 2, &se))) {
        return false;
    }
    if (*p == '.') {  // fractional seconds: ignore
        p++;
        while (isdigit((unsigned char)*p)) {
            p++;
        }
    }

    int offset_s = 0;
    if (*p == 'Z') {
        offset_s = 0;
    } else if (*p == '+' || *p == '-') {
        const int sign = *p == '-' ? -1 : 1;
        p++;
        int oh, om;
        if (!read_int(&p, 2, &oh)) {
            return false;
        }
        if (*p == ':') {
            p++;
        }
        if (!read_int(&p, 2, &om)) {
            return false;
        }
        offset_s = sign * (oh * 3600 + om * 60);
    } else {
        return false;
    }

    *out_utc = vt_utc_from_civil(y, mo, d, h, mi, se) - offset_s;
    return true;
}
