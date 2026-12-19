#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v0.9.3 — 자주 쓰는 멘트·알림 TTS 오프라인 캐시 (main/tts_cache.c)
 *
 *  - audio_tts_speak()가 같은 문구를 다시 읽을 때 OpenAI TTS API를 부르지 않고
 *    SD카드 /sdcard/tts/tts_<64bit해시>_<바이트>.wav 를 바로 재생한다 (비용 0 · 지연 단축).
 *  - 텍스트는 먼저 정규화한다(앞뒤 공백 제거, 줄바꿈·연속 공백을 한 칸으로) — 브리핑 문구처럼
 *    줄바꿈만 다른 같은 말이 다른 캐시로 갈라지지 않게.
 *  - 짧고 반복되는 멘트만 캐시한다(TTS_CACHE_TEXT_MAX 240바이트). 장문 브리핑·일회성 답변은
 *    매번 새로 받으므로 캐시로 SD를 낭비하지 않는다.
 *  - 저장은 .tmp 에 쓴 뒤 rename(원자적) — 재생 중 전원이 꺼져도 반쪽 파일이 남지 않는다.
 *  - 실패(SD 없음·쓰기 실패·용량 초과)는 조용히 건너뛰고 기존 온라인 TTS로 정상 재생한다.
 *  - 상한: TTS_CACHE_MAX_FILES(2000)건 · TTS_CACHE_MAX_BYTES(500MB). 넘으면 오래된 것부터 삭제.
 */

#define TTS_CACHE_DIR        "/sdcard/tts"
#define TTS_CACHE_NAME_MAX   48
#define TTS_CACHE_TEXT_MAX   240u          /* 이보다 긴 문구는 캐시하지 않는다 */
#define TTS_CACHE_FILE_MAX   (2400u * 1024u) /* WAV 한 개 상한 (AUDIO_WAV_BUF_MAX 아래) */
#define TTS_CACHE_MAX_FILES  2000
#define TTS_CACHE_MAX_BYTES  (500u * 1024u * 1024u)

typedef struct {
    int files;
    uint64_t bytes;
    uint32_t hits;
    uint32_t misses;
    int limit_files;
    uint64_t limit_bytes;
    uint32_t text_max;
} tts_cache_stats_t;

/* ---------- 순수 함수 (호스트 단위 시험 대상) ---------- */

/* 공백 정규화: 앞뒤 공백 제거, \t\r\n 등 연속 공백은 한 칸으로. UTF-8 글자 경계는 건드리지 않는다.
 * 돌려주는 값 = out 에 쓴 바이트 수 (cap 을 넘으면 그 지점에서 자르고, 마지막 불완전 글자는 버린다) */
size_t tts_cache_normalize(const char *in, size_t len, char *out, size_t cap);

/* 정규화된 문구 → 캐시 파일 이름 "tts_<16진수 16자리>_<바이트>.wav". 빈 문구·상한 초과면 false */
bool tts_cache_name_for(const char *norm, size_t len, char *out, size_t cap);

/* v0.9.8: 모델·성우 변이(variant, 예: "tts-1-hd/shimmer")까지 해시에 넣은 캐시 이름.
 *  variant가 NULL/빈 문자열이면 tts_cache_name_for와 완전히 같은 이름(예전 캐시 하위 호환).
 *  성우나 모델을 바꾸면 변이가 달라져 예전 성우 캐시를 잘못 재생하지 않는다. */
bool tts_cache_name_for_variant(const char *norm, size_t len, const char *variant, char *out, size_t cap);

/* 캐시 파일 이름이 안전한가 (경로 구분자·.. 차단, tts_…_…​.wav 형식) */
bool tts_cache_safe_name(const char *name);

/* ---------- SD카드 캐시 ---------- */

bool tts_cache_ready(void); /* SD카드 준비 + /sdcard/tts 폴더 */
bool tts_cache_init(void);

/* v0.9.8: 지금 쓰는 TTS 모델·성우 변이를 등록한다 — 이후 tts_cache_key()가 이름 해시에 포함한다. */
void tts_cache_set_variant(const char *model, const char *voice);

/* 문구 → 캐시 키(이름). 캐시 대상이 아니면 false */
bool tts_cache_key(const char *text, size_t len, char *out, size_t cap);

/* 키 파일을 buf 로 읽는다(RIFF 확인). 히트/미스 카운터도 여기서 올린다 */
bool tts_cache_load(const char *key, uint8_t *buf, size_t cap, size_t *out_len);
/* buf 를 키 파일로 저장(.tmp → rename) + 상한 정리 */
bool tts_cache_store(const char *key, const uint8_t *buf, size_t len);

void tts_cache_stats(tts_cache_stats_t *out);
int tts_cache_clear(void); /* 캐시 wav·tmp 전부 삭제, 지운 개수 */
