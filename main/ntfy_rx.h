#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * v2.0.0 — ntfy.sh 알림 수신 (별도 태스크, 내부 SRAM 스택 10KB, JSON/WAV 버퍼는 PSRAM)
 *  - 기존 ntfy_topic(Gist 또는 NVS 오버라이드)을 수신 전용으로 구독:
 *      GET https://ntfy.sh/<topic>/json?since=latest
 *  - 메시지 본문이 JSON이면 {title, text|message, audio_url}을 꺼내고, 아니면 plain text로 띄운다.
 *  - audio_url이 있으면 PSRAM에 1번만 받아 brief_player에 넘긴다 (딩동 → WAV 기본 3회 반복 → 자동 종료·해제).
 *  - Wi-Fi 재연결 시 since=latest + 마지막 msg_id·연결 시각 기억으로 지난 알림 재울림을 막는다.
 */

void ntfy_rx_init(void);

typedef struct {
    bool connected;
    bool topic_set;
    char topic[72];
    uint32_t rx_count;
    char last_id[32];
    char last_title[48];
    char last_error[64];
    int64_t last_rx_epoch;
} ntfy_rx_status_t;

void ntfy_rx_get_status(ntfy_rx_status_t *out);
