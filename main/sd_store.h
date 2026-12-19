#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v0.6.6 — 128GB SD카드 활용 4종의 SD카드 쪽 보관/도우미
 *  - 모든 기능은 SD카드(/sdcard)가 마운트된 경우에만 동작한다.
 *    SD카드가 없거나 SPIFFS 폴백이면 sd_store_ready()가 false를 돌려주고,
 *    부르는 쪽(알람음·TTS 캐시·배경·로그)은 조용히 기존 동작을 그대로 쓴다.
 *  - 폴더: /sdcard/sounds (alarm.wav) · /sdcard/tts (TTS 캐시) ·
 *          /sdcard/bg (wallpaper.bin 480x480 RGB565) · /sdcard/logs (gonibot.log)
 */

#define SD_SOUNDS_DIR  "/sdcard/sounds"
#define SD_TTS_DIR     "/sdcard/tts"
#define SD_BG_DIR      "/sdcard/bg"
#define SD_LOGS_DIR    "/sdcard/logs"
#define SD_ALARM_WAV   SD_SOUNDS_DIR "/alarm.wav"
#define SD_ALARM_TMP   SD_SOUNDS_DIR "/alarm.tmp"
#define SD_BG_FILE     SD_BG_DIR "/wallpaper.bin"
#define SD_BG_TMP      SD_BG_DIR "/wallpaper.tmp"
#define SD_LOG_FILE    SD_LOGS_DIR "/gonibot.log"
#define SD_LOG_OLD     SD_LOGS_DIR "/gonibot.log.1"

#define SD_ALARM_MAX_BYTES (2 * 1024 * 1024) /* 커스텀 알람음 업로드 상한 2MB */
#define SD_LOG_MAX_BYTES   (1024 * 1024)     /* 로그 파일 1MB 넘으면 .1로 로테이션 */
#define SD_BG_W            480
#define SD_BG_H            480
#define SD_BG_BYTES        (SD_BG_W * SD_BG_H * 2) /* 460,800바이트 RGB565 */
#define SD_TTS_MAX_BYTES   (2400 * 1024)           /* 이보다 큰 TTS WAV는 캐시하지 않음 */
#define SD_TTS_MAX_FILES   120                     /* 캐시 파일 상한 — 넘으면 가장 오래된 것 삭제 */

/* SD 마운트 뒤 한 번 부른다 (memo_store_init에서 SD 성공 시 호출). 폴더를 만들고 준비되면 true */
void sd_store_init(void);
bool sd_store_ready(void);

/* ---------- 4. 오프라인 자동 로그 (/sdcard/logs/gonibot.log) ---------- */
/* 타임스탬프와 함께 한 줄을 이어 쓴다. 뮤텍스로 보호. SD 준비 전이면 아무것도 하지 않는다. */
void sd_log(const char *fmt, ...);
size_t sd_log_size(void);
/* 파일 뒷부분 max_bytes만 PSRAM 버퍼로 읽어 돌려준다. 없으면 NULL. *out_len에 길이.
 * 반환 포인터는 heap_caps_free()로 해제한다. */
char *sd_log_read_tail(size_t max_bytes, size_t *out_len);
bool sd_log_clear(void);

/* ---------- 2. 커스텀 알람음 (/sdcard/sounds/alarm.wav) ---------- */
bool sd_alarm_sound_exists(void);
size_t sd_alarm_sound_size(void);
const char *sd_alarm_sound_path(void);
void sd_alarm_sound_remove(void);
/* 업로드 받은 임시 파일(SD_ALARM_TMP)의 WAV 머리말을 검사하고 알람음으로 설치한다 */
bool sd_wav_validate_file(const char *path, char *err, size_t errlen);
bool sd_alarm_sound_install(void);

/* ---------- 2. TTS SD 캐시 (/sdcard/tts) ---------- */
uint32_t sd_tts_hash(const char *text, size_t len);
bool sd_tts_cache_path(uint32_t hash, size_t len, char *out, size_t cap);
void sd_tts_cache_saved(void); /* 새로 저장한 뒤 오래된 캐시 정리 */
int sd_tts_cache_count(void);

/* ---------- 3. 대기화면 배경 (/sdcard/bg/wallpaper.bin, NVS "bg_on") ---------- */
bool sd_bg_exists(void);
size_t sd_bg_size(void);
bool sd_bg_on_get(void);
bool sd_bg_on_set(bool on);
bool sd_bg_install(void); /* wallpaper.tmp → wallpaper.bin */
void sd_bg_remove(void);
