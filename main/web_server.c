/*
 * 고니봇 로컬 웹 (http://<IP>/)
 *  - 눈 표정/색상 테스트
 *  - 마감·납품 알림 상태 확인 / 지금 새로고침 / 알림 주소 변경 (v0.3.0)
 *  - 화면 방향 0°/90°/180°/270° 설정 + 자동 회전 ON/OFF (v0.4.0)
 *  - 스피커 볼륨 · 브리핑 듣기 · 딩동 테스트 · 음성메모 녹음/목록/재생/다운로드 (v0.4.0)
 *  - OpenAI API 키 설정(NVS에만 저장) · 상시 호출어 "아리야" ON/OFF (v0.4.0, v0.4.16 호출어 변경)
 *  - .bin 파일 업로드 OTA
 *  - GitHub Releases 최신 릴리스 원클릭 OTA
 *  - Wi-Fi(SSID/비밀번호) 변경
 * SoftAP 설정 모드에서는 캡티브 포털(DNS)로 자동 안내한다.
 */
#include "web_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "bsp/esp-bsp.h"
#include "esp_http_server.h"

#include "app_config.h"
#include "ai_engine.h"
#include "alarm.h"
#include "archive_store.h"
#include "audio.h"
#include "autorot.h"
#include "eye.h"
#include "memo_store.h"
#include "memory_store.h"
#include "oai_key.h"
#include "ota_github.h"
#include "power.h"
#include "profile_store.h"
#include "sd_store.h"
#include "sound_pack.h"
#include "screen_rot.h"
#include "secrets_store.h"
#include "status_client.h"
#include "timesync.h"
#include "tts_cache.h"
#include "ui.h"
#include "voice.h"
#include "voice_memo.h"
#include "weather.h"
#include "wifi_mgr.h"

static const char *TAG = "web";

/* v0.9.5: main.c의 재부팅 원인 이름 (부팅 직후 esp_reset_reason()을 해석) */
const char *boot_reset_reason_name(esp_reset_reason_t r);

/* EMBED_FILES "web/index.html" → 심볼명은 파일명 기준(_binary_index_html_*) */
extern const uint8_t web_index_html_start[] asm("_binary_index_html_start");
extern const uint8_t web_index_html_end[] asm("_binary_index_html_end");

static httpd_handle_t s_server = NULL;

/* ---------- 캡티브 포털용 DNS ---------- */
static void dns_task(void *arg)
{
    (void)arg;
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "DNS 소켓 생성 실패");
        vTaskDelete(NULL);
        return;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "DNS 바인드 실패");
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    uint8_t buf[512];
    uint8_t resp[512];
    while (true) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        const int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &from_len);
        if (n < 12) {
            continue;
        }
        /* 질의 이름 끝 찾기 */
        int q = 12;
        while (q < n && buf[q] != 0) {
            q += buf[q] + 1;
        }
        q += 1 + 4;
        if (q + 16 > (int)sizeof(resp)) {
            continue;
        }
        memcpy(resp, buf, (size_t)q);
        resp[2] = 0x81; /* QR=1, RD 유지 */
        resp[3] = 0x80; /* RA=1, RCODE=0 */
        resp[6] = 0x00;
        resp[7] = 0x01; /* ANCOUNT=1 */
        resp[8] = 0x00;
        resp[9] = 0x00;
        resp[10] = 0x00;
        resp[11] = 0x00;
        int o = q;
        resp[o++] = 0xC0; /* 이름 포인터 */
        resp[o++] = 0x0C;
        resp[o++] = 0x00;
        resp[o++] = 0x01; /* A */
        resp[o++] = 0x00;
        resp[o++] = 0x01; /* IN */
        resp[o++] = 0x00;
        resp[o++] = 0x00;
        resp[o++] = 0x00;
        resp[o++] = 0x3C; /* TTL 60 */
        resp[o++] = 0x00;
        resp[o++] = 0x04;
        resp[o++] = 192;
        resp[o++] = 168;
        resp[o++] = 4;
        resp[o++] = 1;
        sendto(sock, resp, (size_t)o, 0, (struct sockaddr *)&from, from_len);
    }
}

/* ---------- 유틸 ---------- */
static void reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, (s != NULL) ? s : "{}");
    if (s != NULL) {
        cJSON_free(s);
    }
    return err;
}

static esp_err_t send_err(httpd_req_t *req, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "error", msg);
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* ---------- 파일 제공 ---------- */
static esp_err_t index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const size_t len = (size_t)(web_index_html_end - web_index_html_start);
    return httpd_resp_send(req, (const char *)web_index_html_start, len);
}

static esp_err_t portal_redirect(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t read_json_body(httpd_req_t *req, char *body, size_t body_len);

/* ---------- 마감·납품 알림 상태 ---------- */
static cJSON *status_to_json(void)
{
    /* v0.4.15 (긴급): 스냅샷이 1.8KB를 넘어 httpd 태스크 스택(8KB)에 올리면 위험하다.
     *  PSRAM 힙에 잡고 다 쓰면 바로 돌려준다. (PSRAM이 막히면 내부 RAM으로 한 번 더 시도) */
    status_snapshot_t *st = (status_snapshot_t *)heap_caps_calloc(1, sizeof(*st),
                                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (st == NULL) {
        st = (status_snapshot_t *)heap_caps_calloc(1, sizeof(*st), MALLOC_CAP_8BIT);
    }
    if (st == NULL) {
        ESP_LOGE(TAG, "상태 스냅샷 버퍼 할당 실패");
        return NULL;
    }
    status_client_get(st);
    char url[STATUS_URL_MAX];
    status_client_get_url(url, sizeof(url));

    cJSON *s = cJSON_CreateObject();
    cJSON_AddBoolToObject(s, "valid", st->valid);
    cJSON_AddBoolToObject(s, "fetching", st->fetching);
    cJSON_AddBoolToObject(s, "last_ok", st->last_ok);
    cJSON_AddNumberToObject(s, "last_status", st->last_status);
    cJSON_AddStringToObject(s, "updated", st->updated);
    cJSON_AddNumberToObject(s, "fetched", (double)st->fetched_epoch);
    cJSON_AddNumberToObject(s, "now", (double)timesync_epoch());
    cJSON_AddStringToObject(s, "error", st->error);
    cJSON_AddStringToObject(s, "url", url);
    cJSON_AddNumberToObject(s, "missing_total", st->missing_total);
    cJSON_AddNumberToObject(s, "delivery_total", st->delivery_total);
    cJSON_AddStringToObject(s, "briefing_text", st->briefing_text);
    cJSON_AddStringToObject(s, "briefing_audio_url", st->briefing_audio_url);
    /* v0.6.0: 피클 명령 전달용 ntfy 토픽 (지금 쓰는 값 + 출처 nvs/gist) */
    {
        char ntfy_eff[NTFY_TOPIC_BUF];
        char ntfy_src[8];
        status_client_get_ntfy_topic_info(ntfy_eff, sizeof(ntfy_eff), ntfy_src, sizeof(ntfy_src));
        cJSON_AddStringToObject(s, "ntfy_topic", ntfy_eff);
        cJSON_AddStringToObject(s, "ntfy_source", ntfy_src);
    }
    cJSON_AddStringToObject(s, "ntfy_gist_topic", st->ntfy_topic);

    /* v0.7.0: 비공개 Gist gonibot-prices.json (매입·납품·매출 요약) 수신 상태 */
    {
        prices_info_t pi;
        status_client_get_prices_info(&pi);
        cJSON *pr = cJSON_AddObjectToObject(s, "prices");
        cJSON_AddBoolToObject(pr, "valid", pi.valid);
        cJSON_AddBoolToObject(pr, "last_ok", pi.last_ok);
        cJSON_AddBoolToObject(pr, "on_sd", pi.on_sd);
        cJSON_AddStringToObject(pr, "updated", pi.updated);
        cJSON_AddNumberToObject(pr, "purchase", pi.purchase_count);
        cJSON_AddNumberToObject(pr, "delivery", pi.delivery_count);
        cJSON_AddNumberToObject(pr, "fetched", (double)pi.fetched_epoch);
        cJSON_AddStringToObject(pr, "error", pi.error);
    }

    cJSON *miss = cJSON_AddArrayToObject(s, "missing");
    for (int i = 0; i < st->missing_count; i++) {
        cJSON_AddItemToArray(miss, cJSON_CreateString(st->missing[i]));
    }
    cJSON *dels = cJSON_AddArrayToObject(s, "deliveries");
    for (int i = 0; i < st->delivery_count; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "date", st->deliveries[i].date);
        cJSON_AddStringToObject(it, "client", st->deliveries[i].client);
        cJSON_AddNumberToObject(it, "count", st->deliveries[i].count);
        cJSON_AddNumberToObject(it, "kg", (double)st->deliveries[i].kg);
        cJSON_AddItemToArray(dels, it);
    }
    heap_caps_free(st);
    return s;
}

static esp_err_t api_status_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON *s = status_to_json();
    cJSON_AddItemToObject(o, "status", s);
    /* v0.4.5 진단: 외부 연결이 막혔을 때 원인을 바로 가릴 수 있게 최상위에도 넣는다 */
    cJSON_AddStringToObject(o, "weather_err", weather_last_error());
    cJSON_AddStringToObject(o, "time_src", timesync_source());
    cJSON_AddBoolToObject(o, "time_valid", timesync_valid());
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* POST /api/status/refresh — 지금 바로 Gist를 다시 받는다 (v0.4.13: status_client_refresh_now) */
static esp_err_t api_status_refresh_post(httpd_req_t *req)
{
    status_client_refresh_now();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* POST /api/status/url  {"url":"https://..."}  (빈 문자열이면 기본 Gist 주소) */
static esp_err_t api_status_url_post(httpd_req_t *req)
{
    char body[512];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *ju = cJSON_GetObjectItemCaseSensitive(root, "url");
    const char *url = (cJSON_IsString(ju) && ju->valuestring != NULL) ? ju->valuestring : "";
    const bool ok = status_client_set_url(url);
    cJSON_Delete(root);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "url must start with http(s):// and be < 200 chars");
    }
    char cur[STATUS_URL_MAX];
    status_client_get_url(cur, sizeof(cur));
    cJSON_AddStringToObject(o, "url", cur);
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* POST /api/ntfy_topic  {"topic":"..."}  (빈 문자열이면 NVS 오버라이드 삭제 → Gist ntfy_topic 사용). v0.6.0 */
static esp_err_t api_ntfy_topic_post(httpd_req_t *req)
{
    char body[256];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *jt = cJSON_GetObjectItemCaseSensitive(root, "topic");
    const char *topic = (cJSON_IsString(jt) && jt->valuestring != NULL) ? jt->valuestring : "";
    const bool ok = status_client_set_ntfy_topic(topic);
    cJSON_Delete(root);

    char eff[NTFY_TOPIC_BUF];
    char src[8];
    status_client_get_ntfy_topic_info(eff, sizeof(eff), src, sizeof(src));
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddStringToObject(o, "ntfy_topic", eff);
    cJSON_AddStringToObject(o, "ntfy_source", src);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "topic must be 1~64 chars of letters, digits, - or _ (or https://ntfy.sh/<topic>)");
    }
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* ---------- v0.6.5: 알람·타이머 목록·삭제 ---------- */

/* POST /api/alarm/delete  {"slot": 2}  또는  {"all": true}
 * 목록 조회는 GET /api/info의 alarms 배열([{slot,kind,target,time,desc}])을 본다. */
static esp_err_t api_alarm_delete_post(httpd_req_t *req)
{
    char body[128];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    int canceled = 0;
    bool ok = false;
    const cJSON *jall = cJSON_GetObjectItemCaseSensitive(root, "all");
    if (cJSON_IsTrue(jall)) {
        canceled = alarm_cancel_all();
        ok = true;
    } else {
        const cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "slot");
        if (cJSON_IsNumber(js)) {
            canceled = alarm_cancel_slot(js->valueint);
            ok = canceled > 0;
        }
    }
    cJSON_Delete(root);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "canceled", canceled);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "slot not found or missing");
    }
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* ---------- 화면 방향 (0/90/180/270) ---------- */
/* POST /api/rotate?deg=90 */
static esp_err_t api_rotate_post(httpd_req_t *req)
{
    char query[64];
    char val[16];
    int deg = -1;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "deg", val, sizeof(val)) == ESP_OK) {
        deg = atoi(val);
    }
    if (deg != 0 && deg != 90 && deg != 180 && deg != 270) {
        return send_err(req, "deg=0|90|180|270 required");
    }
    const bool ok = screen_rot_set(deg);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "deg", screen_rot_get());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "rotation unavailable");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- 상태 ---------- */

/* ---------- v0.9.4: AI 두뇌(LLM)·듣기(STT) 엔진 설정 ---------- */

