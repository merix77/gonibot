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

#ifndef ESP_SNTP_SERVER_LIST
#define ESP_SNTP_SERVER_LIST(...) {__VA_ARGS__}
#endif

#ifndef ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE
#define ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(num, list) \
    { .smooth_sync = false, .start = false, .num_of_servers = num, .servers = list }
#endif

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
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        3, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com", "kr.pool.ntp.org"));
    cfg.sync_cb = sync_cb;

    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SNTP 초기화 실패: %s", esp_err_to_name(err));
        return;
    }
    err = esp_netif_sntp_start();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "SNTP 시작 실패: %s", esp_err_to_name(err));
        return;
    }
    s_started = true;
    ESP_LOGI(TAG, "SNTP 시작 (pool.ntp.org, time.google.com, kr.pool.ntp.org)");
}

bool timesync_synced(void)
{
    return s_synced;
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
