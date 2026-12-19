/*
 * 마감·납품 알림 상태 클라이언트 (비공개 Gist JSON 폴링)
 *
 * - Wi-Fi 연결 직후 1회 + 5분마다 폴링 (실패하면 v0.4.5: 15초씩 최대 3회 빠른 재시도, 그 뒤 1분)
 * - esp_http_client + esp_crt_bundle(HTTPS) + cJSON으로 최소 요약만 읽는다.
 */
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
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_config.h"
#include "archive_store.h"
#include "sd_store.h"
#include "timesync.h"
#include "wifi_mgr.h"

static const char *TAG = "status";

#define REFRESH_OK_MS   (5 * 60 * 1000)
#define REFRESH_ERR_MS  (60 * 1000)
#define REFRESH_ERR_FAST_MS (15 * 1000) /* v0.4.5: 연결 직후 첫 실패는 15초 뒤에 빨리 다시 */
#define FAST_RETRIES    3               /* v0.4.5: 그 빠른 재시도를 최대 이 횟수만큼 */
#define WAIT_WIFI_MS    1000
#define WAIT_STEP_MS    500
#define BODY_MAX        3072

static status_snapshot_t s_snap;
static SemaphoreHandle_t s_mtx = NULL;
static TaskHandle_t s_task = NULL;
static char s_url[STATUS_URL_MAX];
static char s_ntfy_override[NTFY_TOPIC_BUF]; /* v0.6.0: NVS "ntfy_topic" 오버라이드 (비어 있으면 Gist 값) */
static bool s_started = false;

/* v0.4.15 (긴급): 요청 한 번에 쓰는 큰 버퍼(스냅샷 약 1.8KB + 본문 3KB)를 태스크 스택이 아니라
 *  PSRAM 힙에 둔다.
 *  v0.4.13에서 briefing_text를 512→1024바이트로 늘린 뒤로는 이 지역 변수들이 모두 스택에 오르면
 *  status 태스크 프레임이 5.6KB를 넘어, Wi-Fi가 붙은 1.5초 뒤 Gist 요청의 TLS 핸드셰이크가
 *  스택(8KB)을 넘겨 패닉 재부팅을 반복했다. (v0.4.14까지 status_client.c:353, web_server.c:185)
 *  fetch_once()는 status_task 한 곳에서만 불리므로(웹 [새로고침]은 태스크를 깨우기만 한다)
 *  버퍼 하나를 만들어 계속 재사용한다. */
typedef struct {
    status_snapshot_t snap;
    char body[BODY_MAX];
} status_fetch_buf_t;

static status_fetch_buf_t *s_fbuf = NULL;

static status_fetch_buf_t *fetch_buf_get(void)
{
    if (s_fbuf == NULL) {
        bool in_psram = true;
        s_fbuf = (status_fetch_buf_t *)heap_caps_calloc(1, sizeof(*s_fbuf),
                                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_fbuf == NULL) {
            in_psram = false;
            s_fbuf = (status_fetch_buf_t *)calloc(1, sizeof(*s_fbuf));
        }
        if (s_fbuf != NULL) {
            ESP_LOGI(TAG, "요청 버퍼 %u바이트 준비 (%s)", (unsigned)sizeof(*s_fbuf),
                     in_psram ? "PSRAM" : "내부RAM");
        } else {
            ESP_LOGE(TAG, "요청 버퍼 %u바이트 할당 실패", (unsigned)sizeof(*s_fbuf));
        }
    }
    return s_fbuf;
}

/* UTF-8 문자열을 cap 바이트 안에 안전하게 복사 (멀티바이트 글자를 반 토막 내지 않는다) */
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
    /* 잘린 마지막 바이트가 UTF-8 연속 바이트(10xxxxxx)면 글자 시작까지 되돌린다 */
    while (k > 0 && ((unsigned char)src[k] & 0xC0) == 0x80) {
        k--;
    }
    memcpy(dst, src, k);
    dst[k] = '\0';
}

const char *status_client_default_url(void)
{
    return STATUS_URL_DEFAULT;
}

