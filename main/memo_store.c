/* 음성메모 저장소 (v0.4.0, v0.4.8 저장 실패 수정, v0.5.0 SD카드 우선)
 *
 * v0.5.0: FAT32 SD카드가 꽂혀 있으면 BSP `bsp_sdcard_mount()`(SDMMC 1bit: CLK GPIO2, CMD GPIO1,
 *  D0 GPIO3)로 /sdcard에 먼저 마운트하고, 메모(/sdcard/memo_NNNN.wav)와 호출 응답 캐시
 *  (/sdcard/wake_reply.wav)를 SD카드에 저장한다. SD카드가 없거나 마운트에 실패할 때만
 *  예전처럼 SPIFFS 파티션 \"storage\"를 /storage에 마운트해 폴백한다.
 *  - BSP 기본 Kconfig(CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL=n) 그대로라 SD카드를 자동 포맷하지 않는다.
 */
#include "memo_store.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"

#include "app_config.h"

#ifndef BSP_SD_MOUNT_POINT
#define BSP_SD_MOUNT_POINT "/sdcard"
#endif

static const char *TAG = "memo";

static bool s_mounted = false;
static bool s_on_sd = false;              /* true = /sdcard(FAT32), false = /storage(SPIFFS) */
static char s_dir[24] = MEMO_MOUNT_POINT; /* 지금 쓰는 저장소 뿌리 */
static char s_last_err[96] = "";

/* FAT f_getfree는 카드 용량이 크면 수십 ms 걸릴 수 있어 3초 캐시한다 */
#define USAGE_CACHE_MS 3000
static int64_t s_usage_ms = 0;
static uint64_t s_usage_total = 0;
static uint64_t s_usage_free = 0;

/* v0.4.8: 왜 저장에 실패했는지 화면·웹에서 바로 보이게 남긴다 */
static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_err, sizeof(s_last_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_last_err);
}

const char *memo_store_last_error(void)
{
    return s_last_err;
}

bool memo_store_mounted(void)
{
    return s_mounted;
}

bool memo_store_on_sd(void)
{
    return s_mounted && s_on_sd;
}

const char *memo_store_root(void)
{
    return s_mounted ? s_dir : MEMO_MOUNT_POINT;
}

/* SPIFFS 전체/사용 바이트. 실패하면 false */
static bool spiffs_usage(size_t *total, size_t *used)
{
    if (esp_spiffs_info(MEMO_PARTITION, total, used) != ESP_OK) {
        return false;
    }
    return true;
}

/* 지금 저장소(SD카드 또는 SPIFFS)의 전체/남은 바이트. 실패하면 false */
static bool storage_usage(uint64_t *total, uint64_t *freeb, bool fresh)
{
    if (!s_mounted) {
        return false;
    }
    if (!fresh && s_usage_ms > 0 && (esp_timer_get_time() / 1000 - s_usage_ms) < USAGE_CACHE_MS) {
        *total = s_usage_total;
        *freeb = s_usage_free;
        return true;
    }
    uint64_t t = 0, f = 0;
    if (s_on_sd) {
        if (esp_vfs_fat_info(s_dir, &t, &f) != ESP_OK) {
            return false;
        }
    } else {
        size_t st = 0, su = 0;
        if (!spiffs_usage(&st, &su)) {
            return false;
        }
        t = st;
        f = (su < st) ? (uint64_t)(st - su) : 0;
    }
    s_usage_total = t;
    s_usage_free = f;
    s_usage_ms = esp_timer_get_time() / 1000;
    *total = t;
    *freeb = f;
    return true;
}

size_t memo_store_free_bytes(void)
{
    uint64_t total = 0, freeb = 0;
    if (!storage_usage(&total, &freeb, false)) {
        return 0;
    }
    return (size_t)freeb;
}

size_t memo_store_total_bytes(void)
{
    uint64_t total = 0, freeb = 0;
    if (!storage_usage(&total, &freeb, false)) {
        return 0;
    }
    return (size_t)total;
}

