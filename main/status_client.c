/* v2.0.0 — 비공개 Gist 상태·아침 브리핑·ntfy 토픽 폴링 (5분마다) */
#include "status_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_config.h"
#include "timesync.h"
#include "wifi_mgr.h"

static const char *TAG = "status";

#define REFRESH_OK_MS       (5 * 60 * 1000)
#define REFRESH_ERR_MS      (60 * 1000)
#define REFRESH_ERR_FAST_MS (15 * 1000)
#define FAST_RETRIES        3
#define WAIT_WIFI_MS        1000
#define WAIT_STEP_MS        500
#define BODY_MAX            16384 /* v2.0.15: briefing_text + welcome_text + closing_text(각 1,280B) 동시 수용 — 8192 → 16384 (PSRAM 버퍼 s_fbuf) */

static status_snapshot_t s_snap;
static SemaphoreHandle_t s_mtx = NULL;
static TaskHandle_t s_task = NULL;
static char s_url[STATUS_URL_MAX];
static char s_ntfy_override[NTFY_TOPIC_BUF];
static bool s_started = false;
/* v2.0.15: 즉시 재조회(status_client_refresh_now) 요청 번호 — 요청자가 요청 후의 새 fetch 완료를 기다린다 */
static volatile uint32_t s_refresh_req = 0;
static volatile uint32_t s_refresh_done = 0;
static volatile bool s_refresh_last_ok = false;
static uint32_t s_fetch_req = 0;

/* 요청 버퍼(스냅샷 + 본문)는 PSRAM 힙에 — status 태스크 스택을 지킨다 */
typedef struct {
    status_snapshot_t snap;
    char body[BODY_MAX];
} status_fetch_buf_t;
static status_fetch_buf_t *s_fbuf = NULL;

static status_fetch_buf_t *fetch_buf_get(void)
{
    if (s_fbuf == NULL) {
        s_fbuf = (status_fetch_buf_t *)heap_caps_calloc(1, sizeof(*s_fbuf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_fbuf == NULL) {
            s_fbuf = (status_fetch_buf_t *)calloc(1, sizeof(*s_fbuf));
        }
    }
    return s_fbuf;
}

static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    const size_t n = strlen(src);
    if (n < cap) {
        memcpy(dst, src, n + 1);
        return;
    }
    size_t k = cap - 1;
    while (k > 0 && ((unsigned char)src[k] & 0xC0) == 0x80) {
        k--;
    }
    memcpy(dst, src, k);
    dst[k] = '\0';
}

/* v2.0.6: "YYYY-MM-DD" 형식 날짜 필드 검사 (briefing_date·welcome_date 공용, 순수 함수) */
static bool date_yyyy_mm_dd_ok(const char *s)
{
    return s != NULL && strlen(s) >= 10 && s[4] == '-' && s[7] == '-';
}

const char *status_client_default_url(void)
{
    return STATUS_URL_DEFAULT;
}

static bool ntfy_topic_normalize(const char *in, char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) {
        return false;
    }
    out[0] = '\0';
    if (in == NULL) {
        return false;
    }
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') {
        in++;
    }
    const char *p = in;
    const char *url_sep = strstr(in, "://");
    if (url_sep != NULL) {
        const char *path = strchr(url_sep + 3, '/');
        if (path == NULL) {
            return false;
        }
        p = path + 1;
    }
    char tmp[128];
    size_t n = 0;
    for (const char *q = p; *q != '\0' && *q != '?' && *q != '#'; q++) {
        if (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n' || *q == '/') {
            break;
        }
        if (n + 1 >= sizeof(tmp)) {
            return false;
        }
        tmp[n++] = *q;
    }
    tmp[n] = '\0';
    if (n == 0 || n > NTFY_TOPIC_LEN) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)tmp[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                        c == '_';
        if (!ok) {
            return false;
        }
    }
    if (n + 1 > out_len) {
        return false;
    }
    memcpy(out, tmp, n + 1);
    return true;
}

