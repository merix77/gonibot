/* v0.9.3 — SD 이사용 PIN 암호화 비밀 백업 (main/secrets_store.c)
 *
 *  SD카드를 PC에 꽂아도 Wi-Fi 비밀번호·OpenAI API 키가 보이지 않도록 PIN으로 암호화한다.
 *   - 키: PBKDF2-HMAC-SHA256 (salt 16B 랜덤, 20,000회) → 32B
 *   - 암호: AES-256-GCM (iv 12B 랜덤, tag 16B) — 잘못된 PIN·1비트 변조는 태그 검증에서 거부
 *   - 파일 /sdcard/gonibot_secrets.enc:
 *       "GBSEC1\0\0"(8) + iter(4 BE) + salt(16) + iv(12) + tag(16) + ciphertext
 *   - 평문 JSON은 메모리에서만 만들고 SD·로그에 남기지 않는다(사용 후 0으로 지운다).
 *   - PIN은 저장하지 않는다. 웹에서 백업/복원할 때만 받는다.
 *   - 복호화 실패 시 NVS 기존 값은 건드리지 않고 "PIN이 맞지 않아요"를 돌려준다.
 *   - 5회 연속 실패하면 30초 동안 잠근다(무차별 대입 완화).
 *
 *  위쪽 SECS_PURE 구간은 파일/문자열만 다뤄 호스트 단위 시험에서 그대로 컴파일한다.
 */
#include "secrets_store.h"

#include "app_config.h" /* v0.9.4: AI_KEY_MAX·AI_MODEL_MAX — 순수 구간에서도 쓴다 */

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ==== SECS_PURE_BEGIN ==== */

void secs_put_u32be(uint8_t *p, uint32_t v)
{
    if (p == NULL) {
        return;
    }
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

uint32_t secs_get_u32be(const uint8_t *p)
{
    if (p == NULL) {
        return 0;
    }
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

bool secs_pin_valid(const char *pin)
{
    if (pin == NULL) {
        return false;
    }
    const size_t n = strlen(pin);
    if (n < SECS_PIN_MIN || n > SECS_PIN_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)pin[i];
        if (!isalnum(c)) {
            return false; /* 공백·기호·한글 거부 */
        }
    }
    return true;
}

size_t secs_header_build(uint8_t *dst, size_t cap, uint32_t iter, const uint8_t salt[SECS_SALT_LEN],
                         const uint8_t iv[SECS_IV_LEN], const uint8_t tag[SECS_TAG_LEN])
{
    if (dst == NULL || cap < SECS_HEADER_LEN || salt == NULL || iv == NULL || tag == NULL) {
        return 0;
    }
    memcpy(dst, SECS_MAGIC, SECS_MAGIC_LEN); /* "GBSEC1" + NUL 2바이트 (8바이트 고정) */
    secs_put_u32be(dst + SECS_MAGIC_LEN, iter);
    memcpy(dst + SECS_MAGIC_LEN + 4, salt, SECS_SALT_LEN);
    memcpy(dst + SECS_MAGIC_LEN + 4 + SECS_SALT_LEN, iv, SECS_IV_LEN);
    memcpy(dst + SECS_MAGIC_LEN + 4 + SECS_SALT_LEN + SECS_IV_LEN, tag, SECS_TAG_LEN);
    return SECS_HEADER_LEN;
}

int secs_header_parse(const uint8_t *buf, size_t len, secs_header_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (buf == NULL || len < SECS_HEADER_LEN + 1 || out == NULL) {
        return -1;
    }
    if (memcmp(buf, SECS_MAGIC, SECS_MAGIC_LEN) != 0) {
        return -2;
    }
    const uint32_t iter = secs_get_u32be(buf + SECS_MAGIC_LEN);
    if (iter < SECS_ITER_MIN || iter > SECS_ITER_MAX) {
        return -3;
    }
    out->iter = (int)iter;
    memcpy(out->salt, buf + SECS_MAGIC_LEN + 4, SECS_SALT_LEN);
    memcpy(out->iv, buf + SECS_MAGIC_LEN + 4 + SECS_SALT_LEN, SECS_IV_LEN);
    memcpy(out->tag, buf + SECS_MAGIC_LEN + 4 + SECS_SALT_LEN + SECS_IV_LEN, SECS_TAG_LEN);
    out->ct_len = len - SECS_HEADER_LEN;
    if (out->ct_len == 0) {
        return -4;
    }
    return 0;
}

size_t secs_json_escape(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return 0;
    }
    size_t o = 0;
    if (src != NULL) {
        for (const unsigned char *p = (const unsigned char *)src; *p != '\0'; p++) {
            const unsigned char c = *p;
            const char *rep = NULL;
            char tmp[8];
            if (c == '"') {
                rep = "\\\"";
            } else if (c == '\\') {
                rep = "\\\\";
            } else if (c == '\n') {
                rep = "\\n";
            } else if (c == '\r') {
                rep = "\\r";
            } else if (c == '\t') {
                rep = "\\t";
            } else if (c < 0x20) {
                snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned)c);
                rep = tmp;
            }
            if (rep != NULL) {
                const size_t rl = strlen(rep);
                if (o + rl + 1 >= cap) {
                    break;
                }
                memcpy(dst + o, rep, rl);
                o += rl;
            } else {
                if (o + 2 >= cap) {
                    break;
                }
                dst[o++] = (char)c;
            }
        }
    }
    dst[o] = '\0';
    return o;
}

