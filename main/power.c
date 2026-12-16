/* AXP2101 전원 관리 IC: 배터리 잔량/전압 읽기 (BSP I2C 버스 공유) */
#include "power.h"

#include "esp_log.h"
#include "driver/i2c_master.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "power";

#define AXP2101_ADDR        0x34
#define REG_STATUS1         0x00
#define REG_STATUS2         0x01
#define REG_ADC_CH_CTRL     0x30
#define REG_VBAT_H          0x34
#define REG_VBAT_L          0x35
#define REG_BAT_DET_CTRL    0x68
#define REG_BAT_PERCENT     0xA4

static i2c_master_dev_handle_t s_dev = NULL;

static esp_err_t axp_read(uint8_t reg, uint8_t *val)
{
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 100);
}

static esp_err_t axp_write(uint8_t reg, uint8_t val)
{
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
}

esp_err_t power_init(void)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) {
        ESP_LOGW(TAG, "I2C 버스를 얻지 못했습니다");
        return ESP_FAIL;
    }

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP2101_ADDR,
        .scl_speed_hz = 400000,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 등록 실패: %s", esp_err_to_name(err));
        s_dev = NULL;
        return err;
    }

    /* 배터리 전압 ADC와 배터리 감지 활성화 (되면 좋고, 실패해도 동작) */
    uint8_t v = 0;
    if (axp_read(REG_ADC_CH_CTRL, &v) == ESP_OK && (v & 0x01) == 0) {
        axp_write(REG_ADC_CH_CTRL, v | 0x01);
    }
    if (axp_read(REG_BAT_DET_CTRL, &v) == ESP_OK && (v & 0x01) == 0) {
        axp_write(REG_BAT_DET_CTRL, v | 0x01);
    }

    ESP_LOGI(TAG, "AXP2101 준비 완료 (0x%02X)", AXP2101_ADDR);
    return ESP_OK;
}

/* 전압 -> 잔량 근사 (리튬이온 방전 곡선) */
static int percent_from_mv(int mv)
{
    static const struct {
        int mv;
        int pct;
    } curve[] = {
        {4200, 100}, {4090, 95}, {4010, 88}, {3950, 80}, {3900, 72},
        {3850, 64},  {3800, 56}, {3760, 48}, {3730, 40}, {3700, 32},
        {3660, 24},  {3600, 16}, {3500, 8},  {3400, 3},  {3200, 0},
    };
    const int n = sizeof(curve) / sizeof(curve[0]);
    if (mv >= curve[0].mv) {
        return 100;
    }
    for (int i = 1; i < n; i++) {
        if (mv >= curve[i].mv) {
            int hi_mv = curve[i - 1].mv, hi_pct = curve[i - 1].pct;
            int lo_mv = curve[i].mv, lo_pct = curve[i].pct;
            return lo_pct + (mv - lo_mv) * (hi_pct - lo_pct) / (hi_mv - lo_mv);
        }
    }
    return 0;
}

esp_err_t power_read(power_info_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    out->percent = -1;
    out->millivolt = 0;
    out->present = false;
    out->charging = false;
    out->vbus = false;

    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t status1 = 0, status2 = 0;
    if (axp_read(REG_STATUS1, &status1) != ESP_OK) {
        return ESP_FAIL;
    }
    axp_read(REG_STATUS2, &status2);

    out->present = (status1 & 0x08) != 0;
    /* STATUS2 [6:5] = 충전 상태 (01: 충전 중, 02: 방전, 00: 대기) */
    const uint8_t chg = (uint8_t)((status2 >> 5) & 0x03);
    out->charging = (chg == 0x01);
    /* VBUS: STATUS2 bit3 == 0 이고 STATUS1 bit5(VBUS good) */
    out->vbus = ((status2 & 0x08) == 0) && ((status1 & 0x20) != 0);

    if (!out->present) {
        return ESP_OK;
    }

    uint8_t pct = 0;
    if (axp_read(REG_BAT_PERCENT, &pct) == ESP_OK && pct <= 100) {
        out->percent = pct;
    }

    uint8_t h = 0, l = 0;
    if (axp_read(REG_VBAT_H, &h) == ESP_OK && axp_read(REG_VBAT_L, &l) == ESP_OK) {
        out->millivolt = ((h & 0x1F) << 8) | l;
    }

    if (out->percent <= 0 && out->millivolt > 3000) {
        out->percent = percent_from_mv(out->millivolt);
    }
    if (out->percent > 100) {
        out->percent = 100;
    }
    return ESP_OK;
}