static void ntfy_override_load(void)
{
    s_ntfy_override[0] = '\0';
    char stored[NTFY_TOPIC_BUF + 16];
    size_t len = sizeof(stored);
    stored[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_str(h, NVS_KEY_NTFY_TOPIC, stored, &len) != ESP_OK) {
            stored[0] = '\0';
        }
        nvs_close(h);
    }
    if (stored[0] != '\0') {
        char norm[NTFY_TOPIC_BUF];
        if (ntfy_topic_normalize(stored, norm, sizeof(norm))) {
            snprintf(s_ntfy_override, sizeof(s_ntfy_override), "%s", norm);
        }
    }
}

void status_client_get_ntfy_topic_info(char *effective, size_t eff_len, char *source, size_t src_len)
{
    if (effective != NULL && eff_len > 0) {
        effective[0] = '\0';
    }
    if (source != NULL && src_len > 0) {
        source[0] = '\0';
    }
    char eff[NTFY_TOPIC_BUF] = "";
    const char *src = "";
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_ntfy_override[0] != '\0') {
            snprintf(eff, sizeof(eff), "%s", s_ntfy_override);
            src = "nvs";
        } else if (s_snap.ntfy_topic[0] != '\0') {
            snprintf(eff, sizeof(eff), "%s", s_snap.ntfy_topic);
            src = "gist";
        }
        xSemaphoreGive(s_mtx);
    } else if (s_ntfy_override[0] != '\0') {
        snprintf(eff, sizeof(eff), "%s", s_ntfy_override);
        src = "nvs";
    } else if (s_snap.ntfy_topic[0] != '\0') {
        snprintf(eff, sizeof(eff), "%s", s_snap.ntfy_topic);
        src = "gist";
    }
    if (effective != NULL && eff_len > 0) {
        snprintf(effective, eff_len, "%s", eff);
    }
    if (source != NULL && src_len > 0) {
        snprintf(source, src_len, "%s", src);
    }
}

void status_client_get_ntfy_topic(char *out, size_t len)
{
    status_client_get_ntfy_topic_info(out, len, NULL, 0);
}

bool status_client_set_ntfy_topic(const char *topic)
{
    char next[NTFY_TOPIC_BUF];
    next[0] = '\0';
    if (topic != NULL && topic[0] != '\0' && topic[0] != ' ' && topic[0] != '\t') {
        if (!ntfy_topic_normalize(topic, next, sizeof(next))) {
            return false;
        }
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err;
    if (next[0] == '\0') {
        err = nvs_erase_key(h, NVS_KEY_NTFY_TOPIC);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    } else {
        err = nvs_set_str(h, NVS_KEY_NTFY_TOPIC, next);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        return false;
    }
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        snprintf(s_ntfy_override, sizeof(s_ntfy_override), "%s", next);
        xSemaphoreGive(s_mtx);
    } else {
        snprintf(s_ntfy_override, sizeof(s_ntfy_override), "%s", next);
    }
    return true;
}

static void url_load(void)
{
    char stored[STATUS_URL_MAX];
    size_t len = sizeof(stored);
    stored[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_str(h, NVS_KEY_STATUS_URL, stored, &len) != ESP_OK) {
            stored[0] = '\0';
        }
        nvs_close(h);
    }
    if (stored[0] != '\0' && (strncmp(stored, "https://", 8) == 0 || strncmp(stored, "http://", 7) == 0)) {
        snprintf(s_url, sizeof(s_url), "%s", stored);
    } else {
        snprintf(s_url, sizeof(s_url), "%s", STATUS_URL_DEFAULT);
    }
}

void status_client_get_url(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }
    out[0] = '\0';
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        snprintf(out, len, "%s", s_url);
        xSemaphoreGive(s_mtx);
    } else {
        snprintf(out, len, "%s", s_url);
    }
}

bool status_client_set_url(const char *url)
{
    if (s_mtx == NULL) {
        return false;
    }
    char next[STATUS_URL_MAX];
    const bool reset = (url == NULL || url[0] == '\0');
    if (reset) {
        snprintf(next, sizeof(next), "%s", STATUS_URL_DEFAULT);
    } else {
        if (strlen(url) >= sizeof(next)) {
            return false;
        }
        if (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0) {
            return false;
        }
        snprintf(next, sizeof(next), "%s", url);
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        esp_err_t err;
        if (reset) {
            err = nvs_erase_key(h, NVS_KEY_STATUS_URL);
            if (err == ESP_ERR_NVS_NOT_FOUND) {
                err = ESP_OK;
            }
        } else {
            err = nvs_set_str(h, NVS_KEY_STATUS_URL, next);
        }
        if (err == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
        if (err != ESP_OK) {
            return false;
        }
    }
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        snprintf(s_url, sizeof(s_url), "%s", next);
        xSemaphoreGive(s_mtx);
    }
    status_client_request_refresh();
    return true;
}

