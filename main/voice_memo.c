/* v0.9.3 — SD카드 음성 녹음 메모 보관함 (main/voice_memo.c)
 *
 *  "음성 메모"·"녹음해"·"녹음 시작"이라고 말하면 최대 VOICE_MEMO_MAX_SEC(120초)를
 *  /sdcard/voice_memos/YYYYMMDD_HHMMSS.wav (표준 PCM WAV 16kHz·16bit·mono)로 녹음한다.
 *  - 마이크는 이 파일의 별도 태스크(vm)가 잡는다. 음성 태스크는 vm_rec_wait()로 결과만 기다리므로
 *    반이중 마이크를 두 곳에서 열지 않는다(기존 호출어 감시·음성메모와 같은 규칙).
 *  - 250ms 조각(8KB)씩 SD카드에 바로 흘려 써서 120초(약 3.8MB)도 PSRAM 에 통째로 잡지 않는다.
 *    끝나면 RIFF/data 크기를 실제 길이로 다시 써서 PC·브라우저에서 바로 재생되게 한다.
 *  - 말이 끝나고 VOICE_MEMO_END_SILENCE_MS(3.5초) 조용하면 자동 저장, 아무 말이 없으면
 *    VOICE_MEMO_NO_SPEECH_MS(4초) 뒤 취소. 진행 중 PWR·BOOT/-·+/KEY·화면 터치는 즉시 저장 종료,
 *    웹 [취소]는 저장 없이 버린다.
 *  - SD카드가 없으면(SPIFFS 폴백) 저장하지 않고 "SD카드가 연결되어 있지 않아요"로 거절한다.
 *  - 목록은 디렉터리를 훑어 만든다(index.json 없음). 길이는 (크기-44)/32000초로 계산한다.
 *
 *  위쪽 VM_PURE 구간은 파일 입출력만 쓰는 순수 함수라 호스트 단위 시험에서 그대로 컴파일한다.
 */
#include "voice_memo.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ==== VM_PURE_BEGIN ==== */

#define VM_RATE     16000u /* AUDIO_REC_RATE 와 같다 (voice_memo.h 는 app_config.h 를 끌어오지 않는다) */
#define VM_BYTES_SEC (VM_RATE * 2u)

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* 44바이트 표준 PCM WAV 헤더 (16kHz·mono·16bit). data_bytes = PCM 바이트 수 */
size_t vm_wav_header(uint8_t *dst, size_t cap, uint32_t data_bytes)
{
    if (dst == NULL || cap < 44) {
        return 0;
    }
    memcpy(dst + 0, "RIFF", 4);
    put_le32(dst + 4, 36u + data_bytes); /* RIFF 크기 = 36 + data */
    memcpy(dst + 8, "WAVEfmt ", 8);
    put_le32(dst + 16, 16);              /* fmt 청크 크기 */
    put_le16(dst + 20, 1);               /* PCM */
    put_le16(dst + 22, 1);               /* mono */
    put_le32(dst + 24, VM_RATE);         /* sample rate */
    put_le32(dst + 28, VM_BYTES_SEC);    /* byte rate */
    put_le16(dst + 32, 2);               /* block align */
    put_le16(dst + 34, 16);              /* bits per sample */
    memcpy(dst + 36, "data", 4);
    put_le32(dst + 40, data_bytes);
    return 44;
}

static bool ends_with_wav(const char *s, size_t n)
{
    if (n < 4) {
        return false;
    }
    const char *e = s + n - 4;
    return tolower((unsigned char)e[0]) == '.' && tolower((unsigned char)e[1]) == 'w' &&
           tolower((unsigned char)e[2]) == 'a' && tolower((unsigned char)e[3]) == 'v';
}

/* 웹·API 가 보낸 이름이 안전한가 — 경로 구분자·상위 이동(..)·허용 밖 문자·확장자 위장을 모두 막는다.
 *  허용: 글자·숫자·'_'·'-' 로 된 줄기 + ".wav" (점은 확장자 하나뿐) */
