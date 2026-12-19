/* v0.6.6 — 128GB SD카드 활용 4종의 SD카드 쪽 보관/도우미
 *
 *  - SD카드(/sdcard, FAT32)가 마운트된 경우에만 동작한다. SD카드가 없거나 SPIFFS 폴백이면
 *    sd_store_ready()가 false라 로그·알람음·TTS 캐시·배경은 조용히 건너뛰고 기존 기능은 그대로 돈다.
 *  - 로그는 뮤텍스로 한 줄씩 이어 쓰고 1MB를 넘으면 gonibot.log.1로 로테이션한다.
 *  - 모든 버퍼는 PSRAM(heap_caps_malloc)을 쓰고, 큰 지역 배열은 두지 않는다.
 */
#include "sd_store.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include "app_config.h"
#include "memo_store.h"
#include "timesync.h"

static const char *TAG = "sdstore";

static SemaphoreHandle_t s_mtx = NULL;
static bool s_ready = false;

static bool dir_exists(const char *path)
{
    struct stat st;
    return (stat(path, &st) == 0) && S_ISDIR(st.st_mode);
}

void sd_store_init(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    if (s_ready) {
        return;
    }
    if (!memo_store_on_sd()) {
        return; /* SD카드 없음(SPIFFS 폴백) — 기능 비활성 */
    }
    /* 이미 있으면 mkdir는 EEXIST로 실패하므로 결과는 무시하고 폴더 존재로 확인한다 */
    (void)mkdir(SD_SOUNDS_DIR, 0777);
    (void)mkdir(SD_TTS_DIR, 0777);
    (void)mkdir(SD_BG_DIR, 0777);
    (void)mkdir(SD_LOGS_DIR, 0777);
    if (!dir_exists(SD_SOUNDS_DIR) || !dir_exists(SD_TTS_DIR) || !dir_exists(SD_BG_DIR) ||
        !dir_exists(SD_LOGS_DIR)) {
        ESP_LOGW(TAG, "SD 활용 폴더를 만들지 못했습니다 (%s)", memo_store_root());
        return;
    }
    s_ready = true;
    ESP_LOGI(TAG, "SD 활용 폴더 준비 완료: %s/{sounds,tts,bg,logs}", memo_store_root());
}

bool sd_store_ready(void)
{
    return s_ready && memo_store_on_sd();
}

/* ---------- 4. 오프라인 자동 로그 ---------- */

static void log_lock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreTake(s_mtx, pdMS_TO_TICKS(300));
    }
}

static void log_unlock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreGive(s_mtx);
    }
}

void sd_log(const char *fmt, ...)
{
    if (!sd_store_ready()) {
        return;
    }
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    /* 줄바꿈은 한 줄로 접는다 */
    for (char *p = msg; *p != '\0'; p++) {
        if (*p == '\n' || *p == '\r') {
            *p = ' ';
        }
    }

    char ts[32];
    if (timesync_valid()) {
        struct tm t;
        timesync_kst_tm(&t);
        snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d", t.tm_year + 1900, t.tm_mon + 1,
                 t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    } else {
        snprintf(ts, sizeof(ts), "[+%lus]", (unsigned long)(esp_timer_get_time() / 1000000));
    }
    char line[256];
    const int n = snprintf(line, sizeof(line), "%s %s\n", ts, msg);
    if (n <= 0) {
        return;
    }
    const size_t len = ((size_t)n < sizeof(line)) ? (size_t)n : (sizeof(line) - 1);

    log_lock();
    struct stat st;
    size_t cur = (stat(SD_LOG_FILE, &st) == 0 && st.st_size > 0) ? (size_t)st.st_size : 0;
    if (cur > 0 && cur + len > SD_LOG_MAX_BYTES) {
        /* 1MB를 넘으면 gonibot.log → gonibot.log.1 로 로테이션 (예전 .1은 지운다) */
        remove(SD_LOG_OLD);
        rename(SD_LOG_FILE, SD_LOG_OLD);
        cur = 0;
    }
    FILE *fp = fopen(SD_LOG_FILE, "ab");
    if (fp != NULL) {
        fwrite(line, 1, len, fp);
        fclose(fp);
    }
    log_unlock();
}

size_t sd_log_size(void)
{
    if (!sd_store_ready()) {
        return 0;
    }
    struct stat st;
    if (stat(SD_LOG_FILE, &st) != 0 || st.st_size < 0) {
        return 0;
    }
    return (size_t)st.st_size;
}

