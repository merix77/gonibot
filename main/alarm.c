/* 고니봇 v0.6.5 — 보드 자체 알람·타이머 (아리가 직접 저장하고 정각에 울린다)
 *
 *  - 슬롯: 최대 ALARM_MAX_SLOTS(8)개. NVS namespace "gonibot" 키 "alarms"에 blob 하나로 저장한다
 *    (재부팅·전원 꺼짐 후에도 유지, 392바이트). 키 이름은 15자 제한 안이다.
 *  - 절대시각 알람: "2026-12-19 09:50"(KST) → UTC epoch time_t로 저장.
 *  - 상대 타이머: "10분" → now + 600초를 목표 epoch로 저장하고 timer_sec에 원래 초를 남긴다.
 *  - 울림: voice.c(음성 태스크)가 alarm_take_due()로 꺼내 소리·화면을 울리고, 버튼·터치·화면은
 *    alarm_ring_stop()으로 중단만 요청한다. 울린 일회성 알람은 alarm_ring_finish()에서 비활성화·저장한다.
 *  - AI 두뇌(gpt-5.4-mini·Gemini)가 돌려준 태그([ALARM_SET] [ALARM_TIMER] [ALARM_LIST] [ALARM_CANCEL]) 해석·실행은
 *    alarm_handle_tag()가 맡는다.
 *
 *  메모리: 상태는 static(약 392바이트 BSS). 이 모듈에는 LVGL·큰 버퍼가 없다. */
#include "alarm.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include "app_config.h"

static const char *TAG = "alarm";

#define ALARM_MAGIC          0x414C524Du /* "ALRM" */
#define ALARM_STORE_VER      1
#define KST_OFFSET_SEC       (9 * 3600)
#define MIN_VALID_EPOCH      1704067200LL /* 2024-01-01 00:00:00 UTC */
#define ALARM_MAX_FUTURE_SEC (30LL * 24 * 3600) /* 한 달 뒤까지 */
#define ALARM_MAX_TIMER_SEC  (24 * 3600)        /* 타이머 최대 24시간 */

typedef struct {
    int64_t target;
    int64_t created;
    int32_t timer_sec;
    uint8_t used;
    uint8_t kind;
    uint16_t pad;
    char label[ALARM_LABEL_MAX];
} alarm_pslot_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    alarm_pslot_t slot[ALARM_MAX_SLOTS];
} alarm_pstore_t;

static alarm_pstore_t s_store;
static SemaphoreHandle_t s_mtx = NULL;
static volatile bool s_ringing = false;
static volatile bool s_ring_stop = false;
static int s_ring_slot = -1;

static bool alarm_lock(void)
{
    if (s_mtx == NULL) {
        return true;
    }
    return xSemaphoreTake(s_mtx, pdMS_TO_TICKS(500)) == pdTRUE;
}

static void alarm_unlock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreGive(s_mtx);
    }
}

static void store_save_locked(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "NVS 열기 실패 — 알람 저장 못 함");
        return;
    }
    if (nvs_set_blob(h, NVS_KEY_ALARMS, &s_store, sizeof(s_store)) == ESP_OK) {
        nvs_commit(h);
    } else {
        ESP_LOGW(TAG, "알람 NVS 저장 실패");
    }
    nvs_close(h);
}

void alarm_init(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    memset(&s_store, 0, sizeof(s_store));
    s_store.magic = ALARM_MAGIC;
    s_store.ver = ALARM_STORE_VER;
    s_ringing = false;
    s_ring_stop = false;
    s_ring_slot = -1;

    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_store);
        if (nvs_get_blob(h, NVS_KEY_ALARMS, &s_store, &len) != ESP_OK || len != sizeof(s_store) ||
            s_store.magic != ALARM_MAGIC || s_store.ver != ALARM_STORE_VER) {
            memset(&s_store, 0, sizeof(s_store));
            s_store.magic = ALARM_MAGIC;
            s_store.ver = ALARM_STORE_VER;
        }
        nvs_close(h);
    }
    int n = 0;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        alarm_pslot_t *s = &s_store.slot[i];
        if (s->used) {
            if (s->kind != ALARM_KIND_ABS && s->kind != ALARM_KIND_TIMER) {
                s->used = 0;
                continue;
            }
            s->label[ALARM_LABEL_MAX - 1] = '\0';
            n++;
        }
    }
    ESP_LOGI(TAG, "알람 저장소 준비: %d개 (최대 %d개)", n, ALARM_MAX_SLOTS);
}

