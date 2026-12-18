#pragma once

#include <stdbool.h>

#include "lvgl.h"

/* 탁상시계 화면 (3안): 초대형 디지털 시계(184px) + 날짜 + 공릉동 날씨 (v0.4.12 작은 눈 제거)
 * 모든 함수는 LVGL 락(bsp_display_lock)을 잡은 상태에서 호출한다. */

void deskclock_init(lv_obj_t *parent);

/* 1초에 한 번 호출. 시각/날짜/날씨 표시를 갱신한다. */
void deskclock_tick(void);

/* 하단 안내 한 줄. NULL이나 ""이면 기본 안내(터치 안내 ↔ IP)로 돌아간다. */
void deskclock_set_note(const char *note);

/* 기본 안내줄에 쓸 IP (없으면 ""), SoftAP 설정 중이면 setup=true */
void deskclock_set_link(const char *ip, bool setup);

/* v0.4.14: KITT 스캐너 불빛을 활발하게(더 밝고 빠르게 — 브리핑 낭독·음성 처리 중).
 * LVGL 락 없이 불리언만 바꾸므로 어느 태스크에서 불러도 된다. */
void deskclock_set_lively(bool lively);
