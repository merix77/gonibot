/*
 * 화면 방향(0° / 90° / 180° / 270°) — v0.4.2 전체 프레임 방식
 *
 * 배경은 screen_rot.h 참고. 요점만:
 *
 *  v0.4.0~v0.4.1은 LVGL flush 콜백을 가로채 "바뀐 조각"만 돌려서 패널에 보냈다.
 *  그 방식은 esp_lv_adapter의 내부 규칙과 정면으로 부딪힌다.
 *    - 어댑터는 flush 안에서 LVGL 드로우 버퍼를 '행 압축(compact_stride_to_packed)'하고
 *      RGB565 바이트 순서를 제자리에서 뒤집는다(lv_draw_sw_rgb565_swap).
 *      우리가 만든 다른 버퍼를 넘기면 이 두 단계가 엉뚱한 메모리에 적용된다.
 *    - 어댑터는 flush 처리 중 disp->buf_act->header.stride를 근거로 행 간격을 계산한다.
 *      우리가 그 값을 잠깐 바꿔 두면 비동기 DMA가 끝나기 전에 값이 되돌아가 버린다.
 *    - 작은 조각마다 다른 창(pa)을 열어 그리면, 조각 경계에서 이전 화면이 남아
 *      점선 띠·잔상으로 보인다.
 *
 *  v0.4.2는 조각 회전을 버렸다. 대신
 *    1) LVGL이 그린 조각을 '논리 좌표 그대로' 전체 프레임 메모리에 모으고(s_frame),
 *    2) 그 프레임의 마지막 조각이 끝나는 순간 한 번만 회전해서(s_out)
 *    3) 패널 전체를 한 창(0,0)-(479,479)으로 내려보낸다.
 *
 *  어댑터의 flush 준비 단계(행 압축·바이트 스왑)는 LVGL 버퍼에 대해 정상적으로
 *  일어나고, 우리는 어댑터가 넘겨주는 "이미 패널 순서로 정리된 조각"만 받아
 *  복사한다. stride를 건드리지 않고, 어댑터의 완료(ISR) 처리도 그대로 쓴다.
 *    - 중간 조각: ESP_ERR_NOT_ALLOWED를 돌려 "이번 조각은 전송하지 않음"을 알린다
 *      (어댑터가 그 자리에서 flush_ready를 직접 호출하는 정식 경로).
 *    - 마지막 조각: 전체 프레임을 그린 뒤 ESP_OK.
 *
 *  회전 정의(로지컬 (u,v) → 패널 (X,Y), N=480)는 v0.4.1과 같다:
 *    0°  : X = u,      Y = v
 *    90° : X = N-1-v,  Y = u
 *    180°: X = N-1-u,  Y = N-1-v
 *    270°: X = v,      Y = N-1-u
 *  터치 read 콜백은 이 변환의 역함수이므로 v0.4.1에서 검증된 그대로 둔다.
 */
#include "screen_rot.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lv_adapter_display.h"
#include "lvgl.h"
#include "nvs.h"

#include "app_config.h"
#include "ui.h"

static const char *TAG = "rot";

#define ROT_N       480
#define ROT_FRAME_BYTES (ROT_N * ROT_N * 2) /* 460,800 bytes */

static lv_display_t *s_disp = NULL;
static lv_indev_t *s_indev = NULL;
static lv_indev_read_cb_t s_orig_read = NULL;
static volatile int s_rot = 0;
static bool s_rgb565 = false;
static bool s_auto_rot = true;
static bool s_rot_swap = false; /* v0.4.1: 자동 회전 90°↔270° 반전 (기기별 장착 방향 보정) */
static bool s_ready = false;    /* 전체 프레임 버퍼·어댑터 훅이 준비됨 */

static uint16_t *s_frame = NULL; /* 논리 좌표 그대로 모은 전체 프레임 (패널 바이트 순서) */
static uint16_t *s_out = NULL;   /* 회전 결과 (패널 바이트 순서) */

static uint32_t s_frames = 0;    /* /api/status 진단용: 그려서 내보낸 프레임 수 */

static bool rot_valid(int deg)
{
    return deg == 0 || deg == 90 || deg == 180 || deg == 270;
}

static int rot_load_nvs(void)
{
    uint8_t v = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_ROT, &v) != ESP_OK) {
            v = 0;
        }
        nvs_close(h);
    }
    return rot_valid((int)v) ? (int)v : 0;
}

