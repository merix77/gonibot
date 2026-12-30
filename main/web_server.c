/* v2.0.0 — 고속 2탭 웹 제어 페이지 서버
 *  - index.html.gz(gzip ~6KB) + ETag(FW_VERSION) + Cache-Control: no-cache → If-None-Match 일치 시 304
 *  - GET /api/state 1회로 첫 화면 전체 데이터 (실시간 갱신은 /api/state?mv=1)
 *  - POST /api/cfg 설정 저장, 브리핑/알림 중단, 수면 CSV·로그 다운로드,
 *    아리 구데이터 정리(개별 nvs_erase_key 15개 + SD 아리 폴더만), Wi-Fi 슬롯, OTA
 *  - v2.0.4: /api/state display 객체에 QMI8658 실시간 상태(imu_ok·imu_ax·imu_ay·imu_az·rot_swap) 추가
 *    (전체 응답과 ?mv=1 1초 폴링 응답 모두). 수동 화면 방향(rot) 변경 처리 없음 — 자동 회전만 사용.
 *  - v2.0.7: 백색소음(/api/ambient/toggle·upload·delete) 완전 제거 · 잠꼬대 녹음 API 추가
 *    GET /api/sleep_rec/list (오늘 날짜·상태·클립 배열), GET /api/sleep_rec/file?f=YYYY-MM-DD/HHMMSS.wav (경로 검증 후 WAV 스트리밍),
 *    POST /api/sleep_rec/delete {"f":"..."} 또는 {"all":true} · /api/cfg 에 rec_en·rec_thr · /api/state 에 sleep_rec 상태
 *  - v2.0.9: 아날로그 36mm 스윕 시계 — POST /api/clock/dial (raw 466×466 RGB565 LE 정확히 434,312 B →
 *    /sdcard/clock/dial.rgb565 · tmp→rename 교체 · 즉시 리로드), POST /api/clock/dial_clear (기본 다이얼 복귀),
 *    /api/cfg 에 clk_mode·clk_dx·clk_dy, /api/state display 에 clk_mode·clk_dx·clk_dy·has_dial.
 *  - v2.0.11: 수동 수면 해제(기상 처리) — 기존 POST /api/cfg 에 {"action":"wake"} 로 통합(핸들러 31개 유지).
 *             수면 중이면 csi_motion_wake_manual() 로 즉시 CSV 저장·밝기 복귀·잠꼬대 녹음 정지, 응답에 woke·sleeping 추가.
 *  - v2.0.15: ① POST /api/closing/play — 즉시 Gist 재조회(status_client_refresh_now) 후 오늘자 closing_* 재생(brief_player_play_closing).
 *             /api/cfg·/api/state 에 closing 은 넣지 않고 마감 분석은 이 전용 경로로만 다룬다(귀가 환영 welcome_* 와 분리).
 *             ② 외출 침입 알림 — POST /api/alert/test(테스트 발송 큐) · /api/cfg 에 away_mode(auto/on/off)·away_start_min·away_end_min·
 *             away_cooldown_sec·alert_topic · /api/state 에 away 객체(모드·시간대·전용 토픽·마지막 발송 결과).
 *  - max_uri_handlers 40 (v2.0.15 핸들러 33개), keep-alive·lru_purge 유지 (v2.0.9 핸들러 31개).
 */
#include "web_server.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

#include "bsp/esp-bsp.h"
#include "esp_http_server.h"

#include "app_config.h"
#include "analog_clock.h"
#include "autorot.h"
#include "away_alert.h"
#include "brief_player.h"
#include "csi_motion.h"
#include "ntfy_rx.h"
#include "ota_github.h"
#include "power.h"
#include "screen_rot.h"
#include "sd_store.h"
#include "sleep_rec.h"
#include "status_client.h"
#include "timesync.h"
#include "ui.h"
#include "wifi_mgr.h"

static const char *TAG = "web";

/* EMBED_FILES "web/index.html" + "web/index.html.gz" → 심볼명은 파일명 기준 */
extern const uint8_t web_index_html_start[] asm("_binary_index_html_start");
extern const uint8_t web_index_html_end[] asm("_binary_index_html_end");
extern const uint8_t web_index_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t web_index_gz_end[] asm("_binary_index_html_gz_end");

static httpd_handle_t s_server = NULL;

/* ---------- 도우미 ---------- */
static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *txt = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err;
    if (txt == NULL) {
        err = httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"no memory\"}");
    } else {
        err = httpd_resp_send(req, txt, (ssize_t)strlen(txt));
        cJSON_free(txt);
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

static esp_err_t send_ok(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    const esp_err_t err = send_json(req, o);
    cJSON_Delete(o);
    return err;
}

static esp_err_t read_body(httpd_req_t *req, char *body, size_t cap)
{
    const int len = (int)req->content_len;
    if (len < 0 || len >= (int)cap) {
        return ESP_ERR_INVALID_SIZE;
    }
    int got = 0;
    while (got < len) {
        const int r = httpd_req_recv(req, body + got, (size_t)(len - got));
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            return ESP_FAIL;
        }
        got += r;
    }
    body[got] = '\0';
    return ESP_OK;
}

static bool query_str(httpd_req_t *req, const char *key, char *out, size_t cap)
{
    char q[192];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) {
        return false;
    }
    return httpd_query_key_value(q, key, out, cap) == ESP_OK;
}

static bool query_flag(httpd_req_t *req, const char *key)
{
    char v[8];
    if (!query_str(req, key, v, sizeof(v))) {
        return false;
    }
    return strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0;
}

static int query_int(httpd_req_t *req, const char *key, int def)
{
    char v[16];
    if (!query_str(req, key, v, sizeof(v))) {
        return def;
    }
    return atoi(v);
}

static const char *grade_of(int score)
{
    if (score >= 85) {
        return "아주 잘 잤음";
    }
    if (score >= 70) {
        return "잘 잤음";
    }
    if (score >= 55) {
        return "보통";
    }
    return "부족";
}

/* ---------- index.html (gzip + ETag + 304) ---------- */
static esp_err_t index_get(httpd_req_t *req)
{
    char etag[32];
    snprintf(etag, sizeof(etag), "\"v%s\"", FW_VERSION);

    char inm[64] = "";
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm, sizeof(inm)) == ESP_OK) {
        if (strstr(inm, FW_VERSION) != NULL) {
            httpd_resp_set_status(req, "304 Not Modified");
            httpd_resp_set_hdr(req, "ETag", etag);
            httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
            return httpd_resp_send(req, NULL, 0);
        }
    }

    char ae[96] = "";
    const bool gzip_ok =
        (httpd_req_get_hdr_value_str(req, "Accept-Encoding", ae, sizeof(ae)) == ESP_OK) && (strstr(ae, "gzip") != NULL);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "ETag", etag);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
    if (gzip_ok) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        const size_t len = (size_t)(web_index_gz_end - web_index_gz_start);
        ESP_LOGI(TAG, "index.html.gz 전송 %uB (gzip)", (unsigned)len);
        return httpd_resp_send(req, (const char *)web_index_gz_start, (ssize_t)len);
    }
    const size_t len = (size_t)(web_index_html_end - web_index_html_start);
    return httpd_resp_send(req, (const char *)web_index_html_start, (ssize_t)len);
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

/* ---------- 설정 JSON ---------- */
static const char *away_mode_str(uint8_t m);
static int away_mode_parse(const char *s);
static cJSON *build_cfg_json(void)
{
    cJSON *o = cJSON_CreateObject();
    const csi_opts_t op = csi_motion_get_opts();
    csi_motion_info_t mi;
    csi_motion_get(&mi);
    cJSON_AddBoolToObject(o, "csi_en", mi.en);
    cJSON_AddNumberToObject(o, "csi_sens", mi.sens);
    cJSON_AddBoolToObject(o, "mood", op.mood);
    cJSON_AddBoolToObject(o, "home", op.home);
    cJSON_AddBoolToObject(o, "wake_boost", op.wake_boost);
    cJSON_AddBoolToObject(o, "show_summary", op.show_summary);
    cJSON_AddBoolToObject(o, "brief_wake", op.brief_wake);
    cJSON_AddNumberToObject(o, "wake_min", csi_motion_wake_min_get()); /* v2.0.20 자동 기상 시각(KST 분) */
    cJSON_AddNumberToObject(o, "day_bright", ui_day_bright_get());
    cJSON_AddNumberToObject(o, "sleep_bright", ui_sleep_bright_get());
    cJSON_AddNumberToObject(o, "volume", brief_player_volume_get());
    cJSON_AddBoolToObject(o, "spk_eq", brief_player_spk_eq_get());
    cJSON_AddBoolToObject(o, "auto_rot", screen_rot_auto_get());
    cJSON_AddBoolToObject(o, "night_mode", ui_night_mode_get());
    /* v2.0.7 잠꼬대 녹음 — rec_en(u8 ON/OFF), rec_thr(u8 민감도 10~100) */
    sleep_rec_info_t ri;
    sleep_rec_get_info(&ri);
    cJSON_AddBoolToObject(o, "rec_en", ri.en);
    cJSON_AddNumberToObject(o, "rec_thr", ri.sens);
    /* v2.0.9 아날로그 36mm 시계 — clk_mode(0 디지털 / 1 아날로그) · clk_dx·clk_dy(날짜 위치 ±30px) */
    cJSON_AddNumberToObject(o, "clk_mode", analog_clock_mode());
    cJSON_AddNumberToObject(o, "clk_dx", analog_clock_dx());
    cJSON_AddNumberToObject(o, "clk_dy", analog_clock_dy());
    /* v2.0.15 외출 침입 알림 설정 — 모드·시간대·쿨다운·알림 전용 ntfy 토픽 */
    const away_alert_cfg_t ac = away_alert_get_cfg();
    cJSON_AddStringToObject(o, "away_mode", away_mode_str(ac.mode));
    cJSON_AddNumberToObject(o, "away_start_min", ac.start_min);
    cJSON_AddNumberToObject(o, "away_end_min", ac.end_min);
    cJSON_AddNumberToObject(o, "away_cooldown_sec", ac.cooldown_sec);
    {
        char topic[72] = "";
        char src[8] = "";
        away_alert_get_topic_info(topic, sizeof(topic), src, sizeof(src));
        cJSON_AddStringToObject(o, "alert_topic", topic);
        cJSON_AddBoolToObject(o, "alert_topic_custom", strcmp(src, "nvs") == 0);
    }
    return o;
}

