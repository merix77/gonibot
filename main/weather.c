/*
 * 공릉동 현재 날씨 — Open-Meteo (https://open-meteo.com, 키 불필요)
 *
 *   GET https://api.open-meteo.com/v1/forecast
 *       ?latitude=37.6234&longitude=127.0770
 *       &current=temperature_2m,weather_code&timezone=Asia%2FSeoul
 *
 * 응답 예: {"current":{"time":"2026-12-17T08:45","temperature_2m":5.2,"weather_code":61}}
 *
 * 부팅 후 Wi-Fi가 붙으면 1회, 그 뒤 20분마다 갱신한다.
 */
#include "weather.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "timesync.h"
#include "wifi_mgr.h"

static const char *TAG = "weather";

#define WEATHER_URL \
    "https://api.open-meteo.com/v1/forecast" \
    "?latitude=37.6234&longitude=127.0770" \
    "&current=temperature_2m,weather_code&timezone=Asia%2FSeoul"

#define REFRESH_OK_S   (20 * 60)
#define REFRESH_ERR_S  (15) /* v0.4.1: 부팅 직후 실패해도 15초 뒤 다시 시도 */
#define REFRESH_ERR_SLOW_S (30) /* v0.4.5: 빠른 재시도 3회를 넘긴 뒤에는 30초마다 */
#define FAST_RETRIES   3    /* v0.4.5: Wi-Fi 연결 직후 실패하면 15초 간격으로 이 횟수만큼 빨리 재시도 */
#define WAIT_WIFI_MS   2000

static volatile int s_temp_x10 = 0;
static volatile int s_code = -1; /* -1 = 아직 값 없음 */

/* v0.4.5: /api/info·/api/status 진단용 마지막 실패 사유 (성공하면 빈 문자열) */
static char s_last_err[48] = "";
const char *weather_last_error(void)
{
    return s_last_err;
}
static void set_err(const char *msg)
{
    snprintf(s_last_err, sizeof(s_last_err), "%s", (msg == NULL) ? "" : msg);
}

static bool s_task_started = false;

static const struct {
    int code;
    const char *kr;
} s_wmo[] = {
    {0, "맑음"},
    {1, "대체로 맑음"},
    {2, "구름 조금"},
    {3, "흐림"},
    {45, "안개"},
    {48, "안개"},
    {51, "이슬비"},
    {53, "이슬비"},
    {55, "이슬비"},
    {56, "어는 이슬비"},
    {57, "어는 이슬비"},
    {61, "약한 비"},
    {63, "비"},
    {65, "강한 비"},
    {66, "어는 비"},
    {67, "어는 비"},
    {71, "약한 눈"},
    {73, "눈"},
    {75, "강한 눈"},
    {77, "눈날림"},
    {80, "약한 소나기"},
    {81, "소나기"},
    {82, "강한 소나기"},
    {85, "눈 소나기"},
    {86, "눈 소나기"},
    {95, "천둥번개"},
    {96, "우박 동반 천둥"},
    {99, "우박 동반 천둥"},
};

const char *weather_code_kr(int code)
{
    for (size_t i = 0; i < sizeof(s_wmo) / sizeof(s_wmo[0]); i++) {
        if (s_wmo[i].code == code) {
            return s_wmo[i].kr;
        }
    }
    return "날씨";
}

bool weather_get(int *temp_c, int *code)
{
    const int c = s_code;
    if (c < 0) {
        return false;
    }
    if (temp_c != NULL) {
        const int x10 = s_temp_x10;
        /* 0.5℃ 반올림 (음수도 자연스럽게) */
        *temp_c = (x10 >= 0) ? (x10 + 5) / 10 : -((-x10 + 5) / 10);
    }
    if (code != NULL) {
        *code = c;
    }
    return true;
}

/* v0.4.4: HTTPS 응답 헤더의 Date 를 잡아 SNTP 없이도 시각을 맞춘다 */
typedef struct {
    char date[48];
} weather_hdr_t;

static esp_err_t weather_http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key != NULL && evt->header_value != NULL &&
        strcasecmp(evt->header_key, "Date") == 0) {
        weather_hdr_t *h = (weather_hdr_t *)evt->user_data;
        if (h != NULL) {
            snprintf(h->date, sizeof(h->date), "%s", evt->header_value);
        }
    }
    return ESP_OK;
}

