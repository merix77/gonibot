/* v0.9.3 — 자주 쓰는 멘트·알림 TTS 오프라인 캐시 (main/tts_cache.c)
 *
 *  v0.6.6에서 sd_store.c 안에 있던 TTS 캐시(해시 파일 재사용)를 v0.9.3에서 이 파일로 옮기며
 *  문구 정규화 · 64bit 해시 · 짧은 문구 상한 · 통계 · 비우기 · 용량 상한을 더했다.
 *  - 캐시 키: 정규화한 문구의 FNV-1a 64bit + 바이트 수 → /sdcard/tts/tts_<16진수16>_<n>.wav
 *  - 저장: 같은 폴더 .tmp 에 쓴 뒤 rename (원자적). 실패하면 조용히 포기 → 온라인 TTS 그대로.
 *  - 상한: 2000건 / 500MB. 넘으면 수정 시각이 가장 오래된 것부터 삭제.
 *  - SD카드가 없거나 SPIFFS 폴백이면 tts_cache_ready() = false, 모든 함수가 no-op.
 */
#include "tts_cache.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ==== TTS_PURE_BEGIN ==== */

static bool tts_name_ok(const char *name, size_t n)
{
    if (n < 12 || n >= TTS_CACHE_NAME_MAX) {
        return false;
    }
    if (strncmp(name, "tts_", 4) != 0) {
        return false;
    }
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot - name != (long)n - 4 || strcmp(dot, ".wav") != 0) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)name[i];
        if (isalnum(c) || c == '_' || c == '.' || c == '-') {
            continue;
        }
        return false;
    }
    if (strstr(name, "..") != NULL) {
        return false;
    }
    return true;
}

size_t tts_cache_normalize(const char *in, size_t len, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (in == NULL || len == 0) {
        return 0;
    }
    size_t o = 0;
    bool pending_space = false;
    bool any = false;
    bool cut = false;
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)in[i];
        const bool space = (c == ' ' || c == '\t' || c == '\r' || c == '\n');
        if (space) {
            if (any) {
                pending_space = true;
            }
            continue;
        }
        if (pending_space) {
            if (o + 1 >= cap) {
                cut = true;
                break;
            }
            out[o++] = ' ';
            pending_space = false;
        }
        if (o + 1 >= cap) {
            cut = true;
            break;
        }
        out[o++] = (char)c;
        any = true;
    }
    if (cut) {
        /* 마지막 글자가 UTF-8 중간에서 잘렸으면 그 글자를 버린다 (해시가 깨진 글자에 걸리지 않게) */
        size_t i = o;
        while (i > 0 && ((unsigned char)out[i - 1] & 0xC0) == 0x80) {
            i--;
        }
        if (i > 0) {
            const unsigned char lead = (unsigned char)out[i - 1];
            size_t need = 1;
            if ((lead & 0xE0) == 0xC0) {
                need = 2;
            } else if ((lead & 0xF0) == 0xE0) {
                need = 3;
            } else if ((lead & 0xF8) == 0xF0) {
                need = 4;
            }
            const size_t have = o - (i - 1);
            if (have < need) {
                o = i - 1;
            }
        }
    }
    while (o > 0 && out[o - 1] == ' ') {
        o--;
    }
    out[o] = '\0';
    return o;
}

