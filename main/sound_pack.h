#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v0.9.3 — 커스텀 알람 벨소리·효과음 팩 (main/sound_pack.c)
 *
 *  - /sdcard/sounds 폴더의 WAV 를 웹에서 올리고, 알람·호출·딩동 자리에 골라 쓴다(펌웨어 재업로드 없이 교체).
 *  - 선택은 NVS("snd_alarm"/"snd_chime"/"snd_wake")에 저장해 재부팅 뒤에도 유지된다.
 *  - 선택한 파일이 없거나 PCM WAV가 아니거나 재생에 실패하면 부르는 쪽이 기존 기본음으로 폴백한다.
 *    (알람 = v0.9.1 `딩-동, 딩-동` 2연속 audio_play_alarm_chime / 호출 = audio_play_dingdong)
 *  - v0.6.6의 /sdcard/sounds/alarm.wav 업로드도 그대로 쓸 수 있다 — 알람 자리를 고르지 않았으면
 *    alarm.wav 가 있으면 그것을 재생하고, 없으면 기본 딩-동이다(기존 동작 유지).
 *  - 파일 이름은 글자·숫자·'_'·'-'만 + ".wav" 로 제한한다(경로 이동·덮어쓰기 공격 차단).
 */

#define SND_DIR        "/sdcard/sounds"
#define SND_NAME_MAX   48
#define SND_MAX_FILES  32
#define SND_MAX_BYTES  (2u * 1024u * 1024u) /* 업로드 상한 2MB */
#define SND_TMP_FILE   SND_DIR "/upload.tmp"

typedef enum {
    SND_SLOT_ALARM = 0, /* 알람·타이머 울림 */
    SND_SLOT_CHIME = 1, /* 웹 [스피커 테스트] 딩동 자리 */
    SND_SLOT_WAKE  = 2, /* "아리야"로 깨어날 때 */
    SND_SLOT_COUNT = 3,
} snd_slot_t;

typedef struct {
    char name[SND_NAME_MAX];
    uint32_t size;
    bool used_alarm;
    bool used_chime;
    bool used_wake;
} snd_item_t;

/* ---------- 순수 함수 (호스트 단위 시험 대상) ---------- */

bool snd_safe_name(const char *name);                 /* "alarm.wav" 같은 안전한 이름인가 */
bool snd_path_of(const char *dir, const char *name, char *out, size_t cap);
const char *snd_slot_key(snd_slot_t slot);            /* NVS 키 ("snd_alarm"…) */
const char *snd_slot_label(snd_slot_t slot);          /* "알람"·"딩동"·"호출" */
bool snd_slot_from_text(const char *text, snd_slot_t *out); /* "alarm"/"chime"/"wake" */

/* ---------- SD카드 효과음 팩 ---------- */

bool snd_init(void);   /* /sdcard/sounds 준비 (여러 번 호출 안전) */
bool snd_ready(void);
const char *snd_last_error(void);

int snd_list(snd_item_t *out, int max, int *total_out);
int snd_count(void);

/* 슬롯에 쓸 파일 선택. name 이 NULL/""/"default" 이면 기본음으로 되돌린다 */
bool snd_select(snd_slot_t slot, const char *name);
/* 지금 선택된 파일 이름 (없거나 기본음이면 "") */
const char *snd_selected(snd_slot_t slot);

/* 슬롯 소리 재생. 파일이 없거나 실패하면 false — 부르는 쪽이 기본음으로 폴백한다
 *  v0.9.6: 슬롯을 고르지 않았으면 /sdcard/sounds/wake.wav (호출) · alarm.wav (알람) 파일도 찾는다. */
bool snd_play(snd_slot_t slot);

/* v0.9.6: 부팅 때 1회 — /sdcard/sounds 에 내장 전환 차임 wake.wav·think.wav·reply.wav 가 없으면
 *  audio_write_cue_wav()로 같은 소리의 WAV를 만들어 둔다(이미 있는 파일은 덮지 않는다).
 *  이후 PC·웹에서 파일을 바꾸거나 지우면 SD 파일 우선, 없으면 내장 차임으로 폴백한다. */
void snd_seed_defaults(void);

bool snd_delete(const char *name);

/* 업로드 임시 파일 경로(SND_TMP_FILE)와, 임시 파일을 이름으로 확정하기 */
const char *snd_tmp_path(void);
bool snd_install_tmp(const char *name); /* 검증은 부르는 쪽에서 sd_wav_validate_file 로 */

/* 파일 이름을 정하지 않고 올렸을 때 쓸 기본 이름 ("sound_000123.wav") */
bool snd_default_name(char *out, size_t cap, uint32_t seq);
