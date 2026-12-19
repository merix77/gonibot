#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/*
 * v0.9.3 — SD카드 음성 녹음 메모 보관함 (main/voice_memo.c)
 *
 *  - 저장 위치: /sdcard/voice_memos/<이름>.wav — 표준 PCM WAV(16kHz · 16bit · mono)라
 *    PC·브라우저 <audio>에서 바로 재생/다운로드된다.
 *  - 이름: 시각이 맞으면 "YYYYMMDD_HHMMSS.wav"(같은 초에 두 개면 …_2.wav),
 *          시각이 없으면 부팅 뒤 경과 시간 기반 "rec_000123.wav".
 *  - SD카드가 없거나 SPIFFS 폴백이면 장문 WAV를 쓰지 않는다(저장 거절) — SPIFFS 는 매우 작다.
 *  - 녹음은 별도 태스크(vm)가 250ms 조각으로 SD카드에 바로 흘려 쓰고(메모리 절약),
 *    끝나면 RIFF/data 크기를 실제 길이로 고쳐 쓴다. 그래서 120초(약 3.8MB)도 PSRAM 을 잡지 않는다.
 *  - 목록은 디렉터리를 훑어 만든다(별도 index.json 없음) — 시각·길이·크기는 이름과 파일 크기로 계산.
 */

#define VM_DIR           "/sdcard/voice_memos"
#define VM_NAME_MAX      40    /* "20261219_162345.wav" + 접미사 여유 */
#define VM_PATH_MAX      80
#define VM_MAX_KEEP      2000  /* 보관 건수 상한 (넘으면 가장 오래된 것 삭제) */
#define VM_MIN_FREE      (500u * 1024u * 1024u) /* 저장 뒤 이만큼은 SD카드에 남긴다 (500MB) */
#define VM_MIN_DATA      16000 /* 0.5초(8000샘플 × 2바이트)보다 짧으면 저장하지 않는다 */
#define VM_LIST_MAX_DEFAULT 60 /* 웹 목록 기본 건수 */

typedef struct {
    char name[VM_NAME_MAX]; /* 파일 이름 (경로 아님) */
    uint32_t size;          /* WAV 전체 바이트 */
    uint32_t dur_ds;        /* 길이 (0.1초 단위) */
    int64_t  sort_key;      /* 최신순 정렬 키 (이름의 시각 YYYYMMDDHHMMSS, 없으면 파일 mtime) */
} vm_item_t;

/* ---------- 이름·경로·헤더 (순수 함수 — 호스트 단위 시험 대상) ---------- */

/* 44바이트 표준 PCM WAV 헤더를 dst 에 쓴다. data_bytes = PCM 바이트 수. 쓴 바이트 수(44) */
size_t vm_wav_header(uint8_t *dst, size_t cap, uint32_t data_bytes);

/* 시각 기반 이름: "YYYYMMDD_HHMMSS.wav". seq>0 이면 "…_<seq>.wav" */
bool vm_time_name(char *out, size_t cap, int year, int mon, int mday, int hh, int mi, int ss, uint32_t seq);

/* 부팅 경과 시간 기반 이름: "rec_000123.wav" (초) */
bool vm_seq_name(char *out, size_t cap, uint32_t seconds);

/* 웹·API 에서 받은 이름이 안전한가 — ".."·경로 구분자·허용 밖 문자·".wav" 아님을 모두 막는다 */
bool vm_safe_name(const char *name);

/* 디렉터리 + 이름 → 전체 경로. 안전하지 않은 이름이면 false */
bool vm_path_of(const char *dir, const char *name, char *out, size_t cap);

/* 이름에서 시각을 읽는다 (시각 기반 이름이면 true). rec_… 이면 false */
bool vm_name_time(const char *name, int *year, int *mon, int *mday, int *hh, int *mi, int *ss);

/* WAV 머리말의 data 크기로 길이(0.1초)를 구한다. data_bytes=0 이면 0 */
uint32_t vm_dur_ds(uint32_t data_bytes);

/* 파일의 RIFF/data 크기를 실제 파일 길이에 맞춰 고쳐 쓴다 (녹음이 끊겨도 재생 가능하게).
 * 성공하면 true, data_bytes 에 고친 PCM 바이트 수를 넣는다. */
bool vm_finalize_file(const char *path, uint32_t *data_bytes);

/* ---------- 보관함 (SD카드: /sdcard/voice_memos) ---------- */

/* 저장소·태스크 준비 (여러 번 불러도 안전). SD 미인식이면 false */
bool vm_init(void);
bool vm_ready(void);                 /* SD카드가 마운트돼 녹음/보관이 가능한가 */
const char *vm_dir(void);            /* 지금 쓰는 폴더 경로 (SD 없으면 "") */
const char *vm_last_error(void);

/* 최신순 목록. out 에 최대 max 개. 돌려주는 값 = 채운 개수, total_out = 전체 건수 */
int vm_list(vm_item_t *out, int max, int *total_out);
int vm_count(void);
uint64_t vm_total_bytes(void);

/* 이름으로 삭제. all=true 면 전부 삭제. 돌려주는 값 = 지운 개수 */
int vm_delete(const char *name);
int vm_delete_all(void);

/* ---------- 녹음 (별도 태스크가 마이크를 잡고 250ms 조각으로 SD에 흘려 쓴다) ---------- */

typedef enum {
    VM_REC_IDLE = 0,
    VM_REC_RECORDING,
    VM_REC_SAVED,
    VM_REC_CANCELLED,
    VM_REC_TOO_SHORT,
    VM_REC_NO_SD,
    VM_REC_ERROR,
} vm_rec_status_t;

typedef struct {
    vm_rec_status_t status;
    char name[VM_NAME_MAX];
    uint32_t dur_ds;
    uint32_t bytes;
    char error[96];
} vm_rec_result_t;

/* 녹음 시작 요청. max_sec<=0 이면 VOICE_MEMO_MAX_SEC. SD 없으면 즉시 false(NO_SD) */
bool vm_rec_start(int max_sec);
/* 진행 중이면 저장하고 멈춘다 / 저장하지 않고 버린다 */
void vm_rec_stop(void);
void vm_rec_cancel(void);
bool vm_rec_active(void);
uint32_t vm_rec_elapsed_ms(void); /* 진행 중 경과 시간(ms) */

/* 녹음 태스크가 끝날 때까지 기다린다(최대 timeout_ms). 끝났으면 true + out */
bool vm_rec_wait(vm_rec_result_t *out, uint32_t timeout_ms);
