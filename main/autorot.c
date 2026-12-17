/* QMI8658 가속도 기반 자동 화면 회전 태스크 (v0.4.0) */
#include "autorot.h"

#include <math.h>
#include <stdint.h>

#include "bsp/esp-bsp.h"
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

/* 중력 방향 → 화면 방향(도). 판단 불가(평평하거나 대각선)면 -1 */
static int classify(float ax, float ay)
{
    if (fabsf(ay) >= fabsf(ax)) {
        if (ay > AUTOROT_ENTER_G) {
            return 0;
        }
        if (ay < -AUTOROT_ENTER_G) {
            return 180;
        }
    } else {
        if (ax > AUTOROT_ENTER_G) {
            return 90;
        }
        if (ax < -AUTOROT_ENTER_G) {
            return 270;
        }
    }
    return -1;
}

static void autorot_task(void *arg)
{
    (void)arg;
    int pending = -1;
    int64_t pending_since = 0;

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(AUTOROT_PERIOD_MS));

        if (!screen_rot_auto_get()) {
            pending = -1;
            continue;
        }

        float ax = 0, ay = 0, az = 0;
        if (qmi8658_read_accel(&ax, &ay, &az) != ESP_OK) {
            continue;
        }

        const int cur = screen_rot_get();
        const float inplane = sqrtf(ax * ax + ay * ay);
        if (inplane < AUTOROT_RELEASE_G) {
            /* 거의 평평하게 놓임 → 현재 방향 유지 */
            pending = -1;
            continue;
        }

        const int wanted = classify(ax, ay);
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
    if (xTaskCreate(autorot_task, "autorot", 4096, NULL, 2, &s_task) != pdPASS) {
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
