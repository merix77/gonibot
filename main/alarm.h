#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* v0.6.5 — 고니봇(아리) 자체 알람·타이머
 *  - 최대 ALARM_MAX_SLOTS(8)개, NVS "alarms"에 저장(재부팅 후에도 유지).
 *  - 일회성 절대시각 알람(kind ABS)과 상대 타이머(kind TIMER) 모두 목표 UTC epoch(time_t)로 보관한다.
 *  - 시각이 도래한 알람 감지(alarm_take_due)와 실제 울림(소리·화면)은 음성 태스크(voice.c)가 맡고,
 *    버튼·화면 터치 같은 다른 태스크는 alarm_ring_stop()만 불러 중단을 요청한다. */

#define ALARM_MAX_SLOTS 8
#define ALARM_KIND_ABS   0
#define ALARM_KIND_TIMER 1
#define ALARM_LABEL_MAX  24
/* 5분 넘게 지난 알람은 놓친 것으로 보고 버린다 (기기를 껐다 켰을 때 옛 알람이 울리지 않게) */
#define ALARM_GRACE_SEC  300

typedef struct {
    bool used;
    int kind;                     /* ALARM_KIND_ABS | ALARM_KIND_TIMER */
    time_t target;                /* 목표 시각 UTC epoch (KST 표시는 +9h) */
    time_t created;               /* 등록 시각 */
    int timer_sec;                /* 타이머 원래 초 (절대시각 알람이면 0) */
    char label[ALARM_LABEL_MAX];  /* 예: "10분" */
} alarm_slot_t;

void alarm_init(void);

int alarm_count(void);
bool alarm_get(int slot, alarm_slot_t *out);
int alarm_collect(int *slots, int max); /* target 빠른 순으로 활성 슬롯 번호를 채운다. 개수 반환 */

int alarm_add_abs(time_t target, const char *label); /* 새 슬롯 번호, 꽉 찼으면 -1, 같은 알람이 이미 있으면 그 슬롯 */
int alarm_add_timer(int seconds, const char *label);

/* v0.9.14: alarm_add_abs/alarm_add_timer 가 -1을 돌려준 사유 (NVS 커밋 실패를 완료로 말하지 않기 위해) */
typedef enum {
    ALARM_FAIL_NONE = 0,
    ALARM_FAIL_FULL,   /* 슬롯 8개 꽉 참 */
    ALARM_FAIL_NVS,    /* NVS 쓰기·커밋 실패 → 슬롯 되돌림 */
    ALARM_FAIL_LOCK,   /* 뮤텍스 잠금 실패 */
} alarm_fail_t;
alarm_fail_t alarm_last_fail(void);
/* v0.9.14: 등록 직후 슬롯이 실제로 들어갔는지 확인 (used·kind·target 또는 timer_sec 일치) */
bool alarm_confirm_slot(int slot, int kind, time_t target, int timer_sec);

int alarm_cancel_slot(int slot);       /* 취소한 개수(0/1) */
int alarm_cancel_all(void);            /* 취소한 개수 */
int alarm_cancel_kind(int kind);       /* 그 종류만 취소한 개수 */
int alarm_cancel_hhmm(int hh, int mm); /* KST HH:MM과 시각이 같은 알람 취소 */
int alarm_cancel_nearest(void);        /* 가장 먼저 도래할 활성 슬롯 하나 취소(0/1) */

/* 울림 상태 */
int alarm_take_due(time_t now);        /* 도래한 알람 하나를 꺼내 울림 상태로 표시(슬롯 번호), 없으면 -1 */
bool alarm_has_due(time_t now);        /* 도래한 알람이 있는지 (울림 중이 아닌 것) */
bool alarm_ring_active(void);
void alarm_ring_stop(void);            /* 버튼·터치에서 호출: 울림 중단 요청 */
bool alarm_ring_stop_requested(void);
volatile bool *alarm_ring_stop_ptr(void); /* audio.c 재생 도중 즉시 중단 플래그용 */
void alarm_ring_finish(int slot);      /* 울림 종료: 일회성 알람 비활성화 + NVS 저장 + 울림 상태 해제 */

/* AI 두뇌(gpt-5.4-mini·Gemini)가 돌려준 [ALARM_...] 태그를 실행하고 TTS로 읽을 답을 reply에 만든다 */
bool alarm_handle_tag(const char *tag, time_t now, char *reply, size_t reply_len);

