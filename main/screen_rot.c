/*
 * 화면 방향(소프트웨어 회전) — 자세한 배경은 screen_rot.h 참고
 *
 * 회전 정의 (로지컬 좌표 (u,v) → 패널 좌표 (X,Y), N=480):
 *   0°  : X = u,         Y = v
 *   90° : X = N-1-v,     Y = u
 *   180°: X = N-1-u,     Y = N-1-v
 *   270°: X = v,         Y = N-1-u
 *
 * flush 콜백은 LVGL이 그린 영역(area, px_map)을 받아 패널 영역(pa)과 회전한 픽셀을 만들어
 * 원래 어댑터 flush 콜백으로 넘긴다. 터치 read 콜백은 그 역변환을 한다.
 */
#include "screen_rot.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "nvs.h"

#include "app_config.h"
#include "ui.h"

static const char *TAG = "rot";

#define ROT_N           480
#define ROT_SLOTS       3        /* 동시에 비행 중인 flush는 최대 2개(더블 버퍼) */
#define ROT_SLOT_BYTES  (ROT_N * ROT_N * 2) /* 460,800 bytes */

static lv_display_t *s_disp = NULL;
static lv_indev_t *s_indev = NULL;
static lv_display_flush_cb_t s_orig_flush = NULL;
static lv_indev_read_cb_t s_orig_read = NULL;
static volatile int s_rot = 0;
static bool s_rgb565 = false;
static bool s_auto_rot = true;
static uint8_t *s_slot[ROT_SLOTS];
static int s_slot_next = 0;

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

static bool ensure_slots(void)
{
    for (int i = 0; i < ROT_SLOTS; i++) {
        if (s_slot[i] != NULL) {
            continue;
        }
        s_slot[i] = heap_caps_malloc(ROT_SLOT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_slot[i] == NULL) {
            s_slot[i] = heap_caps_malloc(ROT_SLOT_BYTES, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
        }
        if (s_slot[i] == NULL) {
            ESP_LOGE(TAG, "회전 버퍼 할당 실패 (%d bytes)", ROT_SLOT_BYTES);
            return false;
        }
    }
    return true;
}

/* LVGL flush 콜백 래퍼 */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const int rot = s_rot;
    if (s_orig_flush == NULL) {
        return;
    }
    if (rot == 0 || !s_rgb565 || area == NULL || px_map == NULL) {
        s_orig_flush(disp, area, px_map);
        return;
    }

    const int w = lv_area_get_width(area);
    const int h = lv_area_get_height(area);
    if (w <= 0 || h <= 0 || w > ROT_N || h > ROT_N) {
        s_orig_flush(disp, area, px_map);
        return;
    }

    /* LVGL 활성 버퍼의 stride(로지컬 폭 w 기준, RGB565라 픽셀당 2바이트).
       어댑터(esp_lv_adapter)의 compact_stride_to_packed도 이 값(disp->buf_act->header.stride)을 쓴다. */
    lv_draw_buf_t *buf = lv_display_get_buf_active(disp);
    const int src_stride = (buf != NULL && buf->header.stride >= (uint32_t)(w * 2))
                               ? (int)buf->header.stride
                               : w * 2;

    lv_area_t pa;
    int dst_w, dst_h;
    if (rot == 90) {
        pa.x1 = ROT_N - 1 - area->y2;
        pa.x2 = ROT_N - 1 - area->y1;
        pa.y1 = area->x1;
        pa.y2 = area->x2;
        dst_w = h;
        dst_h = w;
    } else if (rot == 180) {
        pa.x1 = ROT_N - 1 - area->x2;
        pa.x2 = ROT_N - 1 - area->x1;
        pa.y1 = ROT_N - 1 - area->y2;
        pa.y2 = ROT_N - 1 - area->y1;
        dst_w = w;
        dst_h = h;
    } else { /* 270 */
        pa.x1 = area->y1;
        pa.x2 = area->y2;
        pa.y1 = ROT_N - 1 - area->x2;
        pa.y2 = ROT_N - 1 - area->x1;
        dst_w = h;
        dst_h = w;
    }

    /* 어댑터는 행 간격을 src_stride(=w*2)로 보고 dst_w*2로 압축한다.
       - src_stride > dst_w*2 : 어댑터가 memmove로 압축하므로 우리도 src_stride 간격으로 기록
       - src_stride <= dst_w*2: 어댑터가 손대지 않으므로 dst_w*2 간격으로 기록 */
    const int dst_stride = (src_stride > dst_w * 2) ? src_stride : (dst_w * 2);
    if ((size_t)dst_h * (size_t)dst_stride > (size_t)ROT_SLOT_BYTES) {
        s_orig_flush(disp, area, px_map);
        return;
    }
    if (!ensure_slots()) {
        s_orig_flush(disp, area, px_map);
        return;
    }

    uint8_t *dst = s_slot[s_slot_next];
    s_slot_next = (s_slot_next + 1) % ROT_SLOTS;

    for (int j = 0; j < h; j++) {
        const uint16_t *srow = (const uint16_t *)(px_map + (size_t)j * (size_t)src_stride);
        for (int i = 0; i < w; i++) {
            int dx, dy;
            if (rot == 90) {
                dx = h - 1 - j;
                dy = i;
            } else if (rot == 180) {
                dx = w - 1 - i;
                dy = h - 1 - j;
            } else {
                dx = j;
                dy = w - 1 - i;
            }
            *(uint16_t *)(dst + (size_t)dy * (size_t)dst_stride + (size_t)dx * 2) = srow[i];
        }
    }

    s_orig_flush(disp, &pa, dst);
}

/* 터치 read 콜백 래퍼: 패널 좌표 → 로지컬 좌표 (flush_cb 회전의 역변환) */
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

void screen_rot_init(lv_display_t *disp)
{
    s_disp = (disp != NULL) ? disp : lv_display_get_default();
    if (s_disp == NULL) {
        ESP_LOGW(TAG, "디스플레이 핸들이 없어 화면 방향 설정을 건너뜁니다");
        return;
    }
    s_rgb565 = (lv_display_get_color_format(s_disp) == LV_COLOR_FORMAT_RGB565);

    lv_display_flush_cb_t cb = lv_display_get_flush_cb(s_disp);
    if (cb != NULL && cb != flush_cb) {
        s_orig_flush = cb;
        lv_display_set_flush_cb(s_disp, flush_cb);
    }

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

    s_rot = rot_load_nvs();
    s_auto_rot = auto_rot_load_nvs();
    if (s_rot != 0) {
        if (!s_rgb565 || !ensure_slots()) {
            ESP_LOGW(TAG, "회전을 켤 수 없어 0°로 시작합니다");
            s_rot = 0;
        }
    }
    ESP_LOGI(TAG, "화면 방향 %d° · 자동 회전 %s (flush 래퍼 %s, 터치 래퍼 %s)", s_rot,
             s_auto_rot ? "ON" : "OFF",
             s_orig_flush != NULL ? "설치" : "없음", s_orig_read != NULL ? "설치" : "없음");
}

bool screen_rot_set(int deg)
{
    if (!rot_valid(deg)) {
        return false;
    }
    if (!s_rgb565 || s_orig_flush == NULL) {
        return false;
    }
    if (deg != 0 && !ensure_slots()) {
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
    if (deg == s_rot) {
        return true;
    }
    if (!s_rgb565 || s_orig_flush == NULL) {
        return false;
    }
    if (deg != 0 && !ensure_slots()) {
        return false;
    }
    s_rot = deg;
    ui_redraw_all();
    ESP_LOGI(TAG, "화면 방향 자동 전환 → %d°", deg);
    return true;
}
