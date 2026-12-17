#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "driver/i2c_master.h"

/*
 * QMI8658 6축 IMU 최소 드라이버 (v0.4.0 자동 회전용)
 *
 * - 보드: Waveshare ESP32-S3-Touch-AMOLED-2.16
 *   QMI8658은 터치·AXP2101·코덱과 같은 I2C 버스(GPIO14=SCL, GPIO15=SDA)에 있고 주소는 0x6B다.
 * - BSP의 bsp_i2c_get_handle()로 받은 버스 핸들에 i2c_master_bus_add_device()로
 *   장치만 추가한다. (i2c_new_master_bus를 다시 만들지 않으므로 핸들 충돌이 없다)
 * - 레지스터/초기화 값은 Waveshare 공식 ESP-IDF 예제(04_Immersive_block)와
 *   waveshare/qmi8658 컴포넌트(2.0.2)와 같다:
 *     WHO_AM_I(0x00)=0x05, CTRL1(0x02)=0x60(주소 자동 증가),
 *     CTRL2(0x03)=(±8g << 4) | 1000Hz, CTRL7(0x08)=0x01(가속도만 켬),
 *     AX_L(0x35)부터 6바이트 little-endian int16.
 * - 가속도계를 ±8g로 설정하면 4096 LSB = 1g 라서 x/4096으로 g 단위를 얻는다.
 */

/* 공유 I2C 버스 핸들에 QMI8658 장치를 붙이고 초기화한다. */
esp_err_t qmi8658_init(i2c_master_bus_handle_t bus);

bool qmi8658_ready(void);

/* 가속도(g 단위, 1.0 ≈ 지구 중력 1g). 성공 시 ESP_OK */
esp_err_t qmi8658_read_accel(float *x, float *y, float *z);