/* /api/info의 "ai" 객체 — 지금 실제로 쓰는 조합과 키 설정 여부(끝 4자리만) */
static void ai_status_json(cJSON *o)
{
    char raw[16] = "";
    ai_engine_get_provider_raw(raw, sizeof(raw));
    char model_ov[AI_MODEL_MAX] = "";
    ai_engine_get_model(model_ov, sizeof(model_ov));
    const ai_prov_t prov = ai_engine_chat_provider();

    ai_chat_conf_t cc;
    ai_chat_conf_fill(&cc, prov, model_ov, false);
    ai_stt_conf_t sc;
    ai_stt_conf_fill(&sc, ai_engine_groq_set());

    char keybuf[AI_KEY_MAX + 1];
    char tail[8] = "";
    keybuf[0] = '\0';
    if (ai_engine_get_gem_key(keybuf, sizeof(keybuf))) {
        ai_engine_tail4(keybuf, tail, sizeof(tail));
        memset(keybuf, 0, sizeof(keybuf));
    }
    char gem_tail[8];
    snprintf(gem_tail, sizeof(gem_tail), "%s", tail);
    tail[0] = '\0';
    if (ai_engine_get_groq_key(keybuf, sizeof(keybuf))) {
        ai_engine_tail4(keybuf, tail, sizeof(tail));
        memset(keybuf, 0, sizeof(keybuf));
    }
    char groq_tail[8];
    snprintf(groq_tail, sizeof(groq_tail), "%s", tail);
    tail[0] = '\0';
    if (ai_engine_get_tavily_key(keybuf, sizeof(keybuf))) {
        ai_engine_tail4(keybuf, tail, sizeof(tail));
        memset(keybuf, 0, sizeof(keybuf));
    }

    ai_stats_t st;
    ai_engine_stats(&st);

    cJSON *a = cJSON_AddObjectToObject(o, "ai");
    cJSON_AddStringToObject(a, "prov", ai_prov_name(prov)); /* 지금 쓰는 두뇌 */
    cJSON_AddStringToObject(a, "prov_raw", raw);            /* 저장된 선택 (""=자동) */
    cJSON_AddStringToObject(a, "model", cc.model);
    cJSON_AddStringToObject(a, "model_override", model_ov);
    cJSON_AddBoolToObject(a, "oai_set", oai_key_is_set());
    cJSON_AddBoolToObject(a, "gem_set", ai_engine_gem_set());
    cJSON_AddStringToObject(a, "gem_tail", gem_tail);
    cJSON_AddBoolToObject(a, "groq_set", ai_engine_groq_set());
    cJSON_AddStringToObject(a, "groq_tail", groq_tail);
    /* v0.9.6: Tavily 검색 키 (무료 월 1,000건, 선택) */
    cJSON_AddBoolToObject(a, "tavily_set", ai_engine_tavily_set());
    cJSON_AddStringToObject(a, "tavily_tail", tail);
    cJSON_AddStringToObject(a, "stt_prov", sc.groq ? "groq" : "openai");
    cJSON_AddStringToObject(a, "stt_model", sc.model);
    cJSON_AddStringToObject(a, "tts_model", audio_tts_model_get()); /* v0.9.8: 실제 사용 중인 TTS 모델 */
    cJSON_AddStringToObject(a, "tts_voice", audio_tts_voice_get()); /* v0.9.8: 실제 사용 중인 TTS 성우 */
    cJSON_AddBoolToObject(a, "chat_ready", ai_engine_chat_ready());
    cJSON_AddBoolToObject(a, "stt_ready", ai_engine_stt_ready());
    cJSON_AddBoolToObject(a, "tts_ready", ai_engine_tts_ready());
    cJSON_AddNumberToObject(a, "chat_ok", (double)st.chat_ok);
    cJSON_AddNumberToObject(a, "chat_fail", (double)st.chat_fail);
    cJSON_AddNumberToObject(a, "fallback_ok", (double)st.fallback_ok);
    cJSON_AddNumberToObject(a, "stt_ok", (double)st.stt_ok);
    cJSON_AddNumberToObject(a, "stt_fail", (double)st.stt_fail);
    /* v0.9.5 진단 — 마지막 호출의 엔진·소요시간(ms)·HTTP 상태·폴백 여부 (/api/info·웹 카드 표시) */
    cJSON_AddStringToObject(a, "last_stt_prov", st.last_stt_prov);
    cJSON_AddStringToObject(a, "last_stt_model", st.last_stt_model);
    cJSON_AddBoolToObject(a, "last_stt_ok", st.last_stt_ok);
    cJSON_AddNumberToObject(a, "last_stt_status", st.last_stt_status);
    cJSON_AddNumberToObject(a, "last_stt_ms", (double)st.last_stt_ms);
    cJSON_AddStringToObject(a, "last_chat_prov", st.last_chat_prov);
    cJSON_AddStringToObject(a, "last_chat_model", st.last_chat_model);
    cJSON_AddBoolToObject(a, "last_chat_ok", st.last_chat_ok);
    cJSON_AddBoolToObject(a, "last_chat_fallback", st.last_chat_fallback);
    cJSON_AddBoolToObject(a, "last_chat_retry", st.last_chat_retry);
    cJSON_AddNumberToObject(a, "last_chat_status", st.last_chat_status);
    cJSON_AddNumberToObject(a, "last_chat_ms", (double)st.last_chat_ms);
    cJSON_AddStringToObject(a, "last_chat_stage", st.last_chat_stage);
    cJSON_AddStringToObject(a, "ground_state", st.ground_state[0] != '\0' ? st.ground_state : "try");
    /* v0.9.6: Tavily 실시간 검색 — 마지막 질문에서 사용 여부·성공·줄 수·소요 ms */
    cJSON_AddBoolToObject(a, "last_tavily_used", st.last_tavily_used);
    cJSON_AddBoolToObject(a, "last_tavily_ok", st.last_tavily_ok);
    cJSON_AddNumberToObject(a, "last_tavily_hits", st.last_tavily_hits);
    cJSON_AddNumberToObject(a, "last_tavily_ms", (double)st.last_tavily_ms);
    {
        uint32_t tts_ms = 0;
        bool tts_cache = false;
        audio_tts_last_info(&tts_ms, &tts_cache);
        cJSON_AddNumberToObject(a, "last_tts_ms", (double)tts_ms);
        cJSON_AddBoolToObject(a, "last_tts_cache", tts_cache);
    }
}

/* POST /api/ai  {prov?, gem_key?, groq_key?, model?} — v0.9.4 AI 엔진 설정
 *  없는 필드는 그대로 두고, 빈 문자열은 자동/삭제로 되돌린다. 키 값은 응답·로그에 남기지 않는다. */
static esp_err_t api_ai_post(httpd_req_t *req)
{
    char body[1024];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    bool ok = true;
    char msg[96] = "";

    const cJSON *jprov = cJSON_GetObjectItemCaseSensitive(root, "prov");
    if (cJSON_IsString(jprov) && jprov->valuestring != NULL && !ai_engine_set_provider(jprov->valuestring)) {
        ok = false;
        snprintf(msg, sizeof(msg), "두뇌는 openai·gemini·자동(빈 값) 중 하나여야 합니다");
    }
    const cJSON *jgem = cJSON_GetObjectItemCaseSensitive(root, "gem_key");
    if (cJSON_IsString(jgem) && jgem->valuestring != NULL && !ai_engine_set_gem_key(jgem->valuestring)) {
        ok = false;
        snprintf(msg, sizeof(msg), "Gemini 키 형식이 올바르지 않습니다 (20~200자)");
    }
    const cJSON *jgroq = cJSON_GetObjectItemCaseSensitive(root, "groq_key");
    if (cJSON_IsString(jgroq) && jgroq->valuestring != NULL && !ai_engine_set_groq_key(jgroq->valuestring)) {
        ok = false;
        snprintf(msg, sizeof(msg), "Groq 키 형식이 올바르지 않습니다 (20~200자)");
    }
    const cJSON *jtav = cJSON_GetObjectItemCaseSensitive(root, "tavily_key");
    if (cJSON_IsString(jtav) && jtav->valuestring != NULL && !ai_engine_set_tavily_key(jtav->valuestring)) {
        ok = false;
        snprintf(msg, sizeof(msg), "Tavily 키 형식이 올바르지 않습니다 (20~200자)");
    }
    const cJSON *jmodel = cJSON_GetObjectItemCaseSensitive(root, "model");
    if (cJSON_IsString(jmodel) && jmodel->valuestring != NULL && !ai_engine_set_model(jmodel->valuestring)) {
        ok = false;
        snprintf(msg, sizeof(msg), "모델 ID는 영문·숫자·. - _ : 만, 1~63자로 입력하세요");
    }
    cJSON_Delete(root);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", msg);
    }
    ai_status_json(o);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}


/* v0.6.6: SD카드 진단·활용 상태 (마운트 실패 esp_err_t 이름·코드·errno·힌트 포함) */
static cJSON *sd_to_json(void)
{
    cJSON *sd = cJSON_CreateObject();
    cJSON_AddBoolToObject(sd, "mounted", memo_store_mounted());
    cJSON_AddBoolToObject(sd, "on_sd", memo_store_on_sd());
    cJSON_AddBoolToObject(sd, "ready", sd_store_ready());
    cJSON_AddStringToObject(sd, "err_name", memo_store_sd_error_name());
    cJSON_AddNumberToObject(sd, "err_code", memo_store_sd_error_code());
    cJSON_AddNumberToObject(sd, "errno", memo_store_sd_errno());
    cJSON_AddStringToObject(sd, "err_hint", memo_store_sd_error_hint());
    cJSON_AddNumberToObject(sd, "total_kb", (double)memo_kb_of(memo_store_total_bytes())); /* v0.9.6: uint64_t KB */
    cJSON_AddNumberToObject(sd, "free_kb", (double)memo_kb_of(memo_store_free_bytes()));
    cJSON_AddBoolToObject(sd, "alarm_sound", sd_alarm_sound_exists());
    cJSON_AddNumberToObject(sd, "alarm_sound_size", (double)sd_alarm_sound_size());
    cJSON_AddBoolToObject(sd, "bg_exists", sd_bg_exists());
    cJSON_AddBoolToObject(sd, "bg_on", sd_bg_on_get());
    cJSON_AddNumberToObject(sd, "bg_size", (double)sd_bg_size());
    cJSON_AddNumberToObject(sd, "log_size", (double)sd_log_size());
    /* v0.9.3: TTS 오프라인 캐시 통계 · 효과음 팩 · 음성 메모 · 아카이브 */
    {
        tts_cache_stats_t ts;
        tts_cache_stats(&ts);
        cJSON_AddNumberToObject(sd, "tts_files", ts.files);
        cJSON_AddNumberToObject(sd, "tts_bytes", (double)ts.bytes);
        cJSON_AddNumberToObject(sd, "tts_hits", ts.hits);
        cJSON_AddNumberToObject(sd, "tts_misses", ts.misses);
        cJSON_AddNumberToObject(sd, "tts_limit_files", ts.limit_files);
        cJSON_AddNumberToObject(sd, "tts_text_max", ts.text_max);
    }
    cJSON_AddNumberToObject(sd, "sounds", snd_count());
    cJSON_AddBoolToObject(sd, "snd_ready", snd_ready());
    cJSON_AddStringToObject(sd, "snd_alarm", snd_selected(SND_SLOT_ALARM));
    cJSON_AddStringToObject(sd, "snd_chime", snd_selected(SND_SLOT_CHIME));
    cJSON_AddStringToObject(sd, "snd_wake", snd_selected(SND_SLOT_WAKE));
    cJSON_AddNumberToObject(sd, "vm_count", vm_count());
    cJSON_AddBoolToObject(sd, "vm_ready", vm_ready());
    cJSON_AddBoolToObject(sd, "vm_recording", vm_rec_active());
    cJSON_AddNumberToObject(sd, "vm_rec_ms", (double)vm_rec_elapsed_ms());
    cJSON_AddBoolToObject(sd, "archive_ready", archive_ready());
    cJSON_AddBoolToObject(sd, "profile_exists", profile_exists());
    return sd;
}

