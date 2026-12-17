#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/* SNTP(KST) 시각 동기화 + NVS에 마지막 시각 저장/복원
 * 모든 함수는 LVGL과 무관하게 어디서든 호출할 수 있다. */

void timesync_start(void);          /* SNTP 시작 (여러 번 호출해도 안전) */
void timesync_kick(void);           /* v0.4.2: 아직 시각을 못 맞췄으면 즉시 재요청 (Wi-Fi 연결 시 호출, 30초에 한 번) */
bool timesync_set_from_http_date(const char *hdr); /* v0.4.4: HTTP Date 헤더("Thu, 17 Dec 2026 05:36:21 GMT")로 즉시 동기화 */
bool timesync_synced(void);         /* 이번 부팅에서 SNTP 동기화가 됐는지 */
bool timesync_valid(void);          /* 시계로 쓸 만한 시각인지 (2024년 이후) */
const char *timesync_source(void);  /* v0.4.5: 지금 시각의 출처 — "none"|"nvs"|"sntp"|"http" */

void timesync_restore(void);        /* 부팅 직후: NVS에 저장된 마지막 시각으로 시계 세팅 */
void timesync_save_throttled(void); /* 5분에 한 번만 NVS에 현재 시각 저장 */

time_t timesync_epoch(void);        /* 현재 UTC epoch */
void timesync_kst_tm(struct tm *out); /* KST(UTC+9) 기준 연/월/일/시/분/초/요일 */
