#pragma once

/*
 * 고니봇 v2.0.10 — 아날로그 시계 HUD (LVGL 비의존 순수 C 렌더러 · 466×466 RGB565 버퍼에 직접 합성)
 *
 *  [1] 양옆 18K 금색 그라데이션 움직임 감지 선 (CSI Motion Side Lines)
 *      왼쪽 x = 9..11 · 오른쪽 x = 455..457 (3px 코어) · 세로 중앙 y = 233 에서 위·아래 대칭 확장
 *      0% → half = 6px 은은한 점 · 1..100% → half = 6 + 132 × score / 100
 *      t = |y - 233| / half : 0.0 #FFF0B8 → 0.45 #D4A84E → 0.82 #5C4118 → 1.0 #000000(페이드아웃)
 *  [2] 코너 미니멀 아이콘 (좌상 Wi-Fi · 우상 배터리 · 우상 배터리 아래 SD 별 ★ · 우하 날씨 그림)
 *      좌하 온도(-14° 등)와 배터리 % 숫자는 FreeSans LVGL 라벨(analog_clock.c)이 그린다.
 *  v2.0.10: 우상단 SD카드 아이콘을 배터리 아이콘(가로 윤곽선 + 양극 돌기 + 잔량 막대)으로 바꾸고,
 *           SD 표시는 배터리 아래 순수 검정 여백의 작은 5각 별(★ · 정상 골드 / 미인식 회색)로 내렸다.
 *  v2.0.11: 충전선 연결 표시 — charging → 작은 번개(⚡), vbus && !charging → USB 연결(잔량 막대는 잔량 색).
 *  v2.0.14: 충전·USB 연결 배터리 색상 샴페인 골드 통일 — 초록 #30D158 제거, 윤곽선·돌기·잔량 막대는 잔량 색
 *           (평소 샴페인 골드 #D4AE5F / 20% 이하 빨강 #FF453A / 값 없음 회색 #666666) 그대로, charging 번개(⚡)는 같은 색.
 *           `CLOCK_HUD_BAT_CHG_*` 상수는 v2.0.11 호환을 위해 정의만 남긴다(배터리 색에 쓰지 않음).
 *
 *  dial.rgb565 는 466×466 모서리 둥근 정사각형 전체를 그대로 쓴다(원형 마스크로 모서리를 자르지 않는다).
 *  아이콘·선은 SD 다이얼(base) 위에 합성(dst)하며, 다시 그릴 때는 base 에서 원래 픽셀을 복원한다.
 */

#include <stdbool.h>
#include <stdint.h>

#include "clock_render.h"

/* 4코너 샴페인 골드 */
#define CLOCK_HUD_GOLD_R 232
#define CLOCK_HUD_GOLD_G 198
#define CLOCK_HUD_GOLD_B 122

/* v2.0.10 배터리·SD 별 색 */
#define CLOCK_HUD_BAT_GOLD_R 212 /* #D4AE5F — 평소(21~100%) 배터리·정상 SD 별 */
#define CLOCK_HUD_BAT_GOLD_G 174
#define CLOCK_HUD_BAT_GOLD_B 95
#define CLOCK_HUD_BAT_RED_R  255 /* #FF453A — 저전력(20% 이하) 배터리 */
#define CLOCK_HUD_BAT_RED_G  69
#define CLOCK_HUD_BAT_RED_B  58
#define CLOCK_HUD_DIM_R      102 /* #666666 — 배터리 수치 없음 · SD 미인식 별 */
#define CLOCK_HUD_DIM_G      102
#define CLOCK_HUD_DIM_B      102
#define CLOCK_HUD_BAT_CHG_R  48 /* v2.0.11 #30D158 — v2.0.14 배터리 색상 샴페인 골드 통일로 더 이상 사용 안 함 (호환용 상수) */
#define CLOCK_HUD_BAT_CHG_G  209
#define CLOCK_HUD_BAT_CHG_B  88
#define CLOCK_HUD_BAT_LOW_PCT 20 /* 이하 → 빨강 경고 */

/* 양옆 움직임 선 */
#define CLOCK_HUD_SIDE_LEFT_X0   9
#define CLOCK_HUD_SIDE_RIGHT_X0  455
#define CLOCK_HUD_SIDE_WIDTH     3 /* px 코어 */
#define CLOCK_HUD_SIDE_CY        233
#define CLOCK_HUD_SIDE_HALF_MIN  6.0f
#define CLOCK_HUD_SIDE_HALF_SPAN 132.0f
#define CLOCK_HUD_SIDE_HALF_MAX  (CLOCK_HUD_SIDE_HALF_MIN + CLOCK_HUD_SIDE_HALF_SPAN) /* 138px */

