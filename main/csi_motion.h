#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * v2.0.0 — Wi-Fi CSI 모션·수면·기상 감지 (내 방 전용)
 *  - ESP-IDF 기본 Wi-Fi CSI API(esp_wifi_set_csi_rx_cb / set_csi_config / set_csi)만 사용.
 *  - 부캐리어 진폭이 기준선(느린 EMA)에서 얼마나 흔들리는지로 0~100 모션 점수를 만든다.
 *  - 5분 단위 288칸(24시간) 타임라인, 밤 연속 저움직임 → sleep_at, 아침 3분 연속 움직임 → wake_at.
 *  - 수면 점수(0~100) = 시간(40) + 뒤척임(30) + 중간 각성(20) + 규칙성(10).
 *  - 옵션: #2 야간 화장실 무드등(v2.0.11 제거 — 기존 NVS bit0 무시), #7 귀가 환영(20:00~23:59), #8 큰 움직임 부스트, 수면 요약 표시, 기상 브리핑.
 *  - 자동 수면 진입 00:00~05:59 · 아침 기상 창 06:00~12:00(누적 45초·지정 시각 자동 기상) · 수동 수면 해제(웹 버튼).
 *  - 내부 SRAM 스택(xTaskCreate) 태스크 — SD/NVS 쓰기를 이 태스크가 직접 하므로 PSRAM 스택 금지.
 */

typedef struct {
    bool en;
    int sens;          /* 민감도 10~100 */
    bool active;       /* 지금 움직임 있음 (히스테리시스) */
    int score;         /* 0~100 실시간 모션 점수 */
    int peak;          /* 최근 피크 점수 (감쇠) */
    uint32_t pps;      /* 초당 CSI 패킷 수 */
    uint32_t pkts;     /* 누적 CSI 패킷 수 */
    float base;        /* 기준선 (raw diff) */
    float thr;         /* 임계값 (raw diff) */
    int state;         /* 0 = 깨어 있음, 1 = 수면 중 */
    bool hw_on;        /* v2.0.4: CSI 하드웨어(esp_wifi_set_csi(true))가 켜진 상태인지 */
    bool failsafe;     /* v2.0.4: RTC 페일세이프로 이번 부팅은 CSI OFF (직전 리셋이 PANIC/WDT) */
} csi_motion_info_t;

typedef struct {
    bool mood;         /* #2 야간 화장실 케어 주황빛 무드등 10% */
    bool home;         /* #7 귀가 환영 모드 */
    bool wake_boost;   /* #8 큰 움직임 피크 시 5초 30% */
    bool show_summary; /* 기상 후 시계에 수면 요약 표시 */
    bool brief_wake;   /* 기상 시 오늘 브리핑 1회 자동 낭독 */
} csi_opts_t;

typedef struct {
    bool valid;
    bool live;            /* true = 수면 중 실시간 추정 */
    char date[12];        /* 기상 날짜 YYYY-MM-DD */
    char sleep_at[8];     /* "HH:MM" */
    char wake_at[8];      /* "HH:MM" */
    int sleep_min;
    int toss_cnt;
    int awake_cnt;
    char awake_times[3][8]; /* 중간 각성 시각 최대 3개 */
    int score;
    int p_time;
    int p_toss;
    int p_awake;
    int p_reg;
} sleep_report_t;

typedef struct {
    char date[12];
    char sleep_at[8];
    char wake_at[8];
    int sleep_min;
    int toss_cnt;
    int awake_cnt;
    int score;
} sleep_day_t;

void csi_motion_init(void);
void csi_motion_get(csi_motion_info_t *out);
/* LVGL 타이머에서 100~200ms마다 읽어 모션 바에 표시 */
void csi_motion_peek(int *score, bool *active);

bool csi_motion_set_enabled(bool en);
bool csi_motion_set_sens(int sens);
csi_opts_t csi_motion_get_opts(void);
bool csi_motion_set_opt(unsigned bit, bool on);

/* 오늘 5분 단위 타임라인 288칸 (0~100 평균 점수) */
void csi_motion_timeline(uint8_t out[288]);
void csi_motion_sleep_report(sleep_report_t *out);
int csi_motion_week(sleep_day_t *out, int max);
void csi_motion_sleep_clear(void);
bool csi_motion_sleeping(void);
/* v2.0.6: 귀가 환영 안내를 지금 바로 재생(웹 테스트 버튼) — 오늘 welcome_text/audio 재생 결과 true */
bool csi_motion_welcome_test(void);
/* v2.0.11: 수동 수면 해제(기상 처리) — 수면 중이면 즉시 CSV 저장·밝기 복귀·잠꼬대 녹음 정지 후 true, 아니면 false */
bool csi_motion_wake_manual(void);
/* 지금이 아침 기상 시간(06:00~12:00 KST)인지 — ui.c 수면 밝기 잠금 해제 판단용 */
bool csi_motion_morning_hours(void);
/* v2.0.20: 자동 기상 지정 시각(KST 분, 기본 480=08:00, 360~660) */
int csi_motion_wake_min_get(void);
bool csi_motion_wake_min_set(int mins);