/* v0.6.0 — ntfy 토픽 정규화.
 *  "gonibot-abc" 같은 토픽 이름이나 "https://ntfy.sh/gonibot-abc" 전체 주소를 받아
 *  토픽 부분만 꺼내 [A-Za-z0-9_-] 1~64자인지 검사한다. 유효하면 out에 넣고 true. */
static bool ntfy_topic_normalize(const char *in, char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) {
        return false;
    }
    out[0] = '\0';
    if (in == NULL) {
        return false;
    }
    /* 앞뒤 공백 무시 */
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') {
        in++;
    }
    const char *p = in;
    const char *url_sep = strstr(in, "://");
    if (url_sep != NULL) {
        /* URL이면 경로의 마지막 조각을 토픽으로 본다 (쿼리·조각 제외) */
        const char *path = strchr(url_sep + 3, '/');
        if (path == NULL) {
            return false;
        }
        p = path + 1;
    }
    /* 쿼리·프래그먼트 앞까지 */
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
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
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
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_ntfy_override[0] != '\0') {
            if (effective != NULL && eff_len > 0) {
                snprintf(effective, eff_len, "%s", s_ntfy_override);
            }
            if (source != NULL && src_len > 0) {
                snprintf(source, src_len, "nvs");
            }
        } else if (s_snap.ntfy_topic[0] != '\0') {
            if (effective != NULL && eff_len > 0) {
                snprintf(effective, eff_len, "%s", s_snap.ntfy_topic);
            }
            if (source != NULL && src_len > 0) {
                snprintf(source, src_len, "gist");
            }
        }
        xSemaphoreGive(s_mtx);
        return;
    }
    /* 뮤텍스 전(或因 잠금 시간 초과): 잠금 없이 읽기만 한다 */
    if (s_ntfy_override[0] != '\0') {
        if (effective != NULL && eff_len > 0) {
            snprintf(effective, eff_len, "%s", s_ntfy_override);
        }
        if (source != NULL && src_len > 0) {
            snprintf(source, src_len, "nvs");
        }
    } else if (s_snap.ntfy_topic[0] != '\0') {
        if (effective != NULL && eff_len > 0) {
            snprintf(effective, eff_len, "%s", s_snap.ntfy_topic);
        }
        if (source != NULL && src_len > 0) {
            snprintf(source, src_len, "gist");
        }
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
            return false; /* 형식 오류 (허용: 영문·숫자·-·_ 1~64자 또는 https://ntfy.sh/<토픽>) */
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
    ESP_LOGI(TAG, "피클 ntfy 토픽 %s", next[0] ? "저장(NVS 오버라이드)" : "오버라이드 삭제(Gist 값 사용)");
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
    ESP_LOGI(TAG, "알림 주소 %s: %.80s", reset ? "기본값으로 되돌림" : "저장", next);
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

void status_client_refresh_now(void)
{
    status_client_request_refresh();
}

/* ---------- v0.7.0: gonibot-prices.json (매입가·납품단가·마진·매출 데이터) ----------
 *  - 비공개 Gist의 gonibot-prices.json을 같은 5분 주기에 함께 받는다.
 *    v0.7.0: 초경량 압축 스키마 약 1.5KB → v0.9.0: 시트 4곳 전체 JSON(64KB 이내, 15~60KB).
 *    v0.9.0 형식: {"u":..,"p":[..],"d":[..],"dl":[..],"s":{"j":{..},"g":{..},"dm":..,"dm_nov":..}}
 *    구 1.5KB 스키마(p·d·s 배열/딕셔너리)도 그대로 받아 준다.
 *  - 1차: GitHub Gist API(인증 불필요) 한 번으로 files["gonibot-prices.json"]["content"]를 꺼낸다
 *         — raw CDN 404·캐시 지연을 피한다. 2차 폴백: raw Gist URL 직접 GET (둘 다 PRICES_BODY_MAX=64KB 상한).
 *  - 받은 원문은 PSRAM 64KB 버퍼 2개(현재/수신)를 번갈아 쓰며, 두뇌(gpt-5.4-mini·Gemini) 시스템 프롬프트에
 *    원문 그대로 들어간다(audio.c). SD카드가 마운트돼 있으면 /sdcard/gonibot_prices.json에 백업한다. */
static char *s_prices_cur = NULL; /* 최신 원문 (PSRAM 64KB) */
static char *s_prices_new = NULL; /* 받는 중 버퍼 (PSRAM 64KB) */
static char *s_prices_api = NULL; /* Gist API 응답 전체 (PSRAM 128KB) */
static size_t s_prices_len = 0;
static prices_info_t s_pinfo;
static bool s_prices_sd_tried = false;

static char *prices_buf_alloc(size_t n, const char *what)
{
    bool in_psram = true;
    char *p = (char *)heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        in_psram = false;
        p = (char *)calloc(1, n);
    }
    if (p != NULL) {
        ESP_LOGI(TAG, "%s %u바이트 준비 (%s)", what, (unsigned)n, in_psram ? "PSRAM" : "내부RAM");
    } else {
        ESP_LOGE(TAG, "%s %u바이트 할당 실패", what, (unsigned)n);
    }
    return p;
}

