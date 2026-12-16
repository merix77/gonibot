#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

typedef enum {
    WIFI_MGR_SETUP = 0,     /* SoftAP 설정 모드 */
    WIFI_MGR_CONNECTING = 1,
    WIFI_MGR_CONNECTED = 2,
} wifi_mgr_state_t;

void wifi_mgr_start(void);

wifi_mgr_state_t wifi_mgr_state(void);
bool wifi_mgr_ap_active(void);
const char *wifi_mgr_ip(void);
const char *wifi_mgr_ssid(void);
int wifi_mgr_rssi(void);
bool wifi_mgr_have_creds(void);

esp_err_t wifi_mgr_save_creds(const char *ssid, const char *pass);
esp_err_t wifi_mgr_scan_json(char *out, size_t out_len);