bool vm_safe_name(const char *name)
{
    if (name == NULL) {
        return false;
    }
    const size_t n = strlen(name);
    if (n < 5 || n >= VM_NAME_MAX) {
        return false;
    }
    if (!ends_with_wav(name, n)) {
        return false;
    }
    for (size_t i = 0; i + 4 < n; i++) {
        const unsigned char c = (unsigned char)name[i];
        if (isalnum(c) || c == '_' || c == '-') {
            continue;
        }
        return false; /* '/', '\\', '.', ' ' 등은 모두 거부 */
    }
    return true;
}

bool vm_path_of(const char *dir, const char *name, char *out, size_t cap)
{
    if (dir == NULL || dir[0] == '\0' || out == NULL || cap == 0 || !vm_safe_name(name)) {
        if (out != NULL && cap > 0) {
            out[0] = '\0';
        }
        return false;
    }
    const int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

bool vm_time_name(char *out, size_t cap, int year, int mon, int mday, int hh, int mi, int ss, uint32_t seq)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    if (year < 2020 || year > 2100 || mon < 1 || mon > 12 || mday < 1 || mday > 31 || hh < 0 || hh > 23 ||
        mi < 0 || mi > 59 || ss < 0 || ss > 59) {
        out[0] = '\0';
        return false;
    }
    int n;
    if (seq == 0) {
        n = snprintf(out, cap, "%04d%02d%02d_%02d%02d%02d.wav", year, mon, mday, hh, mi, ss);
    } else {
        n = snprintf(out, cap, "%04d%02d%02d_%02d%02d%02d_%u.wav", year, mon, mday, hh, mi, ss,
                     (unsigned)seq);
    }
    if (n <= 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return false;
    }
    return true;
}

bool vm_seq_name(char *out, size_t cap, uint32_t seconds)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    const int n = snprintf(out, cap, "rec_%06u.wav", (unsigned)seconds);
    return n > 0 && (size_t)n < cap;
}

bool vm_name_time(const char *name, int *year, int *mon, int *mday, int *hh, int *mi, int *ss)
{
    if (name == NULL || strlen(name) < 19) {
        return false;
    }
    for (int i = 0; i < 8; i++) {
        if (!isdigit((unsigned char)name[i])) {
            return false;
        }
    }
    if (name[8] != '_') {
        return false;
    }
    for (int i = 9; i < 15; i++) {
        if (!isdigit((unsigned char)name[i])) {
            return false;
        }
    }
    const int y = (name[0] - '0') * 1000 + (name[1] - '0') * 100 + (name[2] - '0') * 10 + (name[3] - '0');
    const int mo = (name[4] - '0') * 10 + (name[5] - '0');
    const int d = (name[6] - '0') * 10 + (name[7] - '0');
    const int h = (name[9] - '0') * 10 + (name[10] - '0');
    const int m = (name[11] - '0') * 10 + (name[12] - '0');
    const int s = (name[13] - '0') * 10 + (name[14] - '0');
    if (y < 2020 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || m > 59 || s > 59) {
        return false;
    }
    if (year != NULL) {
        *year = y;
    }
    if (mon != NULL) {
        *mon = mo;
    }
    if (mday != NULL) {
        *mday = d;
    }
    if (hh != NULL) {
        *hh = h;
    }
    if (mi != NULL) {
        *mi = m;
    }
    if (ss != NULL) {
        *ss = s;
    }
    return true;
}

uint32_t vm_dur_ds(uint32_t data_bytes)
{
    if (data_bytes == 0) {
        return 0;
    }
    return (data_bytes + VM_BYTES_SEC / 20u) / (VM_BYTES_SEC / 10u); /* 반올림 */
}