static esp_err_t api_info_get(httpd_req_t *req)
{
    power_info_t p;
    power_read(&p);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ver", FW_VERSION);
    /* v0.9.5: 직전 재부팅 원인 (POWERON·PANIC·TASK_WDT·BROWNOUT 등) — 크래시 재부팅 추적 */
    {
        const esp_reset_reason_t rr = esp_reset_reason();
        cJSON_AddStringToObject(o, "reset_reason", boot_reset_reason_name(rr));
        cJSON_AddNumberToObject(o, "reset_reason_code", (int)rr);
    }
    cJSON_AddStringToObject(o, "mode", (wifi_mgr_state() == WIFI_MGR_CONNECTED) ? "sta" : "setup");
    cJSON_AddStringToObject(o, "ssid", wifi_mgr_ssid());
    cJSON_AddStringToObject(o, "ip", wifi_mgr_ip());
    cJSON_AddNumberToObject(o, "rssi", wifi_mgr_rssi());
    cJSON_AddNumberToObject(o, "bat", p.percent);
    cJSON_AddNumberToObject(o, "mvolt", p.millivolt);
    cJSON_AddBoolToObject(o, "charging", p.charging);
    cJSON_AddBoolToObject(o, "vbus", p.vbus); /* v0.5.0: USB 전원 연결 여부 */
    cJSON_AddBoolToObject(o, "present", p.present);
    cJSON_AddStringToObject(o, "ap_ssid", AP_SSID);
    cJSON_AddStringToObject(o, "expr", eye_expr_key(eye_get_expression()));
    cJSON_AddStringToObject(o, "color", eye_color_key(eye_get_color()));
    cJSON_AddStringToObject(o, "eye_theme", eye_theme_key(eye_get_theme())); /* v0.9.7: emo|mini|orange */
    cJSON_AddBoolToObject(o, "night_mode", ui_night_mode_get());           /* v0.9.7: 자동 야간모드 설정 */
    cJSON_AddBoolToObject(o, "night_active", ui_night_active());           /* v0.9.7: 지금 야간 밝기로 낮춰져 있음 */
    cJSON_AddNumberToObject(o, "brightness", ui_night_brightness());        /* v0.9.7: 현재 백라이트 % */
    cJSON_AddStringToObject(o, "screen", ui_mode_key());
    cJSON_AddNumberToObject(o, "slot", wifi_mgr_active_slot() + 1); /* 0 = 없음 */
    cJSON_AddNumberToObject(o, "rotate", screen_rot_get());
    cJSON_AddBoolToObject(o, "auto_rot", screen_rot_auto_get());
    cJSON_AddBoolToObject(o, "rot_swap", screen_rot_swap_get());
    cJSON_AddNumberToObject(o, "rot_frames", (double)screen_rot_frames()); /* v0.4.2/v0.4.3 진단: 내보낸 조각 수 */
    cJSON_AddNumberToObject(o, "rot_skips", (double)screen_rot_skips());   /* v0.4.3: 슬롯 초과로 건너뛴 조각 */
    cJSON_AddNumberToObject(o, "rot_errors", (double)screen_rot_errors()); /* v0.4.3: 전송 실패 횟수 */
    cJSON_AddNumberToObject(o, "rot_last_err", screen_rot_last_error());   /* v0.4.3: 마지막 실패 esp_err_t */
    cJSON_AddNumberToObject(o, "rot_tile_max", (double)screen_rot_tile_max()); /* v0.4.3: 가장 큰 조각(bytes) */
    cJSON_AddNumberToObject(o, "rot_csync_err", (double)screen_rot_csync_errors()); /* v0.4.5: PSRAM 캐시 동기화 실패 횟수 */
    /* v0.4.6 진단: 내부 SRAM·DMA 여유와 화면 내부 DMA 전송 버퍼 상태 */
    cJSON_AddNumberToObject(o, "heap_int", (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "heap_int_max", (double)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(o, "heap_dma", (double)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    cJSON_AddNumberToObject(o, "heap_psram", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddBoolToObject(o, "rot_dma_ok", screen_rot_dma_ok());
    cJSON_AddNumberToObject(o, "rot_dma_bytes", (double)screen_rot_dma_bytes());
    cJSON_AddNumberToObject(o, "rot_dma_tiles", (double)screen_rot_dma_tiles());
    cJSON_AddBoolToObject(o, "imu", autorot_available());
    {
        /* v0.4.1: 실기기에서 센서 축을 확인할 수 있게 마지막 가속도를 같이 내린다 */
        float ax = 0, ay = 0, az = 0;
        const bool ok = autorot_get_accel(&ax, &ay, &az);
        cJSON_AddBoolToObject(o, "imu_ok", ok);
        cJSON_AddNumberToObject(o, "imu_ax", ok ? (double)ax : 0.0);
        cJSON_AddNumberToObject(o, "imu_ay", ok ? (double)ay : 0.0);
        cJSON_AddNumberToObject(o, "imu_az", ok ? (double)az : 0.0);
    }
    cJSON_AddBoolToObject(o, "weather_ok", weather_get(NULL, NULL));
    cJSON_AddStringToObject(o, "weather_err", weather_last_error()); /* v0.4.5: 마지막 날씨 실패 사유 */
    cJSON_AddStringToObject(o, "time_src", timesync_source());       /* v0.4.5: none|nvs|sntp|http */
    cJSON_AddBoolToObject(o, "time_valid", timesync_valid());
    cJSON_AddNumberToObject(o, "vol", audio_volume_get());
    cJSON_AddBoolToObject(o, "spk_eq", audio_spk_eq_get()); /* v0.9.8: 스피커 저음 컷 EQ ON/OFF */
    cJSON_AddBoolToObject(o, "oai_key_set", oai_key_is_set());
    cJSON_AddBoolToObject(o, "hotword", voice_hotword_get());
    ai_status_json(o); /* v0.9.4: 두뇌·듣기·말하기 조합과 키 설정 여부 */
    {
        char ntfy_eff[NTFY_TOPIC_BUF];
        status_client_get_ntfy_topic(ntfy_eff, sizeof(ntfy_eff));
        cJSON_AddBoolToObject(o, "ntfy_topic_set", ntfy_eff[0] != '\0'); /* v0.6.0: 피클 명령 토픽 설정됨 */
    }
    cJSON_AddItemToObject(o, "status", status_to_json());
    /* v0.6.6: SD카드 진단(SD카드 활용 4종 상태 포함) */
    cJSON_AddItemToObject(o, "sd", sd_to_json());

    /* v0.6.5: 보드 자체 알람·타이머 목록 (target 빠른 순) */
    {
        cJSON *al = cJSON_AddArrayToObject(o, "alarms");
        int aslots[ALARM_MAX_SLOTS];
        const int n = alarm_collect(aslots, ALARM_MAX_SLOTS);
        const time_t now = timesync_epoch();
        for (int i = 0; i < n; i++) {
            alarm_slot_t it;
            if (!alarm_get(aslots[i], &it)) {
                continue;
            }
            cJSON *a = cJSON_CreateObject();
            cJSON_AddNumberToObject(a, "slot", aslots[i]);
            cJSON_AddStringToObject(a, "kind", (it.kind == ALARM_KIND_TIMER) ? "timer" : "alarm");
            cJSON_AddNumberToObject(a, "target", (double)it.target);
            char hhmm[16];
            char desc[96];
            alarm_format_kst(it.target, hhmm, sizeof(hhmm));
            alarm_describe(&it, now, desc, sizeof(desc));
            cJSON_AddStringToObject(a, "time", hhmm);
            cJSON_AddStringToObject(a, "desc", desc);
            cJSON_AddItemToArray(al, a);
        }
        cJSON_AddBoolToObject(o, "alarm_ringing", alarm_ring_active());
    }

    {
        voice_status_t vs;
        voice_get_status(&vs);
        cJSON *v = cJSON_AddObjectToObject(o, "voice");
        cJSON_AddStringToObject(v, "state", vs.state);
        cJSON_AddBoolToObject(v, "recording", vs.recording);
        cJSON_AddNumberToObject(v, "record_sec", vs.record_sec);
        cJSON_AddNumberToObject(v, "last_memo_id", vs.last_memo_id);
        cJSON_AddStringToObject(v, "last_text", vs.last_text);
        cJSON_AddStringToObject(v, "last_error", vs.last_error);
        cJSON_AddBoolToObject(v, "oai_key_set", vs.oai_key_set);
        cJSON_AddBoolToObject(v, "hotword", vs.hotword);
        /* v0.4.7 진단 — 마이크가 실제로 얼마 크기로 듣는지, VAD가 언제 걸렸는지 */
        cJSON_AddNumberToObject(v, "mic_rms", vs.mic_rms);
        cJSON_AddNumberToObject(v, "mic_rms_peak", vs.mic_rms_peak);
        cJSON_AddNumberToObject(v, "noise_rms", vs.noise_rms);
        cJSON_AddNumberToObject(v, "vad_thresh", vs.vad_thresh);
        cJSON_AddNumberToObject(v, "mic_gain_db", vs.mic_gain_db);
        cJSON_AddNumberToObject(v, "vad_hits", (double)vs.vad_hits);
        cJSON_AddNumberToObject(v, "wake_hits", (double)vs.wake_hits);
        /* v0.9.13: 호출어 확인 STT 과금 안전장치 상태 — 웹 「호출어」 카드 한 줄 */
        cJSON_AddNumberToObject(v, "wake_stt_total", (double)vs.wake_stt_total);
        cJSON_AddNumberToObject(v, "wake_stt_hour", (double)vs.wake_stt_hour);
        cJSON_AddNumberToObject(v, "wake_stt_hour_paid", (double)vs.wake_stt_hour_paid);
        cJSON_AddNumberToObject(v, "wake_stt_max_hour", (double)vs.wake_stt_max_hour);
        cJSON_AddNumberToObject(v, "wake_stt_paid_max_hour", (double)vs.wake_stt_paid_max_hour);
        cJSON_AddNumberToObject(v, "wake_stt_wait_sec", vs.wake_stt_wait_sec);
        cJSON_AddNumberToObject(v, "wake_stt_rest_sec", vs.wake_stt_rest_sec);
        cJSON_AddBoolToObject(v, "wake_stt_paid_now", vs.wake_stt_paid_now);
        cJSON_AddStringToObject(v, "last_heard", vs.last_heard);
        /* v0.4.8 진단 — 메모 저장소·호출 응답 캐시 */
        cJSON_AddNumberToObject(v, "memo_count", vs.memo_count);
        cJSON_AddNumberToObject(v, "memo_free_kb", vs.memo_free_kb);
        cJSON_AddBoolToObject(v, "wake_reply_cached", vs.wake_reply_cached);
        cJSON_AddStringToObject(v, "memo_error", vs.memo_error);
        /* v0.5.0 — 즉석 음성 비서 답변 · SD카드 저장소 상태 */
        cJSON_AddStringToObject(v, "last_answer", vs.last_answer);
        cJSON_AddNumberToObject(v, "memo_total_kb", vs.memo_total_kb);
        cJSON_AddBoolToObject(v, "memo_on_sd", vs.memo_on_sd);
        cJSON_AddStringToObject(v, "storage",
                                !memo_store_mounted() ? "none" : (vs.memo_on_sd ? "sdcard" : "spiffs"));
        /* v0.9.5 진단: voice 태스크 남은 스택(바이트) */
        cJSON_AddNumberToObject(v, "stack_free", vs.stack_free);
    }

    cJSON *slots = cJSON_AddArrayToObject(o, "slots");
    for (int i = 0; i < wifi_mgr_slot_count(); i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "n", i + 1);
        cJSON_AddStringToObject(it, "ssid", wifi_mgr_slot_ssid(i));
        cJSON_AddBoolToObject(it, "active", wifi_mgr_active_slot() == i);
        cJSON_AddItemToArray(slots, it);
    }

    cJSON *ota = cJSON_AddObjectToObject(o, "ota");
    cJSON_AddNumberToObject(ota, "state", (int)ota_github_state());
    cJSON_AddNumberToObject(ota, "pct", ota_github_percent());
    cJSON_AddStringToObject(ota, "msg", ota_github_message());
    cJSON_AddStringToObject(ota, "latest", ota_github_latest());
    const esp_partition_t *run = esp_ota_get_running_partition();
    cJSON_AddStringToObject(ota, "slot", (run != NULL) ? run->label : "-");

    const esp_app_desc_t *app = esp_app_get_description();
    if (app != NULL) {
        cJSON_AddStringToObject(o, "built", app->date);
        cJSON_AddStringToObject(o, "idf", app->idf_ver);
    }

    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

static esp_err_t api_scan_get(httpd_req_t *req)
{
    char *buf = malloc(3072);
    if (buf == NULL) {
        return send_err(req, "no memory");
    }
    wifi_mgr_scan_json(buf, 3072);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_sendstr(req, buf);
    free(buf);
    return err;
}

/* ---------- 눈 표정/색상 ---------- */
static esp_err_t api_face_post(httpd_req_t *req)
{
    char query[96];
    char val[24];
    int expr = -1;
    int color = -1;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "expr", val, sizeof(val)) == ESP_OK) {
            expr = eye_expr_from_key(val);
        }
        if (httpd_query_key_value(query, "color", val, sizeof(val)) == ESP_OK) {
            color = eye_color_from_key(val);
        }
    }

    if (expr < 0 && color < 0) {
        return send_err(req, "expr or color required");
    }

    /* LVGL 락을 잡고 즉시 반영, 못 잡으면 LVGL 태스크로 예약.
       (예전 코드는 bsp_display_lock()의 반환값을 반대로 읽어 화면이 먹통이 됐다) */
    const bool applied = ui_apply_face(expr, color);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", applied);
    cJSON_AddStringToObject(o, "expr", eye_expr_key(eye_get_expression()));
    cJSON_AddStringToObject(o, "color", eye_color_key(eye_get_color()));
    cJSON_AddStringToObject(o, "screen", ui_mode_key());
    if (!applied) {
        cJSON_AddStringToObject(o, "error", "display busy");
    }
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    ESP_LOGI(TAG, "표정 요청 expr=%d color=%d → %s", expr, color, applied ? "ok" : "busy");
    return err;
}

/* ---------- Wi-Fi 슬롯(최대 3개) ---------- */

static int query_int(httpd_req_t *req, const char **keys, int nkeys, int def)
{
    char query[128];
    char val[16];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return def;
    }
    for (int i = 0; i < nkeys; i++) {
        if (httpd_query_key_value(query, keys[i], val, sizeof(val)) == ESP_OK) {
            return atoi(val);
        }
    }
    return def;
}

static esp_err_t read_json_body(httpd_req_t *req, char *body, size_t body_len)
{
    const int len = (int)req->content_len;
    if (len <= 0 || len >= (int)body_len) {
        return ESP_ERR_INVALID_SIZE;
    }
    int got = 0;
    while (got < len) {
        const int r = httpd_req_recv(req, body + got, (size_t)(len - got));
        if (r <= 0) {
            return ESP_FAIL;
        }
        got += r;
    }
    body[got] = '\0';
    return ESP_OK;
}

/* POST /api/wifi/slot?slot=1  {"ssid":"...","pass":"..."} */
static esp_err_t api_wifi_slot_post(httpd_req_t *req)
{
    static const char *keys[] = {"slot", "i"};
    const int slot = query_int(req, keys, 2, 0);
    if (slot < 0 || slot >= wifi_mgr_slot_count()) {
        return send_err(req, "bad slot");
    }

    char body[600];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    const cJSON *pass = cJSON_GetObjectItemCaseSensitive(root, "pass");
    if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0') {
        cJSON_Delete(root);
        return send_err(req, "ssid required");
    }
    const char *p = cJSON_IsString(pass) ? pass->valuestring : "";
    const esp_err_t err = wifi_mgr_slot_set(slot, ssid->valuestring, p);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        return send_err(req, "nvs save failed");
    }

    /* 설정 모드였다면 재부팅해서 저장된 슬롯으로 다시 붙는다.
       이미 연결돼 있으면 저장만 하고 연결은 사용자가 고른다. */
    const bool reboot = (wifi_mgr_state() != WIFI_MGR_CONNECTED);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "reboot", reboot);
    cJSON_AddNumberToObject(o, "slot", slot + 1);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);

    if (reboot) {
        ui_post_note("Wi-Fi saved. rebooting..");
        xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    }
    return send;
}

