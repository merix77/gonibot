/*
 * 고니봇 v2.0.0 — 내 방 전용 클린 리빌드 펌웨어 메인
 *  - 탁상시계(184px 초대형 시계 + 날짜 + 공릉동 날씨 + 모션 반응 바) 한 화면
 *  - Wi-Fi CSI 모션·수면·기상 감지(csi_motion) + 아침 브리핑 1회 자동 낭독 + ntfy 알림(brief_player·ntfy_rx)
 *  - 자동 회전(QMI8658), 집 Wi-Fi 3슬롯(NVS 보존), GitHub OTA, 고속 2탭 웹(gzip·ETag·/api/state)
 *  - 아리(음성·LLM·STT·TTS·알람·타이머)와 부가 모듈은 제거됐다.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "bsp/esp-bsp.h"

#include "app_config.h"
#include "autorot.h"
#include "brief_player.h"
#include "csi_motion.h"
#include "deskclock.h"
#include "ntfy_rx.h"
#include "power.h"
#include "sd_store.h"
#include "screen_rot.h"
#include "status_client.h"
#include "timesync.h"
#include "ui.h"
#include "weather.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "gonibot";

const char *boot_reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:
        return "POWERON";
    case ESP_RST_EXT:
        return "EXT_PIN";
    case ESP_RST_SW:
        return "SW_RESET";
    case ESP_RST_PANIC:
        return "PANIC";
    case ESP_RST_INT_WDT:
        return "INT_WDT";
    case ESP_RST_TASK_WDT:
        return "TASK_WDT";
    case ESP_RST_WDT:
        return "WDT";
    case ESP_RST_DEEPSLEEP:
        return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:
        return "BROWNOUT";
    case ESP_RST_SDIO:
        return "SDIO";
    case ESP_RST_USB:
        return "USB";
    case ESP_RST_JTAG:
        return "JTAG";
    default:
        return "UNKNOWN";
    }
}

static bool s_was_connected = false;

/* ---------- 1초 타이머 (LVGL 태스크) ---------- */
static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    power_info_t p;
    memset(&p, 0, sizeof(p));
    p.percent = -1;
    if (power_read(&p) == ESP_OK) {
        ui_set_battery(p.percent, p.charging, p.vbus);
    }

    const int state = (int)wifi_mgr_state();
    ui_set_link(state);
    ui_set_ip(wifi_mgr_ip());

    if (state == 2) {
        if (!s_was_connected) {
            s_was_connected = true;
            ESP_LOGI(TAG, "Wi-Fi 연결됨 → SNTP 시각 재요청");
            sd_log("WIFI", "연결됨 SSID=%s IP=%s RSSI=%d", wifi_mgr_ssid(), wifi_mgr_ip(), wifi_mgr_rssi());
        }
        if (!timesync_valid()) {
            timesync_kick();
        }
    } else {
        s_was_connected = false;
    }

    deskclock_tick();
    ui_night_mode_tick(); /* 자동 야간(23~07시)·수면 밝기·부스트 만료 반영 */
    timesync_save_throttled();
}

/* ---------- 물리 버튼: +/KEY(GPIO18) · BOOT/-(GPIO0) 볼륨, PWR(GPIO16) 재생 중단 ---------- */
typedef struct {
    gpio_num_t pin;
    const char *name;
    int pressed_level;
    bool is_pwr;
    int stable;
    int last;
    TickType_t last_change;
    TickType_t pressed_at;
    bool long_fired;
} btn_t;

static bool playback_active_now(void)
{
    const bp_state_t st = brief_player_state();
    return ui_popup_active() || brief_player_is_busy() || st == BP_ALERT || st == BP_BRIEF || st == BP_DING;
}

static void stop_playback_from_button(const char *src)
{
    if (!playback_active_now()) {
        return; /* 재생 중인 알림·브리핑이 없으면 아무것도 안 한다 (백색소음은 유지) */
    }
    brief_player_abort();
    ui_popup_dismiss();
    sd_log("BOOT", "버튼 %s → 재생 중단·시계 복귀", src);
    ESP_LOGI(TAG, "버튼 %s → 재생 중단·시계 복귀", src);
}

static void volume_step(int delta)
{
    if (playback_active_now()) {
        stop_playback_from_button((delta > 0) ? "+/KEY" : "BOOT/-");
        return;
    }
    int v = brief_player_volume_get() + delta;
    if (v < 0) {
        v = 0;
    }
    if (v > 100) {
        v = 100;
    }
    brief_player_volume_set(v);
    ui_show_volume_osd(v);
    ESP_LOGI(TAG, "볼륨 %d%%", v);
}