/* RIFF/data 크기를 실제 파일 길이로 다시 쓴다. 이 함수가 고친 결과로 브라우저가 길이를 안다. */
bool vm_finalize_file(const char *path, uint32_t *data_bytes)
{
    if (data_bytes != NULL) {
        *data_bytes = 0;
    }
    if (path == NULL) {
        return false;
    }
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < 44) {
        return false;
    }
    const uint32_t data = (uint32_t)(st.st_size - 44);
    uint8_t hdr[44];
    if (vm_wav_header(hdr, sizeof(hdr), data) != 44) {
        return false;
    }
    FILE *fp = fopen(path, "r+b");
    if (fp == NULL) {
        return false;
    }
    bool ok = false;
    if (fseek(fp, 0, SEEK_SET) == 0 && fwrite(hdr, 1, sizeof(hdr), fp) == sizeof(hdr)) {
        ok = (fclose(fp) == 0);
    } else {
        fclose(fp);
    }
    if (ok && data_bytes != NULL) {
        *data_bytes = data;
    }
    return ok;
}

/* ==== VM_PURE_END ==== */

/* ==== VM_DEVICE_BEGIN ==== */

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_config.h"
#include "audio.h"
#include "memo_store.h"
#include "sd_store.h"
#include "timesync.h"
#include "voice.h"

static const char *TAG = "vmemo";

#define VM_CHUNK_MS     250 /* 조각 길이 — 4000샘플 = 8000바이트 */
#define VM_CHUNK_SAMPLES (16000 * VM_CHUNK_MS / 1000)
#define VM_CHUNK_BYTES   (VM_CHUNK_SAMPLES * 2)
#define VM_SUBFRAME      480 /* 30ms — 화면 마이크 게이지용 */
#define VM_SPEECH_RMS    250 /* voice.c VOICE_SPEECH_RMS 와 같다 */
#define VM_VAD_MIN_RMS   200 /* voice.c VOICE_VAD_MIN_RMS 와 같다 */

static bool s_inited = false;
static bool s_ready = false;
static char s_last_err[96] = "";
static SemaphoreHandle_t s_lock = NULL; /* 목록·삭제 보호 (httpd + voice) */

static volatile bool s_active = false;
static volatile bool s_stop = false;
static volatile bool s_cancel = false;
static volatile uint32_t s_elapsed_ms = 0;
static int s_req_sec = 0;
static SemaphoreHandle_t s_go = NULL;
static SemaphoreHandle_t s_done = NULL;
static TaskHandle_t s_task = NULL;
static vm_rec_result_t s_result;

/* 디렉터리 집계 캐시 (3초) — 웹 0.8초 폴링이 매번 SD를 훑지 않게 */
static int64_t s_cache_ms = 0;
static int s_cache_count = -1;
static uint64_t s_cache_bytes = 0;

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_err, sizeof(s_last_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_last_err);
}

const char *vm_last_error(void)
{
    return s_last_err;
}

static void vm_lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, pdMS_TO_TICKS(3000));
    }
}

static void vm_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

static void cache_invalidate(void)
{
    s_cache_ms = 0;
    s_cache_count = -1;
}

const char *vm_dir(void)
{
    return s_ready ? VM_DIR : "";
}

bool vm_ready(void)
{
    return s_ready && sd_store_ready();
}

bool vm_init(void)
{
    if (s_inited) {
        return s_ready;
    }
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (s_go == NULL) {
        s_go = xSemaphoreCreateBinary();
    }
    if (s_done == NULL) {
        s_done = xSemaphoreCreateBinary();
    }
    s_inited = true;
    if (!sd_store_ready()) {
        s_ready = false;
        set_err("SD카드가 인식되지 않았습니다");
        return false;
    }
    (void)mkdir(VM_DIR, 0777); /* 이미 있으면 EEXIST */
    struct stat st;
    if (stat(VM_DIR, &st) != 0 || !S_ISDIR(st.st_mode)) {
        s_ready = false;
        set_err("음성 메모 폴더를 만들지 못했습니다 (%s)", VM_DIR);
        return false;
    }
    s_ready = true;
    cache_invalidate();
    return true;
}

