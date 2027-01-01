/* v2.0.0 — ntfy.sh 알림 수신 태스크
 * v2.0.22 — 본문 JSON repeats(정수 1~5, 그 밖은 기본 3회) · cmd/type "play_closing" 명령
 *           (즉시 Gist 재조회 후 마감 분석 1회 재생, 웹 [마감 분석 듣기]와 공용 경로) */
#include "ntfy_rx.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "brief_player.h"
#include "sd_store.h"
#include "status_client.h"
#include "timesync.h"
#include "ui.h"
#include "wifi_mgr.h"

static const char *TAG = "ntfy";

#define NTFY_LINE_MAX   4096
#define NTFY_RX_CHUNK   1024
#define NTFY_EAGAIN_MAX 2
#define WAV_MAX_BYTES   AUDIO_WAV_BUF_MAX

static volatile bool s_connected = false;
static volatile uint32_t s_rx_count = 0;
static char s_topic[72] = "";
static char s_last_id[32] = "";
static char s_last_title[48] = "";
static char s_last_error[64] = "";
static volatile int64_t s_last_rx_epoch = 0;

static void *big_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = malloc(n);
    }
    return p;
}

static int64_t http_fetch_headers_retry(esp_http_client_handle_t cli)
{
    int64_t r = 0;
    for (int i = 0; i <= 2; i++) {
        r = esp_http_client_fetch_headers(cli);
        if (r != -(int64_t)ESP_ERR_HTTP_EAGAIN) {
            break;
        }
    }
    return r;
}

/* WAV를 PSRAM에 1번만 받는다 (최대 2.5MB) */
static uint8_t *download_wav(const char *url, size_t *len_out)
{
    if (len_out) {
        *len_out = 0;
    }
    if (url == NULL || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) {
        return NULL;
    }
    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = url;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 30000;
    cfg.buffer_size = 4096;
    cfg.buffer_size_tx = 1024;
    cfg.max_redirection_count = 5;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        return NULL;
    }
    if (esp_http_client_open(cli, 0) != ESP_OK) {
        esp_http_client_cleanup(cli);
        return NULL;
    }
    (void)http_fetch_headers_retry(cli);
    const int status = esp_http_client_get_status_code(cli);
    if (status != 200) {
        ESP_LOGW(TAG, "알림 WAV 응답 HTTP %d", status);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)big_alloc(WAV_MAX_BYTES);
    if (buf == NULL) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }
    size_t got = 0;
    int eagain = 0;
    bool ok = true;
    while (got < WAV_MAX_BYTES) {
        const size_t remain = WAV_MAX_BYTES - got;
        const int want = (remain > 4096) ? 4096 : (int)remain;
        errno = 0;
        const int r = esp_http_client_read(cli, (char *)(buf + got), want);
        if (r < 0) {
            if (r == -ESP_ERR_HTTP_EAGAIN && eagain < NTFY_EAGAIN_MAX) {
                eagain++;
                continue;
            }
            ok = false;
            break;
        }
        if (r == 0) {
            break;
        }
        eagain = 0;
        got += (size_t)r;
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    if (!ok || got < 64 || memcmp(buf, "RIFF", 4) != 0) {
        heap_caps_free(buf);
        return NULL;
    }
    if (len_out) {
        *len_out = got;
    }
    return buf;
}

static void copy_field(char *dst, size_t cap, const cJSON *j)
{
    if (cJSON_IsString(j) && j->valuestring != NULL) {
        snprintf(dst, cap, "%s", j->valuestring);
    }
}

static bool starts_with_http(const char *s)
{
    return s != NULL && (strncmp(s, "https://", 8) == 0 || strncmp(s, "http://", 7) == 0);
}

/* v2.0.22: 본문 JSON repeats — 정수 1~NTFY_ALERT_REPEATS_MAX 일 때만 그 값을 쓰고,
 * 미지정·비정수(1.5·"1" 등)·범위 밖(0·6 이상)이면 기본 NTFY_ALERT_REPEATS 를 유지한다. */
static int parse_repeats(const cJSON *j)
{
    if (!cJSON_IsNumber(j)) {
        return NTFY_ALERT_REPEATS;
    }
    const double v = j->valuedouble;
    if (!(v >= 1.0 && v <= (double)NTFY_ALERT_REPEATS_MAX) || v != (double)(int)v) {
        return NTFY_ALERT_REPEATS;
    }
    return (int)v;
}

