#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/*
 * 화면 방향 0° / 90° / 180° / 270°  (v0.4.6: 내부 DMA RAM 전송 버퍼로 ESP_ERR_NO_MEM 257 제거)
 *
 * v0.4.6:
 *   - screen_rot_init()에서 Wi-Fi·음성 시작 전에 내부 DMA RAM에 480×50×2 = 48,000B 버퍼를
 *     64B 정렬로 미리 잡는다(heap_caps_aligned_alloc(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)).
 *   - draw_bitmap 훅에서 0°는 그 버퍼로 memcpy, 90/180/270°는 직접 회전해 그 버퍼로 전송한다.
 *     TX 버퍼가 내부 DMA 가능 주소이면 spi_master(esp_lcd_panel_io_spi, psram_dma_direct=0)가
 *     청크(최대 32,768B)마다 내부 DMA 임시 버퍼를 잡지 않아 ESP_ERR_NO_MEM(257)이 사라진다.
 *     LVGL은 flush_ready 전까지 다음 flush를 부르지 않으므로 버퍼 하나로 충분하다.
 *   - 내부 버퍼가 없거나 조각이 48,000B를 넘을 때만 v0.4.5의 PSRAM 경로로 폴백한다.
 *
 * v0.4.5:
 *   - 0°에서도 esp_lv_adapter draw_bitmap 훅을 유지한다. 0° 분기는 color_map(LVGL 드로우 버퍼,
 *     PSRAM)의 캐시를 esp_cache_msync(C2M)로 먼저 내려보낸 뒤 esp_lcd_panel_draw_bitmap으로
 *     전송한다. v0.4.4의 어댑터 기본 flush(lvgl_bridge_v9.c display_bridge_v9_flush_default)는
 *     color_map에 esp_cache_msync를 하지 않아, 480×44 밴드가 SPI 32,768B 청크 경계에 걸칠 때
 *     꼬리 줄에 이전 화면(날짜 글씨 아래줄)이 남았다.
 *
 * v0.4.4:
 *   - LV_EVENT_INVALIDATE_AREA 에서 모든 무효화 영역을 가로 전체(0..479)로 펼친다.
 *     → flush 창은 항상 x=0, w=480, 50행 이하 밴드(480×50×2 = 48,000B = 드로우 버퍼 크기).
 *     → 좁은 부분 창(w<480)에서 생기던 0° 깨짐(녹음 버튼·하단 안내줄)이 생길 여지를 없앤다.
 *   - (v0.4.4 이력) 0°에서는 훅을 떼어 어댑터 기본 flush를 탔으나, v0.4.5에서 다시 유지한다.
 *
 * 이 보드의 AMOLED 컨트롤러 CO5300(QSPI)은 esp_lv_adapter가 회전을 적용하지 않는
 * 인터페이스(ESP_LV_ADAPTER_PANEL_IF_OTHER)이고, BSP의 bsp_display_rotation_set()도
 * MADCTL만 바꿀 뿐 터치 좌표를 돌려 주지 않는다. 그래서 회전은 펌웨어가 맡는다.
 *
 * v0.4.0~v0.4.1은 LVGL flush 콜백에서 조각을 돌려 보냈다. 그 단계는 어댑터가 아직
 * 행 압축·RGB565 바이트 스왑을 하기 전이라 stride 규칙과 부딪혀 줄무늬·잔상이 남았다.
 * v0.4.2는 반대로 480×480 전체 프레임(460,800 bytes)을 모아 한 번에 내려보냈는데,
 * 실기기에서 상태줄 아래가 연분홍 단색으로 덮였다.
 *
 * v0.4.3은 조각 하나를 그대로 한 번에 내려보낸다(어댑터가 원래 쓰는 전송 모양 그대로).
 *   - rot == 0 : 어댑터가 넘긴 color_map(packed, stride = w*2)을 회전 없이 그대로 전송.
 *                v0.3.0에서 픽셀 하나도 깨지지 않았던 경로다.
 *   - rot != 0 : 같은 color_map을 순환 슬롯(PSRAM 480×80×2 × 3)에 패널 좌표로 돌려 넣고,
 *                회전된 창 하나로 전송한다. 슬롯은 esp_cache_msync로 캐시를 넘긴다.
 *                조각 크기는 LVGL 드로우 버퍼(480×50×2)를 넘지 않아 전송 한계에 걸리지 않는다.
 * 어댑터의 준비 단계(행 압축·바이트 스왑)는 LVGL 버퍼에 대해 정상 동작하고,
 * 우리는 완성된 "패널 순서 조각"만 읽는다. stride·버퍼 소유권을 건드리지 않으며,
 * 전송 완료(전송 1회 : trans_done ISR 1회 : flush_ready 1회)도 어댑터 것을 그대로 쓴다.
 *
 * 터치 read 콜백은 화면 회전의 역변환이라 "보이는 곳 = 눌리는 곳"이 항상 맞는다.
 * 설정 값은 NVS("rot"/"auto_rot"/"rot_swap")에 저장되어 부팅 후에도 유지된다.
 */

