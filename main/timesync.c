/*
 * 시각: SNTP로 네트워크 시각을 맞추고, Wi-Fi가 없어도 시스템 타이머로 계속 흐른다.
 *  - 부팅 직후에는 NVS에 저장해 둔 마지막 시각으로 세팅(전원을 뽑아도 대략 맞게)
 *  - SNTP 서버: pool.ntp.org / time.google.com / kr.pool.ntp.org
 *  - 표시는 항상 KST(UTC+9). tzdata 없이 epoch+9h를 gmtime으로 푼다.
 *
 * v0.4.2: 부팅 직후 1~2분 동안 시계가 `--:--`로 남던 문제 수정.
 *   원인은 앱이 Wi-Fi가 붙기 전에 SNTP를 켜 버리는 것이었다. 그 첫 요청은 DNS/소켓이
 *   없어 실패하고, lwIP SNTP의 다음 시도는 기본 간격(CONFIG_LWIP_SNTP_UPDATE_DELAY,
 *   기본 1시간)까지 기다린다. 그래서 한 번 실패하면 시계가 한참 비어 있었다.
 *   → timesync_kick()을 추가해 (1) 아직 시각을 못 맞췄으면 재시도 간격을 15초로 줄이고
 *     sntp_restart()로 즉시 다시 요청, (2) Wi-Fi가 붙는 순간 main이 kick을 부른다.
 *     시각이 한 번 맞으면 간격을 1시간으로 되돌려 트래픽을 아낀다.
 */
#include "timesync.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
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
#define RETRY_INTERVAL_MS  15000  /* 아직 못 맞췄을 때 재시도 간격 (SNTP 최소 15초) */
#define STEADY_INTERVAL_MS (3600 * 1000) /* 맞춘 뒤에는 1시간마다 */
#define KICK_MIN_GAP_US    (30LL * 1000000) /* v0.4.4: 5초→30초. DNS·NTP 응답을 기다리도록 sntp_restart 연타 금지 */

static bool s_started = false;
static bool s_synced = false;
static int64_t s_last_save_us = 0;
static int64_t s_last_kick_us = 0;
/* v0.4.5: 진단용 시각 출처 — "none" | "nvs" | "sntp" | "http" */
static const char *s_source = "none";

static void sync_cb(struct timeval *tv)
{
    s_synced = true;
    s_source = "sntp";
    struct tm kst;
    const time_t t = (time_t)tv->tv_sec + KST_OFFSET_SEC;
    gmtime_r(&t, &kst);
    ESP_LOGI(TAG, "SNTP 동기화 완료: %04d-%02d-%02d %02d:%02d:%02d KST",
             kst.tm_year + 1900, kst.tm_mon + 1, kst.tm_mday,
             kst.tm_hour, kst.tm_min, kst.tm_sec);
    /* 맞춘 뒤에는 재시도 간격을 되돌린다 */
    sntp_set_sync_interval(STEADY_INTERVAL_MS);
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

    /* 받는 즉시 시스템 시각을 바꾼다 (부드럽게 밀지 않는다) + 재시도 간격 단축 */
    sntp_set_sync_mode(SNTP_SYNC_MODE_IMMED);
    sntp_set_sync_interval(RETRY_INTERVAL_MS);
    sntp_restart();
    ESP_LOGI(TAG, "SNTP 시작 (pool.ntp.org, time.google.com, kr.pool.ntp.org, 재시도 %d초)",
             RETRY_INTERVAL_MS / 1000);
}

void timesync_kick(void)
{
    if (!s_started) {
        timesync_start();
        return;
    }
    if (timesync_valid()) {
        return; /* 이미 맞았으면 주기 재동기화에 맡긴다 */
    }
    const int64_t now = esp_timer_get_time();
    if (s_last_kick_us != 0 && (now - s_last_kick_us) < KICK_MIN_GAP_US) {
        return;
    }
    s_last_kick_us = now;

    /* 아직 못 맞췄으면 15초 간격으로 계속 두드린다 (Wi-Fi가 늦게 붙어도 곧 맞는다) */
    sntp_set_sync_interval(RETRY_INTERVAL_MS);
    const bool restarted = sntp_restart();
    ESP_LOGI(TAG, "SNTP 재요청 (%s)", restarted ? "즉시" : "초기화 전");
}

