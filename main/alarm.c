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
/* v0.9.14: 마지막 add_common 실패 사유 — NVS 실패를 슬롯 꽉 참·성공으로 말하지 않는다 */
static alarm_fail_t s_last_fail = ALARM_FAIL_NONE;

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

static bool store_save_locked(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "NVS 열기 실패 — 알람 저장 못 함");
        return false;
    }
    bool ok = false;
    if (nvs_set_blob(h, NVS_KEY_ALARMS, &s_store, sizeof(s_store)) == ESP_OK) {
        if (nvs_commit(h) == ESP_OK) {
            ok = true;
        } else {
            ESP_LOGW(TAG, "알람 NVS 커밋 실패");
        }
    } else {
        ESP_LOGW(TAG, "알람 NVS 저장 실패");
    }
    nvs_close(h);
    return ok;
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

alarm_fail_t alarm_last_fail(void)
{
    return s_last_fail;
}

bool alarm_confirm_slot(int slot, int kind, time_t target, int timer_sec)
{
    alarm_slot_t it;
    if (!alarm_get(slot, &it)) {
        return false;
    }
    if (it.kind != kind) {
        return false;
    }
    if (kind == ALARM_KIND_ABS) {
        return it.target == target;
    }
    if (kind == ALARM_KIND_TIMER) {
        return it.timer_sec == timer_sec;
    }
    return false;
}

static int add_common(int kind, int64_t target, int timer_sec, const char *label)
{
    s_last_fail = ALARM_FAIL_NONE;
    if (!alarm_lock()) {
        s_last_fail = ALARM_FAIL_LOCK;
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
        s_last_fail = ALARM_FAIL_FULL;
        return -1;
    }
    alarm_pslot_t prev = s_store.slot[slot]; /* 비어 있던 슬롯 — NVS 실패 때 되돌리기용 */
    alarm_pslot_t *s = &s_store.slot[slot];
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->kind = (uint8_t)kind;
    s->target = target;
    s->created = (int64_t)time(NULL);
    s->timer_sec = (int32_t)timer_sec;
    snprintf(s->label, sizeof(s->label), "%s", (label != NULL) ? label : "");
    /* v0.9.14: NVS 커밋까지 성공해야 등록 성공 — 실패하면 슬롯을 되돌리고 -1 */
    const bool saved = store_save_locked();
    const bool in_slot = (s_store.slot[slot].used != 0 && s_store.slot[slot].target == target &&
                          (int)s_store.slot[slot].timer_sec == timer_sec);
    if (!saved || !in_slot) {
        s_store.slot[slot] = prev;
        s_last_fail = ALARM_FAIL_NVS;
        alarm_unlock();
        ESP_LOGE(TAG, "알람 저장 실패(NVS) — 슬롯 %d 되돌림", slot);
        return -1;
    }
    char lab[ALARM_LABEL_MAX];
    memcpy(lab, s->label, sizeof(lab));
    lab[ALARM_LABEL_MAX - 1] = '\0';
    alarm_unlock();
    ESP_LOGI(TAG, "알람 등록 slot=%d kind=%d target=%lld timer=%d label=\"%s\"", slot, kind,
             (long long)target, timer_sec, lab);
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

/* ==== ALARM_VOICE_PURE_BEGIN ==== */
/* v0.9.14: 음성 알람 설정 의도 판정·한국어 시각/기간 해석 (순수 함수 — 호스트 단위 시험)
 *  · 호출어("아리야") 뒤 명령과 버튼 [녹음] 일반 녹음(STT 결과) 모두에 쓴다.
 *  · 보수적: 알람·타이머·깨워 같은 명시적 낱말이 있고, 시각이 있거나 설정 동사가 있을 때만 설정 명령으로 본다.
 *    취소·목록·질문·과거 회상·부정·단순 메모("내일 삼겹살 발주")는 ALARM_VOICE_NONE. */
#ifndef KST_OFFSET_SEC
#define KST_OFFSET_SEC (9 * 3600)
#endif
#ifndef ALARM_MAX_FUTURE_SEC
#define ALARM_MAX_FUTURE_SEC (30LL * 24 * 3600)
#endif
#ifndef ALARM_MAX_TIMER_SEC
#define ALARM_MAX_TIMER_SEC (24 * 3600)
#endif

static int64_t av_days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static void av_kst_tm(time_t t, struct tm *out)
{
    const time_t k = (time_t)((int64_t)t + KST_OFFSET_SEC);
    gmtime_r(&k, out);
}

static bool av_has_any(const char *s, const char *const *list, int n)
{
    for (int i = 0; i < n; i++) {
        if (strstr(s, list[i]) != NULL) {
            return true;
        }
    }
    return false;
}

/* "HH:MM" 또는 "N시 [M분|반|정각]" 꼴 시각을 찾는다. "시간"의 '시'는 시각이 아니므로 건너뛴다. */
static bool av_find_clock(const char *s, int *hh, int *mi)
{
    for (const char *p = s; *p != '\0'; p++) {
        if (*p != ':') {
            continue;
        }
        const char *q = p;
        while (q > s && isdigit((unsigned char)q[-1])) {
            q--;
        }
        if (q == p || p - q > 2) {
            continue;
        }
        if (!isdigit((unsigned char)p[1])) {
            continue;
        }
        const int h = atoi(q);
        const int m = atoi(p + 1);
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
            *hh = h;
            *mi = m;
            return true;
        }
    }
    /* "시" UTF-8 = EC 8B 9C */
    for (const char *p = s; *p != '\0'; p++) {
        if (strncmp(p, "시", 3) != 0) {
            continue;
        }
        if (strncmp(p, "시간", 6) == 0) {
            continue; /* 기간 단위 "시간" */
        }
        const char *q = p;
        while (q > s && (q[-1] == ' ' || q[-1] == '\t')) {
            q--;
        }
        const char *e = q;
        while (q > s && isdigit((unsigned char)q[-1])) {
            q--;
        }
        if (q == e || (e - q) > 2) {
            continue;
        }
        const int h = atoi(q);
        if (h < 0 || h > 23) {
            continue;
        }
        int m = 0;
        const char *r = p + 3;
        while (*r == ' ' || *r == '\t') {
            r++;
        }
        if (strncmp(r, "반", 3) == 0) {
            m = 30;
        } else if (strncmp(r, "정각", 6) == 0) {
            m = 0;
        } else if (isdigit((unsigned char)*r)) {
            const char *r2 = r;
            while (isdigit((unsigned char)*r2)) {
                r2++;
            }
            if ((r2 - r) <= 2) {
                const int mm = atoi(r);
                if (mm >= 0 && mm <= 59) {
                    m = mm;
                }
            }
        }
        *hh = h;
        *mi = m;
        return true;
    }
    return false;
}

