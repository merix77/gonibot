#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    OTA_GH_IDLE = 0,
    OTA_GH_CHECKING,
    OTA_GH_DOWNLOADING,
    OTA_GH_UPTODATE,
    OTA_GH_ERROR,
    OTA_GH_DONE,
} ota_gh_state_t;

/* GitHub Releases 최신 버전 확인 → 필요하면 내려받아 OTA 후 재부팅 (백그라운드) */
esp_err_t ota_github_start(void);

ota_gh_state_t ota_github_state(void);
int ota_github_percent(void);
const char *ota_github_message(void);
const char *ota_github_latest(void);
