/* v2.0.0 — 128GB SD카드(FAT32) 저장소: 마운트·일별 진단 로그·수면 CSV·브리핑 캐시·설정 백업
 * v2.0.7 — 백색소음(ambient) 제거 · 잠꼬대 녹음(/sdcard/sleep_rec/YYYY-MM-DD/HHMMSS.wav, 하루치 보관) 추가 */
#include "sd_store.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "app_config.h"
#include "sleep_rec.h"
#include "timesync.h"

#ifndef BSP_SD_MOUNT_POINT
#define BSP_SD_MOUNT_POINT "/sdcard"
#endif

static const char *TAG = "sd";

static SemaphoreHandle_t s_mtx = NULL;
static bool s_ready = false;
static esp_err_t s_mount_err = ESP_OK;
static char s_last_err[96] = "";

/* FAT f_getfree는 128GB 카드에서 수십 ms 걸릴 수 있어 5초 캐시 */
#define USAGE_CACHE_MS 5000
static int64_t s_usage_ms = 0;
static uint64_t s_usage_total = 0;
static uint64_t s_usage_free = 0;

static void sd_lock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreTake(s_mtx, pdMS_TO_TICKS(500));
    }
}

static void sd_unlock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreGive(s_mtx);
    }
}

static bool dir_exists(const char *path)
{
    struct stat st;
    return (stat(path, &st) == 0) && S_ISDIR(st.st_mode);
}

static bool file_exists(const char *path)
{
    struct stat st;
    return (stat(path, &st) == 0) && S_ISREG(st.st_mode);
}

const char *sd_store_error_name(void)
{
    return (s_mount_err == ESP_OK) ? "" : esp_err_to_name(s_mount_err);
}

const char *sd_store_last_error(void)
{
    return s_last_err;
}

bool sd_store_ready(void)
{
    return s_ready;
}

/* ---------- KST 날짜 도우미 ---------- */

static void date_kst(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }
    if (!timesync_valid()) {
        snprintf(out, len, "boot");
        return;
    }
    struct tm t;
    memset(&t, 0, sizeof(t));
    timesync_kst_tm(&t);
    snprintf(out, len, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

/* "YYYY-MM-DD" → days since 1970 (달력 계산). 실패하면 -1 */
static int days_from_ymd(int y, int m, int d)
{
    if (y < 2000 || m < 1 || m > 12 || d < 1 || d > 31) {
        return -1;
    }
    if (m <= 2) {
        y--;
        m += 12;
    }
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m - 3) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int ymd_days(const char *s)
{
    int y = 0, m = 0, d = 0;
    if (s == NULL || sscanf(s, "%4d-%2d-%2d", &y, &m, &d) != 3) {
        return -1;
    }
    return days_from_ymd(y, m, d);
}

/* ---------- 마운트 ---------- */

void sd_store_init(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    if (s_ready) {
        return;
    }
    errno = 0;
    const esp_err_t err = bsp_sdcard_mount();
    s_mount_err = err;
    if (err != ESP_OK) {
        snprintf(s_last_err, sizeof(s_last_err), "mount %s errno %d", esp_err_to_name(err), errno);
        ESP_LOGW(TAG, "SD카드 마운트 실패 (%s, errno %d) — SD 기능 비활성", esp_err_to_name(err), errno);
        return;
    }
    s_last_err[0] = '\0';

    /* 폴더 준비 (이미 있으면 mkdir는 EEXIST — 결과는 존재 확인) */
    const char *dirs[] = {SD_SLEEP_REC_DIR, SD_SLEEP_DIR, SD_BRIEF_DIR, SD_CONFIG_DIR, SD_LOGS_DIR};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        (void)mkdir(dirs[i], 0777);
    }
    if (!dir_exists(SD_LOGS_DIR) || !dir_exists(SD_SLEEP_DIR) || !dir_exists(SD_BRIEF_DIR) ||
        !dir_exists(SD_SLEEP_REC_DIR) || !dir_exists(SD_CONFIG_DIR)) {
        snprintf(s_last_err, sizeof(s_last_err), "mkdir failed");
        ESP_LOGW(TAG, "SD 폴더를 만들지 못했습니다");
        return;
    }
    s_ready = true;
    s_usage_ms = 0;

    uint64_t total = 0, freeb = 0;
    if (sd_store_usage(&total, &freeb, true)) {
        ESP_LOGI(TAG, "SD카드 마운트: 전체 %lluMB / 남음 %lluMB", (unsigned long long)(total / (1024 * 1024)),
                 (unsigned long long)(freeb / (1024 * 1024)));
    } else {
        ESP_LOGI(TAG, "SD카드 마운트 완료 (/sdcard)");
    }
    sd_log("SD", "마운트 성공 /sdcard 전체 %lluMB 남음 %lluMB",
           (unsigned long long)(total / (1024 * 1024)), (unsigned long long)(freeb / (1024 * 1024)));
    const int removed = sd_log_cleanup_old();
    if (removed > 0) {
        sd_log("SD", "30일 지난 로그 %d개 정리", removed);
    }
}