static bool rot_save_nvs(int deg)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    bool ok = false;
    if (deg == 0) {
        const esp_err_t e = nvs_erase_key(h, NVS_KEY_ROT);
        ok = (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND);
    } else {
        ok = (nvs_set_u8(h, NVS_KEY_ROT, (uint8_t)deg) == ESP_OK);
    }
    if (ok) {
        nvs_commit(h);
    }
    nvs_close(h);
    return ok;
}

static bool rot_swap_load_nvs(void)
{
    uint8_t v = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_ROT_SWAP, &v) != ESP_OK) {
            v = 0;
        }
        nvs_close(h);
    }
    return v != 0;
}

static bool rot_swap_save_nvs(bool on)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, NVS_KEY_ROT_SWAP, on ? 1 : 0);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

static bool auto_rot_load_nvs(void)
{
    uint8_t v = 1;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_AUTO_ROT, &v) != ESP_OK) {
            v = 1; /* 기본 ON */
        }
        nvs_close(h);
    }
    return v != 0;
}

static bool auto_rot_save_nvs(bool on)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, NVS_KEY_AUTO_ROT, on ? 1 : 0);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

/* ---------------- 전체 프레임 버퍼 ---------------- */

static bool ensure_frames(void)
{
    if (s_frame != NULL && s_out != NULL) {
        return true;
    }
    if (s_frame == NULL) {
        s_frame = (uint16_t *)heap_caps_malloc(ROT_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_out == NULL) {
        s_out = (uint16_t *)heap_caps_malloc(ROT_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_frame == NULL || s_out == NULL) {
        ESP_LOGE(TAG, "전체 프레임 버퍼 할당 실패 (%d bytes x2, PSRAM 확인)", ROT_FRAME_BYTES);
        if (s_frame != NULL) {
            heap_caps_free(s_frame);
            s_frame = NULL;
        }
        if (s_out != NULL) {
            heap_caps_free(s_out);
            s_out = NULL;
        }
        return false;
    }
    memset(s_frame, 0, ROT_FRAME_BYTES); /* 시작 화면은 검정 */
    memset(s_out, 0, ROT_FRAME_BYTES);
    ESP_LOGI(TAG, "전체 프레임 버퍼 준비 (PSRAM %d KB x2)", ROT_FRAME_BYTES / 1024);
    return true;
}

/* 논리 프레임 → 회전 프레임. 픽셀(16비트)은 패널 바이트 순서 그대로 옮기기만 한다. */
static void rotate_frame(int rot, const uint16_t *in, uint16_t *out)
{
    if (rot == 180) {
        for (int v = 0; v < ROT_N; v++) {
            const uint16_t *src = in + (size_t)v * ROT_N;
            uint16_t *dst = out + (size_t)(ROT_N - 1 - v) * ROT_N;
            for (int u = 0; u < ROT_N; u++) {
                dst[ROT_N - 1 - u] = src[u];
            }
        }
    } else if (rot == 270) {
        /* X = v, Y = N-1-u  → 출력 행 (N-1-u) = 입력 행 u (그대로) */
        for (int u = 0; u < ROT_N; u++) {
            memcpy(out + (size_t)(ROT_N - 1 - u) * ROT_N, in + (size_t)u * ROT_N,
                   (size_t)ROT_N * sizeof(uint16_t));
        }
    } else {
        /* 90°: X = N-1-v, Y = u → 출력 행 u = 입력 열 u 를 뒤집은 것 */
        const size_t block = 32;
        for (int u0 = 0; u0 < ROT_N; u0 += (int)block) {
            const int u1 = (u0 + (int)block < ROT_N) ? (u0 + (int)block) : ROT_N;
            for (int v0 = 0; v0 < ROT_N; v0 += (int)block) {
                const int v1 = (v0 + (int)block < ROT_N) ? (v0 + (int)block) : ROT_N;
                for (int u = u0; u < u1; u++) {
                    uint16_t *row = out + (size_t)u * ROT_N;
                    const uint16_t *col = in + u;
                    for (int v = v0; v < v1; v++) {
                        row[ROT_N - 1 - v] = col[(size_t)v * ROT_N];
                    }
                }
            }
        }
    }
}

/* ---------------- 어댑터 draw_bitmap 훅 ---------------- */

/**
 * @brief esp_lv_adapter의 esp_lcd_panel_draw_bitmap 대체 콜백
 *
 * color_map은 어댑터가 행 압축 + RGB565 바이트 스왑을 마친 '패널 순서' 조각이다.
 * (x_start, y_start)는 논리 좌표, (x_end, y_end)는 exclusive.
 */
static esp_err_t draw_bitmap_cb(lv_display_t *disp, esp_lcd_panel_handle_t panel,
                                int x_start, int y_start, int x_end, int y_end,
                                const void *color_map, void *user_ctx)
{
    (void)user_ctx;

    if (s_frame == NULL || panel == NULL || color_map == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    const int w = x_end - x_start;
    const int h = y_end - y_start;
    if (w <= 0 || h <= 0 || x_start < 0 || y_start < 0 || x_end > ROT_N || y_end > ROT_N) {
        ESP_LOGW(TAG, "flush 영역이 화면 밖: (%d,%d)-(%d,%d)", x_start, y_start, x_end, y_end);
        return ESP_ERR_INVALID_ARG;
    }

    /* LVGL 드로우 버퍼의 행 간격 (보통 w*2). 어댑터가 이미 촘촘하게 압축해 두었다. */
    lv_draw_buf_t *buf = lv_display_get_buf_active(disp);
    size_t src_stride = (size_t)w * 2;
    if (buf != NULL && buf->header.stride >= (uint32_t)(w * 2)) {
        src_stride = (size_t)buf->header.stride;
    }

    const uint8_t *src = (const uint8_t *)color_map;
    for (int j = 0; j < h; j++) {
        uint16_t *dst = s_frame + (size_t)(y_start + j) * ROT_N + x_start;
        memcpy(dst, src + (size_t)j * src_stride, (size_t)w * 2);
    }

    if (!lv_display_flush_is_last(disp)) {
        /* 아직 프레임의 중간 조각 — 화면에 보내지 않고 flush만 완료시킨다.
           (어댑터는 이 반환값을 받으면 직접 display_manager_flush_ready를 호출한다) */
        return ESP_ERR_NOT_ALLOWED;
    }

    const int rot = s_rot;
    const uint16_t *out = s_frame;
    if (rot != 0 && s_out != NULL) {
        rotate_frame(rot, s_frame, s_out);
        out = s_out;
    }

    /* 항상 화면 전체(0,0)-(479,479) 한 창으로 보낸다.
       조각 창을 열지 않으므로 경계 잔상·점선 띠가 생길 수 없다. */
    const esp_err_t err = esp_lcd_panel_draw_bitmap(panel, 0, 0, ROT_N, ROT_N, (void *)out);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "전체 프레임 전송 실패: %s", esp_err_to_name(err));
        return err; /* 어댑터가 flush_ready를 직접 처리 */
    }
    s_frames++;
    return ESP_OK;
}

/* ---------------- 터치 ---------------- */

/* 터치 read 콜백 래퍼: 패널 좌표 → 논리 좌표 (flush 회전의 역변환) */
static void read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    if (s_orig_read != NULL) {
        s_orig_read(indev, data);
    }
    const int rot = s_rot;
    if (rot == 0) {
        return;
    }
    const int x = data->point.x;
    const int y = data->point.y;
    if (rot == 90) {
        data->point.x = y;
        data->point.y = ROT_N - 1 - x;
    } else if (rot == 180) {
        data->point.x = ROT_N - 1 - x;
        data->point.y = ROT_N - 1 - y;
    } else {
        data->point.x = ROT_N - 1 - y;
        data->point.y = x;
    }
}

