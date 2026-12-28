#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v2.0.15 — 외출(출근 후 빈 방) 침입 알림 (ntfy 폰 푸시)
 *  - csi_motion 의 깨어 있음 틱(200ms)에서 away_alert_tick(now, score, active) 를 받는다.
 *  - 30분 무움직임(AWAY_ALERT_EMPTY_MIN) → 빈 방 확정.
 *  - 빈 방에서 확실한 움직임(score >= AWAY_ALERT_SCORE 45, 또는 active 연속 3틱 ≈ 0.6초)이면
 *    모드·시간대·쿨다운(기본 10분)을 보고 전용 태스크 큐에 넣는다. HTTPS 호출은 절대 csi/httpd 태스크에서 하지 않는다.
 *  - 전용 태스크가 POST https://ntfy.sh/ (JSON publish: {"topic":..,"title":..,"message":..,"priority":4,"tags":[..]}) 로 보낸다.
 *    → 명령 수신 토픽(ntfy_topic)으로는 절대 보내지 않는다. 알림 전용 토픽은 ntfy_topic 에서 자동 파생
 *      (gonibot-<suffix> → gonibot-alert-<suffix>) 또는 NVS alert_topic 으로 직접 지정.
 *  - NVS(기본값 안전 마이그레이션 — 키가 없으면 기본값): away_mode(u8) · away_start(u32 분) · away_end(u32 분) ·
 *    away_cool(u32 초) · alert_topic(str, 비면 자동 파생). nvs_erase_all 은 쓰지 않는다.
 *  - 태스크는 PSRAM 스택(HTTPS·SD 로그만, NVS 쓰기 없음 — 설정 저장은 httpd 핸들러가 한다).
 */

typedef struct {
    uint8_t mode;        /* AWAY_ALERT_MODE_AUTO(기본) / ON / OFF */
    uint16_t start_min;  /* 자동 감시 시작 (KST 분, 기본 510 = 08:30) */
    uint16_t end_min;    /* 자동 감시 끝 (KST 분, 포함, 기본 1199 = 19:59) */
    uint16_t cooldown_sec; /* 같은 침입 반복 알림 최소 간격 (기본 600 = 10분) */
} away_alert_cfg_t;

typedef struct {
    bool empty;               /* 지금 빈 방(30분 무움직임) 상태 */
    bool eligible;            /* 지금 모드·시간대상 감시 중인지 */
    int64_t last_motion_epoch;/* 마지막으로 빈 방 움직임 알림을 시도한 시각 */
    int64_t last_sent_epoch;  /* 마지막 발송 성공 시각 */
    int last_http;            /* 마지막 HTTP 응답 코드 */
    bool last_ok;             /* 마지막 발송 성공 여부 */
    char last_error[64];
    uint32_t sent_count;      /* 발송 성공 누적 */
    char topic[72];           /* 지금 적용되는 알림 전용 토픽 */
    bool topic_custom;        /* true = NVS 직접 지정 · false = ntfy_topic 자동 파생 */
} away_alert_status_t;

void away_alert_init(void);

/* csi 태스크(깨어 있음) 200ms 틱마다 호출. 네트워크·NVS 접근 없음. */
void away_alert_tick(int64_t now, int score, bool active);

/* 수면 진입·기상·수동 기상·부팅 초기화 — 빈 방·후보·연속 카운터 초기화 */
void away_alert_reset(int64_t now);

away_alert_cfg_t away_alert_get_cfg(void);
bool away_alert_set_mode(uint8_t mode);
bool away_alert_set_window(int start_min, int end_min);
bool away_alert_set_cooldown(int sec);

/* 알림 전용 토픽 — ntfy 명령 수신 토픽과 절대 같은 값이 되지 않는다 */
void away_alert_get_topic(char *out, size_t len);
void away_alert_get_topic_info(char *effective, size_t eff_len, char *source, size_t src_len);
bool away_alert_set_topic(const char *topic); /* "" → 자동 파생으로 되돌림 */

/* 테스트 알림을 큐에 넣는다 (시간대·쿨다운 무시) */
bool away_alert_send_test(void);

void away_alert_get_status(away_alert_status_t *out);