void status_client_get_prices_info(prices_info_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        *out = s_pinfo;
        xSemaphoreGive(s_mtx);
    }
}

const char *status_client_prices_json(size_t *len_out)
{
    const char *p = NULL;
    size_t n = 0;
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_pinfo.valid && s_prices_cur != NULL) {
            p = s_prices_cur;
            n = s_prices_len;
        }
        xSemaphoreGive(s_mtx);
    } else if (s_pinfo.valid && s_prices_cur != NULL) {
        p = s_prices_cur;
        n = s_prices_len;
    }
    if (len_out != NULL) {
        *len_out = n;
    }
    return p;
}

static bool prices_have_data(void)
{
    return s_pinfo.valid;
}

/* JSON에서 updated 시각 / 매입 개수 / 납품 개수 / 납품장부 건수만 뽑는다.
 * v0.7.0 압축 스키마: {"u":"12-19 10:55","p":[[품명,원/kg,입고일]..],"d":[[거래처,품목,납품단가,원가,마진율]..],"s":{...}}
 * v0.9.0 시트 4곳 전체 스키마: p는 품목별 객체 배열(n,v,o,st,lp,pp,ld,cnt,w,avg_w,box_kg), d는 6칸 배열,
 *        dl은 11~12월 납품장부 [날짜,거래처,품목,kg,단가,금액,계산서상태,발행일,입금상태,비고] 배열, s.j·s.g는 {tot,days,avg,...,rows}.
 * v0.9.0: dl(납품장부) 건수도 센다 — 구 1.5KB 스키마에는 dl이 없으므로 없으면 0(하위 호환 100%).
 * (예전 긴 스키마 updated/purchase/delivery도 함께 받아 준다) */
static bool prices_parse_meta(const char *json, char *updated, size_t updated_len, int *purchase, int *delivery,
                              int *delivery_log)
{
    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        return false;
    }
    if (updated != NULL && updated_len > 0) {
        updated[0] = '\0';
    }
    *purchase = 0;
    *delivery = 0;
    if (delivery_log != NULL) {
        *delivery_log = 0;
    }
    const cJSON *ju = cJSON_GetObjectItemCaseSensitive(root, "u");
    if (!cJSON_IsString(ju)) {
        ju = cJSON_GetObjectItemCaseSensitive(root, "updated");
    }
    if (cJSON_IsString(ju) && ju->valuestring != NULL) {
        copy_utf8(updated, updated_len, ju->valuestring);
    }
    const cJSON *jp = cJSON_GetObjectItemCaseSensitive(root, "p");
    if (!cJSON_IsArray(jp)) {
        jp = cJSON_GetObjectItemCaseSensitive(root, "purchase");
    }
    const cJSON *jd = cJSON_GetObjectItemCaseSensitive(root, "d");
    if (!cJSON_IsArray(jd)) {
        jd = cJSON_GetObjectItemCaseSensitive(root, "delivery");
    }
    /* v0.9.0: 11~12월 납품장부 전체 건수 — 없으면 0 (구 스키마) */
    const cJSON *jdl = cJSON_GetObjectItemCaseSensitive(root, "dl");
    if (cJSON_IsArray(jdl) && delivery_log != NULL) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, jdl) {
            (*delivery_log)++;
        }
    }
    bool ok = false;
    if (cJSON_IsArray(jp) && cJSON_IsArray(jd)) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, jp) {
            (*purchase)++;
        }
        cJSON_ArrayForEach(it, jd) {
            (*delivery)++;
        }
        ok = true;
    }
    cJSON_Delete(root);
    return ok;
}

