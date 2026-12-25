/* v2.0.0 — 128GB SD카드(FAT32) 저장소: 마운트·일별 진단 로그·수면 CSV·브리핑 캐시·백색소음·설정 백업 */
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
    const char *dirs[] = {SD_AMBIENT_DIR, SD_SLEEP_DIR, SD_BRIEF_DIR, SD_CONFIG_DIR, SD_LOGS_DIR};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        (void)mkdir(dirs[i], 0777);
    }
    if (!dir_exists(SD_LOGS_DIR) || !dir_exists(SD_SLEEP_DIR) || !dir_exists(SD_BRIEF_DIR) ||
        !dir_exists(SD_AMBIENT_DIR) || !dir_exists(SD_CONFIG_DIR)) {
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

/* ---------- 백색소음 ---------- */

static bool ends_with_wav_ci(const char *s)
{
    const size_t n = strlen(s);
    if (n < 5) {
        return false;
    }
    const char *p = s + n - 4;
    return p[0] == '.' && tolower((unsigned char)p[1]) == 'w' && tolower((unsigned char)p[2]) == 'a' &&
           tolower((unsigned char)p[3]) == 'v';
}

int sd_ambient_list(char names[][48], int max)
{
    if (!s_ready || names == NULL || max <= 0) {
        return 0;
    }
    DIR *d = opendir(SD_AMBIENT_DIR);
    if (d == NULL) {
        return 0;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < max) {
        if (e->d_name[0] == '.' || !ends_with_wav_ci(e->d_name)) {
            continue;
        }
        snprintf(names[n], 48, "%s", e->d_name);
        n++;
    }
    closedir(d);
    return n;
}

bool sd_ambient_valid_name(const char *name)
{
    if (name == NULL || name[0] == '\0' || strlen(name) >= 48) {
        return false;
    }
    if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL || strstr(name, "..") != NULL) {
        return false;
    }
    return ends_with_wav_ci(name);
}

bool sd_ambient_path(const char *name, char *out, size_t len)
{
    if (!sd_ambient_valid_name(name)) {
        return false;
    }
    const int n = snprintf(out, len, "%s/%s", SD_AMBIENT_DIR, name);
    return n > 0 && n < (int)len;
}

/* v2.0.3 웹 업로드·삭제용 — 경로 문자·공백·한글 금지, 영문/숫자/밑줄/하이픈/점만, .wav(대소문자 무시), 5~40자 */
bool sd_ambient_upload_name_ok(const char *name)
{
    if (name == NULL) {
        return false;
    }
    const size_t n = strlen(name);
    if (n < 5 || n > 40) {
        return false;
    }
    if (!ends_with_wav_ci(name) || name[0] == '.') {
        return false;
    }
    if (strstr(name, "..") != NULL) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)name[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-' || c == '.';
        if (!ok) {
            return false;
        }
    }
    /* 확장자(.wav) 앞에 이름이 1자 이상 있어야 한다 */
    return n > 4 && name[n - 4] == '.';
}

bool sd_ambient_ensure_dir(void)
{
    if (!s_ready) {
        return false;
    }
    if (!dir_exists(SD_AMBIENT_DIR)) {
        (void)mkdir(SD_AMBIENT_DIR, 0777);
    }
    return dir_exists(SD_AMBIENT_DIR);
}

bool sd_ambient_delete(const char *name)
{
    if (!s_ready || !sd_ambient_upload_name_ok(name)) {
        return false;
    }
    char path[64];
    const int n = snprintf(path, sizeof(path), "%s/%s", SD_AMBIENT_DIR, name);
    if (n <= 0 || n >= (int)sizeof(path)) {
        return false;
    }
    return remove(path) == 0;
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