/* ---------------- 공개 API ---------------- */

void screen_rot_init(lv_display_t *disp)
{
    s_disp = (disp != NULL) ? disp : lv_display_get_default();
    if (s_disp == NULL) {
        ESP_LOGW(TAG, "디스플레이 핸들이 없어 화면 방향 설정을 건너뜁니다");
        return;
    }
    s_rgb565 = (lv_display_get_color_format(s_disp) == LV_COLOR_FORMAT_RGB565);

    s_rot = rot_load_nvs();
    s_auto_rot = auto_rot_load_nvs();
    s_rot_swap = rot_swap_load_nvs();

    if (!s_rgb565) {
        ESP_LOGW(TAG, "RGB565가 아니라 소프트웨어 회전을 켤 수 없습니다 (0° 고정)");
        s_rot = 0;
        return;
    }
    if (!ensure_frames()) {
        ESP_LOGW(TAG, "프레임 버퍼가 없어 0° 고정으로 동작합니다");
        s_rot = 0;
        return;
    }

    /* 어댑터의 flush가 esp_lcd_panel_draw_bitmap 대신 우리 콜백을 부르게 한다.
       (TEAR_AVOID_MODE_NONE 경로에서만 동작하는 공식 확장 지점) */
    const esp_lv_adapter_draw_bitmap_callbacks_t cbs = {
        .custom_draw_bitmap = draw_bitmap_cb,
    };
    const esp_err_t err = esp_lv_adapter_set_draw_bitmap_callbacks(s_disp, &cbs, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "draw_bitmap 훅 등록 실패(%s) — 0° 고정으로 동작합니다", esp_err_to_name(err));
        s_rot = 0;
        return;
    }
    s_ready = true;

    s_indev = bsp_display_get_input_dev();
    if (s_indev != NULL) {
        lv_indev_read_cb_t rcb = lv_indev_get_read_cb(s_indev);
        if (rcb != NULL && rcb != read_cb) {
            s_orig_read = rcb;
            lv_indev_set_read_cb(s_indev, read_cb);
        }
    } else {
        ESP_LOGW(TAG, "터치 입력 장치를 찾지 못했습니다");
    }

    ESP_LOGI(TAG, "화면 방향 %d° · 자동 회전 %s%s (전체 프레임 방식, 터치 래퍼 %s)", s_rot,
             s_auto_rot ? "ON" : "OFF", s_rot_swap ? " · 좌우 반전" : "",
             s_orig_read != NULL ? "설치" : "없음");
}

