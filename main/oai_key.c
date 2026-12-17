/* OpenAI API 키 — NVS에만 저장 (코드·저장소에 절대 하드코딩하지 않는다) */
#include "oai_key.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"

#include "app_config.h"

static const char *TAG = "oai-key";

static void trim_copy(char *dst, size_t dst_len, const char *src)
{
    if (dst_len == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') {
        src++;
    }
    size_t n = strlen(src);
    while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == '\t' || src[n - 1] == '\r' || src[n - 1] == '\n')) {
        n--;
    }
    if (n >= dst_len) {
        n = dst_len - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

bool oai_key_get(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return false;
    }
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t need = len;
    esp_err_t err = nvs_get_str(h, NVS_KEY_OAI_KEY, out, &need);
    nvs_close(h);
    if (err != ESP_OK || out[0] == '\0') {
        out[0] = '\0';
        return false;
    }
    return true;
}

bool oai_key_set(const char *key)
{
    char buf[OAI_KEY_MAX + 1];
    trim_copy(buf, sizeof(buf), (key == NULL) ? "" : key);

    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }

    esp_err_t err;
    if (buf[0] == '\0') {
        err = nvs_erase_key(h, NVS_KEY_OAI_KEY);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
        if (err == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
        ESP_LOGI(TAG, "OpenAI 키 삭제");
        return err == ESP_OK;
    }

    /* 형식 검사: 너무 짧거나 제어문자가 섞인 값은 거부 (실제 유효성은 호출 때 API가 판단) */
    const size_t n = strlen(buf);
    bool printable = true;
    for (size_t i = 0; i < n; i++) {
        if (!isprint((unsigned char)buf[i])) {
            printable = false;
            break;
        }
    }
    if (n < 20 || n > OAI_KEY_MAX || !printable) {
        nvs_close(h);
        ESP_LOGW(TAG, "OpenAI 키 형식이 올바르지 않습니다 (길이 %u)", (unsigned)n);
        return false;
    }

    err = nvs_set_str(h, NVS_KEY_OAI_KEY, buf);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_LOGI(TAG, "OpenAI 키 저장 %s", (err == ESP_OK) ? "완료" : "실패");
    return err == ESP_OK;
}

bool oai_key_is_set(void)
{
    /* 키가 8바이트 버퍼보다 길면 ESP_ERR_NVS_INVALID_LENGTH가 오는데, 그것도 "저장됨"이다 */
    char tmp[8];
    size_t need = sizeof(tmp);
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_get_str(h, NVS_KEY_OAI_KEY, tmp, &need);
    nvs_close(h);
    return (err == ESP_OK && tmp[0] != '\0') || err == ESP_ERR_NVS_INVALID_LENGTH;
}