/* v0.5.0: SD카드 마운트 시도. 성공하면 /sdcard, 실패하면 false */
static bool mount_sd(void)
{
    errno = 0;
    esp_err_t err = bsp_sdcard_mount();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD카드 마운트 실패 (%s) — SPIFFS로 폴백", esp_err_to_name(err));
        return false;
    }
    snprintf(s_dir, sizeof(s_dir), "%s", BSP_SD_MOUNT_POINT);
    s_on_sd = true;
    s_usage_ms = 0;
    return true;
}

/* v0.4.8: SPIFFS에는 mkdir가 없다(esp_spiffs의 vfs_spiffs_mkdir는 ENOTSUP를 돌려준다).
 * 그래서 폴더를 만들지 않고 마운트 뿌리(MEMO_DIR = /storage)에 바로 저장한다.
 * v0.4.0~0.4.7은 여기서 mkdir 실패 → s_mounted=false → 메모 저장이 늘 -1(실패)이었다. */
static bool ensure_dir(void)
{
    /* 폴더가 필요 없으므로 마운트 여부만 확인한다 */
    return s_mounted;
}

bool memo_store_init(void)
{
    if (s_mounted) {
        return true;
    }

    /* v0.5.0: SD카드(FAT32)가 꽂혀 있으면 먼저 /sdcard로 마운트한다 */
    if (mount_sd()) {
        s_mounted = true;
        s_last_err[0] = '\0';
        uint64_t total = 0, freeb = 0;
        if (storage_usage(&total, &freeb, true)) {
            ESP_LOGI(TAG, "SD카드 마운트 완료: %s 전체 %uMB / 남음 %uMB", s_dir,
                     (unsigned)(total / (1024 * 1024)), (unsigned)(freeb / (1024 * 1024)));
        } else {
            ESP_LOGI(TAG, "SD카드 마운트 완료: %s (용량 확인 실패)", s_dir);
        }
        return true;
    }

    /* SD카드가 없으면 기존 SPIFFS(/storage)로 폴백 */
    s_on_sd = false;
    snprintf(s_dir, sizeof(s_dir), "%s", MEMO_MOUNT_POINT);
    s_usage_ms = 0;

    esp_vfs_spiffs_conf_t conf = {
        .base_path = MEMO_MOUNT_POINT,
        .partition_label = MEMO_PARTITION,
        .max_files = 6,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        set_err("저장소 마운트 실패 (SD 없음, SPIFFS %s)", esp_err_to_name(err));
        return false;
    }

    size_t total = 0, used = 0;
    if (spiffs_usage(&total, &used)) {
        ESP_LOGI(TAG, "SPIFFS 마운트 완료(폴백): 전체 %u / 사용 %u 바이트", (unsigned)total, (unsigned)used);
    }

    s_mounted = true;
    if (!ensure_dir()) {
        ESP_LOGW(TAG, "메모 저장소 마운트 상태를 확인하지 못했습니다");
    }
    s_last_err[0] = '\0';
    return true;
}

bool memo_store_path(int id, const char *ext, char *out, size_t out_len)
{
    if (out == NULL || out_len == 0 || id <= 0) {
        return false;
    }
    snprintf(out, out_len, "%s/memo_%04d.%s", s_dir, id, ext);
    return true;
}

bool memo_store_cache_path(const char *name, char *out, size_t out_len)
{
    if (name == NULL || name[0] == '\0' || out == NULL || out_len == 0) {
        return false;
    }
    if (!s_mounted) {
        memo_store_init();
    }
    snprintf(out, out_len, "%s/%s", memo_store_root(), name);
    return true;
}

/* 디렉터리에서 메모 id를 오름차순으로 모은다. 반환값 = 개수 */
static int scan_ids(int *ids, int cap)
{
    int n = 0;
    if (!s_mounted) {
        return 0;
    }
    DIR *d = opendir(s_dir);
    if (d == NULL) {
        return 0;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < cap) {
        unsigned long id = 0;
        char ext[8] = {0};
        if (sscanf(de->d_name, "memo_%lu.%7s", &id, ext) == 2 && id > 0 && strcmp(ext, "wav") == 0) {
            ids[n++] = (int)id;
        }
    }
    closedir(d);
    /* 작은 수라 단순 정렬 */
    for (int i = 1; i < n; i++) {
        const int v = ids[i];
        int j = i - 1;
        while (j >= 0 && ids[j] > v) {
            ids[j + 1] = ids[j];
            j--;
        }
        ids[j + 1] = v;
    }
    return n;
}

