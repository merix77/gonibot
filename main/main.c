/*
 * 고니봇 v0.4.0 펌웨어 메인
 *  - 탁상시계 모드(184px 초대형 시계 + 날짜 + 공릉동 날씨 + 알림 배지, v0.4.12 작은 눈 제거)
 *    ↔ 큰 눈 모드 ↔ 알림 상세 화면
 *  - 마감·납품 알림: 비공개 Gist JSON을 5분마다 폴링(Wi-Fi 연결 직후 1회)
 *  - 화면 방향 0° / 90° / 180° / 270° (소프트웨어 회전 + 터치 좌표 변환, NVS 저장)
 *    + QMI8658 6축 가속도 자동 회전(기본 ON, NVS "auto_rot")
 *  - KST 시각(SNTP + NVS에 마지막 시각 저장)
 *  - 멀티 Wi-Fi 3슬롯(집·가게·핫스팟) / SoftAP 설정 모드
 *  - ES8311 스피커 + ES7210 마이크: 아침 브리핑 낭독, 음성메모(KEY3/화면/웹), "아리야" 호출어
 *  - 로컬 웹(표정·모드 테스트, 알림 상태·새로고침, 화면 방향·자동 회전, 볼륨·브리핑·음성메모,
 *    OpenAI 키 설정, .bin 업로드 OTA, GitHub 원클릭 OTA)
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "bsp/esp-bsp.h"

#include "app_config.h"
#include "alarm.h"
#include "autorot.h"
#include "deskclock.h"
#include "eye.h"
#include "memory_store.h"
#include "power.h"
#include "profile_store.h"
#include "archive_store.h"
#include "sd_store.h"
#include "screen_rot.h"
#include "sound_pack.h"
#include "tts_cache.h"
#include "status_client.h"
#include "timesync.h"
#include "ui.h"
#include "voice.h"
#include "voice_memo.h"
#include "weather.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "gonibot";

/* v0.9.5: 재부팅 원인 이름 — 부팅 직후 esp_reset_reason()을 시리얼 로그·SD 로그·/api/info에 남긴다.
 *  PANIC·TASK_WDT·INT_WDT·BROWNOUT 등이 보이면 크래시·워치독·전원인지 바로 구분된다. */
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
static uint32_t s_brief_hash = 0;

/* 아침 브리핑(briefing_text/briefing_audio_url)이 새로 도착했는지 판별하는 FNV-1a 해시 */
static uint32_t fnv1a_str(const char *str, uint32_t h)
{
    if (str == NULL) {
        return h;
    }
    for (const unsigned char *p = (const unsigned char *)str; *p != '\0'; p++) {
        h ^= (uint32_t)*p;
        h *= 16777619u;
    }
    return h;
}

static void brief_hash_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, NVS_KEY_BRIEF_HASH, &s_brief_hash) != ESP_OK) {
            s_brief_hash = 0;
        }
        nvs_close(h);
    }
}

static void brief_hash_save(uint32_t v)
{
    s_brief_hash = v;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_u32(h, NVS_KEY_BRIEF_HASH, v) == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
    }
}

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

    /* v0.4.2: Wi-Fi가 붙는 순간 SNTP를 다시 요청하고, 아직 시각을 못 맞췄으면 5초에 한 번씩
       재시도한다. (예전에는 Wi-Fi 연결 전 첫 시도가 실패하면 lwIP 기본 간격인 1시간 뒤에나
       다시 시도해서 시계가 `--:--`로 오래 남았다) */
    if (state == 2) {
        if (!s_was_connected) {
            s_was_connected = true;
            ESP_LOGI(TAG, "Wi-Fi 연결됨 → SNTP 시각 재요청");
            /* v0.6.6: 오프라인 로그에 Wi-Fi 연결·IP를 남긴다 (상태가 바뀔 때만 — 매초 루프 아님) */
            sd_log("WIFI", "연결됨 SSID=%s IP=%s RSSI=%d", wifi_mgr_ssid(), wifi_mgr_ip(), wifi_mgr_rssi());
        }
        if (!timesync_valid()) {
            timesync_kick();
        }
    } else {
        s_was_connected = false;
    }

    deskclock_tick();

    /* v0.4.14: 아침 브리핑 낭독·음성 처리 중에는 KITT 스캐너를 더 밝고 빠르게 */
    deskclock_set_lively(voice_is_active());

    /* 마감·납품 알림 스냅샷 → 시계 배지·알림 상세 갱신 (1초마다, 바뀐 것만 그림) */
    static status_snapshot_t st; /* v0.4.4: 1.4KB 구조체를 LVGL 타이머 태스크 스택(8KB)에 올리지 않는다 */
    status_client_get(&st);
    ui_set_status(&st);

    /* v0.4.0: 새 아침 브리핑이 도착하면 한 번만 자동으로 읽어 준다 (해시는 NVS에 저장)
     * v0.4.15: 사용자 요청("자동으로읽지마 잠깨니까")으로 새 브리핑이 와도 스스로 소리 내지 않는다.
     *          해시만 기록해 두고, 웹 [브리핑 듣기](voice_play_briefing)로 들을 때 읽는다. */
    if (st.valid && (st.briefing_text[0] != '\0' || st.briefing_audio_url[0] != '\0')) {
        uint32_t h = 2166136261u;
        h = fnv1a_str(st.briefing_audio_url, h);
        h = fnv1a_str(st.briefing_text, h);
        if (h != s_brief_hash) {
            ESP_LOGI(TAG, "새 아침 브리핑 도착 → 해시 기록%s", BRIEF_AUTOPLAY ? " 후 낭독" : " (자동 낭독 없음)");
            brief_hash_save(h);
#if BRIEF_AUTOPLAY
            voice_play_briefing();
#endif
        }
    }

    timesync_save_throttled();
    ui_night_mode_tick(); /* v0.9.7: 자동 야간 밝기 낮춤 — 23:00~07:00(시각 동기화 시에만) 18%, 아침 7시에 100% 복귀 */
}

