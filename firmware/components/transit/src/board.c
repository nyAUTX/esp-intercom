#include <string.h>
#include "board.h"

void board_dir_clear(board_dir_data_t *d)
{
    memset(d, 0, sizeof(*d));
}

void board_dir_add(board_dir_data_t *d, int64_t when, bool realtime)
{
    int pos = d->count;
    while (pos > 0 && d->deps[pos - 1].when > when) {
        pos--;
    }
    if (pos >= BOARD_MAX_DEPS) {
        return;  // later than everything we keep
    }
    const int last = d->count < BOARD_MAX_DEPS ? d->count : BOARD_MAX_DEPS - 1;
    memmove(&d->deps[pos + 1], &d->deps[pos], (size_t)(last - pos) * sizeof(d->deps[0]));
    d->deps[pos].when = when;
    d->deps[pos].realtime = realtime;
    if (d->count < BOARD_MAX_DEPS) {
        d->count++;
    }
}

int board_next(const board_dir_data_t *d, int64_t now, int min_minutes,
               int out_minutes[], bool out_realtime[], int max_out)
{
    int n = 0;
    for (int i = 0; i < d->count && n < max_out; i++) {
        const int64_t delta = d->deps[i].when - now;
        if (delta < (int64_t)min_minutes * 60) {
            continue;
        }
        out_minutes[n] = (int)(delta / 60);
        out_realtime[n] = d->deps[i].realtime;
        n++;
    }
    return n;
}
