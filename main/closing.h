#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "status_client.h"

/*
 * v0.5.0 — 퇴근 전 마감 체크 화면 (UI_MODE_CHECK 레이어) · v0.6.0 시계 상단 '마감 미입력' 배지로 열림
 *
 *  시계 화면 상단 왼쪽 '마감 미입력' 배지(또는 웹 POST /api/mode?m=check)로 열린다. (v0.5.0의 [마감 체크] 버튼 제거)
 *   - 오늘 제일축산 마감 미입력 / 곤이네 마감 미입력 (Gist sales_missing의 날짜 범위로 판정)
 *   - 오늘 납품 건수 (Gist deliveries 중 오늘 날짜 합계)
 *   - 간단 터치 체크 3개(제일축산 마감 입력 · 곤이네 마감 입력 · 오늘 납품 확인): 누를 때마다 체크/해제,
 *     NVS("chk_date" YYYYMMDD, "chk_bits")에 날짜와 함께 저장해 같은 날 다시 켜도 유지되고 날이 바뀌면 초기화.
 *
 *  모든 함수는 LVGL 락을 잡은 상태(LVGL 태스크)에서 호출한다.
 */
void closing_init(lv_obj_t *layer);

/* 1초 상태 타이머에서 호출 — 날짜·Gist 스냅샷·체크 상태가 바뀌면 다시 그린다 */
void closing_update(const status_snapshot_t *st);

/* 진단용: 지금 체크 비트(bit0 제일 · bit1 곤이네 · bit2 납품) */
int closing_checked_bits(void);