/* POST /api/wifi/slot/delete?slot=1 */
static esp_err_t api_wifi_slot_delete_post(httpd_req_t *req)
{
    static const char *keys[] = {"slot", "i"};
    const int slot = query_int(req, keys, 2, 0);
    if (slot < 0 || slot >= wifi_mgr_slot_count()) {
        return send_err(req, "bad slot");
    }
    const esp_err_t err = wifi_mgr_slot_clear(slot);
    if (err != ESP_OK) {
        return send_err(req, "nvs erase failed");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/wifi/connect?slot=1 (재부팅 없이 그 슬롯으로 전환) */
static esp_err_t api_wifi_connect_post(httpd_req_t *req)
{
    static const char *keys[] = {"slot", "i"};
    const int slot = query_int(req, keys, 2, 0);
    if (slot < 0 || slot >= wifi_mgr_slot_count()) {
        return send_err(req, "bad slot");
    }
    const esp_err_t err = wifi_mgr_connect_slot(slot);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", err == ESP_OK);
    cJSON_AddNumberToObject(o, "slot", slot + 1);
    if (err != ESP_OK) {
        cJSON_AddStringToObject(o, "error", "empty slot");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- 화면 모드 (시계 / 큰 눈) ---------- */
static esp_err_t api_mode_post(httpd_req_t *req)
{
    char query[64];
    char val[16];
    int mode = -1;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "m", val, sizeof(val)) == ESP_OK) {
        if (strcmp(val, "face") == 0 || strcmp(val, "eyes") == 0) {
            mode = UI_MODE_FACE;
        } else if (strcmp(val, "check") == 0) {
            mode = UI_MODE_CHECK;
        } else if (strcmp(val, "clock") == 0) {
            mode = UI_MODE_CLOCK;
        }
    }
    if (mode < 0) {
        return send_err(req, "m=clock|face|check required");
    }
    const bool applied = ui_apply_mode(mode);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", applied);
    cJSON_AddStringToObject(o, "screen", ui_mode_key());
    if (!applied) {
        cJSON_AddStringToObject(o, "error", "display busy");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- v0.4.0: 자동 회전 · 볼륨 · 음성 · 메모 · OpenAI 키 ---------- */

/* POST /api/autorot?on=1|0   또는   /api/autorot?swap=1|0  (90°↔270° 반전) */
static esp_err_t api_autorot_post(httpd_req_t *req)
{
    static const char *swap_keys[] = {"swap"};
    static const char *on_keys[] = {"on", "v"};
    const int swap = query_int(req, swap_keys, 1, -1);
    const int on = query_int(req, on_keys, 2, -1);

    bool ok = false;
    const char *err = NULL;
    if (swap == 0 || swap == 1) {
        ok = screen_rot_swap_set(swap != 0);
        if (!ok) {
            err = "nvs save failed";
        }
        /* 반전을 바꾸면 다음 판단 때 바로 적용되도록 화면을 다시 그린다 */
        if (ok) {
            ui_redraw_all();
        }
    } else if (on == 0 || on == 1) {
        ok = screen_rot_auto_set(on != 0);
        if (!ok) {
            err = "nvs save failed";
        }
    } else {
        return send_err(req, "on=0|1 or swap=0|1 required");
    }

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddBoolToObject(o, "auto_rot", screen_rot_auto_get());
    cJSON_AddBoolToObject(o, "rot_swap", screen_rot_swap_get());
    cJSON_AddBoolToObject(o, "imu", autorot_available());
    if (err != NULL) {
        cJSON_AddStringToObject(o, "error", err);
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- v0.9.7: 눈 테마 3종 · 자동 야간모드 ---------- */

/* POST /api/eye_theme?theme=emo|mini|orange — 눈 테마 선택 (NVS "eye_theme" 저장 + 바로 큰 눈으로 보여 줌) */
static esp_err_t api_eye_theme_post(httpd_req_t *req)
{
    char query[96];
    char val[24];
    int theme = -1;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "theme", val, sizeof(val)) == ESP_OK) {
            theme = eye_theme_from_key(val);
        } else if (httpd_query_key_value(query, "t", val, sizeof(val)) == ESP_OK) {
            theme = eye_theme_from_key(val);
        }
    }
    if (theme < 0) {
        return send_err(req, "theme=emo|mini|orange required");
    }
    const bool applied = ui_apply_eye_theme(theme);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", applied);
    cJSON_AddStringToObject(o, "eye_theme", eye_theme_key(eye_get_theme()));
    cJSON_AddStringToObject(o, "screen", ui_mode_key());
    if (!applied) {
        cJSON_AddStringToObject(o, "error", "display busy");
    }
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    ESP_LOGI(TAG, "눈 테마 요청 %s → %s", eye_theme_key(theme), applied ? "ok" : "busy");
    return err;
}

/* POST /api/night_mode?on=1|0 — 자동 야간모드(23:00~07:00 백라이트 18%) ON/OFF (NVS "night_mode") */
static esp_err_t api_night_mode_post(httpd_req_t *req)
{
    static const char *keys[] = {"on", "v"};
    const int on = query_int(req, keys, 2, -1);
    if (on != 0 && on != 1) {
        return send_err(req, "on=0|1 required");
    }
    const bool saved = ui_night_mode_set(on != 0);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", saved);
    cJSON_AddBoolToObject(o, "night_mode", ui_night_mode_get());
    cJSON_AddBoolToObject(o, "night_active", ui_night_active());
    cJSON_AddNumberToObject(o, "brightness", ui_night_brightness());
    if (!saved) {
        cJSON_AddStringToObject(o, "error", "nvs save failed");
    }
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    ESP_LOGI(TAG, "자동 야간모드 → %s", on ? "ON" : "OFF");
    return err;
}

/* POST /api/volume?vol=0..100  또는 JSON {"vol":70} */
static esp_err_t api_volume_post(httpd_req_t *req)
{
    static const char *keys[] = {"vol", "v"};
    int vol = query_int(req, keys, 2, -1);
    if (vol < 0) {
        char body[128];
        if (read_json_body(req, body, sizeof(body)) == ESP_OK) {
            cJSON *root = cJSON_Parse(body);
            if (root != NULL) {
                const cJSON *jv = cJSON_GetObjectItemCaseSensitive(root, "vol");
                if (cJSON_IsNumber(jv)) {
                    vol = jv->valueint;
                }
                cJSON_Delete(root);
            }
        }
    }
    if (vol < 0 || vol > 100) {
        return send_err(req, "vol=0..100 required");
    }
    const bool ok = audio_volume_set(vol);
    ui_show_volume_osd(audio_volume_get()); /* v0.6.2: 웹에서 바꿔도 기기 화면에 소리 크기 바 */
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "vol", audio_volume_get());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "nvs save failed");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/oai_key  {"key":"sk-..."}  (빈 키면 삭제). 키 값은 응답·로그에 남기지 않는다. */
static esp_err_t api_oai_key_post(httpd_req_t *req)
{
    char body[512];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *jk = cJSON_GetObjectItemCaseSensitive(root, "key");
    const char *key = (cJSON_IsString(jk) && jk->valuestring != NULL) ? jk->valuestring : "";
    const bool clearing = (key[0] == '\0');
    const bool ok = oai_key_set(key);
    cJSON_Delete(root);

    if (!ok) {
        return send_err(req, clearing ? "key erase failed" : "invalid key (20~200 chars)");
    }
    if (clearing && voice_hotword_get()) {
        voice_hotword_set(false); /* 키를 지우면 상시 호출어도 끈다 */
    }

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "oai_key_set", oai_key_is_set());
    cJSON_AddBoolToObject(o, "hotword", voice_hotword_get());
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* GET /api/voice/status */
static esp_err_t api_voice_status_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "oai_key_set", oai_key_is_set());
    cJSON_AddBoolToObject(o, "hotword", voice_hotword_get());
    cJSON_AddNumberToObject(o, "vol", audio_volume_get());
    voice_status_t vs;
    voice_get_status(&vs);
    cJSON *v = cJSON_AddObjectToObject(o, "voice");
    cJSON_AddStringToObject(v, "state", vs.state);
    cJSON_AddBoolToObject(v, "recording", vs.recording);
    cJSON_AddNumberToObject(v, "record_sec", vs.record_sec);
    cJSON_AddNumberToObject(v, "last_memo_id", vs.last_memo_id);
    cJSON_AddStringToObject(v, "last_text", vs.last_text);
    cJSON_AddStringToObject(v, "last_error", vs.last_error);
    cJSON_AddBoolToObject(v, "oai_key_set", vs.oai_key_set);
    cJSON_AddBoolToObject(v, "hotword", vs.hotword);
    /* v0.4.7 진단 — 마이크가 실제로 얼마 크기로 듣는지, VAD가 언제 걸렸는지 */
    cJSON_AddNumberToObject(v, "mic_rms", vs.mic_rms);
    cJSON_AddNumberToObject(v, "mic_rms_peak", vs.mic_rms_peak);
    cJSON_AddNumberToObject(v, "noise_rms", vs.noise_rms);
    cJSON_AddNumberToObject(v, "vad_thresh", vs.vad_thresh);
    cJSON_AddNumberToObject(v, "mic_gain_db", vs.mic_gain_db);
    cJSON_AddNumberToObject(v, "vad_hits", (double)vs.vad_hits);
    cJSON_AddNumberToObject(v, "wake_hits", (double)vs.wake_hits);
    /* v0.9.13: 호출어 확인 STT 과금 안전장치 상태 */
    cJSON_AddNumberToObject(v, "wake_stt_total", (double)vs.wake_stt_total);
    cJSON_AddNumberToObject(v, "wake_stt_hour", (double)vs.wake_stt_hour);
    cJSON_AddNumberToObject(v, "wake_stt_hour_paid", (double)vs.wake_stt_hour_paid);
    cJSON_AddNumberToObject(v, "wake_stt_max_hour", (double)vs.wake_stt_max_hour);
    cJSON_AddNumberToObject(v, "wake_stt_paid_max_hour", (double)vs.wake_stt_paid_max_hour);
    cJSON_AddNumberToObject(v, "wake_stt_wait_sec", vs.wake_stt_wait_sec);
    cJSON_AddNumberToObject(v, "wake_stt_rest_sec", vs.wake_stt_rest_sec);
    cJSON_AddBoolToObject(v, "wake_stt_paid_now", vs.wake_stt_paid_now);
    cJSON_AddStringToObject(v, "last_heard", vs.last_heard);
    /* v0.4.8 진단 — 메모 저장소·호출 응답 캐시 */
    cJSON_AddNumberToObject(v, "memo_count", vs.memo_count);
    cJSON_AddNumberToObject(v, "memo_free_kb", vs.memo_free_kb);
    cJSON_AddBoolToObject(v, "wake_reply_cached", vs.wake_reply_cached);
    cJSON_AddStringToObject(v, "memo_error", vs.memo_error);
    /* v0.5.0 — 즉석 음성 비서 답변 · SD카드 저장소 상태 */
    cJSON_AddStringToObject(v, "last_answer", vs.last_answer);
    cJSON_AddNumberToObject(v, "memo_total_kb", vs.memo_total_kb);
    cJSON_AddBoolToObject(v, "memo_on_sd", vs.memo_on_sd);
    cJSON_AddStringToObject(v, "storage",
                            !memo_store_mounted() ? "none" : (vs.memo_on_sd ? "sdcard" : "spiffs"));
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/voice/record?sec=10 — 녹음 시작 */
static esp_err_t api_voice_record_post(httpd_req_t *req)
{
    static const char *keys[] = {"sec", "s"};
    int sec = query_int(req, keys, 2, 0);
    if (sec <= 0 || sec > AUDIO_REC_MAX_SEC) {
        sec = AUDIO_REC_MAX_SEC;
    }
    const bool ok = voice_record_start(sec);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "sec", sec);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "voice busy");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/voice/stop — 녹음 일찍 끝내고 저장 */
static esp_err_t api_voice_stop_post(httpd_req_t *req)
{
    const bool ok = voice_record_stop();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/voice/cancel — 녹음 취소 (저장 안 함) */
static esp_err_t api_voice_cancel_post(httpd_req_t *req)
{
    const bool ok = voice_record_cancel();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/voice/hotword?on=1|0 — 상시 호출어 "아리야" ON/OFF */
static esp_err_t api_voice_hotword_post(httpd_req_t *req)
{
    static const char *keys[] = {"on", "v"};
    const int on = query_int(req, keys, 2, -1);
    if (on != 0 && on != 1) {
        return send_err(req, "on=0|1 required");
    }
    if (on == 1 && !ai_engine_stt_ready()) {
        return send_err(req, "음성인식 키(OpenAI 또는 Groq)를 먼저 저장하세요");
    }
    const bool ok = voice_hotword_set(on != 0);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddBoolToObject(o, "hotword", voice_hotword_get());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "nvs save failed");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/voice/dingdong — 스피커 테스트 */
static esp_err_t api_voice_dingdong_post(httpd_req_t *req)
{
    const bool ok = voice_play_dingdong();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "audio queue full");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/voice/briefing — 지금 브리핑 듣기 */
static esp_err_t api_voice_briefing_post(httpd_req_t *req)
{
    const bool ok = voice_play_briefing();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddStringToObject(o, "note", "브리핑 재생을 요청했습니다");
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "audio queue full");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/audio_cfg  {"spk_eq": true|false|0|1, "tts_model": "tts-1"|"tts-1-hd", "tts_voice": "alloy"...}
 *  v0.9.8 — 스피커 음질 EQ · TTS 모델 · 성우 설정. 없는 필드는 그대로 둔다. */
static esp_err_t api_audio_cfg_post(httpd_req_t *req)
{
    char body[512];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    bool ok = true;
    char msg[160] = "";

    const cJSON *jeq = cJSON_GetObjectItemCaseSensitive(root, "spk_eq");
    if (jeq != NULL) {
        int want = -1;
        if (cJSON_IsNumber(jeq)) {
            want = (jeq->valueint != 0) ? 1 : 0;
        } else if (cJSON_IsTrue(jeq)) {
            want = 1;
        } else if (cJSON_IsString(jeq) && jeq->valuestring != NULL) {
            const char *s = jeq->valuestring;
            if (strcmp(s, "1") == 0 || strcmp(s, "on") == 0 || strcmp(s, "true") == 0) {
                want = 1;
            } else if (strcmp(s, "0") == 0 || strcmp(s, "off") == 0 || strcmp(s, "false") == 0) {
                want = 0;
            }
        } else if (!cJSON_IsString(jeq) && !cJSON_IsNumber(jeq) && !cJSON_IsTrue(jeq)) {
            want = 0; /* JSON 불리언 false (cJSON_False) */
        }
        if (want < 0) {
            ok = false;
            snprintf(msg, sizeof(msg), "spk_eq는 0/1(true/false) 중 하나여야 합니다");
        } else if (!audio_spk_eq_set(want != 0)) {
            ok = false;
            snprintf(msg, sizeof(msg), "spk_eq 저장 실패 (NVS)");
        }
    }
    const cJSON *jm = cJSON_GetObjectItemCaseSensitive(root, "tts_model");
    if (cJSON_IsString(jm) && jm->valuestring != NULL && jm->valuestring[0] != '\0') {
        if (!audio_tts_model_set(jm->valuestring)) {
            ok = false;
            snprintf(msg, sizeof(msg), "tts_model은 tts-1 · tts-1-hd 중 하나여야 합니다");
        }
    }
    const cJSON *jv = cJSON_GetObjectItemCaseSensitive(root, "tts_voice");
    if (cJSON_IsString(jv) && jv->valuestring != NULL && jv->valuestring[0] != '\0') {
        if (!audio_tts_voice_set(jv->valuestring)) {
            ok = false;
            snprintf(msg, sizeof(msg), "tts_voice는 alloy·ash·coral·echo·fable·onyx·nova·sage·shimmer 중 하나여야 합니다");
        }
    }
    cJSON_Delete(root);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", msg);
    }
    cJSON_AddBoolToObject(o, "spk_eq", audio_spk_eq_get());
    cJSON_AddStringToObject(o, "tts_model", audio_tts_model_get());
    cJSON_AddStringToObject(o, "tts_voice", audio_tts_voice_get());
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    ESP_LOGI(TAG, "스피커 설정 → EQ %s · TTS %s/%s", audio_spk_eq_get() ? "ON" : "OFF", audio_tts_model_get(),
             audio_tts_voice_get());
    return send;
}

/* POST /api/audio/test?phrase=0|1 — 스피커 EQ·성우·모델 비교 청취용 테스트 멘트 재생 */
static esp_err_t api_audio_test_post(httpd_req_t *req)
{
    static const char *keys[] = {"phrase"};
    const int phrase = query_int(req, keys, 1, 0);
    const bool ok = voice_play_tts_test(phrase == 1 ? 1 : 0);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "phrase", phrase == 1 ? 1 : 0);
    cJSON_AddStringToObject(o, "note", "테스트 멘트를 재생합니다");
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "audio queue full");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/voice/play?i=0 — 기기 스피커로 메모 재생 (0 = 가장 최근) */
static esp_err_t api_voice_play_post(httpd_req_t *req)
{
    static const char *keys[] = {"i", "index"};
    const int index = query_int(req, keys, 2, 0);
    memo_info_t info;
    if (!memo_store_get(index, &info)) {
        return send_err(req, "memo not found");
    }
    const bool ok = voice_play_memo_index(index);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "id", info.id);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "audio queue full");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* GET /api/memos — 음성메모 목록 (최신순) */