/* 이름 하나를 정한다 — 시각이 맞으면 시각 이름(충돌 시 _2, _3…), 아니면 rec_<경과초> */
static bool pick_name(char *out, size_t cap)
{
    char cand[VM_NAME_MAX];
    char path[VM_PATH_MAX];
    struct stat st;
    if (timesync_valid()) {
        struct tm t;
        timesync_kst_tm(&t);
        for (uint32_t seq = 0; seq < 100; seq++) {
            if (!vm_time_name(cand, sizeof(cand), t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour,
                              t.tm_min, t.tm_sec, seq)) {
                break;
            }
            if (!vm_path_of(VM_DIR, cand, path, sizeof(path))) {
                break;
            }
            if (stat(path, &st) != 0) {
                snprintf(out, cap, "%s", cand);
                return true;
            }
        }
    }
    const uint32_t base = (uint32_t)(esp_timer_get_time() / 1000000);
    for (uint32_t add = 0; add < 100; add++) {
        if (!vm_seq_name(cand, sizeof(cand), base + add)) {
            break;
        }
        if (!vm_path_of(VM_DIR, cand, path, sizeof(path))) {
            break;
        }
        if (stat(path, &st) != 0) {
            snprintf(out, cap, "%s", cand);
            return true;
        }
    }
    set_err("사용할 파일 이름을 정하지 못했습니다");
    return false;
}

/* 디렉터리 한 번 훑기: 유효 WAV 개수·바이트 합 */
static int scan_dir(int *count_out, uint64_t *bytes_out)
{
    if (!vm_ready()) {
        return 0;
    }
    DIR *d = opendir(VM_DIR);
    if (d == NULL) {
        return 0;
    }
    int n = 0;
    uint64_t bytes = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!vm_safe_name(de->d_name)) {
            continue;
        }
        char path[VM_PATH_MAX];
        if (!vm_path_of(VM_DIR, de->d_name, path, sizeof(path))) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0 || st.st_size <= 44) {
            continue;
        }
        n++;
        bytes += (uint64_t)st.st_size;
    }
    closedir(d);
    if (count_out != NULL) {
        *count_out = n;
    }
    if (bytes_out != NULL) {
        *bytes_out = bytes;
    }
    return n;
}

static void cache_refresh(bool fresh)
{
    if (!vm_init()) {
        s_cache_count = 0;
        s_cache_bytes = 0;
        return;
    }
    const int64_t now = esp_timer_get_time() / 1000;
    if (!fresh && s_cache_count >= 0 && (now - s_cache_ms) < 3000 && now >= s_cache_ms) {
        return;
    }
    int n = 0;
    uint64_t b = 0;
    scan_dir(&n, &b);
    s_cache_count = n;
    s_cache_bytes = b;
    s_cache_ms = now;
}

int vm_count(void)
{
    cache_refresh(false);
    return s_cache_count < 0 ? 0 : s_cache_count;
}

uint64_t vm_total_bytes(void)
{
    cache_refresh(false);
    return s_cache_bytes;
}

/* 이름 → 정렬 키. 시각 이름이면 YYYYMMDDHHMMSS, 아니면 파일 수정시각 */
static int64_t name_sort_key(const char *name, const char *path)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (vm_name_time(name, &y, &mo, &d, &h, &mi, &s)) {
        return (int64_t)y * 10000000000LL + (int64_t)mo * 100000000LL + (int64_t)d * 1000000LL +
               (int64_t)h * 10000LL + (int64_t)mi * 100LL + (int64_t)s;
    }
    struct stat st;
    if (stat(path, &st) == 0 && st.st_mtime > 0) {
        return (int64_t)st.st_mtime;
    }
    return 0;
}