/* ---------- v0.9.14: 음성 알람 설정 (호출어·버튼/[녹음] 녹음 공통) ---------- */
/* text(STT 결과)에 명확한 알람·타이머 설정 의도가 있는지 보수적으로 판정하고 시각·기간을 해석한다.
 *  · 호출어("아리야") 뒤 명령과 버튼/[녹음] 일반 녹음 모두 같은 파서를 쓴다.
 *  · "내일 아침 7시 50분 알람" · "7시 반 알람 맞춰줘" · "오후 3시 20분 깨워줘" · "10분 뒤 타이머" → 설정 의도.
 *  · 취소·목록·질문·과거 회상·부정·단순 메모("내일 삼겹살 발주") → ALARM_VOICE_NONE (호출자가 기존 경로 유지). */
typedef enum {
    ALARM_VOICE_NONE = 0,       /* 알람 설정 의도 없음 */
    ALARM_VOICE_OK_ABS,         /* 시각 알람 — target 유효 */
    ALARM_VOICE_OK_TIMER,       /* 타이머 — timer_sec 유효 */
    ALARM_VOICE_ERR_NO_TIME,    /* 의도는 있으나 시각·기간을 못 알아들음 */
    ALARM_VOICE_ERR_PAST,       /* 이미 지난 시각 ("오늘 7시") */
    ALARM_VOICE_ERR_FAR,        /* 한 달(30일) 초과 */
    ALARM_VOICE_ERR_TIMER_RANGE,/* 타이머 24시간 초과 */
    ALARM_VOICE_ERR_CLOCK,      /* 기기 시각이 아직 동기화되지 않음 */
} alarm_voice_parse_t;

typedef struct {
    alarm_voice_parse_t result;
    int kind;                  /* ALARM_KIND_ABS | ALARM_KIND_TIMER */
    time_t target;             /* ABS: 목표 UTC epoch, TIMER: now + timer_sec */
    int timer_sec;
    int hh, mm;                /* ABS: KST 24시간제 시·분 */
    char label[ALARM_LABEL_MAX];
} alarm_voice_intent_t;

typedef struct {
    bool ok;                   /* 저장·NVS 커밋·슬롯 확인까지 성공 */
    int slot;                  /* 성공 슬롯, 실패 -1 */
    int kind;
    int hh, mm;
    int timer_sec;
    char speech[64];           /* "내일 오전 7시 50분" | "10분" */
    char hhmm[8];              /* "07:50" (ABS) | "" */
    char reply[96];            /* TTS로 읽을 결과 문장 — 성공: "… 알람 설정해 뒀습니다." / 실패: ALARM_FAIL_TEXT */
    char display[64];          /* 화면 문구 — "알람 설정 완료: 07:50" / "알람 저장 실패: …" */
    char reason[64];           /* 실패 사유 (성공이면 빈 문자열) */
} alarm_voice_outcome_t;

/* 순수 함수 — host 시험에서 그대로 컴파일한다 (main/alarm.c ALARM_VOICE_PURE_BEGIN~END) */
alarm_voice_parse_t alarm_voice_parse_set(const char *text, time_t now, bool clock_valid,
                                          alarm_voice_intent_t *out);
/* 해석 결과로 alarm_add_abs/alarm_add_timer(NVS 커밋 포함) + 슬롯 확인까지 실행하고 문구를 채운다.
 *  ok=true 일 때만 완료 문구("… 알람 설정해 뒀습니다.")가 reply에 들어간다. */
void alarm_voice_commit(const alarm_voice_intent_t *it, time_t now, alarm_voice_outcome_t *out);

/* 표시·발음 도우미 (KST) */
void alarm_format_kst(time_t t, char *out, size_t cap);                    /* "09:50" */
void alarm_format_speech(time_t t, time_t now, char *out, size_t cap);     /* "오전 9시 50분", "내일 오전 7시" */
void alarm_format_duration(int sec, char *out, size_t cap);                /* "10분", "30초", "1시간 30분" */
void alarm_describe(const alarm_slot_t *it, time_t now, char *out, size_t cap); /* "오전 9시 50분 알람", "10분 타이머" */