static uint64_t tts_hash64_update(uint64_t h, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t tts_hash64(const char *s, size_t n)
{
    return tts_hash64_update(1469598103934665603ull, s, n); /* FNV-1a 64bit */
}

bool tts_cache_name_for_variant(const char *norm, size_t len, const char *variant, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (norm == NULL || len == 0 || len > TTS_CACHE_TEXT_MAX) {
        return false;
    }
    uint64_t h = tts_hash64(norm, len);
    if (variant != NULL && variant[0] != '\0') {
        /* v0.9.8: 문구 해시 뒤에 0x1F 구분자 + "모델/성우"를 이어 해시한다.
         *  성우·모델이 바뀌면 같은 문구라도 다른 파일 이름이 되어 예전 성우 캐시가 나오지 않는다. */
        h ^= 0x1Full;
        h *= 1099511628211ull;
        h = tts_hash64_update(h, variant, strlen(variant));
    }
    const int n = snprintf(out, cap, "tts_%016llx_%u.wav", (unsigned long long)h, (unsigned)len);
    return n > 0 && (size_t)n < cap;
}

bool tts_cache_name_for(const char *norm, size_t len, char *out, size_t cap)
{
    return tts_cache_name_for_variant(norm, len, NULL, out, cap);
}

bool tts_cache_safe_name(const char *name)
{
    if (name == NULL) {
        return false;
    }
    return tts_name_ok(name, strlen(name));
}

/* ==== TTS_PURE_END ==== */

/* ==== TTS_DEVICE_BEGIN ==== */

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "sd_store.h"

static const char *TAG = "ttscache";

static bool s_inited = false;
static bool s_ready = false;
static volatile uint32_t s_hits = 0;
static volatile uint32_t s_misses = 0;
/* v0.9.8: 지금 TTS 모델·성우 변이("tts-1/alloy" 등). 비어 있으면 예전(v0.9.7) 캐시 이름 그대로. */
static char s_variant[48] = "";

void tts_cache_set_variant(const char *model, const char *voice)
{
    if (model == NULL || model[0] == '\0') {
        model = "";
    }
    if (voice == NULL || voice[0] == '\0') {
        voice = "";
    }
    if (model[0] == '\0' && voice[0] == '\0') {
        s_variant[0] = '\0';
        return;
    }
    snprintf(s_variant, sizeof(s_variant), "%s/%s", model, voice);
}
static int64_t s_scan_ms = 0;
static int s_scan_files = 0;
static uint64_t s_scan_bytes = 0;
static SemaphoreHandle_t s_mtx = NULL;

bool tts_cache_ready(void)
{
    return s_ready && sd_store_ready();
}

bool tts_cache_init(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    if (s_inited) {
        return s_ready;
    }
    s_inited = true;
    if (!sd_store_ready()) {
        s_ready = false;
        return false;
    }
    (void)mkdir(TTS_CACHE_DIR, 0777);
    struct stat st;
    if (stat(TTS_CACHE_DIR, &st) != 0 || !S_ISDIR(st.st_mode)) {
        ESP_LOGW(TAG, "TTS 캐시 폴더를 만들지 못했습니다: %s", TTS_CACHE_DIR);
        s_ready = false;
        return false;
    }
    s_ready = true;
    s_scan_ms = 0;
    return true;
}

bool tts_cache_key(const char *text, size_t len, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (text == NULL || len == 0) {
        return false;
    }
    if (!tts_cache_init() || !tts_cache_ready()) {
        return false;
    }
    char norm[TTS_CACHE_TEXT_MAX + 8];
    const size_t n = tts_cache_normalize(text, len, norm, sizeof(norm));
    if (n == 0 || n > TTS_CACHE_TEXT_MAX) {
        return false;
    }
    return tts_cache_name_for_variant(norm, n, s_variant, out, cap);
}

static void cache_path(const char *key, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s", TTS_CACHE_DIR, key);
}

bool tts_cache_load(const char *key, uint8_t *buf, size_t cap, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (buf == NULL || key == NULL || !tts_cache_safe_name(key) || !tts_cache_init() || !tts_cache_ready()) {
        return false;
    }
    char path[TTS_CACHE_NAME_MAX + 32];
    cache_path(key, path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        s_misses++;
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        s_misses++;
        return false;
    }
    const long sz = ftell(fp);
    if (sz < 64 || (size_t)sz > cap || (size_t)sz > TTS_CACHE_FILE_MAX) {
        fclose(fp);
        remove(path); /* 크기가 이상한 캐시는 지우고 새로 받는다 */
        s_misses++;
        return false;
    }
    rewind(fp);
    const size_t r = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (r != (size_t)sz || memcmp(buf, "RIFF", 4) != 0) {
        remove(path);
        s_misses++;
        return false;
    }
    s_hits++;
    if (out_len != NULL) {
        *out_len = r;
    }
    return true;
}

/* 디렉터리 집계 (3초 캐시) */
static void scan(bool fresh)
{
    const int64_t now = esp_timer_get_time() / 1000;
    if (!fresh && s_scan_ms > 0 && (now - s_scan_ms) < 3000 && now >= s_scan_ms) {
        return;
    }
    int n = 0;
    uint64_t bytes = 0;
    DIR *d = opendir(TTS_CACHE_DIR);
    if (d != NULL) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!tts_cache_safe_name(de->d_name)) {
                continue;
            }
            char p[TTS_CACHE_NAME_MAX + 32];
            snprintf(p, sizeof(p), "%s/%s", TTS_CACHE_DIR, de->d_name);
            struct stat st;
            if (stat(p, &st) == 0 && st.st_size > 0) {
                n++;
                bytes += (uint64_t)st.st_size;
            }
        }
        closedir(d);
    }
    s_scan_files = n;
    s_scan_bytes = bytes;
    s_scan_ms = now;
}