/* 코너 아이콘 경계 상자 (466×466 캔버스 · 포함 좌표) */
#define CLOCK_HUD_WIFI_X1    34
#define CLOCK_HUD_WIFI_Y1    36
#define CLOCK_HUD_WIFI_X2    82
#define CLOCK_HUD_WIFI_Y2    85
/* v2.0.10 우상 배터리(가로 윤곽선 + % 라벨) · 그 아래 SD 별 — 베젤·용두·오른쪽 선(x 455..457)과 겹치지 않는 검정 여백 */
#define CLOCK_HUD_BAT_X1     394
#define CLOCK_HUD_BAT_Y1     36
#define CLOCK_HUD_BAT_X2     430
#define CLOCK_HUD_BAT_Y2     57
#define CLOCK_HUD_STAR_X1    423
#define CLOCK_HUD_STAR_Y1    84
#define CLOCK_HUD_STAR_X2    441
#define CLOCK_HUD_STAR_Y2    101
#define CLOCK_HUD_WX_X1      388
#define CLOCK_HUD_WX_Y1      388
#define CLOCK_HUD_WX_X2      434
#define CLOCK_HUD_WX_Y2      435

/* 날씨 그림 종류 */
typedef enum {
    CLOCK_WX_SUN = 0,   /* 맑음 해 */
    CLOCK_WX_CLOUD = 1, /* 흐림 구름 */
    CLOCK_WX_RAIN = 2,  /* 비 */
    CLOCK_WX_SNOW = 3,  /* 눈 */
} clock_weather_kind_t;

/* 배터리 색 구분 (0~100 정상 값 기준) */
typedef enum {
    CLOCK_BAT_UNKNOWN = 0, /* 값 없음(-1 등) → 회색 #666666 · 빈 막대 */
    CLOCK_BAT_NORMAL = 1,  /* 21~100% → 샴페인 골드 #D4AE5F */
    CLOCK_BAT_LOW = 2,     /* 0~20% → 빨강 #FF453A */
} clock_bat_level_t;

typedef struct {
    bool wifi_connected; /* Wi-Fi 연결됨 → 골드, 아니면 은은하게 */
    bool sd_ready;       /* SD 마운트됨 → 골드 별, 아니면 회색 별 */
    bool weather_valid;  /* 날씨 값 있음 */
    int weather_kind;    /* CLOCK_WEATHER_KIND_* */
    int battery_percent; /* v2.0.10: 0~100 (AXP2101), 모르면 -1 */
    bool charging;       /* v2.0.11: 충전 중 → 작은 번개 ⚡ (v2.0.14 잔량 색과 같은 샴페인 골드 · 초록 없음) */
    bool vbus;           /* v2.0.11: USB 전원 연결 (v2.0.14 색 분기 없음 — 잔량 색 테두리 유지) */
} clock_hud_state_t;

/* WMO 날씨 코드 → 그림 종류. 코드 < 0 (값 없음) 이면 -1. */
int clock_hud_weather_kind(int wmo_code);

/* 모션 점수(0~100) → 선 반길이 half(px) : 6 + 132 × score / 100 */
float clock_hud_line_half(int score);

/* t(0~1) → 그라데이션 색·알파(a 0~255). t=0 #FFF0B8 · 0.45 #D4A84E · 0.82 #5C4118 · 1.0 #000000(투명) */
void clock_hud_line_color(float t, int *r, int *g, int *b, int *a);

/* 양옆 움직임 선 다시 그리기.
 *  prev_half : 직전에 그렸던 half (0 이하면 없음) — 줄어든 구간은 base 에서 복원한다.
 *  out[0] = 왼쪽 선 영역, out[1] = 오른쪽 선 영역 (다시 그린 영역). 반환값 0 또는 2. */
int clock_hud_sidelines(uint16_t *dst, const uint16_t *base, float half, int score, float prev_half,
                        clock_rect_t out[2]);

/* dst 의 rc 영역을 base 에서 그대로 복원 */
void clock_hud_restore(uint16_t *dst, const uint16_t *base, const clock_rect_t *rc);

void clock_hud_draw_wifi(uint16_t *dst, bool connected);

/* v2.0.10 우상 배터리: level(0~20 빨강 · 21~100 골드 · 그 외 회색) · fill_w = inner_w×percent/100 */
int clock_hud_battery_level(int percent);
int clock_hud_battery_fill_w(int percent, int inner_w);
void clock_hud_draw_battery(uint16_t *dst, int percent);
/* v2.0.11: 충전 표시 포함 — charging → 같은 색 번개 ⚡ + 옅은 잔량 막대, vbus 는 색 분기 없음 (v2.0.14 샴페인 골드 통일) */
void clock_hud_draw_battery_state(uint16_t *dst, int percent, bool charging, bool vbus);
/* v2.0.10 SD 별(★): ready → 골드 #D4AE5F, 미인식 → 회색 #666666 */
void clock_hud_draw_sd_star(uint16_t *dst, bool ready);

void clock_hud_draw_weather(uint16_t *dst, int kind);

/* 네 아이콘(Wi-Fi·배터리·SD 별·날씨)을 base 에서 복원한 뒤 상태대로 그린다.
 * out[0] Wi-Fi · out[1] 배터리 · out[2] SD 별 · out[3] 날씨. 반환 4. */
int clock_hud_draw_icons(uint16_t *dst, const uint16_t *base, const clock_hud_state_t *st, clock_rect_t out[4]);
