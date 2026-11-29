#pragma once

// Self-update from the latest GitHub release (see .github/workflows/firmware.yml).
//
// A background task opens github.com/<CONFIG_INTERCOM_OTA_REPO>/releases/latest/download/
// esp_intercom.bin and reads only the image header. If its version (the release tag, vX.Y.Z)
// is newer than the running firmware, it keeps downloading into the other OTA slot and
// restarts; otherwise it aborts the download. No GitHub API, so no API rate limit.
// The bootloader boots the new image once; it becomes permanent only after it has reached GitHub over the network (proves
// Wi-Fi and TLS still work, so it can update itself again). If it crashes or never gets
// there, the bootloader goes back to the previous firmware.
//
// Automatic updates only replace release builds. A development build (flashed over USB,
// version from `git describe` like "v0.2.0-3-gabc1234-dirty") is left alone until an update
// is started by hand (ota_check_now(true)).

#include <stdbool.h>

typedef enum {
    OTA_STATE_IDLE,         // not checked yet
    OTA_STATE_CHECKING,
    OTA_STATE_UP_TO_DATE,
    OTA_STATE_AVAILABLE,    // newer release found, not installed (development build or automatic off)
    OTA_STATE_DOWNLOADING,
    OTA_STATE_FAILED,
} ota_state_t;

typedef struct {
    ota_state_t state;
    char latest[32];        // latest release tag ("" until checked)
    int progress;           // download progress in percent
} ota_status_t;

/** Mark a freshly updated image as pending (rollback timer) and start the update task. */
void ota_start(void);

/** Check now (from any task). install = also install it on a development build. */
void ota_check_now(bool install);

/** Snapshot of the update state (thread-safe). */
ota_status_t ota_get_status(void);

/** Automatic installs on/off (saved in NVS, default on). Off: still checks, installs only by hand. */
bool ota_auto_enabled(void);
void ota_set_auto(bool on);

/** Version of the running firmware ("v0.2.0" for release builds). */
const char *ota_running_version(void);

// ---- version helpers (ota_version.c, host-testable) ----

/** Parse "v1.2.3" / "1.2.3" exactly (nothing after it). Returns false otherwise. */
bool ota_parse_release(const char *s, int v[3]);

/** Parse the leading "vX.Y.Z" of any version string, e.g. of "v1.2.3-4-gabc-dirty". */
bool ota_parse_prefix(const char *s, int v[3]);

/**
 * Should `latest` (a release tag) replace `running`? Release build: only if newer.
 * Development build: only if `force`, and then if not older than its base version.
 */
bool ota_should_update(const char *running, const char *latest, bool force);
