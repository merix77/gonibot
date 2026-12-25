#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * v2.0.0 — 128GB SD카드(FAT32, /sdcard) 저장소
 *  - main.c가 부팅 때 sd_store_init()을 직접 부른다. (예전엔 voice_init()이 마운트했다)
 *    Waveshare BSP bsp_sdcard_mount() 그대로 사용, CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL=n 유지(자동 포맷 금지).
 *  - 폴더: /sdcard/ambient (백색소음 *.wav) · /sdcard/sleep (YYYY-MM.csv) ·
 *          /sdcard/briefing (today.wav + today.date) · /sdcard/config (settings.json) ·
 *          /sdcard/logs (YYYY-MM-DD.log, 30일 자동 정리)
 *  - 모든 큰 버퍼는 PSRAM(heap_caps_malloc), sd_log()는 뮤텍스로 한 줄씩 열고 바로 닫는다.
 */

void sd_store_init(void);
bool sd_store_ready(void);
const char *sd_store_error_name(void); /* 마운트 실패 esp_err_t 이름 ("" = 정상) */
const char *sd_store_last_error(void);
bool sd_store_usage(uint64_t *total_bytes, uint64_t *free_bytes, bool fresh);

/* 재귀 삭제 (아리 구데이터 정리용). 없으면 false */
bool sd_path_exists(const char *path);
bool sd_remove_tree(const char *path);

/* ---------- 진단 로그: /sdcard/logs/YYYY-MM-DD.log ---------- */
/* 태그: [BOOT] [WIFI] [CSI] [SLEEP] [BRIEF] [SD] [NTFY] */
void sd_log(const char *cat, const char *fmt, ...);
bool sd_log_today_path(char *out, size_t len);
size_t sd_log_size(void);
/* 오늘 로그 뒷부분 max_bytes만 PSRAM 버퍼로 읽어 돌려준다 (NUL 종료). 없으면 NULL.
 * 반환 포인터는 heap_caps_free()로 해제한다. */
char *sd_log_read_tail_lines(int max_lines, size_t *out_len);
bool sd_log_clear_today(void);
int sd_log_cleanup_old(void); /* 30일 지난 *.log / *.log.1 삭제, 지운 개수 */

/* ---------- 수면 기록 CSV: /sdcard/sleep/YYYY-MM.csv ---------- */
bool sd_sleep_csv_append(const char *ym, const char *header_if_new, const char *line);
bool sd_sleep_csv_clear_all(void);
bool sd_sleep_csv_path(const char *ym, char *out, size_t len);
bool sd_sleep_csv_exists(const char *ym);

/* ---------- 아침 브리핑 로컬 캐시: /sdcard/briefing/today.wav ---------- */
bool sd_brief_cache_save(const char *date, const uint8_t *data, size_t len);
/* date가 NULL/""이거나 today.date와 같으면 today.wav를 PSRAM에 읽어 온다 */
uint8_t *sd_brief_cache_load(const char *date, size_t *out_len);
void sd_brief_cache_clear(void);

/* ---------- 백색소음: /sdcard/ambient 폴더의 wav ---------- */
int sd_ambient_list(char names[][48], int max);
bool sd_ambient_valid_name(const char *name);
bool sd_ambient_path(const char *name, char *out, size_t len);
/* v2.0.3 웹 업로드·삭제용 안전 파일명: 영문/숫자/밑줄/하이픈/점만, .wav(대소문자 무시), 40자 이하 */
bool sd_ambient_upload_name_ok(const char *name);
bool sd_ambient_ensure_dir(void); /* /sdcard/ambient 없으면 mkdir */
bool sd_ambient_delete(const char *name); /* 안전 이름 검사 후 삭제 */

/* ---------- 설정 백업: /sdcard/config/settings.json ---------- */
bool sd_settings_save(const char *json, size_t len);
char *sd_settings_load(size_t *out_len);