/* ---------- 조회 ---------- */

int alarm_count(void)
{
    if (!alarm_lock()) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        if (s_store.slot[i].used) {
            n++;
        }
    }
    alarm_unlock();
    return n;
}

bool alarm_get(int slot, alarm_slot_t *out)
{
    if (out == NULL || slot < 0 || slot >= ALARM_MAX_SLOTS) {
        return false;
    }
    if (!alarm_lock()) {
        return false;
    }
    const alarm_pslot_t *s = &s_store.slot[slot];
    const bool ok = s->used != 0;
    if (ok) {
        out->used = true;
        out->kind = (int)s->kind;
        out->target = (time_t)s->target;
        out->created = (time_t)s->created;
        out->timer_sec = (int)s->timer_sec;
        memcpy(out->label, s->label, ALARM_LABEL_MAX);
        out->label[ALARM_LABEL_MAX - 1] = '\0';
    }
    alarm_unlock();
    return ok;
}

int alarm_collect(int *slots, int max)
{
    if (slots == NULL || max <= 0) {
        return 0;
    }
    if (!alarm_lock()) {
        return 0;
    }
    int order[ALARM_MAX_SLOTS];
    int n = 0;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        if (!s_store.slot[i].used) {
            continue;
        }
        /* target 빠른 순 삽입 정렬 */
        int k = n;
        while (k > 0 && s_store.slot[order[k - 1]].target > s_store.slot[i].target) {
            k--;
        }
        for (int j = n; j > k; j--) {
            order[j] = order[j - 1];
        }
        order[k] = i;
        n++;
    }
    int out = 0;
    for (int i = 0; i < n && out < max; i++) {
        slots[out++] = order[i];
    }
    alarm_unlock();
    return out;
}

/* ---------- 등록 ---------- */

static int add_common(int kind, int64_t target, int timer_sec, const char *label)
{
    if (!alarm_lock()) {
        return -1;
    }
    /* 같은 알람이 이미 있으면 새로 만들지 않고 그 슬롯을 돌려준다 */
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        alarm_pslot_t *s = &s_store.slot[i];
        if (s->used && (int)s->kind == kind && s->target == target && (int)s->timer_sec == timer_sec) {
            alarm_unlock();
            return i;
        }
    }
    int slot = -1;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        if (!s_store.slot[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        alarm_unlock();
        return -1;
    }
    alarm_pslot_t *s = &s_store.slot[slot];
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->kind = (uint8_t)kind;
    s->target = target;
    s->created = (int64_t)time(NULL);
    s->timer_sec = (int32_t)timer_sec;
    snprintf(s->label, sizeof(s->label), "%s", (label != NULL) ? label : "");
    store_save_locked();
    alarm_unlock();
    ESP_LOGI(TAG, "알람 등록 slot=%d kind=%d target=%lld timer=%d label=\"%s\"", slot, kind,
             (long long)target, timer_sec, s->label);
    return slot;
}

int alarm_add_abs(time_t target, const char *label)
{
    return add_common(ALARM_KIND_ABS, (int64_t)target, 0, label);
}

int alarm_add_timer(int seconds, const char *label)
{
    if (seconds <= 0) {
        return -1;
    }
    const int64_t target = (int64_t)time(NULL) + seconds;
    return add_common(ALARM_KIND_TIMER, target, seconds, label);
}

/* ---------- 취소 ---------- */

int alarm_cancel_slot(int slot)
{
    if (slot < 0 || slot >= ALARM_MAX_SLOTS) {
        return 0;
    }
    if (!alarm_lock()) {
        return 0;
    }
    int n = 0;
    if (s_store.slot[slot].used) {
        s_store.slot[slot].used = 0;
        n = 1;
        store_save_locked();
    }
    alarm_unlock();
    if (n) {
        ESP_LOGI(TAG, "알람 취소 slot=%d", slot);
    }
    return n;
}

int alarm_cancel_all(void)
{
    if (!alarm_lock()) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        if (s_store.slot[i].used) {
            s_store.slot[i].used = 0;
            n++;
        }
    }
    if (n) {
        store_save_locked();
    }
    alarm_unlock();
    if (n) {
        ESP_LOGI(TAG, "알람 전체 취소: %d개", n);
    }
    return n;
}