char *sd_log_read_tail(size_t max_bytes, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (!sd_store_ready()) {
        return NULL;
    }
    FILE *fp = fopen(SD_LOG_FILE, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    const long sz = ftell(fp);
    if (sz <= 0) {
        fclose(fp);
        return NULL;
    }
    size_t want = (size_t)sz;
    if (want > max_bytes) {
        want = max_bytes;
    }
    if (fseek(fp, (long)((size_t)sz - want), SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    char *buf = (char *)heap_caps_malloc(want + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = (char *)malloc(want + 1);
    }
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    const size_t r = fread(buf, 1, want, fp);
    fclose(fp);
    buf[r] = '\0';
    if (out_len != NULL) {
        *out_len = r;
    }
    return buf;
}

bool sd_log_clear(void)
{
    if (!sd_store_ready()) {
        return false;
    }
    log_lock();
    const bool ok = (remove(SD_LOG_FILE) == 0) || (errno == ENOENT);
    log_unlock();
    return ok;
}

/* ---------- 2. 커스텀 알람음 ---------- */

bool sd_alarm_sound_exists(void)
{
    if (!sd_store_ready()) {
        return false;
    }
    struct stat st;
    return (stat(SD_ALARM_WAV, &st) == 0) && st.st_size > 44;
}

size_t sd_alarm_sound_size(void)
{
    if (!sd_store_ready()) {
        return 0;
    }
    struct stat st;
    if (stat(SD_ALARM_WAV, &st) != 0 || st.st_size <= 44) {
        return 0;
    }
    return (size_t)st.st_size;
}

const char *sd_alarm_sound_path(void)
{
    return SD_ALARM_WAV;
}

void sd_alarm_sound_remove(void)
{
    remove(SD_ALARM_WAV);
    remove(SD_ALARM_TMP);
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* 재생기(audio.c wav_stream_play)와 같은 조건의 PCM WAV인지 머리말만 검사한다. */
bool sd_wav_validate_file(const char *path, char *err, size_t errlen)
{
    if (err != NULL && errlen > 0) {
        err[0] = '\0';
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        if (err != NULL) {
            snprintf(err, errlen, "파일을 열지 못했습니다");
        }
        return false;
    }
    bool ok = false;
    const char *why = "";
    uint8_t hdr[12];
    if (fread(hdr, 1, 12, fp) != 12 || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        why = "RIFF/WAVE 헤더가 아닙니다";
        goto done;
    }
    bool have_fmt = false, have_data = false;
    uint16_t fmt = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    for (int g = 0; g < 24; g++) {
        uint8_t ck[8];
        if (fread(ck, 1, 8, fp) != 8) {
            break;
        }
        const uint32_t sz = rd_le32(ck + 4);
        if (memcmp(ck, "fmt ", 4) == 0) {
            uint8_t f[16];
            if (sz < 16 || fread(f, 1, 16, fp) != 16) {
                why = "fmt 청크가 짧습니다";
                goto done;
            }
            fmt = rd_le16(f);
            ch = rd_le16(f + 2);
            rate = rd_le32(f + 4);
            bits = rd_le16(f + 14);
            if (sz > 16 && fseek(fp, (long)((sz - 16) + (sz & 1u)), SEEK_CUR) != 0) {
                break;
            }
            have_fmt = true;
        } else if (memcmp(ck, "data", 4) == 0) {
            have_data = have_fmt && sz > 0;
            break;
        } else {
            const long skip = (long)(sz + (sz & 1u));
            if (skip < 0 || fseek(fp, skip, SEEK_CUR) != 0) {
                break;
            }
        }
    }
    if (!have_fmt) {
        why = "fmt 청크가 없습니다 (PCM WAV가 아닙니다)";
        goto done;
    }
    if (fmt != 1) {
        why = "PCM(format 1) WAV만 지원합니다";
        goto done;
    }
    if (ch != 1 && ch != 2) {
        why = "모노/스테레오 1~2채널만 지원합니다";
        goto done;
    }
    if (bits != 16 && bits != 8) {
        why = "16bit/8bit PCM만 지원합니다";
        goto done;
    }
    if (rate < 8000 || rate > 48000) {
        why = "샘플레이트는 8~48kHz만 지원합니다";
        goto done;
    }
    if (!have_data) {
        why = "data 청크가 없습니다";
        goto done;
    }
    ok = true;
done:
    fclose(fp);
    if (!ok && err != NULL && errlen > 0) {
        snprintf(err, errlen, "%s", why);
    }
    return ok;
}

bool sd_alarm_sound_install(void)
{
    if (!sd_store_ready()) {
        return false;
    }
    remove(SD_ALARM_WAV);
    if (rename(SD_ALARM_TMP, SD_ALARM_WAV) != 0) {
        remove(SD_ALARM_TMP);
        return false;
    }
    return true;
}

/* ---------- 2. TTS SD 캐시 ---------- */

uint32_t sd_tts_hash(const char *text, size_t len)
{
    uint32_t h = 2166136261u; /* FNV-1a 32bit */
    if (text != NULL) {
        for (size_t i = 0; i < len; i++) {
            h ^= (uint32_t)(unsigned char)text[i];
            h *= 16777619u;
        }
    }
    return h;
}

bool sd_tts_cache_path(uint32_t hash, size_t len, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    if (!sd_store_ready()) {
        out[0] = '\0';
        return false;
    }
    snprintf(out, cap, "%s/tts_%08x_%u.wav", SD_TTS_DIR, (unsigned)hash, (unsigned)len);
    return true;
}

int sd_tts_cache_count(void)
{
    if (!sd_store_ready()) {
        return 0;
    }
    DIR *d = opendir(SD_TTS_DIR);
    if (d == NULL) {
        return 0;
    }
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "tts_", 4) == 0 && strstr(de->d_name, ".wav") != NULL) {
            n++;
        }
    }
    closedir(d);
    return n;
}

/* 캐시 파일이 상한(SD_TTS_MAX_FILES)을 넘으면 가장 오래된 것부터 지운다 (저장할 때 한 번씩) */
void sd_tts_cache_saved(void)
{
    if (!sd_store_ready()) {
        return;
    }
    for (int round = 0; round < 8; round++) {
        DIR *d = opendir(SD_TTS_DIR);
        if (d == NULL) {
            return;
        }
        int n = 0;
        char oldest[128] = "";
        time_t oldest_t = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "tts_", 4) != 0 || strstr(de->d_name, ".wav") == NULL) {
                continue;
            }
            n++;
            char p[160];
            snprintf(p, sizeof(p), "%s/%s", SD_TTS_DIR, de->d_name);
            struct stat st;
            if (stat(p, &st) == 0) {
                if (oldest[0] == '\0' || st.st_mtime < oldest_t) {
                    oldest_t = st.st_mtime;
                    snprintf(oldest, sizeof(oldest), "%s", p);
                }
            }
        }
        closedir(d);
        if (n <= SD_TTS_MAX_FILES || oldest[0] == '\0') {
            return;
        }
        remove(oldest);
    }
}