/* Gist API 응답에서 files["gonibot-prices.json"]["content"] 문자열을 꺼내 dst에 복사 */
static bool prices_extract_from_api(const char *api_json, char *dst, size_t dst_cap, size_t *out_len)
{
    cJSON *root = cJSON_Parse(api_json);
    if (root == NULL) {
        return false;
    }
    bool ok = false;
    const cJSON *files = cJSON_GetObjectItemCaseSensitive(root, "files");
    const cJSON *fp = (files != NULL) ? cJSON_GetObjectItemCaseSensitive(files, "gonibot-prices.json") : NULL;
    const cJSON *jc = (fp != NULL) ? cJSON_GetObjectItemCaseSensitive(fp, "content") : NULL;
    const cJSON *jt = (fp != NULL) ? cJSON_GetObjectItemCaseSensitive(fp, "truncated") : NULL;
    if (cJSON_IsString(jc) && jc->valuestring != NULL && !cJSON_IsTrue(jt)) {
        const size_t n = strlen(jc->valuestring);
        if (n > 0 && n < dst_cap) {
            memcpy(dst, jc->valuestring, n + 1);
            if (out_len != NULL) {
                *out_len = n;
            }
            ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}

/* HTTPS GET — 본문을 body(최대 body_cap-1)에 넣고 HTTP 상태를 돌려준다 (실패 시 0/-1) */
static int prices_http_get(const char *url, char *body, int body_cap, int *len_out)
{
    int status = 0;
    int len = 0;
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .buffer_size = 1024,
        .user_agent = "gonibot/" FW_VERSION,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        *len_out = 0;
        return -1;
    }
    esp_http_client_set_header(cli, "Cache-Control", "no-cache");
    esp_http_client_set_header(cli, "Pragma", "no-cache");
    esp_http_client_set_header(cli, "Accept", "application/vnd.github+json");
    if (esp_http_client_open(cli, 0) != ESP_OK) {
        esp_http_client_cleanup(cli);
        *len_out = 0;
        return 0;
    }
    esp_http_client_fetch_headers(cli);
    status = esp_http_client_get_status_code(cli);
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
    *len_out = len;
    return status;
}

/* SD 백업 저장: gonibot_prices.tmp → gonibot_prices.json */
static bool prices_save_sd(const char *json, size_t len)
{
    if (json == NULL || len == 0 || !sd_store_ready()) {
        return false;
    }
    FILE *fp = fopen(SD_PRICES_TMP, "wb");
    if (fp == NULL) {
        ESP_LOGW(TAG, "시세 SD 백업 열기 실패: %s", SD_PRICES_TMP);
        return false;
    }
    const size_t w = fwrite(json, 1, len, fp);
    fclose(fp);
    if (w != len) {
        remove(SD_PRICES_TMP);
        ESP_LOGW(TAG, "시세 SD 백업 쓰기 실패 (%u/%u바이트)", (unsigned)w, (unsigned)len);
        return false;
    }
    remove(SD_PRICES_FILE);
    if (rename(SD_PRICES_TMP, SD_PRICES_FILE) != 0) {
        remove(SD_PRICES_TMP);
        ESP_LOGW(TAG, "시세 SD 백업 이름 바꾸기 실패");
        return false;
    }
    return true;
}

/* SD 백업을 읽어 캐시를 채운다 (SD 준비된 뒤 한 번, 시세 데이터가 없을 때만) */
static bool prices_load_sd(void)
{
    if (!sd_store_ready()) {
        return false;
    }
    FILE *fp = fopen(SD_PRICES_FILE, "rb");
    if (fp == NULL) {
        return false;
    }
    if (s_prices_cur == NULL) {
        s_prices_cur = prices_buf_alloc(PRICES_BODY_MAX, "시세 버퍼");
    }
    if (s_prices_cur == NULL) {
        fclose(fp);
        return false;
    }
    const size_t n = fread(s_prices_cur, 1, PRICES_BODY_MAX - 1, fp);
    fclose(fp);
    if (n == 0) {
        return false;
    }
    s_prices_cur[n] = '\0';
    char upd[24] = "";
    int pc = 0;
    int dc = 0;
    int dlc = 0;
    if (!prices_parse_meta(s_prices_cur, upd, sizeof(upd), &pc, &dc, &dlc)) {
        return false;
    }
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        memset(&s_pinfo, 0, sizeof(s_pinfo));
        s_pinfo.valid = true;
        s_pinfo.last_ok = false;
        s_pinfo.on_sd = true;
        snprintf(s_pinfo.updated, sizeof(s_pinfo.updated), "%s", upd);
        s_pinfo.purchase_count = pc;
        s_pinfo.delivery_count = dc;
        s_pinfo.delivery_log_count = dlc;
        snprintf(s_pinfo.error, sizeof(s_pinfo.error), "SD 백업");
        s_prices_len = n;
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGI(TAG, "시세 SD 백업 불러옴: 매입 %d개 · 납품 %d개 · 납품장부 %d건 (%s, %u바이트)", pc, dc, dlc, upd,
             (unsigned)n);
    return true;
}

/* JSON 본문을 tmp로 해석. 성공하면 true */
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

    /* v0.4.0: 아침 브리핑 글 / 오디오 주소 (선택 필드) */
    const cJSON *jb = cJSON_GetObjectItemCaseSensitive(root, "briefing_text");
    if (cJSON_IsString(jb) && jb->valuestring != NULL) {
        copy_utf8(tmp->briefing_text, sizeof(tmp->briefing_text), jb->valuestring);
    }
    const cJSON *jba = cJSON_GetObjectItemCaseSensitive(root, "briefing_audio_url");
    if (cJSON_IsString(jba) && jba->valuestring != NULL &&
        (strncmp(jba->valuestring, "https://", 8) == 0 || strncmp(jba->valuestring, "http://", 7) == 0)) {
        copy_utf8(tmp->briefing_audio_url, sizeof(tmp->briefing_audio_url), jba->valuestring);
    }

    /* v0.6.0: 피클 명령 전달용 ntfy 토픽 (선택 필드, 형식이 틀리면 무시) */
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

/* v0.4.4: HTTPS 응답 헤더의 Date 를 잡아 SNTP 없이도 시각을 맞춘다 */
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

/* v0.4.13: 같은 초에 두 번 요청해도 CDN 캐시 키(?t=)가 반드시 달라지게 */
static unsigned long s_cache_bust = 0;

static bool fetch_once(void)
{
    char url[STATUS_URL_MAX];
    status_client_get_url(url, sizeof(url));

    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_snap.fetching = true;
        xSemaphoreGive(s_mtx);
    }

    /* v0.4.13: Gist RAW CDN 캐시(max-age=300) 우회.
     *  - 요청 URL은 기본 주소 그대로 두고, 요청 시에만 ?t=<epoch>을 붙인다 (기존 쿼리가 있으면 &t=)
     *  - time()이 아직 안 맞았거나 같은 초에 연속 요청돼도 매번 커지게 보정
     *  - 헤더에도 Cache-Control: no-cache / Pragma: no-cache */
    char full[STATUS_URL_MAX + 32];
    const time_t now_t = time(NULL);
    unsigned long bust = (now_t > 0) ? (unsigned long)now_t : 0;
    if (bust <= s_cache_bust) {
        bust = s_cache_bust + 1;
    }
    s_cache_bust = bust;
    snprintf(full, sizeof(full), "%s%ct=%lu", url, (strchr(url, '?') != NULL) ? '&' : '?', bust);
    const time_t now = now_t;

    /* v0.4.15: 본문·스냅샷 버퍼는 PSRAM 힙(status_fetch_buf_t)에 있다 — 스택에 올리지 않는다 */
    status_fetch_buf_t *fb = fetch_buf_get();
    char *body = (fb != NULL) ? fb->body : NULL;
    const int body_cap = (fb != NULL) ? (int)sizeof(fb->body) : 0;
    int len = 0;
    int status = 0;
    char errmsg[64] = "";
    status_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));

    if (body == NULL) { /* v0.4.15: PSRAM·내부RAM 모두에서 버퍼를 못 잡은 경우 */
        snprintf(errmsg, sizeof(errmsg), "요청 버퍼 없음");
        goto done;
    }

    esp_http_client_config_t cfg = {
        .url = full,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .buffer_size = 1024,
        .user_agent = "gonibot/" FW_VERSION,
        .event_handler = status_http_event,
        .user_data = &hdr,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        snprintf(errmsg, sizeof(errmsg), "HTTP 클라이언트 생성 실패");
        goto done;
    }
    /* v0.4.13: CDN이 낡은 응답을 돌려주지 않게 재검증을 요청한다 */
    esp_http_client_set_header(cli, "Cache-Control", "no-cache");
    esp_http_client_set_header(cli, "Pragma", "no-cache");

    if (esp_http_client_open(cli, 0) != ESP_OK) {
        snprintf(errmsg, sizeof(errmsg), "연결 실패");
        esp_http_client_cleanup(cli);
        goto done;
    }
    esp_http_client_fetch_headers(cli);
    status = esp_http_client_get_status_code(cli);
    /* v0.4.4: 200 OK 면 응답의 Date 헤더로 시각을 맞춘다 (아직 시각이 없을 때만) */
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

    status_snapshot_t *tmp = &fb->snap; /* v0.4.15: 스택 지역변수 → PSRAM 버퍼 */
    if (!parse_status_json(body, tmp)) {
        snprintf(errmsg, sizeof(errmsg), "JSON 해석 실패");
        goto done;
    }

    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        const uint32_t gen = s_snap.gen + 1;
        const bool fetching = s_snap.fetching;
        s_snap = *tmp;
        s_snap.gen = gen;
        s_snap.fetching = fetching;
        s_snap.last_ok = true;
        s_snap.last_status = status;
        s_snap.fetched_epoch = (int64_t)now;
        s_snap.error[0] = '\0';
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGI(TAG, "알림 갱신: 미입력 %d개, 납품 %d건 (%s)", tmp->missing_total, tmp->delivery_total,
             tmp->updated[0] != '\0' ? tmp->updated : "-");
    return true;