int alarm_cancel_kind(int kind)
{
    if (!alarm_lock()) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        if (s_store.slot[i].used && (int)s_store.slot[i].kind == kind) {
            s_store.slot[i].used = 0;
            n++;
        }
    }
    if (n) {
        store_save_locked();
    }
    alarm_unlock();
    if (n) {
        ESP_LOGI(TAG, "알람 종류 취소 kind=%d: %d개", kind, n);
    }
    return n;
}

int alarm_cancel_hhmm(int hh, int mm)
{
    if (!alarm_lock()) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        alarm_pslot_t *s = &s_store.slot[i];
        if (!s->used) {
            continue;
        }
        struct tm t;
        const time_t k = (time_t)(s->target + KST_OFFSET_SEC);
        gmtime_r(&k, &t);
        if (t.tm_hour == hh && t.tm_min == mm) {
            s->used = 0;
            n++;
        }
    }
    if (n) {
        store_save_locked();
    }
    alarm_unlock();
    if (n) {
        ESP_LOGI(TAG, "알람 시각 취소 %02d:%02d: %d개", hh, mm, n);
    }
    return n;
}

int alarm_cancel_nearest(void)
{
    if (!alarm_lock()) {
        return 0;
    }
    int best = -1;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        if (!s_store.slot[i].used) {
            continue;
        }
        if (best < 0 || s_store.slot[i].target < s_store.slot[best].target) {
            best = i;
        }
    }
    int n = 0;
    if (best >= 0) {
        s_store.slot[best].used = 0;
        n = 1;
        store_save_locked();
    }
    alarm_unlock();
    if (n) {
        ESP_LOGI(TAG, "가장 가까운 알람 취소 slot=%d", best);
    }
    return n;
}

/* ---------- 울림 상태 ---------- */

int alarm_take_due(time_t now)
{
    if ((int64_t)now < MIN_VALID_EPOCH) {
        return -1; /* 시각을 아직 못 맞췄으면 울리지 않는다 */
    }
    if (!alarm_lock()) {
        return -1;
    }
    if (s_ringing) {
        alarm_unlock();
        return -1;
    }
    int best = -1;
    int expired = 0;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        alarm_pslot_t *s = &s_store.slot[i];
        if (!s->used || s->target > (int64_t)now) {
            continue;
        }
        if ((int64_t)now - s->target > ALARM_GRACE_SEC) {
            ESP_LOGW(TAG, "놓친 알람 버림: slot=%d target=%lld (지금 %lld, %lld초 지남)", i, (long long)s->target,
                     (long long)now, (long long)((int64_t)now - s->target));
            s->used = 0;
            expired++;
            continue;
        }
        if (best < 0 || s->target < s_store.slot[best].target) {
            best = i;
        }
    }
    if (expired) {
        store_save_locked();
    }
    if (best >= 0) {
        s_ringing = true;
        s_ring_stop = false;
        s_ring_slot = best;
        ESP_LOGI(TAG, "알람 도래: slot=%d target=%lld now=%lld", best, (long long)s_store.slot[best].target,
                 (long long)now);
    }
    alarm_unlock();
    return best;
}

bool alarm_has_due(time_t now)
{
    if ((int64_t)now < MIN_VALID_EPOCH) {
        return false;
    }
    if (!alarm_lock()) {
        return false;
    }
    bool found = false;
    for (int i = 0; i < ALARM_MAX_SLOTS; i++) {
        const alarm_pslot_t *s = &s_store.slot[i];
        if (s->used && s->target <= (int64_t)now && ((int64_t)now - s->target) <= ALARM_GRACE_SEC) {
            found = true;
            break;
        }
    }
    alarm_unlock();
    return found;
}

bool alarm_ring_active(void)
{
    return s_ringing;
}

void alarm_ring_stop(void)
{
    if (s_ringing) {
        s_ring_stop = true;
    }
}

bool alarm_ring_stop_requested(void)
{
    return s_ringing && s_ring_stop;
}

volatile bool *alarm_ring_stop_ptr(void)
{
    return &s_ring_stop;
}

void alarm_ring_finish(int slot)
{
    if (!alarm_lock()) {
        return;
    }
    if (slot >= 0 && slot < ALARM_MAX_SLOTS && s_store.slot[slot].used) {
        s_store.slot[slot].used = 0; /* 일회성 알람 완료 → 자동 비활성화 */
        store_save_locked();
    }
    s_ringing = false;
    s_ring_stop = false;
    s_ring_slot = -1;
    alarm_unlock();
}

