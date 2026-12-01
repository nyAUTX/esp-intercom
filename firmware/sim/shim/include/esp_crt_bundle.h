#pragma once
// TLS certificates come from Windows (WinHTTP); this only has to exist.
#include "esp_err.h"

esp_err_t esp_crt_bundle_attach(void *conf);
