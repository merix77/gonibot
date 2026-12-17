/*
 * 화면 방향(0° / 90° / 180° / 270°) — v0.4.3 조각(draw_bitmap) 회전
 *
 * 배경은 screen_rot.h 참고. 요점만:
 *
 *  v0.4.2는 LVGL이 그린 조각을 480×480 전체 프레임(PSRAM 460,800 bytes)에 모아 두었다가
 *  프레임의 마지막 조각에서 패널에 (0,0)-(479,479) 한 창으로 460,800 bytes를 한 번에
 *  내려보냈다. 실기기(v0.4.2)에서는 상태줄 아래가 연분홍 단색으로 덮였다.
 *
 *  v0.4.6: 내부 DMA RAM 전송 버퍼
 *    - BSP의 CO5300 panel io는 psram_dma_direct = 0이라, PSRAM color_map을 넘기면
 *      spi_master가 청크(최대 32,768B)마다 내부 DMA RAM에 임시 버퍼를 heap_caps_aligned_alloc
 *      한다(trans_queue_depth = 3 → 최대 96KB). 호출어 ON(마이크 I2S 상시) + Wi-Fi/TLS +
 *      태스크 스택이 내부 SRAM을 차지하면 32KB 블록이 남지 않아 esp_lcd_panel_draw_bitmap이
 *      ESP_ERR_NO_MEM(257)을 돌려주고 조각을 버린다(실물 v0.4.5: rot_errors 476).
 *    - 그래서 부팅 직후(Wi-Fi·음성 시작 전) 내부 DMA RAM에 64B 정렬 480×50×2 = 48,000B
 *      버퍼를 하나 영구 확보하고, draw_bitmap 훅에서 0°는 memcpy, 90/180/270°는 직접 회전해
 *      이 버퍼로 넘긴다. TX 버퍼가 내부 DMA 가능 주소면 spi_master는 임시 버퍼를 잡지 않는다.
 *      LVGL은 flush_ready 전까지 다음 flush를 부르지 않으므로 버퍼 하나로 충분하다.
 *      조각이 48,000B보다 크거나 버퍼 확보에 실패했을 때만 아래의 PSRAM 경로로 폴백한다.
 *
 *  v0.4.3은 전체 프레임 버퍼를 버리고, LVGL 조각 하나를 그대로 한 번에 내려보낸다.
 *  어댑터의 flush 완료 규약(전송 1회 : trans_done ISR 1회 : flush_ready 1회)이
 *  정확히 맞아떨어지는, 어댑터가 원래 쓰는 경로와 같은 모양이다.
 *
 *    - rot == 0 : 어댑터가 넘겨준 color_map(행 압축 + RGB565 바이트 스왑 완료, stride = w*2)의
 *                 PSRAM 캐시를 esp_cache_msync(C2M)로 먼저 내려보낸 뒤
 *                 esp_lcd_panel_draw_bitmap(panel, x1,y1,x2,y2, color_map)에 넘긴다.
 *                 v0.4.5: v0.4.4는 0°에서 훅을 아예 떼고 어댑터 기본 flush(esp_cache_msync 없음,
 *                 lvgl_bridge_v9.c display_bridge_v9_flush_default)를 타서, 480×44 밴드가
 *                 SPI 32,768B 청크 경계에 걸릴 때 꼬리 줄(이전 화면의 날짜 글씨 아래줄)이
 *                 그대로 남았다. 이제 0°에서도 훅을 유지해 반드시 캐시를 넘긴 뒤 보낸다.
 *    - rot != 0 : 같은 color_map을 순환 슬롯 3개(PSRAM, 480×80×2 = 76,800 bytes) 중 하나에
 *                 '패널 좌표'로 돌려 넣고, 회전된 창(pa)으로 한 번만 전송한다.
 *                 슬롯은 CPU가 쓴 뒤 esp_cache_msync(C2M)로 PSRAM 캐시를 넘겨 준다.
 *                 조각 하나의 크기는 LVGL 드로우 버퍼(=480×50×2 = 48,000 bytes)를 넘지 않으므로
 *                 max_transfer_sz(460,800)는 물론이고 SPI 한 번의 전송 한계에도 걸리지 않는다.
 *
 *  v0.4.0~v0.4.1이 깨진 이유와 v0.4.3이 다른 점:
 *    - v0.4.0~v0.4.1은 LVGL flush 콜백 단계(어댑터의 행 압축·바이트 스왑 '이전')에서 가로채
 *      disp->buf_act->header.stride를 잠깐 바꿔 끼웠다. 어댑터는 그 값으로 행을 압축하고,
 *      전송은 비동기 DMA라 값이 되돌아간 뒤에도 진행 중이었다 → 줄무늬·잔상.
 *    - v0.4.3은 어댑터 처리가 '전부 끝난' draw_bitmap 콜백에서만 일한다. color_map은
 *      무조건 packed(stride = w*2)이고, stride·드로우 버퍼·파이프라인 상태는 손대지 않는다.
 *
 *  회전 정의(로지컬 (u,v) → 패널 (X,Y), N=480)는 v0.4.1에서 실기기로 검증된 그대로다:
 *    0°  : X = u,      Y = v
 *    90° : X = N-1-v,  Y = u
 *    180°: X = N-1-u,  Y = N-1-v
 *    270°: X = v,      Y = N-1-u
 *  터치 read 콜백은 이 변환의 역함수이므로 v0.4.1에서 검증된 그대로 둔다.
 *  BSP의 LV_EVENT_INVALIDATE_AREA 라운더가 조각을 (짝수,짝수)-(홀수,홀수)로 맞춰 주므로
 *  회전한 창도 항상 CO5300이 요구하는 2픽셀 정렬을 만족한다(480이 짝수이기 때문).
 */