static int cmp_desc(const void *a, const void *b)
{
    const vm_item_t *x = (const vm_item_t *)a;
    const vm_item_t *y = (const vm_item_t *)b;
    if (x->sort_key < y->sort_key) {
        return 1;
    }
    if (x->sort_key > y->sort_key) {
        return -1;
    }
    return strcmp(y->name, x->name); /* 같은 시각이면 이름 역순 = 최신 접미사 먼저 */
}

int vm_list(vm_item_t *out, int max, int *total_out)
{
    if (total_out != NULL) {
        *total_out = 0;
    }
    if (out == NULL || max <= 0 || !vm_init() || !vm_ready()) {
        return 0;
    }
    int total = scan_dir(NULL, NULL);
    if (total_out != NULL) {
        *total_out = total;
    }
    if (total <= 0) {
        return 0;
    }
    const int cap = (total < VM_MAX_KEEP) ? total : VM_MAX_KEEP;
    vm_item_t *all = (vm_item_t *)heap_caps_malloc(sizeof(vm_item_t) * (size_t)cap,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (all == NULL) {
        all = (vm_item_t *)heap_caps_malloc(sizeof(vm_item_t) * (size_t)cap, MALLOC_CAP_8BIT);
    }
    if (all == NULL) {
        set_err("목록 버퍼 메모리 없음");
        return 0;
    }
    int n = 0;
    DIR *d = opendir(VM_DIR);
    if (d != NULL) {
        struct dirent *de;
        while (n < cap && (de = readdir(d)) != NULL) {
            if (!vm_safe_name(de->d_name)) {
                continue;
            }
            char path[VM_PATH_MAX];
            if (!vm_path_of(VM_DIR, de->d_name, path, sizeof(path))) {
                continue;
            }
            struct stat st;
            if (stat(path, &st) != 0 || st.st_size <= 44) {
                continue;
            }
            memset(&all[n], 0, sizeof(all[n]));
            snprintf(all[n].name, sizeof(all[n].name), "%s", de->d_name);
            all[n].size = (uint32_t)st.st_size;
            all[n].dur_ds = vm_dur_ds((uint32_t)st.st_size - 44);
            all[n].sort_key = name_sort_key(de->d_name, path);
            n++;
        }
        closedir(d);
    }
    qsort(all, (size_t)n, sizeof(vm_item_t), cmp_desc);
    const int k = (n < max) ? n : max;
    memcpy(out, all, sizeof(vm_item_t) * (size_t)k);
    heap_caps_free(all);
    return k;
}

int vm_delete(const char *name)
{
    if (name == NULL) {
        return 0;
    }
    if (!vm_init() || !vm_ready()) {
        return 0;
    }
    char path[VM_PATH_MAX];
    if (!vm_path_of(VM_DIR, name, path, sizeof(path))) {
        set_err("허용되지 않는 파일 이름: %s", name);
        return 0;
    }
    vm_lock();
    int n = 0;
    if (remove(path) == 0) {
        n = 1;
    } else if (errno != ENOENT) {
        set_err("삭제 실패: %s (errno %d)", name, errno);
    }
    cache_invalidate();
    vm_unlock();
    if (n > 0) {
        ESP_LOGI(TAG, "음성 메모 삭제: %s", name);
        sd_log("MEMO", "음성 메모 삭제 %s", name);
    }
    return n;
}

int vm_delete_all(void)
{
    if (!vm_init() || !vm_ready()) {
        return 0;
    }
    int removed = 0;
    vm_lock();
    DIR *d = opendir(VM_DIR);
    if (d != NULL) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!vm_safe_name(de->d_name)) {
                continue;
            }
            char path[VM_PATH_MAX];
            if (!vm_path_of(VM_DIR, de->d_name, path, sizeof(path))) {
                continue;
            }
            if (remove(path) == 0) {
                removed++;
            }
        }
        closedir(d);
    }
    cache_invalidate();
    vm_unlock();
    if (removed > 0) {
        ESP_LOGI(TAG, "음성 메모 전체 삭제: %d건", removed);
        sd_log("MEMO", "음성 메모 전체 삭제 %d건", removed);
    }
    return removed;
}

