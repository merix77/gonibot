/* v0.9.4 — AI 두뇌(LLM)·듣기(STT) 엔진 선택 (main/ai_engine.c)
 *
 *  · 두뇌: OpenAI `gpt-5.4-mini`(기본) 또는 Gemini 무료 `gemini-helium`
 *    — Gemini는 Google AI Studio의 OpenAI 호환 엔드포인트(/v1beta/openai/chat/completions)를 쓰므로
 *      응답 모양(choices[0].message.content)이 같아 기존 태그([PICKLE]/[MEM_SAVE]/[ALARM_...]) 처리가 그대로 돈다.
 *  · 듣기: OpenAI `gpt-transcribe`(기본) 또는 Groq `whisper-large-v3-turbo`(무료·초고속)
 *  · 말하기(TTS): OpenAI `tts-1` 그대로 — v0.9.3 SD TTS 캐시를 그대로 활용한다.
 *  · Gemini 실패(429 한도·네트워크·키 오류) + OpenAI 키가 있으면 1회 조용히 폴백한다.
 *
 *  위쪽 AI_PURE 구간은 NVS·HTTP·ESP-IDF를 쓰지 않아 호스트 단위 시험에서 그대로 컴파일한다.
 */
#include "ai_engine.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* ==== AI_PURE_BEGIN ==== */

const char *ai_prov_name(ai_prov_t prov)
{
    return (prov == AI_PROV_GEMINI) ? "gemini" : "openai";
}

ai_prov_t ai_prov_parse(const char *s, ai_prov_t dflt)
{
    if (s == NULL || s[0] == '\0') {
        return dflt;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    char buf[16];
    size_t n = 0;
    while (s[n] != '\0' && s[n] != ' ' && s[n] != '\t' && s[n] != '\r' && s[n] != '\n' &&
           n + 1 < sizeof(buf)) {
        buf[n] = (char)tolower((unsigned char)s[n]);
        n++;
    }
    buf[n] = '\0';
    if (strcmp(buf, "gemini") == 0 || strcmp(buf, "gem") == 0) {
        return AI_PROV_GEMINI;
    }
    if (strcmp(buf, "openai") == 0 || strcmp(buf, "oai") == 0) {
        return AI_PROV_OPENAI;
    }
    return dflt;
}

ai_prov_t ai_prov_effective(const char *prov_nvs, bool gem_set, bool oai_set)
{
    /* 기본값만 "자동" — Gemini 키만 넣어 둔 사용자는 자동으로 무료 Gemini를 쓴다(요구 사항). */
    const ai_prov_t auto_prov = gem_set ? AI_PROV_GEMINI : AI_PROV_OPENAI;
    (void)oai_set;
    return ai_prov_parse(prov_nvs, auto_prov);
}

bool ai_model_id_valid(const char *s)
{
    if (s == NULL) {
        return false;
    }
    const size_t n = strlen(s);
    if (n < 1 || n > (AI_MODEL_MAX - 1)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '.' && c != '-' && c != '_' && c != ':') {
            return false;
        }
    }
    return true;
}

