/*
 * 고니봇 v2.0.2 — 내 방 전용 클린 리빌드 펌웨어 메인 (안정화 빌드)
 *  - 탁상시계(184px 초대형 시계 + 날짜 + 공릉동 날씨 + 모션 반응 바) 한 화면
 *  - Wi-Fi CSI 모션·수면·기상 감지(csi_motion) + 아침 브리핑 1회 자동 낭독 + ntfy 알림(brief_player·ntfy_rx)
 *  - 자동 회전(QMI8658), 집 Wi-Fi 3슬롯(NVS 보존), GitHub OTA, 고속 2탭 웹(gzip·ETag·/api/state)
 *  - v2.0.2: status·ntfy·csi 태스크 스택을 PSRAM 으로 (NVS/플래시 쓰기 없음 확인, 실패 시 내부 SRAM 폴백) — 내부 SRAM ~30KB 확보.
 *            부팅·15초 유효 처리·지연 시작 로그에 내부 SRAM 여유/최대 연속 블록(free_int·int_max)을 남긴다.
 *  - v2.0.1: 자동 롤백(15초 안정 구동 후 esp_ota_mark_app_valid_cancel_rollback 1회) · CSI 15초 지연 시작 ·
 *            brief_player·ntfy_rx 는 Wi-Fi 연결 후 5초 뒤 지연 시작(부팅 피크 메모리 경합 완화)
 *  - v2.0.6: 지연 초기화(brief_player_init) 직후 부팅/재부팅 완료 딩동 1회(brief_player_play_boot_ding).
 *  - 아리(음성·LLM·STT·TTS·알람·타이머)와 부가 모듈은 제거됐다.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "bsp/esp-bsp.h"

#include "app_config.h"
#include "autorot.h"
#include "away_alert.h"
#include "brief_player.h"
#include "csi_motion.h"
#include "deskclock.h"
#include "ntfy_rx.h"
#include "power.h"
#include "sd_store.h"
#include "screen_rot.h"
#include "sleep_rec.h"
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
static int s_stable_ticks = 0;
static bool s_app_valid_marked = false;

/* ---------- 1초 타이머 (LVGL 태스크) ---------- */
static void status_timer_cb(lv_timer_t *t)
{
    (void)t;

    /* v2.0.1: 자동 롤백 해제 — 화면·타이머·웹·태스크가 15초 이상 안정적으로 돌아간 뒤 딱 1회만
     * 앱 이미지를 유효 처리한다. 그 전에 재부팅·패닉이 나면 부트로더가 이전 정상 버전으로 되돌린다. */
    if (!s_app_valid_marked) {
        s_stable_ticks++;
        if (s_stable_ticks >= 15) {
            s_app_valid_marked = true;
            const esp_err_t oe = esp_ota_mark_app_valid_cancel_rollback();
            const unsigned int_kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
            const unsigned int_max_kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
            const unsigned ps_kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
            ESP_LOGI(TAG, "OTA 앱 유효 처리 (자동 롤백 해제) %s · 내부 SRAM 여유 %uKB (최대 블록 %uKB) / PSRAM %uKB",
                     esp_err_to_name(oe), int_kb, int_max_kb, ps_kb);
            sd_log("BOOT", "OTA 앱 유효 처리 %s (15초 안정) free_int=%uKB int_max=%uKB psram=%uKB", esp_err_to_name(oe), int_kb,
                   int_max_kb, ps_kb);
        }
    }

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
    /* v2.0.11: 옆 버튼(PWR·+/KEY long·AXP2101 PKEY) 입력 → 수면 중/아침이면 10초 기본 밝기(최소 70%) 부스트 */
    ui_touch_boost(TOUCH_BOOST_MS);
    if (!playback_active_now()) {
        return; /* 재생 중인 알림·브리핑이 없으면 아무것도 안 한다 (잠꼬대 녹음은 버튼과 무관) */
    }
    brief_player_abort();
    ui_popup_dismiss();
    sd_log("BOOT", "버튼 %s → 재생 중단·시계 복귀", src);
    ESP_LOGI(TAG, "버튼 %s → 재생 중단·시계 복귀", src);
}

