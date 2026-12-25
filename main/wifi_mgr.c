/*
 * Wi-Fi: NVS에 최대 3개(집 / 가게 / 핫스팟)를 저장하고, 부팅 때 주변 AP를 스캔해
 * 신호가 가장 센 저장 슬롯부터 자동 연결한다.
 *
 *  - v0.1.0의 단일 키("ssid"/"pass")가 남아 있으면 슬롯 0으로 자동 이전(마이그레이션)
 *  - 모두 안 잡히면 6회 시도 후 SoftAP(GoniBot-Setup) 설정 모드로 진입
 *  - 설정 모드에서도 30초마다 저장된 슬롯을 다시 찾아 연결을 시도한다
 */
#include "wifi_mgr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "sd_store.h" /* v0.9.10: 절전 해제 결과를 SD 로그 [WIFI]에 남긴다 */

static const char *TAG = "wifi";

#define STA_MAX_RETRY    6
#define SCAN_MAX_APS     24
#define CONNECT_WAIT_MS  12000
#define SETUP_RETRY_MS   30000

typedef struct {
    char ssid[33];
    char pass[65];
} wifi_slot_t;

static wifi_mgr_state_t s_state = WIFI_MGR_CONNECTING;
static bool s_ap_started = false;
static bool s_wifi_started = false;
static esp_netif_t *s_netif_sta = NULL;
static esp_netif_t *s_netif_ap = NULL;
static char s_ip[16] = "";
static int s_rssi = 0;

static wifi_slot_t s_slots[WIFI_MAX_SLOTS];
static int s_active = -1;
static int s_forced = -1;      /* 이 슬롯으로 바로 연결해 달라 */
static int s_cand[WIFI_MAX_SLOTS];
static int s_cand_num = 0;

static TaskHandle_t s_mgr_task = NULL;
static SemaphoreHandle_t s_result_sem = NULL;
static SemaphoreHandle_t s_scan_mtx = NULL;
static bool s_mdns_started = false; /* v0.6.3: http://gonibot.local mDNS */

/* ==== WIFI_PS_PURE_BEGIN ==== */
/* v0.9.10: Wi-Fi 모뎀 절전 해제 (WIFI_PS_NONE).
 *  ESP-IDF 기본값 WIFI_PS_MIN_MODEM 은 DTIM 주기마다 모뎀을 재워 그사이 도착한 TCP 패킷과
 *  mDNS 질의를 놓친다 → gonibot.local ERR_CONNECTION_ABORTED · 안드로이드 크롬 흰 화면 멈춤 ·
 *  .bin OTA 업로드 끊김. esp_wifi_start() 직후 · APSTA 모드 전환 직후 · IP 획득 때마다 다시
 *  걸고 반환값을 ESP_LOG와 SD 로그 [WIFI]에 남긴다(실패해도 부팅을 막지 않는다).
 *
 * v2.0.2: IP_EVENT_STA_GOT_IP 도착은 event_handler = 이벤트 루프(sys_evt) 태스크 안에서 돈다.
 *  sys_evt 스택은 CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE(기본 2304B)뿐인데 sd_log() 는
 *  msg[200]+ts[32]+line[288]+path[64]+path_old[72]+struct stat(~750B) 에 fopen/fwrite/fclose →
 *  VFS·FATFS·SDMMC 까지 타므로 순식간에 스택을 넘쳐 GOT_IP 순간 PANIC(4) (v2.0.1 집 Wi-Fi
 *  연결 시 부트루프의 직접 원인). 그래서 log_sd=false 로 부름 받은 쪽은 sd_log 를 부르지 않고
 *  결과만 남깨 두고, wifi_mgr_task 가 깨어나면 wifi_ps_log_flush() 가 SD 로그를 대신 남긴다. */
static volatile bool s_ps_log_pending = false;
static volatile int s_ps_log_err = 0; /* esp_err_t */
static char s_ps_log_when[16] = "";

