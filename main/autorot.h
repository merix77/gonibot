#pragma once

#include <stdbool.h>

/*
 * QMI8658 가속도 기반 자동 화면 회전 (v0.4.0, v0.4.1 축 보정)
 *
 * - 200ms마다 가속도를 읽어 중력 방향으로 0°/90°/180°/270°를 판단한다.
 * - 새 방향이 600ms 이상 계속될 때만 screen_rot_set_auto()로 전환한다.
 * - 기기가 거의 평평하면(|x|,|y| < 0.35g) 현재 방향을 그대로 유지한다.
 *
 * 축 매핑 (v0.4.7 — v0.4.5 실기기 /api/status 실측값으로 다시 맞춤):
 *   버튼 3개를 위로 세운 정방향에서 imu_ax = -0.055g, imu_ay = +1.012g, imu_az = -0.059g 였다.
 *   즉 중력이 센서 +Y 쪽에 실린다(+Y = 화면 아래). v0.4.1~v0.4.6은 정방향을 ax=±1g로 판단해서
 *   회전이 90° 어긋나 있었다(정방향인데 90°, 거꾸로인데 270°).
 *     ay > +0.6g → 0°   (정방향, 버튼 3개 위)
 *     ay < -0.6g → 180° (거꾸로, 버튼 3개 아래)
 *     ax < -0.6g → 90°  (본체를 반시계 90° — 중력이 패널 -X)
 *     ax > +0.6g → 270° (본체를 시계 90° — 중력이 패널 +X)
 *   90°↔270°가 반대로 보이면 screen_rot_swap_set()(웹 [90°↔270° 바꾸기])으로 뒤집을 수 있다.
 */

/* 부팅 후 한 번 호출 (bsp_display_start 이후, LVGL 락 밖). IMU 초기화 + 태스크 시작 */
void autorot_start(void);

/* IMU(QMI8658) 초기화에 성공했는지 */
bool autorot_available(void);

/* 마지막 가속도(g 단위, 1.0 ≈ 지구 중력 1g). /api/status 디버깅용.
 * 아직 한 번도 읽지 못했으면 false */
bool autorot_get_accel(float *ax, float *ay, float *az);