/* ---------- KST 표시 도우미 ---------- */

/* civil date (y,m,d) → 1970-01-01 기준 일수 (timesync.c와 같은 Howard Hinnant 알고리즘) */
static int64_t days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void kst_tm(time_t t, struct tm *out)
{
    const time_t k = (time_t)((int64_t)t + KST_OFFSET_SEC);
    gmtime_r(&k, out);
}

void alarm_format_kst(time_t t, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return;
    }
    struct tm tm;
    kst_tm(t, &tm);
    snprintf(out, cap, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

void alarm_format_speech(time_t t, time_t now, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return;
    }
    struct tm tt, tn;
    kst_tm(t, &tt);
    kst_tm(now, &tn);
    const int64_t day_t = ((int64_t)t + KST_OFFSET_SEC) / 86400;
    const int64_t day_n = ((int64_t)now + KST_OFFSET_SEC) / 86400;
    const int diff = (int)(day_t - day_n);
    const int h = tt.tm_hour;
    const int m = tt.tm_min;
    const char *ampm;
    int h12;
    if (h < 12) {
        ampm = "오전";
        h12 = (h == 0) ? 12 : h;
    } else {
        ampm = "오후";
        h12 = (h == 12) ? 12 : h - 12;
    }
    char prefix[40] = "";
    if (diff == 1) {
        snprintf(prefix, sizeof(prefix), "내일 ");
    } else if (diff >= 2) {
        snprintf(prefix, sizeof(prefix), "%d월 %d일 ", tt.tm_mon + 1, tt.tm_mday);
    } else if (diff == -1) {
        snprintf(prefix, sizeof(prefix), "어제 ");
    }
    if (m == 0) {
        snprintf(out, cap, "%s%s %d시", prefix, ampm, h12);
    } else {
        snprintf(out, cap, "%s%s %d시 %d분", prefix, ampm, h12, m);
    }
}

void alarm_format_duration(int sec, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return;
    }
    if (sec < 0) {
        sec = 0;
    }
    if (sec < 60) {
        snprintf(out, cap, "%d초", sec);
    } else if (sec < 3600) {
        const int m = sec / 60;
        const int s = sec % 60;
        if (s == 0) {
            snprintf(out, cap, "%d분", m);
        } else {
            snprintf(out, cap, "%d분 %d초", m, s);
        }
    } else {
        const int h = sec / 3600;
        const int m = (sec % 3600) / 60;
        if (m == 0) {
            snprintf(out, cap, "%d시간", h);
        } else {
            snprintf(out, cap, "%d시간 %d분", h, m);
        }
    }
}

void alarm_describe(const alarm_slot_t *it, time_t now, char *out, size_t cap)
{
    if (it == NULL || out == NULL || cap == 0) {
        return;
    }
    if (it->kind == ALARM_KIND_TIMER) {
        char d[32];
        if (it->label[0] != '\0') {
            snprintf(d, sizeof(d), "%s", it->label);
        } else {
            alarm_format_duration(it->timer_sec, d, sizeof(d));
        }
        snprintf(out, cap, "%s 타이머", d);
    } else {
        char sp[64];
        alarm_format_speech(it->target, now, sp, sizeof(sp));
        snprintf(out, cap, "%s 알람", sp);
    }
}

/* ---------- AI 두뇌 태그 해석·실행 (v0.9.4: gpt-5.4-mini·Gemini 공통) ---------- */

static void rappend(char *buf, size_t cap, const char *fmt, ...)
{
    const size_t o = strlen(buf);
    if (o >= cap - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + o, cap - o, fmt, ap);
    va_end(ap);
}

static const char *skip_lead(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '"' || *p == '\'' || *p == '`') {
        p++;
    }
    return p;
}

static bool tag_name_rest(const char *tag, char *name, size_t ncap, const char **rest)
{
    const char *p = skip_lead((tag != NULL) ? tag : "");
    if (*p == '[') {
        p++;
    }
    size_t i = 0;
    while (*p != '\0' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && i + 1 < ncap) {
        char c = *p++;
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        } else if (c == '-' || c == ' ') {
            c = '_';
        }
        name[i++] = c;
    }
    name[i] = '\0';
    if (*p == ']') {
        p++;
    }
    *rest = p;
    return i > 0;
}

