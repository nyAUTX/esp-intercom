#include <string.h>
#include "board.h"

const char *board_alert_strip_line(const char *text)
{
    static const char PFX[] = "Linie ";
    if (text == NULL || strncmp(text, PFX, sizeof(PFX) - 1) != 0) {
        return text;
    }
    // "Linie U1: ..." -> "...": a line name (no spaces) right before the colon.
    const char *p = text + sizeof(PFX) - 1;
    const char *name = p;
    while (*p && *p != ':' && *p != ' ' && p - name < 8) {
        p++;
    }
    if (p == name || *p != ':') {
        return text;
    }
    p++;
    while (*p == ' ') {
        p++;
    }
    return *p ? p : text;
}

void board_alert_append(char *alert, size_t cap, const char *text)
{
    static const char SEP[] = "  +++  ";
    if (cap == 0 || text == NULL || text[0] == '\0' || strstr(alert, text) != NULL) {
        return;
    }
    const size_t len = strlen(alert);
    const size_t sep = len > 0 ? sizeof(SEP) - 1 : 0;
    if (len + sep >= cap - 1) {
        return;  // no room for the separator and at least one character
    }
    // How much of text fits, without cutting a UTF-8 sequence in half.
    size_t k = strlen(text);
    if (len + sep + k > cap - 1) {
        k = cap - 1 - len - sep;
        while (k > 0 && ((unsigned char)text[k] & 0xC0) == 0x80) {
            k--;
        }
        if (k == 0) {
            return;
        }
    }
    memcpy(alert + len, SEP, sep);
    memcpy(alert + len + sep, text, k);
    alert[len + sep + k] = '\0';
}

void board_dir_clear(board_dir_data_t *d)
{
    memset(d, 0, sizeof(*d));
}

static void copy_str(char *dst, size_t size, const char *src)
{
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    strncpy(dst, src, size - 1);
    dst[size - 1] = '\0';
}

board_dep_t *board_dir_add(board_dir_data_t *d, int64_t when, bool realtime, const char *line, const char *dest,
                           int barrier_free)
{
    int pos = d->count;
    while (pos > 0 && d->deps[pos - 1].when > when) {
        pos--;
    }
    if (pos >= BOARD_MAX_DEPS) {
        return NULL;  // later than everything we keep
    }
    const int last = d->count < BOARD_MAX_DEPS ? d->count : BOARD_MAX_DEPS - 1;
    memmove(&d->deps[pos + 1], &d->deps[pos], (size_t)(last - pos) * sizeof(d->deps[0]));
    d->deps[pos].when = when;
    d->deps[pos].realtime = realtime;
    copy_str(d->deps[pos].line, sizeof(d->deps[pos].line), line);
    copy_str(d->deps[pos].dest, sizeof(d->deps[pos].dest), dest);
    d->deps[pos].barrier_free = (int8_t)(barrier_free > 0 ? 1 : (barrier_free == 0 ? 0 : -1));
    d->deps[pos].vehicle = 0;
    d->deps[pos].delay = 0;
    d->deps[pos].cancelled = false;
    if (d->count < BOARD_MAX_DEPS) {
        d->count++;
    }
    return &d->deps[pos];
}

int board_dir_append_later(board_dir_data_t *d, const board_dir_data_t *extra, int64_t now)
{
    const int64_t after = d->count > 0 ? d->deps[d->count - 1].when + 60 : now;
    int added = 0;
    for (int i = 0; i < extra->count; i++) {
        const board_dep_t *e = &extra->deps[i];
        if (e->when > after) {
            board_dep_t *dep = board_dir_add(d, e->when, e->realtime, e->line, e->dest, e->barrier_free);
            if (dep) {
                dep->vehicle = e->vehicle;
                dep->delay = e->delay;
                dep->cancelled = e->cancelled;
                added++;
            }
        }
    }
    return added;
}

int board_dir_keep_vehicles(board_dir_data_t *d, const board_dir_data_t *old)
{
    int filled = 0;
    for (int i = 0; i < d->count; i++) {
        board_dep_t *dep = &d->deps[i];
        if (dep->vehicle != 0) {
            continue;
        }
        const int64_t planned = dep->when - (int64_t)dep->delay * 60;
        for (int j = 0; j < old->count; j++) {
            const board_dep_t *o = &old->deps[j];
            const int64_t diff = planned - (o->when - (int64_t)o->delay * 60);
            if (o->vehicle != 0 && diff >= -60 && diff <= 60 && strcmp(o->line, dep->line) == 0) {
                dep->vehicle = o->vehicle;
                filled++;
                break;
            }
        }
    }
    return filled;
}

int board_next(const board_dir_data_t *d, int64_t now, int min_minutes,
               int out_minutes[], bool out_realtime[], int max_out)
{
    int n = 0;
    for (int i = 0; i < d->count && n < max_out; i++) {
        const int64_t delta = d->deps[i].when - now;
        if (delta < (int64_t)min_minutes * 60 || d->deps[i].cancelled) {
            continue;
        }
        out_minutes[n] = (int)(delta / 60);
        out_realtime[n] = d->deps[i].realtime;
        n++;
    }
    return n;
}

int board_next_deps_prefix(const board_dir_data_t *d, int64_t now, int min_minutes, const char *prefix,
                           const board_dep_t *out[], int max_out)
{
    const size_t plen = prefix ? strlen(prefix) : 0;
    int n = 0;
    for (int i = 0; i < d->count && n < max_out; i++) {
        if (d->deps[i].when - now < (int64_t)min_minutes * 60 || d->deps[i].cancelled) {
            continue;  // cancelled trains only in the detail view (board_detail_deps)
        }
        if (plen && strncmp(d->deps[i].line, prefix, plen) != 0) {
            continue;
        }
        out[n++] = &d->deps[i];
    }
    return n;
}

int board_detail_deps(const board_dir_data_t *d, int64_t now, const board_dep_t *out[], int max_out)
{
    int n = 0;
    for (int i = 0; i < d->count && n < max_out; i++) {
        if (d->deps[i].when >= now) {
            out[n++] = &d->deps[i];
        }
    }
    return n;
}

int board_next_deps(const board_dir_data_t *d, int64_t now, int min_minutes,
                    const board_dep_t *out[], int max_out)
{
    return board_next_deps_prefix(d, now, min_minutes, NULL, out, max_out);
}

bool board_dep_to_airport(const board_dep_t *d, const char *airport_lines)
{
    return (airport_lines && board_product_matches(d->line, airport_lines)) || strstr(d->dest, "Flughafen") != NULL;
}

bool board_product_matches(const char *product, const char *list)
{
    const char *p = list;
    while (p && *p) {
        const char *bar = strchr(p, '|');
        const size_t len = bar ? (size_t)(bar - p) : strlen(p);
        if (len && strncmp(product, p, len) == 0) {
            return true;
        }
        p = bar ? bar + 1 : NULL;
    }
    return false;
}

void board_short_line(const char *product, char *out, size_t out_size)
{
    size_t o = 0;
    for (const char *p = product; *p && o + 1 < out_size; p++) {
        if (*p != ' ') {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
}
