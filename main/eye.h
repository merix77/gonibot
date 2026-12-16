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

bool eye_init(lv_obj_t *parent);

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
