/* QMI8658 가속도 기반 자동 화면 회전 태스크 (v0.4.0, v0.4.7 축 보정) */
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
 * v0.4.7 — 실측값으로 다시 맞춘 매핑 (보드: Waveshare ESP32-S3-Touch-AMOLED-2.16)
 *
 * 실측 (v0.4.5 /api/status, 본체를 버튼 3개가 위로 오게 세워 둔 정방향, 화면은 0°로 정상 표시):
 *   imu_ax = -0.055g, imu_ay = +1.012g, imu_az = -0.059g
 *   → 정방향에서 중력은 센서 +Y 쪽이다. 즉 센서 +Y = 패널 아래쪽(화면이 바로 서 있을 때의 아래).
 *   v0.4.1~v0.4.6은 정방향을 ax(-1g)로 판단했는데, 실제 기기에서는 +1g가 ay에 실린다.
 *   그래서 회전 판단이 통째로 90° 어긋나 있었다(정방향인데 90°로 돌아가고, 180°인데 270°).
 *
 * 축 정의 (패널 기준): +X = 화면 오른쪽, +Y = 화면 아래, +Z = 화면 바깥(보는 사람 쪽).
 * 화면 회전 규약(screen_rot.c): D°는 화면 내용을 패널 좌표에서 시계 방향으로 D° 돌린 것
 *   → 90°는 내용 윗변이 패널 오른쪽, 270°는 내용 윗변이 패널 왼쪽.
 *
 *   - 정방향(버튼 위)       : ay ≈ +1g → 0°
 *   - 거꾸로(버튼 아래)     : ay ≈ -1g → 180°
 *   - 본체를 반시계 90°     : 패널 오른쪽 변이 위로 간다 → 중력은 패널 -X(ax < 0) → 270°
 *   - 본체를 시계 90°       : 패널 왼쪽 변이 위로 간다 → 중력은 패널 +X(ax > 0) → 90°
 *
 * v2.0.5 (2026-12-25 v2.0.4 실측): 스피커 구멍 위 · USB 오른쪽으로 똑바로 세운 정방향에서
 *   /api/state: QMI8658: OK (rot 270° · ax +0.93 · ay +0.00 · az -0.10g) → 실물 시계가 180° 거꾸로.
 *   즉 ax=+0.93g 일 때 270°가 아니라 90°여야 정방향이므로, v2.0.4까지의 ax 분기(음수→90, 양수→270)가
 *   180° 반대였다. 두 분기를 맞교환했다(v2.0.5).
 *
 * (기기마다 IMU 장착 방향이 달라 90°/270°가 반대로 보이면 웹 [90°↔270° 바꾸기], NVS rot_swap)
 */
static int classify(float ax, float ay)
{
    if (fabsf(ay) >= fabsf(ax)) {
        if (ay > AUTOROT_ENTER_G) {
            return 0; /* 정방향 (버튼 3개 위) */
        }
        if (ay < -AUTOROT_ENTER_G) {
            return 180; /* 거꾸로 (버튼 3개 아래) */
        }
    } else {
        /* 2026-12-25 v2.0.4 실측: 스피커 위·USB 오른쪽 ax=+0.93g → 90° 정방향 (음수면 270°) */
        if (ax < -AUTOROT_ENTER_G) {
            return 270; /* 본체를 반시계 90° (화면 윗변이 왼쪽으로) */
        }
        if (ax > AUTOROT_ENTER_G) {
            return 90; /* 본체를 시계 90° (화면 윗변이 오른쪽으로) */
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