static const char *secs_find_key(const char *json, const char *key)
{
    if (json == NULL || key == NULL || key[0] == '\0') {
        return NULL;
    }
    char pat[48];
    const int n = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pat)) {
        return NULL;
    }
    const char *p = strstr(json, pat);
    if (p == NULL) {
        return NULL;
    }
    p += (size_t)n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    if (*p != ':') {
        return NULL;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

bool secs_json_int(const char *json, const char *key, int *out)
{
    const char *p = secs_find_key(json, key);
    if (p == NULL) {
        return false;
    }
    char *end = NULL;
    const long v = strtol(p, &end, 10);
    if (end == p) {
        return false;
    }
    if (out != NULL) {
        *out = (int)v;
    }
    return true;
}

bool secs_json_str(const char *json, const char *key, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    const char *p = secs_find_key(json, key);
    if (p == NULL || *p != '"') {
        return false;
    }
    p++;
    size_t o = 0;
    while (*p != '\0' && *p != '"') {
        if (*p == '\\' && p[1] != '\0') {
            p++;
            switch (*p) {
            case 'n':
                if (o + 2 < cap) {
                    out[o++] = '\n';
                }
                break;
            case 'r':
                if (o + 2 < cap) {
                    out[o++] = '\r';
                }
                break;
            case 't':
                if (o + 2 < cap) {
                    out[o++] = '\t';
                }
                break;
            case 'u': {
                unsigned int cp = 0;
                for (int i = 1; i <= 4 && p[i] != '\0'; i++) {
                    const char c = p[i];
                    cp <<= 4;
                    if (c >= '0' && c <= '9') {
                        cp |= (unsigned int)(c - '0');
                    } else if (c >= 'a' && c <= 'f') {
                        cp |= (unsigned int)(c - 'a' + 10);
                    } else if (c >= 'A' && c <= 'F') {
                        cp |= (unsigned int)(c - 'A' + 10);
                    }
                }
                if (cp < 0x80) {
                    if (o + 2 < cap) {
                        out[o++] = (char)cp;
                    }
                } else if (cp < 0x800) {
                    if (o + 4 < cap) {
                        out[o++] = (char)(0xC0 | (cp >> 6));
                        out[o++] = (char)(0x80 | (cp & 0x3F));
                    }
                } else {
                    if (o + 5 < cap) {
                        out[o++] = (char)(0xE0 | (cp >> 12));
                        out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        out[o++] = (char)(0x80 | (cp & 0x3F));
                    }
                }
                p += 4;
                break;
            }
            default:
                if (o + 2 < cap) {
                    out[o++] = *p;
                }
                break;
            }
            p++;
            continue;
        }
        if (o + 2 >= cap) {
            break;
        }
        out[o++] = *p++;
    }
    out[o] = '\0';
    return true;
}

/* v0.9.4: 백업 평문 JSON 구조체와 직렬화 — 호스트 단위 시험을 위해 순수 구간에 둔다. */

typedef struct {
    int slot;
    char ssid[SECS_SSID_MAX];
    char pass[SECS_PASS_MAX];
} secs_wifi_t;

typedef struct {
    secs_wifi_t wifi[SECS_MAX_WIFI];
    int wifi_n;
    char oai_key[OAI_KEY_MAX + 1];
    char st_url[SECS_URL_MAX];
    char ntfy_topic[SECS_TOPIC_MAX];
    /* v0.9.4 — AI 두뇌·듣기 키와 선택 (예전 백업 파일에는 없어도 그대로 동작한다) */
    char gem_key[AI_KEY_MAX + 1];
    char groq_key[AI_KEY_MAX + 1];
    /* v0.9.6: Tavily 검색 키 — 예전(v0.9.3/v0.9.4) 백업에는 없어도 그대로 동작한다 */
    char tavily_key[AI_KEY_MAX + 1];
    char llm_prov[16];
    char llm_model[AI_MODEL_MAX];
    /* v0.9.4: 새 필드가 백업 JSON에 있었는지 (예전 백업에는 없어 NVS를 건드리지 않는다) */
    bool has_gem;
    bool has_groq;
    bool has_tavily;
    bool has_prov;
    bool has_model;
} secs_data_t;

/* 순수 구간 전용 0 지우기 (컴파일러가 지우지 못하게 volatile) */
static void secs_wipe(void *p, size_t n)
{
    if (p == NULL) {
        return;
    }
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

/* 평문 JSON 직렬화 (메모리 전용) */
static size_t build_plain(const secs_data_t *d, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    char eo[420];
    char eu[460];
    char et[200];
    char eg[420];
    char er[420];
    char ev[420];
    char ep[24];
    char em[140];
    secs_json_escape(eo, sizeof(eo), d->oai_key);
    secs_json_escape(eu, sizeof(eu), d->st_url);
    secs_json_escape(et, sizeof(et), d->ntfy_topic);
    secs_json_escape(eg, sizeof(eg), d->gem_key);
    secs_json_escape(er, sizeof(er), d->groq_key);
    secs_json_escape(ev, sizeof(ev), d->tavily_key);
    secs_json_escape(ep, sizeof(ep), d->llm_prov);
    secs_json_escape(em, sizeof(em), d->llm_model);
    size_t o = 0;
    /* v0.9.4: ver는 1 그대로 — gem_key·groq_key·llm_prov·llm_model은 추가 필드라
     *  예전(v0.9.3) 백업 파일과 v0.9.3 펌웨어가 이 파일을 읽어도 문제가 없다.
     * v0.9.6: tavily_key 추가 — 역시 ver 1 그대로(예전 백업에는 없어 has_tavily=false). */
    int n = snprintf(out, cap,
                     "{\"ver\":1,\"oai_key\":\"%s\",\"st_url\":\"%s\",\"ntfy_topic\":\"%s\","
                     "\"gem_key\":\"%s\",\"groq_key\":\"%s\",\"tavily_key\":\"%s\","
                     "\"llm_prov\":\"%s\",\"llm_model\":\"%s\","
                     "\"wifi\":[",
                     eo, eu, et, eg, er, ev, ep, em);
    if (n <= 0 || (size_t)n >= cap) {
        return 0;
    }
    o = (size_t)n;
    for (int i = 0; i < d->wifi_n; i++) {
        char es[160];
        char epw[300];
        secs_json_escape(es, sizeof(es), d->wifi[i].ssid);
        secs_json_escape(epw, sizeof(epw), d->wifi[i].pass);
        n = snprintf(out + o, cap - o, "%s{\"slot\":%d,\"ssid\":\"%s\",\"pass\":\"%s\"}", i ? "," : "",
                     d->wifi[i].slot, es, epw);
        if (n <= 0 || (size_t)n >= cap - o) {
            secs_wipe(epw, sizeof(epw));
            return 0;
        }
        secs_wipe(epw, sizeof(epw));
        o += (size_t)n;
    }
    n = snprintf(out + o, cap - o, "]}");
    if (n <= 0 || (size_t)n >= cap - o) {
        return 0;
    }
    o += (size_t)n;
    return o;
}


/* v0.9.4: 평문 JSON → secs_data_t (파일·NVS를 건드리지 않는 순수 구간 — 호스트 시험 대상).
 *  예전(v0.9.3) 백업에는 gem_key·groq_key·llm_prov·llm_model이 없는데, 그때는 has_*가 false로 남아
 *  복원할 때 NVS를 건드리지 않는다(하위 호환). */
bool secs_parse_plain(const char *json, secs_data_t *d)
{
    if (json == NULL || d == NULL) {
        return false;
    }
    memset(d, 0, sizeof(*d));
    secs_json_str(json, "oai_key", d->oai_key, sizeof(d->oai_key));
    secs_json_str(json, "st_url", d->st_url, sizeof(d->st_url));
    secs_json_str(json, "ntfy_topic", d->ntfy_topic, sizeof(d->ntfy_topic));
    d->has_gem = secs_json_str(json, "gem_key", d->gem_key, sizeof(d->gem_key));
    d->has_groq = secs_json_str(json, "groq_key", d->groq_key, sizeof(d->groq_key));
    d->has_tavily = secs_json_str(json, "tavily_key", d->tavily_key, sizeof(d->tavily_key));
    d->has_prov = secs_json_str(json, "llm_prov", d->llm_prov, sizeof(d->llm_prov));
    d->has_model = secs_json_str(json, "llm_model", d->llm_model, sizeof(d->llm_model));

    const char *p = secs_find_key(json, "wifi");
    if (p != NULL && *p == '[') {
        p++;
        while (d->wifi_n < SECS_MAX_WIFI) {
            const char *ob = strchr(p, '{');
            if (ob == NULL) {
                break;
            }
            const char *oe = strchr(ob, '}');
            if (oe == NULL) {
                break;
            }
            char seg[480];
            size_t sl = (size_t)(oe - ob) + 1;
            if (sl >= sizeof(seg)) {
                sl = sizeof(seg) - 1;
            }
            memcpy(seg, ob, sl);
            seg[sl] = '\0';
            int slot = -1;
            char ssid[SECS_SSID_MAX] = "";
            char pass[SECS_PASS_MAX] = "";
            secs_json_int(seg, "slot", &slot);
            secs_json_str(seg, "ssid", ssid, sizeof(ssid));
            secs_json_str(seg, "pass", pass, sizeof(pass));
            if (slot >= 0 && slot < 16 && ssid[0] != '\0') {
                d->wifi[d->wifi_n].slot = slot;
                snprintf(d->wifi[d->wifi_n].ssid, sizeof(d->wifi[d->wifi_n].ssid), "%s", ssid);
                snprintf(d->wifi[d->wifi_n].pass, sizeof(d->wifi[d->wifi_n].pass), "%s", pass);
                d->wifi_n++;
            }
            secs_wipe(pass, sizeof(pass));
            p = oe + 1;
        }
    }
    return true;
}

/* ==== SECS_PURE_END ==== */

/* ==== SECS_DEVICE_BEGIN ==== */

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "mbedtls/cipher.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"

#include "ai_engine.h"
#include "memo_store.h"
#include "oai_key.h"
#include "sd_store.h"
#include "status_client.h"
#include "wifi_mgr.h"

static const char *TAG = "secrets";

/* 5회 연속 실패 → 30초 잠금 */
#define SECS_MAX_FAILS   5
#define SECS_LOCK_MS     (30 * 1000)

static char s_last_err[128] = "";
static int s_fails = 0;
static int64_t s_lock_until_ms = 0;

const char *secrets_last_error(void)
{
    return s_last_err;
}

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_err, sizeof(s_last_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_last_err);
}


static void secure_zero(void *p, size_t n)
{
    if (p == NULL) {
        return;
    }
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void secrets_status(secs_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    struct stat st;
    if (stat(SECS_FILE, &st) == 0 && st.st_size > SECS_HEADER_LEN) {
        out->exists = true;
        out->size = (uint32_t)st.st_size;
        out->mtime = (int64_t)st.st_mtime;
    }
    out->fail_count = s_fails;
    if (s_lock_until_ms > now_ms()) {
        out->lock_sec = (int)((s_lock_until_ms - now_ms()) / 1000) + 1;
    }
}

/* 현재 보드의 민감 설정을 모은다 (메모리 안에서만) */
static void gather(secs_data_t *d)
{
    memset(d, 0, sizeof(*d));
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        for (int slot = 0; slot < SECS_MAX_WIFI; slot++) {
            char key[16];
            char ssid[SECS_SSID_MAX];
            char pass[SECS_PASS_MAX];
            size_t len = sizeof(ssid);
            snprintf(key, sizeof(key), "s%d_ssid", slot);
            ssid[0] = '\0';
            if (nvs_get_str(h, key, ssid, &len) != ESP_OK) {
                ssid[0] = '\0';
            }
            len = sizeof(pass);
            snprintf(key, sizeof(key), "s%d_pass", slot);
            pass[0] = '\0';
            if (nvs_get_str(h, key, pass, &len) != ESP_OK) {
                pass[0] = '\0';
            }
            if (ssid[0] != '\0' && d->wifi_n < SECS_MAX_WIFI) {
                d->wifi[d->wifi_n].slot = slot;
                snprintf(d->wifi[d->wifi_n].ssid, sizeof(d->wifi[d->wifi_n].ssid), "%s", ssid);
                snprintf(d->wifi[d->wifi_n].pass, sizeof(d->wifi[d->wifi_n].pass), "%s", pass);
                d->wifi_n++;
            }
            secure_zero(pass, sizeof(pass));
        }
        size_t len = sizeof(d->st_url);
        if (nvs_get_str(h, NVS_KEY_STATUS_URL, d->st_url, &len) != ESP_OK) {
            d->st_url[0] = '\0';
        }
        len = sizeof(d->ntfy_topic);
        if (nvs_get_str(h, NVS_KEY_NTFY_TOPIC, d->ntfy_topic, &len) != ESP_OK) {
            d->ntfy_topic[0] = '\0';
        }
        nvs_close(h);
    }
    if (!oai_key_get(d->oai_key, sizeof(d->oai_key))) {
        d->oai_key[0] = '\0';
    }
    /* v0.9.4: Gemini·Groq 키와 두뇌 선택·모델 지정 (없으면 빈 문자열) */
    if (!ai_engine_get_gem_key(d->gem_key, sizeof(d->gem_key))) {
        d->gem_key[0] = '\0';
    }
    if (!ai_engine_get_groq_key(d->groq_key, sizeof(d->groq_key))) {
        d->groq_key[0] = '\0';
    }
    /* v0.9.6: Tavily 검색 키 (없으면 빈 문자열) */
    if (!ai_engine_get_tavily_key(d->tavily_key, sizeof(d->tavily_key))) {
        d->tavily_key[0] = '\0';
    }
    ai_engine_get_provider_raw(d->llm_prov, sizeof(d->llm_prov));
    ai_engine_get_model(d->llm_model, sizeof(d->llm_model));
}

/* 복원: 평문 JSON → NVS (wifi_mgr·oai_key·status_client) */
static bool apply_plain(const char *json)
{
    /* v0.9.4: JSON 해석은 순수 함수(secs_parse_plain)로 분리 — 호스트 시험에서 그대로 확인한다. */
    static secs_data_t d;
    if (!secs_parse_plain(json, &d)) {
        return false;
    }
    /* 슬롯 번호는 wifi_mgr 범위로 한 번 더 좁힌다(파일이 손상돼도 엉뚱한 슬롯에 쓰지 않게). */
    for (int i = 0; i < d.wifi_n; i++) {
        if (d.wifi[i].slot < 0 || d.wifi[i].slot >= WIFI_MAX_SLOTS) {
            d.wifi[i].ssid[0] = '\0';
        }
    }

    /* Wi-Fi 슬롯 복원 (wifi_mgr_slot_set 이 NVS 저장) */
    int restored_wifi = 0;
    for (int i = 0; i < d.wifi_n; i++) {
        if (d.wifi[i].ssid[0] == '\0') {
            continue;
        }
        if (wifi_mgr_slot_set(d.wifi[i].slot, d.wifi[i].ssid, d.wifi[i].pass) == ESP_OK) {
            restored_wifi++;
        }
    }
    if (d.oai_key[0] != '\0') {
        oai_key_set(d.oai_key);
    }
    if (d.st_url[0] != '\0') {
        status_client_set_url(d.st_url);
    }
    if (d.ntfy_topic[0] != '\0') {
        status_client_set_ntfy_topic(d.ntfy_topic);
    }
    /* v0.9.4: Gemini·Groq 키와 두뇌 선택 — 백업에 그 필드가 있을 때만(예전 백업은 없음) */
    if (d.has_gem) {
        ai_engine_set_gem_key(d.gem_key);
    }
    if (d.has_groq) {
        ai_engine_set_groq_key(d.groq_key);
    }
    if (d.has_tavily) {
        ai_engine_set_tavily_key(d.tavily_key);
    }
    if (d.has_prov) {
        ai_engine_set_provider(d.llm_prov);
    }
    if (d.has_model) {
        ai_engine_set_model(d.llm_model);
    }
    ESP_LOGI(TAG, "암호화 백업 복원: Wi-Fi %d개 · OpenAI 키 %s · 상태 URL %s · ntfy %s · Gemini 키 %s · Groq 키 %s · Tavily 키 %s · 두뇌 %s",
             restored_wifi, d.oai_key[0] ? "있음" : "없음", d.st_url[0] ? "있음" : "없음",
             d.ntfy_topic[0] ? "있음" : "없음", d.gem_key[0] ? "있음" : "없음",
             d.groq_key[0] ? "있음" : "없음", d.tavily_key[0] ? "있음" : "없음",
             d.llm_prov[0] ? d.llm_prov : "자동");
    sd_log("SEC", "암호화 백업 복원: Wi-Fi %d개 (API 키·URL·토픽은 값을 남기지 않음)", restored_wifi);
    secure_zero(&d, sizeof(d));
    return true;
}

/* ESP-IDF 5.5의 mbedtls 3.6은 예전 mbedtls_pkcs5_pbkdf2_hmac(md_context) 대신
 *  mbedtls_pkcs5_pbkdf2_hmac_ext(md_type, …)를 쓴다 (3.4+). */
static bool derive_key(const char *pin, const uint8_t *salt, uint32_t iter, uint8_t key[SECS_KEY_LEN])
{
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)pin, strlen(pin), salt,
                                         SECS_SALT_LEN, iter, SECS_KEY_LEN, key) == 0;
}

