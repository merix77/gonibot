#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * v2.0.0 — 128GB SD카드(FAT32, /sdcard) 저장소
 *  - main.c가 부팅 때 sd_store_init()을 직접 부른다. (예전엔 voice_init()이 마운트했다)
 *    Waveshare BSP bsp_sdcard_mount() 그대로 사용, CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL=n 유지(자동 포맷 금지).
 *  - 폴더: /sdcard/sleep_rec (잠꼬대 녹음 YYYY-MM-DD/HHMMSS.wav, 하루치 보관) · /sdcard/sleep (YYYY-MM.csv) ·
 *          /sdcard/briefing (today.wav + today.date) · /sdcard/config (settings.json) ·
 *          /sdcard/logs (YYYY-MM-DD.log, 30일 자동 정리)
 *  - v2.0.7: 백색소음(/sdcard/ambient) 기능 제거 — ambient 헬퍼 삭제하고 잠꼬대 녹음 헬퍼로 교대.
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

/* ---------- v2.0.21 수면 세션 스냅샷: /sdcard/sleep/session.bin (원자적 tmp→rename 교체) ----------
 * PSRAM 스택 태스크(csi_task)에서 불러도 안전하다 (FATFS/SDMMC 는 SPI 플래시 캐시를 건드리지 않음). */
bool sd_sleep_snap_save(const void *data, size_t len);
bool sd_sleep_snap_load(void *buf, size_t cap, size_t *out_len); /* 파일 없으면 false */
void sd_sleep_snap_clear(void);

/* ---------- v2.0.21 브리핑 재생 날짜: /sdcard/briefing/played.date ---------- */
bool sd_brief_played_save(const char *date);
bool sd_brief_played_load(char *out, size_t len);

/* ---------- v2.0.23 귀가 환영 자동 재생 날짜: /sdcard/sleep/welcome_day.txt (KST YYYY-MM-DD) ---------- */
bool sd_welcome_day_save(const char *date);
bool sd_welcome_day_load(char *out, size_t len);

/* ---------- 아침 브리핑 로컬 캐시: /sdcard/briefing/today.wav ---------- */
bool sd_brief_cache_save(const char *date, const uint8_t *data, size_t len);
/* date가 NULL/""이거나 today.date와 같으면 today.wav를 PSRAM에 읽어 온다 */
uint8_t *sd_brief_cache_load(const char *date, size_t *out_len);
void sd_brief_cache_clear(void);

/* ---------- v2.0.7 잠꼬대 녹음: /sdcard/sleep_rec/YYYY-MM-DD/HHMMSS.wav (v2.0.20: 3일치 보관) ---------- */
#define SLEEP_REC_LIST_MAX 200
typedef struct {
    char name[16]; /* "HHMMSS.wav" */
    uint32_t size; /* 파일 크기(바이트) */
    uint32_t ms;   /* PCM 길이(ms) — WAV 헤더 data 크기 ÷ 32,000 B/s */
} sleep_rec_file_t;

bool sd_sleep_rec_path(const char *rel, char *out, size_t len);   /* "YYYY-MM-DD/HHMMSS.wav" 검증 + 전체 경로 */
bool sd_sleep_rec_ensure_day(const char *date);                   /* /sdcard/sleep_rec/YYYY-MM-DD 만들기 */
int sd_sleep_rec_count_day(const char *date);                     /* 그 날짜 폴더의 *.wav 개수 */
int sd_sleep_rec_list(const char *date, sleep_rec_file_t *out, int max); /* 시각(HHMMSS) 오름차순 목록 */
bool sd_sleep_rec_delete(const char *rel);                        /* 단일 클립 삭제 (경로 검증 후) */
int sd_sleep_rec_clear_all(void);                                 /* sleep_rec 아래 날짜 폴더 모두 삭제, 지운 폴더 수 */
int sd_sleep_rec_cleanup_old(const char *keep_date); /* v2.0.20: keep_date(오늘) 기준 최근 3일 이전 날짜 폴더만 삭제, 지운 폴더 수 */

/* ---------- 설정 백업: /sdcard/config/settings.json ---------- */
bool sd_settings_save(const char *json, size_t len);
char *sd_settings_load(size_t *out_len);

/* ---------- v2.0.9 아날로그 시계 다이얼: /sdcard/clock/dial.rgb565 (466×466 RGB565 LE · 434,312 B) ---------- */
bool sd_clock_dir_ensure(void);                /* /sdcard/clock 폴더 준비 */
bool sd_clock_dial_exists(void);               /* dial.rgb565 가 있고 정확히 434,312 B 인지 */
int sd_clock_dial_load(void *buf, size_t cap); /* 파일 → buf (정확히 434,312 B 읽었으면 바이트 수, 아니면 -1) */
bool sd_clock_dial_commit_tmp(void);           /* dial.tmp → dial.rgb565 교체 (기존 파일 삭제 후 rename) */
bool sd_clock_dial_clear(void);                /* dial.rgb565 · dial.tmp 삭제 (기본 다이얼 복귀) */
