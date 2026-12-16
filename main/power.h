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