static void volume_step(int delta)
{
    /* v2.0.11: 옆 버튼(+/-) 입력 → 수면 중/아침이면 10초 기본 밝기(최소 70%) 부스트 */
    ui_touch_boost(TOUCH_BOOST_MS);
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

/* ---------- Wi-Fi 연결 후 5초 지연 시작 (부팅 피크 메모리 경합 완화) ----------
 * v2.0.1: brief_player(16KB 내부 SRAM)·ntfy(10KB, v2.0.2 PSRAM) 를 부팅 직후 한꺼번에 잡지 않는다.
 * Wi-Fi 가 붙고 5초 뒤(연결이 없으면 최대 20초 + 5초 뒤)에 시작한다. 그동안에도 웹 UI/
 * GoniBot-Setup AP(192.168.4.1) 는 httpd 가 app_main 에서 이미 띄웠으므로 바로 살아 있다. */
static void deferred_start_task(void *arg)
{
    (void)arg;
    int waited_ms = 0;
    while (wifi_mgr_state() != WIFI_MGR_CONNECTED && waited_ms < 20000) {
        vTaskDelay(pdMS_TO_TICKS(500));
        waited_ms += 500;
    }
    vTaskDelay(pdMS_TO_TICKS(5000));
    ESP_LOGI(TAG, "지연 시작: brief_player·ntfy_rx (대기 %dms, 내부 SRAM 여유 %uKB 최대 %uKB / PSRAM %uKB)", waited_ms + 5000,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    sd_log("BOOT", "지연 시작 brief/ntfy (Wi-Fi %d · %dms 뒤) free_int=%uKB int_max=%uKB",
           (wifi_mgr_state() == WIFI_MGR_CONNECTED) ? 1 : 0, waited_ms + 5000,
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    brief_player_init();
    brief_player_play_boot_ding(); /* v2.0.6: 부팅/재부팅 완료 딩동 1회 (지연 초기화 직후) */
    sleep_rec_init();              /* v2.0.7: 잠꼬대 자동 녹음 태스크 (PSRAM 스택 · Wi-Fi/브리핑 준비 뒤) */
    ntfy_rx_init();
    ESP_LOGI(TAG, "지연 시작 완료 — 내부 SRAM 여유 %uKB (최대 블록 %uKB) / PSRAM %uKB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    sd_log("BOOT", "지연 시작 완료 free_int=%uKB int_max=%uKB psram=%uKB",
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    vTaskDelete(NULL);
}

void app_main(void)
{
    const esp_reset_reason_t rr = esp_reset_reason();
    ESP_LOGI(TAG, "================================");
    ESP_LOGI(TAG, " 고니봇 펌웨어 v%s (v2.0.2 안정화 — 내부 SRAM 확보 · 직접 .bin 업로드 · 상단 여백)", FW_VERSION);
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
    sd_log("BOOT", "v%s 부팅 reset=%s(%d) free_int=%uKB int_max=%uKB psram=%uKB sd=%s", FW_VERSION, boot_reset_reason_name(rr),
           (int)rr, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), sd_store_ready() ? "ok" : "없음");

    wifi_mgr_start();
    timesync_start();
    weather_start();
    status_client_start();
    web_server_start();

    /* v2.0.2: status·ntfy·csi 태스크는 PSRAM 스택(실패 시 내부 SRAM 폴백) — 내부 SRAM 여유 확보.
     *  brief audio_task(16KB)는 v2.0.21부터 PSRAM 스택(재생 날짜 SD 이전으로 NVS 호출 제거). */
    csi_motion_init();
    away_alert_init(); /* v2.0.15: 외출(빈 방) 침입 알림 전용 태스크 (PSRAM 스택 · NVS 읽기만, HTTPS 는 awake 태스크 안에서만) */
    /* v2.0.1: brief_player·ntfy_rx 는 Wi-Fi 연결 + 5초 뒤에 시작 (부팅 피크 SRAM 경합 완화) */
    if (xTaskCreate(deferred_start_task, "deferred", 4096, NULL, 2, NULL) != pdPASS) {
        ESP_LOGW(TAG, "지연 시작 태스크 생성 실패 — 바로 시작");
        brief_player_init();
        brief_player_play_boot_ding(); /* v2.0.6: 폴백 경로에서도 부팅 완료 딩동 1회 */
        sleep_rec_init();              /* v2.0.7: 폴백 경로에서도 잠꼬대 녹음 태스크 시작 */
        ntfy_rx_init();
    }
    autorot_start();
    xTaskCreate(key_task, "keys", 4096, NULL, 2, NULL);

    sd_log("BOOT", "준비 완료 v%s · 리셋 원인 %s(%d) · main 스택 8192 · free_int=%uKB", FW_VERSION, boot_reset_reason_name(rr), (int)rr,
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    ESP_LOGI(TAG, "준비 완료 (v%s)", FW_VERSION);
}
