#pragma once

/*
 * 고니봇 v2.0.9 — 아날로그 36mm 스윕 시계 순수 렌더러 (LVGL 비의존)
 *
 *  - 466×466 모서리 둥근 정사각형 캔버스(실물 36mm 다이얼 = 377px 지름, 1.75" 44.45mm AMOLED 10.48 px/mm)
 *    를 480×480 화면 정중앙(7,7)에 올린다. 캔버스 밖은 순수 블랙 AMOLED.
 *    고니봇 실물은 하얀 둥근사각 큐브이므로 다이얼(dial.rgb565)은 원형 마스크 없이 466×466 전체를 그대로 그린다.
 *  - 기본 다이얼은 코드로 그린 무로고 블랙·골드(플루티드 베젤 + 10포인트 바 마커 + 3시 흰 날짜창).
 *    사용자가 웹에서 올린 /sdcard/clock/dial.rgb565(434,312 B, RGB565 LE)가 있으면 그것을 쓴다.
 *  - 바늘 3개(시→분→초) + 중앙 캡은 ARGB8888 레이어에 직접 래스터화한다(안티앨리어싱 · 샴페인 골드 베벨 바톤).
 *    LVGL 은 이 레이어를 날짜 라벨 위에 합성하고, 바뀐 영역만 invalidate 해서 25fps 로 부드럽게 돈다.
 *  - 이 파일의 함수는 전부 LVGL·ESP-IDF 와 무관한 순수 C 라서 PC 에서 그대로 컴파일해 단위 시험할 수 있다.
 */

#include <stdbool.h>
#include <stdint.h>

#define CLOCK_CANVAS_W   466
#define CLOCK_CANVAS_H   466
#define CLOCK_DIAL_BYTES (CLOCK_CANVAS_W * CLOCK_CANVAS_H * 2) /* 434,312 */
#define CLOCK_LAYER_BYTES (CLOCK_CANVAS_W * CLOCK_CANVAS_H * 4) /* 868,624 (ARGB8888) */

/* 실물 36mm = 377px 지름 (466×466 정중앙, offset 44px) */
#define CLOCK_DIAL_D     377.0f

/* 사용자 최종 확정 좌표 (2026-12-26 08:40 · 466×466 모서리 둥근 정사각형 · 36mm 실물 크기) */
#define CLOCK_PIVOT_CX   233.0f /* 바늘 회전 중심 — 466×466 정중앙 */
#define CLOCK_PIVOT_CY   233.0f
#define CLOCK_DATE_CX    330    /* 3시 사이클로프스 날짜창 중심 (최종 확정 2026-12-26 08:40) */
#define CLOCK_DATE_CY    226
#define CLOCK_DATE_WIN_W 52     /* 기본 다이얼의 흰 날짜창 크기 52×44 */
#define CLOCK_DATE_WIN_H 44

/* NVS clk_dx / clk_dy 날짜 위치 미세조정 한계 (±px) */
#define CLOCK_DATE_DX_MAX 30
#define CLOCK_DATE_DY_MAX 30

typedef struct {
    int x1, y1, x2, y2; /* 포함 좌표 (466×466 캔버스 기준) */
} clock_rect_t;

/* ARGB8888 레이어에서 이전 프레임에 칠한 픽셀 목록 — 다음 프레임에 그것만 지운다 */
typedef struct {
    uint32_t *list; /* 픽셀 인덱스 (y * CLOCK_CANVAS_W + x) */
    int cap;
    int n;
    int overflow;   /* 목록이 꽉 차면 1 — 호출자가 다음 프레임에 레이어 전체를 지우게 한다 */
} clock_dirty_t;

/* 시각 → 바늘 각도(도, 12시 = 0°, 시계방향 +).
 *  sec_in_minute : 분 안의 초 (정수 초 + 소수 부분, 0.0 ~ 60.0)
 *  hour/minute   : 시(0~23)·분(0~59) — 24시제 시도 그대로 넘기면 12시간제로 접는다.
 *  초침 = s*6°, 분침 = (분 + s/60)*6°, 시침 = ((시%12) + 분/60 + s/3600)*30°  ← 소수초까지 연속 보간 */
void clock_angles(double sec_in_minute, int hour, int minute, float *hour_deg, float *min_deg, float *sec_deg);

/* 기본 무로고 36mm 다이얼을 466×466 RGB565 LE 버퍼에 그린다 (434,312 B). */
void clock_render_default_dial(uint16_t *dst);

/* 이전 프레임에 칠한 바늘 픽셀만 지운다 (n=0, overflow=0). */
void clock_clear_hands(uint32_t *layer, clock_dirty_t *dirty);

/* 바늘 3개(시→분→초) + 중앙 캡을 ARGB8888 레이어(layer)에 다시 그린다.
 * 이전 프레임 픽셀을 먼저 지우고 새 각도로 칠한다.
 * bb_out[0..2] : 각 바늘(시·분·초)이 그려진 새 경계 상자 (캔버스 좌표, 약 2px 여유 포함). */
void clock_render_hands(uint32_t *layer, clock_dirty_t *dirty, float hr_deg, float mn_deg, float sc_deg,
                        clock_rect_t bb_out[3]);
