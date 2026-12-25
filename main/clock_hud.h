#pragma once

/*
 * 고니봇 v2.0.9 — 아날로그 시계 HUD (LVGL 비의존 순수 C 렌더러 · 466×466 RGB565 버퍼에 직접 합성)
 *
 *  [1] 양옆 18K 금색 그라데이션 움직임 감지 선 (CSI Motion Side Lines)
 *      왼쪽 x = 9..11 · 오른쪽 x = 455..457 (3px 코어) · 세로 중앙 y = 233 에서 위·아래 대칭 확장
 *      0% → half = 6px 은은한 점 · 1..100% → half = 6 + 132 × score / 100
 *      t = |y - 233| / half : 0.0 #FFF0B8 → 0.45 #D4A84E → 0.82 #5C4118 → 1.0 #000000(페이드아웃)
 *  [2] 4코너 샴페인 골드(#E8C67A) 미니멀 아이콘 (좌상 Wi-Fi · 우상 SD · 우하 날씨 그림)
 *      좌하 온도(-14° 등)는 FreeSans 26px LVGL 라벨(analog_clock.c)이 그린다.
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
#define CLOCK_HUD_SD_X1      396
#define CLOCK_HUD_SD_Y1      36
#define CLOCK_HUD_SD_X2      426
#define CLOCK_HUD_SD_Y2      70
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

typedef struct {
    bool wifi_connected; /* Wi-Fi 연결됨 → 골드, 아니면 은은하게 */
    bool sd_ready;       /* SD 마운트됨 → 골드+옅은 채움, 아니면 은은하게 */
    bool weather_valid;  /* 날씨 값 있음 */
    int weather_kind;    /* CLOCK_WEATHER_KIND_* */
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
void clock_hud_draw_sd(uint16_t *dst, bool inserted);
void clock_hud_draw_weather(uint16_t *dst, int kind);

/* 세 코너 아이콘(Wi-Fi·SD·날씨)을 base 에서 복원한 뒤 상태대로 그린다. out[3] 에 세 영역, 반환 3. */
int clock_hud_draw_icons(uint16_t *dst, const uint16_t *base, const clock_hud_state_t *st, clock_rect_t out[3]);