/* 바로 앞(공백 무시)이 "시"인 숫자인지 — "7시 50분"의 50분을 기간으로 잘못 세지 않게 */
static bool av_preceded_by_si(const char *s, const char *ds)
{
    const char *b = ds;
    while (b > s && (b[-1] == ' ' || b[-1] == '\t')) {
        b--;
    }
    return (b - s >= 3) && strncmp(b - 3, "시", 3) == 0 && !((b - s >= 6) && strncmp(b - 6, "시간", 6) == 0);
}

/* "10분" "30초" "1시간 30분" "2시간 반" 같은 기간을 초로 합산. 시각("7시 50분")의 분은 건너뛴다. */
static int av_parse_duration_sec(const char *s, int *units_out)
{
    int total = 0;
    int units = 0;
    const char *p = s;
    while (*p != '\0') {
        if (!isdigit((unsigned char)*p)) {
            p++;
            continue;
        }
        const char *ds = p;
        while (isdigit((unsigned char)*p)) {
            p++;
        }
        const int v = atoi(ds);
        const char *q = p;
        while (*q == ' ' || *q == '\t') {
            q++;
        }
        if (strncmp(q, "시간", 6) == 0) {
            total += v * 3600;
            units++;
            p = q + 6;
            const char *r = p;
            while (*r == ' ' || *r == '\t') {
                r++;
            }
            if (strncmp(r, "반", 3) == 0) {
                total += 1800;
                p = r + 3;
            }
            continue;
        }
        if (strncmp(q, "분", 3) == 0) {
            if (av_preceded_by_si(s, ds)) {
                p = q + 3; /* 시각의 분 — 기간이 아니다 */
                continue;
            }
            total += v * 60;
            units++;
            p = q + 3;
            const char *r = p;
            while (*r == ' ' || *r == '\t') {
                r++;
            }
            if (strncmp(r, "반", 3) == 0) {
                total += 30;
                p = r + 3;
            }
            continue;
        }
        if (strncmp(q, "초", 3) == 0) {
            total += v;
            units++;
            p = q + 3;
            continue;
        }
        /* 단위 없는 숫자는 기간이 아니다 (예: "7번") */
    }
    if (units_out != NULL) {
        *units_out = units;
    }
    return total;
}

