/* v2.0.15 — 외출(출근 후 빈 방) 침입 알림 (ntfy 폰 푸시) · 전용 FreeRTOS 태스크에서만 HTTPS POST */
#include "away_alert.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_config.h"
#include "sd_store.h"
#include "status_client.h"
#include "timesync.h"

static const char *TAG = "alert";

#define AWAY_MSG_ALERT 0
#define AWAY_MSG_TEST  1

typedef struct {
    uint8_t kind;
    int score;
    int64_t epoch;
} away_msg_t;

/* ---------- 순수 판정 (호스트 C 단위 시험용) ---------- */
/* ==== AWAY_ALERT_PURE_BEGIN ==== */
typedef struct {
    bool empty;              /* 빈 방 확정 (AWAY_ALERT_EMPTY_MIN 분 무움직임) */
    int64_t last_motion;     /* 깨어 있을 때 마지막 움직임 · 빈 방 확정 시각 */
    int64_t candidate_since; /* 빈 방에서 약한 움직임(후보) 시작 시각 (0 = 없음) */
    int64_t last_seen;       /* 후보 중 마지막 움직임 시각 */
    int streak;              /* 빈 방에서 active 연속 틱 수 */
    int64_t cooldown_until;  /* 다음 발송 허용 시각 */
} away_alert_state_t;

/* KST 분(0~1439) 이 자동 감시 시간대 [start_min, end_min] 안인지 (포함 · 자정 넘김 지원) */
int away_alert_minute_in_window(int minute, int start_min, int end_min)
{
    if (minute < 0 || minute > 1439 || start_min < 0 || start_min > 1439 || end_min < 0 || end_min > 1439) {
        return 0;
    }
    if (start_min == end_min) {
        return 0;
    }
    if (start_min < end_min) {
        return (minute >= start_min && minute <= end_min) ? 1 : 0;
    }
    return (minute >= start_min || minute <= end_min) ? 1 : 0; /* 자정 넘김 (예: 22:00~06:00) */
}

/* 감시 모드·시간대 판정: OFF → 0 · ON → 1 · AUTO → 시간대 안일 때 1 */
int away_alert_eligible_pure(int mode, int minute, int start_min, int end_min)
{
    if (mode == AWAY_ALERT_MODE_OFF) {
        return 0;
    }
    if (mode == AWAY_ALERT_MODE_ON) {
        return 1;
    }
    return away_alert_minute_in_window(minute, start_min, end_min);
}

/* 알림 전용 토픽 파생 — base("gonibot-hp49c8dsxmdw") → "gonibot-alert-hp49c8dsxmdw",
 * 그 밖의 이름은 "<base>-alert". 결과가 base 와 같거나 형식이 틀리면 0. */
int away_alert_derive_topic(const char *base, char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) {
        return 0;
    }
    out[0] = '\0';
    if (base == NULL || base[0] == '\0') {
        return 0;
    }
    int n;
    if (strncmp(base, "gonibot-", 8) == 0 && base[8] != '\0') {
        n = snprintf(out, out_len, "gonibot-alert-%s", base + 8);
    } else {
        n = snprintf(out, out_len, "%s-alert", base);
    }
    if (n <= 0 || (size_t)n >= out_len || n > NTFY_TOPIC_LEN) {
        out[0] = '\0';
        return 0;
    }
    for (int i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)out[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) {
            out[0] = '\0';
            return 0;
        }
    }
    if (strcmp(out, base) == 0) { /* 절대 명령 수신 토픽과 같으면 안 된다 */
        out[0] = '\0';
        return 0;
    }
    return 1;
}

void away_alert_state_reset(away_alert_state_t *st, int64_t now)
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->last_motion = now;
}