bool sd_store_usage(uint64_t *total_bytes, uint64_t *free_bytes, bool fresh)
{
    if (!s_ready) {
        return false;
    }
    const int64_t now_ms = esp_timer_get_time() / 1000;
    if (!fresh && s_usage_ms > 0 && (now_ms - s_usage_ms) < USAGE_CACHE_MS) {
        if (total_bytes) {
            *total_bytes = s_usage_total;
        }
        if (free_bytes) {
            *free_bytes = s_usage_free;
        }
        return true;
    }
    uint64_t t = 0, f = 0;
    if (esp_vfs_fat_info(BSP_SD_MOUNT_POINT, &t, &f) != ESP_OK) {
        return false;
    }
    s_usage_total = t;
    s_usage_free = f;
    s_usage_ms = now_ms;
    if (total_bytes) {
        *total_bytes = t;
    }
    if (free_bytes) {
        *free_bytes = f;
    }
    return true;
}

/* ---------- 경로 삭제 ---------- */

bool sd_path_exists(const char *path)
{
    struct stat st;
    return (path != NULL) && (stat(path, &st) == 0);
}

bool sd_remove_tree(const char *path)
{
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        return remove(path) == 0;
    }
    DIR *d = opendir(path);
    if (d == NULL) {
        return false;
    }
    bool ok = true;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        char child[256];
        const int n = snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        if (n <= 0 || n >= (int)sizeof(child)) {
            ok = false;
            continue;
        }
        if (!sd_remove_tree(child)) {
            ok = false;
        }
    }
    closedir(d);
    if (rmdir(path) != 0) {
        ok = false;
    }
    return ok;
}

/* ---------- 일별 진단 로그 ---------- */

bool sd_log_today_path(char *out, size_t len)
{
    char d[16];
    date_kst(d, sizeof(d));
    const int n = snprintf(out, len, "%s/%s.log", SD_LOGS_DIR, d);
    return n > 0 && n < (int)len;
}

void sd_log(const char *cat, const char *fmt, ...)
{
    if (!s_ready || fmt == NULL) {
        return;
    }
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    for (char *p = msg; *p != '\0'; p++) {
        if (*p == '\n' || *p == '\r') {
            *p = ' ';
        }
    }
    char ts[32];
    if (timesync_valid()) {
        struct tm t;
        memset(&t, 0, sizeof(t));
        timesync_kst_tm(&t);
        snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                 t.tm_hour, t.tm_min, t.tm_sec);
    } else {
        snprintf(ts, sizeof(ts), "[+%lus]", (unsigned long)(esp_timer_get_time() / 1000000));
    }
    char line[288];
    int n = snprintf(line, sizeof(line), "%s [%s] %s\n", ts, (cat != NULL && cat[0] != '\0') ? cat : "LOG", msg);
    if (n <= 0) {
        return;
    }
    size_t len = ((size_t)n < sizeof(line)) ? (size_t)n : (sizeof(line) - 1);

    char path[64];
    char path_old[72];
    sd_log_today_path(path, sizeof(path));
    snprintf(path_old, sizeof(path_old), "%s.1", path);

    sd_lock();
    struct stat st;
    const size_t cur = (stat(path, &st) == 0 && st.st_size > 0) ? (size_t)st.st_size : 0;
    if (cur > 0 && cur + len > SD_LOG_MAX_BYTES) {
        remove(path_old);
        rename(path, path_old);
    }
    FILE *fp = fopen(path, "ab");
    if (fp != NULL) {
        fwrite(line, 1, len, fp);
        fclose(fp);
    }
    sd_unlock();
}

