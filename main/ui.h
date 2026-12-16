#pragma once

#include <stdbool.h>

/* 모든 함수는 LVGL 락(bsp_display_lock)을 잡은 상태에서 호출한다 */
void ui_init(void);

/* state: 0 = Wi-Fi 설정 필요(SoftAP), 1 = 연결 중, 2 = 연결됨 */
void ui_set_link(int state);
void ui_set_battery(int percent, bool charging);
void ui_set_ip(const char *ip);
void ui_set_note(const char *note); /* 하단 한 줄 (OTA 진행 등) */