static esp_err_t api_memos_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "mounted", memo_store_mounted());
    /* v0.5.0: SD카드 인식 여부·여유/전체 용량 */
    cJSON_AddBoolToObject(o, "on_sd", memo_store_on_sd());
    cJSON_AddStringToObject(o, "storage",
                            !memo_store_mounted() ? "none" : (memo_store_on_sd() ? "sdcard" : "spiffs"));
    cJSON_AddStringToObject(o, "root", memo_store_root());
    cJSON_AddNumberToObject(o, "free_kb", (double)memo_kb_of(memo_store_free_bytes()));
    cJSON_AddNumberToObject(o, "total_kb", (double)memo_kb_of(memo_store_total_bytes()));
    cJSON_AddStringToObject(o, "last_error", memo_store_last_error());
    /* v0.6.6: SD카드에 1000건까지 쌓여도 웹 목록은 최신 MEMO_WEB_LIST_MAX(30)건만 보여 준다 */
    cJSON_AddStringToObject(o, "sd_error", memo_store_sd_error_name());
    cJSON_AddStringToObject(o, "sd_error_hint", memo_store_sd_error_hint());
    cJSON *arr = cJSON_AddArrayToObject(o, "memos");
    const int n = memo_store_count();
    const int shown = (n < MEMO_WEB_LIST_MAX) ? n : MEMO_WEB_LIST_MAX;
    cJSON_AddNumberToObject(o, "total", n);
    cJSON_AddNumberToObject(o, "shown", shown);
    cJSON_AddNumberToObject(o, "limit", MEMO_WEB_LIST_MAX);
    for (int i = 0; i < shown; i++) {
        memo_info_t info;
        if (!memo_store_get(i, &info)) {
            continue;
        }
        cJSON *m = cJSON_CreateObject();
        cJSON_AddNumberToObject(m, "index", i);
        cJSON_AddNumberToObject(m, "id", info.id);
        cJSON_AddNumberToObject(m, "size", (double)info.size);
        cJSON_AddStringToObject(m, "text", info.text);
        char name[32];
        snprintf(name, sizeof(name), "memo_%04d.wav", info.id);
        cJSON_AddStringToObject(m, "name", name);
        cJSON_AddItemToArray(arr, m);
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* GET /api/memo?id=3[&dl=1] — WAV 재생/다운로드 */
static esp_err_t api_memo_get(httpd_req_t *req)
{
    static const char *keys[] = {"id"};
    const int id = query_int(req, keys, 1, 0);
    if (id <= 0) {
        return send_err(req, "id required");
    }
    int dl = 0;
    char query[64];
    char val[8];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "dl", val, sizeof(val)) == ESP_OK) {
        dl = atoi(val);
    }

    uint8_t *buf = NULL;
    size_t len = 0;
    if (!memo_store_read(id, &buf, &len)) {
        return send_err(req, "memo not found");
    }
    httpd_resp_set_type(req, "audio/wav");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char disp[64];
    snprintf(disp, sizeof(disp), "%s; filename=\"memo_%04d.wav\"", dl ? "attachment" : "inline", id);
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    const esp_err_t err = httpd_resp_send(req, (const char *)buf, (ssize_t)len);
    heap_caps_free(buf);
    return err;
}

/* ---------- v0.9.2: 아리 장기 기억 (지속 기억) ---------- */

/* GET /api/memories — {"ok":true,"backend":"SD|SPIFFS","count":N,"items":[{"id":1,"t":"...","ts":"..."}]} (최신순) */
static esp_err_t api_memories_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddStringToObject(o, "backend", mem_store_backend_name());
    cJSON_AddNumberToObject(o, "count", mem_store_count());
    cJSON *arr = cJSON_AddArrayToObject(o, "items");
    /* ari_mem_item_t 100개 ≅ 22KB — httpd 태스크(8KB) 스택에 두지 않고 PSRAM 힙에 잡는다 */
    ari_mem_item_t *items = (ari_mem_item_t *)heap_caps_malloc(sizeof(*items) * ARI_MEM_MAX,
                                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (items == NULL) {
        items = (ari_mem_item_t *)heap_caps_malloc(sizeof(*items) * ARI_MEM_MAX, MALLOC_CAP_8BIT);
    }
    if (items != NULL) {
        const int n = mem_store_list(items, ARI_MEM_MAX);
        for (int i = 0; i < n; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddNumberToObject(it, "id", items[i].id);
            cJSON_AddStringToObject(it, "t", items[i].t);
            cJSON_AddStringToObject(it, "ts", items[i].ts);
            cJSON_AddItemToArray(arr, it);
        }
        heap_caps_free(items);
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/memories  {"text":"..."} — 장기 기억 추가. 중복(완전 일치)은 기존 id를 돌려준다. */
static esp_err_t api_memories_post(httpd_req_t *req)
{
    char body[1024];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *jt = cJSON_GetObjectItemCaseSensitive(root, "text");
    const bool has_text = cJSON_IsString(jt) && jt->valuestring != NULL && jt->valuestring[0] != '\0';
    int id = 0;
    bool ok = false;
    if (has_text) {
        ok = mem_store_add(jt->valuestring, &id);
    }
    cJSON_Delete(root);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (ok) {
        cJSON_AddNumberToObject(o, "id", id);
    }
    cJSON_AddNumberToObject(o, "count", mem_store_count());
    cJSON_AddStringToObject(o, "backend", mem_store_backend_name());
    if (!ok) {
        const char *e = mem_store_last_error();
        cJSON_AddStringToObject(o, "error", has_text ? (e[0] != '\0' ? e : "save failed") : "text required");
    }
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* POST /api/memories/del  {"id": 3}  또는  {"all": true} — 장기 기억 삭제 */
static esp_err_t api_memories_del_post(httpd_req_t *req)
{
    char body[128];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    int deleted = 0;
    bool ok = false;
    const cJSON *jall = cJSON_GetObjectItemCaseSensitive(root, "all");
    if (cJSON_IsTrue(jall)) {
        deleted = mem_store_count();
        mem_store_clear();
        ok = true;
    } else {
        const cJSON *jid = cJSON_GetObjectItemCaseSensitive(root, "id");
        if (cJSON_IsNumber(jid) && mem_store_del_id(jid->valueint)) {
            deleted = 1;
            ok = true;
        }
    }
    cJSON_Delete(root);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "deleted", deleted);
    cJSON_AddNumberToObject(o, "count", mem_store_count());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "id not found or missing");
    }
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* ---------- v0.6.6: SD카드 활용 4종 (로그·알람음·배경·TTS 캐시 상태) ---------- */

/* 요청 본문을 SD카드 파일로 스트리밍 저장한다. 성공하면 받은 바이트 수, 실패하면 -1 + err */
static int recv_to_file(httpd_req_t *req, const char *path, size_t max_bytes, char *err, size_t errlen)
{
    const int total = (int)req->content_len;
    if (total <= 0) {
        snprintf(err, errlen, "Content-Length가 필요합니다");
        return -1;
    }
    if ((size_t)total > max_bytes) {
        snprintf(err, errlen, "파일이 너무 큽니다 (최대 %uKB)", (unsigned)(max_bytes / 1024));
        return -1;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        snprintf(err, errlen, "SD카드에 파일을 열지 못했습니다");
        return -1;
    }
    char *buf = (char *)malloc(2048);
    if (buf == NULL) {
        fclose(fp);
        remove(path);
        snprintf(err, errlen, "메모리 부족");
        return -1;
    }
    int remaining = total;
    int written = 0;
    while (remaining > 0) {
        const int want = (remaining < 2048) ? remaining : 2048;
        const int r = httpd_req_recv(req, buf, (size_t)want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        if (fwrite(buf, 1, (size_t)r, fp) != (size_t)r) {
            break;
        }
        written += r;
        remaining -= r;
    }
    fclose(fp);
    free(buf);
    if (written != total) {
        remove(path);
        snprintf(err, errlen, "업로드가 중간에 끊겼습니다 (%d/%d바이트)", written, total);
        return -1;
    }
    return written;
}

/* GET /api/sd/log?max=16384[&dl=1] — 오프라인 로그 최근 부분 보기/다운로드 */
static esp_err_t api_sd_log_get(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "SD카드가 없습니다 (SPIFFS 폴백 중)");
    }
    static const char *keys[] = {"max"};
    int max = query_int(req, keys, 1, 16384);
    if (max <= 0 || max > 65536) {
        max = 16384;
    }
    int dl = 0;
    char query[64];
    char val[8];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "dl", val, sizeof(val)) == ESP_OK) {
        dl = atoi(val);
    }
    size_t len = 0;
    char *buf = sd_log_read_tail((size_t)max, &len);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (dl) {
        httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"gonibot.log\"");
    }
    if (buf == NULL) {
        return httpd_resp_sendstr(req, "(로그가 비어 있거나 SD카드 로그 파일이 없습니다)\n");
    }
    const esp_err_t err = httpd_resp_send(req, buf, (ssize_t)len);
    heap_caps_free(buf);
    return err;
}

/* POST /api/sd/log/clear — 오프라인 로그 비우기 */
static esp_err_t api_sd_log_clear_post(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "SD카드가 없습니다 (SPIFFS 폴백 중)");
    }
    const bool ok = sd_log_clear();
    if (ok) {
        sd_log("LOG", "로그 비움 (웹)");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "로그 파일을 지우지 못했습니다");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sd/alarm-sound — 커스텀 알람음 WAV 업로드 (본문 = WAV, 최대 2MB) */
static esp_err_t api_sd_alarm_sound_post(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "SD카드가 없습니다 (SPIFFS 폴백 중)");
    }
    char err[96] = "";
    const int got = recv_to_file(req, SD_ALARM_TMP, SD_ALARM_MAX_BYTES, err, sizeof(err));
    if (got < 0) {
        return send_err(req, err);
    }
    if (got <= 44) {
        remove(SD_ALARM_TMP);
        return send_err(req, "WAV 파일이 너무 작습니다");
    }
    char werr[96] = "";
    if (!sd_wav_validate_file(SD_ALARM_TMP, werr, sizeof(werr))) {
        remove(SD_ALARM_TMP);
        return send_err(req, werr);
    }
    if (!sd_alarm_sound_install()) {
        return send_err(req, "알람음 파일을 저장하지 못했습니다");
    }
    sd_log("SD", "커스텀 알람음 업로드 %d바이트 (/sdcard/sounds/alarm.wav)", got);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "size", got);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sd/alarm-sound/delete — 커스텀 알람음 삭제 (기본 딩동으로 복귀) */
static esp_err_t api_sd_alarm_sound_delete_post(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "SD카드가 없습니다 (SPIFFS 폴백 중)");
    }
    const bool existed = sd_alarm_sound_exists();
    sd_alarm_sound_remove();
    if (existed) {
        sd_log("SD", "커스텀 알람음 삭제 → 기본 딩동");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "existed", existed);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sd/alarm-sound/test — 커스텀 알람음 테스트 재생 (없으면 딩동) */