static esp_err_t wifi_ps_off(const char *when, bool log_sd)
{
    const esp_err_t err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi 절전 해제 WIFI_PS_NONE (%s)", when);
    } else {
        ESP_LOGW(TAG, "Wi-Fi 절전 해제 실패: %s (%s)", esp_err_to_name(err), when);
    }
    if (log_sd) {
        if (err == ESP_OK) {
            sd_log("WIFI", "절전 해제 WIFI_PS_NONE (%s)", when);
        } else {
            sd_log("WIFI", "절전 해제 실패 %s (%d) (%s)", esp_err_to_name(err), (int)err, when);
        }
    } else {
        snprintf(s_ps_log_when, sizeof(s_ps_log_when), "%s", (when != NULL) ? when : "");
        s_ps_log_err = (int)err;
        s_ps_log_pending = true;
    }
    return err;
}

/* wifi_mgr_task(6144B 스택) 컨텍스트에서만 부른다 — sys_evt 에서 미뤄 둔 SD 로그를 대신 남긴다 */
static void wifi_ps_log_flush(void)
{
    if (!s_ps_log_pending) {
        return;
    }
    s_ps_log_pending = false;
    const int err = s_ps_log_err;
    char when[16];
    snprintf(when, sizeof(when), "%s", s_ps_log_when);
    if (err == 0) {
        sd_log("WIFI", "절전 해제 WIFI_PS_NONE (%s)", when);
    } else {
        sd_log("WIFI", "절전 해제 실패 %s (%d) (%s)", esp_err_to_name((esp_err_t)err), err, when);
    }
}
/* ==== WIFI_PS_PURE_END ==== */

/* ---------- 슬롯 저장소 ---------- */

static void slot_key(int slot, const char *suffix, char *out, size_t n)
{
    snprintf(out, n, "s%d_%s", slot, suffix);
}

static void slot_read_nvs(int slot, wifi_slot_t *dst)
{
    memset(dst, 0, sizeof(*dst));
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    char key[16];
    size_t len = sizeof(dst->ssid);
    slot_key(slot, "ssid", key, sizeof(key));
    if (nvs_get_str(h, key, dst->ssid, &len) != ESP_OK) {
        dst->ssid[0] = '\0';
    }
    len = sizeof(dst->pass);
    slot_key(slot, "pass", key, sizeof(key));
    if (nvs_get_str(h, key, dst->pass, &len) != ESP_OK) {
        dst->pass[0] = '\0';
    }
    nvs_close(h);
}

static void slots_load(void)
{
    for (int i = 0; i < WIFI_MAX_SLOTS; i++) {
        slot_read_nvs(i, &s_slots[i]);
    }

    /* v0.1.0 단일 슬롯 → 슬롯 0 마이그레이션 (사용자가 다시 입력하지 않아도 됨) */
    if (s_slots[0].ssid[0] == '\0') {
        nvs_handle_t h;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
            char ssid[33] = "";
            char pass[65] = "";
            size_t len = sizeof(ssid);
            const esp_err_t e1 = nvs_get_str(h, NVS_KEY_SSID, ssid, &len);
            len = sizeof(pass);
            const esp_err_t e2 = nvs_get_str(h, NVS_KEY_PASS, pass, &len);
            nvs_close(h);
            if (e1 == ESP_OK && ssid[0] != '\0') {
                (void)e2;
                if (wifi_mgr_slot_set(0, ssid, pass) == ESP_OK) {
                    ESP_LOGW(TAG, "v0.1.0 Wi-Fi 설정을 슬롯 1(0번)으로 이전: %s", ssid);
                    /* 옛 키를 지워야 나중에 슬롯 1을 삭제해도 다시 살아나지 않는다 */
                    nvs_handle_t hw;
                    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &hw) == ESP_OK) {
                        nvs_erase_key(hw, NVS_KEY_SSID);
                        nvs_erase_key(hw, NVS_KEY_PASS);
                        nvs_commit(hw);
                        nvs_close(hw);
                    }
                }
            }
        }
    }

    for (int i = 0; i < WIFI_MAX_SLOTS; i++) {
        if (s_slots[i].ssid[0] != '\0') {
            ESP_LOGI(TAG, "저장된 Wi-Fi 슬롯 %d: %s", i + 1, s_slots[i].ssid);
        }
    }
}

