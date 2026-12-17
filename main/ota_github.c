/* GitHub Releases 최신 릴리스 확인 + 원클릭 OTA (HTTPS, 인증서 번들) */
#include "ota_github.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"

static const char *TAG = "ota-gh";

#define JSON_BUF_SIZE 24576

static volatile ota_gh_state_t s_state = OTA_GH_IDLE;
static volatile int s_pct = 0;
static char s_msg[112] = "";
static char s_latest[40] = "";
static TaskHandle_t s_task = NULL;

static void set_error(const char *m)
{
    s_state = OTA_GH_ERROR;
    snprintf(s_msg, sizeof(s_msg), "%s", m);
    ESP_LOGE(TAG, "오류: %s", m);
}

static void set_error_fmt(const char *fmt, ...)
{
    char buf[112];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    set_error(buf);
}

/* 최신 릴리스 확인. 실패하면 err_out에 esp_err_to_name/HTTP 코드를 남긴다. */
static esp_err_t fetch_latest_release(char *tag_out, size_t tag_len, char *url_out, size_t url_len,
                                      char *err_out, size_t err_len)
{
    if (err_out != NULL && err_len > 0) {
        err_out[0] = '\0';
    }
    /* v0.4.0: GitHub API·자산 다운로드 모두 4096바이트 버퍼로 리다이렉트(302) 긴 URL을 처리 */
    esp_http_client_config_t cfg = {
        .url = GH_LATEST_API,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .max_redirection_count = 5,
        .user_agent = "gonibot-firmware/" FW_VERSION,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "client init failed");
        }
        return ESP_FAIL;
    }
    esp_http_client_set_header(client, "Accept", "application/vnd.github+json");

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GitHub 접속 실패: %s", esp_err_to_name(err));
        if (err_out != NULL) {
            snprintf(err_out, err_len, "open: %s", esp_err_to_name(err));
        }
        esp_http_client_cleanup(client);
        return err;
    }
    if (esp_http_client_fetch_headers(client) < 0) {
        ESP_LOGE(TAG, "GitHub 헤더 실패");
        if (err_out != NULL) {
            snprintf(err_out, err_len, "headers failed");
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }
    const int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "GitHub API 응답 %d", status);
        if (err_out != NULL) {
            snprintf(err_out, err_len, "HTTP %d", status);
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    char *buf = heap_caps_malloc(JSON_BUF_SIZE, MALLOC_CAP_SPIRAM);
    if (buf == NULL) {
        buf = heap_caps_malloc(JSON_BUF_SIZE, MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_ERR_NO_MEM;
    }

    int total = 0;
    while (total < JSON_BUF_SIZE - 1) {
        const int r = esp_http_client_read(client, buf + total, JSON_BUF_SIZE - 1 - total);
        if (r <= 0) {
            break;
        }
        total += r;
    }
    buf[total] = '\0';
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    cJSON *root = cJSON_Parse(buf);
    heap_caps_free(buf);
    if (root == NULL) {
        ESP_LOGE(TAG, "릴리스 JSON 해석 실패");
        return ESP_FAIL;
    }

    err = ESP_FAIL;
    const cJSON *tag = cJSON_GetObjectItemCaseSensitive(root, "tag_name");
    if (cJSON_IsString(tag) && tag->valuestring != NULL) {
        snprintf(tag_out, tag_len, "%s", tag->valuestring);
        err = ESP_OK;
    }
    url_out[0] = '\0';
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(root, "assets");
    const cJSON *asset = NULL;
    cJSON_ArrayForEach(asset, assets)
    {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(asset, "name");
        const cJSON *dl = cJSON_GetObjectItemCaseSensitive(asset, "browser_download_url");
        if (cJSON_IsString(name) && cJSON_IsString(dl) && strcmp(name->valuestring, "gonibot-app.bin") == 0) {
            snprintf(url_out, url_len, "%s", dl->valuestring);
            break;
        }
    }
    cJSON_Delete(root);
    return err;
}

static void gh_task(void *arg)
{
    (void)arg;
    s_state = OTA_GH_CHECKING;
    s_pct = 0;
    snprintf(s_msg, sizeof(s_msg), "checking");

    char tag[40] = {0};
    char url[256] = {0};
    char ferr[48] = "";
    esp_err_t err = fetch_latest_release(tag, sizeof(tag), url, sizeof(url), ferr, sizeof(ferr));
    if (err != ESP_OK) {
        set_error_fmt("github unreachable: %s", ferr[0] ? ferr : esp_err_to_name(err));
        goto done;
    }
    snprintf(s_latest, sizeof(s_latest), "%s", tag);
    ESP_LOGI(TAG, "최신 릴리스: %s (현재 v%s)", tag, FW_VERSION);

    if (strcmp(tag, "v" FW_VERSION) == 0) {
        s_state = OTA_GH_UPTODATE;
        snprintf(s_msg, sizeof(s_msg), "already %s", tag);
        goto done;
    }

    {
        s_state = OTA_GH_DOWNLOADING;
        s_pct = 0;
        snprintf(s_msg, sizeof(s_msg), "downloading %s", tag);

        /* v0.4.0: GitHub Release 자산은 302로 objects.githubusercontent.com의 긴 서명 URL로
           리다이렉트된다. 기본 버퍼가 작으면 esp_https_ota_begin 단계에서 실패하므로
           수신/송신 버퍼를 4096으로 키우고 리다이렉트 횟수도 5로 둔다. */
        esp_http_client_config_t http = {
            .url = (url[0] != '\0') ? url : GH_OTA_URL,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms = 30000,
            .buffer_size = 4096,
            .buffer_size_tx = 4096,
            .max_redirection_count = 5,
            .keep_alive_enable = true,
            .user_agent = "gonibot-firmware/" FW_VERSION,
        };
        esp_https_ota_config_t ota_cfg = {
            .http_config = &http,
        };

        esp_https_ota_handle_t handle = NULL;
        err = esp_https_ota_begin(&ota_cfg, &handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_https_ota_begin: %s", esp_err_to_name(err));
            set_error_fmt("ota begin failed: %s", esp_err_to_name(err));
            goto done;
        }
        while (true) {
            err = esp_https_ota_perform(handle);
            if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
                break;
            }
            const int total = esp_https_ota_get_image_size(handle);
            const int read = esp_https_ota_get_image_len_read(handle);
            if (total > 0) {
                s_pct = (read * 100) / total;
                if (s_pct > 99) {
                    s_pct = 99;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(40));
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "다운로드 실패: %s", esp_err_to_name(err));
            esp_https_ota_abort(handle);
            set_error_fmt("download failed: %s", esp_err_to_name(err));
            goto done;
        }
        if (!esp_https_ota_is_complete_data_received(handle)) {
            esp_https_ota_abort(handle);
            set_error("incomplete data");
            goto done;
        }
        err = esp_https_ota_finish(handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "플래시 실패: %s", esp_err_to_name(err));
            set_error_fmt("flash failed: %s", esp_err_to_name(err));
            goto done;
        }
        s_pct = 100;
        s_state = OTA_GH_DONE;
        snprintf(s_msg, sizeof(s_msg), "updated %s", tag);
        ESP_LOGI(TAG, "OTA 완료 → 재부팅");
        vTaskDelay(pdMS_TO_TICKS(1200));
        esp_restart();
    }

done:
    s_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t ota_github_start(void)
{
    if (s_task != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_state = OTA_GH_CHECKING;
    s_pct = 0;
    snprintf(s_msg, sizeof(s_msg), "starting");
    if (xTaskCreate(gh_task, "gh_ota", 10240, NULL, 5, &s_task) != pdPASS) {
        s_task = NULL;
        set_error("no memory");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

ota_gh_state_t ota_github_state(void)
{
    return s_state;
}

int ota_github_percent(void)
{
    return s_pct;
}

const char *ota_github_message(void)
{
    return s_msg;
}

const char *ota_github_latest(void)
{
    return s_latest;
}