/* 200ms 틱마다 호출하는 순수 판정. 반환 1 = 지금 알림 발송(확실한 움직임 + eligible + 쿨다운 통과).
 *  - empty == false: motion(active || score >= AWAY_ALERT_MOTION_MIN_SCORE 20) 이면 last_motion = now,
 *    아니면 AWAY_ALERT_EMPTY_MIN(30분) 무움직임일 때 empty = true.
 *  - empty == true & motion: 확실한 움직임 = score >= AWAY_ALERT_SCORE(45) 또는 active 연속
 *    AWAY_ALERT_STREAK_TICKS(3틱 ≈ 0.6초). 확실해지면 빈 방 해제 + last_motion = now, eligible 이고
 *    쿨다운이 지났으면 1(발송) · 쿨다운 설정. 약한 움직임만 AWAY_ALERT_CANDIDATE_TIMEOUT_S(15초) 지속되면
 *    발송 없이 빈 방 해제. 후보 중 AWAY_ALERT_QUIET_RESET_S(5초) 조용하면 후보만 취소(빈 방 유지). */
int away_alert_step(away_alert_state_t *st, int64_t now, int score, bool active, bool eligible, int cooldown_sec)
{
    if (st == NULL) {
        return 0;
    }
    if (cooldown_sec < 0) {
        cooldown_sec = 0;
    }
    const bool motion = active || score >= AWAY_ALERT_MOTION_MIN_SCORE;

    if (!st->empty) {
        if (motion) {
            st->last_motion = now;
            st->candidate_since = 0;
            st->last_seen = 0;
            st->streak = 0;
        } else if (st->last_motion > 0 && now > st->last_motion &&
                   (now - st->last_motion) >= (int64_t)AWAY_ALERT_EMPTY_MIN * 60) {
            st->empty = true;
            st->candidate_since = 0;
            st->last_seen = 0;
            st->streak = 0;
        }
        return 0;
    }

    /* ----- 빈 방 ----- */
    if (!motion) {
        if (st->candidate_since != 0 && (now - st->last_seen) >= (int64_t)AWAY_ALERT_QUIET_RESET_S) {
            st->candidate_since = 0; /* 1틱 전파 잡음 — 후보만 취소하고 빈 방 유지 */
            st->streak = 0;
        }
        return 0;
    }

    if (st->candidate_since == 0) {
        st->candidate_since = now;
        st->streak = 0;
    }
    st->last_seen = now;

    bool strong = (score >= AWAY_ALERT_SCORE);
    if (active) {
        st->streak++;
        if (st->streak >= AWAY_ALERT_STREAK_TICKS) {
            strong = true;
        }
    } else {
        st->streak = 0;
    }

    if (strong) {
        const bool send = eligible && now >= st->cooldown_until;
        st->empty = false;
        st->last_motion = now;
        st->candidate_since = 0;
        st->last_seen = 0;
        st->streak = 0;
        if (send) {
            st->cooldown_until = now + (int64_t)cooldown_sec;
            return 1;
        }
        return 0;
    }
    if ((now - st->candidate_since) >= (int64_t)AWAY_ALERT_CANDIDATE_TIMEOUT_S) {
        /* 약한 움직임만 계속 — 사람이 있는 것으로 보고 발송 없이 빈 방 해제 */
        st->empty = false;
        st->last_motion = now;
        st->candidate_since = 0;
        st->last_seen = 0;
        st->streak = 0;
    }
    return 0;
}
/* ==== AWAY_ALERT_PURE_END ==== */

/* ---------- 상태 ---------- */
static away_alert_cfg_t s_cfg = {.mode = AWAY_ALERT_MODE_DEFAULT,
                                 .start_min = AWAY_ALERT_START_MIN_DEFAULT,
                                 .end_min = AWAY_ALERT_END_MIN_DEFAULT,
                                 .cooldown_sec = AWAY_ALERT_COOLDOWN_SEC_DEFAULT};
static away_alert_state_t s_state;
static char s_override[NTFY_TOPIC_BUF];
static QueueHandle_t s_q = NULL;
static TaskHandle_t s_task = NULL;
static volatile bool s_started = false;

static volatile int64_t s_last_motion_epoch = 0;
static volatile int64_t s_last_sent_epoch = 0;
static volatile int s_last_http = 0;
static volatile bool s_last_ok = false;
static volatile uint32_t s_sent_count = 0;
static char s_last_error[64] = "";

/* ---------- 시간 도우미 (KST = UTC+9) ---------- */
static int minute_of_day_kst(int64_t epoch)
{
    const time_t k = (time_t)(epoch + 9 * 3600);
    struct tm t;
    memset(&t, 0, sizeof(t));
    gmtime_r(&k, &t);
    return t.tm_hour * 60 + t.tm_min;
}

