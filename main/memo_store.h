#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

/*
 * 음성메모 저장소 (v0.4.0) — SPIFFS 파티션 "storage"를 /storage에 마운트하고
 * /storage/memos/memo_NNNN.wav · memo_NNNN.txt 로 최근 MEMO_MAX_FILES개를 보관한다.
 */

typedef struct {
    int id;                    /* 1부터 증가하는 메모 번호 */
    size_t size;               /* WAV 바이트 수 */
    char text[MEMO_TEXT_MAX];  /* STT 변환 텍스트 (없으면 "") */
} memo_info_t;

/* SPIFFS 마운트 + 폴더 준비. 실패하면 false (기능 비활성) */
bool memo_store_init(void);
bool memo_store_mounted(void);

int memo_store_count(void); /* 저장된 메모 개수 (최대 MEMO_MAX_FILES) */

/* index 0 = 가장 최근 메모 */
bool memo_store_get(int index, memo_info_t *out);

/* WAV 저장 (오래된 것부터 정리). 성공하면 새 id(>=1), 실패하면 -1 */
int memo_store_save(const uint8_t *wav, size_t len, const char *text);

bool memo_store_set_text(int id, const char *text);

/* WAV 전체를 PSRAM 버퍼로 읽는다. *out은 heap_caps_free()로 해제 */
bool memo_store_read(int id, uint8_t **out, size_t *len);

/* 파일 경로 만들기 (ext: "wav" 또는 "txt") */
bool memo_store_path(int id, const char *ext, char *out, size_t out_len);
