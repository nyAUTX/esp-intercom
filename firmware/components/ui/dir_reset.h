#pragma once
// How long a direction chosen by tapping a departure row is kept before the row goes back to
// its default direction. Plain C, tested on the host.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DIR_RESET_NEVER   0    // kept until the row is tapped again
#define DIR_RESET_MIN     5    // minutes
#define DIR_RESET_MAX     120
#define DIR_RESET_STEP    5
#define DIR_RESET_DEFAULT 30

/** Nearest valid setting in minutes (DIR_RESET_MIN..MAX in steps of DIR_RESET_STEP). */
int dir_reset_clamp(int minutes);

/** Time to go back to the default direction? elapsed_s = seconds since the tap. */
bool dir_reset_due(int64_t elapsed_s, int minutes);

/**
 * Direction to hold after a tap on a row that shows direction `shown` (0/1): the other one, or
 * -1 = none (follow the default direction `base`). -1 only with DIR_RESET_NEVER, when the tap
 * leads back to the default: held forever, the row could never switch on its own again.
 */
int dir_reset_tap(int shown, int base, int minutes);

/** Help text: "Gegenrichtung (für 30 Minuten)" / "Gegenrichtung (bis zum nächsten Antippen)". */
void dir_reset_help(char *out, size_t size, int minutes);