#include "screen_rot.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_cache.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lv_adapter_display.h"
#include "esp_memory_utils.h"
#include "lvgl.h"
#include "nvs.h"

#include "app_config.h"
#include "ui.h"

static const char *TAG = "rot";

#define ROT_N          480
#define ROT_SLOTS      3                        /* 동시에 비행 중인 전송은 최대 2개(더블 버퍼) */
#define ROT_SLOT_ROWS  80                       /* 조각 최대 높이 (BSP 드로우 버퍼는 50행) */
#define ROT_SLOT_BYTES (ROT_N * ROT_SLOT_ROWS * 2) /* 76,800 bytes */
#define ROT_DMA_ROWS   50                       /* LVGL 드로우 버퍼 높이 = 최대 조각 높이 */
#define ROT_DMA_BYTES  (ROT_N * ROT_DMA_ROWS * 2) /* 480×50×2 = 48,000 bytes */
#define ROT_CACHE_LINE 64                       /* CONFIG_ESP32S3_DATA_CACHE_LINE_64B */

static lv_display_t *s_disp = NULL;
static lv_indev_t *s_indev = NULL;
static lv_indev_read_cb_t s_orig_read = NULL;
static volatile int s_rot = 0;
static bool s_rgb565 = false;
static bool s_auto_rot = true;
static bool s_rot_swap = false; /* v0.4.1: 자동 회전 90°↔270° 반전 (기기별 장착 방향 보정) */
static bool s_ready = false;    /* 회전/무효화 훅이 준비됨 */
static bool s_hook_on = false;  /* v0.4.5: 어댑터 draw_bitmap 훅이 걸려 있는지 (0° 포함 항상) */

static uint16_t *s_slot[ROT_SLOTS]; /* 회전 결과를 담는 순환 슬롯 (패널 바이트 순서) */
static int s_slot_next = 0;

/* /api/status 진단용 */
static uint32_t s_tiles = 0;    /* 패널로 성공적으로 내보낸 조각 수 */
static uint32_t s_skips = 0;    /* 슬롯에 안 들어가 건너뛴 조각 수 */
static uint32_t s_errors = 0;   /* 전송 실패 횟수 */
static int s_last_err = 0;      /* 마지막 실패 esp_err_t */
static uint32_t s_tile_max = 0; /* 지금까지 본 가장 큰 조각 (bytes) */