static void hhmm_kst(int64_t epoch, char out[8])
{
    const time_t k = (time_t)(epoch + 9 * 3600);
    struct tm t;
    memset(&t, 0, sizeof(t));
    gmtime_r(&k, &t);
    snprintf(out, 8, "%02d:%02d", t.tm_hour, t.tm_min);
}

static const char *mode_name(int mode)
{
    return (mode == AWAY_ALERT_MODE_ON) ? "ON" : ((mode == AWAY_ALERT_MODE_OFF) ? "OFF" : "AUTO");
}

/* ---------- 토픽 검증·정규화 ---------- */
static bool alert_topic_ok(const char *t)
{
    if (t == NULL) {
        return false;
    }
    const size_t n = strlen(t);
    if (n == 0 || n > NTFY_TOPIC_LEN) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)t[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

/* 입력에서 앞뒤 공백을 자르고 "https://ntfy.sh/" 형태면 토픽 부분만 꺼낸다 */
static bool alert_topic_normalize(const char *in, char *out, size_t out_len)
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
    const char *sep = strstr(in, "://");
    if (sep != NULL) {
        const char *slash = strchr(sep + 3, '/');
        if (slash == NULL) {
            return false;
        }
        p = slash + 1;
    }
    char tmp[NTFY_TOPIC_BUF];
    size_t n = 0;
    for (const char *q = p; *q != '\0' && *q != '?' && *q != '#' && *q != ' ' && *q != '\t' && *q != '\r' && *q != '\n' &&
                        *q != '/'; q++) {
        if (n + 1 >= sizeof(tmp)) {
            return false;
        }
        tmp[n++] = *q;
    }
    tmp[n] = '\0';
    if (!alert_topic_ok(tmp) || n + 1 > out_len) {
        return false;
    }
    memcpy(out, tmp, n + 1);
    return true;
}