static void fill_random(uint8_t *dst, size_t n)
{
    for (size_t i = 0; i < n; i += 4) {
        const uint32_t r = esp_random();
        const size_t k = (n - i < 4) ? (n - i) : 4;
        for (size_t j = 0; j < k; j++) {
            dst[i + j] = (uint8_t)((r >> (8 * j)) & 0xFF);
        }
    }
}

bool secrets_backup(const char *pin, char *err, size_t errlen)
{
    if (err != NULL && errlen > 0) {
        err[0] = '\0';
    }
    if (!secs_pin_valid(pin)) {
        if (err != NULL) {
            snprintf(err, errlen, "PIN은 4~6자리 영문·숫자로 정해 주세요");
        }
        return false;
    }
    if (!sd_store_ready() || !memo_store_on_sd()) {
        if (err != NULL) {
            snprintf(err, errlen, "SD카드가 인식되지 않았습니다");
        }
        return false;
    }

    secs_data_t d;
    gather(&d);
    char *plain = (char *)heap_caps_malloc(SECS_PLAIN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (plain == NULL) {
        plain = (char *)malloc(SECS_PLAIN_MAX);
    }
    if (plain == NULL) {
        secure_zero(&d, sizeof(d));
        if (err != NULL) {
            snprintf(err, errlen, "메모리 부족");
        }
        return false;
    }
    const size_t plen = build_plain(&d, plain, SECS_PLAIN_MAX);
    secure_zero(&d, sizeof(d));
    if (plen < 2) {
        secure_zero(plain, SECS_PLAIN_MAX);
        free(plain);
        if (err != NULL) {
            snprintf(err, errlen, "백업할 내용을 만들지 못했습니다");
        }
        return false;
    }

    uint8_t salt[SECS_SALT_LEN];
    uint8_t iv[SECS_IV_LEN];
    uint8_t tag[SECS_TAG_LEN];
    uint8_t key[SECS_KEY_LEN];
    memset(tag, 0, sizeof(tag)); /* 암호화 뒤 채워 넣는다 (헤더 자리 확보) */
    fill_random(salt, sizeof(salt));
    fill_random(iv, sizeof(iv));
    if (!derive_key(pin, salt, SECS_ITER, key)) {
        secure_zero(plain, SECS_PLAIN_MAX);
        secure_zero(key, sizeof(key));
        free(plain);
        if (err != NULL) {
            snprintf(err, errlen, "암호화 키를 만들지 못했습니다");
        }
        return false;
    }

    const size_t total = SECS_HEADER_LEN + plen;
    uint8_t *file = (uint8_t *)heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (file == NULL) {
        file = (uint8_t *)malloc(total);
    }
    if (file == NULL) {
        secure_zero(plain, SECS_PLAIN_MAX);
        secure_zero(key, sizeof(key));
        free(plain);
        if (err != NULL) {
            snprintf(err, errlen, "메모리 부족");
        }
        return false;
    }
    secs_header_build(file, total, SECS_ITER, salt, iv, tag);

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = false;
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
        mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, plen, iv, SECS_IV_LEN, NULL, 0,
                                  (const unsigned char *)plain, file + SECS_HEADER_LEN, SECS_TAG_LEN, tag) == 0) {
        /* 태그는 헤더의 자리에 다시 쓴다 (encrypt 후 tag 가 채워진다) */
        memcpy(file + SECS_MAGIC_LEN + 4 + SECS_SALT_LEN + SECS_IV_LEN, tag, SECS_TAG_LEN);
        ok = true;
    }
    mbedtls_gcm_free(&gcm);
    secure_zero(plain, SECS_PLAIN_MAX);
    secure_zero(key, sizeof(key));

    if (ok) {
        FILE *fp = fopen(SECS_TMP_FILE, "wb");
        if (fp != NULL) {
            const size_t w = fwrite(file, 1, total, fp);
            const int ce = fclose(fp);
            if (w != total || ce != 0) {
                ok = false;
            }
        } else {
            ok = false;
        }
        if (ok) {
            remove(SECS_FILE);
            if (rename(SECS_TMP_FILE, SECS_FILE) != 0) {
                ok = false;
            }
        }
        if (!ok) {
            remove(SECS_TMP_FILE);
        }
    }
    secure_zero(file, total);
    free(file);
    free(plain);

    if (!ok) {
        if (err != NULL) {
            snprintf(err, errlen, "암호화 파일을 저장하지 못했습니다");
        }
        sd_log("ERR", "암호화 백업 실패");
        return false;
    }
    ESP_LOGI(TAG, "암호화 백업 저장: %s (%u바이트, PBKDF2 %u회, AES-256-GCM)", SECS_FILE, (unsigned)total,
             (unsigned)SECS_ITER);
    sd_log("SEC", "암호화 백업 저장 (%u바이트)", (unsigned)total);
    return true;
}