/* bsp_display_start() 직후, LVGL 락을 잡은 상태에서 한 번 호출 */
void screen_rot_init(lv_display_t *disp);

/* 0 / 90 / 180 / 270 중 하나로 설정 (NVS 저장 + 화면 전체 다시 그리기).
 * 수동 설정이므로 자동 회전은 OFF로 저장된다 (v0.4.0).
 * 다른 태스크(웹 서버)에서 호출해도 된다. */
bool screen_rot_set(int deg);

int screen_rot_get(void);

/* ---- v0.4.0 자동 회전 (QMI8658) ----
 * v2.0.4: 부팅 시 항상 ON으로 시작한다 (auto_rot_load_nvs()가 NVS auto_rot2 값을 무시 — 매 부팅 ON).
 * 자동 회전 태스크는 screen_rot_set_auto()로 방향만 바꾼다 (NVS에 방향을 쓰지 않아
 * 기기를 돌릴 때마다 플래시에 쓰지 않는다). */
bool screen_rot_auto_get(void);          /* 자동 회전 설정 (부팅 시 true) */
bool screen_rot_auto_set(bool on);       /* 저장 + 설정 */
bool screen_rot_set_auto(int deg);       /* 자동 전환: NVS 저장 없이 적용 */

/* ---- v0.4.1 자동 회전 축·장착 방향 보정 ----
 * 센서 축은 실측(스피커 위 정방향에서 ax ≈ -1.0g, 눌혔을 때 az ≈ +1.0g)에 맞춰
 * autorot.c의 classify에 반영했다. 보드를 돌렸을 때 90°/270°가 반대로 보이면
 * 웹 [자동 회전 좌우 반전] 버튼(/api/autorot?swap=1)으로 90°↔270°만 바꿀 수 있다.
 * 값은 NVS("rot_swap")에 저장되고 기본값은 OFF다. */
bool screen_rot_swap_get(void);
bool screen_rot_swap_set(bool on);

/* 진단용 (/api/status)
 *  v0.4.3부터 "프레임"이 아니라 "조각(타일)" 단위로 센다. */
uint32_t screen_rot_frames(void);      /* 패널로 성공적으로 내보낸 조각 수 */
uint32_t screen_rot_skips(void);       /* 슬롯에 안 들어가 건너뛴 조각 수 */
uint32_t screen_rot_errors(void);      /* esp_lcd_panel_draw_bitmap 실패 횟수 */
int screen_rot_last_error(void);       /* 마지막 실패 esp_err_t (0 = 없음) */
uint32_t screen_rot_tile_max(void);    /* 지금까지 본 가장 큰 조각 (bytes) */
uint32_t screen_rot_csync_errors(void); /* v0.4.5: esp_cache_msync 실패 횟수 */

/* v0.4.6: 내부 DMA 전송 버퍼 진단 */
bool screen_rot_dma_ok(void);          /* 내부 DMA 버퍼 확보 여부 */
uint32_t screen_rot_dma_bytes(void);   /* 버퍼 크기 (48,000) */
uint32_t screen_rot_dma_tiles(void);   /* 내부 DMA 버퍼로 내보낸 조각 수 */
