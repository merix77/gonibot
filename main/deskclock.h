#pragma once

#include <stdbool.h>

#include "lvgl.h"

/* v2.0.0 탁상시계 화면: 초대형 디지털 시계(184px) + 날짜 + 공릉동 날씨 + 14칸 모션 반응 바
 * 모든 함수는 LVGL 락(bsp_display_lock)을 잡은 상태에서 호출한다. */

void deskclock_init(lv_obj_t *parent);

/* 1초에 한 번 호출. 시각/날짜/날씨 표시를 갱신한다. */
void deskclock_tick(void);

/* 하단 안내 한 줄. NULL이나 ""이면 기본 안내(IP)로 돌아간다. */
void deskclock_set_note(const char *note);

/* 기본 안내줄에 쓸 IP (없으면 ""), SoftAP 설정 중이면 setup=true */
void deskclock_set_link(const char *ip, bool setup);

/* v2.0.0: Wi-Fi CSI 실시간 모션 반응 바 (0~100). LVGL 타이머에서 100~200ms마다 부른다. */
void deskclock_set_motion(int score, bool active);

/* v2.0.9: 아날로그 36mm 시계 모드일 때는 디지털 시계 글자·날짜·날씨·안내줄·모션 바를 숨긴다. */
void deskclock_set_visible(bool vis);
