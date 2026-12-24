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
 *   "ntfy_topic": "gonibot-xxxx"            (알림 수신 토픽)
 * }
 *
 * v2.0.0: archive_store 의존 제거, 시세(gonibot-prices.json) 폴링 제거(AI가 없어졌다).
 */

#define STATUS_URL_MAX      200
#define STATUS_MAX_MISSING  6
#define STATUS_MAX_DELIVERY 4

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
} status_snapshot_t;

void status_client_start(void);
void status_client_request_refresh(void);
void status_client_refresh_now(void);
void status_client_get(status_snapshot_t *out);

const char *status_client_default_url(void);
bool status_client_set_url(const char *url);
void status_client_get_url(char *out, size_t len);

void status_client_get_ntfy_topic(char *out, size_t len);
void status_client_get_ntfy_topic_info(char *effective, size_t eff_len, char *source, size_t src_len);
bool status_client_set_ntfy_topic(const char *topic);