/* 문자열에서 "H:MM" 꼴 시각을 찾는다 */
static bool find_hhmm(const char *s, int *hh, int *mi)
{
    for (const char *p = s; *p != '\0'; p++) {
        if (*p != ':') {
            continue;
        }
        const char *q = p;
        while (q > s && isdigit((unsigned char)q[-1])) {
            q--;
        }
        if (q == p) {
            continue;
        }
        const char *r = p + 1;
        if (!isdigit((unsigned char)*r)) {
            continue;
        }
        const int h = atoi(q);
        const int m = atoi(r);
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
            *hh = h;
            *mi = m;
            return true;
        }
    }
    return false;
}

/* "9시 50분" · "오후 2시 30분" · "7시 반" 꼴을 찾는다 (모델이 시각 형식을 벗어났을 때 대비) */
static bool find_si_bun(const char *s, int *hh, int *mi)
{
    const char *si = strstr(s, "시");
    if (si == NULL) {
        return false;
    }
    const char *q = si;
    while (q > s && (q[-1] == ' ' || q[-1] == '\t')) {
        q--;
    }
    const char *e = q;
    while (q > s && isdigit((unsigned char)q[-1])) {
        q--;
    }
    if (q == e) {
        return false;
    }
    const int h = atoi(q);
    if (h < 0 || h > 23) {
        return false;
    }
    int m = 0;
    const char *bun = strstr(si, "분");
    if (bun != NULL) {
        const char *bq = bun;
        while (bq > si && (bq[-1] == ' ' || bq[-1] == '\t')) {
            bq--;
        }
        const char *be = bq;
        while (bq > si && isdigit((unsigned char)bq[-1])) {
            bq--;
        }
        if (bq != be) {
            m = atoi(bq);
        }
    } else if (strstr(si, "반") != NULL && strstr(si, "반") - si < 12) {
        m = 30;
    }
    if (m < 0 || m > 59) {
        return false;
    }
    *hh = h;
    *mi = m;
    return true;
}

static void apply_ampm(const char *s, int *hh, bool *given)
{
    *given = false;
    if (strstr(s, "오전") != NULL) {
        *given = true;
        if (*hh == 12) {
            *hh = 0;
        }
    } else if (strstr(s, "오후") != NULL) {
        *given = true;
        if (*hh < 12) {
            *hh += 12;
        }
    }
}

static bool valid_ymd(int y, int mo, int d)
{
    if (y < 2024 || y > 2100 || mo < 1 || mo > 12 || d < 1 || d > 31) {
        return false;
    }
    static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int lim = dim[mo - 1];
    if (mo == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) {
        lim = 29;
    }
    return d <= lim;
}