/* v0.4.6: 내부 DMA RAM 전송 버퍼 (spi_master 임시 DMA 버퍼 할당 제거) */
static uint16_t *s_dma_buf = NULL;
static uint32_t s_dma_tiles = 0; /* 내부 DMA 버퍼로 내보낸 조각 수 */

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
    /* v0.4.7: 키를 "auto_rot" → "auto_rot2"로 올렸다.
       사용자 요청("자동회전은 웹에서 컨트롤 안하고 그냥 알아서 자동")에 따라 기본값은 ON이고,
       v0.4.6까지 NVS에 남아 있던 auto_rot=0은 읽지 않는다 → 업데이트 후 첫 부팅은 항상 자동 회전 ON으로 시작.
       사용자가 웹에서 자동 회전을 꺼거나 방향을 직접 고르면 auto_rot2=0으로 저장되어 그 뒤로는 계속 꺼져 있다. */
    uint8_t v = 1;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_AUTO_ROT2, &v) != ESP_OK) {
            v = 1; /* 설정이 없으면 자동 회전 ON */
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
    esp_err_t e = nvs_set_u8(h, NVS_KEY_AUTO_ROT2, on ? 1 : 0);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

/* ---------------- v0.4.4 무효화 영역 정렬·전체 폭 보장 ---------------- */

/*
 * CO5300(QSPI)은 부분 갱신 창이 2픽셀 정렬(짝수 시작·홀수 끝)이어야 하고,
 * 작은 창(w<480)으로 다시 그릴 때 점선·사선 깨짐이 생겼다(v0.4.0~v0.4.3).
 * 그래서 v0.4.4부터는 모든 무효화 영역을 **화면 가로 전체(0..479)** 로 펼친다.
 *   - flush 창은 항상 x1=0, x2=480(exclusive), w=480 이다.
 *   - LVGL 은 드로우 버퍼(480×50×2=48,000 bytes)에 맞춰 50행 이하 밴드로 나눈다
 *     (480×50×2 = 48,000 = 버퍼 크기 그대로).
 *   - 세로는 짝수 시작·홀수 끝으로 맞춘다(회전 후에도 480이 짝수라 2픽셀 정렬 유지).
 *   - LVGL 이 get_max_row 계산에 보내는 임시 영역(x1=0,x2=0,y1=0,y2=h-1)도 이 콜백을
 *     거치는데, 높이(y)만 쓰므로 x 를 펼쳐도 계산에 영향이 없다.
 */
static void area_rounder_cb(lv_event_t *e)
{
    lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
    if (a == NULL) {
        return;
    }
    int y1 = (int)a->y1;
    int y2 = (int)a->y2;
    if (y1 < 0) {
        y1 = 0;
    }
    if (y2 > ROT_N - 1) {
        y2 = ROT_N - 1;
    }
    if (y2 < y1) {
        y2 = y1;
    }
    a->x1 = 0;
    a->x2 = ROT_N - 1;
    a->y1 = y1 & ~1;        /* 짝수로 내림 */
    a->y2 = (y2 & ~1) | 1;  /* 홀수로 올림 */
    if (a->y2 > ROT_N - 1) {
        a->y2 = ROT_N - 1;
    }
}

/* ---------------- v0.4.6 내부 DMA 전송 버퍼 ---------------- */

/* 부팅 직후(Wi-Fi·음성 시작 전) 한 번 잡는다. MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL로 요청하면
   CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL로 떼어 둔 내부 DMA 풀에서 나온다. */
static bool ensure_dma_buf(void)
{
    if (s_dma_buf != NULL) {
        return true;
    }
    s_dma_buf = (uint16_t *)heap_caps_aligned_alloc(ROT_CACHE_LINE, ROT_DMA_BYTES,
                                                    MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (s_dma_buf == NULL) {
        ESP_LOGE(TAG, "내부 DMA 전송 버퍼(%d bytes) 할당 실패 — 내부 여유 %u, DMA 최대 블록 %u",
                 ROT_DMA_BYTES, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
        return false;
    }
    ESP_LOGI(TAG, "내부 DMA 전송 버퍼 확보: %d bytes @%p (내부 여유 %u, DMA 최대 블록 %u)", ROT_DMA_BYTES,
             (void *)s_dma_buf, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    return true;
}

/* ---------------- 회전 슬롯 (폴백) ---------------- */

static bool ensure_slots(void)
{
    if (s_slot[0] != NULL) {
        return true;
    }
    for (int i = 0; i < ROT_SLOTS; i++) {
        s_slot[i] = (uint16_t *)heap_caps_aligned_alloc(ROT_CACHE_LINE, ROT_SLOT_BYTES,
                                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_slot[i] == NULL) {
            ESP_LOGE(TAG, "회전 슬롯 %d/%d 할당 실패 (%d bytes, PSRAM 확인)", i + 1, ROT_SLOTS,
                     ROT_SLOT_BYTES);
            for (int k = 0; k <= i; k++) {
                if (s_slot[k] != NULL) {
                    heap_caps_free(s_slot[k]);
                    s_slot[k] = NULL;
                }
            }
            return false;
        }
    }
    s_slot_next = 0;
    ESP_LOGI(TAG, "회전 슬롯 %d개 준비 (PSRAM %d KB x %d)", ROT_SLOTS, ROT_SLOT_BYTES / 1024,
             ROT_SLOTS);
    return true;
}

static uint32_t s_csync_errors = 0; /* /api/info 진단: 캐시 동기화 실패 횟수 */

/* CPU가 PSRAM 버퍼(회전 슬롯 또는 LVGL 드로우 버퍼 color_map)에 쓴 내용을 DMA가 읽을 수 있게 캐시를 넘긴다.
   내부 SRAM이면 아무 일도 하지 않는다. */
static void slot_cache_writeback(const void *buf, size_t bytes)
{
    if (buf == NULL || bytes == 0 || !esp_ptr_external_ram(buf)) {
        return;
    }
    const uintptr_t start = (uintptr_t)buf;
    const uintptr_t aligned = start & ~(uintptr_t)(ROT_CACHE_LINE - 1);
    size_t size = (size_t)(start - aligned) + bytes;
    size = (size + ROT_CACHE_LINE - 1) & ~(size_t)(ROT_CACHE_LINE - 1);
    const esp_err_t err = esp_cache_msync((void *)aligned, size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    if (err != ESP_OK) {
        s_csync_errors++;
        if (s_csync_errors == 1 || (s_csync_errors % 100) == 0) {
            ESP_LOGW(TAG, "드로우 버퍼 캐시 동기화 실패: %s (누적 %u회)", esp_err_to_name(err),
                     (unsigned)s_csync_errors);
        }
    }
}

/*
 * LVGL 조각(논리 좌표 w×h, packed 16비트)을 패널 좌표로 돌려 dst에 채운다.
 * 90° / 270°는 전치(transpose), 180°는 상하·좌우 반전이다.
 *  90° : X = N-1-v, Y = u   → dst[i][h-1-j] = src[j][i]
 *  180°: X = N-1-u, Y = N-1-v → dst[h-1-j][w-1-i] = src[j][i]
 *  270°: X = v,     Y = N-1-u → dst[w-1-i][j]   = src[j][i]
 */
static void rotate_tile(int rot, const uint16_t *src, int w, int h, uint16_t *dst)
{
    if (rot == 180) {
        for (int j = 0; j < h; j++) {
            const uint16_t *s = src + (size_t)j * (size_t)w;
            uint16_t *d = dst + (size_t)(h - 1 - j) * (size_t)w;
            for (int i = 0; i < w; i++) {
                d[w - 1 - i] = s[i];
            }
        }
    } else if (rot == 90) {
        for (int i = 0; i < w; i++) {
            uint16_t *d = dst + (size_t)i * (size_t)h;
            const uint16_t *s = src + i;
            for (int j = 0; j < h; j++) {
                d[h - 1 - j] = s[(size_t)j * (size_t)w];
            }
        }
    } else { /* 270 */
        for (int i = 0; i < w; i++) {
            uint16_t *d = dst + (size_t)(w - 1 - i) * (size_t)h;
            const uint16_t *s = src + i;
            for (int j = 0; j < h; j++) {
                d[j] = s[(size_t)j * (size_t)w];
            }
        }
    }
}

/* 논리 영역(x1,y1)-(x2,y2) exclusive → 패널 영역 exclusive */
static void rotated_area(int rot, int x1, int y1, int x2, int y2,
                         int *px1, int *py1, int *px2, int *py2)
{
    if (rot == 90) {
        *px1 = ROT_N - y2;
        *py1 = x1;
        *px2 = ROT_N - y1;
        *py2 = x2;
    } else if (rot == 180) {
        *px1 = ROT_N - x2;
        *py1 = ROT_N - y2;
        *px2 = ROT_N - x1;
        *py2 = ROT_N - y1;
    } else { /* 270 */
        *px1 = y1;
        *py1 = ROT_N - x2;
        *px2 = y2;
        *py2 = ROT_N - x1;
    }
}

/* ---------------- 어댑터 draw_bitmap 훅 ---------------- */

/**
 * @brief esp_lv_adapter의 esp_lcd_panel_draw_bitmap 대체 콜백
 *
 * color_map은 어댑터가 행 압축 + RGB565 바이트 스왑을 마친 '패널 순서' 조각이다.
 * stride는 항상 w*2(packed)이고, (x_start, y_start)는 논리 좌표, (x_end, y_end)는 exclusive다.
 * 전송을 시작했으면 ESP_OK(완료는 trans_done ISR → flush_ready), 못 했으면 오류를 돌려준다
 * (그때는 어댑터가 flush_ready를 직접 부른다).
 */
static esp_err_t draw_bitmap_cb(lv_display_t *disp, esp_lcd_panel_handle_t panel,
                                int x_start, int y_start, int x_end, int y_end,
                                const void *color_map, void *user_ctx)
{
    (void)disp;
    (void)user_ctx;

    if (panel == NULL || color_map == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    const int w = x_end - x_start;
    const int h = y_end - y_start;
    if (w <= 0 || h <= 0 || x_start < 0 || y_start < 0 || x_end > ROT_N || y_end > ROT_N) {
        ESP_LOGW(TAG, "flush 영역이 화면 밖: (%d,%d)-(%d,%d)", x_start, y_start, x_end, y_end);
        return ESP_ERR_INVALID_ARG;
    }

    const int rot = s_rot;
    const size_t bytes = (size_t)w * (size_t)h * 2;
    if (bytes > s_tile_max) {
        s_tile_max = (uint32_t)bytes;
    }

    int px1 = x_start, py1 = y_start, px2 = x_end, py2 = y_end;
    if (rot != 0) {
        rotated_area(rot, x_start, y_start, x_end, y_end, &px1, &py1, &px2, &py2);
    }

    /* v0.4.6: 내부 DMA RAM 버퍼로 복사(0°) 또는 회전(90/180/270°)해서 넘긴다.
       TX 버퍼가 내부 DMA 가능 주소면 spi_master는 청크(최대 32,768B)마다 임시 내부 DMA 버퍼를
       heap_caps_aligned_alloc 하지 않으므로 ESP_ERR_NO_MEM(257)이 나지 않는다. */
    if (s_dma_buf != NULL && bytes <= ROT_DMA_BYTES) {
        if (rot == 0) {
            memcpy(s_dma_buf, color_map, bytes);
        } else {
            rotate_tile(rot, (const uint16_t *)color_map, w, h, s_dma_buf);
        }
        const esp_err_t err = esp_lcd_panel_draw_bitmap(panel, px1, py1, px2, py2, s_dma_buf);
        if (err != ESP_OK) {
            s_errors++;
            s_last_err = (int)err;
            if (s_errors == 1 || (s_errors % 100) == 0) {
                ESP_LOGE(TAG, "화면 조각 전송 실패(DMA 버퍼, %d°): %s (누적 %u회)", rot,
                         esp_err_to_name(err), (unsigned)s_errors);
            }
            return err;
        }
        s_tiles++;
        s_dma_tiles++;
        return ESP_OK;
    }

    /* 폴백 (v0.4.5 이전 PSRAM 경로): 내부 DMA 버퍼가 없거나 조각이 48,000B보다 클 때만 쓴다.
       PSRAM color_map을 넘기므로 spi_master 임시 DMA 버퍼 할당이 필요해 내부 DMA RAM이
       부족하면 ESP_ERR_NO_MEM이 날 수 있다. */

    /* 0°: 조각을 그대로 넘긴다. 단, 어댑터 기본 flush 와 달리 PSRAM 드로우 버퍼(color_map)의
       캐시부터 PSRAM으로 내려보낸 뒤 전송한다 (v0.4.5: 청크 경계 꼬리 줄 잔상 제거). */
    if (rot == 0) {
        slot_cache_writeback(color_map, bytes);
        const esp_err_t err = esp_lcd_panel_draw_bitmap(panel, x_start, y_start, x_end, y_end,
                                                        color_map);
        if (err != ESP_OK) {
            s_errors++;
            s_last_err = (int)err;
            if (s_errors == 1 || (s_errors % 100) == 0) {
                ESP_LOGE(TAG, "화면 조각 전송 실패(0° 폴백): %s (누적 %u회)", esp_err_to_name(err),
                         (unsigned)s_errors);
            }
            return err;
        }
        s_tiles++;
        return ESP_OK;
    }

    if (bytes > ROT_SLOT_BYTES) {
        s_skips++;
        if (s_skips == 1 || (s_skips % 100) == 0) {
            ESP_LOGW(TAG, "조각이 슬롯보다 큼(%d bytes > %d) — 건너뜀 (누적 %u회)", (int)bytes,
                     ROT_SLOT_BYTES, (unsigned)s_skips);
        }
        return ESP_ERR_NOT_ALLOWED;
    }
    if (!ensure_slots()) {
        s_skips++;
        return ESP_ERR_NOT_ALLOWED;
    }

    uint16_t *slot = s_slot[s_slot_next];
    s_slot_next = (s_slot_next + 1) % ROT_SLOTS;

    rotate_tile(rot, (const uint16_t *)color_map, w, h, slot);
    slot_cache_writeback(slot, bytes);

    const esp_err_t err = esp_lcd_panel_draw_bitmap(panel, px1, py1, px2, py2, slot);
    if (err != ESP_OK) {
        s_errors++;
        s_last_err = (int)err;
        if (s_errors == 1 || (s_errors % 100) == 0) {
            ESP_LOGE(TAG, "화면 조각 전송 실패(%d°): %s (누적 %u회)", rot, esp_err_to_name(err),
                     (unsigned)s_errors);
        }
        return err;
    }
    s_tiles++;
    return ESP_OK;
}

/* ---------------- 어댑터 flush 훅 등록/해제 ---------------- */

/*
 * v0.4.5: draw_bitmap 훅은 **모든 방향(0° 포함)** 에서 유지한다.
 *   - 0°  : color_map 캐시를 PSRAM으로 내려보낸 뒤 그대로 패널에 전송 (회전 없음)
 *   - 90/180/270°: color_map을 회전 슬롯에 옮겨 담고 캐시를 내려보낸 뒤 전송
 * v0.4.4는 0°에서 훅을 떼어 어댑터 기본 flush를 탔는데, 그 경로(lvgl_bridge_v9.c
 * display_bridge_v9_flush_default)는 color_map에 esp_cache_msync를 하지 않는다.
 * (v8 브리지의 partial 경로는 display_cache_msync_range(color_map,...)를 한다.)
 */
static void rot_set_hook(bool on)
{
    if (s_disp == NULL || on == s_hook_on) {
        return;
    }
    esp_lv_adapter_draw_bitmap_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    if (on) {
        cbs.custom_draw_bitmap = draw_bitmap_cb;
    }
    const esp_err_t err = esp_lv_adapter_set_draw_bitmap_callbacks(s_disp, &cbs, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "draw_bitmap 훅 %s 실패: %s", on ? "등록" : "해제", esp_err_to_name(err));
        return;
    }
    s_hook_on = on;
    ESP_LOGI(TAG, "화면 flush 경로 → %s", on ? "draw_bitmap 훅(0° 캐시 writeback + 회전 조각)" : "어댑터 기본 경로");
}

/* ---------------- 터치 ---------------- */

/* 터치 read 콜백 래퍼: 패널 좌표 → 논리 좌표 (화면 회전의 역변환) */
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

    /* v0.4.4: 모든 무효화 영역을 가로 전체 폭 밴드로 펼친다 (BSP 라운더 뒤에 실행되도록 나중에 등록) */
    lv_display_add_event_cb(s_disp, area_rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    s_rot = rot_load_nvs();
    s_auto_rot = auto_rot_load_nvs();
    s_rot_swap = rot_swap_load_nvs();

    if (!s_rgb565) {
        ESP_LOGW(TAG, "RGB565가 아니라 소프트웨어 회전을 켤 수 없습니다 (0° 고정)");
        s_rot = 0;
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

    if (s_rgb565) {
        /* v0.4.6: Wi-Fi·음성 시작 전인 지금 내부 DMA RAM에 화면 전송 버퍼(48,000B)를 먼저 잡는다 */
        if (!ensure_dma_buf()) {
            ESP_LOGW(TAG, "내부 DMA 전송 버퍼 없음 — PSRAM 조각 경로로 폴백 (ESP_ERR_NO_MEM 가능)");
        }
        /* v0.4.5: 0°도 훅을 건다 (내부 DMA 버퍼 전송 / 캐시 writeback 후 전송) */
        rot_set_hook(true);
        if (s_rot != 0) {
            const bool can_rot = (s_dma_buf != NULL) || ensure_slots();
            if (!can_rot) {
                ESP_LOGW(TAG, "회전 전송 버퍼가 없어 0°로 시작합니다");
                s_rot = 0;
            } else if (!s_hook_on) {
                s_rot = 0; /* 훅을 못 걸면 회전을 끄고 0°으로 */
            }
        }
        if (!s_hook_on && s_rot == 0) {
            ESP_LOGW(TAG, "draw_bitmap 훅을 걸지 못했습니다 — 회전 불가, 0° 기본 flush로 동작");
        }
    }

    ESP_LOGI(TAG, "화면 방향 %d° · 자동 회전 %s%s (v0.4.7: 기본 ON·실측 축 보정, 내부 DMA 전송 버퍼 %s, 터치 래퍼 %s)",
             s_rot, s_auto_rot ? "ON" : "OFF", s_rot_swap ? " · 좌우 반전" : "",
             (s_dma_buf != NULL) ? "준비" : "없음", s_orig_read != NULL ? "설치" : "없음");
}

bool screen_rot_set(int deg)
{
    if (!rot_valid(deg)) {
        return false;
    }
    if (!s_ready || !s_rgb565) {
        return false;
    }
    if (deg != 0) {
        if (s_dma_buf == NULL && !ensure_slots()) {
            ESP_LOGW(TAG, "회전 전송 버퍼가 없어 화면 방향을 바꾸지 않습니다");
            return false;
        }
    }
    rot_set_hook(true); /* v0.4.5: 0°도 훅 유지 */
    if (s_hook_on == false) {
        ESP_LOGW(TAG, "draw_bitmap 훅이 없어 화면 방향을 바꾸지 않습니다");
        if (deg != 0) {
            return false;
        }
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
    if (!s_ready || !s_rgb565) {
        return false;
    }
    if (deg == s_rot) {
        return true;
    }
    if (deg != 0) {
        if (s_dma_buf == NULL && !ensure_slots()) {
            return false;
        }
    }
    rot_set_hook(true); /* v0.4.5: 0°도 훅 유지 */
    if (!s_hook_on && deg != 0) {
        return false;
    }
    s_rot = deg;
    ui_redraw_all();
    ESP_LOGI(TAG, "화면 방향 자동 전환 → %d°", deg);
    return true;
}

uint32_t screen_rot_frames(void)
{
    return s_tiles;
}

uint32_t screen_rot_skips(void)
{
    return s_skips;
}

uint32_t screen_rot_errors(void)
{
    return s_errors;
}

int screen_rot_last_error(void)
{
    return s_last_err;
}

uint32_t screen_rot_csync_errors(void)
{
    return s_csync_errors;
}

uint32_t screen_rot_tile_max(void)
{
    return s_tile_max;
}

bool screen_rot_dma_ok(void)
{
    return s_dma_buf != NULL;
}

uint32_t screen_rot_dma_bytes(void)
{
    return ROT_DMA_BYTES;
}

uint32_t screen_rot_dma_tiles(void)
{
    return s_dma_tiles;
}
