#pragma once

#include <stdbool.h>
#include <stdint.h>

/**
 * Parse an HTTP Date header (RFC 7231 IMF-fixdate, always UTC), e.g.
 * "Sun, 29 Nov 2026 18:37:00 GMT", into Unix seconds. False if malformed or before 2020.
 */
bool http_date_parse(const char *s, int64_t *utc);