static esp_err_t api_sd_alarm_sound_test_post(httpd_req_t *req)
{
    const bool ok = voice_play_alarm_sound_test();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddBoolToObject(o, "custom", sd_alarm_sound_exists());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", "audio queue full");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sd/bg/upload — 480×480 RGB565(460,800바이트) 배경 이미지 업로드 */
static esp_err_t api_sd_bg_upload_post(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "SD카드가 없습니다 (SPIFFS 폴백 중)");
    }
    if (req->content_len != SD_BG_BYTES) {
        return send_err(req, "480x480 RGB565(460800바이트)만 받습니다");
    }
    char err[96] = "";
    const int got = recv_to_file(req, SD_BG_TMP, SD_BG_BYTES, err, sizeof(err));
    if (got != SD_BG_BYTES) {
        remove(SD_BG_TMP);
        return send_err(req, err[0] != '\0' ? err : "배경 업로드 실패");
    }
    if (!sd_bg_install()) {
        return send_err(req, "배경 파일을 저장하지 못했습니다");
    }
    sd_bg_on_set(true);
    ui_wallpaper_refresh();
    sd_log("BG", "탁상시계 배경 업로드 %d바이트 → 적용", got);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "bytes", got);
    cJSON_AddBoolToObject(o, "on", true);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sd/bg?on=0|1 — 배경 적용/기본 검정으로 복귀 */
static esp_err_t api_sd_bg_post(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "SD카드가 없습니다 (SPIFFS 폴백 중)");
    }
    static const char *keys[] = {"on"};
    const int on = query_int(req, keys, 1, -1);
    if (on != 0 && on != 1) {
        return send_err(req, "on=0|1 required");
    }
    if (on == 1 && !sd_bg_exists()) {
        return send_err(req, "배경 이미지가 없습니다. 먼저 업로드하세요");
    }
    const bool saved = sd_bg_on_set(on != 0);
    ui_wallpaper_refresh();
    sd_log("BG", "탁상시계 배경 %s", on ? "적용" : "기본 검정으로 복귀");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", saved);
    cJSON_AddBoolToObject(o, "on", on != 0);
    cJSON_AddBoolToObject(o, "exists", sd_bg_exists());
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sd/bg/delete — 배경 이미지 삭제 */
static esp_err_t api_sd_bg_delete_post(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "SD카드가 없습니다 (SPIFFS 폴백 중)");
    }
    sd_bg_remove();
    sd_bg_on_set(false);
    ui_wallpaper_refresh();
    sd_log("BG", "탁상시계 배경 삭제 → 기본 검정");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- .bin 업로드 OTA ---------- */

/* v0.9.10: /api/ota 실패를 SD 로그([OTA])와 응답 JSON에 함께 남긴다.
 *  error  = 짧은 원인 키 (기존 문구 유지)
 *  detail = 수치·esp_err_t 이름을 담은 사람이 읽는 설명 */
static esp_err_t ota_fail(httpd_req_t *req, const char *error, const char *detail)
{
    ESP_LOGE(TAG, "OTA 업로드 실패: %s — %s", error, detail);
    sd_log("OTA", "업로드 실패: %s — %s", error, detail);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "error", error);
    cJSON_AddStringToObject(o, "detail", detail);
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

/* ==== OTA_RECV_PURE_BEGIN ==== */
/* v0.9.10: .bin 업로드 본문 수신 루프 — 호스트 단위 시험에서 그대로 컴파일한다.
 *  - HTTPD_SOCK_ERR_TIMEOUT(-2): recv_wait_timeout(8초)마다 한 번씩 오는 정상 대기.
 *    그 뒤 데이터가 다시 오면 이어진다. 다만 클라이언트가 죽어 반쯤 열린 소켓으로 무한정
 *    돌지 않도록 '연속' 타임아웃이 OTA_RECV_TIMEOUT_MAX(60회 ≈ 8분)에 이르면 멈춘다.
 *  - 0(상대가 닫음)·그 밖의 음수(소켓 오류)는 즉시 멈추고 어디까지 받았는지 돌려준다.
 *  반환값: 0 성공 · 1 연결 끊김(r==0) · 2 소켓 오류(r<0) · 3 수신 대기 초과 · 4 flash 쓰기 실패 */
#define OTA_RECV_TIMEOUT_MAX 60

static int ota_recv_and_write(httpd_req_t *req, esp_ota_handle_t handle, char *buf, size_t buf_len,
                              int total_len, int *written_out, int *last_r_out, int *timeouts_out,
                              esp_err_t *write_err_out)
{
    int remaining = total_len;
    int written = 0;
    int timeouts = 0;
    int consec = 0;
    int last_r = 0;
    int last_pct = -1;
    *write_err_out = ESP_OK;

    while (remaining > 0) {
        const int want = (remaining < (int)buf_len) ? remaining : (int)buf_len;
        const int r = httpd_req_recv(req, buf, (size_t)want);
        last_r = r;
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            timeouts++;
            consec++;
            if (consec >= OTA_RECV_TIMEOUT_MAX) {
                break; /* → 반환 3 (수신 대기 초과) */
            }
            continue;
        }
        if (r <= 0) {
            break; /* 0: 상대가 닫음 · 음수: 소켓 오류 */
        }
        consec = 0;
        const esp_err_t werr = esp_ota_write(handle, buf, (size_t)r);
        if (werr != ESP_OK) {
            *write_err_out = werr;
            break;
        }
        written += r;
        remaining -= r;
        const int pct = written * 100 / total_len;
        if (pct / 10 != last_pct / 10) {
            last_pct = pct;
            ESP_LOGI(TAG, "OTA 업로드 %d%%", pct);
            char note[32];
            snprintf(note, sizeof(note), "OTA %d%%", pct);
            ui_post_note(note);
        }
    }
    *written_out = written;
    *last_r_out = last_r;
    *timeouts_out = timeouts;
    if (remaining == 0) {
        return 0;
    }
    if (*write_err_out != ESP_OK) {
        return 4;
    }
    if (last_r == HTTPD_SOCK_ERR_TIMEOUT) {
        return 3;
    }
    return (last_r == 0) ? 1 : 2;
}
/* ==== OTA_RECV_PURE_END ==== */

static esp_err_t api_ota_post(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (part == NULL) {
        return ota_fail(req, "no ota partition", "다음 OTA 파티션이 없습니다 (파티션 테이블 확인)");
    }
    const int total_len = (int)req->content_len;
    if (total_len <= 0) {
        char detail[96];
        snprintf(detail, sizeof(detail), "Content-Length=%d (필수)", total_len);
        return ota_fail(req, "content-length required", detail);
    }
    if ((uint32_t)total_len > part->size) {
        char detail[128];
        snprintf(detail, sizeof(detail), "파일 %d바이트 > 파티션 %s %u바이트", total_len, part->label,
                 (unsigned)part->size);
        return ota_fail(req, "file too large", detail);
    }

    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        char detail[96];
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
        snprintf(detail, sizeof(detail), "esp_ota_begin: %s (%d)", esp_err_to_name(err), (int)err);
        return ota_fail(req, "ota begin failed", detail);
    }

    /* v0.9.10: 수신 루프는 ota_recv_and_write() — 타임아웃은 계속, 끊김·오류·한도 초과는 원인과
     * 받은 바이트를 SD 로그 [OTA]와 응답 JSON detail에 남긴다. */
    char buf[1024];
    int written = 0;
    int last_r = 0;
    int timeouts = 0;
    esp_err_t write_err = ESP_OK;
    const int rc = ota_recv_and_write(req, handle, buf, sizeof(buf), total_len,
                                      &written, &last_r, &timeouts, &write_err);
    if (rc != 0) {
        esp_ota_abort(handle);
        char detail[192];
        if (rc == 4) {
            ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(write_err));
            snprintf(detail, sizeof(detail), "esp_ota_write: %s (%d) · %d/%d바이트", esp_err_to_name(write_err),
                     (int)write_err, written, total_len);
            return ota_fail(req, "flash write failed", detail);
        }
        if (rc == 3) {
            snprintf(detail, sizeof(detail), "응답 없음 %d회 연속 수신 대기 초과 · %d/%d바이트 받음", timeouts,
                     written, total_len);
            return ota_fail(req, "upload timeout", detail);
        }
        if (rc == 1) {
            snprintf(detail, sizeof(detail), "연결이 끊김 (recv=0) · %d/%d바이트 받음 · 수신 대기 초과 %d회",
                     written, total_len, timeouts);
            return ota_fail(req, "upload interrupted", detail);
        }
        snprintf(detail, sizeof(detail), "소켓 오류 recv=%d · %d/%d바이트 받음 · 수신 대기 초과 %d회", last_r,
                 written, total_len, timeouts);
        return ota_fail(req, "socket error", detail);
    }

    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        char detail[128];
        ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err));
        snprintf(detail, sizeof(detail), "esp_ota_end: %s (%d) · %d/%d바이트", esp_err_to_name(err), (int)err,
                 written, total_len);
        return ota_fail(req, "image invalid", detail);
    }
    err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) {
        char detail[128];
        ESP_LOGE(TAG, "set boot: %s", esp_err_to_name(err));
        snprintf(detail, sizeof(detail), "esp_ota_set_boot_partition: %s (%d)", esp_err_to_name(err), (int)err);
        return ota_fail(req, "set boot failed", detail);
    }

    sd_log("OTA", "업로드 완료 %d바이트 → %s 부팅 지정 · 재부팅", written, part->label);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "reboot", true);
    cJSON_AddNumberToObject(o, "bytes", written);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);

    ui_post_note("OTA done. rebooting..");
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return send;
}

/* ---------- GitHub 원클릭 OTA ---------- */
static esp_err_t api_ota_github_post(httpd_req_t *req)
{
    const esp_err_t err = ota_github_start();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", err == ESP_OK);
    cJSON_AddNumberToObject(o, "state", (int)ota_github_state());
    if (err != ESP_OK) {
        cJSON_AddStringToObject(o, "error", esp_err_to_name(err));
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

static esp_err_t api_reboot_post(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return send;
}

/* ---------- v0.9.3: 파일 스트리밍·쿼리 문자열 도우미 ---------- */

/* SD카드의 WAV/텍스트를 조각으로 내보낸다 (전체를 RAM에 올리지 않는다) */
static esp_err_t send_file_stream(httpd_req_t *req, const char *path, const char *ctype, const char *disp_name,
                                  bool download)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return send_err(req, "file not found");
    }
    httpd_resp_set_type(req, ctype);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (disp_name != NULL && disp_name[0] != '\0') {
        char d[160];
        snprintf(d, sizeof(d), "%s; filename=\"%s\"", download ? "attachment" : "inline", disp_name);
        httpd_resp_set_hdr(req, "Content-Disposition", d);
    }
    char buf[2048];
    esp_err_t err = ESP_OK;
    size_t r;
    while ((r = fread(buf, 1, sizeof(buf), fp)) > 0) {
        err = httpd_resp_send_chunk(req, buf, (ssize_t)r);
        if (err != ESP_OK) {
            break;
        }
    }
    fclose(fp);
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

static bool query_str(httpd_req_t *req, const char *key, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    char query[192];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    return httpd_query_key_value(query, key, out, cap) == ESP_OK;
}

static bool query_flag(httpd_req_t *req, const char *key)
{
    char v[8];
    return query_str(req, key, v, sizeof(v)) && atoi(v) != 0;
}

/* ---------- v0.9.3: SD 음성 녹음 메모 (/sdcard/voice_memos) ---------- */

/* GET /api/vmemos — 목록(최신순) + 저장소·녹음 상태 */
static esp_err_t api_vmemos_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "ready", vm_ready());
    cJSON_AddBoolToObject(o, "on_sd", memo_store_on_sd());
    cJSON_AddStringToObject(o, "dir", vm_dir());
    cJSON_AddNumberToObject(o, "count", vm_count());
    cJSON_AddNumberToObject(o, "free_kb", (double)memo_kb_of(memo_store_free_bytes()));
    cJSON_AddBoolToObject(o, "recording", vm_rec_active());
    cJSON_AddNumberToObject(o, "rec_ms", (double)vm_rec_elapsed_ms());
    cJSON_AddStringToObject(o, "last_error", vm_last_error());

    /* vm_item_t 60개 ≈ 3.4KB — httpd 스택(8KB)에 두지 않고 PSRAM 힙 */
    const int want = VM_LIST_MAX_DEFAULT;
    vm_item_t *items = (vm_item_t *)heap_caps_malloc(sizeof(vm_item_t) * (size_t)want,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (items == NULL) {
        items = (vm_item_t *)heap_caps_malloc(sizeof(vm_item_t) * (size_t)want, MALLOC_CAP_8BIT);
    }
    cJSON *arr = cJSON_AddArrayToObject(o, "items");
    int total = 0;
    if (items != NULL) {
        const int n = vm_list(items, want, &total);
        for (int i = 0; i < n; i++) {
            cJSON *m = cJSON_CreateObject();
            cJSON_AddStringToObject(m, "name", items[i].name);
            cJSON_AddNumberToObject(m, "size", (double)items[i].size);
            cJSON_AddNumberToObject(m, "dur_ds", items[i].dur_ds);
            cJSON_AddNumberToObject(m, "sec", (double)items[i].dur_ds / 10.0);
            int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
            if (vm_name_time(items[i].name, &y, &mo, &d, &hh, &mi, &ss)) {
                char ts[32];
                snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, hh, mi, ss);
                cJSON_AddStringToObject(m, "ts", ts);
            } else {
                cJSON_AddStringToObject(m, "ts", "");
            }
            cJSON_AddItemToArray(arr, m);
        }
        heap_caps_free(items);
    }
    cJSON_AddNumberToObject(o, "total", total);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* GET /api/vmemos/file?name=...&dl=1 — 재생/다운로드 (경로 이동 차단) */
static esp_err_t api_vmemos_file_get(httpd_req_t *req)
{
    char name[VM_NAME_MAX];
    if (!query_str(req, "name", name, sizeof(name))) {
        return send_err(req, "name required");
    }
    char path[VM_PATH_MAX];
    if (!vm_path_of(vm_dir(), name, path, sizeof(path))) {
        return send_err(req, "bad name");
    }
    return send_file_stream(req, path, "audio/wav", name, query_flag(req, "dl"));
}

