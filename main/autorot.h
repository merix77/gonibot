#pragma once

#include <stdbool.h>

/*
 * QMI8658 가속도 기반 자동 화면 회전 (v0.4.0)
 *
 * - 200ms마다 가속도를 읽어 중력 방향으로 0°/90°/180°/270°를 판단한다.
 * - 새 방향이 600ms 이상 계속될 때만 screen_rot_set_auto()로 전환한다.
 * - 기기가 거의 평평하면(|x|,|y| < 0.35g) 현재 방향을 그대로 유지한다.
 * - 방향 매핑은 Waveshare 공식 05_LVGL_Widgets 예제(QMI8658)를 이 펌웨어의
 *   소프트웨어 회전 번호(screen_rot.c)로 옮긴 것이다:
 *     +Y (0.6g 이상) → 0°,  -Y → 180°,  +X → 90°,  -X → 270°
 *   (LVGL의 ROTATION_90/270은 screen_rot의 270/90과 각각 같다)
 */

/* 부팅 후 한 번 호출 (bsp_display_start 이후, LVGL 락 밖). IMU 초기화 + 태스크 시작 */
void autorot_start(void);

/* IMU(QMI8658) 초기화에 성공했는지 */
bool autorot_available(void);