static bool fetch_once(void)
{
    char body[1024];
    int len = 0;
    weather_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));

    esp_http_client_config_t cfg = {
        .url = WEATHER_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .buffer_size = 2048, /* v0.4.1: 512는 일부 응답 헤더에서 실패할 수 있어 키웠다 */
        .user_agent = "gonibot/0.4",
        .event_handler = weather_http_event,
        .user_data = &hdr,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        ESP_LOGW(TAG, "HTTP 클라이언트 생성 실패");
        set_err("client init failed");
        return false;
    }

    bool ok = false;
    int code = 0;
    float temp = 0.0f;
    bool have_temp = false, have_code = false;

    const esp_err_t open_err = esp_http_client_open(cli, 0);
    if (open_err == ESP_OK) {
        esp_http_client_fetch_headers(cli);
        const int status = esp_http_client_get_status_code(cli);
        while (len < (int)sizeof(body) - 1) {
            const int r = esp_http_client_read(cli, body + len, (int)sizeof(body) - 1 - len);
            if (r <= 0) {
                break;
            }
            len += r;
        }
        body[len] = '\0';

        /* v0.4.4: 200 OK 면 응답의 Date 헤더로 시각을 맞춘다 (아직 시각이 없을 때만) */
        if (status == 200 && hdr.date[0] != '\0' && !timesync_valid()) {
            timesync_set_from_http_date(hdr.date);
        }

        if (status == 200 && len > 0) {
            cJSON *root = cJSON_Parse(body);
            if (root != NULL) {
                const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
                const cJSON *jt = cJSON_GetObjectItemCaseSensitive(cur, "temperature_2m");
                const cJSON *jc = cJSON_GetObjectItemCaseSensitive(cur, "weather_code");
                if (cJSON_IsNumber(jt)) {
                    temp = (float)jt->valuedouble;
                    have_temp = true;
                }
                if (cJSON_IsNumber(jc)) {
                    code = jc->valueint;
                    have_code = true;
                }
                cJSON_Delete(root);
            }
        } else {
            ESP_LOGW(TAG, "날씨 응답 status=%d len=%d", status, len);
            snprintf(s_last_err, sizeof(s_last_err), "HTTP %d len %d", status, len);
        }
        esp_http_client_close(cli);
    } else {
        ESP_LOGW(TAG, "날씨 요청 실패 (연결): %s", esp_err_to_name(open_err));
        snprintf(s_last_err, sizeof(s_last_err), "connect: %s", esp_err_to_name(open_err));
    }
    esp_http_client_cleanup(cli);

    if (have_temp && have_code) {
        s_temp_x10 = (int)lroundf(temp * 10.0f);
        s_code = code;
        ok = true;
        s_last_err[0] = '\0';
        ESP_LOGI(TAG, "공릉동 %.1f℃ · %s (code %d)", (double)temp, weather_code_kr(code), code);
    } else if (s_last_err[0] == '\0') {
        snprintf(s_last_err, sizeof(s_last_err), "parse: no current data");
    }
    return ok;
}

static void weather_task(void *arg)
{
    (void)arg;
    bool first = true;
    int fail_streak = 0; /* v0.4.5: Wi-Fi 연결 후 연속 실패 횟수 */
    bool was_conn = false;

    while (true) {
        if (wifi_mgr_state() != WIFI_MGR_CONNECTED) {
            was_conn = false;
            vTaskDelay(pdMS_TO_TICKS(WAIT_WIFI_MS));
            continue;
        }
        if (!was_conn) {
            was_conn = true;
            fail_streak = 0; /* 새로 연결되면 빠른 재시도 횟수를 채운다 */
        }
        if (first) {
            /* IP를 받은 직후에는 DNS가 아직일 수 있어 조금 기다린다 */
            vTaskDelay(pdMS_TO_TICKS(1500));
            first = false;
        }
        const bool ok = fetch_once();
        if (ok) {
            fail_streak = 0;
            vTaskDelay(pdMS_TO_TICKS(REFRESH_OK_S * 1000));
            continue;
        }
        fail_streak++;
        /* v0.4.5: 실패 뒤 최소 15초. 연결 직후 빠른 재시도 3회까지는 15초,
           그 뒤에도 성공할 때까지 30초 간격으로 계속 시도한다 (영구 포기하지 않음) */
        const int wait_s = (fail_streak <= FAST_RETRIES) ? REFRESH_ERR_S : REFRESH_ERR_SLOW_S;
        ESP_LOGW(TAG, "날씨 재시도 %d/∞ — %d초 뒤 (%s)", fail_streak, wait_s, s_last_err);
        vTaskDelay(pdMS_TO_TICKS(wait_s * 1000));
    }
}

void weather_start(void)
{
    if (s_task_started) {
        return;
    }
    s_task_started = true;
    /* v0.4.6: 내부 SRAM 절약 — 날씨 태스크는 플래시(NVS/SPIFFS)를 쓰지 않으므로 스택 8KB를 PSRAM에 둔다.
       PSRAM 스택 생성이 실패하면 내부 RAM으로 폴백한다. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(weather_task, "weather", 8192, NULL, 3, NULL,
                                                    tskNO_AFFINITY,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(weather_task, "weather", 8192, NULL, 3, NULL);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "날씨 태스크 생성 실패");
        s_task_started = false;
    }
}