void app_main(void)
{
    const esp_reset_reason_t rr = esp_reset_reason();
    ESP_LOGI(TAG, "================================");
    ESP_LOGI(TAG, " 고니봇 펌웨어 v%s", FW_VERSION);
    ESP_LOGI(TAG, " 보드: Waveshare ESP32-S3-Touch-AMOLED-2.16 (480x480)");
    ESP_LOGI(TAG, " 모드: 탁상시계+큰 눈+알림 상세, 자동 회전, 스피커/마이크, 음성메모, Wi-Fi 3슬롯");
    ESP_LOGI(TAG, " 리셋 원인: %s (%d) — 직전이 PANIC/WDT이면 크래시 재부팅", boot_reset_reason_name(rr), (int)rr);
    ESP_LOGI(TAG, "================================");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* 전원을 뽑았다 꽂아도 대략 맞는 시각에서 시작 (이후 SNTP가 정확히 맞춤) */
    timesync_restore();
    brief_hash_load();
    /* v0.6.5: 보드 자체 알람·타이머 저장분(NVS "alarms") 불러오기 */
    alarm_init();

    power_init();

    lv_display_t *disp = bsp_display_start();
    /* BSP의 bsp_display_lock()은 esp_err_t(0=성공)를 bool로 선언해 성공이 false로 보인다.
       ui_lock()은 0=성공으로 판정한다. (portMAX_DELAY라 실패하지 않는다) */
    if (ui_lock(UINT32_MAX)) {
        /* 화면 방향(저장값) 복원 + flush/터치 래퍼 설치 → 그 다음 UI 생성 */
        screen_rot_init(disp);
        ui_init();
        lv_timer_create(status_timer_cb, 1000, NULL);
        ui_unlock();
    } else {
        ESP_LOGE(TAG, "LVGL 락 획득 실패 — 화면 초기화를 건너뜁니다");
    }

    wifi_mgr_start();
    timesync_start();
    weather_start();
    status_client_start();
    web_server_start();

    /* v0.4.0: 음성(스피커/마이크·음성메모·호출어)과 QMI8658 자동 회전 */
    voice_init();
    /* v0.9.2: 아리 장기 기억 — voice_init()이 마운트한 SD카드(/sdcard) 우선, 없으면 SPIFFS 폴백에서 불러온다 */
    mem_store_init();
    ESP_LOGI(TAG, "아리 장기 기억 %d건 (%s)", mem_store_count(), mem_store_backend_name());
    /* v0.9.3: SD 확장 모듈 폴더 준비 — 음성 메모·TTS 캐시·블랙박스·효과음 (SD 없으면 각자 조용히 비활성) */
    vm_init();
    tts_cache_init();
    archive_init();
    snd_init();
    ESP_LOGI(TAG, "SD 확장: 음성메모 %s · TTS캐시 %s · 아카이브 %s · 효과음 %d개", vm_ready() ? "준비" : "없음",
             tts_cache_ready() ? "준비" : "없음", archive_ready() ? "준비" : "없음", snd_count());
    /* v0.9.3: SD 이사 프로필 — 프로필이 없으면 지금 설정으로 만들고, 새 보드면 SD 설정을 적용한다.
     *  (기억·음성메모·블랙박스·효과음·TTS 캐시는 파일이라 SD를 옮기면 그대로 복원된다) */
    profile_boot_sync();
    autorot_start();

    /* v0.6.6: SD카드에 저장된 탁상시계 배경 이미지가 있으면 적용 (없거나 꺼져 있으면 기존 검은 화면 그대로) */
    ui_wallpaper_refresh();
    sd_log("BOOT", "준비 완료 v%s · 리셋 원인 %s(%d)", FW_VERSION, boot_reset_reason_name(rr), (int)rr);

    ESP_LOGI(TAG, "준비 완료 (v%s)", FW_VERSION);
}
