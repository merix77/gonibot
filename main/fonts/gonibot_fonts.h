#pragma once

/* 고니봇 화면에 쓰는 한글 폰트 (tools/gen_fonts.sh 로 생성)
 * LVGL 기본 Montserrat 폰트에는 한글이 없어 네모로 깨지므로 직접 넣는다. */

#include "lvgl.h"

LV_FONT_DECLARE(gonibot_font_clock184);  /* 초대형 시계 숫자 HH:MM (184px, v0.4.12: 140→184, 숫자·콜론만) */
LV_FONT_DECLARE(gonibot_font_date24);    /* 12월 17일 목요일 (v0.6.1: KS X 1001 한글 2,350자 + ASCII) */
LV_FONT_DECLARE(gonibot_font_weather22); /* 공릉동 5°C · 비 (v0.6.1: KS X 1001 한글 2,350자 + ASCII) */
LV_FONT_DECLARE(gonibot_font_hint16);    /* 안내줄·큰 눈 heard·마감 체크 카드 (v0.6.1: KS X 1001 한글 2,350자 + ASCII) */
LV_FONT_DECLARE(gonibot_font_alert22);   /* 알림 배지·상세·큰 눈 답 요약 (v0.6.1: KS X 1001 한글 2,350자 + ASCII) */
LV_FONT_DECLARE(gonibot_font_date29);    /* v2.0.9: 아날로그 시계 3시 날짜창 숫자 0~9 (29px · FreeSans Regular · 검정) */
LV_FONT_DECLARE(gonibot_font_temp26);    /* v2.0.9: 아날로그 시계 좌하 온도 -14° (26px · FreeSans Regular · 숫자·-·°) */
LV_FONT_DECLARE(gonibot_font_bat12);     /* v2.0.10: 아날로그 시계 우상 배터리 % 라벨 91% · 18% · --% (12px · FreeSansBold · 숫자·%·-) */