/* [ALARM_SET] 인자 → 목표 epoch. 실패하면 reply에 안내 문장을 남기고 -1 */
static int64_t parse_alarm_set(const char *arg, time_t now, char *reply, size_t reply_len)
{
    char a[96];
    snprintf(a, sizeof(a), "%s", arg);
    for (char *p = a; *p != '\0'; p++) {
        if (*p == 'T' || *p == 't') {
            *p = ' ';
        }
    }
    int y = 0, mo = 0, d = 0, hh = -1, mi = -1;
    bool have_date = false;
    if (sscanf(a, "%d-%d-%d %d:%d", &y, &mo, &d, &hh, &mi) == 5 ||
        sscanf(a, "%d/%d/%d %d:%d", &y, &mo, &d, &hh, &mi) == 5 ||
        sscanf(a, "%d.%d.%d %d:%d", &y, &mo, &d, &hh, &mi) == 5) {
        have_date = valid_ymd(y, mo, d);
        if (!have_date) {
            y = mo = d = 0;
            hh = mi = -1;
        }
    }
    if (have_date) {
        if (hh < 0 || hh > 23 || mi < 0 || mi > 59) {
            snprintf(reply, reply_len, "알람 시각을 알아듣지 못했어요. 다시 말해 주세요.");
            return -1;
        }
        const int64_t days = days_from_civil(y, mo, d);
        const int64_t target = days * 86400 + (int64_t)hh * 3600 + (int64_t)mi * 60 - KST_OFFSET_SEC;
        if (target <= (int64_t)now) {
            snprintf(reply, reply_len, "그 시각은 이미 지났어요. 다시 말해 주세요.");
            return -1;
        }
        if (target - (int64_t)now > ALARM_MAX_FUTURE_SEC) {
            snprintf(reply, reply_len, "너무 먼 날짜예요. 한 달 안의 알람만 맞출 수 있어요.");
            return -1;
        }
        return target;
    }

    /* 날짜 없이 시각만 — 지금 시각 기준으로 가장 가까운 다가오는 시각 */
    if (!find_hhmm(a, &hh, &mi) && !find_si_bun(a, &hh, &mi)) {
        snprintf(reply, reply_len, "알람 시각을 알아듣지 못했어요. 다시 말해 주세요.");
        return -1;
    }
    bool ampm_given = false;
    apply_ampm(a, &hh, &ampm_given);
    if (hh < 0 || hh > 23 || mi < 0 || mi > 59) {
        snprintf(reply, reply_len, "알람 시각을 알아듣지 못했어요. 다시 말해 주세요.");
        return -1;
    }
    int day_off = 0;
    bool explicit_day = false;
    if (strstr(a, "모레") != NULL) {
        day_off = 2;
        explicit_day = true;
    } else if (strstr(a, "내일") != NULL) {
        day_off = 1;
        explicit_day = true;
    } else if (strstr(a, "오늘") != NULL) {
        day_off = 0;
        explicit_day = true;
    }
    struct tm tn;
    kst_tm(now, &tn);
    int64_t days = days_from_civil(tn.tm_year + 1900, tn.tm_mon + 1, tn.tm_mday) + day_off;
    int64_t target = days * 86400 + (int64_t)hh * 3600 + (int64_t)mi * 60 - KST_OFFSET_SEC;
    if (target <= (int64_t)now + 30) {
        if (ampm_given || explicit_day) {
            target += 24 * 3600;
        } else {
            /* 오전/오후가 없으면 12시간 안에 오는 가장 빠른 같은 시각 (9:50이 지났으면 오후 9:50) */
            target += 12 * 3600;
            if (target <= (int64_t)now + 30) {
                target += 12 * 3600;
            }
        }
    }
    if (target - (int64_t)now > ALARM_MAX_FUTURE_SEC) {
        snprintf(reply, reply_len, "너무 먼 날짜예요. 한 달 안의 알람만 맞출 수 있어요.");
        return -1;
    }
    return target;
}

/* [ALARM_TIMER] 인자 → 초. "600", "600초", "10분", "1시간 30분" 모두 받는다 */
static int parse_timer_sec(const char *arg)
{
    const char *p = skip_lead(arg);
    int total = 0;
    bool any = false;
    for (int guard = 0; guard < 6 && *p != '\0'; guard++) {
        while (*p == ' ' || *p == ',' || *p == '+' || *p == '\t') {
            p++;
        }
        if (!isdigit((unsigned char)*p)) {
            break;
        }
        const int v = atoi(p);
        while (isdigit((unsigned char)*p)) {
            p++;
        }
        while (*p == ' ') {
            p++;
        }
        int mul = 0;
        if (strncmp(p, "시간", 6) == 0) {
            mul = 3600;
            p += 6;
        } else if (strncmp(p, "분", 3) == 0) {
            mul = 60;
            p += 3;
        } else if (strncmp(p, "초", 3) == 0) {
            mul = 1;
            p += 3;
        } else if (strncmp(p, "second", 6) == 0) {
            mul = 1;
        } else if (strncmp(p, "min", 3) == 0) {
            mul = 60;
        } else if (strncmp(p, "hour", 4) == 0) {
            mul = 3600;
        }
        if (mul == 0) {
            /* 단위 없는 숫자는 초로 본다 */
            mul = 1;
        }
        total += v * mul;
        any = true;
    }
    if (!any) {
        return -1;
    }
    return total;
}

static bool handle_set(const char *arg, time_t now, char *reply, size_t reply_len)
{
    const int64_t target = parse_alarm_set(arg, now, reply, reply_len);
    if (target < 0) {
        return true; /* reply에 안내 문장이 이미 들어 있다 */
    }
    const int slot = alarm_add_abs((time_t)target, "알람");
    if (slot < 0) {
        snprintf(reply, reply_len, "알람은 최대 %d개까지 저장할 수 있어요. 먼저 하나를 취소해 주세요.", ALARM_MAX_SLOTS);
        return true;
    }
    char sp[64];
    alarm_format_speech((time_t)target, now, sp, sizeof(sp));
    snprintf(reply, reply_len, "네, %s에 알람 맞출게요.", sp);
    return true;
}

