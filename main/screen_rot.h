#pragma once

#include <stdbool.h>

#include "lvgl.h"

/*
 * 화면 방향 0° / 90° / 180° / 270° (v0.3.0)
 *
 * 이 보드의 AMOLED 컨트롤러 CO5300은 MADCTL에 좌우·상하 뒤집기(MX/MY)만 있고
 * 행·열 맞바꿈(MV)이 없다. 즉 하드웨어만으로 90°/270° 회전은 불가능하고,
 * Waveshare BSP의 bsp_display_rotation_set()도 MADCTL만 바꿀 뿐
 * 터치(CST9220) 좌표는 회전시켜 주지 않는다. (bsp_display_rotate()는 선언만 있고 구현 없음)
 * esp_lv_adapter도 ESP_LV_ADAPTER_PANEL_IF_OTHER(QSPI CO5300)에서는 회전을 적용하지 않는다.
 *
 * 그래서 펌웨어에서 소프트웨어로 처리한다:
 *   1) LVGL flush 콜백을 감싸서, 그려진 픽셀 영역을 회전·이동해 패널로 보낸다.
 *   2) 터치 read 콜백을 감싸서, 터치 좌표를 화면 회전의 역변환으로 되돌린다.
 * 두 변환은 서로 정확히 역함수라서, 어느 버튼을 눌러도 "보이는 곳 = 눌리는 곳"이 맞는다.
 * (90°/270° 의 회전 방향은 기기에서 90°/270° 버튼을 바꿔 가며 원하는 방향을 고르면 된다)
 *
 * 설정 값은 NVS(키 "rot")에 저장되어 부팅 후에도 유지된다. 0°는 v0.2.0과 완전히 같다.
 */

/* bsp_display_start() 직후, LVGL 락을 잡은 상태에서 한 번 호출 */
void screen_rot_init(lv_display_t *disp);

/* 0 / 90 / 180 / 270 중 하나로 설정 (NVS 저장 + 화면 전체 다시 그리기).
 * 수동 설정이므로 자동 회전은 OFF로 저장된다 (v0.4.0).
 * 다른 태스크(웹 서버)에서 호출해도 된다. */
bool screen_rot_set(int deg);

int screen_rot_get(void);

/* ---- v0.4.0 자동 회전 (QMI8658) ----
 * auto_rot 값은 NVS("auto_rot")에 저장되고 기본값은 ON이다.
 * 자동 회전 태스크는 screen_rot_set_auto()로 방향만 바꾼다 (NVS에 방향을 쓰지 않아
 * 기기를 돌릴 때마다 플래시에 쓰지 않는다). */
bool screen_rot_auto_get(void);          /* 자동 회전 설정 (기본 true) */
bool screen_rot_auto_set(bool on);       /* 저장 + 설정 */
bool screen_rot_set_auto(int deg);       /* 자동 전환: NVS 저장 없이 적용 */

/* ---- v0.4.1 자동 회전 축·장착 방향 보정 ----
 * 센서 축은 실측(스피커 위 정방향에서 ax ≈ -1.0g, 눌혔을 때 az ≈ +1.0g)에 맞춰
 * autorot.c의 classify에 반영했다. 보드를 돌렸을 때 90°/270°가 반대로 보이면
 * 웹 [자동 회전 좌우 반전] 버튼(/api/autorot?swap=1)으로 90°↔270°만 바꿀 수 있다.
 * 값은 NVS("rot_swap")에 저장되고 기본값은 OFF다. */
bool screen_rot_swap_get(void);
bool screen_rot_swap_set(bool on);
