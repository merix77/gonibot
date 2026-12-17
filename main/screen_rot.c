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
static bool s_rot_swap = false; /* v0.4.1: 자동 회전 90°↔270° 반전 (기기별 장착 방향 보정) */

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

/* CO5300(QSPI)는 부분 갱신 영역이 2픽셀 정렬(x1·y1 짝수, x2·y2 홀수)이어야 한다.
   BSP도 같은 규칙의 rounder를 등록하지만, BSP 설정이 바뀌어도 회전이 깨지지 않도록
   여기서 한 번 더 맞춘다 (480이 짝수라 회전 후 패널 좌표 정렬도 그대로 유지된다). */
static void align_area_cb(lv_event_t *e)
{
    lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
    if (a == NULL) {
        return;
    }
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
    if (a->x1 < 0) {
        a->x1 = 0;
    }
    if (a->y1 < 0) {
        a->y1 = 0;
    }
    if (a->x2 > ROT_N - 1) {
        a->x2 = ROT_N - 1;
    }
    if (a->y2 > ROT_N - 1) {
        a->y2 = ROT_N - 1;
    }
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

/**
 * @brief LVGL flush 콜백 래퍼 (v0.4.1 stride 수정)
 *
 * 어댑터는 pa 폭 기준으로 행을 압축하므로 회전 결과를 packed로 쓰고
 * 호출 동안만 buf stride를 dst_w*2로 맞춘다.
 */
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

    /* 회전 후 패널 영역은 2픽셀 정렬이어야 한다 (논리 영역이 정렬돼 있으면 90°/180°/270°
       변환에서도 유지된다: 0..479가 짝수 폭이고 N-1-홀수 = 짝수). */
    if ((pa.x1 & 1) || (pa.y1 & 1) || !(pa.x2 & 1) || !(pa.y2 & 1)) {
        static int s_warned = 0;
        if (s_warned < 3) {
            s_warned++;
            ESP_LOGW(TAG, "flush 영역이 2픽셀 정렬이 아님: pa(%d,%d)-(%d,%d)", (int)pa.x1,
                     (int)pa.y1, (int)pa.x2, (int)pa.y2);
        }
    }

    /* 회전 결과는 항상 dst_w*2 간격(packed)으로 채운다.
       esp_lv_adapter의 compact_stride_to_packed()는 disp->buf_act->header.stride를
       '원본 행 간격'으로 보고 pa 폭(dst_w) 기준으로 행을 memmove 압축한다. LVGL은 flush 영역
       폭에 맞춰 드로우 버퍼를 다시 만들기 때문에(header.stride = w*2) 회전 후 폭이 원래 폭과
       다르면(=부분 영역 w != h) 그 값이 dst_w*2와 어긋나 줄무늬·잔상이 생긴다.
       그래서 s_orig_flush 호출 동안만 header.stride를 dst_w*2로 맞추고 곧 되돌린다.
       (압축은 s_orig_flush 진입부에서 동기로 끝나므로 되돌려도 안전하다) */
    const int dst_stride = dst_w * 2;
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

    const uint32_t saved_stride = (buf != NULL) ? buf->header.stride : 0;
    if (buf != NULL) {
        buf->header.stride = (uint32_t)dst_stride;
    }
    s_orig_flush(disp, &pa, dst);
    if (buf != NULL) {
        buf->header.stride = saved_stride;
    }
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

    /* 부분 갱신 영역 2픽셀 정렬 (CO5300 QSPI) */
    lv_display_add_event_cb(s_disp, align_area_cb, LV_EVENT_INVALIDATE_AREA, NULL);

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
    s_rot_swap = rot_swap_load_nvs();
    if (s_rot != 0) {
        if (!s_rgb565 || !ensure_slots()) {
            ESP_LOGW(TAG, "회전을 켤 수 없어 0°로 시작합니다");
            s_rot = 0;
        }
    }
    ESP_LOGI(TAG, "화면 방향 %d° · 자동 회전 %s%s (flush 래퍼 %s, 터치 래퍼 %s)", s_rot,
             s_auto_rot ? "ON" : "OFF", s_rot_swap ? " · 좌우 반전" : "",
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
