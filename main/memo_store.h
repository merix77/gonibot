#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

/*
 * 음성메모 저장소 (v0.4.0, v0.4.8 수정, v0.5.0 SD카드 우선)
 *  - v0.5.0: FAT32 SD카드가 꽂혀 있으면 BSP `bsp_sdcard_mount()`로 /sdcard에 먼저 마운트하고
 *    /sdcard/memo_NNNN.wav · memo_NNNN.txt · wake_reply.wav(호출 응답 캐시)를 SD카드에 저장한다.
 *    SD카드가 없거나 마운트에 실패할 때만 예전처럼 SPIFFS 파티션 "storage"를 /storage에 마운트한다.
 *  - v0.4.8: SPIFFS는 폴더(mkdir)를 지원하지 않으므로 하위 폴더 없이 마운트 뿌리에 저장한다.
 */

typedef struct {
    int id;                    /* 1부터 증가하는 메모 번호 */
    size_t size;               /* WAV 바이트 수 */
    char text[MEMO_TEXT_MAX];  /* STT 변환 텍스트 (없으면 "") */
} memo_info_t;

/* 저장소 마운트(SD카드 우선 → SPIFFS 폴백). 실패하면 false (기능 비활성) */
bool memo_store_init(void);
bool memo_store_mounted(void);
/* v0.5.0: 지금 SD카드에 저장 중인지(아니면 SPIFFS) */
bool memo_store_on_sd(void);
/* 지금 쓰는 저장소 뿌리 경로: "/sdcard" 또는 "/storage" */
const char *memo_store_root(void);

int memo_store_count(void); /* 저장된 메모 개수 (SPIFFS 최대 3, SD 최대 20) */

/* index 0 = 가장 최근 메모 */
bool memo_store_get(int index, memo_info_t *out);

/* WAV 저장 (오래된 것부터 정리). 성공하면 새 id(>=1), 실패하면 -1 */
int memo_store_save(const uint8_t *wav, size_t len, const char *text);

bool memo_store_set_text(int id, const char *text);

/* WAV 전체를 PSRAM 버퍼로 읽는다. *out은 heap_caps_free()로 해제 */
bool memo_store_read(int id, uint8_t **out, size_t *len);

/* 파일 경로 만들기 (ext: "wav" 또는 "txt") */
bool memo_store_path(int id, const char *ext, char *out, size_t out_len);

/* v0.5.0: 저장소 뿌리에 이름 그대로 둔 캐시 파일 경로 (예: "wake_reply.wav" → /sdcard/wake_reply.wav)
 *  아직 마운트 전이면 마운트를 시도하고, 실패하면 /storage 경로를 돌려준다. */
bool memo_store_cache_path(const char *name, char *out, size_t out_len);

/* v0.4.8 진단 — 마지막 저장 실패 사유, 저장소 전체/남은 바이트 (/api/info·웹에 표시)
 * v0.9.6: 반환형을 size_t(ESP32 32bit) → uint64_t로 고친다. 128GB SD카드의 실제 용량
 *  (119.1GB = 127,865,454,592B)이 32bit size_t로 잘려 3.1GB로 표시되던 문제. */
const char *memo_store_last_error(void);
uint64_t memo_store_free_bytes(void);
uint64_t memo_store_total_bytes(void);

/* v0.9.6: 바이트 → KB/MB 변환 (uint64_t 유지 — 32bit로 잘리지 않는다. 호스트 단위 시험 대상) */
uint64_t memo_kb_of(uint64_t bytes);
uint32_t memo_kb_u32(uint64_t bytes); /* 32bit 표시 필드용 — 넘치면 UINT32_MAX로 포화 */

/* v0.6.6: SD카드 마운트 진단 — 실패한 esp_err_t 이름("ESP_FAIL" 등), 코드, errno, 원인 힌트.
 *  마운트에 성공했으면 이름은 빈 문자열, 힌트는 "정상 (SD카드 마운트됨)". */
const char *memo_store_sd_error_name(void);
int memo_store_sd_error_code(void);
int memo_store_sd_errno(void);
const char *memo_store_sd_error_hint(void);