esp_err_t wifi_mgr_slot_set(int slot, const char *ssid, const char *pass)
{
    if (slot < 0 || slot >= WIFI_MAX_SLOTS || ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    char key[16];
    slot_key(slot, "ssid", key, sizeof(key));
    err = nvs_set_str(h, key, ssid);
    if (err == ESP_OK) {
        slot_key(slot, "pass", key, sizeof(key));
        err = nvs_set_str(h, key, (pass == NULL) ? "" : pass);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        snprintf(s_slots[slot].ssid, sizeof(s_slots[slot].ssid), "%s", ssid);
        snprintf(s_slots[slot].pass, sizeof(s_slots[slot].pass), "%s", (pass == NULL) ? "" : pass);
        ESP_LOGI(TAG, "Wi-Fi 슬롯 %d 저장: %s", slot + 1, s_slots[slot].ssid);
    }
    return err;
}

esp_err_t wifi_mgr_slot_clear(int slot)
{
    if (slot < 0 || slot >= WIFI_MAX_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    char key[16];
    slot_key(slot, "ssid", key, sizeof(key));
    err = nvs_erase_key(h, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        slot_key(slot, "pass", key, sizeof(key));
        const esp_err_t e2 = nvs_erase_key(h, key);
        if (e2 != ESP_OK && e2 != ESP_ERR_NVS_NOT_FOUND) {
            err = e2;
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        memset(&s_slots[slot], 0, sizeof(s_slots[slot]));
        if (s_active == slot) {
            s_active = -1;
        }
        ESP_LOGI(TAG, "Wi-Fi 슬롯 %d 삭제", slot + 1);
    }
    return err;
}

int wifi_mgr_slot_count(void)
{
    return WIFI_MAX_SLOTS;
}

const char *wifi_mgr_slot_ssid(int slot)
{
    if (slot < 0 || slot >= WIFI_MAX_SLOTS) {
        return "";
    }
    return s_slots[slot].ssid;
}

bool wifi_mgr_slot_present(int slot)
{
    return slot >= 0 && slot < WIFI_MAX_SLOTS && s_slots[slot].ssid[0] != '\0';
}

int wifi_mgr_active_slot(void)
{
    return s_active;
}

/* ---------- 스캔 ---------- */

/* 주변 AP를 훑어 저장된 슬롯을 RSSI 순으로 정렬한다 (s_cand 채움) */
static void build_candidates(void)
{
    s_cand_num = 0;

    if (s_forced >= 0) {
        const int forced = s_forced;
        s_forced = -1;
        if (wifi_mgr_slot_present(forced)) {
            s_cand[0] = forced;
            s_cand_num = 1;
            return;
        }
    }

    wifi_ap_record_t *recs = calloc(SCAN_MAX_APS, sizeof(wifi_ap_record_t));
    int best_rssi[WIFI_MAX_SLOTS];
    for (int i = 0; i < WIFI_MAX_SLOTS; i++) {
        best_rssi[i] = -127;
    }

    if (recs != NULL && s_scan_mtx != NULL &&
        xSemaphoreTake(s_scan_mtx, pdMS_TO_TICKS(15000)) == pdTRUE) {
        wifi_scan_config_t sc = {.show_hidden = true};
        if (esp_wifi_scan_start(&sc, true) == ESP_OK) {
            uint16_t num = SCAN_MAX_APS;
            if (esp_wifi_scan_get_ap_records(&num, recs) == ESP_OK) {
                for (int i = 0; i < num; i++) {
                    for (int s = 0; s < WIFI_MAX_SLOTS; s++) {
                        if (s_slots[s].ssid[0] == '\0') {
                            continue;
                        }
                        if (strcmp((const char *)recs[i].ssid, s_slots[s].ssid) == 0) {
                            if (recs[i].rssi > best_rssi[s]) {
                                best_rssi[s] = recs[i].rssi;
                            }
                        }
                    }
                }
            }
        }
        xSemaphoreGive(s_scan_mtx);
    }
    free(recs);

    /* 보이는 슬롯을 센 신호 순으로 */
    bool used[WIFI_MAX_SLOTS] = {false};
    for (int n = 0; n < WIFI_MAX_SLOTS; n++) {
        int best = -1;
        for (int s = 0; s < WIFI_MAX_SLOTS; s++) {
            if (used[s] || best_rssi[s] <= -127) {
                continue;
            }
            if (best < 0 || best_rssi[s] > best_rssi[best]) {
                best = s;
            }
        }
        if (best < 0) {
            break;
        }
        used[best] = true;
        s_cand[s_cand_num++] = best;
    }

    /* 안 보이는 슬롯(숨김 SSID·약전계)도 뒤에 붙여 한 번씩은 시도한다 */
    for (int s = 0; s < WIFI_MAX_SLOTS; s++) {
        if (used[s] || s_slots[s].ssid[0] == '\0') {
            continue;
        }
        s_cand[s_cand_num++] = s;
    }

    for (int i = 0; i < s_cand_num; i++) {
        ESP_LOGI(TAG, "연결 후보 %d: 슬롯 %d (%s, %d dBm)", i + 1, s_cand[i] + 1,
                 s_slots[s_cand[i]].ssid, best_rssi[s_cand[i]]);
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

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "설정 모드 AP 시작 실패: %s", esp_err_to_name(err));
        return;
    }
    wifi_ps_off("APSTA", true); /* v0.9.10: STA→APSTA 모드 전환 뒤에도 절전 해제 유지 (wifi_mgr_task 컨텍스트라 SD 로그 가능) */
    s_ap_started = true;
    s_state = WIFI_MGR_SETUP;
    ESP_LOGW(TAG, "설정 모드: AP '%s' (비밀번호 %s) → http://%s", AP_SSID, AP_PASSWORD, AP_IP);
}

/* ---------- 이벤트 ---------- */

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_DISCONNECTED) {
            const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;
            s_ip[0] = '\0';
            if (s_state == WIFI_MGR_CONNECTED) {
                ESP_LOGW(TAG, "Wi-Fi 연결 끊김 (reason %d) → 다시 찾습니다", ev->reason);
                s_state = WIFI_MGR_CONNECTING;
            }
            if (s_result_sem != NULL) {
                xSemaphoreGive(s_result_sem);
            }
            if (s_mgr_task != NULL) {
                xTaskNotifyGive(s_mgr_task);
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_state = WIFI_MGR_CONNECTED;
        wifi_ap_record_t ap = {0};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            s_rssi = ap.rssi;
        }
        ESP_LOGI(TAG, "Wi-Fi 연결됨: %s (%s, %d dBm)", wifi_mgr_ssid(), s_ip, s_rssi);
        /* v2.0.2: 여기는 sys_evt 태스크(기본 2304B 스택)다. sd_log() 를 부르면 스택 오버플로 PANIC(4).
         *  log_sd=false 로 두면 wifi_mgr_task 가 깨워질 때 wifi_ps_log_flush() 가 SD 로그를 남긴다. */
        wifi_ps_off("GOT_IP", false); /* v0.9.10: 끊겼다 다시 붙을 때도 절전 해제 유지 (mDNS 광고는 mdns 컴포넌트가 이 이벤트로 다시 한다) */
        if (s_result_sem != NULL) {
            xSemaphoreGive(s_result_sem);
        }
        if (s_mgr_task != NULL) {
            xTaskNotifyGive(s_mgr_task);
        }
    }
}