done:
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        s_snap.fetching = false;
        s_snap.last_ok = false;
        s_snap.last_status = status;
        snprintf(s_snap.error, sizeof(s_snap.error), "%s", errmsg);
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGW(TAG, "알림 요청 실패: %s", errmsg);
    return false;
}

/* v0.7.0: gonibot-prices.json을 받아 PSRAM 버퍼에 두고 SD에 백업한다
 *  1차 Gist API → files["gonibot-prices.json"]["content"], 실패하면 2차로 raw Gist URL 직접 GET */
static bool fetch_prices_once(void)
{
    if (s_prices_cur == NULL) {
        s_prices_cur = prices_buf_alloc(PRICES_BODY_MAX, "시세 버퍼");
    }
    if (s_prices_new == NULL) {
        s_prices_new = prices_buf_alloc(PRICES_BODY_MAX, "시세 수신 버퍼");
    }
    if (s_prices_api == NULL) {
        s_prices_api = prices_buf_alloc(PRICES_API_BODY_MAX, "Gist API 버퍼");
    }
    int status = 0;
    int len = 0;
    char errmsg[96] = "";
    bool sd_ok = false;
    bool got = false;

    if (s_prices_cur == NULL || s_prices_new == NULL || s_prices_api == NULL) {
        snprintf(errmsg, sizeof(errmsg), "시세 버퍼 없음");
        goto done;
    }

    /* Gist RAW CDN 캐시 우회 — status 요청과 같은 증가 카운터를 쓴다 */
    const time_t now_t = time(NULL);
    unsigned long bust = (now_t > 0) ? (unsigned long)now_t : 0;
    if (bust <= s_cache_bust) {
        bust = s_cache_bust + 1;
    }
    s_cache_bust = bust;

    /* 1차: Gist API 한 번으로 두 파일 중 gonibot-prices.json content를 꽂는다 */
    {
        char api_url[sizeof(GIST_API_URL) + 32];
        snprintf(api_url, sizeof(api_url), "%s?t=%lu", GIST_API_URL, bust);
        int alen = 0;
        status = prices_http_get(api_url, s_prices_api, PRICES_API_BODY_MAX, &alen);
        if (status == 200 && alen > 0 && alen < PRICES_API_BODY_MAX - 1) {
            size_t clen = 0;
            if (prices_extract_from_api(s_prices_api, s_prices_new, PRICES_BODY_MAX, &clen) && clen > 0) {
                len = (int)clen;
                got = true;
            } else {
                snprintf(errmsg, sizeof(errmsg), "API 응답에 prices content 없음");
            }
        } else if (status == 200 && alen > 0) {
            snprintf(errmsg, sizeof(errmsg), "API 응답이 너무 큼 (%d바이트)", alen);
        } else {
            snprintf(errmsg, sizeof(errmsg), "API HTTP %d", status);
        }
    }

    /* 2차 폴백: API가 실패하면 raw Gist URL을 직접 받는다 (압축 JSON이 그대로 본문) */
    if (!got) {
        char raw_url[sizeof(PRICES_URL_DEFAULT) + 32];
        snprintf(raw_url, sizeof(raw_url), "%s?t=%lu", PRICES_URL_DEFAULT, bust);
        int rlen = 0;
        status = prices_http_get(raw_url, s_prices_new, PRICES_BODY_MAX, &rlen);
        if (status == 200 && rlen > 0 && rlen < PRICES_BODY_MAX - 1) {
            len = rlen;
            got = true;
        } else {
            char raw_err[48];
            if (status == 200 && rlen > 0) {
                snprintf(raw_err, sizeof(raw_err), "raw 응답이 너무 큼 (%d바이트)", rlen);
            } else {
                snprintf(raw_err, sizeof(raw_err), "raw HTTP %d", status);
            }
            if (errmsg[0] != '\0') {
                const size_t el = strlen(errmsg);
                snprintf(errmsg + el, sizeof(errmsg) - el, ", %s", raw_err);
            } else {
                snprintf(errmsg, sizeof(errmsg), "%s", raw_err);
            }
        }
    }
    if (!got) {
        if (errmsg[0] == '\0') {
            snprintf(errmsg, sizeof(errmsg), "시세 없음");
        }
        goto done;
    }

    char upd[24] = "";
    int pc = 0;
    int dc = 0;
    int dlc = 0;
    if (!prices_parse_meta(s_prices_new, upd, sizeof(upd), &pc, &dc, &dlc)) {
        snprintf(errmsg, sizeof(errmsg), "JSON 해석 실패");
        goto done;
    }

    /* 현재 버퍼와 수신 버퍼를 맞바꿔 끼운다 (읽는 쪽은 이전 포인터를 그대로 쓸 수 있다) */
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        char *old = s_prices_cur;
        s_prices_cur = s_prices_new;
        s_prices_new = old;
        s_prices_len = (size_t)len;
        memset(&s_pinfo, 0, sizeof(s_pinfo));
        s_pinfo.valid = true;
        s_pinfo.last_ok = true;
        s_pinfo.last_status = status;
        s_pinfo.fetched_epoch = (int64_t)now_t;
        snprintf(s_pinfo.updated, sizeof(s_pinfo.updated), "%s", upd);
        s_pinfo.purchase_count = pc;
        s_pinfo.delivery_count = dc;
        s_pinfo.delivery_log_count = dlc;
        xSemaphoreGive(s_mtx);
    }
    sd_ok = prices_save_sd(s_prices_cur, (size_t)len);
    /* v0.9.3: 하루 1회(내용이 바뀐 날) 블랙박스 아카이브에 시세 스냅샷을 남긴다 */
    archive_prices_save(s_prices_cur, (size_t)len);
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        s_pinfo.on_sd = sd_ok;
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGI(TAG, "시세 갱신: 매입 %d개 · 납품 %d개 · 납품장부 %d건 (%s, %d바이트)%s", pc, dc, dlc, upd, len,
             sd_ok ? " · SD 백업" : "");
    return true;