alarm_voice_parse_t alarm_voice_parse_set(const char *text, time_t now, bool clock_valid,
                                          alarm_voice_intent_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->result = ALARM_VOICE_NONE;
    }
    if (text == NULL || text[0] == '\0' || out == NULL) {
        return ALARM_VOICE_NONE;
    }

    /* 1) 설정 명령이 아닌 문맥(취소·목록·질문·과거·부정)은 보수적으로 제외 */
    static const char *const excl[] = {
        "취소", "꺼줘", "꺼 줘", "꺼라", "꺼", "끄고", "끄", "지워", "지우", "삭제", "없애", "멈춰", "정지", "그만",
        "꺼져", "있어", "있나", "있니", "뭐야", "뭐지", "뭐가", "몇", "목록", "언제", "울렸", "울려서", "갔어",
        "됐어", "남았", "확인", "어때", "방법", "어떻게", "필요 없", "필요없", "안 해", "안해", "하지 마", "하지마",
        "말고", "어제", "지난", "아까", "방금", "맞췄", "놨어", "놨", "했어", "했나", "설정됐", "되어 있", "돼 있",
        "소리", "볼륨", "음량", "크게", "작게", "?", "？",
    };
    if (av_has_any(text, excl, (int)(sizeof(excl) / sizeof(excl[0])))) {
        return ALARM_VOICE_NONE;
    }

    const bool has_alarm = strstr(text, "알람") != NULL || strstr(text, "모닝콜") != NULL;
    const bool has_wake = strstr(text, "깨워") != NULL || strstr(text, "일어나게") != NULL;
    const bool has_timer = strstr(text, "타이머") != NULL;
    if (!has_alarm && !has_wake && !has_timer) {
        return ALARM_VOICE_NONE;
    }

    /* 2) 타이머: "타이머" 또는 (기간 + 뒤/후/있다 + 알람·깨워) */
    int units = 0;
    const int dur = av_parse_duration_sec(text, &units);
    const bool has_after = strstr(text, "뒤") != NULL || strstr(text, "후") != NULL || strstr(text, "있다") != NULL ||
                           strstr(text, "이따") != NULL || strstr(text, "지나") != NULL || strstr(text, "다음") != NULL;
    if (has_timer || (dur > 0 && has_after && (has_alarm || has_wake))) {
        out->kind = ALARM_KIND_TIMER;
        out->timer_sec = dur;
        if (dur <= 0) {
            out->result = ALARM_VOICE_ERR_NO_TIME;
        } else if (dur > ALARM_MAX_TIMER_SEC) {
            out->result = ALARM_VOICE_ERR_TIMER_RANGE;
        } else if (!clock_valid) {
            out->result = ALARM_VOICE_ERR_CLOCK;
        } else {
            out->target = now + dur;
            out->result = ALARM_VOICE_OK_TIMER;
        }
        return out->result;
    }

    /* 3) 절대 시각 알람: 알람·깨워 + 시각(또는 설정 동사) */
    static const char *const set_verbs[] = {"맞춰", "맞추", "설정", "걸어", "걸게", "세팅", "울려", "깨워", "일어나게",
                                            "추가", "등록", "잡아", "켜줘", "켜 줘"};
    const bool has_set_verb = av_has_any(text, set_verbs, (int)(sizeof(set_verbs) / sizeof(set_verbs[0])));
    int hh = -1;
    int mi = -1;
    const bool clock_found = av_find_clock(text, &hh, &mi);
    if (!has_alarm && !has_wake) {
        return ALARM_VOICE_NONE;
    }
    if (!clock_found && !has_set_verb) {
        return ALARM_VOICE_NONE;
    }
    out->kind = ALARM_KIND_ABS;
    if (!clock_found || hh < 0 || hh > 23 || mi < 0 || mi > 59) {
        out->result = ALARM_VOICE_ERR_NO_TIME;
        return out->result;
    }

    /* 오전/오후·아침/저녁 보정 */
    const bool am = strstr(text, "오전") != NULL || strstr(text, "새벽") != NULL || strstr(text, "아침") != NULL ||
                    strstr(text, "am") != NULL || strstr(text, "AM") != NULL;
    const bool pm = strstr(text, "오후") != NULL || strstr(text, "저녁") != NULL || strstr(text, "밤") != NULL ||
                    strstr(text, "낮") != NULL || strstr(text, "pm") != NULL || strstr(text, "PM") != NULL;
    if (am && !pm && hh == 12) {
        hh = 0;
    } else if (pm && !am && hh < 12) {
        hh += 12;
    }
    const bool explicit_ampm = am || pm;
    out->hh = hh;
    out->mm = mi;

    if (!clock_valid) {
        out->result = ALARM_VOICE_ERR_CLOCK;
        return out->result;
    }

    /* 날짜 표현 */
    int day_off = 0;
    bool day_given = false;
    bool today_given = false;
    if (strstr(text, "모레") != NULL || strstr(text, "모래") != NULL) {
        day_off = 2;
        day_given = true;
    } else if (strstr(text, "내일") != NULL) {
        day_off = 1;
        day_given = true;
    } else if (strstr(text, "오늘") != NULL) {
        day_off = 0;
        day_given = true;
        today_given = true;
    }

    struct tm tn;
    av_kst_tm(now, &tn);
    const int64_t days = av_days_from_civil(tn.tm_year + 1900, tn.tm_mon + 1, tn.tm_mday) + day_off;
    int64_t target = days * 86400 + (int64_t)hh * 3600 + (int64_t)mi * 60 - KST_OFFSET_SEC;
    if (target <= (int64_t)now + 30) {
        if (today_given) {
            out->result = ALARM_VOICE_ERR_PAST;
            return out->result;
        }
        if (day_given || explicit_ampm || hh >= 13) {
            target += 24 * 3600; /* 오전/오후·24시간·내일이 정해졌으면 다음 날 같은 시각 */
        } else {
            /* 오전/오후가 없으면 12시간 안에 오는 가장 빠른 같은 시각 (지났으면 +12시간, 또 지났으면 +12시간) */
            target += 12 * 3600;
            if (target <= (int64_t)now + 30) {
                target += 12 * 3600;
            }
        }
    }
    if (target - (int64_t)now > ALARM_MAX_FUTURE_SEC) {
        out->result = ALARM_VOICE_ERR_FAR;
        return out->result;
    }
    out->target = (time_t)target;
    out->result = ALARM_VOICE_OK_ABS;
    return out->result;
}
/* ==== ALARM_VOICE_PURE_END ==== */