/* v0.6.3: Wi-Fi 연결 뒤 mDNS 시작 — http://gonibot.local (instance "Gonibot", _http._tcp:80).
 *  한 번만 초기화하고, 끊겼다 다시 붙을 때는 mdns 컴포넌트가 IP 이벤트를 받아 다시 광고한다. */
static void mdns_start_once(void)
{
    if (s_mdns_started) {
        return;
    }
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS 초기화 실패: %s", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set("gonibot");
    mdns_instance_name_set("Gonibot");
    err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS 서비스 등록 실패: %s", esp_err_to_name(err));
        return;
    }
    s_mdns_started = true;
    ESP_LOGI(TAG, "mDNS 시작: http://gonibot.local (instance \"Gonibot\", _http._tcp:80)");
}

/* ---------- 연결 관리 태스크 ---------- */

static void apply_slot(int slot)
{
    wifi_config_t sta = {0};
    snprintf((char *)sta.sta.ssid, sizeof(sta.sta.ssid), "%s", s_slots[slot].ssid);
    snprintf((char *)sta.sta.password, sizeof(sta.sta.password), "%s", s_slots[slot].pass);
    sta.sta.threshold.authmode = (s_slots[slot].pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (s_state != WIFI_MGR_CONNECTED) {
        s_state = WIFI_MGR_CONNECTING;
    }
    s_active = slot;
    ESP_LOGI(TAG, "Wi-Fi 연결 시도: %s (슬롯 %d)", s_slots[slot].ssid, slot + 1);
}

static bool try_round(void)
{
    if (s_cand_num == 0) {
        return false;
    }
    for (int a = 0; a < STA_MAX_RETRY; a++) {
        const int slot = s_cand[a % s_cand_num];
        if (!wifi_mgr_slot_present(slot)) {
            continue;
        }
        apply_slot(slot);
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(80));
        /* 위 disconnect로 생긴 이벤트는 결과가 아니므로 비우고 시작한다 */
        while (xSemaphoreTake(s_result_sem, 0) == pdTRUE) {
        }
        esp_wifi_connect();

        if (xSemaphoreTake(s_result_sem, pdMS_TO_TICKS(CONNECT_WAIT_MS)) == pdTRUE) {
            if (s_state == WIFI_MGR_CONNECTED) {
                return true;
            }
        } else {
            ESP_LOGW(TAG, "응답 없음 → 다음 후보");
            esp_wifi_disconnect();
        }
    }
    return false;
}