static const char *away_mode_str(uint8_t m)
{
    return (m == AWAY_ALERT_MODE_ON) ? "on" : ((m == AWAY_ALERT_MODE_OFF) ? "off" : "auto");
}

static int away_mode_parse(const char *s)
{
    if (s == NULL) {
        return -1;
    }
    if (strcasecmp(s, "on") == 0 || strcmp(s, "1") == 0) {
        return AWAY_ALERT_MODE_ON;
    }
    if (strcasecmp(s, "off") == 0 || strcmp(s, "2") == 0) {
        return AWAY_ALERT_MODE_OFF;
    }
    if (strcasecmp(s, "auto") == 0 || strcmp(s, "0") == 0) {
        return AWAY_ALERT_MODE_AUTO;
    }
    return -1;
}

static void apply_cfg_json(const cJSON *root)
{
    const cJSON *j;
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "csi_en")) != NULL && cJSON_IsBool(j)) {
        csi_motion_set_enabled(cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "csi_sens")) != NULL && cJSON_IsNumber(j)) {
        csi_motion_set_sens(j->valueint);
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "mood")) != NULL && cJSON_IsBool(j)) {
        csi_motion_set_opt(V2OPT_MOOD, cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "home")) != NULL && cJSON_IsBool(j)) {
        csi_motion_set_opt(V2OPT_HOME, cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "wake_boost")) != NULL && cJSON_IsBool(j)) {
        csi_motion_set_opt(V2OPT_WAKE_BOOST, cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "show_summary")) != NULL && cJSON_IsBool(j)) {
        csi_motion_set_opt(V2OPT_SHOW_SUMMARY, cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "brief_wake")) != NULL && cJSON_IsBool(j)) {
        csi_motion_set_opt(V2OPT_BRIEF_WAKE, cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "wake_min")) != NULL && cJSON_IsNumber(j)) {
        csi_motion_wake_min_set(j->valueint); /* v2.0.20 자동 기상 시각(KST 분, 06:00~11:00로 클램프) */
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "day_bright")) != NULL && cJSON_IsNumber(j)) {
        ui_day_bright_set(j->valueint);
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "sleep_bright")) != NULL && cJSON_IsNumber(j)) {
        ui_sleep_bright_set(j->valueint);
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "volume")) != NULL && cJSON_IsNumber(j)) {
        brief_player_volume_set(j->valueint);
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "spk_eq")) != NULL && cJSON_IsBool(j)) {
        brief_player_spk_eq_set(cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "auto_rot")) != NULL && cJSON_IsBool(j)) {
        screen_rot_auto_set(cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "night_mode")) != NULL && cJSON_IsBool(j)) {
        ui_night_mode_set(cJSON_IsTrue(j));
    }
    /* v2.0.7 잠꼬대 녹음 설정 (NVS rec_en·rec_thr) */
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "rec_en")) != NULL && cJSON_IsBool(j)) {
        sleep_rec_set_enabled(cJSON_IsTrue(j));
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "rec_thr")) != NULL && cJSON_IsNumber(j)) {
        sleep_rec_set_sens(j->valueint);
    }
    /* v2.0.9 아날로그 36mm 시계 (NVS clk_mode · clk_dx · clk_dy) */
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "clk_mode")) != NULL) {
        if (cJSON_IsNumber(j)) {
            analog_clock_set_mode(j->valueint);
        } else if (cJSON_IsBool(j)) {
            analog_clock_set_mode(cJSON_IsTrue(j) ? 1 : 0);
        }
    }
    {
        const cJSON *jx = cJSON_GetObjectItemCaseSensitive(root, "clk_dx");
        const cJSON *jy = cJSON_GetObjectItemCaseSensitive(root, "clk_dy");
        int dx = analog_clock_dx();
        int dy = analog_clock_dy();
        bool any = false;
        if (cJSON_IsNumber(jx)) {
            dx = jx->valueint;
            any = true;
        }
        if (cJSON_IsNumber(jy)) {
            dy = jy->valueint;
            any = true;
        }
        if (any) {
            analog_clock_set_date_offset(dx, dy);
        }
    }
    /* v2.0.15 외출 침입 알림 설정 (NVS away_mode · away_start · away_end · away_cool · alert_topic) */
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "away_mode")) != NULL) {
        if (cJSON_IsString(j) && j->valuestring != NULL) {
            const int m = away_mode_parse(j->valuestring);
            if (m >= 0) {
                away_alert_set_mode((uint8_t)m);
            }
        } else if (cJSON_IsNumber(j)) {
            const int m = away_mode_parse(j->valueint == 1 ? "1" : (j->valueint == 2 ? "2" : "0"));
            if (m >= 0) {
                away_alert_set_mode((uint8_t)m);
            }
        }
    }
    {
        const cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "away_start_min");
        const cJSON *je = cJSON_GetObjectItemCaseSensitive(root, "away_end_min");
        if (cJSON_IsNumber(js) || cJSON_IsNumber(je)) {
            const away_alert_cfg_t ac = away_alert_get_cfg();
            const int st = cJSON_IsNumber(js) ? js->valueint : (int)ac.start_min;
            const int en = cJSON_IsNumber(je) ? je->valueint : (int)ac.end_min;
            away_alert_set_window(st, en);
        }
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "away_cooldown_sec")) != NULL && cJSON_IsNumber(j)) {
        away_alert_set_cooldown(j->valueint);
    }
    if ((j = cJSON_GetObjectItemCaseSensitive(root, "alert_topic")) != NULL && cJSON_IsString(j) && j->valuestring != NULL) {
        away_alert_set_topic(j->valuestring);
    }
}

/* ---------- GET /api/state ---------- */
static void add_motion_json(cJSON *o)
{
    csi_motion_info_t m;
    csi_motion_get(&m);
    cJSON *mo = cJSON_AddObjectToObject(o, "motion");
    cJSON_AddBoolToObject(mo, "en", m.en);
    cJSON_AddBoolToObject(mo, "active", m.active);
    cJSON_AddNumberToObject(mo, "score", m.score);
    cJSON_AddNumberToObject(mo, "peak", m.peak);
    cJSON_AddNumberToObject(mo, "sens", m.sens);
    cJSON_AddNumberToObject(mo, "pps", m.pps);
    cJSON_AddNumberToObject(mo, "pkts", (double)m.pkts);
    cJSON_AddNumberToObject(mo, "base", m.base);
    cJSON_AddNumberToObject(mo, "thr", m.thr);
    cJSON_AddNumberToObject(mo, "state", m.state);
    cJSON_AddBoolToObject(mo, "hw_on", m.hw_on);
    cJSON_AddBoolToObject(mo, "failsafe", m.failsafe);
}

/* v2.0.4: CSI 진단 성격의 csi 객체 — hw_on(esp_wifi_set_csi(true) 성공 여부), failsafe(RTC 페일세이프 OFF),
 * pps(초당 CSI 패킷), pkts(누적). 웹 배지가 "패킷 0 (공유기 무응답)"·"페일세이프 꺼짐"을 가릴 수 있게 한다. */
static void add_csi_json(cJSON *o)
{
    csi_motion_info_t m;
    csi_motion_get(&m);
    cJSON *c = cJSON_AddObjectToObject(o, "csi");
    cJSON_AddBoolToObject(c, "en", m.en);
    cJSON_AddBoolToObject(c, "hw_on", m.hw_on);
    cJSON_AddBoolToObject(c, "failsafe", m.failsafe);
    cJSON_AddNumberToObject(c, "pps", m.pps);
    cJSON_AddNumberToObject(c, "pkts", (double)m.pkts);
    cJSON_AddBoolToObject(c, "active", m.active);
}