bool screen_rot_set(int deg)
{
    if (!rot_valid(deg)) {
        return false;
    }
    if (!s_ready) {
        return false;
    }
    if (!rot_save_nvs(deg)) {
        ESP_LOGW(TAG, "화면 방향을 NVS에 저장하지 못했습니다");
        return false;
    }
    /* 수동으로 방향을 고르면 자동 회전은 끈다 (기기가 돌아갈 때 방향이 바뀌지 않게) */
    if (s_auto_rot) {
        s_auto_rot = false;
        if (!auto_rot_save_nvs(false)) {
            ESP_LOGW(TAG, "자동 회전 OFF를 NVS에 저장하지 못했습니다");
        }
    }
    s_rot = deg;
    ui_redraw_all();
    ESP_LOGI(TAG, "화면 방향 수동 변경 → %d° (자동 회전 OFF)", deg);
    return true;
}

int screen_rot_get(void)
{
    return s_rot;
}

bool screen_rot_auto_get(void)
{
    return s_auto_rot;
}

bool screen_rot_swap_get(void)
{
    return s_rot_swap;
}

bool screen_rot_swap_set(bool on)
{
    if (s_rot_swap == on) {
        return true;
    }
    if (!rot_swap_save_nvs(on)) {
        ESP_LOGW(TAG, "자동 회전 좌우 반전 설정을 NVS에 저장하지 못했습니다");
        return false;
    }
    s_rot_swap = on;
    ESP_LOGI(TAG, "자동 회전 좌우 반전(90°↔270°) %s", on ? "ON" : "OFF");
    return true;
}

bool screen_rot_auto_set(bool on)
{
    if (s_auto_rot == on) {
        return true;
    }
    if (!auto_rot_save_nvs(on)) {
        ESP_LOGW(TAG, "자동 회전 설정을 NVS에 저장하지 못했습니다");
        return false;
    }
    s_auto_rot = on;
    ESP_LOGI(TAG, "자동 회전 %s", on ? "ON" : "OFF");
    return true;
}

bool screen_rot_set_auto(int deg)
{
    if (!rot_valid(deg)) {
        return false;
    }
    if (!s_ready) {
        return false;
    }
    if (deg == s_rot) {
        return true;
    }
    s_rot = deg;
    ui_redraw_all();
    ESP_LOGI(TAG, "화면 방향 자동 전환 → %d°", deg);
    return true;
}

uint32_t screen_rot_frames(void)
{
    return s_frames;
}