void status_client_get(status_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        memcpy(out, &s_snap, sizeof(*out));
        xSemaphoreGive(s_mtx);
    }
}

void status_client_request_refresh(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

/* v2.0.15: 즉시 Gist 재조회 — 5분 폴링을 기다리지 않고 새로 받아 온다.
 *  - 요청 번호를 올리고 status 태스크를 깨운다. status 태스크는 fetch 시작 시 그 번호를
 *    s_fetch_req 에 담고, 성공/실패로 fetch 가 끝나면 s_refresh_done 을 그 번호로 올린다.
 *  - 이미 fetch 중이던 동작은 요청 전 번호라 완료 조건을 채우지 못하고, 대기 중인 notify 때문에
 *    끝난 직후 한 번 더 새로 받는다(항상 요청 시점 이후의 데이터).
 *  - 호출자(httpd)는 큰 버퍼를 잡지 않고 50ms 씩만 잠들며 최대 timeout_ms 를 기다린다.
 *    뮤텍스는 쥐지 않는다(status_client_get 은 별도).
 *  - 반환: 요청 이후 fetch 가 성공적으로 끝났으면 true, 실패·타임아웃·미시작이면 false. */
bool status_client_refresh_now(uint32_t timeout_ms)
{
    if (s_task == NULL) {
        return false;
    }
    const uint32_t my = s_refresh_req + 1;
    s_refresh_req = my;
    xTaskNotifyGive(s_task);
    const int64_t t0 = esp_timer_get_time() / 1000;
    while (true) {
        if ((int32_t)(s_refresh_done - my) >= 0) {
            return s_refresh_last_ok;
        }
        if ((esp_timer_get_time() / 1000 - t0) >= (int64_t)timeout_ms) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static bool parse_status_json(const char *body, status_snapshot_t *tmp)
{
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return false;
    }
    memset(tmp, 0, sizeof(*tmp));

    const cJSON *miss = cJSON_GetObjectItemCaseSensitive(root, "sales_missing");
    if (cJSON_IsArray(miss)) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, miss) {
            if (!cJSON_IsString(it) || it->valuestring == NULL) {
                continue;
            }
            tmp->missing_total++;
            if (tmp->missing_count < STATUS_MAX_MISSING) {
                copy_utf8(tmp->missing[tmp->missing_count], sizeof(tmp->missing[0]), it->valuestring);
                tmp->missing_count++;
            }
        }
    }

    const cJSON *dels = cJSON_GetObjectItemCaseSensitive(root, "deliveries");
    if (cJSON_IsArray(dels)) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, dels) {
            if (!cJSON_IsObject(it)) {
                continue;
            }
            tmp->delivery_total++;
            if (tmp->delivery_count >= STATUS_MAX_DELIVERY) {
                continue;
            }
            status_delivery_t *d = &tmp->deliveries[tmp->delivery_count];
            memset(d, 0, sizeof(*d));
            const cJSON *jd = cJSON_GetObjectItemCaseSensitive(it, "date");
            const cJSON *jc = cJSON_GetObjectItemCaseSensitive(it, "client");
            const cJSON *jn = cJSON_GetObjectItemCaseSensitive(it, "count");
            const cJSON *jk = cJSON_GetObjectItemCaseSensitive(it, "kg");
            if (cJSON_IsString(jd) && jd->valuestring != NULL) {
                copy_utf8(d->date, sizeof(d->date), jd->valuestring);
            }
            if (cJSON_IsString(jc) && jc->valuestring != NULL) {
                copy_utf8(d->client, sizeof(d->client), jc->valuestring);
            }
            if (cJSON_IsNumber(jn)) {
                d->count = jn->valueint;
            }
            if (cJSON_IsNumber(jk)) {
                d->kg = (float)jk->valuedouble;
            }
            tmp->delivery_count++;
        }
    }

    const cJSON *ju = cJSON_GetObjectItemCaseSensitive(root, "updated");
    if (cJSON_IsString(ju) && ju->valuestring != NULL) {
        copy_utf8(tmp->updated, sizeof(tmp->updated), ju->valuestring);
    }

    const cJSON *jb = cJSON_GetObjectItemCaseSensitive(root, "briefing_text");
    if (cJSON_IsString(jb) && jb->valuestring != NULL) {
        copy_utf8(tmp->briefing_text, sizeof(tmp->briefing_text), jb->valuestring);
    }
    const cJSON *jba = cJSON_GetObjectItemCaseSensitive(root, "briefing_audio_url");
    if (cJSON_IsString(jba) && jba->valuestring != NULL &&
        (strncmp(jba->valuestring, "https://", 8) == 0 || strncmp(jba->valuestring, "http://", 7) == 0)) {
        copy_utf8(tmp->briefing_audio_url, sizeof(tmp->briefing_audio_url), jba->valuestring);
    }
    /* v2.0.0: 브리핑 날짜 "YYYY-MM-DD" — 오늘 날짜 브리핑일 때만 기상 낭독 */
    const cJSON *jbd = cJSON_GetObjectItemCaseSensitive(root, "briefing_date");
    if (cJSON_IsString(jbd) && jbd->valuestring != NULL && date_yyyy_mm_dd_ok(jbd->valuestring)) {
        copy_utf8(tmp->briefing_date, sizeof(tmp->briefing_date), jbd->valuestring);
    }
    /* briefing_date 가 없는 예전 Gist 형식이면 날짜를 추정하지 않는다 —
     * 기상 자동 낭독은 briefing_date == 오늘(KST) 일 때만 하고, 수동 재생은 날짜와 무관하게 지금 주소를 읽는다. */

    /* v2.0.6: 귀가 환영 선택 필드 — 없으면 기존처럼 빈 문자열로 남는다 */
    const cJSON *jwd = cJSON_GetObjectItemCaseSensitive(root, "welcome_date");
    if (cJSON_IsString(jwd) && jwd->valuestring != NULL && date_yyyy_mm_dd_ok(jwd->valuestring)) {
        copy_utf8(tmp->welcome_date, sizeof(tmp->welcome_date), jwd->valuestring);
    }
    const cJSON *jwt = cJSON_GetObjectItemCaseSensitive(root, "welcome_text");
    if (cJSON_IsString(jwt) && jwt->valuestring != NULL) {
        copy_utf8(tmp->welcome_text, sizeof(tmp->welcome_text), jwt->valuestring);
    }
    const cJSON *jwa = cJSON_GetObjectItemCaseSensitive(root, "welcome_audio_url");
    if (cJSON_IsString(jwa) && jwa->valuestring != NULL &&
        (strncmp(jwa->valuestring, "https://", 8) == 0 || strncmp(jwa->valuestring, "http://", 7) == 0)) {
        copy_utf8(tmp->welcome_audio_url, sizeof(tmp->welcome_audio_url), jwa->valuestring);
    }

    /* v2.0.15: 마감 분석 듣기 선택 필드 — 없으면 빈 문자열로 남는다 (웹 [마감 분석 듣기] 전용) */
    const cJSON *jcd = cJSON_GetObjectItemCaseSensitive(root, "closing_date");
    if (cJSON_IsString(jcd) && jcd->valuestring != NULL && date_yyyy_mm_dd_ok(jcd->valuestring)) {
        copy_utf8(tmp->closing_date, sizeof(tmp->closing_date), jcd->valuestring);
    }
    const cJSON *jct = cJSON_GetObjectItemCaseSensitive(root, "closing_text");
    if (cJSON_IsString(jct) && jct->valuestring != NULL) {
        copy_utf8(tmp->closing_text, sizeof(tmp->closing_text), jct->valuestring);
    }
    const cJSON *jca = cJSON_GetObjectItemCaseSensitive(root, "closing_audio_url");
    if (cJSON_IsString(jca) && jca->valuestring != NULL &&
        (strncmp(jca->valuestring, "https://", 8) == 0 || strncmp(jca->valuestring, "http://", 7) == 0)) {
        copy_utf8(tmp->closing_audio_url, sizeof(tmp->closing_audio_url), jca->valuestring);
    }

    const cJSON *jnt = cJSON_GetObjectItemCaseSensitive(root, "ntfy_topic");
    if (cJSON_IsString(jnt) && jnt->valuestring != NULL) {
        char norm[NTFY_TOPIC_BUF];
        if (ntfy_topic_normalize(jnt->valuestring, norm, sizeof(norm))) {
            snprintf(tmp->ntfy_topic, sizeof(tmp->ntfy_topic), "%s", norm);
        }
    }

    cJSON_Delete(root);
    tmp->valid = true;
    return true;
}