static void key_task(void *arg)
{
    (void)arg;
    btn_t btns[3] = {
        {.pin = (gpio_num_t)BTN_VOL_PLUS_GPIO, .name = "+/KEY(GPIO18)", .pressed_level = 0, .is_pwr = false},
        {.pin = (gpio_num_t)BTN_VOL_MINUS_GPIO, .name = "BOOT/-(GPIO0)", .pressed_level = 0, .is_pwr = false},
        {.pin = (gpio_num_t)BTN_PWR_GPIO, .name = "PWR(GPIO16)", .pressed_level = 1, .is_pwr = true},
    };
    gpio_config_t io;
    memset(&io, 0, sizeof(io));
    io.pin_bit_mask = (1ULL << BTN_VOL_PLUS_GPIO) | (1ULL << BTN_VOL_MINUS_GPIO);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGW(TAG, "물리 볼륨 버튼 설정 실패");
        vTaskDelete(NULL);
        return;
    }
    gpio_config_t io_pwr;
    memset(&io_pwr, 0, sizeof(io_pwr));
    io_pwr.pin_bit_mask = (1ULL << BTN_PWR_GPIO);
    io_pwr.mode = GPIO_MODE_INPUT;
    io_pwr.pull_up_en = GPIO_PULLUP_DISABLE;
    io_pwr.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_pwr.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&io_pwr) != ESP_OK) {
        ESP_LOGW(TAG, "PWR 버튼 설정 실패 — AXP2101 PKEY 비트만 사용");
        btns[2].pin = GPIO_NUM_NC;
    }
    power_pwr_short_press_clear();

    TickType_t now = xTaskGetTickCount();
    for (int i = 0; i < 3; i++) {
        if (btns[i].pin == GPIO_NUM_NC) {
            btns[i].stable = 0;
            btns[i].last = 0;
        } else {
            btns[i].last = gpio_get_level(btns[i].pin) ? 1 : 0;
            btns[i].stable = btns[i].last;
        }
        btns[i].last_change = now;
        btns[i].pressed_at = now;
    }
    TickType_t pwr_last_action = 0;
    uint32_t pwr_poll_cnt = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(BTN_POLL_MS));
        now = xTaskGetTickCount();
        for (int i = 0; i < 3; i++) {
            btn_t *b = &btns[i];
            if (b->pin == GPIO_NUM_NC) {
                continue;
            }
            const int lvl = gpio_get_level(b->pin) ? 1 : 0;
            if (lvl != b->last) {
                b->last = lvl;
                b->last_change = now;
            } else if (lvl != b->stable && (now - b->last_change) >= pdMS_TO_TICKS(BTN_DEBOUNCE_MS)) {
                b->stable = lvl;
                if (b->stable == b->pressed_level) {
                    b->pressed_at = now;
                    b->long_fired = false;
                } else if (b->is_pwr) {
                    const TickType_t held = now - b->pressed_at;
                    if (!b->long_fired && held < pdMS_TO_TICKS(BTN_PWR_SHORT_MAX_MS)) {
                        if (pwr_last_action == 0 || (now - pwr_last_action) >= pdMS_TO_TICKS(PWR_DEDUPE_MS)) {
                            pwr_last_action = now;
                            stop_playback_from_button("PWR");
                        }
                    }
                } else if (!b->long_fired && (now - b->pressed_at) < pdMS_TO_TICKS(1000)) {
                    volume_step((i == 0) ? BTN_VOL_STEP : -BTN_VOL_STEP);
                }
            }
            /* +/KEY 길게(1초): 재생 중단 */
            if (i == 0 && b->stable == b->pressed_level && !b->long_fired &&
                (now - b->pressed_at) >= pdMS_TO_TICKS(1000)) {
                b->long_fired = true;
                stop_playback_from_button("+/KEY long");
            }
        }
        if (++pwr_poll_cnt >= 15) { /* 약 300ms마다 AXP2101 PKEY short IRQ 확인 */
            pwr_poll_cnt = 0;
            if (power_pwr_short_press_take()) {
                if (pwr_last_action == 0 || (now - pwr_last_action) >= pdMS_TO_TICKS(PWR_DEDUPE_MS)) {
                    pwr_last_action = now;
                    stop_playback_from_button("AXP2101 PKEY short");
                }
            }
        }
    }
}

void app_main(void)
{
    const esp_reset_reason_t rr = esp_reset_reason();
    ESP_LOGI(TAG, "================================");
    ESP_LOGI(TAG, " 고니봇 펌웨어 v%s (v2.0.0 내 방 전용 클린 리빌드)", FW_VERSION);
    ESP_LOGI(TAG, " 보드: Waveshare ESP32-S3-Touch-AMOLED-2.16 (480x480)");
    ESP_LOGI(TAG, " 기능: 탁상시계 · Wi-Fi CSI 모션/수면/기상 · 아침 브리핑 · ntfy 알림 · 2탭 고속 웹");
    ESP_LOGI(TAG, " 리셋 원인: %s (%d)", boot_reset_reason_name(rr), (int)rr);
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

    lv_display_t *disp = bsp_display_start();
    if (disp != NULL && ui_lock(UINT32_MAX)) {
        screen_rot_init(disp);
        ui_init();
        lv_timer_create(status_timer_cb, 1000, NULL);
        ui_unlock();
    } else {
        ESP_LOGE(TAG, "LVGL 락 획득 실패 — 화면 초기화를 건너뜁니다");
    }

    /* v2.0.0: 예전엔 voice_init()이 마운트한 SD카드를 main.c가 직접 마운트한다.
     *  wifi_mgr·csi·brief 가 부팅 직후부터 [WIFI]/[BOOT] 로그를 SD에 남길 수 있게 먼저 준비한다. */
    sd_store_init();
    sd_log("BOOT", "v%s 부팅 reset=%s(%d) free_int=%uKB psram=%uKB sd=%s", FW_VERSION, boot_reset_reason_name(rr),
           (int)rr, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), sd_store_ready() ? "ok" : "없음");

    wifi_mgr_start();
    timesync_start();
    weather_start();
    status_client_start();
    web_server_start();

    csi_motion_init();
    brief_player_init();
    ntfy_rx_init();
    autorot_start();
    xTaskCreate(key_task, "keys", 4096, NULL, 2, NULL);

    sd_log("BOOT", "준비 완료 v%s · 리셋 원인 %s(%d)", FW_VERSION, boot_reset_reason_name(rr), (int)rr);
    ESP_LOGI(TAG, "준비 완료 (v%s)", FW_VERSION);
}