/* 가장 오래된 파일 이름 (정리용). 없으면 false */
static bool oldest_name(char *out, size_t cap)
{
    DIR *d = opendir(VM_DIR);
    if (d == NULL) {
        return false;
    }
    int64_t best = 0;
    bool found = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!vm_safe_name(de->d_name)) {
            continue;
        }
        char path[VM_PATH_MAX];
        if (!vm_path_of(VM_DIR, de->d_name, path, sizeof(path))) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0 || st.st_size <= 44) {
            continue;
        }
        const int64_t key = name_sort_key(de->d_name, path);
        if (!found || key < best) {
            best = key;
            found = true;
            snprintf(out, cap, "%s", de->d_name);
        }
    }
    closedir(d);
    return found;
}

/* 저장 뒤: 건수 상한(VM_MAX_KEEP)과 SD 여유(VM_MIN_FREE)를 지키도록 오래된 것부터 지운다 */
static void prune(void)
{
    int count = 0;
    scan_dir(&count, NULL);
    int guard = 0;
    char name[VM_NAME_MAX];
    while (count > VM_MAX_KEEP && guard++ < 16 && oldest_name(name, sizeof(name))) {
        if (vm_delete(name) <= 0) {
            break;
        }
        count--;
        ESP_LOGW(TAG, "음성 메모 %d건 상한 초과 → 오래된 %s 삭제", VM_MAX_KEEP, name);
    }
    /* 남은 공간이 VM_MIN_FREE 보다 적어질 때만 오래된 것부터 정리 */
    for (guard = 0; guard < 8; guard++) {
        const uint64_t freeb = memo_store_free_bytes(); /* v0.9.6: uint64_t — 32bit size_t 잘림 방지 */
        memo_store_total_bytes(); /* 캐시 갱신용 */
        if (freeb == 0 || freeb >= VM_MIN_FREE) {
            break;
        }
        if (!oldest_name(name, sizeof(name))) {
            break;
        }
        ESP_LOGW(TAG, "SD 여유 %lluMB < %uMB → 오래된 음성 메모 %s 삭제",
                 (unsigned long long)(freeb / (1024ULL * 1024ULL)),
                 (unsigned)(VM_MIN_FREE / (1024 * 1024)), name);
        if (vm_delete(name) <= 0) {
            break;
        }
    }
    cache_invalidate();
}