int memo_store_count(void)
{
    int ids[32];
    return scan_ids(ids, 32);
}

static int max_files(void)
{
    return s_on_sd ? MEMO_MAX_FILES_SD : MEMO_MAX_FILES;
}

static void remove_memo(int id)
{
    char path[96];
    if (memo_store_path(id, "wav", path, sizeof(path))) {
        remove(path);
    }
    if (memo_store_path(id, "txt", path, sizeof(path))) {
        remove(path);
    }
}

bool memo_store_get(int index, memo_info_t *out)
{
    if (out == NULL || index < 0) {
        return false;
    }
    int ids[32];
    const int n = scan_ids(ids, 32);
    if (index >= n) {
        return false;
    }
    const int id = ids[n - 1 - index]; /* 0 = 가장 최근 */
    memset(out, 0, sizeof(*out));
    out->id = id;

    char path[96];
    if (memo_store_path(id, "wav", path, sizeof(path))) {
        struct stat st;
        if (stat(path, &st) == 0) {
            out->size = (size_t)st.st_size;
        }
    }
    if (memo_store_path(id, "txt", path, sizeof(path))) {
        FILE *fp = fopen(path, "rb");
        if (fp != NULL) {
            size_t r = fread(out->text, 1, sizeof(out->text) - 1, fp);
            out->text[r] = '\0';
            fclose(fp);
        }
    }
    return true;
}

static void drop_oldest(int count)
{
    for (int k = 0; k < count; k++) {
        int ids[32];
        const int n = scan_ids(ids, 32);
        if (n <= 0) {
            break;
        }
        remove_memo(ids[0]);
    }
}