size_t sd_log_size(void)
{
    if (!s_ready) {
        return 0;
    }
    char path[64];
    sd_log_today_path(path, sizeof(path));
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < 0) {
        return 0;
    }
    return (size_t)st.st_size;
}

/* 오늘 로그 뒷부분 max_bytes를 PSRAM으로 읽는다. 호출자가 heap_caps_free() */
static char *log_read_tail_bytes(size_t max_bytes, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!s_ready) {
        return NULL;
    }
    char path[64];
    sd_log_today_path(path, sizeof(path));
    sd_lock();
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        sd_unlock();
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    const long sz = ftell(fp);
    if (sz <= 0) {
        fclose(fp);
        sd_unlock();
        return NULL;
    }
    size_t want = (size_t)sz;
    if (want > max_bytes) {
        want = max_bytes;
    }
    fseek(fp, (long)((size_t)sz - want), SEEK_SET);
    char *buf = (char *)heap_caps_malloc(want + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = (char *)malloc(want + 1);
    }
    if (buf == NULL) {
        fclose(fp);
        sd_unlock();
        return NULL;
    }
    const size_t r = fread(buf, 1, want, fp);
    fclose(fp);
    sd_unlock();
    buf[r] = '\0';
    if (out_len) {
        *out_len = r;
    }
    return buf;
}

char *sd_log_read_tail_lines(int max_lines, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    const size_t max_bytes = 96 * 1024;
    char *buf = log_read_tail_bytes(max_bytes, out_len);
    if (buf == NULL) {
        return NULL;
    }
    if (max_lines <= 0) {
        return buf;
    }
    /* 끝에서부터 줄 수를 세어 시작 위치를 찾는다 */
    size_t n = strlen(buf);
    int lines = 0;
    size_t start = 0;
    for (size_t i = n; i > 0; i--) {
        if (buf[i - 1] == '\n' && i < n) {
            lines++;
            if (lines >= max_lines) {
                start = i;
                break;
            }
        }
    }
    if (start > 0) {
        memmove(buf, buf + start, n - start + 1);
        if (out_len) {
            *out_len = n - start;
        }
    }
    return buf;
}

bool sd_log_clear_today(void)
{
    if (!s_ready) {
        return false;
    }
    char path[64], path_old[72];
    sd_log_today_path(path, sizeof(path));
    snprintf(path_old, sizeof(path_old), "%s.1", path);
    sd_lock();
    const bool ok = (remove(path) == 0) || (errno == ENOENT);
    remove(path_old);
    sd_unlock();
    return ok;
}

int sd_log_cleanup_old(void)
{
    if (!s_ready || !timesync_valid()) {
        return 0;
    }
    char today[16];
    date_kst(today, sizeof(today));
    const int today_days = ymd_days(today);
    if (today_days < 0) {
        return 0;
    }
    DIR *d = opendir(SD_LOGS_DIR);
    if (d == NULL) {
        return 0;
    }
    int removed = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *name = e->d_name;
        if (strlen(name) < 14 || name[4] != '-' || name[7] != '-') {
            continue;
        }
        if (strncmp(name + 10, ".log", 4) != 0) {
            continue;
        }
        char ymd[16];
        memcpy(ymd, name, 10);
        ymd[10] = '\0';
        const int days = ymd_days(ymd);
        if (days < 0) {
            continue;
        }
        if (today_days - days > SD_LOG_KEEP_DAYS) {
            char p[96];
            snprintf(p, sizeof(p), "%s/%s", SD_LOGS_DIR, name);
            if (remove(p) == 0) {
                removed++;
            }
        }
    }
    closedir(d);
    return removed;
}

/* ---------- 수면 CSV ---------- */

bool sd_sleep_csv_path(const char *ym, char *out, size_t len)
{
    if (ym == NULL || strlen(ym) < 7 || out == NULL || len == 0 || strchr(ym, '/') != NULL ||
        strstr(ym, "..") != NULL) {
        return false;
    }
    const int n = snprintf(out, len, "%s/%s.csv", SD_SLEEP_DIR, ym);
    return n > 0 && n < (int)len;
}

