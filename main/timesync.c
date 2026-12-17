/*
 * 시각: SNTP로 네트워크 시각을 맞추고, Wi-Fi가 없어도 시스템 타이머로 계속 흐른다.
 *  - 부팅 직후에는 NVS에 저장해 둔 마지막 시각으로 세팅(전원을 뽑아도 대략 맞게)
 *  - SNTP 서버: pool.ntp.org / time.google.com / kr.pool.ntp.org
 *  - 표시는 항상 KST(UTC+9). tzdata 없이 epoch+9h를 gmtime으로 푼다.
 */
#include "timesync.h"

#include <string.h>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "nvs.h"

#include "app_config.h"

static const char *TAG = "time";

#define NVS_KEY_LAST_EPOCH "epoch"
#define MIN_VALID_EPOCH    1704067200 /* 2024-01-01 00:00:00 UTC */
#define KST_OFFSET_SEC     (9 * 3600)
#define SAVE_INTERVAL_US   (5LL * 60 * 1000000)

static bool s_started = false;
static bool s_synced = false;
static int64_t s_last_save_us = 0;

static void sync_cb(struct timeval *tv)
{
    s_synced = true;
    struct tm kst;
    const time_t t = (time_t)tv->tv_sec + KST_OFFSET_SEC;
    gmtime_r(&t, &kst);
    ESP_LOGI(TAG, "SNTP 동기화 완료: %04d-%02d-%02d %02d:%02d:%02d KST",
             kst.tm_year + 1900, kst.tm_mon + 1, kst.tm_mday,
             kst.tm_hour, kst.tm_min, kst.tm_sec);
    timesync_save_throttled();
}

void timesync_start(void)
{
    if (s_started) {
        return;
    }
    /* ESP-IDF 5.5의 lwip SNTP API.
       (esp_netif_sntp_* 는 5.5의 esp_sntp.h에 없어서 링크가 아니라 컴파일에서 막혔다)
       서버는 CONFIG_LWIP_SNTP_MAX_SERVERS(3으로 올려 둠) 개까지 등록된다. */
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    esp_sntp_setservername(2, "kr.pool.ntp.org");
    sntp_set_time_sync_notification_cb(sync_cb);
    esp_sntp_init();
    s_started = true;
    ESP_LOGI(TAG, "SNTP 시작 (pool.ntp.org, time.google.com, kr.pool.ntp.org)");
}

bool timesync_synced(void)
{
    return s_synced;
}

bool timesync_valid(void)
{
    return time(NULL) >= (time_t)MIN_VALID_EPOCH;
}

time_t timesync_epoch(void)
{
    return time(NULL);
}

void timesync_kst_tm(struct tm *out)
{
    if (out == NULL) {
        return;
    }
    time_t t = time(NULL) + KST_OFFSET_SEC;
    gmtime_r(&t, out);
}

void timesync_restore(void)
{
    if (time(NULL) >= MIN_VALID_EPOCH) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint64_t epoch = 0;
    const esp_err_t err = nvs_get_u64(h, NVS_KEY_LAST_EPOCH, &epoch);
    nvs_close(h);
    if (err != ESP_OK || epoch < (uint64_t)MIN_VALID_EPOCH) {
        return;
    }
    struct timeval tv;
    memset(&tv, 0, sizeof(tv));
    tv.tv_sec = (time_t)epoch;
    settimeofday(&tv, NULL);

    struct tm kst;
    const time_t t = (time_t)epoch + KST_OFFSET_SEC;
    gmtime_r(&t, &kst);
    ESP_LOGI(TAG, "저장된 시각 복원: %04d-%02d-%02d %02d:%02d KST (SNTP 대기)",
             kst.tm_year + 1900, kst.tm_mon + 1, kst.tm_mday, kst.tm_hour, kst.tm_min);
}

void timesync_save_throttled(void)
{
    const time_t now = time(NULL);
    if (now < MIN_VALID_EPOCH) {
        return;
    }
    const int64_t us = esp_timer_get_time();
    if (s_last_save_us != 0 && us - s_last_save_us < SAVE_INTERVAL_US) {
        return;
    }
    s_last_save_us = us;

    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_u64(h, NVS_KEY_LAST_EPOCH, (uint64_t)now) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}