int memo_store_save(const uint8_t *wav, size_t len, const char *text)
{
    if (!s_mounted) {
        /* 마운트가 한 번 실패했어도 다음 저장 때 다시 시도한다 */
        if (!memo_store_init()) {
            set_err("메모 저장소가 열리지 않았습니다");
            return -1;
        }
    }
    if (wav == NULL || len < 44) {
        set_err("녹음 데이터가 비어 있습니다");
        return -1;
    }
    if (!ensure_dir()) { /* 마운트가 살아 있는지 확인 */
        set_err("메모 저장소가 연결되어 있지 않습니다");
        return -1;
    }

    /* v0.4.13: SPIFFS ENOSPC(errno 28) 대응.
     *  esp_spiffs_info상 남은 바이트가 있어도 SPIFFS 페이지/GC 여유가 부족하면 fwrite가
     *  `메모 파일 쓰기 실패 (0/118444바이트, errno 28)`로 실패했다.
     *  (1) 최대 보관 4 → 3건, 저장 전 여유분 8KB → 256KB
     *  (2) 실패하면 반쪽 파일을 지우고 오래된 메모를 1~2건 더 지운 뒤 최대 2회 다시 시도
     * v0.5.0: SD카드에서는 최대 20건 보관, 같은 공간 확인을 FAT 남은 용량으로 한다. */
    const int max_keep = max_files();
    const int max_attempts = 3; /* 첫 시도 + 재시도 2회 */
    for (int attempt = 0; attempt < max_attempts; attempt++) {
        int ids[32];
        int n = scan_ids(ids, 32);
        /* 오래된 것부터 지워 자리 확보 */
        while (n >= max_keep) {
            remove_memo(ids[0]);
            for (int i = 1; i < n; i++) {
                ids[i - 1] = ids[i];
            }
            n--;
        }

        /* 남은 공간이 모자라면 오래된 메모를 더 지워 확보한다 (여유분 256KB) */
        uint64_t total = 0, freeb = 0;
        if (storage_usage(&total, &freeb, true)) {
            const uint64_t need = (uint64_t)len + MEMO_SPACE_HEADROOM;
            for (int guard = 0; guard < 8 && n > 0 && freeb < need; guard++) {
                remove_memo(ids[0]);
                for (int i = 1; i < n; i++) {
                    ids[i - 1] = ids[i];
                }
                n--;
                if (!storage_usage(&total, &freeb, true)) {
                    break;
                }
            }
            if (total > 0 && freeb < need) {
                set_err("저장 공간 부족 (%uKB 필요 / %uKB 남음)", (unsigned)(need / 1024),
                        (unsigned)(freeb / 1024));
                return -1;
            }
        }

        const int next_id = (n > 0) ? ids[n - 1] + 1 : 1;

        char path[96];
        if (!memo_store_path(next_id, "wav", path, sizeof(path))) {
            set_err("메모 경로를 만들지 못했습니다");
            return -1;
        }
        errno = 0;
        FILE *fp = fopen(path, "wb");
        if (fp == NULL) {
            const int fe = errno;
            remove(path);
            if (attempt + 1 < max_attempts && n > 0) {
                ESP_LOGW(TAG, "메모 파일 열기 실패 (시도 %d/%d, errno %d) — 오래된 메모를 지우고 재시도",
                         attempt + 1, max_attempts, fe);
                drop_oldest(2);
                continue;
            }
            set_err("메모 파일 열기 실패: %s (errno %d)", path, fe);
            return -1;
        }

        errno = 0;
        const size_t w = fwrite(wav, 1, len, fp);
        int e = (w != len) ? errno : 0;
        errno = 0;
        const int cerr = fclose(fp);
        if (cerr != 0 && e == 0) {
            e = errno;
        }
        if (w != len || cerr != 0) {
            /* 실패한 반쪽 파일을 남기지 않는다 */
            remove(path);
            ESP_LOGW(TAG, "메모 쓰기 실패 (시도 %d/%d, %u/%u바이트, errno %d) — 오래된 메모를 지우고 재시도",
                     attempt + 1, max_attempts, (unsigned)w, (unsigned)len, e);
            if (attempt + 1 < max_attempts && memo_store_count() > 0) {
                drop_oldest(2); /* 오래된 메모 1~2건 정리 */
                continue;
            }
            set_err("메모 파일 쓰기 실패 (%u/%u바이트, errno %d)", (unsigned)w, (unsigned)len, e);
            return -1;
        }

        if (text != NULL && text[0] != '\0') {
            memo_store_set_text(next_id, text);
        }
        s_usage_ms = 0; /* 저장 뒤 남은 용량은 다시 잰다 */
        s_last_err[0] = '\0';
        ESP_LOGI(TAG, "음성메모 저장: id=%d, %u바이트 (%s, 남은 공간 %uKB, 시도 %d회)", next_id,
                 (unsigned)len, s_on_sd ? "SD카드" : "SPIFFS", (unsigned)(memo_store_free_bytes() / 1024),
                 attempt + 1);
        return next_id;
    }
    set_err("메모 파일 쓰기 실패");
    return -1;
}

bool memo_store_set_text(int id, const char *text)
{
    if (!s_mounted || id <= 0) {
        return false;
    }
    char path[96];
    if (!memo_store_path(id, "txt", path, sizeof(path))) {
        return false;
    }
    if (text == NULL || text[0] == '\0') {
        remove(path);
        return true;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return false;
    }
    const size_t n = strlen(text);
    const size_t w = fwrite(text, 1, n, fp);
    fclose(fp);
    return w == n;
}

bool memo_store_read(int id, uint8_t **out, size_t *len)
{
    if (!s_mounted || out == NULL || len == NULL || id <= 0) {
        return false;
    }
    *out = NULL;
    *len = 0;

    char path[96];
    if (!memo_store_path(id, "wav", path, sizeof(path))) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    const long sz = ftell(fp);
    if (sz <= 0 || sz > 1024 * 1024) {
        fclose(fp);
        return false;
    }
    rewind(fp);

    uint8_t *buf = heap_caps_malloc((size_t)sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = malloc((size_t)sz);
    }
    if (buf == NULL) {
        fclose(fp);
        return false;
    }
    const size_t r = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (r != (size_t)sz) {
        heap_caps_free(buf);
        return false;
    }
    *out = buf;
    *len = (size_t)sz;
    return true;
}