bool sd_sleep_csv_exists(const char *ym)
{
    char path[64];
    sd_sleep_csv_path(ym, path, sizeof(path));
    return s_ready && file_exists(path);
}

bool sd_sleep_csv_append(const char *ym, const char *header_if_new, const char *line)
{
    if (!s_ready || ym == NULL || line == NULL) {
        return false;
    }
    char path[64];
    sd_sleep_csv_path(ym, path, sizeof(path));
    sd_lock();
    const bool is_new = !file_exists(path);
    FILE *fp = fopen(path, "ab");
    if (fp == NULL) {
        sd_unlock();
        ESP_LOGW(TAG, "수면 CSV 열기 실패: %s", path);
        return false;
    }
    bool ok = true;
    if (is_new && header_if_new != NULL) {
        ok = fputs(header_if_new, fp) >= 0;
    }
    if (ok) {
        ok = (fputs(line, fp) >= 0) && (fputc('\n', fp) != EOF);
    }
    fclose(fp);
    sd_unlock();
    return ok;
}

bool sd_sleep_csv_clear_all(void)
{
    if (!s_ready) {
        return false;
    }
    DIR *d = opendir(SD_SLEEP_DIR);
    if (d == NULL) {
        return false;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".csv") == 0) {
            char p[96];
            snprintf(p, sizeof(p), "%s/%s", SD_SLEEP_DIR, e->d_name);
            remove(p);
        }
    }
    closedir(d);
    return true;
}

/* ---------- v2.0.21 수면 세션 스냅샷 (SD 파일) ---------- */