/* POST /api/vmemos/del  {"name":"..."} 또는 {"all":true} */
static esp_err_t api_vmemos_del_post(httpd_req_t *req)
{
    char body[256];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    int removed = 0;
    const cJSON *all = cJSON_GetObjectItemCaseSensitive(root, "all");
    if (cJSON_IsTrue(all)) {
        removed = vm_delete_all();
    } else {
        const cJSON *nm = cJSON_GetObjectItemCaseSensitive(root, "name");
        if (!cJSON_IsString(nm) || nm->valuestring == NULL) {
            cJSON_Delete(root);
            return send_err(req, "name required");
        }
        removed = vm_delete(nm->valuestring);
    }
    cJSON_Delete(root);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "deleted", removed);
    cJSON_AddNumberToObject(o, "count", vm_count());
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/vmemos/rec?sec=120 | /stop | /cancel */
static esp_err_t api_vmemos_rec_post(httpd_req_t *req)
{
    static const char *keys[] = {"sec"};
    int sec = query_int(req, keys, 1, VOICE_MEMO_MAX_SEC);
    if (vm_rec_active()) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", false);
        cJSON_AddBoolToObject(o, "recording", true);
        cJSON_AddStringToObject(o, "error", "이미 녹음 중입니다");
        const esp_err_t send = send_json(req, o);
        cJSON_Delete(o);
        return send;
    }
    const bool ok = voice_voice_memo_start();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "sec", sec);
    cJSON_AddBoolToObject(o, "recording", vm_rec_active());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", vm_ready() ? "이미 녹음 중이거나 시작할 수 없습니다"
                                                       : "SD카드가 연결되어 있지 않아요");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

static esp_err_t api_vmemos_stop_post(httpd_req_t *req)
{
    const bool ok = voice_voice_memo_stop();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddStringToObject(o, "note", ok ? "저장하고 멈춥니다" : "녹음 중이 아닙니다");
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

static esp_err_t api_vmemos_cancel_post(httpd_req_t *req)
{
    const bool ok = voice_voice_memo_cancel();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddStringToObject(o, "note", ok ? "저장하지 않고 버립니다" : "녹음 중이 아닙니다");
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- v0.9.3: TTS 오프라인 캐시 ---------- */

static esp_err_t api_tts_cache_stats_get(httpd_req_t *req)
{
    tts_cache_stats_t st;
    tts_cache_stats(&st);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "ready", tts_cache_ready());
    cJSON_AddNumberToObject(o, "files", st.files);
    cJSON_AddNumberToObject(o, "bytes", (double)st.bytes);
    cJSON_AddNumberToObject(o, "hits", st.hits);
    cJSON_AddNumberToObject(o, "misses", st.misses);
    cJSON_AddNumberToObject(o, "limit_files", st.limit_files);
    cJSON_AddNumberToObject(o, "limit_bytes", (double)st.limit_bytes);
    cJSON_AddNumberToObject(o, "text_max", st.text_max);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

static esp_err_t api_tts_cache_clear_post(httpd_req_t *req)
{
    const int removed = tts_cache_clear();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "removed", removed);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- v0.9.3: 블랙박스 아카이브 ---------- */

/* GET /api/archive/dates */
static esp_err_t api_archive_dates_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "ready", archive_ready());
    char dates[32][ARCHIVE_DATE_LEN + 1];
    int total = 0;
    const int n = archive_dates(dates, 32, &total);
    cJSON *arr = cJSON_AddArrayToObject(o, "dates");
    for (int i = 0; i < n; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(dates[i]));
    }
    cJSON_AddNumberToObject(o, "total", total);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* GET /api/archive/chat?date=YYYY-MM-DD[&dl=1] */
