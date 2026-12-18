/* 음성메모 SPIFFS 저장소 (v0.4.0, v0.4.8 저장 실패 수정) */
#include "memo_store.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_spiffs.h"

#include "app_config.h"

static const char *TAG = "memo";

static bool s_mounted = false;
static char s_last_err[96] = "";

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

/* SPIFFS 전체/사용 바이트. 실패하면 false */
static bool spiffs_usage(size_t *total, size_t *used)
{
    if (esp_spiffs_info(MEMO_PARTITION, total, used) != ESP_OK) {
        return false;
    }
    return true;
}

size_t memo_store_free_bytes(void)
{
    size_t total = 0, used = 0;
    if (!spiffs_usage(&total, &used) || used > total) {
        return 0;
    }
    return total - used;
}

size_t memo_store_total_bytes(void)
{
    size_t total = 0, used = 0;
    if (!spiffs_usage(&total, &used)) {
        return 0;
    }
    return total;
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

    esp_vfs_spiffs_conf_t conf = {
        .base_path = MEMO_MOUNT_POINT,
        .partition_label = MEMO_PARTITION,
        .max_files = 6,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        set_err("SPIFFS 마운트 실패 (%s)", esp_err_to_name(err));
        return false;
    }

    size_t total = 0, used = 0;
    if (spiffs_usage(&total, &used)) {
        ESP_LOGI(TAG, "SPIFFS 마운트 완료: 전체 %u / 사용 %u 바이트", (unsigned)total, (unsigned)used);
    }

    s_mounted = true;
    if (!ensure_dir()) {
        ESP_LOGW(TAG, "메모 저장소 마운트 상태를 확인하지 못했습니다");
    }
    s_last_err[0] = '\0';
    return true;
}

bool memo_store_mounted(void)
{
    return s_mounted;
}

bool memo_store_path(int id, const char *ext, char *out, size_t out_len)
{
    if (out == NULL || out_len == 0 || id <= 0) {
        return false;
    }
    snprintf(out, out_len, MEMO_DIR "/memo_%04d.%s", id, ext);
    return true;
}

/* 디렉터리에서 메모 id를 오름차순으로 모은다. 반환값 = 개수 */
static int scan_ids(int *ids, int cap)
{
    int n = 0;
    if (!s_mounted) {
        return 0;
    }
    DIR *d = opendir(MEMO_DIR);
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

static void remove_memo(int id)
{
    char path[64];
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

    char path[64];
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
     *  (2) 실패하면 반쪽 파일을 지우고 오래된 메모를 1~2건 더 지운 뒤 최대 2회 다시 시도 */
    const int max_attempts = 3; /* 첫 시도 + 재시도 2회 */
    for (int attempt = 0; attempt < max_attempts; attempt++) {
        int ids[32];
        int n = scan_ids(ids, 32);
        /* 오래된 것부터 지워 자리 확보 */
        while (n >= MEMO_MAX_FILES) {
            remove_memo(ids[0]);
            for (int i = 1; i < n; i++) {
                ids[i - 1] = ids[i];
            }
            n--;
        }

        /* SPIFFS 남은 공간이 모자라면 오래된 메모를 더 지워 확보한다 (여유분 256KB) */
        size_t total = 0, used = 0;
        if (spiffs_usage(&total, &used)) {
            const size_t need = len + MEMO_SPACE_HEADROOM;
            for (int guard = 0; guard < 8 && n > 0 && used + need > total; guard++) {
                remove_memo(ids[0]);
                for (int i = 1; i < n; i++) {
                    ids[i - 1] = ids[i];
                }
                n--;
                if (!spiffs_usage(&total, &used)) {
                    break;
                }
            }
            if (total > 0 && used + need > total) {
                set_err("저장 공간 부족 (%uKB 필요 / %uKB 남음)", (unsigned)(need / 1024),
                        (unsigned)((used < total) ? (total - used) / 1024 : 0));
                return -1;
            }
        }

        const int next_id = (n > 0) ? ids[n - 1] + 1 : 1;

        char path[64];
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
        s_last_err[0] = '\0';
        ESP_LOGI(TAG, "음성메모 저장: id=%d, %u바이트 (남은 공간 %uKB, 시도 %d회)", next_id, (unsigned)len,
                 (unsigned)(memo_store_free_bytes() / 1024), attempt + 1);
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
    char path[64];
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

    char path[64];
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
