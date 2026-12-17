#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/*
 * 화면 방향 0° / 90° / 180° / 270°  (v0.4.2 전체 프레임 방식)
 *
 * 이 보드의 AMOLED 컨트롤러 CO5300(QSPI)은 esp_lv_adapter가 회전을 적용하지 않는
 * 인터페이스(ESP_LV_ADAPTER_PANEL_IF_OTHER)이고, BSP의 bsp_display_rotation_set()도
 * MADCTL만 바꿀 뿐 터치 좌표를 돌려 주지 않는다. 그래서 회전은 펌웨어가 맡는다.
 *
 * v0.4.0~v0.4.1은 flush 콜백에서 "바뀐 조각"만 회전해 패널에 보냈다. 그 방식은
 * 어댑터가 flush 안에서 LVGL 드로우 버퍼를 행 압축하고 RGB565 바이트를 뒤집는
 * 단계와 충돌해서, 조각 경계에 줄무늬·이전 화면 잔상이 남았다.
 *
 * v0.4.2는 조각을 돌리지 않는다.
 *   1) LVGL이 그린 조각을 논리 좌표 그대로 전체 프레임 버퍼(PSRAM 480×480×2)에 모으고
 *   2) 프레임의 마지막 조각에서 한 번만 회전하고
 *   3) 패널 전체를 한 창으로 내려보낸다.
 * 어댑터의 준비 단계(행 압축·바이트 스왑)는 LVGL 버퍼에 대해 정상 동작하고,
 * 우리는 완성된 "패널 순서 조각"만 복사한다. stride·버퍼 소유권을 건드리지 않으며,
 * 전송 완료(ISR → flush_ready)도 어댑터 것을 그대로 쓴다.
 *
 * 터치 read 콜백은 화면 회전의 역변환이라 "보이는 곳 = 눌리는 곳"이 항상 맞는다.
 * 설정 값은 NVS("rot"/"auto_rot"/"rot_swap")에 저장되어 부팅 후에도 유지된다.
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

/* v0.4.2 진단용: 지금까지 패널로 내보낸 전체 프레임 수 (/api/status) */
uint32_t screen_rot_frames(void);
