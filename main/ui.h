#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "status_client.h"

typedef enum {
    UI_MODE_CLOCK = 0, /* 탁상시계 + 알림 배지 (v0.4.12부터 눈 없음) */
    UI_MODE_FACE = 1,  /* 큰 눈 */
    UI_MODE_ALERT = 2, /* 마감·납품 알림 상세 */
    UI_MODE_CHECK = 3, /* v0.5.0: 퇴근 전 마감 체크 화면 */
    UI_MODE_ALARM = 4, /* v0.6.5: 알람 울림 화면 (버튼·화면 터치로 끔) */
} ui_mode_t;

/* 모든 함수는 LVGL 락을 잡은 상태에서 호출한다 */
void ui_init(void);

/* 상태: 0 = Wi-Fi 설정 필요(SoftAP), 1 = 연결 중, 2 = 연결됨 */
void ui_set_link(int state);
/* v0.5.0: 충전 표시 — charging이면 초록 빛 LV_SYMBOL_CHARGE(번개) + 초록 %, vbus만 꽂혀 있으면 LV_SYMBOL_USB(플러그표) + 하늘색 % */
void ui_set_battery(int percent, bool charging, bool vbus);
void ui_set_ip(const char *ip);
void ui_set_note(const char *note); /* 화면 하단 한 줄 (OTA 진행 등) */

/* 마감·납품 알림 스냅샷 반영 (1초 타이머에서 호출) */
void ui_set_status(const status_snapshot_t *st);

/* 시계 모드 ↔ 큰 눈 모드 ↔ 알림 상세 ↔ 마감 체크 */
void ui_set_mode(ui_mode_t mode);
ui_mode_t ui_get_mode(void);
/* LVGL 태스크 콜백(터치 체크 등)에서 무터치 복귀 타이머를 다시 시작할 때 호출 */
void ui_mark_touch(void);
const char *ui_mode_key(void); /* "clock" | "face" | "alert" | "check" */

/* ---- 다른 태스크(웹 서버 등)에서 화면을 건드릴 때 쓰는 안전한 창구 ----
 *
 * Waveshare BSP v2.0.2의 bsp_display_lock()은 esp_err_t(0=성공)를 bool로 선언해
 * 성공이 false로 보인다. 그래서 `if (bsp_display_lock(t))` 로 쓰면
 *  - 성공하면 본문을 건너뛰고 락을 잡은 채로 두어 LVGL 태스크가 영영 멈추고
 *  - 실패하면 락 없이 LVGL을 건드린다.
 * 아래 함수는 그 함정을 피해 0=성공으로 판정하고, 락을 못 잡으면 lv_async_call로
 * LVGL 태스크에 넘긴다. 실패하면 false를 돌려준다.
 */
bool ui_lock(uint32_t timeout_ms);
void ui_unlock(void);

bool ui_apply_face(int expr, int color); /* expr/color: -1이면 그대로 */
bool ui_apply_mode(int mode);

/* v0.6.3: PWR 버튼 짧은 누름 → 큰 눈·알림 상세·마감 체크 화면과 음성 상태 문구를 정리하고
 * 탁상시계로 즉시 복귀한다(예약된 ui_voice_listen_done 복귀 타이머도 무효화).
 * 이미 시계 모드이고 문구도 없으면 false. 다른 태스크에서 불러도 안전하다.
 * 음성 녹음·변환·재생 중인지는 호출 쪽(voice.c)에서 voice_is_active()로 먼저 보고 건너뛴다. */
bool ui_return_to_clock(void);
void ui_post_note(const char *note);
bool ui_redraw_all(void); /* 화면 전체를 다시 그린다 (화면 방향 바꾼 뒤) */

/* v0.4.0 음성 상태: on=true면 큰 눈 모드로 깨어나 놀란 표정 + 아래 문구(예: "듣고 있어요")를
 * 보여 주고, 그동안은 10초 무터치 복귀를 막는다. on=false면 문구를 숨기고 기쁜 표정 뒤
 * 평소처럼 10초 뒤 시계로 돌아간다. 다른 태스크(음성 태스크)에서 호출해도 된다. */
bool ui_voice_listen(bool on, const char *label);

/* v0.4.8: 음성 처리가 끝났을 때 — 결과 문구(예: "메모 저장했어요")를 hold_ms 동안 큰 눈 아래에
 * 보여 주고, 그 뒤 탁상시계 화면으로 스스로 돌아간다. label이 NULL/""이면 문구 없이 복귀만 한다. */
bool ui_voice_listen_done(const char *label, uint32_t hold_ms);

/* v0.5.0: 즉석 음성 비서 — 들은 말(작은 회색 줄)과 답변 요약(노란 큰 글씨, 여러 줄 줄바꿈)을
 * 큰 눈 아래에 보여 주고 hold_ms 뒤 탁상시계로 돌아간다. 말하는 동안 hold_ms를 크게 줘서
 * 재생이 끝날 때까지 유지하고, 재생이 끝나면 다시 이 함수를 짧은 hold_ms로 불러 복귀 예약한다. */
bool ui_voice_qa(const char *heard, const char *answer, uint32_t hold_ms);

/* v0.6.2: 소리 크기 바(OSD) — 화면 가운데에 진행 바 + "볼륨 80%"를 띄우고 VOLUME_OSD_MS(2초) 뒤
 * 스스로 숨긴다. 시계·큰 눈·알림·마감 체크 어느 모드에서 불러도 맨 위에 뜬다(회전도 그대로 적용).
 * 물리 버튼 태스크 같은 다른 태스크에서 불러도 안전하다. */
bool ui_show_volume_osd(int vol);

/* v0.6.5: 알람 울림 화면 — 큰 시각(hhmm "09:50") + 설명(desc "오전 9시 50분 알람") + "버튼이나 화면을 누르면 꺼져요".
 * 화면을 누르면 alarm_ring_stop()을 부르고 탁상시계로 돌아간다. 음성 태스크에서 불러도 안전하다. */
bool ui_show_alarm(const char *hhmm, const char *desc);

/* v0.6.6: SD카드 배경 이미지(/sdcard/bg/wallpaper.bin)를 탁상시계 뒤에 적용하거나
 *  꺼서 기존 검은 시계 화면으로 되돌린다. 다른 태스크(웹·부팅)에서 불러도 안전하다. */
bool ui_wallpaper_refresh(void);

/* v0.9.7: 눈 테마 3종(EMO 기본 · 미니 · 오렌지) — LVGL 락/비동기로 즉시 반영(NVS 저장 포함).
 *  큰 눈 모드가 아니면 큰 눈 화면으로 전환해 바로 보여 준다. */
bool ui_apply_eye_theme(int theme);

/* v0.9.7: 자동 야간 밝기 낮춤 — 밤 23:00~07:00에는 백라이트를 18%(눈부시지 않게, 0% 금지)로,
 *  아침 7시가 되면 100%로 되돌린다. 설정은 NVS "night_mode"(없으면 ON).
 *  시각 동기화(timesync_synced)가 안 됐으면 낮 밝기(100%)를 그대로 유지한다. */
bool ui_night_mode_get(void);
bool ui_night_mode_set(bool on);  /* NVS 저장 + 즉시 반영 */
void ui_night_mode_tick(void);    /* main.c 1초 타이머가 호출 */
bool ui_night_active(void);       /* 지금 야간 밝기로 낮춰져 있는지 */
int ui_night_brightness(void);    /* 현재 적용된 백라이트 % (진단·웹 표시용) */
