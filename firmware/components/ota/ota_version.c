#include <stdio.h>
#include <string.h>
#include "ota.h"

static bool parse(const char *s, int v[3], bool exact)
{
    if (s == NULL) {
        return false;
    }
    if (*s == 'v' || *s == 'V') {
        s++;
    }
    int n = 0;
    if (sscanf(s, "%d.%d.%d%n", &v[0], &v[1], &v[2], &n) != 3 || v[0] < 0 || v[1] < 0 || v[2] < 0) {
        return false;
    }
    return !exact || s[n] == '\0';
}

bool ota_parse_release(const char *s, int v[3])
{
    return parse(s, v, true);
}

bool ota_parse_prefix(const char *s, int v[3])
{
    return parse(s, v, false);
}

static int compare(const int a[3], const int b[3])
{
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

bool ota_should_update(const char *running, const char *latest, bool force)
{
    int l[3], r[3];
    if (!ota_parse_release(latest, l)) {
        return false;  // only proper release tags
    }
    if (ota_parse_release(running, r)) {
        return compare(l, r) > 0;
    }
    // Development build: never automatically. By hand: anything not older than its base tag
    // (no tag in its history at all: any release).
    if (!force) {
        return false;
    }
    return !ota_parse_prefix(running, r) || compare(l, r) >= 0;
}