/* v2.0.22: cmd 또는 type 필드가 "play_closing" 인 명령인지 */
static bool is_play_closing_cmd(const cJSON *obj)
{
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(obj, "cmd");
    if (cJSON_IsString(cmd) && cmd->valuestring != NULL && strcmp(cmd->valuestring, "play_closing") == 0) {
        return true;
    }
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(obj, "type");
    return cJSON_IsString(type) && type->valuestring != NULL && strcmp(type->valuestring, "play_closing") == 0;
}

/* ntfy 메시지 한 건 처리: {"id","time","event","title","message",...} */
static void handle_message(const cJSON *root, int64_t connect_epoch)
{
    const cJSON *jid = cJSON_GetObjectItemCaseSensitive(root, "id");
    const cJSON *jtime = cJSON_GetObjectItemCaseSensitive(root, "time");
    char id[32] = "";
    copy_field(id, sizeof(id), jid);
    if (id[0] != '\0' && strcmp(id, s_last_id) == 0) {
        return; /* 같은 메시지 재수신 무시 */
    }
    if (cJSON_IsNumber(jtime) && connect_epoch > 0) {
        const int64_t t = (int64_t)jtime->valuedouble;
        if (t < connect_epoch - 10) {
            return; /* 재연결 직후 지난 알림 재울림 방지 */
        }
    }
    if (id[0] != '\0') {
        snprintf(s_last_id, sizeof(s_last_id), "%s", id);
    }

    char title[48] = "";
    char body[160] = "";
    char audio_url[STATUS_URL_MAX] = "";
    int repeats = NTFY_ALERT_REPEATS;
    bool play_closing = is_play_closing_cmd(root);
    copy_field(title, sizeof(title), cJSON_GetObjectItemCaseSensitive(root, "title"));
    copy_field(body, sizeof(body), cJSON_GetObjectItemCaseSensitive(root, "message"));
    copy_field(audio_url, sizeof(audio_url), cJSON_GetObjectItemCaseSensitive(root, "audio_url"));

    /* 본문이 JSON이면 {title, text|message|body, audio_url, repeats, cmd|type}을 꺼낸다 */
    const size_t blen = strlen(body);
    if (blen >= 2 && body[0] == '{' && body[blen - 1] == '}') {
        cJSON *mj = cJSON_Parse(body);
        if (mj != NULL) {
            char t2[160] = "";
            copy_field(t2, sizeof(t2), cJSON_GetObjectItemCaseSensitive(mj, "title"));
            if (t2[0] != '\0') {
                snprintf(title, sizeof(title), "%s", t2);
            }
            const cJSON *bt = cJSON_GetObjectItemCaseSensitive(mj, "text");
            if (!cJSON_IsString(bt)) {
                bt = cJSON_GetObjectItemCaseSensitive(mj, "message");
            }
            if (!cJSON_IsString(bt)) {
                bt = cJSON_GetObjectItemCaseSensitive(mj, "body");
            }
            if (cJSON_IsString(bt) && bt->valuestring != NULL) {
                snprintf(body, sizeof(body), "%s", bt->valuestring);
            } else {
                body[0] = '\0';
            }
            const cJSON *ba = cJSON_GetObjectItemCaseSensitive(mj, "audio_url");
            if (!cJSON_IsString(ba)) {
                ba = cJSON_GetObjectItemCaseSensitive(mj, "audio");
            }
            if (!cJSON_IsString(ba)) {
                ba = cJSON_GetObjectItemCaseSensitive(mj, "wav_url");
            }
            if (cJSON_IsString(ba) && ba->valuestring != NULL && starts_with_http(ba->valuestring)) {
                snprintf(audio_url, sizeof(audio_url), "%s", ba->valuestring);
            }
            repeats = parse_repeats(cJSON_GetObjectItemCaseSensitive(mj, "repeats"));
            if (is_play_closing_cmd(mj)) {
                play_closing = true;
            }
            cJSON_Delete(mj);
        }
    }
    /* v2.0.22: play_closing 명령은 본문이 비어 있어도(예: {"cmd":"play_closing"}) 버리지 않는다 —
     * 빈 메시지 early return 보다 먼저 분기한다. 즉시 Gist 재조회 후 마감 분석 1회 재생,
     * 제목 규칙·음성 없음 안내는 웹 [마감 분석 듣기]와 같은 공용 경로가 정한다. */
    if (play_closing) {
        s_rx_count++;
        s_last_rx_epoch = (timesync_valid()) ? (int64_t)time(NULL) : 0;
        sd_log("NTFY", "play_closing 수신 id=%s — 마감 분석 즉시 갱신·재생", id);
        brief_closing_result_t res;
        brief_player_play_closing_latest("ntfy play_closing", &res);
        snprintf(s_last_title, sizeof(s_last_title), "%.40s", res.title[0] != '\0' ? res.title : "마감 분석");
        return;
    }
    if (title[0] == '\0') {
        snprintf(title, sizeof(title), "%s", "고니봇 알림");
    }
    if (body[0] == '\0' && !starts_with_http(audio_url)) {
        return; /* 빈 메시지 */
    }

    snprintf(s_last_title, sizeof(s_last_title), "%.40s", title);
    s_rx_count++;
    s_last_rx_epoch = (timesync_valid()) ? (int64_t)time(NULL) : 0;

    uint8_t *wav = NULL;
    size_t wav_len = 0;
    if (starts_with_http(audio_url)) {
        sd_log("NTFY", "수신 id=%s title=%s — WAV 다운로드 시작", id, title);
        wav = download_wav(audio_url, &wav_len);
        if (wav == NULL) {
            sd_log("NTFY", "WAV 다운로드 실패 — 딩동·팝업만 재생");
        }
    }
    sd_log("NTFY", "알림 재생: title=%s body=%.60s audio=%uKB repeats=%d", title, body, (unsigned)(wav_len / 1024),
           (wav != NULL) ? repeats : 1);
    if (!brief_player_play_alert(wav, wav_len, (wav != NULL) ? repeats : 1, title, body)) {
        if (wav != NULL) {
            heap_caps_free(wav);
        }
        ui_show_popup(title, body, NTFY_POPUP_MS);
        brief_player_play_dingdong();
    }
}