/* ---------- 3. 대기화면 배경 ---------- */

bool sd_bg_exists(void)
{
    if (!sd_store_ready()) {
        return false;
    }
    struct stat st;
    return (stat(SD_BG_FILE, &st) == 0) && st.st_size == SD_BG_BYTES;
}

size_t sd_bg_size(void)
{
    if (!sd_store_ready()) {
        return 0;
    }
    struct stat st;
    if (stat(SD_BG_FILE, &st) != 0 || st.st_size < 0) {
        return 0;
    }
    return (size_t)st.st_size;
}

bool sd_bg_on_get(void)
{
    uint8_t v = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        const bool ok = (nvs_get_u8(h, NVS_KEY_BG_ON, &v) == ESP_OK);
        nvs_close(h);
        if (ok) {
            return v != 0;
        }
    }
    /* 설정이 없으면 배경 파일이 있을 때만 켜진 것으로 본다 */
    return sd_bg_exists();
}

bool sd_bg_on_set(bool on)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, NVS_KEY_BG_ON, on ? 1 : 0);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

bool sd_bg_install(void)
{
    if (!sd_store_ready()) {
        return false;
    }
    remove(SD_BG_FILE);
    if (rename(SD_BG_TMP, SD_BG_FILE) != 0) {
        remove(SD_BG_TMP);
        return false;
    }
    return sd_bg_exists();
}

void sd_bg_remove(void)
{
    remove(SD_BG_FILE);
    remove(SD_BG_TMP);
}
