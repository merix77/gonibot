#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    int percent;      /* 0~100, 배터리 없으면 -1 */
    int millivolt;    /* 배터리 전압 (mV), 모르면 0 */
    bool present;     /* 배터리 장착 여부 */
    bool charging;    /* 충전 중 여부 */
    bool vbus;        /* USB 전원 연결 여부 */
} power_info_t;

esp_err_t power_init(void);
esp_err_t power_read(power_info_t *out);

/* v0.6.3: PWR(Key1) 버튼 짧은 누름 감지 — AXP2101 INTSTS2(0x49) bit3(PKEY Short Press IRQ, RW1C)를
 *  읽어 켜져 있으면 그 비트만 1로 지우고 true를 돌려준다.
 *  AXP2101의 길게 누르기 전원 꺼짐(OFFLEVEL 기본 6s, REG 0x27/0x22)은 건드리지 않는다. */
bool power_pwr_short_press_take(void);
/* 부팅 때 남아 있을 수 있는 PKEY Short Press 플래그(bit3)만 지운다 */
void power_pwr_short_press_clear(void);