int ai_chat_conf_fill(ai_chat_conf_t *out, ai_prov_t prov, const char *model_override, bool no_reasoning)
{
    if (out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->prov = prov;
    const char *ov = (model_override != NULL && model_override[0] != '\0' && ai_model_id_valid(model_override))
                         ? model_override
                         : NULL;
    if (prov == AI_PROV_GEMINI) {
        snprintf(out->model, sizeof(out->model), "%s", ov != NULL ? ov : GEM_CHAT_MODEL);
        out->url = GEM_CHAT_URL;
        out->max_tokens = AI_CHAT_TOKENS_GEM;
        out->use_max_completion_tokens = false;
        out->send_temperature = true;
        out->temperature = 0.3f;
        /* Gemini 3·4는 thinking을 끌 수 없다. helium은 "minimal"(거의 끄기)을 받는다.
         *  다른 모델이 이 값을 거부하면(400) 호출 쪽이 no_reasoning=true로 한 번 더 시도한다. */
        out->reasoning_effort = no_reasoning ? NULL : "minimal";
    } else {
        snprintf(out->model, sizeof(out->model), "%s", ov != NULL ? ov : OAI_CHAT_MODEL);
        out->url = OAI_CHAT_URL;
        out->max_tokens = AI_CHAT_TOKENS_OAI;
        out->use_max_completion_tokens = true;
        /* gpt-5.x는 추론 모델이라 temperature를 받지 않는 경우가 있어 보내지 않는다. */
        out->send_temperature = false;
        out->temperature = 0.0f;
        out->reasoning_effort = no_reasoning ? NULL : "none";
    }
    return 0;
}

size_t ai_json_escape(char *dst, size_t cap, const char *src)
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
                if (o + rl + 1 > cap) {
                    break;
                }
                memcpy(dst + o, rep, rl);
                o += rl;
            } else {
                if (o + 2 > cap) {
                    break;
                }
                dst[o++] = (char)c;
            }
        }
    }
    dst[o] = '\0';
    return o;
}

/* dst 뒤에 이어 쓰는 헬퍼 — 공간이 모자라면 -1 (본문 전체가 잘못된 JSON이 되므로 호출 쪽이 포기한다) */
static int ai_append(char *dst, size_t cap, int *pos, const char *fmt, ...)
{
    if (dst == NULL || pos == NULL || *pos < 0 || (size_t)*pos >= cap) {
        if (pos != NULL) {
            *pos = -1;
        }
        return -1;
    }
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(dst + *pos, cap - (size_t)*pos, fmt, ap);
    va_end(ap);
    if (r <= 0 || (size_t)(*pos + r) >= cap) {
        *pos = -1;
        return -1;
    }
    *pos += r;
    return 0;
}

static int ai_append_escaped(char *dst, size_t cap, int *pos, const char *src)
{
    if (dst == NULL || pos == NULL || *pos < 0 || (size_t)*pos >= cap) {
        if (pos != NULL) {
            *pos = -1;
        }
        return -1;
    }
    const size_t rem = cap - (size_t)*pos;
    const size_t wrote = ai_json_escape(dst + *pos, rem, src);
    if (wrote + 2 >= rem) {
        *pos = -1; /* 이스케이프가 끝까지 차면 뒤의 닫는 따옴표 자리가 없다 → 실패로 본다 */
        return -1;
    }
    *pos += (int)wrote;
    return 0;
}

int ai_chat_body_build(char *dst, size_t cap, const ai_chat_conf_t *conf, const char *system,
                       const char *const *hist_roles, const char *const *hist_texts, int hist_n,
                       const char *question)
{
    if (dst == NULL || cap < 256 || conf == NULL || conf->model[0] == '\0' || question == NULL) {
        return -1;
    }
    dst[0] = '\0';
    int n = 0;
    if (ai_append(dst, cap, &n, "{\"model\":\"%s\"", conf->model) != 0) {
        return -1;
    }
    if (conf->use_max_completion_tokens) {
        if (ai_append(dst, cap, &n, ",\"max_completion_tokens\":%d", conf->max_tokens) != 0) {
            return -1;
        }
    } else if (ai_append(dst, cap, &n, ",\"max_tokens\":%d", conf->max_tokens) != 0) {
        return -1;
    }
    if (conf->send_temperature &&
        ai_append(dst, cap, &n, ",\"temperature\":%.2f", (double)conf->temperature) != 0) {
        return -1;
    }
    if (conf->reasoning_effort != NULL &&
        ai_append(dst, cap, &n, ",\"reasoning_effort\":\"%s\"", conf->reasoning_effort) != 0) {
        return -1;
    }
    if (ai_append(dst, cap, &n, ",\"messages\":[{\"role\":\"system\",\"content\":\"") != 0 ||
        ai_append_escaped(dst, cap, &n, system != NULL ? system : "") != 0 ||
        ai_append(dst, cap, &n, "\"}") != 0) {
        return -1;
    }
    for (int i = 0; i < hist_n; i++) {
        const char *role = (hist_roles != NULL && hist_roles[i] != NULL) ? hist_roles[i] : "user";
        if (strcmp(role, "assistant") != 0) {
            role = "user";
        }
        const char *text = (hist_texts != NULL && hist_texts[i] != NULL) ? hist_texts[i] : "";
        if (ai_append(dst, cap, &n, ",{\"role\":\"%s\",\"content\":\"", role) != 0 ||
            ai_append_escaped(dst, cap, &n, text) != 0 || ai_append(dst, cap, &n, "\"}") != 0) {
            /* 남는 공간이 없으면 히스토리는 거기서 끊고 질문은 반드시 넣는다 */
            break;
        }
    }
    if (ai_append(dst, cap, &n, ",{\"role\":\"user\",\"content\":\"") != 0 ||
        ai_append_escaped(dst, cap, &n, question) != 0 || ai_append(dst, cap, &n, "\"}]}") != 0) {
        dst[0] = '\0';
        return -1;
    }
    return n;
}