static void wifi_mgr_task(void *arg)
{
    (void)arg;

    /* 부팅 직후 Wi-Fi 드라이버가 올라올 때까지 잠깐 */
    vTaskDelay(pdMS_TO_TICKS(300));

    while (true) {
        /* v2.0.2: sys_evt 에서 미뤄 둔 Wi-Fi 절전 해제 SD 로그를 이 태스크(6144B 스택)에서 남긴다 */
        wifi_ps_log_flush();
        if (s_state == WIFI_MGR_CONNECTED) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            wifi_ps_log_flush();
            if (s_state == WIFI_MGR_CONNECTED) {
                continue;
            }
        }

        if (!wifi_mgr_have_creds()) {
            start_setup_ap();
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SETUP_RETRY_MS));
            continue;
        }

        build_candidates();
        const bool ok = try_round();
        if (ok) {
            mdns_start_once(); /* v0.6.3: 연결되면 http://gonibot.local 광고 */
            continue;
        }
        if (s_forced >= 0) {
            continue; /* 방금 지정된 슬롯이 실패 → 다음 루프에서 다시 시도 */
        }
        ESP_LOGW(TAG, "Wi-Fi %d회 시도 실패 → 설정 모드로 전환", STA_MAX_RETRY);
        start_setup_ap();

        /* 설정 모드에서도 30초마다 저장된 슬롯을 다시 찾는다 */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SETUP_RETRY_MS));
    }
}

/* ---------- 공개 API ---------- */

