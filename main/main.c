/*
 * 고니봇 1차 펌웨어 메인
 *  - 480x480 AMOLED 눈 애니메이션 + 상단 상태바
 *  - Wi-Fi(STA) / SoftAP 설정 모드
 *  - 로컬 웹(표정 테스트, .bin 업로드 OTA, GitHub 원클릭 OTA)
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
#include "eye.h"
#include "power.h"
#include "ui.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "gonibot";

static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    power_info_t p;
    memset(&p, 0, sizeof(p));
    p.percent = -1;
    if (power_read(&p) == ESP_OK) {
        ui_set_battery(p.percent, p.charging);
    }
    ui_set_link((int)wifi_mgr_state());
    ui_set_ip(wifi_mgr_ip());
}

void app_main(void)
{
    ESP_LOGI(TAG, "================================");
    ESP_LOGI(TAG, " 고니봇 1차 펌웨어 v%s", FW_VERSION);
    ESP_LOGI(TAG, " 보드: Waveshare ESP32-S3-Touch-AMOLED-2.16 (480x480)");
    ESP_LOGI(TAG, "================================");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    power_init();

    bsp_display_start();
    bsp_display_lock(-1);
    ui_init();
    lv_timer_create(status_timer_cb, 1000, NULL);
    bsp_display_unlock();

    wifi_mgr_start();
    web_server_start();

    ESP_LOGI(TAG, "준비 완료 (v%s)", FW_VERSION);
}