int ai_stt_conf_fill(ai_stt_conf_t *out, bool groq)
{
    if (out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->groq = groq;
    if (groq) {
        snprintf(out->model, sizeof(out->model), "%s", GROQ_STT_MODEL);
        out->url = GROQ_STT_URL;
        out->send_language = true;
    } else {
        snprintf(out->model, sizeof(out->model), "%s", OAI_STT_MODEL);
        out->url = OAI_STT_URL;
        out->send_language = false; /* gpt-transcribe는 languages만 받는다 — prompt(한국어 힌트)로 언어를 잡는다 */
    }
    return 0;
}

size_t ai_stt_prefix_build(char *dst, size_t cap, const ai_stt_conf_t *conf, const char *prompt)
{
    if (dst == NULL || cap < 256 || conf == NULL || conf->model[0] == '\0') {
        return 0;
    }
    /* v0.9.5: lang[96]·prompt_part[420] 임시 배열을 없애고 dst에 바로 이어 쓴다(voice 태스크 스택 절약).
     *  출력 바이트는 v0.9.4와 동일하다. */
    size_t o = 0;
    int n = snprintf(dst, cap,
                     "--%s\r\n"
                     "Content-Disposition: form-data; name=\"model\"\r\n\r\n%s\r\n"
                     "--%s\r\n"
                     "Content-Disposition: form-data; name=\"response_format\"\r\n\r\njson\r\n",
                     AI_STT_BOUNDARY, conf->model, AI_STT_BOUNDARY);
    if (n <= 0 || (size_t)n >= cap) {
        return 0;
    }
    o = (size_t)n;
    if (conf->send_language) {
        n = snprintf(dst + o, cap - o,
                     "--%s\r\nContent-Disposition: form-data; name=\"language\"\r\n\r\nko\r\n", AI_STT_BOUNDARY);
        if (n <= 0 || (size_t)n >= cap - o) {
            return 0;
        }
        o += (size_t)n;
    }
    if (prompt != NULL && prompt[0] != '\0') {
        n = snprintf(dst + o, cap - o,
                     "--%s\r\nContent-Disposition: form-data; name=\"prompt\"\r\n\r\n%s\r\n", AI_STT_BOUNDARY, prompt);
        if (n <= 0 || (size_t)n >= cap - o) {
            return 0;
        }
        o += (size_t)n;
    }
    n = snprintf(dst + o, cap - o,
                 "--%s\r\n"
                 "Content-Disposition: form-data; name=\"file\"; filename=\"memo.wav\"\r\n"
                 "Content-Type: audio/wav\r\n\r\n",
                 AI_STT_BOUNDARY);
    if (n <= 0 || (size_t)n >= cap - o) {
        return 0;
    }
    o += (size_t)n;
    return o;
}

/* v0.9.5: Gemini 네이티브 generateContent 요청 본문(JSON).
 *  POST https://generativelanguage.googleapis.com/v1beta/models/{model}:generateContent
 *  - systemInstruction: 기존 시스템 프롬프트(시트 JSON·날씨·장기 기억·알람 태그 규칙 포함)
 *  - contents: 단일 user 턴 — 히스토리는 한 덩어리 텍스트로 붙인다(MINIMAL thinking 멀티턴의
 *    thoughtSignature 요구를 피한다).
 *  - tools: [{"google_search":{}}] (grounding=true) — 모델이 필요할 때 Google 실시간 검색을 실행한다.
 *  - generationConfig: temperature 0.3 · maxOutputTokens 2048 · thinkingConfig.thinkingLevel "minimal"
 *    (Gemini Helium은 minimal을 지원 — 2026-12 공식 문서). */
int ai_gem_native_body_build(char *dst, size_t cap, const char *model, const char *system,
                             const char *const *hist_roles, const char *const *hist_texts, int hist_n,
                             const char *question, bool grounding)
{
    if (dst == NULL || cap < 512 || model == NULL || model[0] == '\0' || question == NULL) {
        return -1;
    }
    dst[0] = '\0';
    int n = 0;
    if (ai_append(dst, cap, &n, "{\"systemInstruction\":{\"parts\":[{\"text\":\"") != 0 ||
        ai_append_escaped(dst, cap, &n, system != NULL ? system : "") != 0 ||
        ai_append(dst, cap, &n, "\"}]},\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"") != 0) {
        dst[0] = '\0';
        return -1;
    }
    if (hist_n > 0) {
        if (ai_append_escaped(dst, cap, &n, "[이전 대화]\n") != 0) {
            dst[0] = '\0';
            return -1;
        }
        for (int i = 0; i < hist_n; i++) {
            const char *role = (hist_roles != NULL && hist_roles[i] != NULL) ? hist_roles[i] : "user";
            const char *text = (hist_texts != NULL && hist_texts[i] != NULL) ? hist_texts[i] : "";
            if (ai_append_escaped(dst, cap, &n, (strcmp(role, "assistant") == 0) ? "아리: " : "사용자: ") != 0 ||
                ai_append_escaped(dst, cap, &n, text) != 0 || ai_append_escaped(dst, cap, &n, "\n") != 0) {
                dst[0] = '\0';
                return -1;
            }
        }
        if (ai_append_escaped(dst, cap, &n, "[지금 질문]\n") != 0) {
            dst[0] = '\0';
            return -1;
        }
    }
    if (ai_append_escaped(dst, cap, &n, question) != 0 ||
        ai_append(dst, cap, &n, "\"}]}]") != 0) {
        dst[0] = '\0';
        return -1;
    }
    if (grounding) {
        if (ai_append(dst, cap, &n, ",\"tools\":[{\"google_search\":{}}]") != 0) {
            dst[0] = '\0';
            return -1;
        }
    }
    if (ai_append(dst, cap, &n,
                  ",\"generationConfig\":{\"temperature\":0.30,\"maxOutputTokens\":%d,"
                  "\"thinkingConfig\":{\"thinkingLevel\":\"minimal\"}}}",
                  AI_CHAT_TOKENS_GEM) != 0) {
        dst[0] = '\0';
        return -1;
    }
    return n;
}

/* v0.9.5: TTS로 읽기 전 인용 표시를 지운다 (제자리 압축).
 *  - [제목](URL) 마크다운 링크 → 통째로 제거 (TTS가 URL·출처를 읽지 않게)
 *  - http://·https:// 맨 URL → 토큰 끝까지 제거
 *  - [1]·[2,3]·[1-3] 숫자 각주 → 제거 ([MEM_SAVE: ...]·[PICKLE]·[ALARM_SET] 태그는 보존)
 *  - 링크를 지운 자리에 남는 빈 괄호 ( ) → 제거 */
void ai_clean_citations(char *s)
{
    if (s == NULL) {
        return;
    }
    char *w = s;
    char *p = s;
    while (*p != '\0') {
        if (*p == '[') {
            char *close = strchr(p + 1, ']');
            if (close != NULL && close[1] == '(') {
                char *par = strchr(close + 2, ')');
                if (par != NULL) {
                    p = par + 1;
                    continue;
                }
            }
            if (isdigit((unsigned char)p[1])) {
                char *q = p + 1;
                bool ok = true;
                bool any = false;
                while (*q != '\0' && *q != ']') {
                    if (isdigit((unsigned char)*q)) {
                        any = true;
                    } else if (*q != ',' && *q != '-' && *q != ' ') {
                        ok = false;
                        break;
                    }
                    q++;
                }
                if (ok && any && *q == ']') {
                    p = q + 1;
                    continue;
                }
            }
        }
        if (strncmp(p, "https://", 8) == 0 || strncmp(p, "http://", 7) == 0) {
            char *q = p;
            while (*q != '\0' && *q != ' ' && *q != ')' && *q != ']' && *q != '>' && *q != '"' && *q != '\n' &&
                   *q != '\t') {
                q++;
            }
            p = q;
            continue;
        }
        if (*p == '(') {
            char *q = p + 1;
            while (*q == ' ' || *q == '\t') {
                q++;
            }
            if (*q == ')') {
                p = q + 1;
                continue;
            }
        }
        *w++ = *p++;
    }
    *w = '\0';
    /* 링크가 빠져 빈 괄호만 남은 경우 () 제거 — 예: "맑습니다([기상청](https://...))." → "맑습니다." */
    char *r = s;
    w = s;
    while (*r != '\0') {
        if (*r == '(') {
            char *q = r + 1;
            while (*q == ' ' || *q == '\t') {
                q++;
            }
            if (*q == ')') {
                r = q + 1;
                continue;
            }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

/* ==== AI_PURE_END ==== */

/* ==== AI_DEVICE_BEGIN ==== */

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"

#include "oai_key.h"

static const char *TAG = "ai-engine";

static ai_stats_t s_stats;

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

static bool nvs_get_str_key(const char *key, char *out, size_t len)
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
    const esp_err_t err = nvs_get_str(h, key, out, &need);
    nvs_close(h);
    if (err != ESP_OK || out[0] == '\0') {
        out[0] = '\0';
        return false;
    }
    return true;
}

static esp_err_t nvs_set_str_key(const char *key, const char *value)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return ESP_FAIL;
    }
    esp_err_t err;
    if (value == NULL || value[0] == '\0') {
        err = nvs_erase_key(h, key);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    } else {
        err = nvs_set_str(h, key, value);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* API 키 저장 — 빈 값은 삭제. 형식(20~200자·출력 가능 문자)이 틀리면 거부한다.
 *  실제 유효성은 호출할 때 각 API가 판단한다. */
static bool key_set(const char *nvs_key, const char *value, const char *label)
{
    char buf[AI_KEY_MAX + 1];
    trim_copy(buf, sizeof(buf), (value == NULL) ? "" : value);
    if (buf[0] == '\0') {
        const esp_err_t err = nvs_set_str_key(nvs_key, "");
        ESP_LOGI(TAG, "%s 키 삭제 %s", label, (err == ESP_OK) ? "완료" : "실패");
        return err == ESP_OK;
    }
    const size_t n = strlen(buf);
    bool printable = true;
    for (size_t i = 0; i < n; i++) {
        if (!isprint((unsigned char)buf[i])) {
            printable = false;
            break;
        }
    }
    if (n < 20 || n > AI_KEY_MAX || !printable) {
        ESP_LOGW(TAG, "%s 키 형식이 올바르지 않습니다 (길이 %u)", label, (unsigned)n);
        memset(buf, 0, sizeof(buf));
        return false;
    }
    const esp_err_t err = nvs_set_str_key(nvs_key, buf);
    memset(buf, 0, sizeof(buf));
    ESP_LOGI(TAG, "%s 키 저장 %s", label, (err == ESP_OK) ? "완료" : "실패");
    return err == ESP_OK;
}

void ai_engine_get_provider_raw(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }
    if (!nvs_get_str_key(NVS_KEY_LLM_PROV, out, len)) {
        out[0] = '\0';
    }
}

bool ai_engine_set_provider(const char *prov)
{
    char buf[16];
    trim_copy(buf, sizeof(buf), (prov == NULL) ? "" : prov);
    /* "auto"·"자동"도 자동(빈 값)으로 본다 — 웹은 빈 문자열을 보낸다. */
    if (strcasecmp(buf, "auto") == 0 || strcmp(buf, "자동") == 0) {
        buf[0] = '\0';
    }
    if (buf[0] == '\0') {
        const esp_err_t err = nvs_set_str_key(NVS_KEY_LLM_PROV, "");
        ESP_LOGI(TAG, "두뇌 선택 자동 %s", (err == ESP_OK) ? "완료" : "실패");
        return err == ESP_OK;
    }
    const ai_prov_t p = ai_prov_parse(buf, AI_PROV_OPENAI);
    char name[16];
    snprintf(name, sizeof(name), "%s", ai_prov_name(p));
    /* "gem"/"oai" 같은 축약도 실제 저장은 정식 이름으로 통일한다 */
    const esp_err_t err = nvs_set_str_key(NVS_KEY_LLM_PROV, name);
    ESP_LOGI(TAG, "두뇌 선택 %s %s", name, (err == ESP_OK) ? "완료" : "실패");
    return err == ESP_OK;
}

bool ai_engine_get_gem_key(char *out, size_t len)
{
    return nvs_get_str_key(NVS_KEY_GEM_KEY, out, len);
}

bool ai_engine_set_gem_key(const char *key)
{
    return key_set(NVS_KEY_GEM_KEY, key, "Gemini");
}

bool ai_engine_gem_set(void)
{
    char all[AI_KEY_MAX + 1];
    const bool set = nvs_get_str_key(NVS_KEY_GEM_KEY, all, sizeof(all));
    memset(all, 0, sizeof(all));
    return set;
}

bool ai_engine_get_groq_key(char *out, size_t len)
{
    return nvs_get_str_key(NVS_KEY_GROQ_KEY, out, len);
}

bool ai_engine_set_groq_key(const char *key)
{
    return key_set(NVS_KEY_GROQ_KEY, key, "Groq");
}

bool ai_engine_groq_set(void)
{
    char all[AI_KEY_MAX + 1];
    const bool set = nvs_get_str_key(NVS_KEY_GROQ_KEY, all, sizeof(all));
    memset(all, 0, sizeof(all));
    return set;
}

void ai_engine_get_model(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }
    if (!nvs_get_str_key(NVS_KEY_LLM_MODEL, out, len)) {
        out[0] = '\0';
    }
}

bool ai_engine_set_model(const char *model)
{
    char buf[AI_MODEL_MAX];
    trim_copy(buf, sizeof(buf), (model == NULL) ? "" : model);
    if (buf[0] == '\0') {
        const esp_err_t err = nvs_set_str_key(NVS_KEY_LLM_MODEL, "");
        ESP_LOGI(TAG, "모델 지정 비움 %s", (err == ESP_OK) ? "완료" : "실패");
        return err == ESP_OK;
    }
    if (!ai_model_id_valid(buf)) {
        ESP_LOGW(TAG, "모델 ID 형식이 올바르지 않습니다 (영문·숫자·. - _ :)");
        return false;
    }
    const esp_err_t err = nvs_set_str_key(NVS_KEY_LLM_MODEL, buf);
    ESP_LOGI(TAG, "모델 지정 %s %s", buf, (err == ESP_OK) ? "완료" : "실패");
    return err == ESP_OK;
}

ai_prov_t ai_engine_chat_provider(void)
{
    char raw[16] = "";
    ai_engine_get_provider_raw(raw, sizeof(raw));
    ai_prov_t p = ai_prov_effective(raw, ai_engine_gem_set(), oai_key_is_set());
    /* v0.9.4: Gemini를 골랐는데 Gemini 키가 없고 OpenAI 키가 있으면 OpenAI로 답한다(폴백과 같은 방향).
     *  반대 방향(OpenAI를 골랐는데 OpenAI 키 없음)은 사용자가 키를 넣어야 하므로 그대로 둔다. */
    if (p == AI_PROV_GEMINI && !ai_engine_gem_set() && oai_key_is_set()) {
        p = AI_PROV_OPENAI;
    }
    return p;
}

bool ai_engine_chat_key_get(ai_prov_t prov, char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return false;
    }
    if (prov == AI_PROV_GEMINI) {
        return ai_engine_get_gem_key(out, len);
    }
    return oai_key_get(out, len);
}

bool ai_engine_chat_ready(void)
{
    char tmp[AI_KEY_MAX + 1];
    const bool ok = ai_engine_chat_key_get(ai_engine_chat_provider(), tmp, sizeof(tmp));
    memset(tmp, 0, sizeof(tmp));
    return ok;
}

bool ai_engine_stt_ready(void)
{
    return ai_engine_groq_set() || oai_key_is_set();
}

bool ai_engine_tts_ready(void)
{
    return oai_key_is_set();
}

void ai_engine_tail4(const char *value, char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }
    out[0] = '\0';
    if (value == NULL) {
        return;
    }
    const size_t n = strlen(value);
    const size_t take = (n > 4) ? 4 : n;
    if (take + 1 > len) {
        return;
    }
    memcpy(out, value + (n - take), take);
    out[take] = '\0';
}

