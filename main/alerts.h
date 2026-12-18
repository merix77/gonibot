#pragma once

#include <stdbool.h>

#include "lvgl.h"
#include "status_client.h"

/*
 * 고니봇 v0.3.0 마감·납품 알림 UI
 *  - 시계 화면 상단(상태줄 아래, 시계 위 y 38~74)에 둥근 알약 배지 2개
 *      · 미입력 매출 있음 : 주황 "마감 미입력 N"
 *      · 예정 납품 있음   : 파랑 "내일 납품 N건" (오늘/날짜 표시)
 *      · 둘 다 없음       : 초록 "오늘 일정 OK"
 *  - 알림 상세 레이어: 미입력 매출 목록 + 예정 납품 거래처/건수/kg 카드
 *
 * 모든 함수는 LVGL 락을 잡은 상태(LVGL 태스크)에서 호출한다.
 */

/* 시계 레이어에 배지 3개(미입력·납품·OK)를, 알림 레이어에 상세 화면을 만든다.
 * badge_cb는 배지(알약)를 눌렀을 때(LV_EVENT_CLICKED) 부를 콜백이고, user_data로 어느 배지인지
 * 받는다: 0 = 매출 마감 미입력(왼쪽) · 1 = 오늘/내일 납품(오른쪽) · 2 = 오늘 일정 OK. (v0.6.0)
 * 배지 터치 영역은 바깥 4px까지 늘린 44px 높이다. */
void alerts_init(lv_obj_t *clock_layer, lv_obj_t *alert_layer, lv_event_cb_t badge_cb);

/* 스냅샷을 반영해 배지와 상세 화면을 갱신한다 (1초마다 불러도 부담 없음) */
void alerts_update(const status_snapshot_t *st);