done:
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        s_pinfo.last_ok = false;
        s_pinfo.last_status = status;
        snprintf(s_pinfo.error, sizeof(s_pinfo.error), "%s", errmsg);
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGW(TAG, "시세 요청 실패: %s", errmsg);
    return false;
}

static void status_task(void *arg)
{
    (void)arg;
    bool was_connected = false;
    int fail_streak = 0; /* v0.4.5: 연결 뒤 연속 실패 횟수 */

    while (true) {
        /* v0.7.0: SD카드가 준비되면 시세 백업을 한 번 불러 둔다 (시세 데이터가 없을 때만) */
        if (!prices_have_data() && !s_prices_sd_tried && sd_store_ready()) {
            s_prices_sd_tried = true;
            prices_load_sd();
        }
        if (wifi_mgr_state() != WIFI_MGR_CONNECTED) {
            was_connected = false;
            fail_streak = 0;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WAIT_WIFI_MS));
            continue;
        }
        if (!was_connected) {
            was_connected = true;
            fail_streak = 0;
            /* IP를 받은 직후에는 DNS가 아직일 수 있어 조금 기다린다 */
            vTaskDelay(pdMS_TO_TICKS(1500));
        }

        const bool ok = fetch_once();
        const bool pok = fetch_prices_once(); /* v0.7.0: 시세·매출 요약도 같은 주기로 */
        const bool all_ok = ok && pok;
        if (all_ok) {
            fail_streak = 0;
        } else {
            fail_streak++;
        }

        /* 성공 5분. 실패는 v0.4.5부터 연결 직후 15초 간격으로 최대 3회 빠르게 재시도하고
           (DNS·인터넷이 늦게 열릴 때 바로 복구), 그 뒤에는 1분 간격으로 계속 시도한다 */
        const uint32_t wait_ms = all_ok ? REFRESH_OK_MS :
                                 (fail_streak <= FAST_RETRIES ? REFRESH_ERR_FAST_MS : REFRESH_ERR_MS);
        uint32_t slept = 0;
        while (slept < wait_ms) {
            if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WAIT_STEP_MS)) > 0) {
                break; /* 지금 새로고침 요청 */
            }
            slept += WAIT_STEP_MS;
            if (wifi_mgr_state() != WIFI_MGR_CONNECTED) {
                break; /* 바깥 루프에서 끊김 처리 후 재연결 시 바로 폴링 */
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
    memset(&s_pinfo, 0, sizeof(s_pinfo));
    ESP_LOGI(TAG, "알림 폴링 시작 (5분마다): %.80s", s_url);
    ESP_LOGI(TAG, "시세 폴링 함께 시작 (5분마다): %s", PRICES_URL_DEFAULT);

    /* v0.4.6: 내부 SRAM 절약 — 알림 폴링 태스크는 플래시(NVS/SPIFFS)를 쓰지 않으므로 스택을 PSRAM에 둔다.
       (NVS 읽기 url_load()는 여기 메인 태스크에서 이미 끝난다.) 실패하면 내부 RAM으로 폴백한다.
       v0.4.15: 8KB → 12KB. 큰 지역 버퍼는 PSRAM 힙으로 옮겼지만, HTTPS(TLS) 핸드셰이크가
       요청 중에만 쓰는 스택까지 넉넉히 남기기 위해서다. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(status_task, "status", 12288, NULL, 3, &s_task,
                                                    tskNO_AFFINITY,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(status_task, "status", 12288, NULL, 3, &s_task);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "알림 태스크 생성 실패");
        s_task = NULL;
        s_started = false;
    }
}
