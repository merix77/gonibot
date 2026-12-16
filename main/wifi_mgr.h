#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define WIFI_MAX_SLOTS 3

typedef enum {
    WIFI_MGR_SETUP = 0,     /* SoftAP 설정 모드 */
    WIFI_MGR_CONNECTING = 1,
    WIFI_MGR_CONNECTED = 2,
} wifi_mgr_state_t;

void wifi_mgr_start(void);

wifi_mgr_state_t wifi_mgr_state(void);
bool wifi_mgr_ap_active(void);
const char *wifi_mgr_ip(void);
const char *wifi_mgr_ssid(void);   /* 지금 연결된(또는 시도 중인) 슬롯의 SSID */
int wifi_mgr_rssi(void);
bool wifi_mgr_have_creds(void);

/* 슬롯(0~2) 관리: 집 / 가게 / 핫스팟 */
int wifi_mgr_slot_count(void);
const char *wifi_mgr_slot_ssid(int slot);   /* 비어 있으면 "" */
bool wifi_mgr_slot_present(int slot);
int wifi_mgr_active_slot(void);             /* -1 = 없음 */

esp_err_t wifi_mgr_slot_set(int slot, const char *ssid, const char *pass);
esp_err_t wifi_mgr_slot_clear(int slot);

/* 저장된 슬롯으로 즉시 연결 시도 (재부팅 없이) */
esp_err_t wifi_mgr_connect_slot(int slot);

esp_err_t wifi_mgr_scan_json(char *out, size_t out_len);