/* v2.0.7 잠꼬대 녹음 상태 JSON — 전체 응답·/api/sleep_rec/list 공통 */
static void add_sleep_rec_fields(cJSON *sr, const sleep_rec_info_t *ri)
{
    cJSON_AddBoolToObject(sr, "en", ri->en);
    cJSON_AddNumberToObject(sr, "thr", ri->sens);        /* 민감도 10~100 (NVS rec_thr) */
    cJSON_AddNumberToObject(sr, "amp_thr", ri->thr);     /* 현재 문턱 진폭 (절대값 평균) */
    cJSON_AddNumberToObject(sr, "state", ri->state);     /* 0 꺼짐 · 1 대기 · 2 무장 · 3 녹음 중 · 4 마이크 오류 */
    cJSON_AddBoolToObject(sr, "recording", ri->recording);
    cJSON_AddBoolToObject(sr, "armed", ri->armed);
    cJSON_AddNumberToObject(sr, "clips_today", ri->clips_today);
}

/* v2.0.4: QMI8658 실시간 상태 — display 객체에 IMU 생존 여부와 마지막 가속도(g)를 노출한다.
 *  imu_ok : autorot_available() (QMI8658 초기화 성공 여부)
 *  imu_ax/imu_ay/imu_az : autorot_get_accel() 값 (g 단위, 소수 둘째 자리로 반올림). 아직 못 읽었으면 null
 *  로그 없음 — 1초 폴링(?mv=1)에서도 부른다. */
static void add_imu_json(cJSON *d)
{
    cJSON_AddBoolToObject(d, "imu_ok", autorot_available());
    float ax = 0.0f, ay = 0.0f, az = 0.0f;
    if (autorot_get_accel(&ax, &ay, &az)) {
        cJSON_AddNumberToObject(d, "imu_ax", round((double)ax * 100.0) / 100.0);
        cJSON_AddNumberToObject(d, "imu_ay", round((double)ay * 100.0) / 100.0);
        cJSON_AddNumberToObject(d, "imu_az", round((double)az * 100.0) / 100.0);
    } else {
        cJSON_AddNullToObject(d, "imu_ax");
        cJSON_AddNullToObject(d, "imu_ay");
        cJSON_AddNullToObject(d, "imu_az");
    }
}

