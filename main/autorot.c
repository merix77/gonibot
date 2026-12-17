/* QMI8658 가속도 기반 자동 화면 회전 태스크 (v0.4.0, v0.4.1 축 보정) */
#include "autorot.h"

#include <math.h>
#include <stdint.h>

#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "qmi8658.h"
#include "screen_rot.h"

static const char *TAG = "autorot";

static bool s_imu_ok = false;
static TaskHandle_t s_task = NULL;

/* /api/status 에서 축을 확인할 수 있게 마지막 가속도를 남긴다 (g 단위) */
static volatile float s_ax = 0.0f;
static volatile float s_ay = 0.0f;
static volatile float s_az = 0.0f;
static volatile bool s_accel_valid = false;

/* 중력 방향 → 화면 방향(도). 판단 불가(평평하거나 대각선)면 -1
 *
 * v0.4.1 실측 기준 (보드: Waveshare ESP32-S3-Touch-AMOLED-2.16):
 *   - 스피커 구멍을 위로 세운 정방향에서 ax ≈ -1.0g  → 센서 +X가 본체 아래쪽
 *     (v0.4.0은 이 값을 270°로 읽어 정방향에서 화면이 반시계로 누웠다)
 *   - 평평하게 눕히면 az ≈ +1.0g → 센서 +Z가 화면 바깥 → 오른손 좌표계에서 +Y가 본체 오른쪽
 *   - 본체를 반시계 90°(스피커가 왼쪽) 돌리면 중력이 +Y → screen_rot 90°가 정면
 *     (90°는 패널 윗변이 오른쪽으로 가는 회전 = 본체를 반시계 90° 돌렸을 때 정면)
 *   - 본체를 시계 90°(스피커가 오른쪽) 돌리면 중력이 -Y → 270°
 */
static int classify(float ax, float ay)
{
    if (fabsf(ax) >= fabsf(ay)) {
        if (ax < -AUTOROT_ENTER_G) {
            return 0; /* 정방향 (스피커 위) */
        }
        if (ax > AUTOROT_ENTER_G) {
            return 180; /* 거꾸로 (스피커 아래) */
        }
    } else {
        if (ay > AUTOROT_ENTER_G) {
            return 90; /* 본체를 반시계 90° (스피커 왼쪽) */
        }
        if (ay < -AUTOROT_ENTER_G) {
            return 270; /* 본체를 시계 90° (스피커 오른쪽) */
        }
    }
    return -1;
}

/* 기기별 장착 방향이 달라 90°/270°가 반대로 보일 때 쓰는 보정 */
static int apply_swap(int deg)
{
    if (!screen_rot_swap_get()) {
        return deg;
    }
    if (deg == 90) {
        return 270;
    }
    if (deg == 270) {
        return 90;
    }
    return deg;
}

static void autorot_task(void *arg)
{
    (void)arg;
    int pending = -1;
    int64_t pending_since = 0;

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(AUTOROT_PERIOD_MS));

        float ax = 0, ay = 0, az = 0;
        if (qmi8658_read_accel(&ax, &ay, &az) != ESP_OK) {
            continue;
        }
        s_ax = ax;
        s_ay = ay;
        s_az = az;
        s_accel_valid = true;

        if (!screen_rot_auto_get()) {
            pending = -1;
            continue;
        }

        const int cur = screen_rot_get();
        const float inplane = sqrtf(ax * ax + ay * ay);
        if (inplane < AUTOROT_RELEASE_G) {
            /* 거의 평평하게 놓임 → 현재 방향 유지 */
            pending = -1;
            continue;
        }

        const int wanted = apply_swap(classify(ax, ay));
        if (wanted < 0 || wanted == cur) {
            pending = -1;
            continue;
        }

        const int64_t now = esp_timer_get_time();
        if (wanted != pending) {
            pending = wanted;
            pending_since = now;
        } else if ((now - pending_since) >= (int64_t)AUTOROT_HOLD_MS * 1000) {
            ESP_LOGI(TAG, "중력 방향 (%.2fg, %.2fg, %.2fg) → %d°", (double)ax, (double)ay,
                     (double)az, wanted);
            screen_rot_set_auto(wanted);
            pending = -1;
        }
    }
}

void autorot_start(void)
{
    if (s_task != NULL) {
        return;
    }
    const esp_err_t err = qmi8658_init(bsp_i2c_get_handle());
    s_imu_ok = (err == ESP_OK);
    if (!s_imu_ok) {
        ESP_LOGW(TAG, "QMI8658 초기화 실패(%s) — 자동 회전은 동작하지 않습니다", esp_err_to_name(err));
    }
    /* v0.4.6: 내부 SRAM 절약 — 자동 회전 태스크는 I2C·LVGL 무효화만 하므로 스택 4KB를 PSRAM에 둔다. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(autorot_task, "autorot", 4096, NULL, 2, &s_task,
                                                    tskNO_AFFINITY,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(autorot_task, "autorot", 4096, NULL, 2, &s_task);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "자동 회전 태스크 생성 실패");
        s_task = NULL;
    } else {
        ESP_LOGI(TAG, "자동 회전 태스크 시작 (IMU %s, 주기 %dms, 유지 %dms)", s_imu_ok ? "OK" : "없음",
                 AUTOROT_PERIOD_MS, AUTOROT_HOLD_MS);
    }
}

bool autorot_available(void)
{
    return s_imu_ok;
}

bool autorot_get_accel(float *ax, float *ay, float *az)
{
    if (!s_accel_valid) {
        return false;
    }
    if (ax != NULL) {
        *ax = s_ax;
    }
    if (ay != NULL) {
        *ay = s_ay;
    }
    if (az != NULL) {
        *az = s_az;
    }
    return true;
}
