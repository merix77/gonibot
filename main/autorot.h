#pragma once

#include <stdbool.h>

/*
 * QMI8658 가속도 기반 자동 화면 회전 (v0.4.0, v0.4.1 축 보정)
 *
 * - 200ms마다 가속도를 읽어 중력 방향으로 0°/90°/180°/270°를 판단한다.
 * - 새 방향이 600ms 이상 계속될 때만 screen_rot_set_auto()로 전환한다.
 * - 기기가 거의 평평하면(|x|,|y| < 0.35g) 현재 방향을 그대로 유지한다.
 *
 * 축 매핑 (v0.4.1 — 실기기 실측으로 고침):
 *   스피커를 위로 세운 정방향에서 ax ≈ -1.0g, 평평하게 눕히면 az ≈ +1.0g 로 측정됐다.
 *   즉 센서 +X는 본체 아래쪽, +Z는 화면 바깥이고 +Y는 본체 오른쪽이다.
 *     ax < -0.6g → 0°   (정방향, 스피커 위)
 *     ax > +0.6g → 180° (거꾸로, 충전할 때처럼 스피커 아래)
 *     ay > +0.6g → 90°  (본체를 반시계 90°, 스피커 왼쪽)
 *     ay < -0.6g → 270° (본체를 시계 90°, 스피커 오른쪽)
 *   v0.4.0은 Waveshare Arduino 예제(05_LVGL_Widgets)의 +Y=0° 매핑을 그대로 옮겼는데,
 *   그 예제는 MADCTL(0xA0)로 패널 스캔 방향을 90° 돌려 쓰기 때문에 이 펌웨어(패널 0° = 스피커 위)와
 *   기준이 90° 어긋나 있었다. 90°↔270°가 반대로 보이면 screen_rot_swap_set()으로 뒤집을 수 있다.
 */

/* 부팅 후 한 번 호출 (bsp_display_start 이후, LVGL 락 밖). IMU 초기화 + 태스크 시작 */
void autorot_start(void);

/* IMU(QMI8658) 초기화에 성공했는지 */
bool autorot_available(void);

/* 마지막 가속도(g 단위, 1.0 ≈ 지구 중력 1g). /api/status 디버깅용.
 * 아직 한 번도 읽지 못했으면 false */
bool autorot_get_accel(float *ax, float *ay, float *az);