static bool handle_timer(const char *arg, time_t now, char *reply, size_t reply_len)
{
    (void)now;
    const int sec = parse_timer_sec(arg);
    if (sec <= 0) {
        snprintf(reply, reply_len, "타이머 시간을 알아듣지 못했어요. 다시 말해 주세요.");
        return true;
    }
    if (sec > ALARM_MAX_TIMER_SEC) {
        snprintf(reply, reply_len, "타이머는 최대 24시간까지 맞출 수 있어요.");
        return true;
    }
    char dur[32];
    alarm_format_duration(sec, dur, sizeof(dur));
    const int slot = alarm_add_timer(sec, dur);
    if (slot < 0) {
        snprintf(reply, reply_len, "알람은 최대 %d개까지 저장할 수 있어요. 먼저 하나를 취소해 주세요.", ALARM_MAX_SLOTS);
        return true;
    }
    snprintf(reply, reply_len, "네, %s 타이머 맞출게요.", dur);
    return true;
}

static bool handle_list(time_t now, char *reply, size_t reply_len)
{
    int slots[ALARM_MAX_SLOTS];
    const int n = alarm_collect(slots, ALARM_MAX_SLOTS);
    if (n == 0) {
        snprintf(reply, reply_len, "지금 맞춰 둔 알람이나 타이머가 없어요.");
        return true;
    }
    static const char *const cnt_kr[] = {"", "하나", "두", "세", "네", "다섯", "여섯", "일곱", "여덟"};
    const char *cnt = (n >= 1 && n <= ALARM_MAX_SLOTS) ? cnt_kr[n] : "여러";
    char first[64] = "", second[64] = "";
    int got = 0;
    for (int i = 0; i < n; i++) {
        alarm_slot_t it;
        if (!alarm_get(slots[i], &it)) {
            continue;
        }
        char desc[64];
        alarm_describe(&it, now, desc, sizeof(desc));
        if (got == 0) {
            snprintf(first, sizeof(first), "%s", desc);
        } else if (got == 1) {
            snprintf(second, sizeof(second), "%s", desc);
        }
        got++;
    }
    if (n == 1) {
        snprintf(reply, reply_len, "알람 %s가 있어요. %s.", cnt, first);
    } else if (n <= 3) {
        reply[0] = '\0';
        rappend(reply, reply_len, "알람 %s 개가 있어요. ", cnt);
        for (int i = 0; i < n; i++) {
            alarm_slot_t it;
            if (!alarm_get(slots[i], &it)) {
                continue;
            }
            char desc[64];
            alarm_describe(&it, now, desc, sizeof(desc));
            rappend(reply, reply_len, "%s%s", (i > 0) ? ", " : "", desc);
        }
        rappend(reply, reply_len, ".");
    } else {
        snprintf(reply, reply_len, "알람 %s 개가 있어요. 가장 빠른 건 %s, 그다음은 %s.", cnt, first, second);
    }
    return true;
}