/*
 * v0.4.4: HTTP/HTTPS 응답의 표준 Date 헤더(RFC 1123)로 시각을 맞춘다.
 *   예) "Thu, 17 Dec 2026 05:36:21 GMT"
 * SNTP(UDP 123)이 막힌 망에서도 날씨(open-meteo)·상태(GitHub Gist) HTTPS 요청이
 * 200 OK를 받는 순간이면 시계가 반드시 뜨게 하는 백업 경로다.
 * 아직 시각이 유효하지 않을 때(연도 < 2024)만 적용한다. 적용했으면 true.
 */
static int http_month_index(const char *m)
{
    static const char *const names[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    for (int i = 0; i < 12; i++) {
        if (strncasecmp(m, names[i], 3) == 0) {
            return i;
        }
    }
    return -1;
}

/* civil date (y,m,d) → 1970-01-01 기준 일수 (Howard Hinnant 알고리즘) */
static int64_t days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

bool timesync_set_from_http_date(const char *hdr)
{
    if (hdr == NULL || hdr[0] == '\0') {
        return false;
    }
    /* 요일 이름은 검사하지 않는다 (RFC 1123: "Thu, 17 Dec 2026 05:36:21 GMT") */
    char wday[8] = {0}, mon[8] = {0};
    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    const char *p = hdr;
    while (*p == ' ') {
        p++;
    }
    /* "Thu, " 또는 "Thu " 형태 모두 허용 */
    int n = 0;
    if (sscanf(p, "%7[A-Za-z], %d %7[A-Za-z] %d %d:%d:%d%n", wday, &day, mon, &year, &hh, &mm, &ss, &n) < 6) {
        n = 0;
        if (sscanf(p, "%7[A-Za-z] %d %7[A-Za-z] %d %d:%d:%d%n", wday, &day, mon, &year, &hh, &mm, &ss, &n) < 6) {
            return false;
        }
    }
    const int mon_i = http_month_index(mon);
    if (mon_i < 0 || day < 1 || day > 31 || year < 2024 || year > 2100 ||
        hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 60) {
        return false;
    }
    /* HTTP Date 는 항상 GMT(UTC) */
    const time_t epoch = (time_t)(days_from_civil(year, mon_i + 1, day) * 86400 + hh * 3600 + mm * 60 + ss);
    if (epoch < (time_t)MIN_VALID_EPOCH) {
        return false;
    }
    if (timesync_valid()) {
        return false; /* 이미 시각이 있으면 SNTP·기존 시각을 건드리지 않는다 */
    }
    struct timeval tv;
    memset(&tv, 0, sizeof(tv));
    tv.tv_sec = epoch;
    settimeofday(&tv, NULL);
    s_synced = true;
    s_source = "http";
    if (s_started) {
        sntp_set_sync_interval(STEADY_INTERVAL_MS); /* 맞췄으니 SNTP 재시도 간격을 되돌린다 */
    }
    struct tm kst;
    const time_t t = epoch + KST_OFFSET_SEC;
    gmtime_r(&t, &kst);
    ESP_LOGI(TAG, "HTTP Date 헤더로 시각 동기화: %04d-%02d-%02d %02d:%02d:%02d KST (\"%s\")",
             kst.tm_year + 1900, kst.tm_mon + 1, kst.tm_mday, kst.tm_hour, kst.tm_min, kst.tm_sec, hdr);
    return true;
}

bool timesync_synced(void)
{
    return s_synced;
}

const char *timesync_source(void)
{
    return timesync_valid() ? s_source : "none";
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
    s_source = "nvs";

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