/* ==== ALARM_VOICE_COMMIT_BEGIN ==== */
/* v0.9.14: 해석 결과 → 실제 저장(alarm_add_abs/alarm_add_timer, NVS 커밋 포함) + 슬롯 확인 + 문구.
 *  ok=true 일 때만 완료 문구가 reply에 들어간다. 실패는 ALARM_FAIL_TEXT 그대로. */
static void av_copy(char *dst, size_t cap, const char *src)
{
    if (dst != NULL && cap > 0) {
        snprintf(dst, cap, "%s", (src != NULL) ? src : "");
    }
}

void alarm_voice_commit(const alarm_voice_intent_t *it, time_t now, alarm_voice_outcome_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->slot = -1;
    if (it == NULL) {
        av_copy(out->reason, sizeof(out->reason), "해석 없음");
        av_copy(out->reply, sizeof(out->reply), ALARM_FAIL_TEXT);
        snprintf(out->display, sizeof(out->display), "알람 저장 실패: 해석 없음");
        return;
    }
    out->kind = it->kind;
    out->hh = it->hh;
    out->mm = it->mm;
    out->timer_sec = it->timer_sec;

    if (it->result == ALARM_VOICE_OK_ABS) {
        alarm_format_speech(it->target, now, out->speech, sizeof(out->speech));
        alarm_format_kst(it->target, out->hhmm, sizeof(out->hhmm));
        snprintf(out->reply, sizeof(out->reply), "%s %s", out->speech, ALARM_DONE_SUFFIX);
        snprintf(out->display, sizeof(out->display), "알람 설정 완료: %s", out->hhmm);
    } else if (it->result == ALARM_VOICE_OK_TIMER) {
        alarm_format_duration(it->timer_sec, out->speech, sizeof(out->speech));
        snprintf(out->reply, sizeof(out->reply), "%s %s", out->speech, ALARM_TIMER_DONE_SUFFIX);
        snprintf(out->display, sizeof(out->display), "타이머 설정 완료: %s", out->speech);
    } else {
        const char *why = "시간을 알아듣지 못함";
        switch (it->result) {
        case ALARM_VOICE_ERR_PAST:
            why = "이미 지난 시각";
            break;
        case ALARM_VOICE_ERR_FAR:
            why = "한 달 넘는 날짜";
            break;
        case ALARM_VOICE_ERR_TIMER_RANGE:
            why = "타이머 24시간 초과";
            break;
        case ALARM_VOICE_ERR_CLOCK:
            why = "시각 동기화 안 됨";
            break;
        case ALARM_VOICE_ERR_NO_TIME:
        default:
            break;
        }
        av_copy(out->reason, sizeof(out->reason), why);
        av_copy(out->reply, sizeof(out->reply), ALARM_FAIL_TEXT);
        snprintf(out->display, sizeof(out->display), "알람 저장 실패: %s", why);
        return;
    }

    /* 실제 저장 — alarm_add_abs/alarm_add_timer 내부에서 NVS 커밋까지 ESP_OK여야 슬롯 >= 0 */
    int slot;
    if (it->kind == ALARM_KIND_ABS) {
        slot = alarm_add_abs(it->target, "알람");
    } else {
        slot = alarm_add_timer(it->timer_sec, out->speech);
    }
    if (slot < 0) {
        out->slot = -1;
        out->ok = false;
        const alarm_fail_t f = alarm_last_fail();
        const char *why = (f == ALARM_FAIL_FULL) ? "알람 슬롯 8개 꽉 참"
                          : (f == ALARM_FAIL_LOCK) ? "잠금 실패"
                                                   : "저장소 쓰기 실패";
        av_copy(out->reason, sizeof(out->reason), why);
        av_copy(out->reply, sizeof(out->reply), ALARM_FAIL_TEXT);
        snprintf(out->display, sizeof(out->display), "알람 저장 실패: %s", why);
        return;
    }
    /* 슬롯에 실제로 들어갔는지 확인 */
    const bool confirmed = (it->kind == ALARM_KIND_ABS)
                               ? alarm_confirm_slot(slot, ALARM_KIND_ABS, it->target, 0)
                               : alarm_confirm_slot(slot, ALARM_KIND_TIMER, 0, it->timer_sec);
    if (!confirmed) {
        out->slot = slot;
        out->ok = false;
        av_copy(out->reason, sizeof(out->reason), "저장 확인 실패");
        av_copy(out->reply, sizeof(out->reply), ALARM_FAIL_TEXT);
        snprintf(out->display, sizeof(out->display), "알람 저장 실패: 저장 확인 실패");
        return;
    }
    out->ok = true;
    out->slot = slot;
}
/* ==== ALARM_VOICE_COMMIT_END ==== */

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
    /* v0.9.14: 시각 동기화 전에는 절대 시각 알람을 저장할 수 없다 — 거짓 완료 금지 */
    if ((int64_t)now < MIN_VALID_EPOCH) {
        snprintf(reply, reply_len, "%s", ALARM_FAIL_TEXT);
        return true;
    }
    const int64_t target = parse_alarm_set(arg, now, reply, reply_len);
    if (target < 0) {
        return true; /* reply에 안내 문장이 이미 들어 있다 */
    }
    const int slot = alarm_add_abs((time_t)target, "알람");
    if (slot < 0) {
        const alarm_fail_t f = alarm_last_fail();
        if (f == ALARM_FAIL_NVS || f == ALARM_FAIL_LOCK) {
            snprintf(reply, reply_len, "%s", ALARM_FAIL_TEXT);
        } else {
            snprintf(reply, reply_len, "알람은 최대 %d개까지 저장할 수 있어요. 먼저 하나를 취소해 주세요.", ALARM_MAX_SLOTS);
        }
        return true;
    }
    if (!alarm_confirm_slot(slot, ALARM_KIND_ABS, (time_t)target, 0)) {
        snprintf(reply, reply_len, "%s", ALARM_FAIL_TEXT);
        return true;
    }
    char sp[64];
    alarm_format_speech((time_t)target, now, sp, sizeof(sp));
    snprintf(reply, reply_len, "%s %s", sp, ALARM_DONE_SUFFIX);
    return true;
}

static bool handle_timer(const char *arg, time_t now, char *reply, size_t reply_len)
{
    if ((int64_t)now < MIN_VALID_EPOCH) {
        snprintf(reply, reply_len, "%s", ALARM_FAIL_TEXT);
        return true;
    }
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
        const alarm_fail_t f = alarm_last_fail();
        if (f == ALARM_FAIL_NVS || f == ALARM_FAIL_LOCK) {
            snprintf(reply, reply_len, "%s", ALARM_FAIL_TEXT);
        } else {
            snprintf(reply, reply_len, "알람은 최대 %d개까지 저장할 수 있어요. 먼저 하나를 취소해 주세요.", ALARM_MAX_SLOTS);
        }
        return true;
    }
    if (!alarm_confirm_slot(slot, ALARM_KIND_TIMER, 0, sec)) {
        snprintf(reply, reply_len, "%s", ALARM_FAIL_TEXT);
        return true;
    }
    snprintf(reply, reply_len, "%s %s", dur, ALARM_TIMER_DONE_SUFFIX);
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