static bool handle_cancel(const char *arg, time_t now, char *reply, size_t reply_len)
{
    char a[96];
    snprintf(a, sizeof(a), "%s", arg);
    for (char *p = a; *p != '\0'; p++) {
        if (p[0] >= 'a' && p[0] <= 'z') {
            p[0] = (char)(p[0] - 'a' + 'A');
        }
    }
    int canceled = 0;
    int total_before = alarm_count();
    if (total_before == 0) {
        snprintf(reply, reply_len, "지금 맞춰 둔 알람이나 타이머가 없어요.");
        return true;
    }
    char what[160] = "";
    bool what_full = false; /* what이 이미 "… 알람"·"… 타이머"까지 포함하는지 */
    bool saw_timer = false;
    /* 토큰(쉼표·공백 구분) */
    char *save = NULL;
    for (char *tok = strtok_r(a, ", \t\r\n[]", &save); tok != NULL; tok = strtok_r(NULL, ", \t\r\n[]", &save)) {
        if (tok[0] == '\0') {
            continue;
        }
        if (strcmp(tok, "ALL") == 0 || strcmp(tok, "전부") == 0 || strcmp(tok, "*") == 0) {
            canceled += alarm_cancel_all();
        } else if (strcmp(tok, "TIMER") == 0 || strcmp(tok, "TIMERS") == 0 || strcmp(tok, "타이머") == 0) {
            const int c = alarm_cancel_kind(ALARM_KIND_TIMER);
            canceled += c;
            if (c > 0) {
                saw_timer = true;
            }
        } else if (strcmp(tok, "ALARM") == 0 || strcmp(tok, "ALARMS") == 0 || strcmp(tok, "알람") == 0) {
            canceled += alarm_cancel_kind(ALARM_KIND_ABS);
        } else if (strcmp(tok, "NEAREST") == 0 || strcmp(tok, "NEXT") == 0) {
            /* 가장 먼저 도래할 알람 설명을 미리 적어 둔다 */
            if (what[0] == '\0' && what_full == false) {
                int slots[ALARM_MAX_SLOTS];
                int n = alarm_collect(slots, ALARM_MAX_SLOTS);
                if (n > 0) {
                    alarm_slot_t it;
                    if (alarm_get(slots[0], &it)) {
                        alarm_describe(&it, now, what, sizeof(what));
                        what_full = true;
                    }
                }
            }
            canceled += alarm_cancel_nearest();
        } else if (strchr(tok, ':') != NULL) {
            const int hh = atoi(tok);
            const char *c = strchr(tok, ':');
            const int mm = (c != NULL) ? atoi(c + 1) : 0;
            if (hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59) {
                if (alarm_cancel_hhmm(hh, mm) > 0) {
                    char sp[48];
                    int th = hh, tm2 = mm;
                    /* 표시용 오전/오후 문구 */
                    char *dst = sp;
                    int h12;
                    if (th < 12) {
                        dst += snprintf(dst, sizeof(sp), "오전 ");
                        h12 = (th == 0) ? 12 : th;
                    } else {
                        dst += snprintf(dst, sizeof(sp), "오후 ");
                        h12 = (th == 12) ? 12 : th - 12;
                    }
                    if (tm2 == 0) {
                        snprintf(dst, sizeof(sp) - (size_t)(dst - sp), "%d시", h12);
                    } else {
                        snprintf(dst, sizeof(sp) - (size_t)(dst - sp), "%d시 %d분", h12, tm2);
                    }
                    if (what[0] != '\0') {
                        rappend(what, sizeof(what), ", ");
                        what_full = false;
                    }
                    rappend(what, sizeof(what), "%s", sp);
                    canceled++;
                }
            }
        } else {
            /* 숫자만 있는 토큰: HHMM? 흔치 않으므로 무시 */
        }
    }
    if (canceled <= 0) {
        snprintf(reply, reply_len, "그 알람은 찾지 못했어요.");
        return true;
    }
    if (what[0] != '\0' && what_full) {
        snprintf(reply, reply_len, "네, %s 취소할게요.", what);
    } else if (what[0] != '\0') {
        snprintf(reply, reply_len, "네, %s 알람 취소할게요.", what);
    } else if (saw_timer && canceled == 1) {
        snprintf(reply, reply_len, "네, 타이머 취소할게요.");
    } else if (saw_timer) {
        snprintf(reply, reply_len, "네, 타이머 %d개 꺼줄게요.", canceled);
    } else if (canceled == 1) {
        snprintf(reply, reply_len, "네, 알람 취소할게요.");
    } else {
        snprintf(reply, reply_len, "네, 알람 %d개 모두 꺼줄게요.", canceled);
    }
    return true;
}

bool alarm_handle_tag(const char *tag, time_t now, char *reply, size_t reply_len)
{
    if (reply != NULL && reply_len > 0) {
        reply[0] = '\0';
    }
    if (tag == NULL || reply == NULL || reply_len == 0) {
        return false;
    }
    char name[24];
    const char *rest = "";
    if (!tag_name_rest(tag, name, sizeof(name), &rest)) {
        return false;
    }
    if (strcmp(name, "ALARM_SET") == 0) {
        return handle_set(rest, now, reply, reply_len);
    }
    if (strcmp(name, "ALARM_TIMER") == 0) {
        return handle_timer(rest, now, reply, reply_len);
    }
    if (strcmp(name, "ALARM_LIST") == 0) {
        return handle_list(now, reply, reply_len);
    }
    if (strcmp(name, "ALARM_CANCEL") == 0 || strcmp(name, "ALARM_DELETE") == 0) {
        return handle_cancel(rest, now, reply, reply_len);
    }
    return false;
}