bool sd_sleep_snap_save(const void *data, size_t len)
{
    if (!s_ready || data == NULL || len == 0) {
        return false;
    }
    sd_lock();
    FILE *fp = fopen(SD_SLEEP_SNAP_TMP, "wb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    const size_t w = fwrite(data, 1, len, fp);
    const int cr = fclose(fp);
    bool ok = (w == len) && (cr == 0);
    if (ok) {
        remove(SD_SLEEP_SNAP_FILE);
        ok = (rename(SD_SLEEP_SNAP_TMP, SD_SLEEP_SNAP_FILE) == 0);
    }
    if (!ok) {
        remove(SD_SLEEP_SNAP_TMP);
    }
    sd_unlock();
    return ok;
}

bool sd_sleep_snap_load(void *buf, size_t cap, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!s_ready || buf == NULL || cap == 0) {
        return false;
    }
    sd_lock();
    FILE *fp = fopen(SD_SLEEP_SNAP_FILE, "rb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    const size_t r = fread(buf, 1, cap, fp);
    const bool extra = (fgetc(fp) != EOF); /* cap 보다 큰 파일은 손상으로 본다 */
    fclose(fp);
    sd_unlock();
    if (extra || r == 0) {
        return false;
    }
    if (out_len) {
        *out_len = r;
    }
    return true;
}

void sd_sleep_snap_clear(void)
{
    if (!s_ready) {
        return;
    }
    sd_lock();
    remove(SD_SLEEP_SNAP_FILE);
    remove(SD_SLEEP_SNAP_TMP);
    sd_unlock();
}

/* ---------- v2.0.21 브리핑 재생 날짜 (SD 파일) ---------- */

bool sd_brief_played_save(const char *date)
{
    if (!s_ready || date == NULL || date[0] == '\0') {
        return false;
    }
    sd_lock();
    FILE *fp = fopen(SD_BRIEF_PLAYED_FILE, "wb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    const bool ok = fputs(date, fp) >= 0;
    fclose(fp);
    sd_unlock();
    return ok;
}

bool sd_brief_played_load(char *out, size_t len)
{
    if (!s_ready || out == NULL || len == 0) {
        return false;
    }
    out[0] = '\0';
    sd_lock();
    FILE *fp = fopen(SD_BRIEF_PLAYED_FILE, "rb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    size_t r = fread(out, 1, len - 1, fp);
    fclose(fp);
    sd_unlock();
    out[r] = '\0';
    /* 개행·공백 꼬리 제거 */
    while (r > 0 && (out[r - 1] == '\n' || out[r - 1] == '\r' || out[r - 1] == ' ')) {
        out[--r] = '\0';
    }
    return out[0] != '\0';
}

/* ---------- v2.0.23 귀가 환영 자동 재생 날짜 (SD 파일) ---------- */

bool sd_welcome_day_save(const char *date)
{
    if (!s_ready || date == NULL || date[0] == '\0') {
        return false;
    }
    sd_lock();
    FILE *fp = fopen(SD_WELCOME_DAY_FILE, "wb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    const bool ok = fputs(date, fp) >= 0;
    fclose(fp);
    sd_unlock();
    return ok;
}

bool sd_welcome_day_load(char *out, size_t len)
{
    if (!s_ready || out == NULL || len == 0) {
        return false;
    }
    out[0] = '\0';
    sd_lock();
    FILE *fp = fopen(SD_WELCOME_DAY_FILE, "rb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    size_t r = fread(out, 1, len - 1, fp);
    fclose(fp);
    sd_unlock();
    out[r] = '\0';
    /* 개행·공백 꼬리 제거 */
    while (r > 0 && (out[r - 1] == '\n' || out[r - 1] == '\r' || out[r - 1] == ' ')) {
        out[--r] = '\0';
    }
    return out[0] != '\0';
}

/* ---------- 브리핑 캐시 ---------- */

bool sd_brief_cache_save(const char *date, const uint8_t *data, size_t len)
{
    if (!s_ready || data == NULL || len < 64) {
        return false;
    }
    sd_lock();
    FILE *fp = fopen(SD_BRIEF_FILE, "wb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    const size_t w = fwrite(data, 1, len, fp);
    fclose(fp);
    bool ok = (w == len);
    if (ok && date != NULL && date[0] != '\0') {
        FILE *mf = fopen(SD_BRIEF_META, "wb");
        if (mf != NULL) {
            fputs(date, mf);
            fclose(mf);
        }
    }
    sd_unlock();
    return ok;
}

uint8_t *sd_brief_cache_load(const char *date, size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!s_ready) {
        return NULL;
    }
    sd_lock();
    if (date != NULL && date[0] != '\0') {
        FILE *mf = fopen(SD_BRIEF_META, "rb");
        if (mf == NULL) {
            sd_unlock();
            return NULL;
        }
        char have[16] = "";
        const size_t r = fread(have, 1, sizeof(have) - 1, mf);
        fclose(mf);
        have[r] = '\0';
        if (strncmp(have, date, 10) != 0) {
            sd_unlock();
            return NULL;
        }
    }
    FILE *fp = fopen(SD_BRIEF_FILE, "rb");
    if (fp == NULL) {
        sd_unlock();
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    const long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 64 || (size_t)sz > AUDIO_WAV_BUF_MAX) {
        fclose(fp);
        sd_unlock();
        return NULL;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc((size_t)sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        fclose(fp);
        sd_unlock();
        return NULL;
    }
    const size_t r = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    sd_unlock();
    if (r != (size_t)sz || memcmp(buf, "RIFF", 4) != 0) {
        heap_caps_free(buf);
        return NULL;
    }
    if (out_len) {
        *out_len = r;
    }
    return buf;
}

void sd_brief_cache_clear(void)
{
    remove(SD_BRIEF_FILE);
    remove(SD_BRIEF_META);
}

/* ---------- v2.0.7 잠꼬대 녹음: /sdcard/sleep_rec/YYYY-MM-DD/HHMMSS.wav ---------- */

static bool hms_name_ok(const char *name)
{
    /* "HHMMSS.wav" 10자 — 숫자 6자 + ".wav" */
    if (name == NULL || strlen(name) != 10 || strncmp(name + 6, ".wav", 4) != 0) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (!isdigit((unsigned char)name[i])) {
            return false;
        }
    }
    return true;
}

static uint32_t rd_le32_sd(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool sd_sleep_rec_path(const char *rel, char *out, size_t len)
{
    if (out == NULL || len == 0 || !sleep_rec_rel_path_ok(rel)) {
        return false;
    }
    const int n = snprintf(out, len, "%s/%s", SD_SLEEP_REC_DIR, rel);
    return n > 0 && n < (int)len;
}

bool sd_sleep_rec_ensure_day(const char *date)
{
    if (!s_ready || !sleep_rec_date_ok(date)) {
        return false;
    }
    if (!dir_exists(SD_SLEEP_REC_DIR)) {
        (void)mkdir(SD_SLEEP_REC_DIR, 0777);
    }
    if (!dir_exists(SD_SLEEP_REC_DIR)) {
        return false;
    }
    char day[64];
    const int n = snprintf(day, sizeof(day), "%s/%s", SD_SLEEP_REC_DIR, date);
    if (n <= 0 || n >= (int)sizeof(day)) {
        return false;
    }
    if (!dir_exists(day)) {
        (void)mkdir(day, 0777);
    }
    return dir_exists(day);
}

int sd_sleep_rec_count_day(const char *date)
{
    if (!s_ready || !sleep_rec_date_ok(date)) {
        return 0;
    }
    char dir[64];
    snprintf(dir, sizeof(dir), "%s/%s", SD_SLEEP_REC_DIR, date);
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (hms_name_ok(e->d_name)) {
            n++;
        }
    }
    closedir(d);
    return n;
}

static int sleep_rec_cmp_name(const void *a, const void *b)
{
    return strcmp(((const sleep_rec_file_t *)a)->name, ((const sleep_rec_file_t *)b)->name);
}

int sd_sleep_rec_list(const char *date, sleep_rec_file_t *out, int max)
{
    if (!s_ready || out == NULL || max <= 0 || !sleep_rec_date_ok(date)) {
        return 0;
    }
    char dir[64];
    snprintf(dir, sizeof(dir), "%s/%s", SD_SLEEP_REC_DIR, date);
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < max) {
        const char *nm = e->d_name;
        if (!hms_name_ok(nm)) {
            continue;
        }
        char p[112];
        const int pl = snprintf(p, sizeof(p), "%s/%s", dir, nm);
        if (pl <= 0 || pl >= (int)sizeof(p)) {
            continue;
        }
        struct stat st;
        if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        sleep_rec_file_t it;
        memset(&it, 0, sizeof(it));
        snprintf(it.name, sizeof(it.name), "%s", nm);
        it.size = (uint32_t)st.st_size;
        uint32_t pcm = (st.st_size > 44) ? (uint32_t)(st.st_size - 44) : 0;
        FILE *fp = fopen(p, "rb");
        if (fp != NULL) {
            uint8_t h[44];
            if (fread(h, 1, 44, fp) == 44 && memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WAVE", 4) == 0) {
                pcm = rd_le32_sd(h + 40); /* 마감 때 기록한 실제 data 크기 */
            }
            fclose(fp);
        }
        it.ms = (uint32_t)(((uint64_t)pcm * 1000u) / (SLEEP_REC_RATE * 2u));
        out[n++] = it;
    }
    closedir(d);
    if (n > 1) {
        qsort(out, (size_t)n, sizeof(out[0]), sleep_rec_cmp_name);
    }
    return n;
}

bool sd_sleep_rec_delete(const char *rel)
{
    if (!s_ready) {
        return false;
    }
    char path[112];
    if (!sd_sleep_rec_path(rel, path, sizeof(path))) {
        return false;
    }
    return remove(path) == 0;
}

int sd_sleep_rec_clear_all(void)
{
    if (!s_ready) {
        return 0;
    }
    DIR *d = opendir(SD_SLEEP_REC_DIR);
    if (d == NULL) {
        return 0;
    }
    int removed = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!sleep_rec_date_ok(e->d_name)) {
            continue;
        }
        char child[80];
        const int cn = snprintf(child, sizeof(child), "%s/%s", SD_SLEEP_REC_DIR, e->d_name);
        if (cn <= 0 || cn >= (int)sizeof(child)) {
            continue;
        }
        if (sd_remove_tree(child)) {
            removed++;
        }
    }
    closedir(d);
    return removed;
}

int sd_sleep_rec_cleanup_old(const char *keep_date)
{
    if (!s_ready || !sleep_rec_date_ok(keep_date)) {
        return 0;
    }
    DIR *d = opendir(SD_SLEEP_REC_DIR);
    if (d == NULL) {
        return 0;
    }
    int removed = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!sleep_rec_old_date_folder(e->d_name, keep_date)) {
            continue; /* 오늘 날짜 폴더·날짜가 아닌 항목은 건드리지 않는다 */
        }
        char child[80];
        const int cn = snprintf(child, sizeof(child), "%s/%s", SD_SLEEP_REC_DIR, e->d_name);
        if (cn <= 0 || cn >= (int)sizeof(child)) {
            continue;
        }
        if (sd_remove_tree(child)) {
            removed++;
        }
    }
    closedir(d);
    return removed;
}

