/* QMI8658 6축 IMU 최소 드라이버 — 가속도만 사용 (자동 화면 회전) */
#include "qmi8658.h"

#include <stdint.h>

#include "esp_log.h"

#include "app_config.h"

static const char *TAG = "qmi8658";

#define REG_WHO_AM_I 0x00
#define REG_CTRL1    0x02
#define REG_CTRL2    0x03
#define REG_CTRL7    0x08
#define REG_AX_L     0x35

#define CTRL1_ADDR_AUTO_INC 0x60 /* 비트6=주소 자동 증가 + 비트5 */
#define CTRL2_8G_1000HZ     0x23 /* [6:4]=±8g(010), [3:0]=1000Hz(0011) */
#define CTRL7_ACCEL_ON      0x01 /* 가속도계만 켬 (자이로 끔 → 전력 절약) */
#define ACCEL_LSB_PER_G     4096.0f

static i2c_master_dev_handle_t s_dev = NULL;
static bool s_ready = false;

static esp_err_t write_reg(uint8_t reg, uint8_t val)
{
    const uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *out, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, out, len, 100);
}

esp_err_t qmi8658_init(i2c_master_bus_handle_t bus)
{
    if (s_ready) {
        return ESP_OK;
    }
    if (bus == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = IMU_I2C_ADDR,
        .scl_speed_hz = 400000,
        .scl_wait_us = 0,
        .flags = {.disable_ack_check = 0},
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &s_dev);
    if (err != ESP_OK || s_dev == NULL) {
        ESP_LOGW(TAG, "QMI8658 I2C 장치 추가 실패: %s", esp_err_to_name(err));
        s_dev = NULL;
        return (err != ESP_OK) ? err : ESP_FAIL;
    }

    uint8_t who = 0;
    err = read_regs(REG_WHO_AM_I, &who, 1);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "QMI8658 응답 없음 (0x%02X): %s", IMU_I2C_ADDR, esp_err_to_name(err));
        s_dev = NULL;
        return err;
    }
    if (who != IMU_WHO_AM_I) {
        ESP_LOGW(TAG, "QMI8658 WHO_AM_I 불일치: 0x%02X (기대 0x%02X)", who, IMU_WHO_AM_I);
        s_dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    if ((err = write_reg(REG_CTRL1, CTRL1_ADDR_AUTO_INC)) != ESP_OK ||
        (err = write_reg(REG_CTRL2, CTRL2_8G_1000HZ)) != ESP_OK ||
        (err = write_reg(REG_CTRL7, CTRL7_ACCEL_ON)) != ESP_OK) {
        ESP_LOGW(TAG, "QMI8658 설정 실패: %s", esp_err_to_name(err));
        s_dev = NULL;
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "QMI8658 초기화 완료 (0x%02X, ±8g/1000Hz, 가속도만)", IMU_I2C_ADDR);
    return ESP_OK;
}

bool qmi8658_ready(void)
{
    return s_ready;
}

esp_err_t qmi8658_read_accel(float *x, float *y, float *z)
{
    if (!s_ready || s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (x == NULL || y == NULL || z == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t raw[6];
    const esp_err_t err = read_regs(REG_AX_L, raw, sizeof(raw));
    if (err != ESP_OK) {
        return err;
    }
    const int16_t ax = (int16_t)((raw[1] << 8) | raw[0]);
    const int16_t ay = (int16_t)((raw[3] << 8) | raw[2]);
    const int16_t az = (int16_t)((raw[5] << 8) | raw[4]);
    *x = (float)ax / ACCEL_LSB_PER_G;
    *y = (float)ay / ACCEL_LSB_PER_G;
    *z = (float)az / ACCEL_LSB_PER_G;
    return ESP_OK;
}