static esp_err_t api_state_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    add_motion_json(o);
    add_csi_json(o);

    if (query_flag(req, "mv")) {
        /* 1초 폴링용 경량 응답 */
        sleep_report_t *r = (sleep_report_t *)malloc(sizeof(*r));
        if (r != NULL) {
            csi_motion_sleep_report(r);
            cJSON *so = cJSON_AddObjectToObject(o, "sleep_live");
            cJSON_AddNumberToObject(so, "state", csi_motion_sleeping() ? 1 : 0);
            if (r->valid) {
                cJSON_AddNumberToObject(so, "score", r->score);
                cJSON_AddNumberToObject(so, "sleep_min", r->sleep_min);
                cJSON_AddNumberToObject(so, "toss", r->toss_cnt);
                cJSON_AddNumberToObject(so, "awake_cnt", r->awake_cnt);
                cJSON_AddStringToObject(so, "sleep_at", r->sleep_at);
                cJSON_AddStringToObject(so, "wake_at", r->wake_at);
                cJSON_AddBoolToObject(so, "live", r->live);
                cJSON *pt = cJSON_AddObjectToObject(so, "parts");
                cJSON_AddNumberToObject(pt, "time", r->p_time);
                cJSON_AddNumberToObject(pt, "toss", r->p_toss);
                cJSON_AddNumberToObject(pt, "awake", r->p_awake);
                cJSON_AddNumberToObject(pt, "reg", r->p_reg);
            }
            free(r);
        }
        cJSON *d = cJSON_AddObjectToObject(o, "display");
        cJSON_AddNumberToObject(d, "bright", ui_brightness_current());
        cJSON_AddBoolToObject(d, "sleeping", ui_sleeping());
        cJSON_AddBoolToObject(d, "popup", ui_popup_active());
        cJSON_AddNumberToObject(d, "rot", screen_rot_get());
        cJSON_AddBoolToObject(d, "auto_rot", screen_rot_auto_get());
        cJSON_AddBoolToObject(d, "rot_swap", screen_rot_swap_get());
        /* v2.0.9 아날로그 시계 상태 (?mv=1 경량 응답에도 포함) */
        cJSON_AddNumberToObject(d, "clk_mode", analog_clock_mode());
        cJSON_AddNumberToObject(d, "clk_dx", analog_clock_dx());
        cJSON_AddNumberToObject(d, "clk_dy", analog_clock_dy());
        cJSON_AddBoolToObject(d, "has_dial", analog_clock_has_dial());
        add_imu_json(d);
        cJSON *pl = cJSON_AddObjectToObject(o, "play");
        cJSON_AddStringToObject(pl, "state", brief_player_state_name());
        cJSON_AddBoolToObject(pl, "busy", brief_player_is_busy());
        cJSON *rl = cJSON_AddObjectToObject(o, "sleep_rec_live"); /* v2.0.7 1초 폴링 — 배지용 상태만 */
        sleep_rec_info_t ri;
        sleep_rec_get_info(&ri);
        cJSON_AddNumberToObject(rl, "state", ri.state);
        cJSON_AddBoolToObject(rl, "recording", ri.recording);
        cJSON_AddBoolToObject(rl, "armed", ri.armed);
        cJSON_AddNumberToObject(rl, "clips_today", ri.clips_today);
        cJSON_AddBoolToObject(o, "brief_played_today", brief_player_brief_played_today());
        const esp_err_t e = send_json(req, o);
        cJSON_Delete(o);
        return e;
    }

    /* --- 전체 상태 --- */
    cJSON_AddStringToObject(o, "ver", FW_VERSION);
    cJSON_AddNumberToObject(o, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    extern const char *boot_reset_reason_name(esp_reset_reason_t r);
    cJSON_AddStringToObject(o, "reset", boot_reset_reason_name(esp_reset_reason()));
    cJSON *heap = cJSON_AddObjectToObject(o, "heap");
    cJSON_AddNumberToObject(heap, "int_kb", heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    /* v2.0.2: 내부 SRAM 최대 연속 블록 — TLS·HTTP 클라이언트 할당 여유를 함께 본다 */
    cJSON_AddNumberToObject(heap, "int_max_kb", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
    cJSON_AddNumberToObject(heap, "psram_kb", heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);

    /* 시각 */
    {
        cJSON *t = cJSON_AddObjectToObject(o, "time");
        cJSON_AddBoolToObject(t, "valid", timesync_valid());
        cJSON_AddBoolToObject(t, "synced", timesync_synced());
        cJSON_AddNumberToObject(t, "epoch", (double)time(NULL));
        static const char *const wd[7] = {"일", "월", "화", "수", "목", "금", "토"};
        if (timesync_valid()) {
            struct tm kt;
            memset(&kt, 0, sizeof(kt));
            timesync_kst_tm(&kt);
            char d[16], h[8];
            snprintf(d, sizeof(d), "%04d-%02d-%02d", kt.tm_year + 1900, kt.tm_mon + 1, kt.tm_mday);
            snprintf(h, sizeof(h), "%02d:%02d", kt.tm_hour, kt.tm_min);
            cJSON_AddStringToObject(t, "date", d);
            cJSON_AddStringToObject(t, "hhmm", h);
            cJSON_AddStringToObject(t, "weekday", wd[kt.tm_wday % 7]);
        } else {
            cJSON_AddStringToObject(t, "date", "");
            cJSON_AddStringToObject(t, "hhmm", "--:--");
            cJSON_AddStringToObject(t, "weekday", "");
        }
    }

    /* Wi-Fi */
    {
        cJSON *w = cJSON_AddObjectToObject(o, "wifi");
        cJSON_AddNumberToObject(w, "state", (int)wifi_mgr_state());
        cJSON_AddStringToObject(w, "ip", wifi_mgr_ip());
        cJSON_AddStringToObject(w, "ssid", wifi_mgr_ssid());
        cJSON_AddNumberToObject(w, "rssi", wifi_mgr_rssi());
        cJSON_AddNumberToObject(w, "slot", wifi_mgr_active_slot());
        cJSON_AddBoolToObject(w, "ap_mode", wifi_mgr_ap_active());
        cJSON *slots = cJSON_AddArrayToObject(w, "slots");
        for (int i = 0; i < wifi_mgr_slot_count(); i++) {
            cJSON *s = cJSON_CreateObject();
            cJSON_AddNumberToObject(s, "i", i);
            cJSON_AddStringToObject(s, "ssid", wifi_mgr_slot_ssid(i));
            cJSON_AddBoolToObject(s, "present", wifi_mgr_slot_present(i));
            cJSON_AddBoolToObject(s, "active", i == wifi_mgr_active_slot());
            cJSON_AddItemToArray(slots, s);
        }
    }

    /* SD */
    {
        cJSON *sd = cJSON_AddObjectToObject(o, "sd");
        uint64_t total = 0, freeb = 0;
        const bool usage = sd_store_usage(&total, &freeb, false);
        cJSON_AddBoolToObject(sd, "ready", sd_store_ready());
        cJSON_AddNumberToObject(sd, "free_mb", usage ? (double)(freeb / (1024ULL * 1024ULL)) : 0);
        cJSON_AddNumberToObject(sd, "total_mb", usage ? (double)(total / (1024ULL * 1024ULL)) : 0);
        cJSON_AddNumberToObject(sd, "free_gb", usage ? (double)freeb / (1024.0 * 1024.0 * 1024.0) : 0);
        cJSON_AddNumberToObject(sd, "total_gb", usage ? (double)total / (1024.0 * 1024.0 * 1024.0) : 0);
        cJSON_AddStringToObject(sd, "err", sd_store_ready() ? "" : sd_store_error_name());
    }

    /* 수면 리포트 + 타임라인 + 7일 */
    {
        sleep_report_t *r = (sleep_report_t *)malloc(sizeof(*r));
        cJSON *sl = cJSON_AddObjectToObject(o, "sleep");
        cJSON_AddNumberToObject(sl, "state", csi_motion_sleeping() ? 1 : 0);
        if (r != NULL) {
            csi_motion_sleep_report(r);
            cJSON_AddBoolToObject(sl, "valid", r->valid);
            cJSON_AddBoolToObject(sl, "live", r->live);
            cJSON_AddStringToObject(sl, "date", r->date);
            cJSON_AddStringToObject(sl, "sleep_at", r->sleep_at);
            cJSON_AddStringToObject(sl, "wake_at", r->wake_at);
            cJSON_AddNumberToObject(sl, "sleep_min", r->sleep_min);
            cJSON_AddNumberToObject(sl, "toss", r->toss_cnt);
            cJSON_AddNumberToObject(sl, "awake_cnt", r->awake_cnt);
            cJSON *at = cJSON_AddArrayToObject(sl, "awake_times");
            for (int i = 0; i < 3; i++) {
                if (r->awake_times[i][0] != '\0') {
                    cJSON_AddItemToArray(at, cJSON_CreateString(r->awake_times[i]));
                }
            }
            cJSON_AddNumberToObject(sl, "score", r->score);
            cJSON_AddStringToObject(sl, "grade", r->live ? "수면 중" : grade_of(r->score));
            cJSON *pt = cJSON_AddObjectToObject(sl, "parts");
            cJSON_AddNumberToObject(pt, "time", r->p_time);
            cJSON_AddNumberToObject(pt, "toss", r->p_toss);
            cJSON_AddNumberToObject(pt, "awake", r->p_awake);
            cJSON_AddNumberToObject(pt, "reg", r->p_reg);
            free(r);
        }
        uint8_t *tl = (uint8_t *)malloc(288);
        if (tl != NULL) {
            csi_motion_timeline(tl);
            cJSON *arr = cJSON_AddArrayToObject(sl, "timeline");
            for (int i = 0; i < 288; i++) {
                cJSON_AddItemToArray(arr, cJSON_CreateNumber(tl[i]));
            }
            free(tl);
        }
        sleep_day_t week[7];
        const int wn = csi_motion_week(week, 7);
        cJSON *wa = cJSON_AddArrayToObject(sl, "week");
        for (int i = 0; i < wn; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "date", week[i].date);
            cJSON_AddStringToObject(it, "sleep_at", week[i].sleep_at);
            cJSON_AddStringToObject(it, "wake_at", week[i].wake_at);
            cJSON_AddNumberToObject(it, "sleep_min", week[i].sleep_min);
            cJSON_AddNumberToObject(it, "score", week[i].score);
            cJSON_AddNumberToObject(it, "toss", week[i].toss_cnt);
            cJSON_AddNumberToObject(it, "awake", week[i].awake_cnt);
            cJSON_AddItemToArray(wa, it);
        }
    }

    /* 브리핑 */
    {
        status_snapshot_t *st = (status_snapshot_t *)heap_caps_calloc(1, sizeof(*st), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (st == NULL) {
            st = (status_snapshot_t *)calloc(1, sizeof(*st));
        }
        cJSON *b = cJSON_AddObjectToObject(o, "brief");
        cJSON *s = cJSON_AddObjectToObject(o, "status");
        if (st != NULL) {
            status_client_get(st);
            char today[12] = "";
            if (timesync_valid()) {
                struct tm kt;
                memset(&kt, 0, sizeof(kt));
                timesync_kst_tm(&kt);
                snprintf(today, sizeof(today), "%04d-%02d-%02d", kt.tm_year + 1900, kt.tm_mon + 1, kt.tm_mday);
            }
            const bool ready_today = (today[0] != '\0') && (strcmp(st->briefing_date, today) == 0) &&
                                     (st->briefing_audio_url[0] != '\0');
            cJSON_AddStringToObject(b, "date", st->briefing_date);
            cJSON_AddBoolToObject(b, "has_audio", st->briefing_audio_url[0] != '\0');
            cJSON_AddBoolToObject(b, "has_text", st->briefing_text[0] != '\0');
            cJSON_AddBoolToObject(b, "ready_today", ready_today);
            cJSON_AddBoolToObject(b, "played_today", brief_player_brief_played_today());
            cJSON_AddStringToObject(b, "text", st->briefing_text);
            const csi_opts_t op = csi_motion_get_opts();
            cJSON_AddBoolToObject(b, "auto_wake", op.brief_wake && (BRIEF_AUTOPLAY != 0));
            cJSON_AddNumberToObject(b, "wake_min", csi_motion_wake_min_get());
            cJSON_AddStringToObject(b, "state", brief_player_state_name());
            cJSON_AddBoolToObject(b, "downloading", brief_player_brief_downloading());

            cJSON_AddBoolToObject(s, "valid", st->valid);
            cJSON_AddStringToObject(s, "updated", st->updated);
            cJSON_AddNumberToObject(s, "missing_total", st->missing_total);
            cJSON_AddNumberToObject(s, "delivery_total", st->delivery_total);
            cJSON_AddStringToObject(s, "error", st->error);
            cJSON *ma = cJSON_AddArrayToObject(s, "missing");
            for (int i = 0; i < st->missing_count; i++) {
                cJSON_AddItemToArray(ma, cJSON_CreateString(st->missing[i]));
            }
            cJSON *da = cJSON_AddArrayToObject(s, "deliveries");
            for (int i = 0; i < st->delivery_count; i++) {
                cJSON *it = cJSON_CreateObject();
                cJSON_AddStringToObject(it, "date", st->deliveries[i].date);
                cJSON_AddStringToObject(it, "client", st->deliveries[i].client);
                cJSON_AddNumberToObject(it, "count", st->deliveries[i].count);
                cJSON_AddNumberToObject(it, "kg", st->deliveries[i].kg);
                cJSON_AddItemToArray(da, it);
            }
            heap_caps_free(st);
        }
    }

    /* v2.0.7 잠꼬대 녹음 상태 (클립 목록은 GET /api/sleep_rec/list · 목록이 크면 전체 응답을 가볍게 유지) */
    {
        sleep_rec_info_t ri;
        sleep_rec_get_info(&ri);
        cJSON *sr = cJSON_AddObjectToObject(o, "sleep_rec");
        add_sleep_rec_fields(sr, &ri);
    }

    /* 옵션·화면 */
    {
        const csi_opts_t op = csi_motion_get_opts();
        cJSON *opj = cJSON_AddObjectToObject(o, "opts");
        cJSON_AddBoolToObject(opj, "mood", op.mood);
        cJSON_AddBoolToObject(opj, "home", op.home);
        cJSON_AddBoolToObject(opj, "wake_boost", op.wake_boost);
        cJSON_AddBoolToObject(opj, "show_summary", op.show_summary);
        cJSON_AddBoolToObject(opj, "brief_wake", op.brief_wake);

        cJSON *d = cJSON_AddObjectToObject(o, "display");
        cJSON_AddNumberToObject(d, "bright", ui_brightness_current());
        cJSON_AddNumberToObject(d, "day_bright", ui_day_bright_get());
        cJSON_AddNumberToObject(d, "sleep_bright", ui_sleep_bright_get());
        cJSON_AddBoolToObject(d, "night_mode", ui_night_mode_get());
        cJSON_AddBoolToObject(d, "auto_rot", screen_rot_auto_get());
        cJSON_AddNumberToObject(d, "rot", screen_rot_get());
        cJSON_AddBoolToObject(d, "rot_swap", screen_rot_swap_get());
        add_imu_json(d);
        cJSON_AddNumberToObject(d, "vol", brief_player_volume_get());
        cJSON_AddBoolToObject(d, "spk_eq", brief_player_spk_eq_get());
        cJSON_AddBoolToObject(d, "sleeping", ui_sleeping());
        cJSON_AddBoolToObject(d, "popup", ui_popup_active());
        /* v2.0.9 아날로그 시계 상태 — clk_mode(0 디지털 / 1 아날로그) · clk_dx·clk_dy · has_dial(SD dial.rgb565) */
        cJSON_AddNumberToObject(d, "clk_mode", analog_clock_mode());
        cJSON_AddNumberToObject(d, "clk_dx", analog_clock_dx());
        cJSON_AddNumberToObject(d, "clk_dy", analog_clock_dy());
        cJSON_AddBoolToObject(d, "has_dial", analog_clock_has_dial());
    }

    /* 재생 상태 */
    {
        cJSON *pl = cJSON_AddObjectToObject(o, "play");
        cJSON_AddStringToObject(pl, "state", brief_player_state_name());
        cJSON_AddBoolToObject(pl, "busy", brief_player_is_busy());
    }

    /* ntfy */
    {
        ntfy_rx_status_t ns;
        ntfy_rx_get_status(&ns);
        cJSON *n = cJSON_AddObjectToObject(o, "ntfy");
        cJSON_AddBoolToObject(n, "connected", ns.connected);
        cJSON_AddBoolToObject(n, "topic_set", ns.topic_set);
        cJSON_AddStringToObject(n, "topic", ns.topic);
        cJSON_AddNumberToObject(n, "rx_count", ns.rx_count);
        cJSON_AddStringToObject(n, "last_title", ns.last_title);
        cJSON_AddStringToObject(n, "last_error", ns.last_error);
        cJSON_AddNumberToObject(n, "last_rx", (double)ns.last_rx_epoch);
    }

    /* v2.0.15 외출(출근 후 빈 방) 침입 알림 상태 — 모드·시간대·전용 토픽·마지막 발송 결과 */
    {
        const away_alert_cfg_t ac = away_alert_get_cfg();
        away_alert_status_t as;
        away_alert_get_status(&as);
        cJSON *aw = cJSON_AddObjectToObject(o, "away");
        cJSON_AddStringToObject(aw, "mode", away_mode_str(ac.mode));
        cJSON_AddNumberToObject(aw, "start_min", ac.start_min);
        cJSON_AddNumberToObject(aw, "end_min", ac.end_min);
        cJSON_AddNumberToObject(aw, "cooldown_sec", ac.cooldown_sec);
        cJSON_AddStringToObject(aw, "topic", as.topic);
        cJSON_AddBoolToObject(aw, "topic_custom", as.topic_custom);
        cJSON_AddBoolToObject(aw, "empty", as.empty);
        cJSON_AddBoolToObject(aw, "eligible", as.eligible);
        cJSON_AddBoolToObject(aw, "last_ok", as.last_ok);
        cJSON_AddNumberToObject(aw, "last_http", as.last_http);
        cJSON_AddStringToObject(aw, "last_error", as.last_error);
        cJSON_AddNumberToObject(aw, "sent_count", as.sent_count);
        cJSON_AddNumberToObject(aw, "last_sent_epoch", (double)as.last_sent_epoch);
        cJSON_AddNumberToObject(aw, "last_motion_epoch", (double)as.last_motion_epoch);
    }

    /* OTA */
    {
        cJSON *ot = cJSON_AddObjectToObject(o, "ota");
        cJSON_AddNumberToObject(ot, "state", (int)ota_github_state());
        cJSON_AddNumberToObject(ot, "pct", ota_github_percent());
        cJSON_AddStringToObject(ot, "msg", ota_github_message());
        cJSON_AddStringToObject(ot, "latest", ota_github_latest());
    }

    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

/* ---------- POST /api/cfg ----------
 *  v2.0.11: {"action":"wake"} 가 들어오면 설정 저장 대신 수동 수면 해제(기상 처리)를 수행한다
 *  (새 HTTP 핸들러 없이 기존 핸들러를 그대로 쓰기 위해 action 필드로 통합 — 핸들러 31개 유지). */
static esp_err_t api_cfg_post(httpd_req_t *req)
{
    char body[768];
    if (read_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *ja = cJSON_GetObjectItemCaseSensitive(root, "action");
    const bool wake_req = cJSON_IsString(ja) && ja->valuestring != NULL && strcmp(ja->valuestring, "wake") == 0;
    bool woke = false;
    if (wake_req) {
        woke = csi_motion_wake_manual();
        sd_log("SLEEP", "웹 [수면 해제 (기상 처리)] 요청 (%s)", woke ? "수면 중 → 기상 처리" : "수면 중 아님 · 무시");
    }
    apply_cfg_json(root);
    cJSON_Delete(root);
    cJSON *o = build_cfg_json();
    cJSON_AddBoolToObject(o, "ok", true);
    if (wake_req) {
        cJSON_AddBoolToObject(o, "woke", woke);
        cJSON_AddBoolToObject(o, "sleeping", csi_motion_sleeping());
    }
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

static esp_err_t api_briefing_play_post(httpd_req_t *req)
{
    brief_player_play_briefing_manual();
    sd_log("BRIEF", "웹 [지금 브리핑 듣기] 요청");
    return send_ok(req);
}

/* v2.0.6: 웹 [귀가 안내 듣기] 테스트 — 귀가 환영과 같은 팝업·딩동·음성 안내를 지금 바로 재생 */
static esp_err_t api_welcome_test_post(httpd_req_t *req)
{
    const bool ready = csi_motion_welcome_test();
    sd_log("CSI", "웹 [귀가 안내 듣기] 테스트 (%s)", ready ? "오늘 안내" : "기본 폴백");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "ready", ready);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

static esp_err_t api_alert_stop_post(httpd_req_t *req)
{
    (void)req;
    brief_player_abort();
    ui_popup_dismiss();
    sd_log("NTFY", "웹 [재생 중지] — 브리핑·알림·귀가 안내 중단");
    return send_ok(req);
}

/* ---------- v2.0.7 잠꼬대 녹음 API ----------
 *  GET  /api/sleep_rec/list                       오늘(KST) 날짜·상태·클립 배열
 *  GET  /api/sleep_rec/file?f=YYYY-MM-DD/HHMMSS.wav 경로 엄격 검증(.. / 추가 경로 금지) 후 WAV 스트리밍 — %2F/%2f 도 '/' 로 디코딩(v2.0.12)
 *  POST /api/sleep_rec/delete {"f":"..."} | {"all":true}   단일/전체 삭제 */
static esp_err_t api_sleep_rec_list_get(httpd_req_t *req)
{
    (void)req;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    sleep_rec_info_t ri;
    sleep_rec_get_info(&ri);
    add_sleep_rec_fields(o, &ri);
    char today[12] = "";
    if (timesync_valid()) {
        struct tm kt;
        memset(&kt, 0, sizeof(kt));
        timesync_kst_tm(&kt);
        snprintf(today, sizeof(today), "%04d-%02d-%02d", kt.tm_year + 1900, kt.tm_mon + 1, kt.tm_mday);
    }
    cJSON_AddStringToObject(o, "date", today);
    cJSON_AddNumberToObject(o, "keep_days", SLEEP_REC_KEEP_DAYS); /* v2.0.20 */
    cJSON_AddBoolToObject(o, "sd", sd_store_ready());
    cJSON *arr = cJSON_AddArrayToObject(o, "clips");
    int count = 0;
    if (today[0] != '\0' && sd_store_ready()) {
        /* v2.0.20: 최근 3일(오늘·어제·그제) 클립을 합쳐 반환, 항목마다 date 필드 포함.
         * 배열은 기존 SLEEP_REC_LIST_MAX(200) 상한을 날짜 합산에도 그대로 적용(PSRAM 할당). */
        sleep_rec_file_t *fl = (sleep_rec_file_t *)heap_caps_malloc(sizeof(*fl) * SLEEP_REC_LIST_MAX,
                                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (fl == NULL) {
            fl = (sleep_rec_file_t *)malloc(sizeof(*fl) * SLEEP_REC_LIST_MAX);
        }
        if (fl != NULL) {
            const int64_t now_epoch = (int64_t)time(NULL);
            for (int k = 0; k < SLEEP_REC_KEEP_DAYS && count < SLEEP_REC_LIST_MAX; k++) {
                char day[12];
                struct tm dt;
                const time_t ktime = (time_t)(now_epoch - (int64_t)k * 86400 + 9 * 3600);
                gmtime_r(&ktime, &dt);
                snprintf(day, sizeof(day), "%04d-%02d-%02d", dt.tm_year + 1900, dt.tm_mon + 1, dt.tm_mday);
                const int n = sd_sleep_rec_list(day, fl, SLEEP_REC_LIST_MAX - count);
                for (int i = 0; i < n; i++) {
                    cJSON *it = cJSON_CreateObject();
                    cJSON_AddStringToObject(it, "name", fl[i].name);
                    cJSON_AddStringToObject(it, "date", day);
                    char rel[32];
                    snprintf(rel, sizeof(rel), "%s/%s", day, fl[i].name);
                    cJSON_AddStringToObject(it, "path", rel);
                    char hms[12];
                    snprintf(hms, sizeof(hms), "%c%c:%c%c:%c%c", fl[i].name[0], fl[i].name[1], fl[i].name[2],
                             fl[i].name[3], fl[i].name[4], fl[i].name[5]);
                    cJSON_AddStringToObject(it, "time", hms);
                    cJSON_AddNumberToObject(it, "ms", fl[i].ms);
                    cJSON_AddNumberToObject(it, "size", fl[i].size);
                    cJSON_AddItemToArray(arr, it);
                    count++;
                }
            }
            heap_caps_free(fl);
        }
    }
    cJSON_AddNumberToObject(o, "count", count);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

static esp_err_t api_sleep_rec_file_get(httpd_req_t *req)
{
    char rel[40] = "";
    /* v2.0.12: 클라이언트가 보내는 %2F/%2f 를 '/' 로 안전하게 디코딩한 뒤 엄격 검증한다.
     *  실패 응답은 HTTP 400/404/503 상태 코드로 보내 fetch 가 !ok 로도 알 수 있게 한다(본문은 기존 JSON {ok:false,error}). */
    if (!query_str(req, "f", rel, sizeof(rel)) || !sleep_rec_decode_rel(rel) || !sleep_rec_rel_path_ok(rel)) {
        httpd_resp_set_status(req, "400 Bad Request");
        return send_err(req, "bad path");
    }
    if (!sd_store_ready()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return send_err(req, "sd not ready");
    }
    char path[112];
    if (!sd_sleep_rec_path(rel, path, sizeof(path))) {
        httpd_resp_set_status(req, "400 Bad Request");
        return send_err(req, "bad path");
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        httpd_resp_set_status(req, "404 Not Found");
        return send_err(req, "file not found");
    }
    httpd_resp_set_type(req, "audio/wav");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char buf[1024];
    size_t r;
    esp_err_t err = ESP_OK;
    while ((r = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (httpd_resp_send_chunk(req, buf, (ssize_t)r) != ESP_OK) {
            err = ESP_FAIL;
            break;
        }
    }
    fclose(fp);
    httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t api_sleep_rec_delete_post(httpd_req_t *req)
{
    char body[192];
    if (read_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *jall = cJSON_GetObjectItemCaseSensitive(root, "all");
    const cJSON *jf = cJSON_GetObjectItemCaseSensitive(root, "f");
    const bool all = cJSON_IsBool(jall) && cJSON_IsTrue(jall);
    char rel[40] = "";
    if (!all && cJSON_IsString(jf) && jf->valuestring != NULL) {
        snprintf(rel, sizeof(rel), "%s", jf->valuestring);
    }
    cJSON_Delete(root);
    if (!sd_store_ready()) {
        return send_err(req, "sd not ready");
    }
    int deleted = 0;
    if (all) {
        deleted = sd_sleep_rec_clear_all();
        sd_log("SLEEP", "웹 잠꼬대 녹음 전체 삭제(보관 중인 모든 날짜) — %d개 폴더", deleted);
    } else {
        if (!sleep_rec_rel_path_ok(rel)) {
            return send_err(req, "bad path");
        }
        if (!sd_sleep_rec_delete(rel)) {
            return send_err(req, "delete failed");
        }
        deleted = 1;
        sd_log("SLEEP", "웹 잠꼬대 녹음 삭제 — %s", rel);
    }
    sleep_rec_refresh_count();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "deleted", deleted);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

/* ---------- v2.0.9 아날로그 36mm 시계 다이얼 업로드 ----------
 *  POST /api/clock/dial        raw 바이너리 바디가 정확히 434,312 B (466×466 RGB565 LE)일 때만 저장.
 *                              /sdcard/clock/dial.tmp 로 받은 뒤 rename 으로 /sdcard/clock/dial.rgb565 교체.
 *                              완료 시 analog_clock_request_dial_reload() → 다음 타이머 틱에 즉시 반영.
 *  POST /api/clock/dial_clear  dial.rgb565 삭제 → 기본 무로고 다이얼 복귀. */
static esp_err_t api_clock_dial_post(httpd_req_t *req)
{
    const int total = (int)req->content_len;
    if (total != CLOCK_DIAL_SIZE) {
        return send_err(req, "dial must be exactly 434312 bytes (466x466 RGB565 LE)");
    }
    if (!sd_store_ready()) {
        return send_err(req, "sd not ready");
    }
    if (!sd_clock_dir_ensure()) {
        return send_err(req, "sd mkdir failed");
    }
    FILE *fp = fopen(SD_CLOCK_DIAL_TMP, "wb");
    if (fp == NULL) {
        return send_err(req, "sd open failed");
    }
    char buf[2048];
    int got = 0;
    int consec = 0;
    bool ok = true;
    while (got < total) {
        const int want = (total - got < (int)sizeof(buf)) ? (total - got) : (int)sizeof(buf);
        const int r = httpd_req_recv(req, buf, (size_t)want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++consec >= 30) {
                ok = false;
                break;
            }
            continue;
        }
        if (r <= 0) {
            ok = false;
            break;
        }
        consec = 0;
        if (fwrite(buf, 1, (size_t)r, fp) != (size_t)r) {
            ok = false;
            break;
        }
        got += r;
    }
    fclose(fp);
    if (!ok || got != total) {
        (void)remove(SD_CLOCK_DIAL_TMP);
        sd_log("CLOCK", "웹 다이얼 업로드 실패 (%d/%d B)", got, total);
        return send_err(req, "upload incomplete");
    }
    if (!sd_clock_dial_commit_tmp() || !sd_clock_dial_exists()) {
        (void)remove(SD_CLOCK_DIAL_TMP);
        sd_log("CLOCK", "웹 다이얼 저장 실패 (rename)");
        return send_err(req, "sd save failed");
    }
    analog_clock_request_dial_reload(); /* 즉시 시계 화면 리로드 */
    sd_log("CLOCK", "웹 다이얼 업로드 완료 %dB → /sdcard/clock/dial.rgb565", total);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "bytes", total);
    cJSON_AddBoolToObject(o, "has_dial", true);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

static esp_err_t api_clock_dial_clear_post(httpd_req_t *req)
{
    if (!sd_store_ready()) {
        return send_err(req, "sd not ready");
    }
    if (!sd_clock_dial_clear()) {
        return send_err(req, "delete failed");
    }
    analog_clock_request_dial_reload(); /* 기본 무로고 다이얼로 복귀 */
    sd_log("CLOCK", "웹 다이얼 삭제 → 기본 무로고 다이얼 복귀");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "has_dial", false);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

static esp_err_t send_file_stream(httpd_req_t *req, const char *path, const char *ctype, const char *disp_name)
{
    /* v2.0.14: httpd_resp_set_hdr() 는 문자열을 복사하지 않고 포인터만 보관한다.
     *  hdr 을 if 블록 안 지역 변수로 두면 블록이 끝난 뒤 아래 char buf[1024] 가 같은 스택을 덮어써
     *  Content-Disposition 이 깨지고 (.log 다운로드가 attachment 대신 텍스트로 열림) 헤더가 사라졌다.
     *  hdr 은 함수 스코프에 두어 while 루프·최종 httpd_resp_send_chunk(NULL, 0) 까지 유효하게 유지한다. */
    char hdr[128] = {0};
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return send_err(req, "file not found");
    }
    httpd_resp_set_type(req, ctype);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (disp_name != NULL && disp_name[0] != '\0') {
        snprintf(hdr, sizeof(hdr), "attachment; filename=\"%s\"", disp_name);
        httpd_resp_set_hdr(req, "Content-Disposition", hdr);
    }
    char buf[1024];
    size_t r;
    esp_err_t err = ESP_OK;
    while ((r = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (httpd_resp_send_chunk(req, buf, (ssize_t)r) != ESP_OK) {
            err = ESP_FAIL;
            break;
        }
    }
    fclose(fp);
    httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t api_sleep_csv_get(httpd_req_t *req)
{
    char ym[16] = "";
    if (!query_str(req, "ym", ym, sizeof(ym)) || strlen(ym) < 7) {
        if (!timesync_valid()) {
            return send_err(req, "time not synced");
        }
        struct tm kt;
        memset(&kt, 0, sizeof(kt));
        timesync_kst_tm(&kt);
        snprintf(ym, sizeof(ym), "%04d-%02d", kt.tm_year + 1900, kt.tm_mon + 1);
    }
    char path[64];
    if (!sd_sleep_csv_path(ym, path, sizeof(path)) || !sd_sleep_csv_exists(ym)) {
        return send_err(req, "no sleep csv");
    }
    if (!query_flag(req, "dl")) {
        httpd_resp_set_type(req, "text/csv; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        FILE *fp = fopen(path, "rb");
        if (fp == NULL) {
            return send_err(req, "open failed");
        }
        char buf[512];
        size_t r;
        while ((r = fread(buf, 1, sizeof(buf), fp)) > 0) {
            httpd_resp_send_chunk(req, buf, (ssize_t)r);
        }
        fclose(fp);
        httpd_resp_send_chunk(req, NULL, 0);
        return ESP_OK;
    }
    char name[48];
    snprintf(name, sizeof(name), "sleep_%s.csv", ym);
    sd_log("SD", "수면 CSV 다운로드 %s", ym);
    return send_file_stream(req, path, "text/csv; charset=utf-8", name);
}

static esp_err_t api_logs_get(httpd_req_t *req)
{
    char path[64];
    sd_log_today_path(path, sizeof(path));
    if (query_flag(req, "dl")) {
        if (!sd_store_ready()) {
            return send_err(req, "sd not ready");
        }
        char base[24] = "boot";
        const char *slash = strrchr(path, '/');
        if (slash != NULL) {
            snprintf(base, sizeof(base), "%s", slash + 1);
        }
        char name[48];
        snprintf(name, sizeof(name), "gonibot-%s", base);
        sd_log("SD", "로그 다운로드 요청");
        return send_file_stream(req, path, "text/plain; charset=utf-8", name);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "sd", sd_store_ready());
    cJSON_AddNumberToObject(o, "size", (double)sd_log_size());
    size_t len = 0;
    char *txt = sd_log_read_tail_lines(100, &len);
    cJSON_AddStringToObject(o, "text", (txt != NULL) ? txt : "");
    if (txt != NULL) {
        heap_caps_free(txt);
    }
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

static esp_err_t api_settings_backup_post(httpd_req_t *req)
{
    cJSON *o = build_cfg_json();
    cJSON_AddStringToObject(o, "saved_at", "");
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (txt == NULL) {
        return send_err(req, "no memory");
    }
    const size_t len = strlen(txt);
    const bool ok = sd_settings_save(txt, len);
    cJSON_free(txt);
    sd_log("SD", "설정 백업 config/settings.json %s (%uB)", ok ? "저장" : "실패", (unsigned)len);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", ok);
    if (!ok) {
        cJSON_AddStringToObject(r, "error", sd_store_ready() ? "write failed" : "sd not ready");
    }
    const esp_err_t e = send_json(req, r);
    cJSON_Delete(r);
    return e;
}

static esp_err_t api_sleep_clear_post(httpd_req_t *req)
{
    csi_motion_sleep_clear();
    return send_ok(req);
}

/* ---------- 아리 구데이터 정리 ---------- */
static const char *const s_ari_nvs_keys[] = {
    "oai_key", "hotword", "alarms", "bg_on", "eye_theme", "tts_model", "tts_voice", "llm_prov",
    "gem_key", "groq_key", "tavily_key", "llm_model", "chk_date", "chk_bits", "prof_ok",
};

static const char *const s_ari_sd_paths[] = {
    "/sdcard/archive",           "/sdcard/sounds",           "/sdcard/tts",
    "/sdcard/voice_memos",       "/sdcard/bg",               "/sdcard/gonibot_prices.json",
    "/sdcard/gonibot_prices.tmp","/sdcard/gonibot_secrets.enc", "/sdcard/gonibot_secrets.tmp",
    "/sdcard/gonibot_profile.json", "/sdcard/ari_memory.json", "/sdcard/wake_reply_master2.wav",
    "/sdcard/wake_reply_master.wav",
};

static esp_err_t api_ari_cleanup_post(httpd_req_t *req)
{
    /* 절대 nvs_erase_all() 금지 — 보존 키(집 Wi-Fi·회전·시각·수면 설정)를 지키기 위해 개별 키만 지운다 */
    int nvs_erased = 0, nvs_absent = 0;
    cJSON *erased = cJSON_CreateArray();
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        for (size_t i = 0; i < sizeof(s_ari_nvs_keys) / sizeof(s_ari_nvs_keys[0]); i++) {
            const esp_err_t e = nvs_erase_key(h, s_ari_nvs_keys[i]);
            if (e == ESP_OK) {
                nvs_erased++;
                cJSON_AddItemToArray(erased, cJSON_CreateString(s_ari_nvs_keys[i]));
            } else if (e == ESP_ERR_NVS_NOT_FOUND) {
                nvs_absent++;
            }
        }
        nvs_commit(h);
        nvs_close(h);
    }

    int sd_removed = 0, sd_absent = 0;
    cJSON *removed = cJSON_CreateArray();
    for (size_t i = 0; i < sizeof(s_ari_sd_paths) / sizeof(s_ari_sd_paths[0]); i++) {
        const char *p = s_ari_sd_paths[i];
        if (!sd_path_exists(p)) {
            sd_absent++;
            continue;
        }
        if (sd_remove_tree(p)) {
            sd_removed++;
            cJSON_AddItemToArray(removed, cJSON_CreateString(p));
        }
    }
    sd_log("SD", "아리 구데이터 정리 — NVS %d개 삭제(%d개 없음), SD %d개 삭제(%d개 없음)", nvs_erased, nvs_absent,
           sd_removed, sd_absent);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "nvs_erased", nvs_erased);
    cJSON_AddNumberToObject(o, "nvs_absent", nvs_absent);
    cJSON_AddNumberToObject(o, "sd_removed", sd_removed);
    cJSON_AddNumberToObject(o, "sd_absent", sd_absent);
    cJSON_AddItemToObject(o, "erased", erased);
    cJSON_AddItemToObject(o, "removed", removed);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

/* ---------- Wi-Fi ---------- */
static esp_err_t api_wifi_slot_post(httpd_req_t *req)
{
    int slot = query_int(req, "slot", -1);
    char body[640];
    if (read_body(req, body, sizeof(body)) != ESP_OK) {
        return send_err(req, "bad length");
    }
    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        return send_err(req, "bad json");
    }
    const cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "slot");
    if (cJSON_IsNumber(js)) {
        slot = js->valueint;
    }
    if (slot < 0 || slot >= wifi_mgr_slot_count()) {
        cJSON_Delete(root);
        return send_err(req, "bad slot");
    }
    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    const cJSON *pass = cJSON_GetObjectItemCaseSensitive(root, "pass");
    if (!cJSON_IsString(ssid) || ssid->valuestring == NULL || ssid->valuestring[0] == '\0') {
        cJSON_Delete(root);
        return send_err(req, "ssid required");
    }
    const char *pw = (cJSON_IsString(pass) && pass->valuestring != NULL) ? pass->valuestring : "";
    const esp_err_t err = wifi_mgr_slot_set(slot, ssid->valuestring, pw);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        return send_err(req, "nvs save failed");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "slot", slot + 1);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    sd_log("WIFI", "슬롯 %d SSID 저장", slot + 1);
    return e;
}

static esp_err_t api_wifi_slot_delete_post(httpd_req_t *req)
{
    int slot = query_int(req, "slot", -1);
    char body[128] = "";
    if (req->content_len > 0 && read_body(req, body, sizeof(body)) == ESP_OK) {
        cJSON *root = cJSON_Parse(body);
        if (root != NULL) {
            const cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "slot");
            if (cJSON_IsNumber(js)) {
                slot = js->valueint;
            }
            cJSON_Delete(root);
        }
    }
    if (slot < 0 || slot >= wifi_mgr_slot_count()) {
        return send_err(req, "bad slot");
    }
    const esp_err_t err = wifi_mgr_slot_clear(slot);
    if (err != ESP_OK) {
        return send_err(req, "nvs erase failed");
    }
    sd_log("WIFI", "슬롯 %d 삭제", slot + 1);
    return send_ok(req);
}

static esp_err_t api_wifi_connect_post(httpd_req_t *req)
{
    int slot = query_int(req, "slot", -1);
    char body[128] = "";
    if (req->content_len > 0 && read_body(req, body, sizeof(body)) == ESP_OK) {
        cJSON *root = cJSON_Parse(body);
        if (root != NULL) {
            const cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "slot");
            if (cJSON_IsNumber(js)) {
                slot = js->valueint;
            }
            cJSON_Delete(root);
        }
    }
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
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

static esp_err_t api_scan_get(httpd_req_t *req)
{
    char *buf = (char *)malloc(3072);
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

/* ---------- OTA ---------- */
static void reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(400));
    esp_restart();
}

static esp_err_t api_reboot_post(httpd_req_t *req)
{
    sd_log("BOOT", "웹 [재부팅] 요청");
    const esp_err_t send = send_ok(req);
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return send;
}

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

static esp_err_t api_ota_post(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (part == NULL) {
        return send_err(req, "no ota partition");
    }
    const int total_len = (int)req->content_len;
    if (total_len <= 0) {
        return send_err(req, "content-length required");
    }
    if ((uint32_t)total_len > part->size) {
        return send_err(req, "file too large");
    }
    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        return send_err(req, "ota begin failed");
    }
    char *buf = (char *)malloc(2048);
    if (buf == NULL) {
        esp_ota_abort(handle);
        return send_err(req, "no memory");
    }
    int remaining = total_len;
    int written = 0;
    int consec = 0;
    int last_r = 0;
    int last_pct = -1;
    while (remaining > 0) {
        const int want = (remaining < 2048) ? remaining : 2048;
        const int r = httpd_req_recv(req, buf, (size_t)want);
        last_r = r;
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            consec++;
            if (consec >= 60) {
                break;
            }
            continue;
        }
        if (r <= 0) {
            break;
        }
        consec = 0;
        if (esp_ota_write(handle, buf, (size_t)r) != ESP_OK) {
            last_r = -100;
            break;
        }
        written += r;
        remaining -= r;
        const int pct = written * 100 / total_len;
        if (pct / 10 != last_pct / 10) {
            last_pct = pct;
            char note[32];
            snprintf(note, sizeof(note), "OTA %d%%", pct);
            ui_post_note(note);
        }
    }
    free(buf);
    if (remaining != 0) {
        esp_ota_abort(handle);
        return send_err(req, (last_r == -100) ? "flash write failed" : "upload incomplete");
    }
    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        return send_err(req, "image invalid");
    }
    err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) {
        return send_err(req, "set boot failed");
    }
    sd_log("BOOT", "OTA 업로드 완료 %d바이트 → %s 부팅 지정·재부팅", written, part->label);
    ui_post_note("OTA 완료 · 재부팅...");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "reboot", true);
    cJSON_AddNumberToObject(o, "bytes", written);
    const esp_err_t send = send_json(req, o);
    cJSON_Delete(o);
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return send;
}

static esp_err_t api_status_refresh_post(httpd_req_t *req)
{
    const bool ok = status_client_refresh_now(3000);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "refreshed", ok);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

/* ---------- v2.0.15 [마감 분석 듣기] · 외출 침입 알림 테스트 ----------
 *  POST /api/closing/play — 5분 폴링을 기다리지 않고 즉시 Gist 재조회(최대 STATUS_CLOSING_REFRESH_WAIT_MS 9초) 후
 *  오늘자 closing_date/closing_audio_url 이 있으면 brief_player_play_closing() 으로 팝업 "오늘 마감 분석" + WAV 1회 재생.
 *  없으면 팝업 "오늘 마감 분석 음성이 아직 없어요." 안내. 귀가 환영(welcome_*) 과 완전히 분리된 경로다.
 *  스냅샷(~4KB)은 PSRAM(실패 시 내부) — httpd 스택 8192 를 지킨다. */
static esp_err_t api_closing_play_post(httpd_req_t *req)
{
    (void)req;
    const bool refreshed = status_client_refresh_now(STATUS_CLOSING_REFRESH_WAIT_MS);
    status_snapshot_t *st = (status_snapshot_t *)heap_caps_calloc(1, sizeof(*st), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (st == NULL) {
        st = (status_snapshot_t *)calloc(1, sizeof(*st));
    }
    char today[12] = "";
    if (timesync_valid()) {
        struct tm kt;
        memset(&kt, 0, sizeof(kt));
        timesync_kst_tm(&kt);
        snprintf(today, sizeof(today), "%04d-%02d-%02d", kt.tm_year + 1900, kt.tm_mon + 1, kt.tm_mday);
    }
    char date[12] = "";
    bool ready = false;
    bool started = false;
    if (st != NULL) {
        status_client_get(st);
        snprintf(date, sizeof(date), "%s", st->closing_date);
        /* v2.0.16: 자정 넘김 허용 — 날짜가 오늘이 아니어도 가장 최근 마감 분석을 재생한다. */
        ready = st->valid && st->closing_audio_url[0] != '\0';
        char title[40] = "마감 분석";
        if (st->closing_date[0] != '\0' && today[0] != '\0' && strcmp(st->closing_date, today) == 0) {
            snprintf(title, sizeof(title), "오늘 마감 분석");
        } else if (strlen(st->closing_date) == 10) {
            int m = atoi(st->closing_date + 5);
            int d = atoi(st->closing_date + 8);
            if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
                snprintf(title, sizeof(title), "%d월 %d일 마감 분석", m, d);
            }
        }
        if (ready) {
            started = brief_player_play_closing(st->closing_audio_url, st->closing_text, title);
        } else {
            char body[128];
            if (!st->valid) {
                snprintf(body, sizeof(body), "상태를 불러오지 못했어요. 잠시 뒤 다시 눌러 주세요.");
            } else {
                snprintf(body, sizeof(body), "마감 분석 음성이 아직 없어요.");
            }
            ui_show_popup(title, body, 8000);
        }
        sd_log("CLOSING", "웹 [마감 분석 듣기] — Gist 즉시 갱신 %s · %s (date=%s, valid=%d)", refreshed ? "OK" : "실패/타임아웃",
               ready ? (started ? "마감 분석 재생 요청" : "재생 요청 실패") : "마감 분석 음성 없음", date[0] ? date : "없음",
               st->valid ? 1 : 0);
        heap_caps_free(st);
    } else {
        ui_show_popup("마감 분석", "메모리가 부족해 상태를 읽지 못했어요.", 8000);
        sd_log("CLOSING", "FAIL 웹 [마감 분석 듣기] — 스냅샷 할당 실패");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "ready", ready);
    cJSON_AddStringToObject(o, "date", date);
    cJSON_AddBoolToObject(o, "refreshed", refreshed);
    cJSON_AddStringToObject(o, "today", today);
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

/* POST /api/alert/test — 테스트 알림을 전용 태스크 큐에 넣는다 (HTTPS 는 httpd 가 아니라 전용 태스크가 한다) */
static esp_err_t api_alert_test_post(httpd_req_t *req)
{
    (void)req;
    const bool queued = away_alert_send_test();
    char topic[72] = "";
    away_alert_get_topic(topic, sizeof(topic));
    sd_log("ALERT", "웹 [테스트 알림 보내기] 요청 (%s, topic=%s)", queued ? "큐" : "실패", topic[0] ? topic : "없음");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", queued);
    cJSON_AddStringToObject(o, "topic", topic);
    if (!queued) {
        cJSON_AddStringToObject(o, "error", "queue unavailable");
    }
    const esp_err_t e = send_json(req, o);
    cJSON_Delete(o);
    return e;
}

/* ---------- 서버 시작 ---------- */
#define WEB_HTTPD_MAX_OPEN_SOCKETS 7

static void web_httpd_tune(httpd_config_t *cfg)
{
    cfg->max_uri_handlers = 40; /* v2.0.15 실제 핸들러 33개 (v2.0.9 31개 + [마감 분석 듣기] /api/closing/play + 외출 침입 알림 /api/alert/test) */
    cfg->stack_size = 8192;
    cfg->max_open_sockets = WEB_HTTPD_MAX_OPEN_SOCKETS;
    cfg->lru_purge_enable = true;
    cfg->keep_alive_enable = true;
    cfg->keep_alive_idle = 10;
    cfg->keep_alive_interval = 5;
    cfg->keep_alive_count = 2;
    cfg->recv_wait_timeout = 8;
    cfg->send_wait_timeout = 10;
}

void web_server_start(void)
{
    if (s_server != NULL) {
        return;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    web_httpd_tune(&cfg);
    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP 서버 시작 실패");
        s_server = NULL;
        return;
    }
    const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_get},
        {.uri = "/index.html", .method = HTTP_GET, .handler = index_get},
        {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get},
        {.uri = "/api/state", .method = HTTP_GET, .handler = api_state_get},
        {.uri = "/api/cfg", .method = HTTP_POST, .handler = api_cfg_post},
        {.uri = "/api/briefing/play", .method = HTTP_POST, .handler = api_briefing_play_post},
        {.uri = "/api/welcome/test", .method = HTTP_POST, .handler = api_welcome_test_post},
        {.uri = "/api/closing/play", .method = HTTP_POST, .handler = api_closing_play_post},
        {.uri = "/api/alert/test", .method = HTTP_POST, .handler = api_alert_test_post},
        {.uri = "/api/sleep_rec/list", .method = HTTP_GET, .handler = api_sleep_rec_list_get},
        {.uri = "/api/sleep_rec/file", .method = HTTP_GET, .handler = api_sleep_rec_file_get},
        {.uri = "/api/sleep_rec/delete", .method = HTTP_POST, .handler = api_sleep_rec_delete_post},
        {.uri = "/api/clock/dial", .method = HTTP_POST, .handler = api_clock_dial_post},
        {.uri = "/api/clock/dial_clear", .method = HTTP_POST, .handler = api_clock_dial_clear_post},
        {.uri = "/api/alert/stop", .method = HTTP_POST, .handler = api_alert_stop_post},
        {.uri = "/api/sleep/csv", .method = HTTP_GET, .handler = api_sleep_csv_get},
        {.uri = "/api/sleep/clear", .method = HTTP_POST, .handler = api_sleep_clear_post},
        {.uri = "/api/logs", .method = HTTP_GET, .handler = api_logs_get},
        {.uri = "/api/settings/backup", .method = HTTP_POST, .handler = api_settings_backup_post},
        {.uri = "/api/ari/cleanup", .method = HTTP_POST, .handler = api_ari_cleanup_post},
        {.uri = "/api/wifi/slot", .method = HTTP_POST, .handler = api_wifi_slot_post},
        {.uri = "/api/wifi/slot/delete", .method = HTTP_POST, .handler = api_wifi_slot_delete_post},
        {.uri = "/api/wifi/connect", .method = HTTP_POST, .handler = api_wifi_connect_post},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = api_scan_get},
        {.uri = "/api/ota", .method = HTTP_POST, .handler = api_ota_post},
        {.uri = "/api/ota/github", .method = HTTP_POST, .handler = api_ota_github_post},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = api_reboot_post},
        {.uri = "/api/status/refresh", .method = HTTP_POST, .handler = api_status_refresh_post},
        {.uri = "/generate_204", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/gen_204", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = portal_redirect},
        {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = portal_redirect},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        if (httpd_register_uri_handler(s_server, &uris[i]) != ESP_OK) {
            ESP_LOGW(TAG, "핸들러 등록 실패: %s", uris[i].uri);
        }
    }
    ESP_LOGI(TAG, "웹 서버 시작 — 핸들러 %u개 · index.html.gz %uB (raw %uB)", (unsigned)(sizeof(uris) / sizeof(uris[0])),
             (unsigned)(web_index_gz_end - web_index_gz_start),
             (unsigned)(web_index_html_end - web_index_html_start));
}
