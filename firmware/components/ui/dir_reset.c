#include <stdio.h>
#include "dir_reset.h"

int dir_reset_clamp(int minutes)
{
    const int m = (minutes + DIR_RESET_STEP / 2) / DIR_RESET_STEP * DIR_RESET_STEP;
    return m < DIR_RESET_MIN ? DIR_RESET_MIN : m > DIR_RESET_MAX ? DIR_RESET_MAX : m;
}

bool dir_reset_due(int64_t elapsed_s, int minutes)
{
    return minutes != DIR_RESET_NEVER && elapsed_s >= (int64_t)minutes * 60;
}

int dir_reset_tap(int shown, int base, int minutes)
{
    const int other = 1 - shown;
    return minutes == DIR_RESET_NEVER && other == base ? -1 : other;
}

void dir_reset_help(char *out, size_t size, int minutes)
{
    if (minutes == DIR_RESET_NEVER) {
        snprintf(out, size, "Gegenrichtung (bis zum nächsten Antippen)");
    } else {
        snprintf(out, size, "Gegenrichtung (für %d Minuten)", minutes);
    }
}