/* SSE 한 줄 처리 */
static void handle_line(const char *line, int64_t connect_epoch)
{
    while (*line == ' ' || *line == '\t' || *line == '\r') {
        line++;
    }
    if (*line != '{') {
        return; /* 빈 줄·주석 */
    }
    cJSON *root = cJSON_Parse(line);
    if (root == NULL) {
        return;
    }
    const cJSON *jev = cJSON_GetObjectItemCaseSensitive(root, "event");
    const char *ev = (cJSON_IsString(jev) && jev->valuestring != NULL) ? jev->valuestring : "message";
    if (strcmp(ev, "message") == 0) {
        handle_message(root, connect_epoch);
    } else if (strcmp(ev, "open") == 0) {
        ESP_LOGI(TAG, "ntfy 스트림 열림");
    }
    cJSON_Delete(root);
}

static void ntfy_task(void *arg)
{
    (void)arg;
    char *linebuf = (char *)big_alloc(NTFY_LINE_MAX);
    char *chunk = (char *)big_alloc(NTFY_RX_CHUNK);
    if (linebuf == NULL || chunk == NULL) {
        ESP_LOGE(TAG, "ntfy 버퍼 할당 실패");
        vTaskDelete(NULL);
        return;
    }
    char cur_topic[72] = "";
    while (true) {
        if (wifi_mgr_state() != WIFI_MGR_CONNECTED) {
            s_connected = false;
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        char topic[72] = "";
        status_client_get_ntfy_topic(topic, sizeof(topic));
        if (topic[0] == '\0') {
            snprintf(s_last_error, sizeof(s_last_error), "ntfy topic 없음");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        snprintf(cur_topic, sizeof(cur_topic), "%s", topic);
        snprintf(s_topic, sizeof(s_topic), "%s", topic);

        char url[160];
        snprintf(url, sizeof(url), "%s/%s/json?since=latest", NTFY_HOST, cur_topic);
        esp_http_client_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.url = url;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.timeout_ms = 90000; /* ntfy keepalive(약 30~45초)보다 길게 */
        cfg.buffer_size = 2048;
        cfg.buffer_size_tx = 1024;
        cfg.user_agent = "gonibot/" FW_VERSION;
        esp_http_client_handle_t cli = esp_http_client_init(&cfg);
        if (cli == NULL) {
            snprintf(s_last_error, sizeof(s_last_error), "http init 실패");
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }
        esp_http_client_set_header(cli, "Accept", "application/x-ndjson");
        if (esp_http_client_open(cli, 0) != ESP_OK) {
            snprintf(s_last_error, sizeof(s_last_error), "연결 실패");
            snprintf(s_last_error + strlen(s_last_error), sizeof(s_last_error) - strlen(s_last_error), " (%s)", cur_topic);
            esp_http_client_cleanup(cli);
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }
        (void)http_fetch_headers_retry(cli);
        const int status = esp_http_client_get_status_code(cli);
        if (status != 200) {
            snprintf(s_last_error, sizeof(s_last_error), "HTTP %d", status);
            esp_http_client_close(cli);
            esp_http_client_cleanup(cli);
            sd_log("NTFY", "구독 실패 HTTP %d topic=%s", status, cur_topic);
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        s_connected = true;
        s_last_error[0] = '\0';
        const int64_t connect_epoch = timesync_valid() ? (int64_t)time(NULL) : 0;
        sd_log("NTFY", "구독 시작 topic=%s (since=latest)", cur_topic);
        ESP_LOGI(TAG, "ntfy 구독 시작: %s", url);

        size_t llen = 0;
        while (true) {
            if (wifi_mgr_state() != WIFI_MGR_CONNECTED) {
                break;
            }
            char t2[72] = "";
            status_client_get_ntfy_topic(t2, sizeof(t2));
            if (strcmp(t2, cur_topic) != 0) {
                break; /* 토픽 변경 */
            }
            errno = 0;
            const int r = esp_http_client_read(cli, chunk, NTFY_RX_CHUNK);
            if (r < 0) {
                if (r == -ESP_ERR_HTTP_EAGAIN) {
                    continue;
                }
                break;
            }
            if (r == 0) {
                break; /* 서버가 끊음/타임아웃 */
            }
            for (int i = 0; i < r; i++) {
                const char c = chunk[i];
                if (c == '\n') {
                    linebuf[llen] = '\0';
                    handle_line(linebuf, connect_epoch);
                    llen = 0;
                } else if (llen + 1 < NTFY_LINE_MAX) {
                    linebuf[llen++] = c;
                } else {
                    llen = 0; /* 너무 긴 줄은 버린다 */
                }
            }
        }
        s_connected = false;
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void ntfy_rx_init(void)
{
    /* v2.0.2: PSRAM 스택 — 내부 SRAM 10,240B 확보.
     *  - 이 태스크는 ntfy.sh HTTPS 구독·WAV 다운로드(PSRAM)·SD 로그(sd_log)만 한다. NVS·SPI 플래시 쓰기는 없다.
     *    (v2.0.22 play_closing 의 status_client_refresh_now 는 notify+대기만 하고, 실제 Gist fetch 는
     *     status 태스크가 하며, brief_player_play_closing_latest 도 팝업·SD 로그·재생 요청만 한다)
     *    (SD 카드 FATFS 쓰기는 SDMMC 드라이버가 내부 DMA 버퍼로 처리하고 SPI 플래시 캐시를 건드리지 않는다)
     *  - ESP-IDF 에서 PSRAM 스택 태스크가 NVS/OTA 같은 SPI 플래시 연산을 부르면 캐시 정지 assert 로 죽으므로,
     *    이 태스크 안에는 앞으로도 NVS·OTA·플래시 파일시스템 호출을 넣지 않는다.
     *  - PSRAM 할당 실패 시 내부 SRAM 스택으로 폴백한다. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(ntfy_task, "ntfy", NTFY_RX_STACK, NULL, 4, NULL, tskNO_AFFINITY,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(ntfy_task, "ntfy", NTFY_RX_STACK, NULL, 4, NULL);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "ntfy 태스크 생성 실패");
    } else {
        ESP_LOGI(TAG, "ntfy 수신 태스크 시작 (스택 %d, PSRAM 우선 · 실패 시 내부 SRAM, since=latest)", NTFY_RX_STACK);
    }
}

void ntfy_rx_get_status(ntfy_rx_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->connected = s_connected;
    char eff[NTFY_TOPIC_BUF] = "";
    status_client_get_ntfy_topic(eff, sizeof(eff));
    out->topic_set = eff[0] != '\0';
    snprintf(out->topic, sizeof(out->topic), "%s", eff[0] ? eff : s_topic);
    out->rx_count = s_rx_count;
    snprintf(out->last_id, sizeof(out->last_id), "%s", s_last_id);
    snprintf(out->last_title, sizeof(out->last_title), "%s", s_last_title);
    snprintf(out->last_error, sizeof(out->last_error), "%s", s_last_error);
    out->last_rx_epoch = s_last_rx_epoch;
}