/* ---------- NVS 설정 ---------- */
static void config_load(void)
{
    s_cfg.mode = AWAY_ALERT_MODE_DEFAULT;
    s_cfg.start_min = AWAY_ALERT_START_MIN_DEFAULT;
    s_cfg.end_min = AWAY_ALERT_END_MIN_DEFAULT;
    s_cfg.cooldown_sec = AWAY_ALERT_COOLDOWN_SEC_DEFAULT;
    s_override[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t u8;
    uint32_t u32;
    if (nvs_get_u8(h, NVS_KEY_AWAY_MODE, &u8) == ESP_OK && u8 <= AWAY_ALERT_MODE_OFF) {
        s_cfg.mode = u8;
    }
    if (nvs_get_u32(h, NVS_KEY_AWAY_START, &u32) == ESP_OK && u32 <= 1439) {
        s_cfg.start_min = (uint16_t)u32;
    }
    if (nvs_get_u32(h, NVS_KEY_AWAY_END, &u32) == ESP_OK && u32 <= 1439) {
        s_cfg.end_min = (uint16_t)u32;
    }
    if (nvs_get_u32(h, NVS_KEY_AWAY_COOL, &u32) == ESP_OK && u32 >= AWAY_ALERT_COOLDOWN_SEC_MIN &&
        u32 <= AWAY_ALERT_COOLDOWN_SEC_MAX) {
        s_cfg.cooldown_sec = (uint16_t)u32;
    }
    char stored[NTFY_TOPIC_BUF + 16];
    size_t len = sizeof(stored);
    stored[0] = '\0';
    if (nvs_get_str(h, NVS_KEY_ALERT_TOPIC, stored, &len) == ESP_OK) {
        char norm[NTFY_TOPIC_BUF];
        if (alert_topic_normalize(stored, norm, sizeof(norm))) {
            snprintf(s_override, sizeof(s_override), "%s", norm);
        }
    }
    nvs_close(h);
}

static bool nvs_save_u8_key(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, key, v);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

static bool nvs_save_u32_key(const char *key, uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u32(h, key, v);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

away_alert_cfg_t away_alert_get_cfg(void)
{
    return s_cfg;
}

bool away_alert_set_mode(uint8_t mode)
{
    if (mode > AWAY_ALERT_MODE_OFF) {
        return false;
    }
    s_cfg.mode = mode;
    const bool ok = nvs_save_u8_key(NVS_KEY_AWAY_MODE, mode);
    sd_log("ALERT", "외출 감시 모드 %s%s", mode_name(mode), ok ? "" : " (NVS 저장 실패)");
    return ok;
}

bool away_alert_set_window(int start_min, int end_min)
{
    if (start_min < 0 || start_min > 1439 || end_min < 0 || end_min > 1439 || start_min == end_min) {
        return false;
    }
    s_cfg.start_min = (uint16_t)start_min;
    s_cfg.end_min = (uint16_t)end_min;
    const bool ok = nvs_save_u32_key(NVS_KEY_AWAY_START, (uint32_t)start_min) &&
                    nvs_save_u32_key(NVS_KEY_AWAY_END, (uint32_t)end_min);
    sd_log("ALERT", "외출 감시 시간대 %02d:%02d~%02d:%02d%s", start_min / 60, start_min % 60, end_min / 60, end_min % 60,
           ok ? "" : " (NVS 저장 실패)");
    return ok;
}

bool away_alert_set_cooldown(int sec)
{
    if (sec < AWAY_ALERT_COOLDOWN_SEC_MIN || sec > AWAY_ALERT_COOLDOWN_SEC_MAX) {
        return false;
    }
    s_cfg.cooldown_sec = (uint16_t)sec;
    const bool ok = nvs_save_u32_key(NVS_KEY_AWAY_COOL, (uint32_t)sec);
    sd_log("ALERT", "외출 감시 쿨다운 %d초%s", sec, ok ? "" : " (NVS 저장 실패)");
    return ok;
}

/* ---------- 알림 전용 토픽 ---------- */
void away_alert_get_topic_info(char *effective, size_t eff_len, char *source, size_t src_len)
{
    if (effective != NULL && eff_len > 0) {
        effective[0] = '\0';
    }
    if (source != NULL && src_len > 0) {
        source[0] = '\0';
    }
    char base[NTFY_TOPIC_BUF] = "";
    status_client_get_ntfy_topic(base, sizeof(base));
    char out[72] = "";
    const char *src = "";
    if (s_override[0] != '\0' && (base[0] == '\0' || strcmp(s_override, base) != 0)) {
        snprintf(out, sizeof(out), "%s", s_override);
        src = "nvs";
    } else if (base[0] != '\0') {
        if (away_alert_derive_topic(base, out, sizeof(out))) {
            src = "auto";
        }
    }
    if (effective != NULL && eff_len > 0) {
        snprintf(effective, eff_len, "%s", out);
    }
    if (source != NULL && src_len > 0) {
        snprintf(source, src_len, "%s", src);
    }
}

void away_alert_get_topic(char *out, size_t len)
{
    away_alert_get_topic_info(out, len, NULL, 0);
}

bool away_alert_set_topic(const char *topic)
{
    char next[NTFY_TOPIC_BUF];
    next[0] = '\0';
    if (topic != NULL && topic[0] != '\0') {
        if (!alert_topic_normalize(topic, next, sizeof(next))) {
            return false;
        }
        char base[NTFY_TOPIC_BUF] = "";
        status_client_get_ntfy_topic(base, sizeof(base));
        if (base[0] != '\0' && strcmp(next, base) == 0) {
            return false; /* 명령 수신 토픽으로는 절대 알림을 보내지 않는다 */
        }
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e;
    if (next[0] == '\0') {
        e = nvs_erase_key(h, NVS_KEY_ALERT_TOPIC);
        if (e == ESP_ERR_NVS_NOT_FOUND) {
            e = ESP_OK;
        }
    } else {
        e = nvs_set_str(h, NVS_KEY_ALERT_TOPIC, next);
    }
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    if (e != ESP_OK) {
        return false;
    }
    snprintf(s_override, sizeof(s_override), "%s", next);
    sd_log("ALERT", "알림 전용 토픽 %s", next[0] ? next : "자동 파생으로 되돌림");
    return true;
}

/* ---------- 틱 판정 (csi 태스크) ---------- */
void away_alert_reset(int64_t now)
{
    away_alert_state_reset(&s_state, now);
    if (now > 0) {
        s_state.last_motion = now;
    }
}

void away_alert_tick(int64_t now, int score, bool active)
{
    if (now <= 0) {
        return;
    }
    const int minute = minute_of_day_kst(now);
    const bool eligible = away_alert_eligible_pure((int)s_cfg.mode, minute, (int)s_cfg.start_min, (int)s_cfg.end_min) != 0;
    const bool was_empty = s_state.empty;
    const int fire = away_alert_step(&s_state, now, score, active, eligible, (int)s_cfg.cooldown_sec);
    if (!was_empty && s_state.empty) {
        sd_log("ALERT", "외출 감시 — 빈 방 확정 (%d분 무움직임, 모드=%s · 지금 %s)", AWAY_ALERT_EMPTY_MIN, mode_name(s_cfg.mode),
               eligible ? "감시 중" : "감시 시간 외");
    }
    if (fire) {
        away_msg_t m;
        m.kind = AWAY_MSG_ALERT;
        m.score = score;
        m.epoch = now;
        s_last_motion_epoch = now;
        if (s_q != NULL && xQueueSend(s_q, &m, 0) == pdTRUE) {
            sd_log("ALERT", "빈 방 움직임 감지 → 알림 발송 큐 (score=%d, 모드=%s, 쿨다운 %d초)", score, mode_name(s_cfg.mode),
                   (int)s_cfg.cooldown_sec);
        } else {
            sd_log("ALERT", "FAIL 빈 방 움직임 감지 — 알림 큐 없음/가득참 (score=%d)", score);
        }
    }
}

bool away_alert_send_test(void)
{
    if (s_q == NULL) {
        return false;
    }
    away_msg_t m;
    m.kind = AWAY_MSG_TEST;
    m.score = 0;
    m.epoch = timesync_valid() ? (int64_t)time(NULL) : 0;
    return xQueueSend(s_q, &m, 0) == pdTRUE;
}

void away_alert_get_status(away_alert_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->empty = s_state.empty;
    out->last_motion_epoch = s_last_motion_epoch;
    out->last_sent_epoch = s_last_sent_epoch;
    out->last_http = s_last_http;
    out->last_ok = s_last_ok;
    snprintf(out->last_error, sizeof(out->last_error), "%s", s_last_error);
    out->sent_count = s_sent_count;
    char src[8] = "";
    away_alert_get_topic_info(out->topic, sizeof(out->topic), src, sizeof(src));
    out->topic_custom = (strcmp(src, "nvs") == 0);
    if (timesync_valid()) {
        const int minute = minute_of_day_kst((int64_t)time(NULL));
        out->eligible = away_alert_eligible_pure((int)s_cfg.mode, minute, (int)s_cfg.start_min, (int)s_cfg.end_min) != 0;
    }
}

/* ---------- ntfy POST (전용 태스크에서만 호출) ---------- */
static bool ntfy_post_json(const char *body, int *http_code, char *err, size_t err_len)
{
    const int body_len = (int)strlen(body);
    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = "https://ntfy.sh/"; /* JSON publish: 본문의 topic 으로 발행 — 한글 제목·본문 UTF-8 그대로 */
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 8000;
    cfg.buffer_size = 1024;
    cfg.buffer_size_tx = 1024;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        snprintf(err, err_len, "http init");
        return false;
    }
    esp_http_client_set_method(cli, HTTP_METHOD_POST);
    esp_http_client_set_header(cli, "Content-Type", "application/json");
    esp_http_client_set_header(cli, "Cache-Control", "no-cache");
    if (esp_http_client_open(cli, body_len) != ESP_OK) {
        snprintf(err, err_len, "connect failed");
        esp_http_client_cleanup(cli);
        return false;
    }
    int written = 0;
    while (written < body_len) {
        const int w = esp_http_client_write(cli, body + written, body_len - written);
        if (w <= 0) {
            break;
        }
        written += w;
    }
    if (written != body_len) {
        snprintf(err, err_len, "write %d/%d", written, body_len);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return false;
    }
    (void)esp_http_client_fetch_headers(cli);
    const int status = esp_http_client_get_status_code(cli);
    if (http_code != NULL) {
        *http_code = status;
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    if (status != 200) {
        snprintf(err, err_len, "HTTP %d", status);
        return false;
    }
    return true;
}

static void away_alert_task(void *arg)
{
    (void)arg;
    away_msg_t msg;
    while (true) {
        if (xQueueReceive(s_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        char topic[72] = "";
        away_alert_get_topic(topic, sizeof(topic));
        const bool is_test = (msg.kind == AWAY_MSG_TEST);
        if (topic[0] == '\0') {
            s_last_ok = false;
            s_last_http = 0;
            snprintf(s_last_error, sizeof(s_last_error), "alert topic 없음");
            sd_log("ALERT", "FAIL 발송 실패 — 알림 전용 토픽 없음 (ntfy_topic 수신 전이거나 비어 있음, %s)", is_test ? "테스트" : "빈 방 움직임");
            continue;
        }
        char title[48];
        char message[160];
        if (is_test) {
            snprintf(title, sizeof(title), "고니봇 알림 테스트");
            snprintf(message, sizeof(message), "테스트 알림입니다. 고니봇 외출 침입 알림이 정상 동작합니다.");
        } else {
            char hm[8];
            hhmm_kst(msg.epoch, hm);
            snprintf(title, sizeof(title), "고니봇 방 움직임 감지");
            snprintf(message, sizeof(message), "%s 빈 방에서 움직임이 감지됐습니다 (점수 %d)", hm, msg.score);
        }
        char body[420];
        snprintf(body, sizeof(body),
                 "{\"topic\":\"%s\",\"title\":\"%s\",\"message\":\"%s\",\"priority\":4,\"tags\":[\"rotating_light\"]}", topic,
                 title, message);
        int http_code = 0;
        char err[64] = "";
        const bool ok = ntfy_post_json(body, &http_code, err, sizeof(err));
        s_last_http = http_code;
        s_last_ok = ok;
        if (ok) {
            snprintf(s_last_error, sizeof(s_last_error), "%s", "");
            s_sent_count++;
            if (!is_test) {
                s_last_sent_epoch = msg.epoch;
            }
            sd_log("ALERT", "발송 성공 HTTP %d → topic=%s (%s: %.80s)", http_code, topic, is_test ? "테스트" : "빈 방 움직임",
                   message);
        } else {
            snprintf(s_last_error, sizeof(s_last_error), "%s", err);
            sd_log("ALERT", "FAIL 발송 실패 — %s (HTTP %d, topic=%s, %s)", err, http_code, topic,
                   is_test ? "테스트" : "빈 방 움직임");
        }
    }
}

void away_alert_init(void)
{
    if (s_started) {
        return;
    }
    s_started = true;
    config_load();
    away_alert_state_reset(&s_state, timesync_valid() ? (int64_t)time(NULL) : 0);
    if (s_q == NULL) {
        s_q = xQueueCreate(AWAY_ALERT_QUEUE_LEN, sizeof(away_msg_t));
    }
    if (s_q == NULL) {
        ESP_LOGE(TAG, "알림 큐 생성 실패");
        return;
    }
    /* PSRAM 스택 우선(HTTPS·SD 로그만, NVS 쓰기 없음 — 설정 저장은 httpd 핸들러) · 실패 시 내부 SRAM 폴백 */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(away_alert_task, "away", AWAY_ALERT_TASK_STACK, NULL, 3, &s_task,
                                                    tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(away_alert_task, "away", AWAY_ALERT_TASK_STACK, NULL, 3, &s_task);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "알림 태스크 생성 실패");
    } else {
        ESP_LOGI(TAG, "외출 침입 알림 준비 (mode=%s %02d:%02d~%02d:%02d cooldown=%ds, 스택 %d PSRAM 우선)", mode_name(s_cfg.mode),
                 s_cfg.start_min / 60, s_cfg.start_min % 60, s_cfg.end_min / 60, s_cfg.end_min % 60, (int)s_cfg.cooldown_sec,
                 AWAY_ALERT_TASK_STACK);
    }
}
