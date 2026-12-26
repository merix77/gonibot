#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * v2.0.0 화면 UI — 탁상시계 한 화면 + 오버레이(알림 팝업 / 무드등 / 볼륨 OSD)
 *  - 큰 눈(eye)·알림 상세(alerts)·마감 체크(closing)·알람(alarm) 화면 제거
 *  - 밝기: 평소(day_bright, 기본 100%) · 자동 야간(23~07시 18%) · 수면 중(sleep_bright, 기본 5% · v2.0.11 1~100%)
 *          · #8 큰 움직임 피크 → 5초 30% · 팝업/부스트 중 최소 30% · 수면 중/아침 조작 10초 기본 밝기(최소 70%)
 *          · v2.0.11: #2 무드등은 csi_motion 에서 더 이상 켜지지 않는다
 *  - 다른 태스크에서 부르는 함수는 모두 안전(뮤텍스/플래그 → LVGL 타이머가 처리, LVGL 직접 호출 금지)
 */

void ui_init(void);

/* 상태: 0 = Wi-Fi 설정 필요(SoftAP), 1 = 연결 중, 2 = 연결됨 */
void ui_set_link(int state);
void ui_set_battery(int percent, bool charging, bool vbus);
/* v2.0.10: 마지막 배터리 잔량(0~100, 모르면 -1) — 아날로그 시계 우상 배터리 아이콘·% 라벨이 읽는다 */
int ui_battery_percent(void);
/* v2.0.11: 마지막 충전 중·USB 전원(vbus) 캐시 — ui_set_battery 가 채우고 아날로그 HUD 가 읽는다 (추가 I2C 없음) */
bool ui_battery_charging(void);
bool ui_battery_vbus(void);
void ui_set_ip(const char *ip);
void ui_set_note(const char *note);

/* LVGL 락 (BSP bsp_display_lock은 esp_err_t(0=성공)를 bool로 선언한 함정이 있어 == 0 으로 판정) */
bool ui_lock(uint32_t timeout_ms);
void ui_unlock(void);
bool ui_redraw_all(void);

/* v2.0.9: 상단 상태줄(연결·SD·버전·배터리) 표시 여부 — 아날로그 시계 모드에서는 숨긴다(4코너 아이콘이 대신).
 * LVGL 락을 잡은 상태에서 부른다. */
void ui_status_bar_visible(bool vis);

/* 소리 크기 바(OSD) 2초 */
bool ui_show_volume_osd(int vol);

/* 임시 안내 문구 (다른 태스크에서 불러도 안전) */
void ui_post_note(const char *note);
void ui_post_note_ms(const char *note, uint32_t ms);

/* ---------- 수면·무드등·밝기 ---------- */
bool ui_set_sleeping(bool sleeping);
bool ui_sleeping(void);
/* #2 수면 중 움직임: 주황빛 무드등 10% (on=true면 60초 유지, on=false로 끔) */
void ui_sleep_motion_lamp(bool on);
/* #8 큰 움직임 피크: ms 동안 최소 30% 밝기 */
void ui_wake_boost_pulse(uint32_t ms);
/* v2.0.11: 수면 중/아침 화면 터치·옆 버튼 입력 → ms(0이면 TOUCH_BOOST_MS=10초) 동안 기본 밝기(최소 70%) 부스트 */
void ui_touch_boost(uint32_t ms);
/* 기상 후 시계 하단에 수면 요약 표시 */
void ui_show_sleep_summary(const char *text, uint32_t ms);

void ui_night_mode_tick(void);
bool ui_night_mode_get(void);
bool ui_night_mode_set(bool on);
int ui_day_bright_get(void);
bool ui_day_bright_set(int pct);
int ui_sleep_bright_get(void);
bool ui_sleep_bright_set(int pct);
int ui_brightness_current(void);

/* ---------- 팝업 (ntfy 알림·귀가 환영) ---------- */
void ui_show_popup(const char *title, const char *body, uint32_t ms);
void ui_popup_dismiss(void);
bool ui_popup_active(void);
