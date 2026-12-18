/* AXP2101 전원 관리 IC: 배터리 잔량/전압 읽기 + 충전 설정 (BSP I2C 버스 공유) */
#include "power.h"

#include "esp_log.h"
#include "driver/i2c_master.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "power";

#define AXP2101_ADDR        0x34
#define REG_STATUS1         0x00
#define REG_STATUS2         0x01
#define REG_INPUT_CUR_LIMIT 0x16 /* v0.6.0: Input current limit control */
#define REG_MODULE_EN       0x18 /* v0.6.0: Charger, fuel gauge, watchdog on/off control */
#define REG_ADC_CH_CTRL     0x30
#define REG_VBAT_H          0x34
#define REG_VBAT_L          0x35
#define REG_ICC_CHG_SET     0x62 /* v0.6.0: ICC charger constant current setting */
#define REG_BAT_DET_CTRL    0x68
#define REG_BAT_PERCENT     0xA4

/* v0.6.3: PWR 버튼 짧은 누름 감지 — AXP2101 데이터시트 V1.4 6.13.2.44 REG 49 (IRQ Status 1 = INTSTS2)
 *  bit3 POWERON Short PRESS IRQ (RW1C: 1을 쓰면 지워짐, System Reset 기본 0)
 *  짧은 누름 기준은 REG 0x27[5:4] IRQLEVEL (기본 01b = 1.5s). 길게 누르기 전원 꺼짐은
 *  REG 0x27[3:2] OFFLEVEL (기본 01b = 6s)로 AXP2101이 알아서 처리하므로 여기서는 손대지 않는다.
 *  INTEN2(0x41) bit3 ponsp_irq_en도 System Reset 기본 1b라 켜 두지 않아도 상태 비트가 선다. */
#define REG_INTSTS2         0x49
#define INTSTS2_PKEY_SHORT  0x08 /* bit3 */

/* v0.6.0 — AXP2101 충전 설정 (AXP2101 데이터시트 V1.4 8.2절 레지스터 설명 기준)
 *
 * 1) REG 0x16  iin_lim  [2:0] RW (POR 기본 001b = 500mA, [7:3] reserved RO)
 *      000: 100mA · 001: 500mA · 010: 900mA · 011: 1000mA · 100: 1500mA · 101: 2000mA (110·111 reserved)
 *      → 011b (1000mA). 기본 500mA는 시스템 전류와 충전 전류가 입력 한도에 함께 묶여 느리다.
 *        1500mA(100b)도 가능하지만 PC USB 2.0 포트(500mA)에서도 무리하지 않는 1000mA로 잡는다.
 *
 * 2) REG 0x62  icchg_cfg [4:0] RW ([7:5] reserved RO)
 *      N≤8: 25×N mA · N>8: 200+100×(N-8) mA
 *      01011(11)=500mA · 01100(12)=600mA · 01101(13)=700mA · 01110(14)=800mA · 10000(16)=1000mA
 *      → 01110b (800mA). 동봉 배터리는 3.7V 1000mAh라 0.8C로 리튬이온 통상 허용 범위(≤1C) 안이다.
 *        (기본값은 EFUSE로 결정되며 표 7-1의 1.024A는 목록에 없는 값이고, 보드에서는 더 낮게 물려 있다)
 *
 * 3) REG 0x18  module_en  bit1 chg_en (Cell battery charge enable, System Reset 기본 1b)
 *      bit3 gauge_en(기본 1) · bit2 btn_chg_en(기본 0) · bit1 chg_en · bit0 watchdog_en(기본 0)
 *      → bit1이 0이면 VBUS·소스 감지가 정상이어도 충전을 시작하지 않으므로, 꺼져 있으면 켜 준다.
 *        다른 비트는 건드리지 않는다. */
#define IN_LIM_1000MA       0x03 /* 011b */
#define MODULE_EN_CHG_EN    0x02 /* bit1 */
#define ICC_800MA           0x0E /* 01110b */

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

    /* v0.6.0: 충전 전류 상향 — 입력 한도 1000mA · 정전류 충전 800mA · 충전 활성 확인 */
    {
        uint8_t in_before = 0, in_after = 0;
        uint8_t icc_before = 0, icc_after = 0;
        uint8_t mod_before = 0, mod_after = 0;

        if (axp_read(REG_INPUT_CUR_LIMIT, &in_before) == ESP_OK) {
            /* [2:0]만 쓴다(7:3은 reserved RO) */
            axp_write(REG_INPUT_CUR_LIMIT, (uint8_t)((in_before & 0xF8) | IN_LIM_1000MA));
            axp_read(REG_INPUT_CUR_LIMIT, &in_after);
        }

        if (axp_read(REG_ICC_CHG_SET, &icc_before) == ESP_OK) {
            /* [4:0]만 바꾸고 [7:5] reserved 비트는 그대로 둔다 */
            axp_write(REG_ICC_CHG_SET, (uint8_t)((icc_before & 0xE0) | ICC_800MA));
            axp_read(REG_ICC_CHG_SET, &icc_after);
        }

        if (axp_read(REG_MODULE_EN, &mod_before) == ESP_OK) {
            if ((mod_before & MODULE_EN_CHG_EN) == 0) {
                axp_write(REG_MODULE_EN, (uint8_t)(mod_before | MODULE_EN_CHG_EN));
            }
            axp_read(REG_MODULE_EN, &mod_after);
        }

        ESP_LOGI(TAG, "AXP2101 충전 설정: 0x16 입력한도 0x%02X→0x%02X (1000mA), "
                      "0x62 충전전류 0x%02X→0x%02X (800mA), 0x18 chg_en=%d→%d",
                 (unsigned)in_before, (unsigned)in_after, (unsigned)icc_before, (unsigned)icc_after,
                 (mod_before & MODULE_EN_CHG_EN) ? 1 : 0, (mod_after & MODULE_EN_CHG_EN) ? 1 : 0);
    }

    ESP_LOGI(TAG, "AXP2101 준비 완료 (0x%02X)", AXP2101_ADDR);
    return ESP_OK;
}

/* v0.6.3: PWR(Key1) 짧은 누름 플래그만 읽어 지운다. 다른 IRQ 비트는 건드리지 않는다(RW1C라 0 쓰기는 유지). */
bool power_pwr_short_press_take(void)
{
    uint8_t v = 0;
    if (axp_read(REG_INTSTS2, &v) != ESP_OK) {
        return false;
    }
    if ((v & INTSTS2_PKEY_SHORT) == 0) {
        return false;
    }
    axp_write(REG_INTSTS2, INTSTS2_PKEY_SHORT); /* RW1C: bit3만 1 */
    return true;
}

void power_pwr_short_press_clear(void)
{
    axp_write(REG_INTSTS2, INTSTS2_PKEY_SHORT);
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
