/* 음성메모 SPIFFS 저장소 (v0.4.0) */
#include "memo_store.h"

#include <dirent.h>
#include <errno.h>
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

static bool ensure_dir(void)
{
    struct stat st;
    if (stat(MEMO_DIR, &st) == 0) {
        return true;
    }
    if (mkdir(MEMO_DIR, 0777) == 0 || errno == EEXIST) {
        return true;
    }
    ESP_LOGW(TAG, "메모 폴더를 만들지 못했습니다 (%s, errno %d)", MEMO_DIR, errno);
    return false;
}

bool memo_store_init(void)
{
    if (s_mounted) {
        return true;
    }

    esp_vfs_spiffs_conf_t conf = {
        .base_path = MEMO_MOUNT_POINT,
        .partition_label = "storage",
        .max_files = 5,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SPIFFS 마운트 실패 (%s): %s", MEMO_MOUNT_POINT, esp_err_to_name(err));
        return false;
    }

    size_t total = 0, used = 0;
    if (esp_spiffs_info(conf.partition_label, &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "SPIFFS 마운트 완료: 전체 %u / 사용 %u 바이트", (unsigned)total, (unsigned)used);
    }

    s_mounted = true;
    if (!ensure_dir()) {
        s_mounted = false;
        esp_vfs_spiffs_unregister(conf.partition_label);
        return false;
    }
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

int memo_store_save(const uint8_t *wav, size_t len, const char *text)
{
    if (!s_mounted || wav == NULL || len < 44) {
        return -1;
    }
    if (!ensure_dir()) {
        return -1;
    }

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
    const int next_id = (n > 0) ? ids[n - 1] + 1 : 1;

    char path[64];
    if (!memo_store_path(next_id, "wav", path, sizeof(path))) {
        return -1;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        ESP_LOGW(TAG, "메모 파일 쓰기 열기 실패: %s", path);
        return -1;
    }
    const size_t w = fwrite(wav, 1, len, fp);
    const int cerr = fclose(fp);
    if (w != len || cerr != 0) {
        ESP_LOGW(TAG, "메모 파일 쓰기 실패 (%u/%u)", (unsigned)w, (unsigned)len);
        remove(path);
        return -1;
    }

    if (text != NULL && text[0] != '\0') {
        memo_store_set_text(next_id, text);
    }
    ESP_LOGI(TAG, "음성메모 저장: id=%d, %u바이트", next_id, (unsigned)len);
    return next_id;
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