/* 실제 녹음 실행 (vm 태스크). 결과는 s_result 에 남긴다. */
static void do_record_run(int max_sec)
{
    memset(&s_result, 0, sizeof(s_result));
    s_result.status = VM_REC_ERROR;
    s_elapsed_ms = 0;
    /* s_stop/s_cancel 은 vm_rec_start()가 지운다 — 여기서 지우면 시작 직후의 멈춤 요청을 놓친다 */

    if (!vm_ready()) {
        s_result.status = VM_REC_NO_SD;
        snprintf(s_result.error, sizeof(s_result.error), "SD카드가 연결되어 있지 않아요");
        s_active = false;
        return;
    }

    char name[VM_NAME_MAX] = "";
    char path[VM_PATH_MAX] = "";
    if (!pick_name(name, sizeof(name)) || !vm_path_of(VM_DIR, name, path, sizeof(path))) {
        snprintf(s_result.error, sizeof(s_result.error), "%s", s_last_err[0] ? s_last_err : "이름 생성 실패");
        s_active = false;
        return;
    }

    uint8_t *chunk = (uint8_t *)heap_caps_malloc(VM_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (chunk == NULL) {
        chunk = (uint8_t *)malloc(VM_CHUNK_BYTES);
    }
    if (chunk == NULL) {
        snprintf(s_result.error, sizeof(s_result.error), "녹음 버퍼 메모리 없음");
        s_active = false;
        return;
    }

    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        snprintf(s_result.error, sizeof(s_result.error), "파일을 열지 못했습니다");
        ESP_LOGW(TAG, "음성 메모 파일 열기 실패: %s (errno %d)", path, errno);
        free(chunk);
        s_active = false;
        return;
    }
    uint8_t hdr[44];
    vm_wav_header(hdr, sizeof(hdr), 0);
    bool io_ok = (fwrite(hdr, 1, sizeof(hdr), fp) == sizeof(hdr));

    uint32_t data_bytes = 0;
    bool speech = false;
    int silence_ms = 0;
    int peak = 0;
    bool cancelled = false;
    bool stopped = false;

    if (io_ok && !audio_mic_open()) {
        io_ok = false;
        snprintf(s_result.error, sizeof(s_result.error), "%s", audio_last_error());
    }

    while (io_ok) {
        if (s_cancel) {
            cancelled = true;
            break;
        }
        if (s_stop) {
            stopped = true;
            break;
        }
        if ((int)(data_bytes / 2) >= (int)(16000u * (uint32_t)max_sec)) {
            break; /* 안전 상한 */
        }
        const int n = audio_mic_read((int16_t *)chunk, VM_CHUNK_SAMPLES);
        if (n <= 0) {
            io_ok = false;
            snprintf(s_result.error, sizeof(s_result.error), "%s", audio_last_error());
            break;
        }
        int64_t sum = 0;
        const int16_t *pcm = (const int16_t *)chunk;
        for (int i = 0; i < n; i++) {
            sum += (int64_t)pcm[i] * pcm[i];
        }
        const int rms = (int)sqrtf((float)sum / (float)n);
        int max_sub = 0;
        for (int off = 0; off < n; off += VM_SUBFRAME) {
            const int len = (n - off < VM_SUBFRAME) ? (n - off) : VM_SUBFRAME;
            int64_t ssum = 0;
            for (int i = 0; i < len; i++) {
                const int32_t v = pcm[off + i];
                ssum += (int64_t)v * v;
            }
            const int sub = (int)sqrtf((float)ssum / (float)len);
            if (sub > max_sub) {
                max_sub = sub;
            }
            voice_mic_level_publish(sub);
        }
        if (rms > peak) {
            peak = rms;
        }
        if (fwrite(chunk, 1, (size_t)n * 2, fp) != (size_t)n * 2) {
            io_ok = false;
            snprintf(s_result.error, sizeof(s_result.error), "SD카드에 쓰지 못했습니다 (errno %d)", errno);
            break;
        }
        data_bytes += (uint32_t)n * 2;
        s_elapsed_ms = (uint32_t)((uint64_t)data_bytes * 1000u / VM_BYTES_SEC);

        const int chunk_ms = n * 1000 / 16000;
        if (rms > VM_SPEECH_RMS) {
            speech = true;
            silence_ms = 0;
        } else if (speech && max_sub > VM_SPEECH_RMS) {
            silence_ms = 0;
        } else {
            silence_ms += chunk_ms;
        }
        if (speech) {
            if (silence_ms >= VOICE_MEMO_END_SILENCE_MS) {
                break; /* 말이 끝났다 — 자동 저장 */
            }
        } else if (s_elapsed_ms >= VOICE_MEMO_NO_SPEECH_MS) {
            if (peak >= VM_VAD_MIN_RMS) {
                speech = true; /* 작은 말소리 — 3.5초 침묵 규칙으로 넘긴다 */
            } else {
                cancelled = true; /* 아무 말도 없음 — 저장하지 않는다 */
                break;
            }
        }
        (void)chunk_ms;
    }

    if (io_ok) {
        audio_mic_close();
    }
    const int cerr = fclose(fp);
    free(chunk);

    if (io_ok && cerr != 0) {
        io_ok = false;
        snprintf(s_result.error, sizeof(s_result.error), "파일 마무리 실패 (errno %d)", errno);
    }

    if (!io_ok) {
        remove(path);
        s_result.status = VM_REC_ERROR;
        ESP_LOGW(TAG, "음성 메모 녹음 실패: %s", s_result.error);
        sd_log("ERR", "음성 메모 실패: %.80s", s_result.error);
        s_active = false;
        return;
    }

    if (cancelled || data_bytes < VM_MIN_DATA) {
        remove(path);
        s_result.status = cancelled ? VM_REC_CANCELLED : VM_REC_TOO_SHORT;
        s_result.dur_ds = vm_dur_ds(data_bytes);
        ESP_LOGI(TAG, "음성 메모 %s (%u바이트)", cancelled ? "취소" : "너무 짧아 버림", (unsigned)data_bytes);
        sd_log("MEMO", "음성 메모 %s", cancelled ? "취소" : "너무 짧아 버림");
        s_active = false;
        return;
    }

    uint32_t fixed = data_bytes;
    if (!vm_finalize_file(path, &fixed)) {
        snprintf(s_result.error, sizeof(s_result.error), "WAV 헤더를 고치지 못했습니다");
        remove(path);
        s_result.status = VM_REC_ERROR;
        s_active = false;
        return;
    }

    snprintf(s_result.name, sizeof(s_result.name), "%s", name);
    s_result.dur_ds = vm_dur_ds(fixed);
    s_result.bytes = fixed + 44;
    s_result.status = VM_REC_SAVED;
    cache_invalidate();
    ESP_LOGI(TAG, "음성 메모 저장: %s (%u.%u초, %uKB%s)", name, (unsigned)(s_result.dur_ds / 10),
             (unsigned)(s_result.dur_ds % 10), (unsigned)(s_result.bytes / 1024),
             stopped ? ", 버튼으로 멈춤" : ", 무음 자동 종료");
    sd_log("MEMO", "음성 메모 저장 %s (%u.%u초, %uKB)", name, (unsigned)(s_result.dur_ds / 10),
           (unsigned)(s_result.dur_ds % 10), (unsigned)(s_result.bytes / 1024));
    prune();
    s_active = false;
}