void wifi_mgr_start(void)
{
    slots_load();

    s_result_sem = xSemaphoreCreateBinary();
    s_scan_mtx = xSemaphoreCreateMutex();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif_sta = esp_netif_create_default_wifi_sta();

    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    s_wifi_started = true;
    s_state = WIFI_MGR_CONNECTING;
    wifi_ps_off("start", true); /* v0.9.10: esp_wifi_start() 직후 모뎀 절전 해제 (main 태스크 컨텍스트) */

    if (xTaskCreate(wifi_mgr_task, "wifi_mgr", 6144, NULL, 4, &s_mgr_task) != pdPASS) {
        ESP_LOGE(TAG, "Wi-Fi 관리 태스크 생성 실패");
        s_mgr_task = NULL;
    }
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
        return AP_IP;
    }
    return s_ip;
}

const char *wifi_mgr_ssid(void)
{
    if (s_active >= 0 && s_active < WIFI_MAX_SLOTS) {
        return s_slots[s_active].ssid;
    }
    return "";
}

int wifi_mgr_rssi(void)
{
    return s_rssi;
}

bool wifi_mgr_have_creds(void)
{
    for (int i = 0; i < WIFI_MAX_SLOTS; i++) {
        if (s_slots[i].ssid[0] != '\0') {
            return true;
        }
    }
    return false;
}

esp_err_t wifi_mgr_connect_slot(int slot)
{
    if (!wifi_mgr_slot_present(slot)) {
        return ESP_ERR_INVALID_ARG;
    }
    s_forced = slot;
    s_state = (s_state == WIFI_MGR_CONNECTED) ? WIFI_MGR_CONNECTING : s_state;
    /* 연결 중이면 끊어서 관리 태스크가 새 슬롯을 잡게 한다 */
    esp_wifi_disconnect();
    if (s_mgr_task != NULL) {
        xTaskNotifyGive(s_mgr_task);
    }
    return ESP_OK;
}

/* ---------- 웹용 스캔 JSON ---------- */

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
    if (out == NULL || out_len < 64) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_wifi_started) {
        snprintf(out, out_len, "{\"ok\":false,\"aps\":[],\"err\":\"wifi not started\"}");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_scan_mtx == NULL || xSemaphoreTake(s_scan_mtx, pdMS_TO_TICKS(15000)) != pdTRUE) {
        snprintf(out, out_len, "{\"ok\":false,\"aps\":[],\"err\":\"busy\"}");
        return ESP_ERR_TIMEOUT;
    }

    wifi_ap_record_t *recs = calloc(SCAN_MAX_APS, sizeof(wifi_ap_record_t));
    if (recs == NULL) {
        xSemaphoreGive(s_scan_mtx);
        return ESP_ERR_NO_MEM;
    }

    wifi_scan_config_t sc = {.show_hidden = false};
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) {
        snprintf(out, out_len, "{\"ok\":false,\"aps\":[],\"err\":\"%s\"}", esp_err_to_name(err));
        free(recs);
        xSemaphoreGive(s_scan_mtx);
        return err;
    }

    uint16_t num = SCAN_MAX_APS;
    esp_wifi_scan_get_ap_records(&num, recs);

    size_t o = (size_t)snprintf(out, out_len, "{\"ok\":true,\"aps\":[");
    int written = 0;
    for (int i = 0; i < num && written < 20; i++) {
        if (recs[i].ssid[0] == '\0') {
            continue;
        }
        char ssid[100];
        json_escape((const char *)recs[i].ssid, ssid, sizeof(ssid));
        const int n = snprintf(out + o, out_len - o, "%s{\"ssid\":\"%s\",\"rssi\":%d}",
                               written ? "," : "", ssid, recs[i].rssi);
        if (n <= 0 || (size_t)n >= out_len - o) {
            break;
        }
        o += (size_t)n;
        written++;
    }
    snprintf(out + o, out_len - o, "]}");
    free(recs);
    xSemaphoreGive(s_scan_mtx);
    return ESP_OK;
}
