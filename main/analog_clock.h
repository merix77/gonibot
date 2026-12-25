#pragma once

/*
 * 고니봇 v2.0.9 — 아날로그 36mm 스윕 시계 모드 (LVGL 레이어 · NVS 설정 · SD 다이얼 교체)
 *
 *  - 시계 모드: NVS clk_mode  0 = 기존 디지털 시계(기본) · 1 = 아날로그 36mm 스윕 시계
 *  - 다이얼 배경: SD /sdcard/clock/dial.rgb565 (466×466 RGB565 LE · 정확히 434,312 B)가 있으면 그것을,
 *                 없으면 코드로 그린 무로고 블랙·골드 다이얼을 쓴다.
 *  - 3시 사이클로프스 날짜창: 기본 중심 (342, 237) · NVS clk_dx/clk_dy 로 ±30px 미세조정 · 자정 즉시 갱신
 *  - 바늘: 40ms(25fps) LVGL 타이머가 gettimeofday() 소수초로 연속 각도를 계산해 ARGB8888 레이어에 그리고
 *          바뀐 영역만 invalidate — 깜빡임·잔상 없음. 수면 중/팝업 중에는 1fps 절전.
 *
 *  analog_clock_init() 만 LVGL 락(bsp_display_lock)을 잡은 상태에서 부른다(ui_init 안).
 *  나머지 함수는 httpd 태스크에서 불러도 안전하다 (내부에서 ui_lock / 플래그 사용).
 */

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

void analog_clock_init(lv_obj_t *parent);

int  analog_clock_mode(void);                     /* 0 = 디지털 · 1 = 아날로그 36mm */
void analog_clock_set_mode(int mode);             /* NVS clk_mode 저장 + 즉시 전환 */
void analog_clock_set_date_offset(int dx, int dy);/* 날짜 위치 미세조정 (-30~+30) NVS clk_dx/clk_dy */
int  analog_clock_dx(void);
int  analog_clock_dy(void);
bool analog_clock_has_dial(void);                 /* SD dial.rgb565 를 쓰고 있으면 true */
void analog_clock_request_dial_reload(void);      /* 웹 업로드/삭제 직후 → 다음 타이머 틱에 SD 다이얼 다시 읽기 */