bool secrets_restore(const char *pin, char *err, size_t errlen)
{
    if (err != NULL && errlen > 0) {
        err[0] = '\0';
    }
    if (s_lock_until_ms > now_ms()) {
        if (err != NULL) {
            snprintf(err, errlen, "PIN을 여러 번 틀렸습니다. %d초 뒤에 다시 시도하세요",
                     (int)((s_lock_until_ms - now_ms()) / 1000) + 1);
        }
        return false;
    }
    if (!secs_pin_valid(pin)) {
        if (err != NULL) {
            snprintf(err, errlen, "PIN은 4~6자리 영문·숫자입니다");
        }
        return false;
    }
    struct stat st;
    if (stat(SECS_FILE, &st) != 0 || st.st_size <= (long)SECS_HEADER_LEN) {
        if (err != NULL) {
            snprintf(err, errlen, "SD카드에 암호화 백업이 없습니다");
        }
        return false;
    }
    if (st.st_size > 64 * 1024) {
        if (err != NULL) {
            snprintf(err, errlen, "암호화 파일이 너무 큽니다");
        }
        return false;
    }
    const size_t total = (size_t)st.st_size;
    uint8_t *file = (uint8_t *)heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (file == NULL) {
        file = (uint8_t *)malloc(total);
    }
    if (file == NULL) {
        if (err != NULL) {
            snprintf(err, errlen, "메모리 부족");
        }
        return false;
    }
    FILE *fp = fopen(SECS_FILE, "rb");
    if (fp == NULL) {
        free(file);
        if (err != NULL) {
            snprintf(err, errlen, "암호화 파일을 열지 못했습니다");
        }
        return false;
    }
    const size_t r = fread(file, 1, total, fp);
    fclose(fp);
    if (r != total) {
        free(file);
        if (err != NULL) {
            snprintf(err, errlen, "암호화 파일을 읽지 못했습니다");
        }
        return false;
    }

    secs_header_t hdr;
    const int pr = secs_header_parse(file, total, &hdr);
    if (pr != 0) {
        secure_zero(file, total);
        free(file);
        if (err != NULL) {
            snprintf(err, errlen, "암호화 파일 형식이 아닙니다 (%d)", pr);
        }
        return false;
    }
    char *plain = (char *)heap_caps_malloc(SECS_PLAIN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (plain == NULL) {
        plain = (char *)malloc(SECS_PLAIN_MAX);
    }
    if (plain == NULL) {
        secure_zero(file, total);
        free(file);
        if (err != NULL) {
            snprintf(err, errlen, "메모리 부족");
        }
        return false;
    }
    if (hdr.ct_len >= SECS_PLAIN_MAX) {
        secure_zero(file, total);
        secure_zero(plain, SECS_PLAIN_MAX);
        free(file);
        free(plain);
        if (err != NULL) {
            snprintf(err, errlen, "복호화할 내용이 너무 큽니다");
        }
        return false;
    }

    uint8_t key[SECS_KEY_LEN];
    bool ok = false;
    if (derive_key(pin, hdr.salt, (uint32_t)hdr.iter, key)) {
        mbedtls_gcm_context gcm;
        mbedtls_gcm_init(&gcm);
        if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) == 0) {
            const int rc = mbedtls_gcm_auth_decrypt(&gcm, hdr.ct_len, hdr.iv, SECS_IV_LEN, NULL, 0, hdr.tag,
                                                    SECS_TAG_LEN, file + SECS_HEADER_LEN,
                                                    (unsigned char *)plain);
            ok = (rc == 0);
            if (!ok) {
                ESP_LOGW(TAG, "GCM 복호화 실패 (%d) — PIN 불일치 또는 변조", rc);
            }
        }
        mbedtls_gcm_free(&gcm);
    }
    secure_zero(key, sizeof(key));
    secure_zero(file, total);
    free(file);

    if (!ok) {
        secure_zero(plain, SECS_PLAIN_MAX);
        free(plain);
        s_fails++;
        if (s_fails >= SECS_MAX_FAILS) {
            s_lock_until_ms = now_ms() + SECS_LOCK_MS;
            s_fails = 0;
            ESP_LOGW(TAG, "PIN %d회 연속 실패 → %d초 잠금", SECS_MAX_FAILS, SECS_LOCK_MS / 1000);
            sd_log("SEC", "PIN %d회 연속 실패 → %d초 잠금", SECS_MAX_FAILS, SECS_LOCK_MS / 1000);
        }
        set_err("PIN 불일치 또는 파일 손상 — NVS 는 그대로 둡니다");
        if (err != NULL) {
            snprintf(err, errlen, "PIN이 맞지 않아요 (또는 파일이 손상됐어요)");
        }
        return false;
    }
    plain[SECS_PLAIN_MAX - 1] = '\0';
    const bool applied = apply_plain(plain);
    secure_zero(plain, SECS_PLAIN_MAX);
    free(plain);
    if (applied) {
        s_fails = 0;
        s_lock_until_ms = 0;
    }
    if (!applied && err != NULL) {
        snprintf(err, errlen, "복원한 설정을 적용하지 못했습니다");
    }
    return applied;
}
