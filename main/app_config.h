#pragma once

/* 빌드 시 CMake가 VERSION 파일에서 주입한다. (fallback) */
#ifndef FW_VERSION
#define FW_VERSION "0.1.0"
#endif

#define FW_NAME "고니봇"

/* Wi-Fi 설정용 SoftAP */
#define AP_SSID     "GoniBot-Setup"
#define AP_IP       "192.168.4.1"
#define AP_PASSWORD "gonibot1234"

/* GitHub 저장소 (원클릭 OTA용, 공개 저장소) */
#define GH_OWNER      "merix77"
#define GH_REPO       "gonibot"
#define GH_LATEST_API "https://api.github.com/repos/merix77/gonibot/releases/latest"
#define GH_OTA_URL    "https://github.com/merix77/gonibot/releases/latest/download/gonibot-app.bin"

/* NVS — Wi-Fi는 최대 3슬롯(s0_ssid/s0_pass … s2_ssid/s2_pass) */
#define NVS_NAMESPACE "gonibot"
#define NVS_KEY_SSID  "ssid"   /* v0.1.0 단일 슬롯: 슬롯 0으로 자동 이전 */
#define NVS_KEY_PASS  "pass"
#define NVS_KEY_TIME  "epoch"  /* 마지막 시각 (전원 재투입 시 복원) */

/* 표시 문자열 */
#define TEXT_WIFI_OK    "Wi-Fi"
#define TEXT_WIFI_SETUP "SETUP"