typedef struct {
    char date[48];
} status_hdr_t;

static esp_err_t status_http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key != NULL && evt->header_value != NULL &&
        strcasecmp(evt->header_key, "Date") == 0) {
        status_hdr_t *h = (status_hdr_t *)evt->user_data;
        if (h != NULL) {
            snprintf(h->date, sizeof(h->date), "%s", evt->header_value);
        }
    }
    return ESP_OK;
}

static unsigned long s_cache_bust = 0;

static bool fetch_once(void)
{
    char url[STATUS_URL_MAX];
    status_client_get_url(url, sizeof(url));
    s_fetch_req = s_refresh_req; /* v2.0.15: 이번 fetch 가 충족할 즉시 재조회 요청 번호 */

    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_snap.fetching = true;
        xSemaphoreGive(s_mtx);
    }

    char full[STATUS_URL_MAX + 32];
    const time_t now_t = time(NULL);
    unsigned long bust = (now_t > 0) ? (unsigned long)now_t : 0;
    if (bust <= s_cache_bust) {
        bust = s_cache_bust + 1;
    }
    s_cache_bust = bust;
    snprintf(full, sizeof(full), "%s%ct=%lu", url, (strchr(url, '?') != NULL) ? '&' : '?', bust);

    status_fetch_buf_t *fb = fetch_buf_get();
    char *body = (fb != NULL) ? fb->body : NULL;
    const int body_cap = (fb != NULL) ? (int)sizeof(fb->body) : 0;
    int len = 0;
    int status = 0;
    char errmsg[64] = "";
    status_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    if (body == NULL) {
        snprintf(errmsg, sizeof(errmsg), "요청 버퍼 없음");
        goto done;
    }

    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = full;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 8000;
    cfg.buffer_size = 1024;
    cfg.user_agent = "gonibot/" FW_VERSION;
    cfg.event_handler = status_http_event;
    cfg.user_data = &hdr;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        snprintf(errmsg, sizeof(errmsg), "HTTP 클라이언트 생성 실패");
        goto done;
    }
    esp_http_client_set_header(cli, "Cache-Control", "no-cache");
    esp_http_client_set_header(cli, "Pragma", "no-cache");
    if (esp_http_client_open(cli, 0) != ESP_OK) {
        snprintf(errmsg, sizeof(errmsg), "연결 실패");
        esp_http_client_cleanup(cli);
        goto done;
    }
    esp_http_client_fetch_headers(cli);
    status = esp_http_client_get_status_code(cli);
    if (status == 200 && hdr.date[0] != '\0' && !timesync_valid()) {
        timesync_set_from_http_date(hdr.date);
    }
    while (len < body_cap - 1) {
        const int r = esp_http_client_read(cli, body + len, body_cap - 1 - len);
        if (r <= 0) {
            break;
        }
        len += r;
    }
    body[len] = '\0';
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);

    if (status != 200 || len == 0) {
        snprintf(errmsg, sizeof(errmsg), "HTTP %d (본문 %d바이트)", status, len);
        goto done;
    }

    status_snapshot_t *tmp = &fb->snap;
    if (!parse_status_json(body, tmp)) {
        snprintf(errmsg, sizeof(errmsg), "JSON 해석 실패");
        goto done;
    }

    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        const uint32_t gen = s_snap.gen + 1;
        s_snap = *tmp;
        s_snap.gen = gen;
        s_snap.fetching = false;
        s_snap.last_ok = true;
        s_snap.last_status = status;
        s_snap.fetched_epoch = (int64_t)now_t;
        s_snap.error[0] = '\0';
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGI(TAG, "상태 갱신: 미입력 %d개, 납품 %d건, 브리핑 date=%.10s url=%s, 귀가 date=%.10s text=%s url=%s, 마감 date=%.10s text=%s url=%s",
             tmp->missing_total, tmp->delivery_total, tmp->briefing_date[0] ? tmp->briefing_date : "-",
             tmp->briefing_audio_url[0] ? "있음" : "없음", tmp->welcome_date[0] ? tmp->welcome_date : "-",
             tmp->welcome_text[0] ? "있음" : "없음", tmp->welcome_audio_url[0] ? "있음" : "없음",
             tmp->closing_date[0] ? tmp->closing_date : "-", tmp->closing_text[0] ? "있음" : "없음",
             tmp->closing_audio_url[0] ? "있음" : "없음");
    s_refresh_last_ok = true;
    if ((int32_t)(s_fetch_req - s_refresh_done) > 0) {
        s_refresh_done = s_fetch_req;
    }
    return true;