static void vm_task(void *arg)
{
    (void)arg;
    while (true) {
        if (xSemaphoreTake(s_go, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        do_record_run(s_req_sec);
        xSemaphoreGive(s_done);
    }
}

bool vm_rec_start(int max_sec)
{
    if (!vm_init() || !vm_ready()) {
        snprintf(s_result.error, sizeof(s_result.error), "SD카드가 연결되어 있지 않아요");
        s_result.status = VM_REC_NO_SD;
        set_err("SD카드가 연결되어 있지 않아요");
        return false;
    }
    if (s_active) {
        set_err("이미 녹음 중입니다");
        return false;
    }
    if (s_task == NULL) {
        if (xTaskCreate(vm_task, "vm", 6144, NULL, 4, &s_task) != pdPASS) {
            set_err("녹음 태스크를 만들지 못했습니다");
            s_task = NULL;
            return false;
        }
    }
    s_req_sec = (max_sec <= 0 || max_sec > VOICE_MEMO_MAX_SEC) ? VOICE_MEMO_MAX_SEC : max_sec;
    s_stop = false;
    s_cancel = false;
    s_elapsed_ms = 0;
    s_active = true;
    xSemaphoreGive(s_go);
    set_err("");
    return true;
}

void vm_rec_stop(void)
{
    if (s_active) {
        s_stop = true;
    }
}

void vm_rec_cancel(void)
{
    if (s_active) {
        s_cancel = true;
    }
}

bool vm_rec_active(void)
{
    return s_active;
}

uint32_t vm_rec_elapsed_ms(void)
{
    return s_active ? s_elapsed_ms : 0;
}

bool vm_rec_wait(vm_rec_result_t *out, uint32_t timeout_ms)
{
    if (s_done == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false; /* 아직 녹음 중 — 부르는 쪽이 계속 기다리거나 직접 vm_rec_cancel() 한다 */
    }
    if (out != NULL) {
        *out = s_result;
    }
    return true;
}
