#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

typedef enum {
    EYE_EXPR_NEUTRAL = 0,
    EYE_EXPR_HAPPY,
    EYE_EXPR_SURPRISED,
    EYE_EXPR_WINK,
    EYE_EXPR_SLEEPY,
} eye_expr_t;

/* 큰 눈 (전체 화면 모드)을 parent 안에 만든다 */
bool eye_init(lv_obj_t *parent);

/* 작은 눈 (작은 시계 모드용, 반지름 15px 안팎).
 * v0.4.12: 시계 화면에서 작은 눈을 빼고 시계를 키우면서 호출하는 곳이 없다.
 * 다시 쓰려면 ui_init에서 eye_mini_init(s_clock)을 부르면 된다. */
bool eye_mini_init(lv_obj_t *parent);

/* 큰 눈을 다시 뜨는 애니메이션부터 시작한다 (시계 → 큰 눈 전환 시) */
void eye_wake(void);

void eye_set_expression(eye_expr_t expr, uint32_t hold_ms);
eye_expr_t eye_get_expression(void);
void eye_react(void);              /* 터치 시 랜덤 표정 */

void eye_set_color(int index);
int eye_get_color(void);

const char *eye_expr_key(eye_expr_t e);
int eye_expr_from_key(const char *key);
const char *eye_color_key(int index);
int eye_color_from_key(const char *key);
int eye_color_count(void);

/* v0.9.7: 눈 테마 3종 — EMO(기본·시안 LED 둥근 사각) / 미니(민트 LED 세로형) / 오렌지(클래식 발광 스프라이트)
 *  gonibot-wave 미리보기의 drawEmoTheme·drawMiniTheme 비율·색을 LVGL 네이티브 도형으로 그린다.
 *  선택값은 NVS("eye_theme")에 저장되고 웹 gonibot.local에서 고른다. */
typedef enum {
    EYE_THEME_EMO = 0,
    EYE_THEME_MINI = 1,
    EYE_THEME_ORANGE = 2,
    EYE_THEME_COUNT = 3,
} eye_theme_t;

bool eye_set_theme(int theme);      /* NVS 저장 + 즉시 반영 (0=EMO, 1=미니, 2=오렌지) */
int eye_get_theme(void);            /* 현재 테마 (eye_theme_t) */
bool eye_theme_apply(int theme);    /* NVS 저장 없이 즉시 반영 (부팅 복원용) */
const char *eye_theme_key(int theme);     /* "emo" | "mini" | "orange" */
int eye_theme_from_key(const char *key);  /* 모르는 값이면 -1 */
int eye_theme_count(void);