done:
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        s_snap.fetching = false;
        s_snap.last_ok = false;
        s_snap.last_status = status;
        snprintf(s_snap.error, sizeof(s_snap.error), "%s", errmsg);
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGW(TAG, "상태 요청 실패: %s", errmsg);
    s_refresh_last_ok = false;
    if ((int32_t)(s_fetch_req - s_refresh_done) > 0) {
        s_refresh_done = s_fetch_req;
    }
    return false;
}

static void status_task(void *arg)
{
    (void)arg;
    bool was_connected = false;
    int fail_streak = 0;
    while (true) {
        if (wifi_mgr_state() != WIFI_MGR_CONNECTED) {
            was_connected = false;
            fail_streak = 0;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WAIT_WIFI_MS));
            continue;
        }
        if (!was_connected) {
            was_connected = true;
            fail_streak = 0;
            vTaskDelay(pdMS_TO_TICKS(1500));
        }
        const bool ok = fetch_once();
        if (ok) {
            fail_streak = 0;
        } else {
            fail_streak++;
        }
        const uint32_t wait_ms = ok ? REFRESH_OK_MS
                                    : ((fail_streak <= FAST_RETRIES) ? REFRESH_ERR_FAST_MS : REFRESH_ERR_MS);
        uint32_t slept = 0;
        while (slept < wait_ms) {
            if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WAIT_STEP_MS)) > 0) {
                break;
            }
            slept += WAIT_STEP_MS;
            if (wifi_mgr_state() != WIFI_MGR_CONNECTED) {
                break;
            }
        }
    }
}