void ai_engine_note_chat(bool ok, ai_prov_t prov, const char *model, bool fallback, bool retry, int status,
                         uint32_t ms, const char *stage)
{
    if (ok) {
        s_stats.chat_ok++;
        if (fallback) {
            s_stats.fallback_ok++;
        }
    } else {
        s_stats.chat_fail++;
    }
    snprintf(s_stats.last_chat_prov, sizeof(s_stats.last_chat_prov), "%s", ai_prov_name(prov));
    snprintf(s_stats.last_chat_model, sizeof(s_stats.last_chat_model), "%s", model != NULL ? model : "");
    s_stats.last_chat_ok = ok;
    s_stats.last_chat_fallback = fallback;
    s_stats.last_chat_retry = retry;
    s_stats.last_chat_status = status;
    s_stats.last_chat_ms = ms;
    snprintf(s_stats.last_chat_stage, sizeof(s_stats.last_chat_stage), "%s", stage != NULL ? stage : "");
}

void ai_engine_note_stt(bool ok, bool groq, const char *model, int status, uint32_t ms)
{
    if (ok) {
        s_stats.stt_ok++;
    } else {
        s_stats.stt_fail++;
    }
    snprintf(s_stats.last_stt_prov, sizeof(s_stats.last_stt_prov), "%s", groq ? "groq" : "openai");
    snprintf(s_stats.last_stt_model, sizeof(s_stats.last_stt_model), "%s", model != NULL ? model : "");
    s_stats.last_stt_ok = ok;
    s_stats.last_stt_status = status;
    s_stats.last_stt_ms = ms;
}

void ai_engine_set_ground_state(const char *state)
{
    snprintf(s_stats.ground_state, sizeof(s_stats.ground_state), "%s", state != NULL ? state : "");
}

void ai_engine_stats(ai_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    *out = s_stats;
}
