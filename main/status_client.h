#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

/*
 * v2.0.0 — 비공개 Gist(gonibot-status.json) 폴링 (5분마다, Wi-Fi 연결 직후 1회)
 *   GET https://gist.githubusercontent.com/merix77/<gist_id>/raw/gonibot-status.json
 *
 * JSON 예:
 * {
 *   "sales_missing": ["곤이네 12/21~23"],
 *   "deliveries": [{"date":"12/25","client":"미라쥬","count":5,"kg":41.0}],
 *   "updated": "12-24 20:11",
 *   "briefing_text": "좋은 아침입니다 ...",
 *   "briefing_audio_url": "https://.../brief.wav",
 *   "briefing_date": "2026-12-25",          (v2.0.0 — 오늘 날짜 브리핑일 때만 기상 낭독)
 *   "ntfy_topic": "gonibot-xxxx",           (알림 수신 토픽)
 *   "welcome_date": "2026-12-25",           (v2.0.6 — 오늘 날짜 귀가 환영일 때만 재생)
 *   "welcome_text": "다녀오셨군요 ...",       (v2.0.6 — 마감 안내·매출 분석·내일 예상 날씨 팝업 본문)
 *   "welcome_audio_url": "https://.../welcome.wav" (v2.0.6 — 여성 음성 귀가 안내 WAV)
 *   "closing_date": "2026-12-28",           (v2.0.15 — 오늘 날짜 마감 분석일 때만 웹 [마감 분석 듣기] 재생)
 *   "closing_text": "오늘 마감은 ...",        (v2.0.15 — 마감 분석 팝업 본문, 최대 1280B)
 *   "closing_audio_url": "https://.../closing.wav" (v2.0.15 — 마감 분석 전용 WAV — welcome_* 와 완전 분리)
 * }
 *
 * v2.0.0: archive_store 의존 제거, 시세(gonibot-prices.json) 폴링 제거(AI가 없어졌다).
 * v2.0.6: welcome_date·welcome_text·welcome_audio_url 선택 필드 추가(없으면 빈 문자열).
 * v2.0.15: closing_date·closing_text·closing_audio_url 선택 필드 추가(없으면 빈 문자열) · BODY_MAX 16384 ·
 *          status_client_refresh_now(timeout_ms) — 5분 폴링을 기다리지 않고 즉시 Gist 재조회(완료 대기·타임아웃).
 */

#define STATUS_URL_MAX      200
#define STATUS_MAX_MISSING  6
#define STATUS_MAX_DELIVERY 4
#define STATUS_WELCOME_TEXT_MAX 1280 /* v2.0.6: welcome_text (UTF-8, 한글 약 426자) */
#define STATUS_CLOSING_TEXT_MAX 1280 /* v2.0.15: closing_text (UTF-8, 한글 약 426자) */

typedef struct {
    char date[12];
    char client[40];
    int count;
    float kg;
} status_delivery_t;

typedef struct {
    uint32_t gen;
    bool valid;
    bool fetching;
    bool last_ok;
    int last_status;
    int64_t fetched_epoch;
    int missing_total;
    int missing_count;
    char missing[STATUS_MAX_MISSING][40];
    int delivery_total;
    int delivery_count;
    status_delivery_t deliveries[STATUS_MAX_DELIVERY];
    char updated[24];
    char error[64];
    char briefing_text[1024];
    char briefing_audio_url[STATUS_URL_MAX];
    char briefing_date[12]; /* v2.0.0: "YYYY-MM-DD" */
    char ntfy_topic[NTFY_TOPIC_BUF];
    /* v2.0.6: 귀가 환영 — 오늘(KST) welcome_date == 오늘일 때만 welcome_text/audio 사용 */
    char welcome_date[12];
    char welcome_text[STATUS_WELCOME_TEXT_MAX];
    char welcome_audio_url[STATUS_URL_MAX];
    /* v2.0.15: 마감 분석 듣기 전용 — 웹 [마감 분석 듣기] 버튼에서만 사용(귀가 환영과 완전 분리) */
    char closing_date[12];
    char closing_text[STATUS_CLOSING_TEXT_MAX];
    char closing_audio_url[STATUS_URL_MAX];
} status_snapshot_t;

void status_client_start(void);
void status_client_request_refresh(void);
/* v2.0.15: 즉시 Gist 재조회 — 완료(성공/실패)까지 최대 timeout_ms 대기. 성공하면 true. */
bool status_client_refresh_now(uint32_t timeout_ms);
void status_client_get(status_snapshot_t *out);

const char *status_client_default_url(void);
bool status_client_set_url(const char *url);
void status_client_get_url(char *out, size_t len);

void status_client_get_ntfy_topic(char *out, size_t len);
void status_client_get_ntfy_topic_info(char *effective, size_t eff_len, char *source, size_t src_len);
bool status_client_set_ntfy_topic(const char *topic);
