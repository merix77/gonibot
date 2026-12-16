/* Wi-Fi: NVS에 저장된 집 공유기 접속, 실패하면 SoftAP(GoniBot-Setup) 설정 모드 */
#include "wifi_mgr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "app_config.h"

static const char *TAG = "wifi";

#define STA_MAX_RETRY 6

static wifi_mgr_state_t s_state = WIFI_MGR_CONNECTING;
static bool s_ap_started = false;
static esp_netif_t *s_netif_sta = NULL;
static esp_netif_t *s_netif_ap = NULL;
static char s_ip[16] = "";
static char s_ssid[33] = "";
static char s_pass[65] = "";
static int s_rssi = 0;
static int s_retry = 0;
static bool s_retry_task_started = false;

static void load_creds(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t len = sizeof(s_ssid);
    if (nvs_get_str(h, NVS_KEY_SSID, s_ssid, &len) != ESP_OK) {
        s_ssid[0] = '\0';
    }
    len = sizeof(s_pass);
    if (nvs_get_str(h, NVS_KEY_PASS, s_pass, &len) != ESP_OK) {
        s_pass[0] = '\0';
    }
    nvs_close(h);
}

esp_err_t wifi_mgr_save_creds(const char *ssid, const char *pass)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, NVS_KEY_SSID, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(h, NVS_KEY_PASS, (pass == NULL) ? "" : pass);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
        snprintf(s_pass, sizeof(s_pass), "%s", (pass == NULL) ? "" : pass);
        ESP_LOGI(TAG, "Wi-Fi 정보 저장: %s", s_ssid);
    }
    return err;
}

static void wifi_retry_task(void *arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(30000));
        if (s_state == WIFI_MGR_SETUP && wifi_mgr_have_creds()) {
            ESP_LOGI(TAG, "설정 모드에서 집 Wi-Fi 재연결 시도");
            esp_wifi_connect();
        }
    }
}

static void start_setup_ap(void)
{
    if (s_ap_started) {
        s_state = WIFI_MGR_SETUP;
        return;
    }

    s_netif_ap = esp_netif_create_default_wifi_ap();

    wifi_config_t ap = {0};
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "%s", AP_SSID);
    ap.ap.ssid_len = (uint8_t)strlen(AP_SSID);
    snprintf((char *)ap.ap.password, sizeof(ap.ap.password), "%s", AP_PASSWORD);
    ap.ap.channel = 1;
    ap.ap.max_connection = 2;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());

    s_ap_started = true;
    s_state = WIFI_MGR_SETUP;
    ESP_LOGW(TAG, "설정 모드: AP '%s' (비밀번호 %s) → http://192.168.4.1", AP_SSID, AP_PASSWORD);

    if (!s_retry_task_started) {
        s_retry_task_started = true;
        xTaskCreate(wifi_retry_task, "wifi_retry", 3072, NULL, 3, NULL);
    }
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            if (wifi_mgr_have_creds()) {
                esp_wifi_connect();
            }
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;
            s_ip[0] = '\0';
            if (s_state == WIFI_MGR_CONNECTED) {
                s_state = WIFI_MGR_CONNECTING;
                s_retry = 0;
            }
            if (s_retry < STA_MAX_RETRY) {
                s_retry++;
                ESP_LOGW(TAG, "연결 끊김(reason %d) → 재시도 %d/%d", ev->reason, s_retry, STA_MAX_RETRY);
                esp_wifi_connect();
            } else {
                ESP_LOGW(TAG, "Wi-Fi 연결 실패 → 설정 모드로 전환");
                start_setup_ap();
                s_retry = 0;
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_retry = 0;
        s_state = WIFI_MGR_CONNECTED;
        wifi_ap_record_t ap = {0};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            s_rssi = ap.rssi;
        }
        ESP_LOGI(TAG, "Wi-Fi 연결됨: %s (%s)", s_ssid, s_ip);
    }
}

void wifi_mgr_start(void)
{
    load_creds();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif_sta = esp_netif_create_default_wifi_sta();

    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, NULL));

    s_state = WIFI_MGR_CONNECTING;

    if (s_ssid[0] == '\0') {
        ESP_LOGW(TAG, "저장된 Wi-Fi 없음 → 설정 모드");
        start_setup_ap();
        return;
    }

    wifi_config_t sta = {0};
    snprintf((char *)sta.sta.ssid, sizeof(sta.sta.ssid), "%s", s_ssid);
    snprintf((char *)sta.sta.password, sizeof(sta.sta.password), "%s", s_pass);
    sta.sta.threshold.authmode = (s_pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Wi-Fi 연결 시도: %s", s_ssid);
}

wifi_mgr_state_t wifi_mgr_state(void)
{
    return s_state;
}

bool wifi_mgr_ap_active(void)
{
    return s_ap_started;
}

const char *wifi_mgr_ip(void)
{
    if (s_state == WIFI_MGR_CONNECTED) {
        return s_ip;
    }
    if (s_ap_started && s_netif_ap != NULL) {
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(s_netif_ap, &info) == ESP_OK && info.ip.addr != 0) {
            static char ap_ip[16];
            snprintf(ap_ip, sizeof(ap_ip), IPSTR, IP2STR(&info.ip));
            return ap_ip;
        }
        return "192.168.4.1";
    }
    return s_ip;
}

const char *wifi_mgr_ssid(void)
{
    return s_ssid;
}

int wifi_mgr_rssi(void)
{
    return s_rssi;
}

bool wifi_mgr_have_creds(void)
{
    return s_ssid[0] != '\0';
}

static void json_escape(const char *in, char *out, size_t out_len)
{
    size_t o = 0;
    for (size_t i = 0; in[i] != '\0' && o + 7 < out_len; i++) {
        const unsigned char c = (unsigned char)in[i];
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c < 0x20) {
            o += (size_t)snprintf(out + o, out_len - o, "\\u%04x", c);
        } else {
            out[o++] = (char)c;
        }
    }
    out[o] = '\0';
}

esp_err_t wifi_mgr_scan_json(char *out, size_t out_len)
{
    if (out == NULL || out_len < 32) {
        return ESP_ERR_INVALID_ARG;
    }
    wifi_scan_config_t sc = {.show_hidden = false};
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) {
        snprintf(out, out_len, "{\"ok\":false,\"aps\":[],\"err\":\"%s\"}", esp_err_to_name(err));
        return err;
    }

    uint16_t num = 24;
    wifi_ap_record_t *recs = calloc(num, sizeof(wifi_ap_record_t));
    if (recs == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_wifi_scan_get_ap_records(&num, recs);

    size_t o = (size_t)snprintf(out, out_len, "{\"ok\":true,\"aps\":[");
    int written = 0;
    for (int i = 0; i < num && written < 12; i++) {
        if (recs[i].ssid[0] == '\0') {
            continue;
        }
        char ssid[100];
        json_escape((const char *)recs[i].ssid, ssid, sizeof(ssid));
        o += (size_t)snprintf(out + o, out_len - o, "%s{\"ssid\":\"%s\",\"rssi\":%d}",
                              written ? "," : "", ssid, recs[i].rssi);
        written++;
    }
    snprintf(out + o, out_len - o, "]}");
    free(recs);
    return ESP_OK;
}