static esp_err_t api_archive_chat_get(httpd_req_t *req)
{
    char date[ARCHIVE_DATE_LEN + 2];
    if (!query_str(req, "date", date, sizeof(date))) {
        return send_err(req, "date required");
    }
    if (!archive_valid_date(date)) {
        return send_err(req, "bad date (YYYY-MM-DD)");
    }
    size_t len = 0;
    char *txt = archive_read_chat(date, ARCHIVE_READ_MAX, &len);
    if (txt == NULL) {
        return send_err(req, "no chat for that date");
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char disp[64];
    snprintf(disp, sizeof(disp), "%s; filename=\"chat_%s.jsonl\"",
             query_flag(req, "dl") ? "attachment" : "inline", date);
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    const esp_err_t err = httpd_resp_send(req, txt, (ssize_t)len);
    heap_caps_free(txt);
    return err;
}

/* GET /api/archive/prices?date=YYYY-MM-DD[&dl=1] */
static esp_err_t api_archive_prices_get(httpd_req_t *req)
{
    char date[ARCHIVE_DATE_LEN + 2];
    if (!query_str(req, "date", date, sizeof(date))) {
        return send_err(req, "date required");
    }
    if (!archive_valid_date(date)) {
        return send_err(req, "bad date (YYYY-MM-DD)");
    }
    size_t len = 0;
    char *txt = archive_read_prices(date, ARCHIVE_READ_MAX, &len);
    if (txt == NULL) {
        return send_err(req, "no prices snapshot for that date");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char disp[64];
    snprintf(disp, sizeof(disp), "%s; filename=\"prices_%s.json\"",
             query_flag(req, "dl") ? "attachment" : "inline", date);
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    const esp_err_t err = httpd_resp_send(req, txt, (ssize_t)len);
    heap_caps_free(txt);
    return err;
}

/* ---------- v0.9.3: 커스텀 효과음·알람음 팩 ---------- */

/* GET /api/sounds */
static esp_err_t api_sounds_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "ready", snd_ready());
    cJSON_AddStringToObject(o, "dir", SND_DIR);
    cJSON_AddStringToObject(o, "last_error", snd_last_error());
    int total = 0;
    snd_item_t *items = (snd_item_t *)heap_caps_malloc(sizeof(snd_item_t) * SND_MAX_FILES,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (items == NULL) {
        items = (snd_item_t *)heap_caps_malloc(sizeof(snd_item_t) * SND_MAX_FILES, MALLOC_CAP_8BIT);
    }
    cJSON *arr = cJSON_AddArrayToObject(o, "items");
    if (items != NULL) {
        const int n = snd_list(items, SND_MAX_FILES, &total);
        for (int i = 0; i < n; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "name", items[i].name);
            cJSON_AddNumberToObject(it, "size", (double)items[i].size);
            cJSON_AddBoolToObject(it, "alarm", items[i].used_alarm);
            cJSON_AddBoolToObject(it, "chime", items[i].used_chime);
            cJSON_AddBoolToObject(it, "wake", items[i].used_wake);
            cJSON_AddItemToArray(arr, it);
        }
        heap_caps_free(items);
    }
    cJSON_AddNumberToObject(o, "total", total);
    cJSON *sel = cJSON_AddObjectToObject(o, "selected");
    cJSON_AddStringToObject(sel, "alarm", snd_selected(SND_SLOT_ALARM));
    cJSON_AddStringToObject(sel, "chime", snd_selected(SND_SLOT_CHIME));
    cJSON_AddStringToObject(sel, "wake", snd_selected(SND_SLOT_WAKE));
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* GET /api/sounds/file?name=... — 미리 듣기 */
static esp_err_t api_sounds_file_get(httpd_req_t *req)
{
    char name[SND_NAME_MAX];
    if (!query_str(req, "name", name, sizeof(name))) {
        return send_err(req, "name required");
    }
    char path[SND_NAME_MAX + 24];
    if (!snd_path_of(SND_DIR, name, path, sizeof(path))) {
        return send_err(req, "bad name");
    }
    return send_file_stream(req, path, "audio/wav", name, query_flag(req, "dl"));
}

static void sound_auto_name(char *out, size_t cap)
{
    for (uint32_t i = 1; i < 900; i++) {
        char n[SND_NAME_MAX];
        if (!snd_default_name(n, sizeof(n), i)) {
            break;
        }
        char p[SND_NAME_MAX + 24];
        struct stat st;
        if (!snd_path_of(SND_DIR, n, p, sizeof(p)) || stat(p, &st) != 0) {
            snprintf(out, cap, "%s", n);
            return;
        }
    }
    snprintf(out, cap, "sound_new.wav");
}

/* POST /api/sounds/upload?name=alarm.wav — 본문 = PCM WAV (최대 2MB) */
static esp_err_t api_sounds_upload_post(httpd_req_t *req)
{
    if (!snd_ready()) {
        return send_err(req, "SD카드가 인식되지 않았습니다");
    }
    const int len = (int)req->content_len;
    if (len <= 44 || len > (int)SND_MAX_BYTES) {
        return send_err(req, "WAV 파일이 아니거나 너무 큽니다 (최대 2MB)");
    }
    char name[SND_NAME_MAX];
    if (!query_str(req, "name", name, sizeof(name)) || name[0] == '\0') {
        sound_auto_name(name, sizeof(name));
    }
    if (!snd_safe_name(name)) {
        sound_auto_name(name, sizeof(name)); /* 이름이 수상하면 안전한 기본 이름으로 */
    }
    FILE *fp = fopen(snd_tmp_path(), "wb");
    if (fp == NULL) {
        return send_err(req, "업로드 파일을 열지 못했습니다");
    }
    char buf[1024];
    int remaining = len;
    bool io_ok = true;
    while (remaining > 0) {
        const int want = (remaining < (int)sizeof(buf)) ? remaining : (int)sizeof(buf);
        const int r = httpd_req_recv(req, buf, (size_t)want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            io_ok = false;
            break;
        }
        if (fwrite(buf, 1, (size_t)r, fp) != (size_t)r) {
            io_ok = false;
            break;
        }
        remaining -= r;
    }
    fclose(fp);
    if (!io_ok) {
        remove(snd_tmp_path());
        return send_err(req, "업로드가 중단되었습니다");
    }
    char err[96] = "";
    if (!sd_wav_validate_file(snd_tmp_path(), err, sizeof(err))) {
        remove(snd_tmp_path());
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", false);
        cJSON_AddStringToObject(o, "error", err[0] ? err : "PCM WAV만 올릴 수 있습니다");
        const esp_err_t send = send_json(req, o);
        cJSON_Delete(o);
        return send;
    }
    if (!snd_install_tmp(name)) {
        return send_err(req, snd_last_error());
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddNumberToObject(o, "bytes", len);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sounds/select  {"slot":"alarm","name":"alarm.wav"|"default"} */
static esp_err_t api_sounds_select_post(httpd_req_t *req)
{
    char body[192];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "slot");
    const cJSON *jn = cJSON_GetObjectItemCaseSensitive(root, "name");
    snd_slot_t slot;
    const bool has_slot = cJSON_IsString(js) && snd_slot_from_text(js->valuestring, &slot);
    const char *name = cJSON_IsString(jn) ? jn->valuestring : "";
    bool ok = false;
    if (has_slot) {
        ok = snd_select(slot, name);
    }
    cJSON_Delete(root);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", has_slot ? snd_last_error() : "slot must be alarm|chime|wake");
    }
    cJSON *sel = cJSON_AddObjectToObject(o, "selected");
    cJSON_AddStringToObject(sel, "alarm", snd_selected(SND_SLOT_ALARM));
    cJSON_AddStringToObject(sel, "chime", snd_selected(SND_SLOT_CHIME));
    cJSON_AddStringToObject(sel, "wake", snd_selected(SND_SLOT_WAKE));
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/sounds/del  {"name":"..."} */
static esp_err_t api_sounds_del_post(httpd_req_t *req)
{
    char body[128];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *jn = cJSON_GetObjectItemCaseSensitive(root, "name");
    if (!cJSON_IsString(jn) || jn->valuestring == NULL) {
        cJSON_Delete(root);
        return send_err(req, "name required");
    }
    const bool ok = snd_delete(jn->valuestring);
    cJSON_Delete(root);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddNumberToObject(o, "count", snd_count());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", snd_last_error());
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ---------- v0.9.3: SD 이사 프로필 ---------- */

static esp_err_t api_profile_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "on_sd", memo_store_on_sd());
    cJSON_AddBoolToObject(o, "exists", profile_exists());
    cJSON_AddStringToObject(o, "path", "/sdcard/" PROF_FILE);
    cJSON *cur = cJSON_AddObjectToObject(o, "current");
    cJSON_AddNumberToObject(cur, "vol", audio_volume_get());
    cJSON_AddBoolToObject(cur, "auto_rot", screen_rot_auto_get());
    cJSON_AddNumberToObject(cur, "rot", screen_rot_get());
    cJSON_AddBoolToObject(cur, "rot_swap", screen_rot_swap_get());
    cJSON_AddBoolToObject(cur, "hotword", voice_hotword_get());
    cJSON_AddBoolToObject(cur, "bg_on", sd_bg_on_get());
    cJSON_AddStringToObject(cur, "snd_alarm", snd_selected(SND_SLOT_ALARM));
    cJSON_AddStringToObject(cur, "snd_chime", snd_selected(SND_SLOT_CHIME));
    cJSON_AddStringToObject(cur, "snd_wake", snd_selected(SND_SLOT_WAKE));
    cJSON_AddStringToObject(o, "last_error", profile_last_error());
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

static esp_err_t api_profile_save_post(httpd_req_t *req)
{
    const bool ok = profile_save();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddBoolToObject(o, "exists", profile_exists());
    if (!ok) {
        cJSON_AddStringToObject(o, "error", profile_last_error());
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

static esp_err_t api_profile_load_post(httpd_req_t *req)
{
    const bool ok = profile_load(true);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", profile_last_error());
    }
    cJSON *cur = cJSON_AddObjectToObject(o, "current");
    cJSON_AddNumberToObject(cur, "vol", audio_volume_get());
    cJSON_AddBoolToObject(cur, "auto_rot", screen_rot_auto_get());
    cJSON_AddNumberToObject(cur, "rot", screen_rot_get());
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    sd_log("PROF", "웹에서 SD 프로필 불러오기 %s", ok ? "성공" : "실패");
    return send;
}

/* ---------- v0.9.3: PIN 암호화 비밀 백업 (Wi-Fi·API 키) ---------- */

/* GET /api/secrets/status — 파일 존재·크기·시각만 (비밀값 없음) */
static esp_err_t api_secrets_status_get(httpd_req_t *req)
{
    secs_status_t st;
    secrets_status(&st);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "on_sd", memo_store_on_sd());
    cJSON_AddBoolToObject(o, "exists", st.exists);
    cJSON_AddNumberToObject(o, "size", st.size);
    cJSON_AddNumberToObject(o, "mtime", (double)st.mtime);
    cJSON_AddNumberToObject(o, "fail_count", st.fail_count);
    cJSON_AddNumberToObject(o, "lock_sec", st.lock_sec);
    cJSON_AddStringToObject(o, "path", SECS_FILE);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* PIN 본문 읽기 — 응답·로그에 절대 남기지 않는다 */
static bool read_pin_body(httpd_req_t *req, char *pin, size_t cap, char *err, size_t errlen)
{
    char body[256];
    if (read_json_body(req, body, sizeof(body)) != ESP_OK) {
        snprintf(err, errlen, "요청이 너무 큽니다");
        return false;
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        snprintf(err, errlen, "JSON 형식이 아닙니다");
        return false;
    }
    const cJSON *jp = cJSON_GetObjectItemCaseSensitive(root, "pin");
    bool ok = false;
    if (cJSON_IsString(jp) && jp->valuestring != NULL && jp->valuestring[0] != '\0') {
        snprintf(pin, cap, "%s", jp->valuestring);
        ok = true;
    } else {
        snprintf(err, errlen, "PIN을 입력하세요 (4~6자리)");
    }
    cJSON_Delete(root);
    return ok;
}

/* POST /api/secrets/backup  {"pin":"1234"} */
static esp_err_t api_secrets_backup_post(httpd_req_t *req)
{
    char pin[16] = "";
    char err[128] = "";
    bool ok = false;
    if (read_pin_body(req, pin, sizeof(pin), err, sizeof(err))) {
        ok = secrets_backup(pin, err, sizeof(err));
    }
    memset(pin, 0, sizeof(pin));
    secs_status_t st;
    secrets_status(&st);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddBoolToObject(o, "exists", st.exists);
    cJSON_AddNumberToObject(o, "size", st.size);
    if (!ok) {
        cJSON_AddStringToObject(o, "error", err[0] ? err : "백업에 실패했습니다");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* POST /api/secrets/restore  {"pin":"1234"} — PIN이 틀리면 403, NVS는 그대로 */
static esp_err_t api_secrets_restore_post(httpd_req_t *req)
{
    char pin[16] = "";
    char err[128] = "";
    bool ok = false;
    bool asked = read_pin_body(req, pin, sizeof(pin), err, sizeof(err));
    if (asked) {
        ok = secrets_restore(pin, err, sizeof(err));
    }
    memset(pin, 0, sizeof(pin));
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddBoolToObject(o, "reboot", ok);
    cJSON_AddStringToObject(o, "note", ok ? "복원했습니다. 네트워크 설정이 바뀌었으니 재부팅해 주세요."
                                         : "복원하지 않았습니다 (NVS 그대로)");
    if (!ok) {
        cJSON_AddStringToObject(o, "error", err[0] ? err : "복원에 실패했습니다");
        httpd_resp_set_status(req, asked ? "403 Forbidden" : "400 Bad Request");
    }
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    return send;
}

/* ==== HTTPD_CFG_PURE_BEGIN ==== */
/* v0.9.10: httpd 설정값 — 호스트 단위 시험에서 그대로 컴파일한다.
 *  sdkconfig.defaults 의 CONFIG_LWIP_MAX_SOCKETS=16. httpd_start 는 max_open_sockets + 3
 *  (내부 listen 1 + 제어 UDP 2) ≤ LWIP_MAX_SOCKETS 를 요구하므로 7 + 3 = 10 ≤ 16 로 통과한다.
 *  남은 6개는 DNS 1 + HTTPS 클라이언트(날씨·알림·음성) 몫 → ESP-IDF 기본값 7을 그대로 둔다.
 *  - keep-alive: 유지 10초 뒤 5초 간격으로 2회 probe → 끊긴 소켓을 약 20초 안에 정리한다.
 *    (안드로이드 크롬은 연결을 재사용하므로 매 요청 TCP 핸드셰이크가 사라진다)
 *  - recv_wait_timeout 8초 · send_wait_timeout 10초: 응답 없는 소켓을 오래 붙잡지 않는다.
 *  - lru_purge_enable: 소켓이 가득 차면 가장 오래 안 쓴 연결을 밀어낸다. */
#define WEB_HTTPD_MAX_OPEN_SOCKETS 7

static void web_httpd_tune(httpd_config_t *cfg)
{
    cfg->max_uri_handlers = 86; /* v0.9.8: 스피커/TTS 설정(/api/audio_cfg)·테스트 멘트(/api/audio/test) 2개 추가 (82 → 86) */
    cfg->stack_size = 8192;
    cfg->max_open_sockets = WEB_HTTPD_MAX_OPEN_SOCKETS; /* v0.9.10: LWIP_MAX_SOCKETS 16 안에서 안전 */
    cfg->lru_purge_enable = true;
    cfg->keep_alive_enable = true; /* v0.9.10 */
    cfg->keep_alive_idle = 10;
    cfg->keep_alive_interval = 5;
    cfg->keep_alive_count = 2;
    cfg->recv_wait_timeout = 8;  /* v0.9.10: 15 → 8 */
    cfg->send_wait_timeout = 10; /* v0.9.10: 15 → 10 */
}
/* ==== HTTPD_CFG_PURE_END ==== */

void web_server_start(void)
{
    if (s_server != NULL) {
        return;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    web_httpd_tune(&cfg); /* v0.9.10: keep-alive·타임아웃·소켓 설정 */

    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP 서버 시작 실패");
        s_server = NULL;
        return;
    }

    const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_get},
        {.uri = "/index.html", .method = HTTP_GET, .handler = index_get},
        {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get},
        {.uri = "/api/info", .method = HTTP_GET, .handler = api_info_get},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = api_scan_get},
        {.uri = "/api/face", .method = HTTP_POST, .handler = api_face_post},
        {.uri = "/api/eye_theme", .method = HTTP_POST, .handler = api_eye_theme_post},
        {.uri = "/api/night_mode", .method = HTTP_POST, .handler = api_night_mode_post},
        {.uri = "/api/wifi", .method = HTTP_POST, .handler = api_wifi_slot_post},
        {.uri = "/api/wifi/slot", .method = HTTP_POST, .handler = api_wifi_slot_post},
        {.uri = "/api/wifi/slot/delete", .method = HTTP_POST, .handler = api_wifi_slot_delete_post},
        {.uri = "/api/wifi/connect", .method = HTTP_POST, .handler = api_wifi_connect_post},
        {.uri = "/api/mode", .method = HTTP_POST, .handler = api_mode_post},
        {.uri = "/api/status", .method = HTTP_GET, .handler = api_status_get},
        {.uri = "/api/status/refresh", .method = HTTP_POST, .handler = api_status_refresh_post},
        {.uri = "/api/status/url", .method = HTTP_POST, .handler = api_status_url_post},
        {.uri = "/api/ntfy_topic", .method = HTTP_POST, .handler = api_ntfy_topic_post},
        {.uri = "/api/alarm/delete", .method = HTTP_POST, .handler = api_alarm_delete_post},
        {.uri = "/api/rotate", .method = HTTP_POST, .handler = api_rotate_post},
        {.uri = "/api/autorot", .method = HTTP_POST, .handler = api_autorot_post},
        {.uri = "/api/volume", .method = HTTP_POST, .handler = api_volume_post},
        {.uri = "/api/oai_key", .method = HTTP_POST, .handler = api_oai_key_post},
        {.uri = "/api/ai", .method = HTTP_POST, .handler = api_ai_post},
        {.uri = "/api/audio_cfg", .method = HTTP_POST, .handler = api_audio_cfg_post},
        {.uri = "/api/audio/test", .method = HTTP_POST, .handler = api_audio_test_post},
        {.uri = "/api/voice/status", .method = HTTP_GET, .handler = api_voice_status_get},
        {.uri = "/api/voice/record", .method = HTTP_POST, .handler = api_voice_record_post},
        {.uri = "/api/voice/stop", .method = HTTP_POST, .handler = api_voice_stop_post},
        {.uri = "/api/voice/cancel", .method = HTTP_POST, .handler = api_voice_cancel_post},
        {.uri = "/api/voice/hotword", .method = HTTP_POST, .handler = api_voice_hotword_post},
        {.uri = "/api/voice/dingdong", .method = HTTP_POST, .handler = api_voice_dingdong_post},
        {.uri = "/api/voice/briefing", .method = HTTP_POST, .handler = api_voice_briefing_post},
        {.uri = "/api/voice/play", .method = HTTP_POST, .handler = api_voice_play_post},
        {.uri = "/api/memos", .method = HTTP_GET, .handler = api_memos_get},
        {.uri = "/api/memo", .method = HTTP_GET, .handler = api_memo_get},
        /* v0.9.3: SD 음성 녹음 메모 · TTS 캐시 · 블랙박스 아카이브 · 효과음 팩 · SD 이사 프로필 */
        {.uri = "/api/vmemos", .method = HTTP_GET, .handler = api_vmemos_get},
        {.uri = "/api/vmemos/file", .method = HTTP_GET, .handler = api_vmemos_file_get},
        {.uri = "/api/vmemos/del", .method = HTTP_POST, .handler = api_vmemos_del_post},
        {.uri = "/api/vmemos/rec", .method = HTTP_POST, .handler = api_vmemos_rec_post},
        {.uri = "/api/vmemos/rec/stop", .method = HTTP_POST, .handler = api_vmemos_stop_post},
        {.uri = "/api/vmemos/rec/cancel", .method = HTTP_POST, .handler = api_vmemos_cancel_post},
        {.uri = "/api/tts_cache/stats", .method = HTTP_GET, .handler = api_tts_cache_stats_get},
        {.uri = "/api/tts_cache/clear", .method = HTTP_POST, .handler = api_tts_cache_clear_post},
        {.uri = "/api/archive/dates", .method = HTTP_GET, .handler = api_archive_dates_get},
        {.uri = "/api/archive/chat", .method = HTTP_GET, .handler = api_archive_chat_get},
        {.uri = "/api/archive/prices", .method = HTTP_GET, .handler = api_archive_prices_get},
        {.uri = "/api/sounds", .method = HTTP_GET, .handler = api_sounds_get},
        {.uri = "/api/sounds/file", .method = HTTP_GET, .handler = api_sounds_file_get},
        {.uri = "/api/sounds/upload", .method = HTTP_POST, .handler = api_sounds_upload_post},
        {.uri = "/api/sounds/select", .method = HTTP_POST, .handler = api_sounds_select_post},
        {.uri = "/api/sounds/del", .method = HTTP_POST, .handler = api_sounds_del_post},
        {.uri = "/api/profile", .method = HTTP_GET, .handler = api_profile_get},
        {.uri = "/api/profile/save", .method = HTTP_POST, .handler = api_profile_save_post},
        {.uri = "/api/profile/load", .method = HTTP_POST, .handler = api_profile_load_post},
        {.uri = "/api/secrets/status", .method = HTTP_GET, .handler = api_secrets_status_get},
        {.uri = "/api/secrets/backup", .method = HTTP_POST, .handler = api_secrets_backup_post},
        {.uri = "/api/secrets/restore", .method = HTTP_POST, .handler = api_secrets_restore_post},
        {.uri = "/api/memories", .method = HTTP_GET, .handler = api_memories_get},
        {.uri = "/api/memories", .method = HTTP_POST, .handler = api_memories_post},
        {.uri = "/api/memories/del", .method = HTTP_POST, .handler = api_memories_del_post},
        {.uri = "/api/sd/log", .method = HTTP_GET, .handler = api_sd_log_get},
        {.uri = "/api/sd/log/clear", .method = HTTP_POST, .handler = api_sd_log_clear_post},
        {.uri = "/api/sd/alarm-sound", .method = HTTP_POST, .handler = api_sd_alarm_sound_post},
        {.uri = "/api/sd/alarm-sound/delete", .method = HTTP_POST, .handler = api_sd_alarm_sound_delete_post},
        {.uri = "/api/sd/alarm-sound/test", .method = HTTP_POST, .handler = api_sd_alarm_sound_test_post},
        {.uri = "/api/sd/bg/upload", .method = HTTP_POST, .handler = api_sd_bg_upload_post},
        {.uri = "/api/sd/bg", .method = HTTP_POST, .handler = api_sd_bg_post},
        {.uri = "/api/sd/bg/delete", .method = HTTP_POST, .handler = api_sd_bg_delete_post},
        {.uri = "/api/ota", .method = HTTP_POST, .handler = api_ota_post},
        {.uri = "/api/ota/github", .method = HTTP_POST, .handler = api_ota_github_post},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = api_reboot_post},
        {.uri = "/generate_204", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/gen_204", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = portal_redirect},
    };
    int registered = 0;
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        const esp_err_t e = httpd_register_uri_handler(s_server, &uris[i]);
        if (e == ESP_OK) {
            registered++;
        } else {
            ESP_LOGE(TAG, "핸들러 등록 실패 %s (%s)", uris[i].uri, esp_err_to_name(e));
        }
    }
    ESP_LOGI(TAG, "핸들러 %d/%d개 등록", registered, (int)(sizeof(uris) / sizeof(uris[0])));

    /* v0.4.6: 캡티브 DNS 태스크는 소켓/스택 버퍼만 쓰므로 스택 4KB를 PSRAM에 둔다 (실패 시 내부 RAM). */
    if (xTaskCreatePinnedToCoreWithCaps(dns_task, "dns", 4096, NULL, 3, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        xTaskCreate(dns_task, "dns", 4096, NULL, 3, NULL);
    }
    ESP_LOGI(TAG, "웹 서버 시작 (http://%s/)", wifi_mgr_ip());
}