static void prune(void)
{
    for (int round = 0; round < 12; round++) {
        scan(true);
        if (s_scan_files <= TTS_CACHE_MAX_FILES && s_scan_bytes <= TTS_CACHE_MAX_BYTES) {
            return;
        }
        DIR *d = opendir(TTS_CACHE_DIR);
        if (d == NULL) {
            return;
        }
        char oldest[TTS_CACHE_NAME_MAX + 32] = "";
        long long oldest_t = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!tts_cache_safe_name(de->d_name)) {
                continue;
            }
            char p[TTS_CACHE_NAME_MAX + 32];
            snprintf(p, sizeof(p), "%s/%s", TTS_CACHE_DIR, de->d_name);
            struct stat st;
            if (stat(p, &st) != 0) {
                continue;
            }
            const long long t = (long long)st.st_mtime;
            if (oldest[0] == '\0' || t < oldest_t) {
                oldest_t = t;
                snprintf(oldest, sizeof(oldest), "%s", p);
            }
        }
        closedir(d);
        if (oldest[0] == '\0') {
            return;
        }
        if (remove(oldest) != 0) {
            return;
        }
    }
}

bool tts_cache_store(const char *key, const uint8_t *buf, size_t len)
{
    if (key == NULL || buf == NULL || len < 64 || len > TTS_CACHE_FILE_MAX || !tts_cache_safe_name(key)) {
        return false;
    }
    if (!tts_cache_init() || !tts_cache_ready()) {
        return false;
    }
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    char path[TTS_CACHE_NAME_MAX + 32];
    char tmp[TTS_CACHE_NAME_MAX + 40];
    cache_path(key, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return false;
    }
    FILE *fp = fopen(tmp, "wb");
    bool ok = false;
    if (fp != NULL) {
        const size_t w = fwrite(buf, 1, len, fp);
        const int ce = fclose(fp);
        if (w == len && ce == 0) {
            remove(path);
            if (rename(tmp, path) == 0) {
                ok = true;
            } else {
                /* rename 이 막히는 FAT 구현을 위해 직접 복사로 마무리 */
                FILE *src = fopen(tmp, "rb");
                FILE *dst = fopen(path, "wb");
                if (src != NULL && dst != NULL) {
                    uint8_t chunk[512];
                    size_t r;
                    ok = true;
                    while ((r = fread(chunk, 1, sizeof(chunk), src)) > 0) {
                        if (fwrite(chunk, 1, r, dst) != r) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (src != NULL) {
                    fclose(src);
                }
                if (dst != NULL) {
                    fclose(dst);
                }
                if (!ok) {
                    remove(path);
                }
            }
            remove(tmp);
        } else {
            remove(tmp);
        }
    }
    if (s_mtx != NULL) {
        xSemaphoreGive(s_mtx);
    }
    if (ok) {
        s_scan_ms = 0;
        prune();
    }
    return ok;
}

void tts_cache_stats(tts_cache_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->hits = s_hits;
    out->misses = s_misses;
    out->limit_files = TTS_CACHE_MAX_FILES;
    out->limit_bytes = TTS_CACHE_MAX_BYTES;
    out->text_max = TTS_CACHE_TEXT_MAX;
    if (!tts_cache_init() || !tts_cache_ready()) {
        return;
    }
    scan(false);
    out->files = s_scan_files;
    out->bytes = s_scan_bytes;
}

int tts_cache_clear(void)
{
    if (!tts_cache_init() || !tts_cache_ready()) {
        return 0;
    }
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    if (s_mtx != NULL && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return 0;
    }
    int removed = 0;
    DIR *d = opendir(TTS_CACHE_DIR);
    if (d != NULL) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            const bool wav = tts_cache_safe_name(de->d_name);
            const bool tmp = strncmp(de->d_name, "tts_", 4) == 0 && strstr(de->d_name, ".tmp") != NULL;
            if (!wav && !tmp) {
                continue;
            }
            char p[TTS_CACHE_NAME_MAX + 40];
            snprintf(p, sizeof(p), "%s/%s", TTS_CACHE_DIR, de->d_name);
            if (remove(p) == 0) {
                removed++;
            }
        }
        closedir(d);
    }
    s_scan_ms = 0;
    if (s_mtx != NULL) {
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGI(TAG, "TTS 캐시 비움: %d개", removed);
    return removed;
}
