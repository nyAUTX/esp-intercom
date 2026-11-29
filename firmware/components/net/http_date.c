#include <stdio.h>
#include <string.h>
#include "http_date.h"

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's days_from_civil).
static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + doe - 719468;
}

bool http_date_parse(const char *s, int64_t *utc)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = "";
    int d, y, hh, mm, ss, n = 0;
    if (s == NULL ||
        sscanf(s, "%*3s, %d %3s %d %d:%d:%d GMT%n", &d, mon, &y, &hh, &mm, &ss, &n) != 6 || n == 0) {
        return false;
    }
    const char *p = strlen(mon) == 3 ? strstr(months, mon) : NULL;
    if (p == NULL || (p - months) % 3 != 0) {
        return false;
    }
    const int m = (int)(p - months) / 3 + 1;
    if (y < 2020 || y > 2200 || d < 1 || d > 31 || hh > 23 || mm > 59 || ss > 60 || hh < 0 || mm < 0 || ss < 0) {
        return false;
    }
    *utc = days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss;
    return true;
}
