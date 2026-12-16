/*
 * 고니봇 v0.2.0 펌웨어 메인
 *  - 탁상시계 모드(작은 눈 + 큰 시계 + 날짜 + 공릉동 날씨) ↔ 큰 눈 모드
 *  - KST 시각(SNTP + NVS에 마지막 시각 저장)
 *  - 멀티 Wi-Fi 3슬롯(집·가게·핫스팟) / SoftAP 설정 모드
 *  - 로컬 웹(표정·모드 테스트, .bin 업로드 OTA, GitHub 원클릭 OTA)
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs_flash.h"

#include "bsp/esp-bsp.h"

#include "app_config.h"
#include "deskclock.h"
#include "eye.h"
#include "power.h"
#include "timesync.h"
#include "ui.h"
#include "weather.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "gonibot";

static bool s_was_connected = false;

static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    power_info_t p;
    memset(&p, 0, sizeof(p));
    p.percent = -1;
    if (power_read(&p) == ESP_OK) {
        ui_set_battery(p.percent, p.charging);
    }

    const int state = (int)wifi_mgr_state();
    ui_set_link(state);
    ui_set_ip(wifi_mgr_ip());

    /* Wi-Fi가 처음 붙는 순간에만 SNTP를 건드린다 (이후엔 주기 재동기화에 맡김) */
    if (state == 2 && !s_was_connected) {
        s_was_connected = true;
        timesync_start();
    }

    deskclock_tick();
    timesync_save_throttled();
}

void app_main(void)
{
    ESP_LOGI(TAG, "================================");
    ESP_LOGI(TAG, " 고니봇 펌웨어 v%s", FW_VERSION);
    ESP_LOGI(TAG, " 보드: Waveshare ESP32-S3-Touch-AMOLED-2.16 (480x480)");
    ESP_LOGI(TAG, " 모드: 탁상시계(작은 눈) + 큰 눈, Wi-Fi 3슬롯");
    ESP_LOGI(TAG, "================================");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* 전원을 뽑았다 꽂아도 대략 맞는 시각에서 시작 (이후 SNTP가 정확히 맞춤) */
    timesync_restore();

    power_init();

    bsp_display_start();
    /* BSP의 bsp_display_lock()은 esp_err_t(0=성공)를 bool로 선언해 성공이 false로 보인다.
       ui_lock()은 0=성공으로 판정한다. (portMAX_DELAY라 실패하지 않는다) */
    if (ui_lock(UINT32_MAX)) {
        ui_init();
        lv_timer_create(status_timer_cb, 1000, NULL);
        ui_unlock();
    } else {
        ESP_LOGE(TAG, "LVGL 락 획득 실패 — 화면 초기화를 건너뜁니다");
    }

    wifi_mgr_start();
    timesync_start();
    weather_start();
    web_server_start();

    ESP_LOGI(TAG, "준비 완료 (v%s)", FW_VERSION);
}