void status_client_start(void)
{
    if (s_started) {
        return;
    }
    s_started = true;
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    url_load();
    ntfy_override_load();
    memset(&s_snap, 0, sizeof(s_snap));
    ESP_LOGI(TAG, "상태 폴링 시작 (5분마다): %.80s", s_url);

    /* v2.0.2: PSRAM 스택 — 내부 SRAM 12,288B 확보.
     *  - 이 태스크는 Gist HTTPS GET + cJSON 파싱만 하며 NVS·SPI 플래시·SD 쓰기가 전혀 없다 (요청 버퍼 s_fbuf 도 PSRAM).
     *    NVS 를 쓰는 status_client_set_ntfy_topic()·status_client_set_url() 은 웹 핸들러(httpd, 내부 SRAM 스택)가
     *    호출하고, 이 태스크는 그 결과(s_snap·s_url)만 읽는다.
     *  - ESP-IDF 에서 PSRAM 스택 태스크가 NVS/OTA 같은 SPI 플래시 연산을 직접 부르면 캐시 정지 assert 로 즉시
     *    패닉이므로, 이 태스크 안에는 앞으로도 NVS·플래시 쓰기 호출을 넣지 않는다.
     *  - ESP-IDF 는 다른 태스크가 플래시를 쓰는 동안 PSRAM 스택 태스크가 도는 다른 코어를 IPC 로 세우므로
     *    평소의 NVS 저장(key_task·httpd)과는 공존할 수 있다 (weather 태스크와 같은 방식).
     *  - PSRAM 할당 실패 시 내부 SRAM 스택으로 폴백한다. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(status_task, "status", 12288, NULL, 3, &s_task, tskNO_AFFINITY,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(status_task, "status", 12288, NULL, 3, &s_task);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "status 태스크 생성 실패");
    } else {
        ESP_LOGI(TAG, "status 태스크 시작 (스택 12288, PSRAM 우선 · 실패 시 내부 SRAM)");
    }
}