/* ---------- 설정 백업 ---------- */

bool sd_settings_save(const char *json, size_t len)
{
    if (!s_ready || json == NULL || len == 0) {
        return false;
    }
    sd_lock();
    FILE *fp = fopen(SD_SETTINGS_FILE, "wb");
    if (fp == NULL) {
        sd_unlock();
        return false;
    }
    const size_t w = fwrite(json, 1, len, fp);
    fclose(fp);
    sd_unlock();
    return w == len;
}

char *sd_settings_load(size_t *out_len)
{
    if (out_len) {
        *out_len = 0;
    }
    if (!s_ready) {
        return NULL;
    }
    FILE *fp = fopen(SD_SETTINGS_FILE, "rb");
    if (fp == NULL) {
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    const long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 8192) {
        fclose(fp);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    const size_t r = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[r] = '\0';
    if (out_len) {
        *out_len = r;
    }
    return buf;
}

/* ---------- v2.0.9 아날로그 시계 다이얼: /sdcard/clock/dial.rgb565 (466×466 RGB565 LE · 434,312 B) ---------- */

bool sd_clock_dir_ensure(void)
{
    if (!s_ready) {
        return false;
    }
    if (!dir_exists(SD_CLOCK_DIR)) {
        (void)mkdir(SD_CLOCK_DIR, 0777);
    }
    return dir_exists(SD_CLOCK_DIR);
}

bool sd_clock_dial_exists(void)
{
    if (!s_ready) {
        return false;
    }
    struct stat st;
    if (stat(SD_CLOCK_DIAL, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    return st.st_size == (off_t)CLOCK_DIAL_SIZE;
}

int sd_clock_dial_load(void *buf, size_t cap)
{
    if (!s_ready || buf == NULL || cap < (size_t)CLOCK_DIAL_SIZE) {
        return -1;
    }
    sd_lock();
    FILE *fp = fopen(SD_CLOCK_DIAL, "rb");
    if (fp == NULL) {
        sd_unlock();
        return -1;
    }
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || st.st_size != (off_t)CLOCK_DIAL_SIZE) {
        fclose(fp);
        sd_unlock();
        return -1;
    }
    const size_t r = fread(buf, 1, (size_t)CLOCK_DIAL_SIZE, fp);
    fclose(fp);
    sd_unlock();
    return (r == (size_t)CLOCK_DIAL_SIZE) ? (int)r : -1;
}

bool sd_clock_dial_commit_tmp(void)
{
    if (!s_ready) {
        return false;
    }
    sd_lock();
    if (!file_exists(SD_CLOCK_DIAL_TMP)) {
        sd_unlock();
        return false;
    }
    /* FAT rename 은 기존 대상이 있으면 실패하므로 먼저 지운다 (실패 시 다음 부팅은 기본 다이얼로 안전하게) */
    if (file_exists(SD_CLOCK_DIAL)) {
        (void)remove(SD_CLOCK_DIAL);
    }
    const int rc = rename(SD_CLOCK_DIAL_TMP, SD_CLOCK_DIAL);
    const int saved_errno = errno;
    sd_unlock();
    if (rc != 0) {
        ESP_LOGW(TAG, "시계 다이얼 교체 실패 errno %d", saved_errno);
        return false;
    }
    return true;
}

bool sd_clock_dial_clear(void)
{
    if (!s_ready) {
        return false;
    }
    sd_lock();
    if (file_exists(SD_CLOCK_DIAL)) {
        (void)remove(SD_CLOCK_DIAL);
    }
    if (file_exists(SD_CLOCK_DIAL_TMP)) {
        (void)remove(SD_CLOCK_DIAL_TMP);
    }
    sd_unlock();
    return true;
}
