/* 고니봇 오디오 — ES8311 스피커 + ES7210 마이크 (v0.4.0) */
#include "audio.h"

#include <errno.h> /* v0.9.12: HTTPS write/read 실패 직후 errno 기록 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "esp_codec_dev.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_config.h"
#include "ai_engine.h"
#include "memory_store.h"
#include "memo_store.h" /* v0.9.8: 성우/모델 변경 시 호출 응답 캐시 파일 무효화 */
#include "oai_key.h"
#include "sd_store.h"
#include "tts_cache.h"
#include "archive_store.h"
#include "status_client.h"
#include "timesync.h"
#include "weather.h"

static const char *TAG = "audio";

#define AUDIO_PI 3.14159265358979323846f
#define HTTP_BUF 4096
#define WAV_DATA_UNKNOWN 0xFFFFFFFFu
#define TONE_BUF_SAMPLES 2048
#define TTS_BODY_MAX     2200 /* v0.4.13: 1800 → 2200 (briefing_text 1024바이트 + JSON 머리말) */
#define STT_PREFIX_MAX   1024  /* v0.9.4: model·response_format·language(Groq)·prompt를 모두 담는다 (640 → 1024) */
#define STT_RESP_MAX     2048
/* v0.6.5: 즉석 음성 비서 시스템 프롬프트(현재 한국 시각 + 알람 태그 규칙 포함) 최대 바이트.
 *        PSRAM 힙(s_chat_sys)에 잡는다 — voice 태스크 스택에 두지 않는다.
 * v0.7.0: 최신 gonibot-prices.json 원문과 마감·납품 상태 요약이 붙어 4,096 → 20,480B.
 * v0.9.0: 시트 4곳 전체 JSON(64KB 이내)이 통째로 들어가도록 20,480 → 65,536B (PSRAM 힙). */
#define CHAT_SYS_MAX     65536
/* v0.5.0: 즉석 음성 비서(chat completions) 요청/응답 버퍼 (PSRAM 힙)
 * v0.6.4: 연속 대화 히스토리를 messages에 넣으므로 요청 버퍼를 4,096 → 8,192B로 늘렸다.
 * v0.6.5: 시스템 프롬프트에 알람 규칙·현재 시각이 들어가 8,192 → 10,240B (여전히 PSRAM 힙).
 * v0.7.0: 시스템 프롬프트에 시세 JSON(이스케이프 포함 약 8.5KB)이 들어가 10,240 → 32,768B.
 * v0.9.0: 시트 4곳 전체 JSON(60KB까지, 따옴표 이스케이프로 늘어남)이 들어가도록 32,768 → 98,304B (여전히 PSRAM 힙). */
#define CHAT_BODY_MAX    98304
/* v0.9.5: Gemini 네이티브 응답은 groundingMetadata(검색어·출처 URL·HTML 조각)가 붙어 4KB를 넘을 수 있다 — PSRAM 32KB */
#define CHAT_RESP_MAX    32768
/* v0.6.4: 최근 대화 히스토리 (user/assistant 메시지 최대 6개 = 3번 주고받음, PSRAM 힙) */
#define CHAT_HIST_MAX    6
#define CHAT_HIST_TEXT   320
/* v0.9.6: Tavily 검색 요청/주입 글 버퍼 (PSRAM 힙) */
#define TAVILY_REQ_MAX   4096
#define SEARCH_CTX_MAX   4096

static char s_err[128];

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_err, sizeof(s_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_err);
}

const char *audio_last_error(void)
{
    return s_err;
}

/* v0.4.6: 내부 SRAM(BSS)을 아끼려고 오디오의 큰 정적 버퍼 6개(약 16.5KB)를 PSRAM에 잡는다.
   PSRAM이 모자라면 내부 RAM으로 폴백한다. 예전에는 static 배열(내부 BSS)이라 항상 내부 SRAM을 차지했다. */
static uint8_t *s_in = NULL;        /* WAV 읽기 버퍼 (HTTP_BUF = 4,096B) */
static int16_t *s_mono = NULL;      /* 스테레오/8bit → mono 변환 버퍼 (4,096B) */
static int16_t *s_tone_buf = NULL;  /* 효과음 PCM 버퍼 (4,096B) */
static char *s_tts_body = NULL;     /* TTS 요청 JSON (1,800B) */
static char *s_stt_prefix = NULL;   /* STT multipart 머리말 (384B) */
static char *s_stt_resp = NULL;     /* STT 응답 JSON (2,048B) */
static char *s_chat_body = NULL;    /* v0.5.0: Chat 요청 JSON (v0.9.0: 98,304B, PSRAM) */
static char *s_chat_resp = NULL;    /* v0.5.0: Chat 응답 JSON (4,096B) */
static char *s_chat_sys = NULL;     /* v0.6.5: 시스템 프롬프트 + 현재 한국 시각 + 알람 태그 규칙 (v0.9.0: 65,536B, PSRAM) */
static status_snapshot_t *s_chat_st = NULL; /* v0.7.0: 상태 요약용 스냅샷 버퍼 (PSRAM, 1.8KB — 스택에 두지 않는다) */
static char *s_tavily_req = NULL;   /* v0.9.6: Tavily 검색 요청 JSON (PSRAM 4KB) */
static char *s_search_ctx = NULL;   /* v0.9.6: Tavily 결과에서 프롬프트에 붙일 글 (PSRAM 4KB) */

/* v0.6.4: 대화 맥락 — 최근 user/assistant 메시지를 고리 모양으로 보관한다 (PSRAM 힙).
 *  voice 태스크 한 곳에서만 쓰고, 큰 버퍼는 내부 SRAM을 아끼려고 오디오 버퍼처럼 PSRAM에 잡는다. */
typedef struct {
    char role[10];
    char text[CHAT_HIST_TEXT];
} chat_hist_item_t;
static chat_hist_item_t *s_chat_hist = NULL;
static int s_chat_hist_n = 0;

static void *audio_big_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

static bool audio_bufs_ensure(void)
{
    if (s_in == NULL) {
        s_in = (uint8_t *)audio_big_alloc(HTTP_BUF);
    }
    if (s_mono == NULL) {
        s_mono = (int16_t *)audio_big_alloc((HTTP_BUF / 2) * sizeof(int16_t));
    }
    if (s_tone_buf == NULL) {
        s_tone_buf = (int16_t *)audio_big_alloc(TONE_BUF_SAMPLES * sizeof(int16_t));
    }
    if (s_tts_body == NULL) {
        s_tts_body = (char *)audio_big_alloc(TTS_BODY_MAX);
    }
    if (s_stt_prefix == NULL) {
        s_stt_prefix = (char *)audio_big_alloc(STT_PREFIX_MAX);
    }
    if (s_stt_resp == NULL) {
        s_stt_resp = (char *)audio_big_alloc(STT_RESP_MAX);
    }
    if (s_chat_body == NULL) {
        s_chat_body = (char *)audio_big_alloc(CHAT_BODY_MAX);
    }
    if (s_chat_resp == NULL) {
        s_chat_resp = (char *)audio_big_alloc(CHAT_RESP_MAX);
    }
    if (s_chat_hist == NULL) {
        s_chat_hist = (chat_hist_item_t *)audio_big_alloc(sizeof(chat_hist_item_t) * CHAT_HIST_MAX);
    }
    if (s_chat_sys == NULL) {
        s_chat_sys = (char *)audio_big_alloc(CHAT_SYS_MAX);
    }
    if (s_chat_st == NULL) {
        s_chat_st = (status_snapshot_t *)audio_big_alloc(sizeof(status_snapshot_t));
    }
    if (s_tavily_req == NULL) {
        s_tavily_req = (char *)audio_big_alloc(TAVILY_REQ_MAX);
    }
    if (s_search_ctx == NULL) {
        s_search_ctx = (char *)audio_big_alloc(SEARCH_CTX_MAX);
    }
    return s_in != NULL && s_mono != NULL && s_tone_buf != NULL && s_tts_body != NULL &&
           s_stt_prefix != NULL && s_stt_resp != NULL && s_chat_body != NULL && s_chat_resp != NULL &&
           s_chat_hist != NULL && s_chat_sys != NULL && s_chat_st != NULL && s_tavily_req != NULL &&
           s_search_ctx != NULL;
}

/* ---------- 볼륨 (NVS "vol", 기본 70) ---------- */

static int s_vol = -1;
static esp_codec_dev_handle_t s_spk = NULL; /* v0.6.2: audio_volume_set()에서 열린 코덱에 즉시 반영하려고 위로 옮겼다 */
static volatile bool s_spk_is_open = false;
/* v0.6.5: 알람이 울리는 동안만 쓰는 임시 볼륨 (-1 = 사용 안 함). NVS "vol"과 화면 표시 값은 바꾸지 않는다. */
static volatile int s_vol_temp = -1;

void audio_volume_temp_set(int vol)
{
    if (vol < 0 || vol > 100) {
        s_vol_temp = -1;
        return;
    }
    s_vol_temp = vol;
    if (s_spk != NULL && s_spk_is_open) {
        esp_codec_dev_set_out_vol(s_spk, vol);
    }
}

/* 실제로 소리를 내는 데 쓰는 볼륨 — 알람 임시 볼륨이 있으면 그 값 */
static int audio_vol_effective(void);

int audio_volume_get(void)
{
    if (s_vol < 0) {
        uint8_t v = AUDIO_VOL_DEFAULT;
        nvs_handle_t h;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_u8(h, NVS_KEY_VOL, &v) != ESP_OK) {
                v = AUDIO_VOL_DEFAULT;
            }
            nvs_close(h);
        }
        s_vol = (v > 100) ? 100 : (int)v;
    }
    return s_vol;
}

bool audio_volume_set(int vol)
{
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    s_vol = vol;
    /* v0.6.2: 물리 버튼으로 볼륨을 바꿀 때 재생 중인 스피커(ES8311)에도 바로 반영한다.
     *  소프트 게인(audio_gain_q8)은 재생 조각마다 다시 읽으므로 다음 조각부터 함께 커진다.
     *  코덱이 닫혀 있으면 건드리지 않는다(다음 spk_open에서 새 볼륨으로 열림). */
    if (s_spk != NULL && s_spk_is_open) {
        esp_codec_dev_set_out_vol(s_spk, vol);
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, NVS_KEY_VOL, (uint8_t)vol);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

/* ---------- v0.9.8: 스피커 저음 컷 EQ · TTS 모델/성우 설정 (NVS) ----------
 *  - "spk_eq"   u8 1=ON(기본) 0=OFF — 250Hz HPF + +2dB 프레즌스 + 소프트 리미터(WAV 음성 재생 경로)
 *  - "tts_model" tts-1(기본) | tts-1-hd
 *  - "tts_voice" alloy(기본) ash coral echo fable onyx nova sage shimmer — tts-1/tts-1-hd 공식 9종만
 *  화면에는 다시 보여 주지 않는 비밀값은 아니다(PIN 백업은 기존 포맷 그대로 두고 넣지 않는다 — NVS 기본값 유지). */
static int s_spk_eq = -1; /* -1 = 아직 NVS에서 읽지 않음 */

bool audio_spk_eq_get(void)
{
    if (s_spk_eq < 0) {
        uint8_t v = 1;
        nvs_handle_t h;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_u8(h, NVS_KEY_SPK_EQ, &v) != ESP_OK) {
                v = 1;
            }
            nvs_close(h);
        }
        s_spk_eq = (v != 0) ? 1 : 0;
    }
    return s_spk_eq != 0;
}

bool audio_spk_eq_set(bool on)
{
    s_spk_eq = on ? 1 : 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, NVS_KEY_SPK_EQ, (uint8_t)(on ? 1 : 0));
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

static const char *const s_tts_models[] = {"tts-1", "tts-1-hd"};
static const char *const s_tts_voices[] = {"alloy", "ash", "coral", "echo", "fable", "onyx", "nova", "sage", "shimmer"};
#define TTS_MODEL_N ((int)(sizeof(s_tts_models) / sizeof(s_tts_models[0])))
#define TTS_VOICE_N ((int)(sizeof(s_tts_voices) / sizeof(s_tts_voices[0])))

static bool tts_in_list(const char *const *list, int n, const char *s)
{
    if (s == NULL) {
        return false;
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i], s) == 0) {
            return true;
        }
    }
    return false;
}

static char s_tts_model[TTS_MODEL_MAX] = "";
static char s_tts_voice[TTS_VOICE_MAX] = "";

static void tts_cfg_apply_variant(void)
{
    /* tts_cache 키에 모델·성우 변이를 넣는다 — 성우/모델을 바꾸면 예전 성우 캐시가 나오지 않는다 */
    tts_cache_set_variant(s_tts_model[0] != '\0' ? s_tts_model : TTS_MODEL_DEF,
                          s_tts_voice[0] != '\0' ? s_tts_voice : TTS_VOICE_DEF);
}

static void tts_cfg_load(void)
{
    if (s_tts_model[0] != '\0' && s_tts_voice[0] != '\0') {
        return;
    }
    char mb[TTS_MODEL_MAX] = "";
    char vb[TTS_VOICE_MAX] = "";
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(mb);
        if (nvs_get_str(h, NVS_KEY_TTS_MODEL, mb, &len) != ESP_OK) {
            mb[0] = '\0';
        }
        len = sizeof(vb);
        if (nvs_get_str(h, NVS_KEY_TTS_VOICE, vb, &len) != ESP_OK) {
            vb[0] = '\0';
        }
        nvs_close(h);
    }
    if (!tts_in_list(s_tts_models, TTS_MODEL_N, mb)) {
        snprintf(mb, sizeof(mb), "%s", TTS_MODEL_DEF);
    }
    if (!tts_in_list(s_tts_voices, TTS_VOICE_N, vb)) {
        snprintf(vb, sizeof(vb), "%s", TTS_VOICE_DEF);
    }
    if (s_tts_model[0] == '\0') {
        snprintf(s_tts_model, sizeof(s_tts_model), "%s", mb);
    }
    if (s_tts_voice[0] == '\0') {
        snprintf(s_tts_voice, sizeof(s_tts_voice), "%s", vb);
    }
    tts_cfg_apply_variant();
}

const char *audio_tts_model_get(void)
{
    tts_cfg_load();
    return s_tts_model[0] != '\0' ? s_tts_model : TTS_MODEL_DEF;
}

const char *audio_tts_voice_get(void)
{
    tts_cfg_load();
    return s_tts_voice[0] != '\0' ? s_tts_voice : TTS_VOICE_DEF;
}

static bool nvs_save_str(const char *key, const char *val)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_str(h, key, val);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

/* v0.9.8: "네, 주인님!" 호출 응답 캐시(WAV 파일 하나)도 성우/모델이 바뀌면 지운다.
 *  지금 메모리에 있는 캐시는 재부팅 전까지 그대로이고, 다음 부팅 때 새 성우로 다시 받는다. */
static void audio_wake_cache_invalidate(void)
{
    char path[96];
    if (memo_store_cache_path(WAKE_REPLY_NAME, path, sizeof(path))) {
        remove(path);
    }
}

bool audio_tts_model_set(const char *model)
{
    if (!tts_in_list(s_tts_models, TTS_MODEL_N, model)) {
        return false;
    }
    tts_cfg_load();
    const bool changed = strcmp(s_tts_model, model) != 0;
    snprintf(s_tts_model, sizeof(s_tts_model), "%s", model);
    tts_cfg_apply_variant();
    const bool saved = nvs_save_str(NVS_KEY_TTS_MODEL, s_tts_model);
    if (changed) {
        audio_wake_cache_invalidate();
    }
    return saved;
}

bool audio_tts_voice_set(const char *voice)
{
    if (!tts_in_list(s_tts_voices, TTS_VOICE_N, voice)) {
        return false;
    }
    tts_cfg_load();
    const bool changed = strcmp(s_tts_voice, voice) != 0;
    snprintf(s_tts_voice, sizeof(s_tts_voice), "%s", voice);
    tts_cfg_apply_variant();
    const bool saved = nvs_save_str(NVS_KEY_TTS_VOICE, s_tts_voice);
    if (changed) {
        audio_wake_cache_invalidate();
    }
    return saved;
}

/* ---------- 코덱 핸들 (BSP API, 처음 필요할 때 한 번) ---------- */

static esp_codec_dev_handle_t s_mic = NULL;
static bool s_spk_tried = false;
static bool s_mic_tried = false;

static esp_codec_dev_handle_t get_spk(void)
{
    if (!s_spk_tried) {
        s_spk_tried = true;
        s_spk = bsp_audio_codec_speaker_init();
        if (s_spk == NULL) {
            set_err("스피커(ES8311) 초기화 실패");
        }
    }
    return s_spk;
}

static esp_codec_dev_handle_t get_mic(void)
{
    if (!s_mic_tried) {
        s_mic_tried = true;
        s_mic = bsp_audio_codec_microphone_init();
        if (s_mic == NULL) {
            set_err("마이크(ES7210) 초기화 실패");
        }
    }
    return s_mic;
}

bool audio_spk_ready(void)
{
    return get_spk() != NULL;
}

static bool spk_open(uint32_t rate)
{
    if (rate < 8000 || rate > 48000) {
        set_err("지원하지 않는 샘플레이트: %u Hz", (unsigned)rate);
        return false;
    }
    esp_codec_dev_handle_t spk = get_spk();
    if (spk == NULL) {
        return false;
    }
    esp_codec_dev_sample_info_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.bits_per_sample = 16;
    fs.channel = 1;
    fs.channel_mask = 0;
    fs.sample_rate = rate;
    fs.mclk_multiple = 0;
    const int r = esp_codec_dev_open(spk, &fs);
    if (r != ESP_CODEC_DEV_OK) {
        set_err("스피커 열기 실패 (%d)", r);
        return false;
    }
    s_spk_is_open = true;
    esp_codec_dev_set_out_vol(spk, audio_vol_effective());
    return true;
}

static void spk_close(void)
{
    s_spk_is_open = false;
    if (s_spk != NULL) {
        esp_codec_dev_close(s_spk);
    }
}

/* ---------- v0.4.13: 소프트웨어 디지털 게인 ----------
 *  ESP-IDF esp_codec_dev의 기본 볼륨 곡선은 0~100% → -50~0dB이고, BSP 하드웨어 게인 보정(-3.6dB)을
 *  빼면 볼륨 100%에서도 ES8311 DAC 레지스터는 +3.6dB(0xC6)에 머문다. 사용자가 볼륨 100%에서도
 *  작다고 해서, 재생 PCM 경로에 볼륨 비례 소프트 게인(100%에서 ×2.4)을 더한다.
 *  int32로 곱한 뒤 풀스케일의 75%를 넘는 부분은 기울기를 1/4로 눌러(소프트 니) 찢어지는 소리를
 *  줄이고, 마지막에 -32768..32767로 클램프한다.
 * v0.6.2: "네, 주인님!"·AI 답변·음성메모 WAV가 브리핑보다 작다는 피드백 → 100%에서 ×3.5
 *  (AUDIO_SOFT_GAIN_MAX_Q8 896, 기존 614 = ×2.4의 약 1.46배). 문턱은 87.5%(28672)로 올리고,
 *  문턱 위는 기울기가 연속인 소프트 새터레이터(32767에 점근)로 누르므로 딱딱하게 잘리는 구간이 없다. */
/* 실제로 소리를 내는 데 쓰는 볼륨 — 알람 임시 볼륨이 있으면 그 값 (v0.6.5) */
static int audio_vol_effective(void)
{
    const int tv = s_vol_temp;
    return (tv >= 0) ? tv : audio_volume_get();
}

static int32_t audio_gain_q8(void)
{
    int vol = audio_vol_effective();
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    return 256 + ((AUDIO_SOFT_GAIN_MAX_Q8 - 256) * vol) / 100;
}

/* ==== SPKDSP_PURE_BEGIN ==== */
/* v0.9.8 — 스피커 음질 소프트웨어 업그레이드 (호스트 단위 시험용 순수 구간, ESP 헤더 없음)
 *
 *  초소형 1W 내장 스피커는 250Hz 이하 저음을 제대로 재생하지 못한다. 그 성분이 콘을 필요 이상
 *  떨리게 해 웅웅거림·탁함·거친 찌그러짐으로 들리고, 뒤이은 ×3.5 소프트 게인이 그것까지 키웠다.
 *  그래서 WAV 음성 재생 경로는 EQ ON일 때 이 순서로 처리한다:
 *    ① 2차 버터워스 하이패스(컷오프 250Hz, Q=0.7071) — 재생 샘플레이트(24k/16k 등)에 맞춰 계수 계산
 *    ② 가벼운 프레즌스 피킹(3kHz, Q=0.9, +2dB) — 목소리 또렷함만 아주 살짝(치찰음 방지)
 *    ③ 기존 볼륨 비례 소프트 게인(Q8) → 부드러운 소프트 니 리미터(32767에 점근, 하드 클리핑 없음)
 *  필터 상태(z1,z2)는 재생을 시작할 때마다 초기화해 팝·클릭이 생기지 않게 한다.
 *  짧은 차임·알람·부팅 비프(play_tone 등)는 이 경로를 타지 않으므로 낮은 비프음이 그대로 남는다. */

typedef struct {
    float b0, b1, b2, a1, a2; /* 정규화 계수(a0=1) */
    float z1, z2;             /* Direct Form II transposed 상태 */
} spk_biquad_t;

static void spk_biquad_reset(spk_biquad_t *f)
{
    if (f == NULL) {
        return;
    }
    f->z1 = 0.0f;
    f->z2 = 0.0f;
}

static inline float spk_biquad_step(spk_biquad_t *f, float x)
{
    const float y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return y;
}

/* 2차 버터워스 하이패스 (RBJ cookbook biquad, Direct Form II transposed) */
static void spk_biquad_hpf_init(spk_biquad_t *f, uint32_t rate, float cutoff_hz, float q)
{
    if (f == NULL) {
        return;
    }
    if (rate < 8000u) {
        rate = 8000u;
    }
    if (cutoff_hz < 20.0f) {
        cutoff_hz = 20.0f;
    }
    if (cutoff_hz > (float)rate * 0.45f) {
        cutoff_hz = (float)rate * 0.45f;
    }
    if (q <= 0.0f) {
        q = 0.7071f;
    }
    const float w0 = 6.28318530718f * cutoff_hz / (float)rate;
    const float cw = cosf(w0);
    const float sw = sinf(w0);
    const float alpha = sw / (2.0f * q);
    const float a0 = 1.0f + alpha;
    f->b0 = ((1.0f + cw) * 0.5f) / a0;
    f->b1 = -(1.0f + cw) / a0;
    f->b2 = ((1.0f + cw) * 0.5f) / a0;
    f->a1 = (-2.0f * cw) / a0;
    f->a2 = (1.0f - alpha) / a0;
    spk_biquad_reset(f);
}

/* 가벼운 프레즌스 피킹 (RBJ cookbook peaking EQ) — gain_db=0이면 통과 */
static void spk_biquad_peak_init(spk_biquad_t *f, uint32_t rate, float center_hz, float q, float gain_db)
{
    if (f == NULL) {
        return;
    }
    if (rate < 8000u) {
        rate = 8000u;
    }
    if (center_hz < 20.0f) {
        center_hz = 20.0f;
    }
    if (center_hz > (float)rate * 0.45f) {
        center_hz = (float)rate * 0.45f;
    }
    if (q <= 0.0f) {
        q = 0.9f;
    }
    const float amp = powf(10.0f, gain_db / 40.0f);
    const float w0 = 6.28318530718f * center_hz / (float)rate;
    const float cw = cosf(w0);
    const float sw = sinf(w0);
    const float alpha = sw / (2.0f * q);
    const float a0 = 1.0f + alpha / amp;
    f->b0 = (1.0f + alpha * amp) / a0;
    f->b1 = (-2.0f * cw) / a0;
    f->b2 = (1.0f - alpha * amp) / a0;
    f->a1 = (-2.0f * cw) / a0;
    f->a2 = (1.0f - alpha / amp) / a0;
    spk_biquad_reset(f);
}

/* v0.9.8: 소프트 니 리미터 — 문턱 26624(약 81.25%)부터 32767에 부드럽게 점근.
 *  문턱에서 기울기가 1로 연속(C1)이고, 그 위로는 기울기가 점점 줄어 포화한다.
 *   out = knee + head*d/(d+head),  d=|v|-knee,  head=32767-knee(6143).
 *  v0.9.7 문턱 28672(87.5%)보다 조금 일찍 눌러, 고게인(×3.5)에서도 파형 꼭대기가 날카롭지
 *  않다. d <= 약 130,000이라 head*d ≈ 8억 < INT32_MAX — int32 오버플로 없음. */
static inline int16_t audio_soft_limit(int32_t v)
{
    const int32_t knee = 26624;        /* 32767의 약 81.25% */
    const int32_t head = 32767 - knee; /* 6143 */
    if (v > knee) {
        const int32_t d = v - knee;
        v = knee + (head * d) / (d + head);
        if (v > 32767) {
            v = 32767;
        }
    } else if (v < -knee) {
        const int32_t d = -v - knee;
        v = -(knee + (head * d) / (d + head));
        if (v < -32768) {
            v = -32768;
        }
    }
    return (int16_t)v;
}

static void audio_apply_gain(int16_t *buf, int samples, int32_t gain_q8)
{
    if (buf == NULL || samples <= 0 || gain_q8 <= 256) {
        return;
    }
    for (int i = 0; i < samples; i++) {
        const int32_t v = ((int32_t)buf[i] * gain_q8 + 128) >> 8;
        buf[i] = audio_soft_limit(v);
    }
}

/* EQ ON 경로: HPF → (선택) 프레즌스 → 볼륨 비례 소프트 게인 → 소프트 리미터를 한 프레임씩.
 *  중간 단계를 int16으로 자르지 않고 float/int32에서 이어 계산해 필터 오버슛이 잘리지 않게 한다. */
static void spk_eq_voice_apply(int16_t *buf, int samples, spk_biquad_t *hp, spk_biquad_t *pk, int32_t gain_q8)
{
    if (buf == NULL || samples <= 0 || hp == NULL) {
        return;
    }
    if (gain_q8 < 256) {
        gain_q8 = 256;
    }
    for (int i = 0; i < samples; i++) {
        float y = spk_biquad_step(hp, (float)buf[i]);
        if (pk != NULL) {
            y = spk_biquad_step(pk, y);
        }
        int32_t v = (int32_t)(y >= 0.0f ? (y + 0.5f) : (y - 0.5f));
        v = (v * gain_q8 + 128) >> 8;
        buf[i] = audio_soft_limit(v);
    }
}
/* ==== SPKDSP_PURE_END ==== */

/* ---------- 효과음 (16kHz 16bit mono PCM 직접 생성) ---------- */

/* v0.6.5: 알람 끄기처럼 재생 도중 즉시 소리를 멈춰야 할 때 쓰는 중단 플래그 (NULL = 기존과 동일).
 *  play_tone()·wav_stream_play()가 조각(64~128ms)마다 확인한다. 알람 울림(voice.c)만 켜고 끈다. */
static volatile bool *s_play_abort = NULL;

void audio_play_abort_set(volatile bool *flag)
{
    s_play_abort = flag;
}

static inline bool play_abort(void)
{
    return (s_play_abort != NULL) && (*s_play_abort);
}

static bool play_tone(int freq_hz, int ms, float amp)
{
    if (!audio_bufs_ensure()) {
        set_err("오디오 버퍼 메모리 없음");
        return false;
    }
    esp_codec_dev_handle_t spk = get_spk();
    if (spk == NULL || !spk_open(AUDIO_REC_RATE)) {
        return false;
    }
    const int total = AUDIO_REC_RATE * ms / 1000;
    const int fade = AUDIO_REC_RATE * 8 / 1000; /* 8ms 페이드 */
    int pos = 0;
    bool ok = true;
    while (pos < total) {
        if (play_abort()) {
            ok = false;
            break;
        }
        int chunk = total - pos;
        if (chunk > TONE_BUF_SAMPLES) {
            chunk = TONE_BUF_SAMPLES;
        }
        for (int i = 0; i < chunk; i++) {
            const int k = pos + i;
            float env = 1.0f;
            if (k < fade) {
                env = (float)k / (float)fade;
            } else if (k > total - fade) {
                env = (float)(total - k) / (float)fade;
            }
            const float v = sinf(2.0f * AUDIO_PI * (float)freq_hz * (float)k / (float)AUDIO_REC_RATE) *
                            amp * env;
            s_tone_buf[i] = (int16_t)(v * 32767.0f);
        }
        /* v0.6.2: 재생 중에 물리 버튼으로 볼륨을 바꿔도 다음 조각부터 바로 반영되게 조각마다 다시 읽는다 */
        audio_apply_gain(s_tone_buf, chunk, audio_gain_q8());
        if (esp_codec_dev_write(spk, s_tone_buf, chunk * 2) != ESP_CODEC_DEV_OK) {
            set_err("스피커 쓰기 실패");
            ok = false;
            break;
        }
        pos += chunk;
    }
    spk_close();
    return ok;
}

bool audio_play_beep(int freq_hz, int ms)
{
    if (ms <= 0 || ms > 2000) {
        ms = 80;
    }
    return play_tone(freq_hz, ms, 0.30f);
}

/* ================= v0.9.6: 효과음 3종 세트 (호출 wake · 생각 중 think · 답변 직전 reply) =================
 *  사용자 요청: "아리야 부르면 삡소리나고 눈으로 넘어가는데 소리가 좀 촌스러워" →
 *  미니멀·고급 전자기기 느낌의 부드러운 전환 차임 3종으로 교체한다.
 *   ① wake  (호출어 → 눈 화면): 상승 2음 D5 587Hz → A5 880Hz, 차임 232ms (95 + 12 + 125ms)
 *   ② think (생각 중 전환-질문 종료·인식 시작·답변 대기): A4 440Hz → G4 392Hz, 118ms (55 + 8 + 55ms), 아주 낮게
 *   ③ reply (답변 시작 직전, TTS WAV 준비가 끝난 뒤): E5 659Hz 1음 100ms + 50ms 무음(말과 겹치지 않게)
 *  - 모두 같은 합성 방식: spk_open 1회 + 무음 워밍업(ES8311/PA 기동) + cosine 어택/릴리스 + 얕은 2배음(12% ≤ 15%).
 *  - 새 버퍼·스택 없음 — 기존 s_tone_buf(PSRAM 4KB) 조각만 쓰고 조각마다 중단 플래그를 본다.
 *  - SD카드 우선: /sdcard/sounds/wake.wav(또는 선택한 호출음)·think.wav·reply.wav 가 있으면 그 파일을 재생하고,
 *    없거나 재생에 실패하면 내장 차임으로 폴백한다. 부팅 때 sound_pack의 snd_seed_defaults()가 이 세 파일을
 *    1회 자동 생성해 두므로 PC·웹에서 파일만 바꿔 끼우면 커스텀 효과음이 된다(사용자 파일은 덮지 않는다).
 *  - 음소거(볼륨 0%)면 아무것도 울리지 않는다. */
#define CUE_HARMONIC 0.12f /* 2배음 12% (15% 이하) */

typedef struct {
    int freq_hz; /* 0 = 무음 */
    int ms;
    float amp;
    int attack_ms;
    int release_ms;
} cue_seg_t;

enum { CUE_WAKE = 0, CUE_THINK = 1, CUE_REPLY = 2 };

/* ① 깨울 때 — D5 → A5 상승 2음 (160ms 무음 워밍업 포함해도 들리는 차임은 232ms) */
static const cue_seg_t s_cue_wake[] = {
    {0, 160, 0.0f, 1, 1},
    {587, 95, 0.34f, 12, 40},
    {0, 12, 0.0f, 1, 1},
    {880, 125, 0.38f, 12, 80},
    {0, 20, 0.0f, 1, 1},
};
/* ② 생각 중 전환 — A4 → G4, 아주 낮고 짧게 */
static const cue_seg_t s_cue_think[] = {
    {0, 60, 0.0f, 1, 1},
    {440, 55, 0.20f, 8, 25},
    {0, 8, 0.0f, 1, 1},
    {392, 55, 0.20f, 8, 30},
    {0, 10, 0.0f, 1, 1},
};
/* ③ 답변 시작 직전 — E5 한 음 + 뒤 50ms 무음(말 시작과 겹치지 않게) */
static const cue_seg_t s_cue_reply[] = {
    {0, 160, 0.0f, 1, 1},
    {659, 100, 0.26f, 10, 45},
    {0, 50, 0.0f, 1, 1},
};

static const cue_seg_t *cue_table(int kind, int *count)
{
    switch (kind) {
    case CUE_WAKE:
        *count = (int)(sizeof(s_cue_wake) / sizeof(s_cue_wake[0]));
        return s_cue_wake;
    case CUE_THINK:
        *count = (int)(sizeof(s_cue_think) / sizeof(s_cue_think[0]));
        return s_cue_think;
    case CUE_REPLY:
        *count = (int)(sizeof(s_cue_reply) / sizeof(s_cue_reply[0]));
        return s_cue_reply;
    default:
        *count = 0;
        return NULL;
    }
}

/* 한 구간의 i번째 샘플 (구간 안에서 위상 0부터 시작). freq<=0이면 0(무음). */
static int16_t cue_render_sample(const cue_seg_t *seg, int i, int total)
{
    if (seg->freq_hz <= 0) {
        return 0;
    }
    int atk = AUDIO_REC_RATE * seg->attack_ms / 1000;
    int rel = AUDIO_REC_RATE * seg->release_ms / 1000;
    if (atk > total / 2) {
        atk = total / 2;
    }
    if (rel > total / 2) {
        rel = total / 2;
    }
    if (atk < 1) {
        atk = 1;
    }
    if (rel < 1) {
        rel = 1;
    }
    float env = 1.0f;
    if (i < atk) {
        env = 0.5f - 0.5f * cosf(AUDIO_PI * (float)i / (float)atk);
    }
    if (i > total - rel) {
        const float r = (float)(total - i) / (float)rel;
        env *= 0.5f - 0.5f * cosf(AUDIO_PI * r);
    }
    const float ph = 2.0f * AUDIO_PI * (float)seg->freq_hz * (float)i / (float)AUDIO_REC_RATE;
    const float v = (sinf(ph) + CUE_HARMONIC * sinf(2.0f * ph)) * seg->amp * env / (1.0f + CUE_HARMONIC);
    return (int16_t)(v * 32767.0f);
}

/* 열려 있는 스피커(s_spk)로 한 구간을 조각씩 내보낸다. 조각마다 중단 플래그를 본다. */
static bool cue_write_dev(const cue_seg_t *seg, int total)
{
    int pos = 0;
    while (pos < total) {
        if (play_abort()) {
            set_err("재생 중단");
            return false;
        }
        int chunk = total - pos;
        if (chunk > TONE_BUF_SAMPLES) {
            chunk = TONE_BUF_SAMPLES;
        }
        for (int i = 0; i < chunk; i++) {
            s_tone_buf[i] = cue_render_sample(seg, pos + i, total);
        }
        if (seg->freq_hz > 0) {
            audio_apply_gain(s_tone_buf, chunk, audio_gain_q8());
        }
        if (esp_codec_dev_write(s_spk, s_tone_buf, (size_t)chunk * 2) != ESP_CODEC_DEV_OK) {
            set_err("스피커 쓰기 실패");
            return false;
        }
        pos += chunk;
    }
    return true;
}

/* 내장 차임 합성 재생 (SD 파일이 없을 때의 폴백) */
static bool audio_play_cue(int kind)
{
    int n = 0;
    const cue_seg_t *tab = cue_table(kind, &n);
    if (tab == NULL) {
        return false;
    }
    if (audio_volume_get() <= 0) {
        return false; /* 음소거(0%)는 울리지 않는다 */
    }
    if (!audio_bufs_ensure()) {
        set_err("오디오 버퍼 메모리 없음");
        return false;
    }
    if (get_spk() == NULL) {
        return false;
    }
    if (!spk_open(AUDIO_REC_RATE)) {
        return false;
    }
    bool ok = true;
    for (int s = 0; s < n && ok; s++) {
        ok = cue_write_dev(&tab[s], AUDIO_REC_RATE * tab[s].ms / 1000);
    }
    spk_close();
    return ok;
}

/* v0.9.6: SD카드 /sdcard/sounds/<name> 이 있으면 그 WAV를 재생한다(사용자가 바꿔 끼울 수 있음).
 *  파일이 없거나 재생 실패면 false → 호출 쪽이 내장 차임으로 폴백한다. 음소거면 조용히 true. */
static bool cue_play_sd_file(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    if (audio_volume_get() <= 0) {
        return true;
    }
    char path[64];
    const int n = snprintf(path, sizeof(path), "/sdcard/sounds/%s", name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 44) {
        return false;
    }
    if (audio_play_wav_file(path)) {
        return true;
    }
    ESP_LOGW(TAG, "SD 차임 재생 실패(%s) → 내장 차임으로 폴백", path);
    return false;
}

bool audio_play_wake_chime(void)
{
    if (cue_play_sd_file("wake.wav")) {
        return true;
    }
    return audio_play_cue(CUE_WAKE);
}

bool audio_play_think_cue(void)
{
    if (cue_play_sd_file("think.wav")) {
        return true;
    }
    return audio_play_cue(CUE_THINK);
}

bool audio_play_answer_cue(void)
{
    if (cue_play_sd_file("reply.wav")) {
        return true;
    }
    return audio_play_cue(CUE_REPLY);
}

/* v0.9.6: 내장 전환 차임을 PCM WAV(16kHz 16bit mono)로 파일에 쓴다 — 부팅 때 /sdcard/sounds 에
 *  wake.wav·think.wav·reply.wav 가 없으면 sound_pack의 snd_seed_defaults()가 한 번 만들어 둔다.
 *  kind: 0=wake, 1=think, 2=reply. 성공하면 true. (파일 쓰기만 하며 스피커는 열지 않는다) */
static void cue_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void cue_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

bool audio_write_cue_wav(int kind, const char *path)
{
    int n = 0;
    const cue_seg_t *tab = cue_table(kind, &n);
    if (tab == NULL || path == NULL || path[0] == '\0') {
        return false;
    }
    uint32_t pcm_bytes = 0;
    for (int s = 0; s < n; s++) {
        pcm_bytes += (uint32_t)(AUDIO_REC_RATE * tab[s].ms / 1000) * 2u;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return false;
    }
    uint8_t h[44];
    memset(h, 0, sizeof(h));
    memcpy(h, "RIFF", 4);
    cue_put_le32(h + 4, 36u + pcm_bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    cue_put_le32(h + 16, 16);
    cue_put_le16(h + 20, 1); /* PCM */
    cue_put_le16(h + 22, 1); /* mono */
    cue_put_le32(h + 24, AUDIO_REC_RATE);
    cue_put_le32(h + 28, AUDIO_REC_RATE * 2);
    cue_put_le16(h + 32, 2);
    cue_put_le16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    cue_put_le32(h + 40, pcm_bytes);
    bool ok = (fwrite(h, 1, sizeof(h), fp) == sizeof(h));
    int16_t chunk[256];
    for (int s = 0; s < n && ok; s++) {
        const int total = AUDIO_REC_RATE * tab[s].ms / 1000;
        int pos = 0;
        while (pos < total && ok) {
            int c = total - pos;
            if (c > (int)(sizeof(chunk) / sizeof(chunk[0]))) {
                c = (int)(sizeof(chunk) / sizeof(chunk[0]));
            }
            for (int i = 0; i < c; i++) {
                chunk[i] = cue_render_sample(&tab[s], pos + i, total);
            }
            ok = (fwrite(chunk, sizeof(int16_t), (size_t)c, fp) == (size_t)c);
            pos += c;
        }
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok) {
        remove(path);
    }
    return ok;
}

bool audio_play_dingdong(void)
{
    if (!play_tone(1318, 170, 0.32f)) {
        return false;
    }
    return play_tone(1046, 260, 0.32f);
}

/* ---------- v0.9.1: 알람 딩-동 2연속 (워밍업 1회 + 바로 반복) ----------
 *  기존 audio_play_dingdong()은 play_tone()을 두 번 불러(딩 → spk_close → spk_open → 동) 첫 음이
 *  ES8311/PA 앰프 기동 시간에 잘려 "삡" 한 번만 들렸다. 부팅 비프음(v0.6.7)처럼 스피커를 한 번만
 *  열고 160ms 무음 워밍업 뒤 "딩-동"을 두 번 이어 낸다(진폭 0.60, 8ms 페이드).
 *  조각마다 s_play_abort를 확인해 버튼·터치 끄기(alarm_ring_stop)에 즉시 멈춘다.
 *  기존 play_tone()·audio_play_dingdong()은 그대로 둔다. */
#define ALARM_CHIME_FREQ_DING     1318
#define ALARM_CHIME_FREQ_DONG     1046
#define ALARM_CHIME_AMP           0.60f
#define ALARM_CHIME_FADE_MS       8
#define ALARM_CHIME_WARMUP_MS     160
#define ALARM_CHIME_DING_MS       160
#define ALARM_CHIME_GAP_MS        50
#define ALARM_CHIME_DONG_MS       220
#define ALARM_CHIME_REPEAT_GAP_MS 180
#define ALARM_CHIME_TAIL_MS       60

/* 열려 있는 스피커(s_spk)로 freq_hz<=0이면 무음(0), 아니면 사인파(8ms 페이드) 조각을 쓴다.
 *  조각 쓰기 전마다 중단 플래그를 확인한다(audio_play_dingdong과 달리 한 번 연 스피커를 이어 쓴다). */
static bool alarm_chime_write(int freq_hz, int ms, float amp)
{
    const int total = AUDIO_REC_RATE * ms / 1000;
    const int fade = AUDIO_REC_RATE * ALARM_CHIME_FADE_MS / 1000;
    int pos = 0;
    while (pos < total) {
        if (play_abort()) {
            set_err("재생 중단");
            return false;
        }
        int chunk = total - pos;
        if (chunk > TONE_BUF_SAMPLES) {
            chunk = TONE_BUF_SAMPLES;
        }
        if (freq_hz <= 0) {
            memset(s_tone_buf, 0, (size_t)chunk * sizeof(int16_t));
        } else {
            for (int i = 0; i < chunk; i++) {
                const int k = pos + i;
                float env = 1.0f;
                if (k < fade) {
                    env = (float)k / (float)fade;
                } else if (k > total - fade) {
                    env = (float)(total - k) / (float)fade;
                }
                const float v =
                    sinf(2.0f * AUDIO_PI * (float)freq_hz * (float)k / (float)AUDIO_REC_RATE) * amp * env;
                s_tone_buf[i] = (int16_t)(v * 32767.0f);
            }
            audio_apply_gain(s_tone_buf, chunk, audio_gain_q8());
        }
        if (esp_codec_dev_write(s_spk, s_tone_buf, chunk * 2) != ESP_CODEC_DEV_OK) {
            set_err("스피커 쓰기 실패");
            return false;
        }
        pos += chunk;
    }
    return true;
}

bool audio_play_alarm_chime(void)
{
    if (!audio_bufs_ensure()) {
        set_err("오디오 버퍼 메모리 없음");
        return false;
    }
    if (get_spk() == NULL) {
        return false;
    }
    if (!spk_open(AUDIO_REC_RATE)) {
        return false;
    }
    const bool ok =
        alarm_chime_write(0, ALARM_CHIME_WARMUP_MS, 0.0f) &&
        alarm_chime_write(ALARM_CHIME_FREQ_DING, ALARM_CHIME_DING_MS, ALARM_CHIME_AMP) &&
        alarm_chime_write(0, ALARM_CHIME_GAP_MS, 0.0f) &&
        alarm_chime_write(ALARM_CHIME_FREQ_DONG, ALARM_CHIME_DONG_MS, ALARM_CHIME_AMP) &&
        alarm_chime_write(0, ALARM_CHIME_REPEAT_GAP_MS, 0.0f) &&
        alarm_chime_write(ALARM_CHIME_FREQ_DING, ALARM_CHIME_DING_MS, ALARM_CHIME_AMP) &&
        alarm_chime_write(0, ALARM_CHIME_GAP_MS, 0.0f) &&
        alarm_chime_write(ALARM_CHIME_FREQ_DONG, ALARM_CHIME_DONG_MS, ALARM_CHIME_AMP) &&
        alarm_chime_write(0, ALARM_CHIME_TAIL_MS, 0.0f);
    spk_close();
    return ok;
}

/* ---------- v0.6.7: 부팅 비프음 전용 ----------
 *  v0.6.6까지는 boot_beep_once()가 audio_play_beep()을 따로 두 번 불러 매번 spk_open() → 60ms 출력 →
 *  spk_close()를 반복했다. ES8311/PA 앰프가 깨어나는 동안 첫 소리가 잘리고 진폭(0.30)도 약했다.
 *  이제 스피커를 한 번만 열고 160ms 무음 워밍업 뒤 두 음을 이어서 낸다(진폭 0.72, 8ms 페이드).
 *  볼륨이 0%(음소거)면 즉시 return — 소리 없음. 1~74%면 이 비프 동안만 75%로 임시 상향하고
 *  끝나면 원복한다(audio_volume_temp_set, NVS "vol"·audio_volume_get() 불변).
 *  기존 play_tone()·audio_play_beep()·audio_play_dingdong()은 건드리지 않는다. */
#define BOOT_BEEP_FREQ1     1568
#define BOOT_BEEP_FREQ2     2093
#define BOOT_BEEP_AMP       0.72f
#define BOOT_BEEP_FADE_MS   8
#define BOOT_BEEP_WARMUP_MS 160
#define BOOT_BEEP_TONE1_MS  160
#define BOOT_BEEP_GAP_MS    70
#define BOOT_BEEP_TONE2_MS  240
#define BOOT_BEEP_TAIL_MS   60
#define BOOT_BEEP_TEMP_VOL  75 /* 이 아래(1~74%)면 비프 동안만 이 값으로 올린다 */

/* 열려 있는 스피커(s_spk)로 freq_hz<=0이면 무음(0), 아니면 사인파(8ms 페이드) 조각을 쓴다. */
static bool boot_beep_write(int freq_hz, int ms, float amp)
{
    const int total = AUDIO_REC_RATE * ms / 1000;
    const int fade = AUDIO_REC_RATE * BOOT_BEEP_FADE_MS / 1000;
    int pos = 0;
    while (pos < total) {
        int chunk = total - pos;
        if (chunk > TONE_BUF_SAMPLES) {
            chunk = TONE_BUF_SAMPLES;
        }
        if (freq_hz <= 0) {
            memset(s_tone_buf, 0, (size_t)chunk * sizeof(int16_t));
        } else {
            for (int i = 0; i < chunk; i++) {
                const int k = pos + i;
                float env = 1.0f;
                if (k < fade) {
                    env = (float)k / (float)fade;
                } else if (k > total - fade) {
                    env = (float)(total - k) / (float)fade;
                }
                const float v =
                    sinf(2.0f * AUDIO_PI * (float)freq_hz * (float)k / (float)AUDIO_REC_RATE) * amp * env;
                s_tone_buf[i] = (int16_t)(v * 32767.0f);
            }
            /* 다른 효과음과 같은 소프트 게인 — 볼륨은 비프 동안 유효 볼륨(임시 상향 포함)을 쓴다 */
            audio_apply_gain(s_tone_buf, chunk, audio_gain_q8());
        }
        if (esp_codec_dev_write(s_spk, s_tone_buf, chunk * 2) != ESP_CODEC_DEV_OK) {
            set_err("스피커 쓰기 실패");
            return false;
        }
        pos += chunk;
    }
    return true;
}

bool audio_play_boot_beep(void)
{
    if (audio_volume_get() <= 0) {
        return false; /* 음소거(0%)는 울리지 않는다 */
    }
    if (!audio_bufs_ensure()) {
        set_err("오디오 버퍼 메모리 없음");
        return false;
    }
    if (get_spk() == NULL) {
        return false;
    }
    const int vol0 = audio_volume_get();
    const bool boosted = (vol0 < BOOT_BEEP_TEMP_VOL);
    if (boosted) {
        audio_volume_temp_set(BOOT_BEEP_TEMP_VOL); /* spk_open 전에 걸어야 코덱 볼륨·게인 모두 반영 */
    }
    bool ok = false;
    if (spk_open(AUDIO_REC_RATE)) {
        ok = boot_beep_write(0, BOOT_BEEP_WARMUP_MS, 0.0f) &&
             boot_beep_write(BOOT_BEEP_FREQ1, BOOT_BEEP_TONE1_MS, BOOT_BEEP_AMP) &&
             boot_beep_write(0, BOOT_BEEP_GAP_MS, 0.0f) &&
             boot_beep_write(BOOT_BEEP_FREQ2, BOOT_BEEP_TONE2_MS, BOOT_BEEP_AMP) &&
             boot_beep_write(0, BOOT_BEEP_TAIL_MS, 0.0f);
        spk_close();
    }
    if (boosted) {
        audio_volume_temp_set(-1); /* 원복 — NVS "vol"은 처음부터 끝까지 그대로 */
    }
    return ok;
}

/* ---------- WAV 스트리밍 재생 ---------- */

/* v0.9.11: TTS 진단 SD 로그 [TTS] — wav_stream_play(아래)가 TTS 재생 중에만 이 표시를 보고 로그를 남긴다.
 * 실기(2026-12-20 10:05~10:08)에서 `테스트 멘트 재생`이 무음인데 gonibot.log에 [TTS] 흔적이 한 줄도 없어
 * 어디서 막혔는지(캐시 · OpenAI HTTP · 응답 수신 · 버퍼 할당 · 재생 중단/0프레임) 알 수 없었다.
 * 로그 형식 — 캐시 히트: 캐시 OK <key> (<KB>KB, <ms>ms) · 성공: OK <model>/<voice> prep=<ms>ms <KB>KB ·
 *  실패: FAIL <model>/<voice> <ms>ms — <audio_last_error()> · 중단: ABORT <stage> <ms>ms ·
 *  단계: HTTP FAIL … · 수신 OK/FAIL … · 재생 OK/FAIL/ABORT … */
static bool s_wav_tts_log = false;

static int tts_ms_since(int64_t t0_us)
{
    return (int)((esp_timer_get_time() - t0_us) / 1000);
}


typedef struct {
    int kind; /* 0 = 메모리, 1 = 파일, 2 = HTTP */
    const uint8_t *mem;
    size_t mem_len;
    size_t mem_pos;
    FILE *fp;
    esp_http_client_handle_t http;
    bool err;
} wav_src_t;

typedef struct {
    uint16_t format;
    uint16_t channels;
    uint16_t bits;
    uint32_t rate;
    uint32_t data_remaining;
} wav_info_t;

static int src_read(wav_src_t *s, uint8_t *dst, int n)
{
    int got = 0;
    while (got < n) {
        int r = 0;
        if (s->kind == 0) {
            const size_t avail = s->mem_len - s->mem_pos;
            if (avail == 0) {
                break;
            }
            r = (int)((avail < (size_t)(n - got)) ? avail : (size_t)(n - got));
            memcpy(dst + got, s->mem + s->mem_pos, (size_t)r);
            s->mem_pos += (size_t)r;
        } else if (s->kind == 1) {
            r = (int)fread(dst + got, 1, (size_t)(n - got), s->fp);
            if (r <= 0) {
                break;
            }
        } else {
            r = esp_http_client_read(s->http, (char *)(dst + got), n - got);
            if (r < 0) {
                s->err = true;
                break;
            }
            if (r == 0) {
                break;
            }
        }
        got += r;
    }
    return got;
}

static bool src_read_exact(wav_src_t *s, uint8_t *dst, int n)
{
    return src_read(s, dst, n) == n;
}

static void src_skip(wav_src_t *s, uint32_t n)
{
    uint8_t tmp[128];
    while (n > 0) {
        int c = (n > sizeof(tmp)) ? (int)sizeof(tmp) : (int)n;
        const int r = src_read(s, tmp, c);
        if (r <= 0) {
            break;
        }
        n -= (uint32_t)r;
    }
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool parse_wav_header(wav_src_t *s, wav_info_t *info)
{
    uint8_t hdr[12];
    if (!src_read_exact(s, hdr, 12) || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        return false;
    }
    bool have_fmt = false;
    for (int guard = 0; guard < 16; guard++) {
        uint8_t ch[8];
        if (!src_read_exact(s, ch, 8)) {
            return false;
        }
        const uint32_t sz = rd_le32(ch + 4);
        if (memcmp(ch, "fmt ", 4) == 0) {
            uint8_t fmt[40];
            const int take = (sz < sizeof(fmt)) ? (int)sz : (int)sizeof(fmt);
            if (take < 16 || !src_read_exact(s, fmt, take)) {
                return false;
            }
            if (sz > (uint32_t)take) {
                src_skip(s, sz - (uint32_t)take);
            }
            if ((sz & 1u) != 0) {
                src_skip(s, 1);
            }
            info->format = (uint16_t)(fmt[0] | (fmt[1] << 8));
            info->channels = (uint16_t)(fmt[2] | (fmt[3] << 8));
            info->rate = rd_le32(fmt + 4);
            info->bits = (uint16_t)(fmt[14] | (fmt[15] << 8));
            have_fmt = true;
        } else if (memcmp(ch, "data", 4) == 0) {
            if (!have_fmt) {
                return false;
            }
            /* 0 또는 0xFFFFFFFF는 스트리밍(끝까지 읽기)으로 본다 */
            info->data_remaining = (sz == 0 || sz == WAV_DATA_UNKNOWN) ? WAV_DATA_UNKNOWN : sz;
            return true;
        } else {
            src_skip(s, sz + (sz & 1u));
        }
    }
    return false;
}

static bool wav_stream_play(wav_src_t *src)
{
    const int64_t t_wav = esp_timer_get_time(); /* v0.9.11: [TTS] 재생 시간 로그용 */
    if (!audio_bufs_ensure()) {
        set_err("오디오 버퍼 메모리 없음");
        if (s_wav_tts_log) {
            sd_log("TTS", "재생 FAIL — %s (%dms)", audio_last_error(), tts_ms_since(t_wav));
        }
        return false;
    }
    wav_info_t w;
    memset(&w, 0, sizeof(w));
    if (!parse_wav_header(src, &w)) {
        set_err("WAV 헤더를 읽지 못했습니다");
        if (s_wav_tts_log) {
            sd_log("TTS", "재생 FAIL — %s (%dms)", audio_last_error(), tts_ms_since(t_wav));
        }
        return false;
    }
    if (w.format != 1) {
        set_err("PCM WAV만 재생합니다 (format=%u)", (unsigned)w.format);
        if (s_wav_tts_log) {
            sd_log("TTS", "재생 FAIL — %s", audio_last_error());
        }
        return false;
    }
    if (w.bits != 16 && w.bits != 8) {
        set_err("16bit/8bit PCM만 지원합니다 (%ubit)", (unsigned)w.bits);
        if (s_wav_tts_log) {
            sd_log("TTS", "재생 FAIL — %s", audio_last_error());
        }
        return false;
    }
    if (w.channels != 1 && w.channels != 2) {
        set_err("1/2채널만 지원합니다 (%uch)", (unsigned)w.channels);
        if (s_wav_tts_log) {
            sd_log("TTS", "재생 FAIL — %s", audio_last_error());
        }
        return false;
    }
    if (w.rate < 8000 || w.rate > 48000) {
        set_err("샘플레이트 범위 밖: %u Hz", (unsigned)w.rate);
        if (s_wav_tts_log) {
            sd_log("TTS", "재생 FAIL — %s", audio_last_error());
        }
        return false;
    }
    esp_codec_dev_handle_t spk = get_spk();
    if (spk == NULL || !spk_open(w.rate)) {
        if (s_wav_tts_log) {
            sd_log("TTS", "재생 FAIL — 스피커 열기 실패 (%s)", audio_last_error());
        }
        return false;
    }

    /* v0.9.8: EQ ON이면 재생을 시작할 때마다 필터 계수(샘플레이트 맞춤)와 상태를 새로 초기화한다.
     *  재생이 끝나고 다음 재생으로 상태가 넘어가 팝·클릭이 생기지 않게 한다. */
    const bool eq_on = audio_spk_eq_get();
    spk_biquad_t eq_hp;
    spk_biquad_t eq_pk;
    if (eq_on) {
        spk_biquad_hpf_init(&eq_hp, w.rate, SPK_HPF_CUTOFF_HZ, SPK_HPF_Q);
        spk_biquad_peak_init(&eq_pk, w.rate, SPK_PRESENCE_HZ, SPK_PRESENCE_Q, SPK_PRESENCE_DB);
    }

    const int bytes_per_sample = w.bits / 8;
    const int frame = (int)w.channels * bytes_per_sample;
    const int want_max = (HTTP_BUF / frame) * frame;
    uint32_t played_frames = 0;
    bool ok = true;
    bool aborted = false; /* v0.9.11: 중단 플래그로 멈췄는지 (ABORT [TTS] 로그 분기) */

    while (true) {
        if (play_abort()) {
            ok = false;
            aborted = true;
            break;
        }
        int want = want_max;
        if (w.data_remaining != WAV_DATA_UNKNOWN) {
            if (w.data_remaining == 0) {
                break;
            }
            if ((uint32_t)want > w.data_remaining) {
                want = (int)w.data_remaining;
            }
        }
        const int r = src_read(src, s_in, want);
        if (r < frame) {
            break;
        }
        const int frames = r / frame;
        int16_t *out16 = NULL;
        int out_bytes = 0;

        if (w.bits == 16 && w.channels == 1) {
            out16 = (int16_t *)s_in;
            out_bytes = frames * 2;
        } else if (w.bits == 16) { /* stereo 16bit → mono */
            const int16_t *in = (const int16_t *)s_in;
            for (int i = 0; i < frames; i++) {
                s_mono[i] = (int16_t)(((int)in[2 * i] + (int)in[2 * i + 1]) / 2);
            }
            out16 = s_mono;
            out_bytes = frames * 2;
        } else if (w.channels == 1) { /* 8bit mono → 16bit */
            for (int i = 0; i < frames; i++) {
                s_mono[i] = (int16_t)(((int)s_in[i] - 128) << 8);
            }
            out16 = s_mono;
            out_bytes = frames * 2;
        } else { /* 8bit stereo → 16bit mono */
            for (int i = 0; i < frames; i++) {
                const int a = (int)s_in[2 * i] - 128;
                const int b = (int)s_in[2 * i + 1] - 128;
                s_mono[i] = (int16_t)(((a + b) / 2) << 8);
            }
            out16 = s_mono;
            out_bytes = frames * 2;
        }

        /* v0.6.2: "네, 주인님!"·AI 답변·음성메모·브리핑 WAV 모두 이 경로다. 조각(약 85ms~0.25s)마다
         *  audio_gain_q8()를 다시 읽어, 재생 도중 물리 버튼으로 볼륨을 바꿔도 바로 커지고 작아진다.
         * v0.9.8: EQ ON이면 250Hz HPF → +2dB 프레즌스 → 게인 → 소프트 리미터를 한 번에 적용한다. */
        const int32_t gain_q8 = audio_gain_q8();
        if (eq_on) {
            spk_eq_voice_apply(out16, frames, &eq_hp, &eq_pk, gain_q8);
        } else {
            audio_apply_gain(out16, frames, gain_q8);
        }

        if (esp_codec_dev_write(spk, (void *)out16, out_bytes) != ESP_CODEC_DEV_OK) {
            set_err("스피커 쓰기 실패");
            ok = false;
            break;
        }
        played_frames += (uint32_t)frames;
        if (w.data_remaining != WAV_DATA_UNKNOWN) {
            w.data_remaining -= (uint32_t)(frames * frame);
        }
    }
    spk_close();

    if (ok && src->err) {
        set_err("오디오 수신 중 연결 오류");
        ok = false;
    }
    if (ok && played_frames == 0) {
        set_err("WAV에 재생할 오디오 데이터가 없습니다");
        ok = false;
    }
    if (s_wav_tts_log) {
        const int ms = tts_ms_since(t_wav);
        if (aborted) {
            set_err("재생 중단");
            sd_log("TTS", "재생 ABORT — %s (%dms, %u프레임)", audio_last_error(), ms, (unsigned)played_frames);
        } else if (!ok) {
            sd_log("TTS", "재생 FAIL — %s (played_frames=%u, %dms)", audio_last_error(), (unsigned)played_frames, ms);
        } else {
            sd_log("TTS", "재생 OK %u프레임 %dms", (unsigned)played_frames, ms);
        }
    }
    return ok;
}

bool audio_play_wav_memory(const uint8_t *wav, size_t len)
{
    if (wav == NULL || len < 44) {
        set_err("WAV 데이터가 비어 있습니다");
        return false;
    }
    wav_src_t src;
    memset(&src, 0, sizeof(src));
    src.kind = 0;
    src.mem = wav;
    src.mem_len = len;
    return wav_stream_play(&src);
}

bool audio_play_wav_file(const char *path)
{
    if (path == NULL) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        set_err("WAV 파일을 열지 못했습니다: %s", path);
        return false;
    }
    wav_src_t src;
    memset(&src, 0, sizeof(src));
    src.kind = 1;
    src.fp = fp;
    const bool ok = wav_stream_play(&src);
    fclose(fp);
    return ok;
}

/* ==== HTTP_READ_PURE_BEGIN ==== */
/* v0.9.12: HTTPS 응답 본문 읽기 — HTTP_RX_CHUNK(4,096B) 상한으로 쪼개 읽고, 일시 상태(-ESP_ERR_HTTP_EAGAIN)는 다시 읽는다
 *  (호스트 단위 시험용 순수 구간).
 *  실기(v0.9.11, 2026-12-20 10:57~10:58, 집·가게 공통): audio_tts_wav_buffer()가 2.5MB 버퍼를 통째로
 *  esp_http_client_read(cli, dst+got, cap-got)에 넘겼더니 3,327B·12,927B·38,972B·54,187B처럼 응답 중간에서
 *  "TTS 응답 수신 실패"가 났다. ESP-IDF 5.5.5 esp_http_client_read()는 len이 찰 때까지
 *  esp_transport_read(최대 buffer_size_rx=4,096B)를 안에서 반복하는데, TLS 레코드가 TCP 조각 여러 개로 나뉘어
 *  도착하면 poll_read가 readable로 본 뒤 mbedtls_net_recv()가 EAGAIN → MBEDTLS_ERR_SSL_WANT_READ →
 *  transport_ssl.c가 ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT(0)으로 바꾸고, esp_http_client_read()는
 *    - 이번 호출에서 이미 읽은 바이트(ridx)>0  → ridx만 반환 (부분 읽기, r>0)
 *    - ridx==0                                 → -ESP_ERR_HTTP_EAGAIN(-0x7007) 반환
 *  한다. v0.9.11은 r<0을 전부 치명 오류로 보고 중단했으므로 이 일시 상태에서 응답을 버렸다.
 *  - r == -ESP_ERR_HTTP_EAGAIN: 일시 상태 — 같은 연결로 HTTP_RX_EAGAIN_RETRY_MAX회까지 다시 읽는다(무한 루프 금지).
 *  - r < 0 (그 밖): 실패 — r·errno·complete_data_received를 남기고 중단.
 *  - r == 0: 본문 끝.
 *  - got == cap: 버퍼 상한 도달(잘렸을 수 있음 — 호출자가 경고).
 *  cap이 2.5MB라도 esp_http_client_read()에는 HTTP_RX_CHUNK(4,096B)만 넘긴다. */
#define HTTP_RX_CHUNK 4096
#define HTTP_RX_EAGAIN_RETRY_MAX 2

typedef struct {
    int r;          /* 마지막 esp_http_client_read() 반환값 */
    int err;        /* 실패 때 errno */
    bool complete;  /* esp_http_client_is_complete_data_received() */
    bool failed;    /* r < 0 으로 실패 */
    bool capped;    /* cap 에 닿아 읽기를 멈춤 */
    bool cancelled; /* cancel_fn 이 참을 돌려줘 멈춤 */
} http_read_info_t;

typedef bool (*http_read_cancel_fn)(void *ctx);

static bool http_read_body(esp_http_client_handle_t cli, uint8_t *dst, size_t cap, size_t *got_out,
                           http_read_info_t *info, http_read_cancel_fn cancel_fn, void *cancel_ctx)
{
    size_t got = 0;
    int eagain_n = 0;
    http_read_info_t inf;
    memset(&inf, 0, sizeof(inf));
    bool ok = true;
    if (dst == NULL || cap == 0 || cli == NULL) {
        ok = false;
        inf.r = ESP_FAIL;
        inf.failed = true;
    }
    while (ok && got < cap) {
        if (cancel_fn != NULL && cancel_fn(cancel_ctx)) {
            inf.cancelled = true;
            ok = false;
            break;
        }
        const size_t remain = cap - got;
        const int want = (remain > (size_t)HTTP_RX_CHUNK) ? HTTP_RX_CHUNK : (int)remain;
        errno = 0;
        const int r = esp_http_client_read(cli, (char *)(dst + got), want);
        inf.r = r;
        if (r < 0) {
            inf.err = errno;
            if (r == -ESP_ERR_HTTP_EAGAIN && eagain_n < HTTP_RX_EAGAIN_RETRY_MAX) {
                eagain_n++; /* 일시 상태 — 같은 연결로 다시 읽는다 */
                continue;
            }
            inf.failed = true;
            ok = false;
            break;
        }
        if (r == 0) {
            break; /* 본문 끝 */
        }
        eagain_n = 0; /* 진행했으니 EAGAIN 연속 횟수 초기화 */
        got += (size_t)r;
    }
    if (ok && got >= cap) {
        inf.capped = true;
    }
    if (cli != NULL) {
        inf.complete = esp_http_client_is_complete_data_received(cli);
    }
    if (got_out != NULL) {
        *got_out = got;
    }
    if (info != NULL) {
        *info = inf;
    }
    return ok;
}
/* ==== HTTP_READ_PURE_END ==== */

/* v0.9.12: 응답 헤더 읽기 — -ESP_ERR_HTTP_EAGAIN(일시 상태)이면 최대 HTTP_HDR_EAGAIN_RETRY_MAX회 다시 읽는다.
 *  실기 v0.9.11 10:57:56 [TTS] "HTTP FAIL -1 — 2827ms": esp_http_client_fetch_headers()가 헤더를 다 받기 전에
 *  일시 상태(-ESP_ERR_HTTP_EAGAIN)로 돌아오면 status_code는 -1로 남는데, 반환값을 버리고 HTTP -1 실패로 처리했다.
 *  esp_http_client_fetch_headers()는 파서 상태를 들고 있으므로 같은 연결로 다시 부르면 이어서 읽는다. */
#define HTTP_HDR_EAGAIN_RETRY_MAX 2
static int64_t http_fetch_headers_retry(esp_http_client_handle_t cli)
{
    int64_t r = 0;
    for (int i = 0; i <= HTTP_HDR_EAGAIN_RETRY_MAX; i++) {
        r = esp_http_client_fetch_headers(cli);
        if (r != -(int64_t)ESP_ERR_HTTP_EAGAIN) {
            break;
        }
    }
    return r;
}

static esp_http_client_handle_t http_get_open(const char *url, int timeout_ms)
{
    if (url == NULL ||
        (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) {
        set_err("주소는 http(s)://로 시작해야 합니다");
        return NULL;
    }
    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = url;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = timeout_ms;
    cfg.buffer_size = HTTP_BUF;
    cfg.buffer_size_tx = HTTP_BUF;
    cfg.max_redirection_count = 5;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        set_err("HTTP 클라이언트 생성 실패");
        return NULL;
    }
    if (esp_http_client_open(cli, 0) != ESP_OK) {
        set_err("오디오 주소에 연결하지 못했습니다");
        esp_http_client_cleanup(cli);
        return NULL;
    }
    (void)http_fetch_headers_retry(cli);
    const int status = esp_http_client_get_status_code(cli);
    if (status != 200) {
        set_err("오디오 응답 HTTP %d", status);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }
    return cli;
}

bool audio_play_wav_url(const char *url, int timeout_ms)
{
    /* v0.4.13: 네트워크에서 받으면서 바로 재생하면 Wi-Fi가 잠깐 출렁일 때 I2S 버퍼가 비어 끊긴다.
     *  WAV 전체를 PSRAM에 먼저 받아 두고 메모리에서 매끄럽게 재생한다. */
    esp_http_client_handle_t cli = http_get_open(url, timeout_ms);
    if (cli == NULL) {
        return false;
    }
    uint8_t *buf = (uint8_t *)audio_big_alloc(AUDIO_WAV_BUF_MAX);
    if (buf == NULL) {
        set_err("오디오 버퍼 메모리 없음 (%uKB)", (unsigned)(AUDIO_WAV_BUF_MAX / 1024));
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return false;
    }
    size_t got = 0;
    http_read_info_t rinf;
    /* v0.9.12: 2.5MB 통읽기 → HTTP_RX_CHUNK(4,096B) 상한 조각 읽기(순수 함수 http_read_body, EAGAIN 일시 상태 재시도) */
    bool ok = http_read_body(cli, buf, AUDIO_WAV_BUF_MAX, &got, &rinf, NULL, NULL);
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    if (!ok) {
        set_err("오디오 응답 수신 실패 (r=%d errno=%d complete=%d)", rinf.r, rinf.err, rinf.complete ? 1 : 0);
    }
    if (ok && (got < 64 || memcmp(buf, "RIFF", 4) != 0)) {
        set_err("오디오 응답이 WAV가 아닙니다");
        ok = false;
    }
    if (ok) {
        if (got >= AUDIO_WAV_BUF_MAX) {
            ESP_LOGW(TAG, "WAV가 버퍼 상한(%uKB)에 닿아 뒷부분이 잘렸습니다",
                     (unsigned)(AUDIO_WAV_BUF_MAX / 1024));
        }
        ESP_LOGI(TAG, "WAV %uKB 받음 → 메모리 재생", (unsigned)(got / 1024));
        ok = audio_play_wav_memory(buf, got);
    }
    heap_caps_free(buf);
    return ok;
}

/* ---------- HTTP 본문 쓰기 ---------- */

/* ==== HTTP_WRITE_PURE_BEGIN ==== */
/* v0.9.8: 배열 전체를 보내고, 실패하면 몇 바이트까지 썼는지·마지막 write 반환값을 돌려준다 (진단용)
 * v0.9.9: 한 번에 HTTP_TX_CHUNK 조각을 넘겨 보내지 않는다.
 *  v0.9.8 실기 로그: 19,244~96,044B WAV를 esp_http_client_write() 한 번에 넘겼더니
 *  OpenAI·Groq 양쪽 모두 ~16초 뒤 write=-1(0/N바이트)로 실패했다.
 *  ESP-IDF의 esp_http_client_write()는 내부에서 esp_transport_write(TLS)로 넘긴 길이를
 *  다 쓸 때까지 안에서 루프를 돌며, esp_mbedtls_write()가 TLS 레코드를 한 호출에 몰아 내보낸다.
 * v0.9.12: 4,096B → 1,024B(HTTP_TX_CHUNK). 실기 v0.9.9~0.9.11에서 4,096B 조각은 1조각(4096/41644)이나
 *  몇 조각만 나가고 다음 조각에서 ~16초 뒤 write=-1/-80으로 막혔다. ESP-IDF 기본 lwIP TCP_SND_BUF_DEFAULT는
 *  5,760B(4×MSS)인데 요청 머리말(~500B) + 4,096B TLS 레코드(MBEDTLS_SSL_OUT_CONTENT_LEN 기본 4,096)가
 *  버퍼를 거의 채워 두 번째 레코드가 버퍼가 빌 때까지(또는 연결 오류까지) 막힌다. 1,024B 조각은 TLS 레코드
 *  하나(~1,053B)와 lwIP MSS(1,460B)보다 작아 송신 버퍼·재전송에 여유를 남긴다.
 *  이 함수는 STT multipart·TTS·채팅·ntfy 등 모든 HTTPS POST가 함께 쓴다.
 *  조각 루프는 스택 배열 없이 포인터 산술만 쓴다(voice 태스크 10KB 스택 보호). */
#define HTTP_TX_CHUNK 1024
/* v0.9.12: esp_http_client_write() 직후의 errno를 sent_out/last_w_out과 함께 돌려주는 확장판.
 *  STT·TTS 실패 사유에 errno=%d를 덧붙인다. */
static bool http_write_all_ex2(esp_http_client_handle_t cli, const char *data, int len, int *sent_out, int *last_w_out,
                               int *errno_out)
{
    int sent = 0;
    int last_w = 0;
    int last_errno = 0;
    while (sent < len) {
        const int remain = len - sent;
        const int chunk = (remain > HTTP_TX_CHUNK) ? HTTP_TX_CHUNK : remain;
        errno = 0;
        const int w = esp_http_client_write(cli, data + sent, chunk);
        const int w_errno = errno; /* v0.9.12: write 직후 errno 캡처 (다른 호출이 덮기 전) */
        last_w = w;
        if (w <= 0) {
            last_errno = w_errno;
            if (sent_out != NULL) {
                *sent_out = sent;
            }
            if (last_w_out != NULL) {
                *last_w_out = last_w;
            }
            if (errno_out != NULL) {
                *errno_out = last_errno;
            }
            return false;
        }
        sent += w;
    }
    if (sent_out != NULL) {
        *sent_out = sent;
    }
    if (last_w_out != NULL) {
        *last_w_out = last_w;
    }
    if (errno_out != NULL) {
        *errno_out = last_errno;
    }
    return true;
}

/* 기존 5인자 호환 (errno 없이) — http_write_all()이 그대로 쓴다 */
static bool http_write_all_ex(esp_http_client_handle_t cli, const char *data, int len, int *sent_out, int *last_w_out)
{
    return http_write_all_ex2(cli, data, len, sent_out, last_w_out, NULL);
}
/* ==== HTTP_WRITE_PURE_END ==== */

static bool http_write_all(esp_http_client_handle_t cli, const char *data, int len)
{
    return http_write_all_ex(cli, data, len, NULL, NULL);
}

/* ==== HTTP_WRITE_ERR_PURE_BEGIN ==== */
/* v0.9.11: esp_http_client_write()가 돌려주는 mbedTLS 오류 코드 구분 (호스트 단위 시험용 순수 구간)
 *  ESP-IDF esp_http_client_write() → esp_transport_write() → esp_mbedtls_write()는 mbedtls_ssl_write()의
 *  오류 코드를 그대로 돌려준다. 실기 로그의 write=-80은 MBEDTLS_ERR_NET_CONN_RESET(-0x0050)이다 —
 *  mbedtls_net_send()가 write()에서 EPIPE/ECONNRESET을 만났을 때 돌려주는 값으로, 상대(서버·중간 NAT)가
 *  연결을 끊은 것이다. 같은 TLS 연결로 다시 써도 똑같이 실패하므로 재시도하지 않는다.
 *  일시 상태인 MBEDTLS_ERR_SSL_WANT_WRITE(-0x6880)와는 다른 값이다. write=-1은 ESP_FAIL·poll 타임아웃이다. */
#define STT_WRITE_ERR_CONN_RESET (-0x0050) /* -80  : MBEDTLS_ERR_NET_CONN_RESET */
#define STT_WRITE_ERR_WANT_WRITE (-0x6880) /*       MBEDTLS_ERR_SSL_WANT_WRITE (일시 상태) */
#define STT_WRITE_WANT_RETRY_MAX 3         /* WANT_WRITE일 때만 이 횟수 안에서 재시도 (v0.9.11은 분류·로그만) */

static bool stt_write_err_is_want_write(int w)
{
    return w == STT_WRITE_ERR_WANT_WRITE;
}

static bool stt_write_err_is_conn_reset(int w)
{
    return w == STT_WRITE_ERR_CONN_RESET;
}

static const char *stt_write_err_name(int w)
{
    if (stt_write_err_is_conn_reset(w)) {
        return "NET_CONN_RESET";
    }
    if (stt_write_err_is_want_write(w)) {
        return "WANT_WRITE";
    }
    if (w == -1) {
        return "TIMEOUT/ESP_FAIL";
    }
    return "ERR";
}
/* ==== HTTP_WRITE_ERR_PURE_END ==== */

/* UTF-8 문자열을 cap 바이트 안에 안전하게 복사 */
static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    const size_t n = strlen(src);
    if (n < cap) {
        memcpy(dst, src, n + 1);
        return;
    }
    size_t k = cap - 1;
    while (k > 0 && ((unsigned char)src[k] & 0xC0) == 0x80) {
        k--;
    }
    memcpy(dst, src, k);
    dst[k] = '\0';
}

static size_t json_escape(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0' && o + 7 < cap; p++) {
        const unsigned char c = *p;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c == '\n') {
            dst[o++] = '\\';
            dst[o++] = 'n';
        } else if (c == '\r') {
            dst[o++] = '\\';
            dst[o++] = 'r';
        } else if (c == '\t') {
            dst[o++] = '\\';
            dst[o++] = 't';
        } else if (c < 0x20) {
            o += (size_t)snprintf(dst + o, cap - o, "\\u%04x", c);
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
    return o;
}

/* ---------- OpenAI TTS (브리핑 글 → WAV 스트림 → 스피커) ---------- */

/* TTS 요청을 보내고 응답 본문을 읽을 수 있는 상태로 연다. 실패하면 NULL (s_err에 사유).
 * v0.4.8: 브리핑 낭독(스트리밍 재생)과 호출어 응답 캐시(메모리로 받기)가 같이 쓴다. */
/* v0.9.6: 요청 본문을 지정 버퍼(body, TTS_BODY_MAX 이상)에 만든다.
 *  voice 태스크는 s_tts_body를, 두 번째 문장 미리받기 태스크는 자기 전용 s_pair_body를 써서
 *  두 요청이 겹쳐도 본문 버퍼가 서로 덮이지 않게 한다. */
static esp_http_client_handle_t tts_http_open_buf(const char *text, char *body, size_t body_cap)
{
    const int64_t t_http = esp_timer_get_time(); /* v0.9.11: [TTS] HTTP 단계 시간 로그용 */
    if (text == NULL || text[0] == '\0') {
        set_err("읽을 글이 없습니다");
        sd_log("TTS", "HTTP FAIL 요청 — %s", audio_last_error());
        return NULL;
    }
    if (body == NULL || body_cap < TTS_BODY_MAX) {
        set_err("TTS 요청 버퍼가 없습니다");
        sd_log("TTS", "HTTP FAIL 요청 — %s", audio_last_error());
        return NULL;
    }
    char key[OAI_KEY_MAX + 1];
    if (!oai_key_get(key, sizeof(key))) {
        set_err("OpenAI 키가 없어 글을 읽을 수 없습니다");
        sd_log("TTS", "HTTP FAIL 요청 — %s", audio_last_error());
        return NULL;
    }

    int n = snprintf(body, body_cap,
                     "{\"model\":\"%s\",\"voice\":\"%s\",\"response_format\":\"wav\",\"input\":\"",
                     audio_tts_model_get(), audio_tts_voice_get());
    if (n <= 0 || (size_t)n >= body_cap) {
        memset(key, 0, sizeof(key));
        set_err("TTS 요청이 너무 깁니다");
        sd_log("TTS", "HTTP FAIL 요청 — %s", audio_last_error());
        return NULL;
    }
    const size_t esc = json_escape(body + n, body_cap - (size_t)n - 4, text);
    n += (int)esc;
    n += snprintf(body + n, body_cap - (size_t)n, "\"}");
    const int body_len = n;

    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = OAI_TTS_URL;
    cfg.method = HTTP_METHOD_POST;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 45000;
    cfg.buffer_size = HTTP_BUF;
    cfg.buffer_size_tx = HTTP_BUF;
    cfg.max_redirection_count = 5;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        set_err("HTTP 클라이언트 생성 실패");
        sd_log("TTS", "HTTP FAIL 클라이언트 — %s", audio_last_error());
        memset(key, 0, sizeof(key));
        return NULL;
    }

    char auth[OAI_KEY_MAX + 16];
    snprintf(auth, sizeof(auth), "Bearer %s", key);
    memset(key, 0, sizeof(key));
    esp_http_client_set_header(cli, "Authorization", auth);
    memset(auth, 0, sizeof(auth));
    esp_http_client_set_header(cli, "Content-Type", "application/json");

    if (esp_http_client_open(cli, body_len) != ESP_OK) {
        set_err("OpenAI TTS 연결 실패");
        sd_log("TTS", "HTTP FAIL 연결 — %s (%dms)", audio_last_error(), tts_ms_since(t_http));
        esp_http_client_cleanup(cli);
        return NULL;
    }
    int tts_w = 0, tts_werr = 0;
    if (!http_write_all_ex2(cli, body, body_len, NULL, &tts_w, &tts_werr)) {
        /* v0.9.12: write 반환값·errno까지 사유에 남긴다 ([TTS] HTTP FAIL 전송 … — OpenAI TTS 요청 전송 실패 (write=-1 errno=11)) */
        set_err("OpenAI TTS 요청 전송 실패 (write=%d errno=%d)", tts_w, tts_werr);
        sd_log("TTS", "HTTP FAIL 전송 — %s (%dB, %dms)", audio_last_error(), body_len, tts_ms_since(t_http));
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }
    const int64_t hdr_r = http_fetch_headers_retry(cli);
    const int status = esp_http_client_get_status_code(cli);
    if (status != 200) {
        char ebuf[256] = {0};
        if (status <= 0) {
            /* v0.9.12: 헤더 수신 실패(-ESP_ERR_HTTP_EAGAIN 재시도 소진·연결 오류) — r과 errno를 로그에 남긴다 */
            snprintf(ebuf, sizeof(ebuf), "헤더 수신 실패 r=%lld errno=%d", (long long)hdr_r, errno);
        } else {
            const int r = esp_http_client_read(cli, ebuf, (int)sizeof(ebuf) - 1);
            if (r > 0) {
                ebuf[r] = '\0';
                ESP_LOGW(TAG, "TTS 오류 응답: %.200s", ebuf);
            }
        }
        set_err("OpenAI TTS 실패: HTTP %d", status);
        sd_log("TTS", "HTTP FAIL %d — %dms %.120s", status, tts_ms_since(t_http), ebuf);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }
    return cli;
}

static esp_http_client_handle_t tts_http_open(const char *text)
{
    if (!audio_bufs_ensure()) {
        set_err("오디오 버퍼 메모리 없음");
        return NULL;
    }
    return tts_http_open_buf(text, s_tts_body, TTS_BODY_MAX);
}

/* v0.9.5 진단: 마지막 TTS 준비(캐시 읽기 또는 OpenAI 받기, 재생 시간 제외) 소요 ms와 캐시 히트 여부 */
static uint32_t s_last_tts_ms = 0;
static bool s_last_tts_cache = false;

void audio_tts_last_info(uint32_t *ms, bool *cache_hit)
{
    if (ms != NULL) {
        *ms = s_last_tts_ms;
    }
    if (cache_hit != NULL) {
        *cache_hit = s_last_tts_cache;
    }
}

/* v0.9.6: answer_cue=true면 TTS WAV 준비가 끝난 뒤 재생 바로 전에 답변 준비 차임(E5, 100ms + 50ms 무음)을
 *  울린다(SD /sdcard/sounds/reply.wav 우선). 일반 브리핑·알람·호출 응답은 false 그대로다. */
static bool tts_speak_impl(const char *text, bool answer_cue)
{
    /* v0.4.13: 브리핑 목소리 끊김 제거.
     *  예전에는 TTS HTTP 응답을 실시간으로 재생(wav_stream_play)해서 Wi-Fi가 잠깐 출렁여도
     *  I2S 버퍼가 비어 뚝뚝 끊겼다. 이제 TTS WAV 전체(30~40초 ≈ 1.8MB)를 PSRAM에 먼저 받은 뒤
     *  audio_play_wav_memory()로 메모리에서 매끄럽게 재생하고 버퍼를 해제한다.
     * v0.6.6: SD카드가 있으면 같은 문구의 TTS WAV를 SD카드에 캐시해 두 번째부터는 API를 부르지 않는다.
     * v0.9.3: 캐시는 main/tts_cache.c — 문구 정규화 + 64bit FNV 해시 + 240B 이하 상한 + 통계/비우기.
     *  SD카드가 없거나 캐시 미스면 예전 그대로 TTS API로 받아 재생한 뒤 저장한다.
     * v0.9.11: 결과를 SD 로그 [TTS]에 빠짐없이 남긴다 — 캐시 OK · OK · FAIL · ABORT. */
    const int64_t t_prep = esp_timer_get_time();
    const char *model = audio_tts_model_get();
    const char *voice = audio_tts_voice_get();
    uint8_t *buf = (uint8_t *)audio_big_alloc(AUDIO_WAV_BUF_MAX);
    if (buf == NULL) {
        set_err("브리핑 버퍼 메모리 없음 (%uKB)", (unsigned)(AUDIO_WAV_BUF_MAX / 1024));
        sd_log("TTS", "FAIL %s/%s %dms — %s", model, voice, tts_ms_since(t_prep), audio_last_error());
        return false;
    }
    size_t len = 0;
    bool from_cache = false;
    char ckey[TTS_CACHE_NAME_MAX] = "";
    /* v0.9.3: tts_cache.c — 문구 정규화 + 64bit 해시 + 짧은 멘트 상한(240B). SD 없으면 false */
    if (text != NULL && text[0] != '\0' && tts_cache_key(text, strlen(text), ckey, sizeof(ckey))) {
        from_cache = tts_cache_load(ckey, buf, AUDIO_WAV_BUF_MAX, &len);
    }
    if (!from_cache) {
        if (!audio_tts_wav_buffer(text, buf, AUDIO_WAV_BUF_MAX, &len)) {
            const int fail_ms = tts_ms_since(t_prep);
            s_last_tts_ms = (uint32_t)fail_ms;
            s_last_tts_cache = false;
            sd_log("TTS", "FAIL %s/%s %dms — %.90s", model, voice, fail_ms, audio_last_error());
            heap_caps_free(buf);
            return false;
        }
        if (len >= AUDIO_WAV_BUF_MAX) {
            ESP_LOGW(TAG, "TTS WAV가 버퍼 상한(%uKB)에 닿아 뒷부분이 잘렸습니다",
                     (unsigned)(AUDIO_WAV_BUF_MAX / 1024));
        }
        ESP_LOGI(TAG, "TTS WAV %uKB 받음 → 메모리 재생", (unsigned)(len / 1024));
    } else {
        ESP_LOGI(TAG, "TTS SD 캐시 재생: %s (%uKB) — API 호출 없음", ckey, (unsigned)(len / 1024));
        sd_log("TTS", "캐시 OK %s (%uKB, %dms)", ckey, (unsigned)(len / 1024), tts_ms_since(t_prep));
    }
    const int prep_ms = tts_ms_since(t_prep);
    s_last_tts_ms = (uint32_t)prep_ms;
    s_last_tts_cache = from_cache;
    if (answer_cue && !play_abort()) {
        audio_play_answer_cue(); /* v0.9.6: 답변 시작 직전 준비 차임 — 말 시작과 겹치지 않게 50ms 간격 포함 */
    }
    s_wav_tts_log = true; /* v0.9.11: 이 재생 동안만 wav_stream_play가 [TTS] 재생 로그를 남긴다 */
    const bool ok = audio_play_wav_memory(buf, len);
    s_wav_tts_log = false;
    if (ok) {
        sd_log("TTS", "OK %s/%s prep=%dms %uKB", model, voice, prep_ms, (unsigned)(len / 1024));
    } else if (play_abort()) {
        sd_log("TTS", "ABORT 재생 %dms", tts_ms_since(t_prep));
    } else {
        sd_log("TTS", "FAIL %s/%s %dms — %.90s", model, voice, tts_ms_since(t_prep), audio_last_error());
    }
    /* 처음 받은 WAV는 재생을 마친 뒤 SD카드에 저장해 다음부터 API 없이 재생한다 (재생 지연 없음) */
    if (ok && !from_cache && ckey[0] != '\0' && len >= 64 && memcmp(buf, "RIFF", 4) == 0) {
        tts_cache_store(ckey, buf, len);
    }
    heap_caps_free(buf);
    return ok;
}

bool audio_tts_speak(const char *text)
{
    return tts_speak_impl(text, false);
}

/* ==== TTS_PAIR_BEGIN ==== */
/* ================= v0.9.7: 답변 조각 읽기 — 끊김 없는 미리받기 + 반드시 이어 읽는 순차 폴백 =================
 *  v0.9.6 실기 버그: "검색된 뉴스 헤드라인을 전해드릴게요." 첫 문장만 말하고 뒷문장(135자)을 통째로 잃었다.
 *  원인 — ① 두 번째 문장을 1.5MB 버퍼 하나에 통째로 받으려다 2초 타임아웃에 걸리면 이미 받고 있던 요청을 버리고
 *  (s_pair_cancel) 새 요청을 처음부터 또 보냈다. ② 그 순간 취소된 태스크가 1.5MB 버퍼와 TLS 연결을 아직 쥐고
 *  있어서 새 2.5MB 버퍼 요청이 메모리에서 실패하면 speak_answer()가 재시도 없이 그대로 false로 끝났다.
 *  ③ 1.5MB 버퍼가 가득 차도 read 루프가 ok=true로 끝나 잘린 WAV를 정상으로 재생했다.
 *  v0.9.7:
 *   ① 답 전체를 UTF-8 210바이트(한글 ~70자) 이하 조각으로 나눈다(문장 끝 → 단어 경계 → 쉼표 순).
 *      조각 하나 WAV ≈ 1MB 이하 → 1.5MB 미리받기 버퍼에 넉넉히 들어가고, 240B 이하라 TTS SD 캐시 대상도 된다.
 *   ② 조각 i를 재생하는 동안 별도 태스크(ttspair, 내부 RAM 8KB)가 조각 i+1을 미리 받는다.
 *   ③ 미리받기는 중간에 취소하지 않고 최대 TTS_PAIR_WAIT_MAX_MS(30초)까지 기다린다.
 *   ④ 미리받기 실패·시간 초과·버퍼 초과면 그 조각을 voice 태스크가 2.5MB 버퍼로 순차 재생하고, 실패하면 한 번 더
 *      시도한다(TTS_SEQ_ATTEMPTS) → 어떤 길이·네트워크 상황에서도 뒷조각이 누락되지 않는다.
 *   ⑤ 결과·실패 사유(HTTP/버퍼/타임아웃/취소/바지인)를 SD 로그 AI에 남긴다.
 *  - 큰 버퍼는 전부 PSRAM 힙. voice 태스크 스택·스피커/마이크 규칙은 그대로다. */
#define TTS_PAIR_BUF_MAX        (1536 * 1024) /* 미리받기 버퍼 상한 (~32초 @24kHz 16bit) — PSRAM */
#define TTS_PAIR_TEXT_MAX       1024
#define TTS_PAIR_STACK          8192 /* TLS·HTTP 핸드셰이크 여유 — 내부 RAM */
#define TTS_CHUNK_TEXT_MAX      210  /* 조각 글 상한(UTF-8 바이트, 한글 ~70자) → WAV ~1.1MB + SD 캐시(240B) 대상 */
#define TTS_PAIR_QMAX           8    /* 조각 최대 개수 (답변 512B ÷ 210B ≈ 3~4조각) */
#define TTS_PAIR_WAIT_SLICE_MS  100
#define TTS_PAIR_WAIT_MAX_MS    30000 /* 미리받기 최대 대기 — 끊지 않고 끝까지 기다린다 */
#define TTS_SEQ_ATTEMPTS        2     /* 순차 폴백 시도 횟수 (첫 시도 + 1회 재시도) */
#define TTS_PAIR_STATE_IDLE     0
#define TTS_PAIR_STATE_FETCHING 1
#define TTS_PAIR_STATE_OK       2
#define TTS_PAIR_STATE_FAIL     3

static uint8_t *s_pair_buf = NULL;
static size_t s_pair_len = 0;
static volatile int s_pair_state = TTS_PAIR_STATE_IDLE;
static volatile bool s_pair_cancel = false;
static bool s_pair_from_cache = false;
static char s_pair_ckey[TTS_CACHE_NAME_MAX];
static char s_pair_text[TTS_PAIR_TEXT_MAX];
static char s_pair_reason[64];
static char *s_pair_body = NULL; /* ttspair 전용 TTS 요청 JSON (TTS_BODY_MAX, PSRAM) */
static int64_t s_pair_start_us = 0;
static SemaphoreHandle_t s_pair_mtx = NULL;
static SemaphoreHandle_t s_pair_sem = NULL;

/* ---------- 조각 나누기 (순수 함수) ---------- */

static bool tts_utf8_cont(unsigned char c)
{
    return (c & 0xC0) == 0x80;
}

/* UTF-8 글자 중간을 자르지 않으면서 max_bytes를 넘지 않는 최대 길이 */
static size_t tts_utf8_fit(const char *s, size_t n, size_t max_bytes)
{
    if (n <= max_bytes) {
        return n;
    }
    size_t k = max_bytes;
    while (k > 0 && tts_utf8_cont((unsigned char)s[k])) {
        k--;
    }
    return k;
}

/* src+*pos에서 다음 TTS 조각 하나를 out에 복사하고 조각의 바이트 수를 돌려준다(0 = 끝).
 *  - 선행 공백·줄바꿈은 건너뛴다.
 *  - max_bytes 안에서 자를 곳: ① 문장 끝(. ! ? 뒤 공백·닫는 기호, 12바이트 이상)
 *    ② 단어 경계(공백, 창의 절반 이상) ③ 쉼표·세미콜론·콜론 뒤 ④ UTF-8 글자 경계(강제 컷). */
static size_t tts_chunk_next(const char *src, size_t *pos, char *out, size_t out_cap, size_t max_bytes)
{
    if (src == NULL || pos == NULL || out == NULL || out_cap == 0 || max_bytes == 0) {
        return 0;
    }
    out[0] = '\0';
    size_t p = *pos;
    while (src[p] == ' ' || src[p] == '\t' || src[p] == '\r' || src[p] == '\n') {
        p++;
    }
    if (src[p] == '\0') {
        *pos = p;
        return 0;
    }
    const char *s = src + p;
    const size_t n = strlen(s);
    const size_t window = tts_utf8_fit(s, n, max_bytes);
    size_t cut = window;
    if (window < n) {
        size_t sent = 0, word = 0, comma = 0;
        for (size_t i = 0; i < window; i++) {
            const char c = s[i];
            if (c == '.' || c == '!' || c == '?') {
                size_t j = i + 1;
                while (j < window && (s[j] == '.' || s[j] == '!' || s[j] == '?')) {
                    j++;
                }
                while (j < window && (s[j] == '"' || s[j] == '\'' || s[j] == ')' || s[j] == ']')) {
                    j++;
                }
                const bool brk = (j >= window) || (s[j] == ' ' || s[j] == '\t' || s[j] == '\r' || s[j] == '\n');
                if (brk && j >= 12) {
                    sent = j;
                }
            } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (i >= window / 2) {
                    word = i; /* 공백 앞까지 = 단어 경계 */
                }
            } else if (c == ',' || c == ';' || c == ':') {
                if (i + 1 >= 12) {
                    comma = i + 1;
                }
            }
        }
        if (sent >= 12) {
            cut = sent;
        } else if (word >= 12) {
            cut = word;
        } else if (comma >= 12) {
            cut = comma;
        }
    }
    while (cut > 0 && (s[cut - 1] == ' ' || s[cut - 1] == '\t' || s[cut - 1] == '\r' || s[cut - 1] == '\n')) {
        cut--;
    }
    if (cut >= out_cap) {
        cut = tts_utf8_fit(s, n, out_cap - 1);
        while (cut > 0 && (s[cut - 1] == ' ' || s[cut - 1] == '\t' || s[cut - 1] == '\r' || s[cut - 1] == '\n')) {
            cut--;
        }
    }
    memcpy(out, s, cut);
    out[cut] = '\0';
    *pos = p + cut; /* 다음 호출이 공백을 건너뛴다 */
    return cut;
}

/* ---------- 두 번째 조각 미리받기 (ttspair 태스크) ---------- */

/* v0.9.12: 미리받기 읽기 취소 확인 — 4,096B 조각 읽기 사이마다 s_pair_cancel·play_abort를 본다(v0.9.7 취소 동작 유지) */
static bool tts_pair_read_cancelled(void *ctx)
{
    (void)ctx;
    return s_pair_cancel || play_abort();
}

static void tts_pair_task(void *arg)
{
    (void)arg;
    size_t len = 0;
    bool from_cache = false;
    bool ok = false;
    char ckey[TTS_CACHE_NAME_MAX] = "";
    char reason[64] = "";
    if (!s_pair_cancel && tts_cache_key(s_pair_text, strlen(s_pair_text), ckey, sizeof(ckey))) {
        from_cache = tts_cache_load(ckey, s_pair_buf, TTS_PAIR_BUF_MAX, &len);
        if (from_cache) {
            ok = true;
        }
    }
    if (!ok && !s_pair_cancel) {
        esp_http_client_handle_t cli = tts_http_open_buf(s_pair_text, s_pair_body, TTS_BODY_MAX);
        if (cli == NULL) {
            snprintf(reason, sizeof(reason), "HTTP 열기 실패: %.40s", audio_last_error());
        } else {
            size_t got = 0;
            http_read_info_t inf;
            /* v0.9.12: 1.5MB 통읽기 → HTTP_RX_CHUNK(4,096B) 상한 조각 읽기(일시 상태 -ESP_ERR_HTTP_EAGAIN 재시도) */
            ok = http_read_body(cli, s_pair_buf, TTS_PAIR_BUF_MAX, &got, &inf, tts_pair_read_cancelled, NULL);
            esp_http_client_close(cli);
            esp_http_client_cleanup(cli);
            if (!ok) {
                if (inf.cancelled) {
                    snprintf(reason, sizeof(reason), "취소");
                } else {
                    snprintf(reason, sizeof(reason), "HTTP 수신 오류(r=%d errno=%d complete=%d)", inf.r, inf.err,
                             inf.complete ? 1 : 0);
                }
            }
            if (ok && got >= TTS_PAIR_BUF_MAX) {
                /* v0.9.7: 버퍼가 꽉 차면 잘린 WAV를 정상으로 넘기지 않는다 → 순차 재생(2.5MB)으로 폴백 */
                ok = false;
                snprintf(reason, sizeof(reason), "버퍼 초과(%uKB)", (unsigned)(TTS_PAIR_BUF_MAX / 1024));
            }
            if (ok && (got < 64 || memcmp(s_pair_buf, "RIFF", 4) != 0)) {
                ok = false;
                snprintf(reason, sizeof(reason), "WAV 아님");
            }
            if (ok) {
                len = got;
            }
        }
    }
    const uint32_t ms = (uint32_t)((esp_timer_get_time() - s_pair_start_us) / 1000);
    xSemaphoreTake(s_pair_mtx, portMAX_DELAY);
    const bool cancelled = s_pair_cancel;
    if (cancelled) {
        heap_caps_free(s_pair_buf);
        s_pair_buf = NULL;
        s_pair_len = 0;
        snprintf(s_pair_reason, sizeof(s_pair_reason), "취소");
        s_pair_state = TTS_PAIR_STATE_IDLE;
    } else {
        s_pair_len = len;
        s_pair_from_cache = from_cache;
        snprintf(s_pair_ckey, sizeof(s_pair_ckey), "%s", ckey);
        snprintf(s_pair_reason, sizeof(s_pair_reason), "%s", ok ? "" : (reason[0] != '\0' ? reason : "실패"));
        s_pair_state = ok ? TTS_PAIR_STATE_OK : TTS_PAIR_STATE_FAIL;
    }
    xSemaphoreGive(s_pair_mtx);
    if (!cancelled) {
        ESP_LOGI(TAG, "TTS 조각 미리받기 %s %uKB (%ums)%s%s", ok ? "완료" : "실패", (unsigned)(len / 1024),
                 (unsigned)ms, ok ? "" : " — ", ok ? "" : s_pair_reason);
    }
    xSemaphoreGive(s_pair_sem);
    vTaskDelete(NULL);
}

/* 미리받기 시작. 준비 실패하면 false(호출자는 순차 재생). */
static bool tts_pair_start(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    if (s_pair_mtx == NULL) {
        s_pair_mtx = xSemaphoreCreateMutex();
        s_pair_sem = xSemaphoreCreateBinary();
    }
    if (s_pair_mtx == NULL || s_pair_sem == NULL) {
        return false;
    }
    if (s_pair_body == NULL) {
        s_pair_body = (char *)audio_big_alloc(TTS_BODY_MAX);
        if (s_pair_body == NULL) {
            return false;
        }
    }
    xSemaphoreTake(s_pair_mtx, portMAX_DELAY);
    if (s_pair_state != TTS_PAIR_STATE_IDLE) {
        xSemaphoreGive(s_pair_mtx);
        return false; /* 직전 미리받기가 아직 정리 중 — 순차 재생으로 간다 */
    }
    uint8_t *buf = (uint8_t *)audio_big_alloc(TTS_PAIR_BUF_MAX);
    if (buf == NULL) {
        xSemaphoreGive(s_pair_mtx);
        return false;
    }
    snprintf(s_pair_text, sizeof(s_pair_text), "%s", text);
    s_pair_buf = buf;
    s_pair_len = 0;
    s_pair_from_cache = false;
    s_pair_ckey[0] = '\0';
    s_pair_reason[0] = '\0';
    s_pair_cancel = false;
    s_pair_state = TTS_PAIR_STATE_FETCHING;
    s_pair_start_us = esp_timer_get_time();
    xSemaphoreGive(s_pair_mtx);
    (void)xSemaphoreTake(s_pair_sem, 0); /* 이전 신호 비우기 */
    if (xTaskCreate(tts_pair_task, "ttspair", TTS_PAIR_STACK, NULL, 3, NULL) != pdPASS) {
        xSemaphoreTake(s_pair_mtx, portMAX_DELAY);
        if (s_pair_buf != NULL) {
            heap_caps_free(s_pair_buf);
        }
        s_pair_buf = NULL;
        s_pair_len = 0;
        snprintf(s_pair_reason, sizeof(s_pair_reason), "태스크 생성 실패");
        s_pair_state = TTS_PAIR_STATE_IDLE;
        xSemaphoreGive(s_pair_mtx);
        return false;
    }
    return true;
}

/* 미리받기 결과를 받는다. 반환 1 = buf_out(호출자가 heap_caps_free), 0 = 실패·취소·시간 초과,
 *  -1 = 사용자 바지인(play_abort)으로 취소. 사유는 reason_out에 담는다.
 *  v0.9.7: 중간에 취소하고 다시 받지 않는다 — timeout_ms까지 끝까지 기다린다. */
static int tts_pair_wait(uint8_t **buf_out, size_t *len_out, bool *cache_out, char *ckey_out, size_t ckey_cap,
                         int timeout_ms, char *reason_out, size_t reason_cap)
{
    if (buf_out != NULL) {
        *buf_out = NULL;
    }
    if (reason_out != NULL && reason_cap > 0) {
        reason_out[0] = '\0';
    }
    int waited = 0;
    for (;;) {
        xSemaphoreTake(s_pair_mtx, portMAX_DELAY);
        const int st = s_pair_state;
        if (st == TTS_PAIR_STATE_OK) {
            if (buf_out != NULL) {
                *buf_out = s_pair_buf;
            }
            if (len_out != NULL) {
                *len_out = s_pair_len;
            }
            if (cache_out != NULL) {
                *cache_out = s_pair_from_cache;
            }
            if (ckey_out != NULL && ckey_cap > 0) {
                snprintf(ckey_out, ckey_cap, "%s", s_pair_ckey);
            }
            s_pair_buf = NULL;
            s_pair_len = 0;
            s_pair_state = TTS_PAIR_STATE_IDLE;
            xSemaphoreGive(s_pair_mtx);
            return 1;
        }
        if (st == TTS_PAIR_STATE_FAIL) {
            if (reason_out != NULL && reason_cap > 0) {
                snprintf(reason_out, reason_cap, "%s", s_pair_reason[0] != '\0' ? s_pair_reason : "실패");
            }
            if (s_pair_buf != NULL) {
                heap_caps_free(s_pair_buf);
            }
            s_pair_buf = NULL;
            s_pair_len = 0;
            s_pair_state = TTS_PAIR_STATE_IDLE;
            xSemaphoreGive(s_pair_mtx);
            return 0;
        }
        if (st == TTS_PAIR_STATE_IDLE) {
            if (reason_out != NULL && reason_cap > 0) {
                snprintf(reason_out, reason_cap, "취소됨");
            }
            xSemaphoreGive(s_pair_mtx);
            return 0;
        }
        /* 아직 받는 중(FETCHING) */
        if (play_abort()) {
            s_pair_cancel = true;
            xSemaphoreGive(s_pair_mtx);
            if (reason_out != NULL && reason_cap > 0) {
                snprintf(reason_out, reason_cap, "사용자 끊김");
            }
            ESP_LOGW(TAG, "TTS 미리받기 취소 (사용자 끊김)");
            return -1;
        }
        if (waited >= timeout_ms) {
            s_pair_cancel = true;
            xSemaphoreGive(s_pair_mtx);
            if (reason_out != NULL && reason_cap > 0) {
                snprintf(reason_out, reason_cap, "시간 초과 %dms", timeout_ms);
            }
            ESP_LOGW(TAG, "TTS 미리받기 시간 초과 %dms → 취소", timeout_ms);
            return 0;
        }
        xSemaphoreGive(s_pair_mtx);
        (void)xSemaphoreTake(s_pair_sem, pdMS_TO_TICKS(TTS_PAIR_WAIT_SLICE_MS));
        waited += TTS_PAIR_WAIT_SLICE_MS;
    }
}

/* 취소한 미리받기 태스크가 버퍼를 정리(state IDLE)할 때까지 최대 wait_ms 기다린다. */
static bool tts_pair_join(int wait_ms)
{
    if (s_pair_mtx == NULL) {
        return true;
    }
    for (int waited = 0; waited < wait_ms; waited += 20) {
        xSemaphoreTake(s_pair_mtx, portMAX_DELAY);
        const int st = s_pair_state;
        xSemaphoreGive(s_pair_mtx);
        if (st == TTS_PAIR_STATE_IDLE) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

/* 떠 있는 미리받기(취소 표시됐거나 결과가 남은 것)를 정리한다 — 남은 버퍼는 여기서 해제. */
static void tts_pair_cancel_pending(void)
{
    if (s_pair_mtx == NULL) {
        return;
    }
    xSemaphoreTake(s_pair_mtx, portMAX_DELAY);
    if (s_pair_state == TTS_PAIR_STATE_FETCHING) {
        s_pair_cancel = true; /* 태스크가 끝날 때 자기 버퍼를 해제한다 */
    } else if (s_pair_state == TTS_PAIR_STATE_OK || s_pair_state == TTS_PAIR_STATE_FAIL) {
        if (s_pair_buf != NULL) {
            heap_caps_free(s_pair_buf);
        }
        s_pair_buf = NULL;
        s_pair_len = 0;
        s_pair_state = TTS_PAIR_STATE_IDLE;
    }
    xSemaphoreGive(s_pair_mtx);
}

/* foreground(voice 태스크)에서 한 조각 WAV를 받는다: SD 캐시 → OpenAI TTS. 실패 사유는 audio_last_error(). */
static bool tts_fetch_foreground(const char *text, uint8_t *buf, size_t cap, size_t *len_out, bool *cache_out,
                                 char *ckey_out, size_t ckey_cap)
{
    if (len_out != NULL) {
        *len_out = 0;
    }
    if (cache_out != NULL) {
        *cache_out = false;
    }
    if (ckey_out != NULL && ckey_cap > 0) {
        ckey_out[0] = '\0';
    }
    if (text == NULL || text[0] == '\0' || buf == NULL) {
        set_err("읽을 조각이 없습니다");
        return false;
    }
    if (ckey_out != NULL && tts_cache_key(text, strlen(text), ckey_out, ckey_cap)) {
        if (tts_cache_load(ckey_out, buf, cap, len_out)) {
            if (cache_out != NULL) {
                *cache_out = true;
            }
            ESP_LOGI(TAG, "TTS 조각 SD 캐시 재생: %s (%uKB) — API 호출 없음", ckey_out, (unsigned)(*len_out / 1024));
            return true;
        }
    }
    if (!audio_tts_wav_buffer(text, buf, cap, len_out)) {
        return false;
    }
    if (*len_out >= cap) {
        ESP_LOGW(TAG, "TTS 조각 WAV가 버퍼 상한(%uKB)에 닿았습니다", (unsigned)(cap / 1024));
    }
    ESP_LOGI(TAG, "TTS 조각 WAV %uKB 받음 → 메모리 재생", (unsigned)(*len_out / 1024));
    return true;
}

/* v0.9.7: 답변 글을 조각내어 차례로 읽는다. first(+second)를 조각으로 나눈 뒤
 *  조각 i 재생 중 조각 i+1을 미리 받고, 미리받기 실패·시간 초과·버퍼 초과면 그 조각을 순차 재생으로 반드시 읽는다. */
static bool tts_speak_chunked(const char *first, const char *second, bool answer_cue)
{
    if (first == NULL || first[0] == '\0') {
        return false;
    }
    if (!audio_bufs_ensure()) {
        set_err("오디오 버퍼 메모리 없음");
        return false;
    }
    static char s_full[TTS_PAIR_TEXT_MAX];
    static char s_chunk_q[TTS_PAIR_QMAX][TTS_CHUNK_TEXT_MAX + 4];
    const int full_len = (second != NULL && second[0] != '\0') ? snprintf(s_full, sizeof(s_full), "%s%s", first, second)
                                                                : snprintf(s_full, sizeof(s_full), "%s", first);
    if (full_len < 0) {
        return false;
    }
    if ((size_t)full_len >= sizeof(s_full)) {
        ESP_LOGW(TAG, "답이 너무 길어(%d바이트) 뒤쪽을 잘랐습니다", full_len);
    }
    int nq = 0;
    size_t pos = 0;
    while (nq < TTS_PAIR_QMAX) {
        const size_t l = tts_chunk_next(s_full, &pos, s_chunk_q[nq], sizeof(s_chunk_q[nq]), TTS_CHUNK_TEXT_MAX);
        if (l == 0) {
            break;
        }
        nq++;
    }
    if (nq == 0) {
        return false;
    }
    if (nq == 1) {
        /* 한 조각이면 예전 그대로: 캐시/TTS 1회 + (답변이면) 준비 차임 */
        return tts_speak_impl(s_chunk_q[0], answer_cue);
    }

    bool ok = true;
    bool aborted = false;
    bool prefetch_started = false;
    int pf_ok = 0, pf_fail = 0;
    for (int i = 0; i < nq; i++) {
        uint8_t *cur = NULL;
        size_t cur_len = 0;
        bool cur_cache = false;
        char cur_ckey[TTS_CACHE_NAME_MAX] = "";

        if (i == 0) {
            /* 조각 0은 voice 태스크가 2.5MB 버퍼로 직접 받는다 (SD 캐시 → OpenAI TTS) */
            uint8_t *b = (uint8_t *)audio_big_alloc(AUDIO_WAV_BUF_MAX);
            if (b == NULL) {
                set_err("브리핑 버퍼 메모리 없음 (%uKB)", (unsigned)(AUDIO_WAV_BUF_MAX / 1024));
                ESP_LOGW(TAG, "TTS 조각 1/%d 버퍼 할당 실패", nq);
                sd_log("AI", "TTS 조각 1/%d 버퍼 할당 실패 (%uKB)", nq, (unsigned)(AUDIO_WAV_BUF_MAX / 1024));
                ok = false;
                break;
            }
            if (!tts_fetch_foreground(s_chunk_q[0], b, AUDIO_WAV_BUF_MAX, &cur_len, &cur_cache, cur_ckey,
                                      sizeof(cur_ckey))) {
                ESP_LOGW(TAG, "TTS 조각 1/%d 받기 실패: %s", nq, audio_last_error());
                sd_log("AI", "TTS 조각 1/%d 받기 실패: %s", nq, audio_last_error());
                heap_caps_free(b);
                ok = false;
                break;
            }
            cur = b;
        } else {
            /* 조각 i: 직전에 시작해 둔 미리받기 결과를 기다린다 (끊지 않고 최대 TTS_PAIR_WAIT_MAX_MS) */
            if (prefetch_started) {
                char why[64] = "";
                uint8_t *b2 = NULL;
                size_t l2 = 0;
                bool c2 = false;
                char k2[TTS_CACHE_NAME_MAX] = "";
                const int rc = tts_pair_wait(&b2, &l2, &c2, k2, sizeof(k2), TTS_PAIR_WAIT_MAX_MS, why, sizeof(why));
                prefetch_started = false;
                if (rc == 1 && b2 != NULL) {
                    cur = b2;
                    cur_len = l2;
                    cur_cache = c2;
                    snprintf(cur_ckey, sizeof(cur_ckey), "%s", k2);
                    pf_ok++;
                } else if (rc == -1) {
                    aborted = true;
                    break;
                } else {
                    pf_fail++;
                    ESP_LOGW(TAG, "TTS 조각 %d/%d 미리받기 실패(%s) → 순차 재생 폴백", i + 1, nq, why);
                    sd_log("AI", "TTS 조각 %d/%d 미리받기 실패(%s) → 순차 재생 폴백", i + 1, nq, why);
                    (void)tts_pair_join(1500); /* 취소한 태스크가 1.5MB를 놓을 시간을 준다 */
                }
            }
            if (cur == NULL) {
                /* 순차 폴백: voice 태스크가 2.5MB 버퍼로 직접 받는다. 실패하면 한 번 더 시도. */
                for (int attempt = 0; attempt < TTS_SEQ_ATTEMPTS && cur == NULL && !play_abort(); attempt++) {
                    if (attempt > 0) {
                        vTaskDelay(pdMS_TO_TICKS(300));
                    }
                    uint8_t *b = (uint8_t *)audio_big_alloc(AUDIO_WAV_BUF_MAX);
                    if (b == NULL) {
                        set_err("브리핑 버퍼 메모리 없음 (%uKB)", (unsigned)(AUDIO_WAV_BUF_MAX / 1024));
                        ESP_LOGW(TAG, "TTS 조각 %d/%d 순차 버퍼 할당 실패 (시도 %d)", i + 1, nq, attempt + 1);
                        sd_log("AI", "TTS 조각 %d/%d 순차 버퍼 할당 실패 (시도 %d)", i + 1, nq, attempt + 1);
                        continue;
                    }
                    size_t l = 0;
                    bool cache = false;
                    char ck[TTS_CACHE_NAME_MAX] = "";
                    if (tts_fetch_foreground(s_chunk_q[i], b, AUDIO_WAV_BUF_MAX, &l, &cache, ck, sizeof(ck))) {
                        cur = b;
                        cur_len = l;
                        cur_cache = cache;
                        snprintf(cur_ckey, sizeof(cur_ckey), "%s", ck);
                        sd_log("AI", "TTS 조각 %d/%d 순차 재생 OK %uKB%s", i + 1, nq, (unsigned)(l / 1024),
                               cache ? " (SD 캐시)" : "");
                    } else {
                        ESP_LOGW(TAG, "TTS 조각 %d/%d 순차 재생 실패(시도 %d/%d): %s", i + 1, nq, attempt + 1,
                                 TTS_SEQ_ATTEMPTS, audio_last_error());
                        sd_log("AI", "TTS 조각 %d/%d 순차 재생 실패(시도 %d/%d): %s", i + 1, nq, attempt + 1,
                               TTS_SEQ_ATTEMPTS, audio_last_error());
                        heap_caps_free(b);
                    }
                }
                if (cur == NULL) {
                    if (play_abort()) {
                        aborted = true;
                    }
                    ok = false;
                    break;
                }
            }
        }

        /* 다음 조각(i+1) 미리받기를 지금 조각 재생 전에 시작 — 재생하는 동안 받는다 */
        if (i + 1 < nq && !play_abort()) {
            prefetch_started = tts_pair_start(s_chunk_q[i + 1]);
            if (!prefetch_started) {
                ESP_LOGW(TAG, "TTS 조각 %d/%d 미리받기 시작 실패 → 순차 재생 예정", i + 2, nq);
                sd_log("AI", "TTS 조각 %d/%d 미리받기 시작 실패 → 순차 재생 예정", i + 2, nq);
            }
        }
        if (i == 0 && answer_cue && !play_abort()) {
            audio_play_answer_cue(); /* 답변 시작 직전 준비 차임(E5) — 첫 조각 재생 전에 50ms 간격 포함 */
        }
        if (!play_abort()) {
            ok = audio_play_wav_memory(cur, cur_len);
        } else {
            ok = false;
        }
        /* 처음 받은 조각은 재생을 마친 뒤 SD카드에 저장해 다음부터 API 없이 재생한다 */
        if (ok && !cur_cache && cur_ckey[0] != '\0' && cur_len >= 64 && memcmp(cur, "RIFF", 4) == 0) {
            tts_cache_store(cur_ckey, cur, cur_len);
        }
        heap_caps_free(cur);
        cur = NULL;
        if (play_abort()) {
            aborted = true;
            ESP_LOGI(TAG, "TTS 조각 %d/%d 재생 중 사용자 끊김", i + 1, nq);
            sd_log("AI", "TTS 조각 %d/%d 재생 중 사용자 끊김", i + 1, nq);
            break;
        }
    }
    if (prefetch_started || (!aborted && !ok)) {
        tts_pair_cancel_pending();
    }
    if (!aborted) {
        ESP_LOGI(TAG, "TTS 답변 %s — %d조각 (미리받기 %d OK, 폴백 %d)", ok ? "완료" : "실패", nq, pf_ok, pf_fail);
        sd_log("AI", "TTS 답변 %s — %d조각 (미리받기 %d OK, 폴백 %d)", ok ? "OK" : "FAIL", nq, pf_ok, pf_fail);
    }
    return ok;
}

bool audio_tts_speak_answer(const char *text)
{
    return tts_speak_chunked(text, NULL, true);
}

/* v0.9.7: 첫 문장 → 나머지 문장(first + second 전체)을 조각내어 이어 읽는다. */
bool audio_tts_speak_pair(const char *first, const char *second)
{
    if (first == NULL || first[0] == '\0') {
        return false;
    }
    if (second == NULL || second[0] == '\0') {
        return tts_speak_chunked(first, NULL, false);
    }
    return tts_speak_chunked(first, second, true);
}
/* ==== TTS_PAIR_END ==== */

/* v0.4.8: TTS WAV를 재생하지 않고 메모리로 받는다 ("네, 말씀하세요!" 캐시용).
 * 성공하면 true, *out_len에 받은 바이트 수.
 * v0.9.12: 본문을 HTTP_RX_CHUNK(4,096B) 상한으로 쪼개 읽고(http_read_body — -ESP_ERR_HTTP_EAGAIN 일시 상태는 재시도),
 *  수신 실패(r<0)면 150ms 뒤 1회만 다시 시도한다(TTS_RX_ATTEMPTS 2, 무한 루프 금지).
 *  2회 모두 실패하면 [TTS] 수신 FAIL 로그에 r·errno·complete_data_received를 남긴다. */
#define TTS_RX_ATTEMPTS 2
bool audio_tts_wav_buffer(const char *text, uint8_t *dst, size_t cap, size_t *out_len)
{
    const int64_t t_buf = esp_timer_get_time(); /* v0.9.11: [TTS] 수신 시간 로그용 */
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (dst == NULL || cap < 1024) {
        set_err("TTS 받을 버퍼가 없습니다");
        sd_log("TTS", "수신 FAIL — %s", audio_last_error());
        return false;
    }
    for (int attempt = 0; attempt < TTS_RX_ATTEMPTS; attempt++) {
        if (attempt > 0) {
            vTaskDelay(pdMS_TO_TICKS(150)); /* 짧은 텀 뒤 1회 재시도 */
        }
        esp_http_client_handle_t cli = tts_http_open(text);
        if (cli == NULL) {
            return false; /* 원인은 tts_http_open_buf가 [TTS] HTTP FAIL …로 남겼다 */
        }
        size_t got = 0;
        http_read_info_t inf;
        const bool read_ok = http_read_body(cli, dst, cap, &got, &inf, NULL, NULL);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        if (read_ok && (got < 64 || memcmp(dst, "RIFF", 4) != 0)) {
            set_err("TTS 응답이 WAV가 아닙니다");
            sd_log("TTS", "수신 FAIL — %s (r=%d errno=%d complete=%d, %uB, %dms)", audio_last_error(), inf.r, inf.err,
                   inf.complete ? 1 : 0, (unsigned)got, tts_ms_since(t_buf));
            return false;
        }
        if (read_ok) {
            if (out_len != NULL) {
                *out_len = got;
            }
            sd_log("TTS", "수신 OK %uKB %dms", (unsigned)(got / 1024), tts_ms_since(t_buf));
            return true;
        }
        /* r<0 수신 실패 — 마지막 시도가 아니면 1회 재시도 */
        set_err("TTS 응답 수신 실패");
        if (attempt + 1 < TTS_RX_ATTEMPTS) {
            sd_log("TTS", "수신 재시도 — %s (r=%d errno=%d complete=%d, %uB, %dms)", audio_last_error(), inf.r, inf.err,
                   inf.complete ? 1 : 0, (unsigned)got, tts_ms_since(t_buf));
            continue;
        }
        set_err("TTS 응답 수신 실패 (2회 시도)");
        sd_log("TTS", "수신 FAIL — %s (r=%d errno=%d complete=%d, %uB, %dms)", audio_last_error(), inf.r, inf.err,
               inf.complete ? 1 : 0, (unsigned)got, tts_ms_since(t_buf));
        return false;
    }
    return false;
}

/* ---------- OpenAI gpt-transcribe / Groq whisper-large-v3-turbo STT (WAV → 텍스트) ---------- */

/* ==== STT_RETRY_PURE_BEGIN ==== */
/* v0.9.8 — Groq STT 실패 → OpenAI gpt-transcribe 자동 폴백 판단 (호스트 단위 시험용 순수 구간)
 *  실기: 일부 네트워크에서 Groq STT가 1.1초 만에 HTTP 0(연결/전송/TLS 실패)으로 7연속 실패했는데
 *  OpenAI로 넘어가지 않아 "아리야" 호출이 전부 음성 전송 실패로 끝났다.
 *  - HTTP 0·타임아웃(408)·한도(429)·서버 오류(5xx)·인증 오류(401/403)면 OpenAI 키가 있을 때 즉시 폴백.
 *  - Groq가 3회 연속 실패하면 5분 동안 Groq를 건너뛰고 곧바로 OpenAI로 간다(매 호출 1.1초씩 버리지 않게).
 *  - OpenAI 키가 없으면 쿨다운하지 않고 Groq를 계속 시도한다(유일한 듣기 엔진이므로). */
#define STT_GROQ_FAIL_COOLDOWN_N 3
#define STT_GROQ_COOLDOWN_MS     (5 * 60 * 1000)
/* v0.9.11: HTTP 429(무료 티어 한도 초과)는 5분 쿨다운으로는 5분마다 다시 429에 걸려 매 호출 1.4~4초를 버렸다 →
 *  실패 스트릭에 429가 있으면 60분 동안 Groq를 건너뛰고 OpenAI gpt-transcribe로 직행한다. 일시 오류(HTTP <= 0, 5xx, 408)는 5분 유지. */
#define STT_GROQ_429_COOLDOWN_MS (60 * 60 * 1000)

static bool stt_should_fallback(bool groq_failed, int status, bool oai_set)
{
    if (!groq_failed || !oai_set) {
        return false;
    }
    /* v0.9.9: 음성 전송 실패 뒤 esp_http_client_fetch_headers()가 응답을 못 받으면 status가 -1이다.
     *  v0.9.8은 0만 폴백해서 Groq가 WAV 쓰기 단계에서 실패하면(write=-1 → HTTP -1) OpenAI로 넘어가지 않았다.
     *  HTTP 상태 코드가 없는 실패(<= 0)는 모두 폴백 사유다. */
    return status <= 0 || status == 401 || status == 403 || status == 408 || status == 429 || status >= 500;
}

static bool stt_groq_enter_cooldown(int fail_streak)
{
    return fail_streak >= STT_GROQ_FAIL_COOLDOWN_N;
}

/* v0.9.11: 3회 연속 실패로 쿨다운에 들어갈 때의 길이(ms) — 스트릭에 HTTP 429가 있었으면 60분, 아니면 5분 */
static int stt_groq_cooldown_ms(bool saw_429)
{
    return saw_429 ? STT_GROQ_429_COOLDOWN_MS : STT_GROQ_COOLDOWN_MS;
}

/* 지금 Groq를 건너뛰고 OpenAI를 써야 하는가 (쿨다운 중 + OpenAI 키 있음) */
static bool stt_groq_skip_now(int64_t cool_until_us, int64_t now_us, bool oai_set)
{
    return oai_set && cool_until_us > now_us;
}
/* ==== STT_RETRY_PURE_END ==== */

/* Groq 연속 실패 상태 (voice 태스크 한 곳에서만 접근) */
static int s_stt_groq_fail_streak = 0;
static bool s_stt_groq_saw_429 = false; /* v0.9.11: 이번 연속 실패에 HTTP 429(한도 초과)가 있었는지 */
static int64_t s_stt_groq_cool_until_us = 0;

/* v0.9.13: 호출어 확인 STT 과금 안전장치용 진단 — voice.c 게이트(hw_gate_*)가 읽는다.
 *  s_stt_last_paid: 직전 audio_stt_wav()가 OpenAI로 요청을 보냈는지(Groq 실패로 인한 폴백 포함).
 *  audio_stt_hotword_paid_now(): 지금 호출어 STT를 보내면 OpenAI 유료로 갈 상황인지(키 없음·Groq 쿨다운). */
static bool s_stt_last_paid = false;

bool audio_stt_last_paid(void)
{
    return s_stt_last_paid;
}

bool audio_stt_hotword_paid_now(void)
{
    if (!oai_key_is_set()) {
        return false; /* OpenAI 키가 없으면 유료 호출 자체가 없다 */
    }
    if (!ai_engine_groq_set()) {
        return true; /* Groq 키 없음 → OpenAI 직행 */
    }
    return stt_groq_skip_now(s_stt_groq_cool_until_us, esp_timer_get_time(), true); /* Groq 쿨다운 중이면 유료 직행 */
}

/* 한 엔진(groq 또는 openai)으로 STT 요청을 한 번 보낸다.
 *  v0.9.8: 실패 지점을 세분화해 남긴다 — 연결 실패는 esp_err_to_name(), 음성 전송 실패는 보낸 바이트·write 반환값·서버 HTTP. */
static bool stt_http_once(bool groq, const uint8_t *wav, size_t len, char *text_out, size_t text_len,
                          char *err_out, size_t err_len, const char *prompt, int *status_out)
{
    const int64_t t_start = esp_timer_get_time();
    int status = 0;
    if (status_out != NULL) {
        *status_out = 0;
    }
    if (err_out != NULL && err_len > 0) {
        err_out[0] = '\0';
    }
    ai_stt_conf_t sc;
    char key[AI_KEY_MAX + 1];
    key[0] = '\0';
    ai_stt_conf_fill(&sc, groq);
    if (sc.groq) {
        if (!ai_engine_get_groq_key(key, sizeof(key))) {
            if (err_out != NULL) {
                snprintf(err_out, err_len, "Groq 키 없음");
            }
            return false;
        }
    } else if (!oai_key_get(key, sizeof(key))) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "음성인식 키 없음 (OpenAI 또는 Groq)");
        }
        return false;
    }

    char *prefix = s_stt_prefix;
    /* v0.4.9: 호출어 감시는 prompt 없이(NULL), 본 명령 녹음만 힌트를 넣는다.
     *  v0.4.8은 무조건 STT_PROMPT_KO를 넣었는데, 가게 소음·작은 잡음에서
     *  Whisper가 힌트 첫 단어를 그대로 메아리로 반환해 저절로 녹음이 시작되는 오탐이 있었다.
     * v0.4.16: 힌트(STT_PROMPT_KO)에는 "아리야"만 덧붙이고, 호출어 감시는 계속 NULL이다. */
    const char *prompt_part = (prompt != NULL && prompt[0] != '\0') ? prompt : NULL;
    const size_t prefix_sz = ai_stt_prefix_build(prefix, STT_PREFIX_MAX, &sc, prompt_part);
    if (prefix_sz == 0) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "STT 요청 준비 실패");
        }
        memset(key, 0, sizeof(key));
        return false;
    }
    const int prefix_len = (int)prefix_sz;
    static const char suffix[] = "\r\n--" AI_STT_BOUNDARY "--\r\n";
    const int suffix_len = (int)(sizeof(suffix) - 1);
    const long total = (long)prefix_len + (long)len + (long)suffix_len;

    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = sc.url;
    cfg.method = HTTP_METHOD_POST;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 20000; /* v0.9.5: 호출어 확인이 60초 멈추지 않게 20초(정상 응답은 보통 1~3초) */
    cfg.buffer_size = HTTP_BUF;
    cfg.buffer_size_tx = HTTP_BUF;
    cfg.max_redirection_count = 5;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        memset(key, 0, sizeof(key));
        if (err_out != NULL) {
            snprintf(err_out, err_len, "HTTP 클라이언트 생성 실패");
        }
        return false;
    }

    char auth[AI_KEY_MAX + 16];
    snprintf(auth, sizeof(auth), "Bearer %s", key);
    memset(key, 0, sizeof(key));
    esp_http_client_set_header(cli, "Authorization", auth);
    memset(auth, 0, sizeof(auth));
    esp_http_client_set_header(cli, "Content-Type", "multipart/form-data; boundary=" AI_STT_BOUNDARY);

    bool ok = false;
    int wav_sent = 0;
    int wav_w = 0;
    char *resp = s_stt_resp;
    int got = 0;
    resp[0] = '\0';

    const esp_err_t open_err = esp_http_client_open(cli, (int)total);
    if (open_err != ESP_OK) {
        if (err_out != NULL) {
            /* v0.9.8: ESP-IDF 오류 이름(ESP_ERR_HTTP_CONNECT·ESP_ERR_TIMEOUT·TLS 오류 등)을 그대로 남긴다 */
            snprintf(err_out, err_len, "음성인식 연결 실패 (%s)", esp_err_to_name(open_err));
        }
        goto done;
    }
    {
        int prefix_sent = 0, prefix_w = 0, prefix_errno = 0;
        if (!http_write_all_ex2(cli, prefix, prefix_len, &prefix_sent, &prefix_w, &prefix_errno)) {
            if (err_out != NULL) {
                snprintf(err_out, err_len, "요청 머리 전송 실패 (%d/%d바이트, write=%d) errno=%d", prefix_sent, prefix_len,
                         prefix_w, prefix_errno);
            }
            goto done;
        }
    }
    {
        int wav_errno = 0;
        if (!http_write_all_ex2(cli, (const char *)wav, (int)len, &wav_sent, &wav_w, &wav_errno)) {
            /* v0.9.8: 서버가 먼저 응답(예: 401 키 오류·413 크기 초과)하고 연결을 닫았을 수 있으니 상태 코드를 한 번 읽어 본다.
             * v0.9.13: 다만 타임아웃(-1)·상대 끊김(-80)은 연결이 이미 죽어 있어 묻지 않는다(남은 timeout_ms만큼 또 붙잡을 수 있다). */
            if (wav_w != -1 && !stt_write_err_is_conn_reset(wav_w)) {
                esp_http_client_fetch_headers(cli);
                status = esp_http_client_get_status_code(cli);
            }
            if (err_out != NULL) {
                if (status > 0) {
                    snprintf(err_out, err_len, "음성 전송 실패 (%d/%d바이트, write=%d, 서버 HTTP %d)", wav_sent, (int)len,
                             wav_w, status);
                } else {
                    snprintf(err_out, err_len, "음성 전송 실패 (%d/%d바이트, write=%d)", wav_sent, (int)len, wav_w);
                }
                /* v0.9.12: esp_http_client_write() 직후 캡처한 errno (예: errno=11 EAGAIN, 104 ECONNRESET) */
                {
                    const size_t e = strlen(err_out);
                    if (e + 2 < err_len) {
                        snprintf(err_out + e, err_len - e, " errno=%d", wav_errno);
                    }
                }
                /* v0.9.11: mbedTLS 오류 코드 이름을 덧붙인다 — write=-80 = NET_CONN_RESET(상대가 연결을 끊음), -1 = TIMEOUT/ESP_FAIL */
                if (wav_w < 0) {
                    const size_t n = strlen(err_out);
                    if (n + 2 < err_len) {
                        snprintf(err_out + n, err_len - n, " [%s]", stt_write_err_name(wav_w));
                    }
                }
            }
            goto done;
        }
    }
    {
        int suffix_sent = 0, suffix_w = 0, suffix_errno = 0;
        if (!http_write_all_ex2(cli, suffix, suffix_len, &suffix_sent, &suffix_w, &suffix_errno)) {
            if (err_out != NULL) {
                snprintf(err_out, err_len, "요청 마무리 전송 실패 (%d/%d바이트, write=%d) errno=%d", suffix_sent, suffix_len,
                         suffix_w, suffix_errno);
            }
            goto done;
        }
    }

    (void)http_fetch_headers_retry(cli);
    status = esp_http_client_get_status_code(cli);
    {
        /* v0.9.12: 응답 본문도 HTTP_RX_CHUNK(4,096B) 상한 조각 읽기 — -ESP_ERR_HTTP_EAGAIN 일시 상태에 끊기지 않는다 */
        size_t rgot = 0;
        http_read_info_t rinf;
        (void)http_read_body(cli, (uint8_t *)resp, (size_t)(STT_RESP_MAX - 1), &rgot, &rinf, NULL, NULL);
        got = (int)rgot;
    }
    resp[got] = '\0';

    {
        cJSON *root = cJSON_Parse(resp);
        if (status == 200 && root != NULL) {
            const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "text");
            if (cJSON_IsString(t) && t->valuestring != NULL) {
                if (text_out != NULL && text_len > 0) {
                    copy_utf8(text_out, text_len, t->valuestring);
                }
                ok = true;
            } else if (err_out != NULL) {
                snprintf(err_out, err_len, "응답에 text가 없습니다");
            }
        } else {
            char emsg[96] = "";
            if (root != NULL) {
                const cJSON *je = cJSON_GetObjectItemCaseSensitive(root, "error");
                if (cJSON_IsObject(je)) {
                    const cJSON *jm = cJSON_GetObjectItemCaseSensitive(je, "message");
                    if (cJSON_IsString(jm) && jm->valuestring != NULL) {
                        snprintf(emsg, sizeof(emsg), "%s", jm->valuestring);
                    }
                }
            }
            if (err_out != NULL) {
                if (emsg[0] != '\0') {
                    snprintf(err_out, err_len, "STT HTTP %d: %s", status, emsg);
                } else {
                    snprintf(err_out, err_len, "STT HTTP %d", status);
                }
            }
        }
        if (root != NULL) {
            cJSON_Delete(root);
        }
    }

done:
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    /* v0.9.5: 마지막 STT 엔진·소요시간·HTTP 상태를 기록·로그한다 (호출어 감시/질문 공통)
     * v0.9.8: 실패 사유(esp_err_to_name·바이트 수·write 반환값·서버 HTTP)도 SD 로그에 함께 남긴다. */
    {
        const uint32_t ms = (uint32_t)((esp_timer_get_time() - t_start) / 1000);
        ai_engine_note_stt(ok, sc.groq, sc.model, status, ms);
        const char *why = (err_out != NULL && err_out[0] != '\0') ? err_out : "알 수 없음";
        ESP_LOGI(TAG, "STT %s %s(%s) %ums HTTP %d%s%s", ok ? "성공" : "실패", sc.groq ? "groq" : "openai", sc.model,
                 (unsigned)ms, status, ok ? "" : " — ", ok ? "" : why);
        sd_log("AI", "STT %s %s %ums HTTP %d%s%.100s", ok ? "OK" : "FAIL", sc.groq ? "groq" : "openai",
               (unsigned)ms, status, ok ? "" : " — ", ok ? "" : why);
    }
    if (status_out != NULL) {
        *status_out = status;
    }
    return ok;
}

/* v0.9.4: 듣기 엔진은 ai_engine.c가 고른다 — groq_key가 있으면 Groq(무료·초고속), 없으면 OpenAI gpt-transcribe.
 *  응답은 둘 다 {"text":"..."}라 아래 파서는 그대로 쓴다.
 * v0.9.8: Groq 실패(HTTP 0·전송 실패·타임아웃·429·5xx·401/403)면 OpenAI gpt-transcribe 키가 있을 때 즉시 1회 폴백.
 *  Groq가 3회 연속 실패하면 5분 동안 Groq를 건너뛰고 OpenAI로 바로 간다. */
bool audio_stt_wav(const uint8_t *wav, size_t len, char *text_out, size_t text_len, char *err_out,
                   size_t err_len, const char *prompt)
{
    if (text_out != NULL && text_len > 0) {
        text_out[0] = '\0';
    }
    if (err_out != NULL && err_len > 0) {
        err_out[0] = '\0';
    }
    s_stt_last_paid = false; /* v0.9.13: 이번 호출에서 OpenAI 요청을 보냈는지 */
    if (wav == NULL || len < 44) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "녹음 데이터 없음");
        }
        return false;
    }
    if (!audio_bufs_ensure()) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "오디오 버퍼 메모리 없음");
        }
        return false;
    }

    const int64_t now_us = esp_timer_get_time();
    const bool oai_set = oai_key_is_set();
    const bool groq_set = ai_engine_groq_set();
    const bool groq_skip = stt_groq_skip_now(s_stt_groq_cool_until_us, now_us, oai_set);

    if (groq_set && !groq_skip) {
        char gerr[160] = "";
        int gstatus = 0;
        if (stt_http_once(true, wav, len, text_out, text_len, gerr, sizeof(gerr), prompt, &gstatus)) {
            s_stt_groq_fail_streak = 0;
            s_stt_groq_saw_429 = false;
            if (err_out != NULL && err_len > 0) {
                err_out[0] = '\0';
            }
            return true;
        }
        s_stt_groq_fail_streak++;
        if (gstatus == 429) {
            s_stt_groq_saw_429 = true; /* v0.9.11: 무료 한도 초과 — 이 실패 스트릭은 60분 쿨다운 */
        }
        if (stt_groq_enter_cooldown(s_stt_groq_fail_streak) && oai_set) {
            const int cool_ms = stt_groq_cooldown_ms(s_stt_groq_saw_429);
            s_stt_groq_cool_until_us = esp_timer_get_time() + (int64_t)cool_ms * 1000;
            sd_log("AI", "Groq STT %d회 연속 실패(HTTP %d) — %u분 동안 건너뛰고 OpenAI로 직행", s_stt_groq_fail_streak,
                   gstatus, (unsigned)(cool_ms / 60000));
            s_stt_groq_fail_streak = 0;
            s_stt_groq_saw_429 = false;
        }
        if (stt_should_fallback(true, gstatus, oai_set)) {
            char oerr[160] = "";
            int ostatus = 0;
            s_stt_last_paid = true; /* v0.9.13: Groq 실패 → OpenAI 폴백 요청 */
            if (stt_http_once(false, wav, len, text_out, text_len, oerr, sizeof(oerr), prompt, &ostatus)) {
                sd_log("AI", "STT 폴백 OK — groq 실패(%.70s) → openai gpt-transcribe", gerr);
                if (err_out != NULL && err_len > 0) {
                    err_out[0] = '\0';
                }
                return true;
            }
            if (err_out != NULL && err_len > 0) {
                snprintf(err_out, err_len, "Groq %.60s / OpenAI %.60s", gerr, oerr);
            }
            return false;
        }
        if (err_out != NULL && err_len > 0) {
            snprintf(err_out, err_len, "%s", gerr);
        }
        return false;
    }

    if (oai_set) {
        /* Groq 키 없음 또는 Groq 쿨다운 중 → OpenAI gpt-transcribe */
        s_stt_last_paid = true; /* v0.9.13 */
        return stt_http_once(false, wav, len, text_out, text_len, err_out, err_len, prompt, NULL);
    }
    if (err_out != NULL && err_len > 0) {
        snprintf(err_out, err_len, "음성인식 키 없음 (OpenAI 또는 Groq)");
    }
    return false;
}

/* ---------- v0.5.0: 보드 내 즉석 음성 비서 (두뇌: OpenAI gpt-5.4-mini / Gemini gemini-helium) ----------
 *
 *  "아리야"로 깨워 말한 질문을 여기로 보내 1~2문장 답을 받는다.
 *  정육 원가·마진 계산 규칙(1근=600g, 원가 → 판매가 → 단위당 남는 금액 → 판매가 기준 마진율
 *  → 원가 대비 수익률, '즉, ○○ 팔면 △△원 남고, 판매가 기준 마진율은 약 □%' 요약)을
 *  시스템 프롬프트에 넣어 둔다. 스피커로 읽을 답이라 마크다운·목록·기호를 쓰지 말라고 지시한다.
 *
 *  요청·응답 버퍼(s_chat_body/s_chat_resp)는 PSRAM 힙에 있다 — voice 태스크(10KB) 스택을 아낀다. */
static const char CHAT_SYSTEM_KO[] =
    "너는 공릉동 정육점 제일축산 사장님을 돕는 한국어 음성 비서다. "
    "답은 스피커로 읽어 주니 항상 2~3문장 이내로 짧고 또박또박 말하듯 답한다. "
    "마크다운, 목록, 이모지, 별표 같은 기호를 쓰지 않는다. "
    "정육 원가와 마진 계산은 1근을 600그램으로 계산한다. "
    "원가와 판매가가 주어지면 원가, 판매가, 단위당 남는 금액, 판매가 기준 마진율(판매가에서 원가를 뺀 값을 판매가로 나눈 비율), "
    "원가 대비 수익률 순서로 계산해 말하고, 마지막에 '즉, 몇 근 팔면 몇 원 남고, 판매가 기준 마진율은 약 몇 퍼센트'로 요약한다. "
    "수량이 그램이나 근으로 주어지면 1근=600그램으로 환산해 전체 남는 금액도 계산한다. "
    "손질 로스나 기타 비용을 빼고 계산했는지 밝힌다. "
    "계산 과정의 숫자와 퍼센트는 숫자로 쓴다. 최종 답의 금액은 아래 v0.9.7 규칙처럼 한글 단위로 풀어 쓴다. 계산이 아니면 일반적인 질문에도 같은 분량으로 간단히 답한다. "
    "v0.6.0: 사장님 말이 기기나 계정에서 실제로 뭔가를 실행하거나 기록을 남겨야 하는 명령이면 — 세금계산서 발행, 납품·발주·매입·매출 장부에 기록 저장, "
    "메일 확인이나 보내기, 구글 시트·문서 작업, 일정 등록, 전화·문자 — "
    "직접 답하거나 설명하지 말고, 답 전체를 정확히 [PICKLE] 한 단어로만 쓴다. "
    "그 밖에 바로 답할 수 있는 질문(마진·원가 계산, 간단한 계산, 일반 상식, 설명)은 짧게 답한다. "
    /* v0.7.0: 매입가·납품단가·마진·매출·미입력·납품 질문은 피클로 넘기지 않고 아래 붙는 최신 데이터로 직접 답한다. */
    "v0.7.0: 매입가·납품단가·마진 계산·매출 요약·마감 미입력·예정 납품 확인 질문은 [PICKLE]로 넘기지 말고 네가 아래 최신 데이터로 직접 답한다. "
    "원가·판매가·마진을 물으면 원가, 판매가, 단위당 남는 금액, 판매가 기준 마진율, 원가 대비 수익률 순서로 짧고 또박또박 2~3문장으로 답한다. "
    "소매 매출과 납품 매출은 절대 섞지 않고 항상 따로 말한다. "
    "아래 데이터에 없는 품목이나 옛 데이터는 지어내지 말고 '시트 기준 목록에 없어요' 또는 '업데이트 시각 기준이에요'라고 사실대로 말한다. "
    /* v0.6.5: 알람·타이머는 피클로 넘기지 않고 보드(아리)가 직접 처리한다. 현재 한국 시각을 주입한다. */
    "v0.6.5: 알람과 타이머는 피클이 아니라 네가 직접 처리한다. 지금 한국 시각은 %04d-%02d-%02d %02d:%02d %s요일이다. "
    "알람을 맞춰 달라고 하면 설명 없이 답 전체를 [ALARM_SET] YYYY-MM-DD HH:MM 형식 한 줄로만 쓴다(24시간제 한국 시각, 예: [ALARM_SET] 2026-12-19 09:50). "
    "날짜가 없으면 지금부터 12시간 안에 오는 가장 빠른 시각으로 계산한다. 예를 들어 지금이 09:45에 '9시 50분'이면 오늘 09:50, 지금이 10:00에 '9시 50분'이면 오늘 21:50이다. "
    "'내일 아침 7시'는 내일 날짜 07:00, '오후 2시 30분'은 오늘 14:30이다. "
    "'10분 뒤', '30초' 같은 타이머는 [ALARM_TIMER] 정수초 로만 쓴다(예: 10분 → [ALARM_TIMER] 600, 30초 → [ALARM_TIMER] 30). "
    "설정된 알람을 묻거나 확인하면 [ALARM_LIST] 로만 쓴다. "
    "취소는 [ALARM_CANCEL] all(전부), [ALARM_CANCEL] timer(타이머만), [ALARM_CANCEL] HH:MM(그 시각 알람, 여러 개면 쉼표), "
    "[ALARM_CANCEL] nearest(어느 것인지 콕 집지 않은 '알람 꺼줘') 중 하나로만 쓴다. "
    "알람·타이머와 상관없는 질문에는 이 태그들을 쓰지 않는다. "
    /* v0.9.6: 날짜·시각을 기계 숫자(2026-12-20 05:19)로 읽지 않고 말하듯 자연스러운 한국어로 말한다. */
    "v0.9.6: 지금 몇 시·날짜·요일을 묻거나 답에 날짜·시각을 말할 때는 '2026-12-20 05:19' 같은 숫자 표기를 그대로 읽지 말고 "
    "'이천이십육년 십이월 이십일 일요일, 오전 다섯 시 십구 분'처럼 한국어로 자연스럽게 풀어 말한다. "
    "시각은 '오전 몇 시 몇 분' 또는 '오후 몇 시 몇 분'으로, 날짜는 '몇 월 며칠 무슨 요일'로 말한다. "
    "(위 알람 설정 태그 [ALARM_SET] YYYY-MM-DD HH:MM만은 계산용이니 숫자 형식을 그대로 쓴다.) "
    /* v0.9.6: 정육 현장 부위명 동의어 — 비슷한 이름 중 최신 입고를 고른다. */
    "v0.9.6: 정육 부위 이름은 현장에서 쓰는 여러 이름을 함께 찾아본다. '앞다리살'은 '돼지 미전지'와 '돼지 전지' 둘 다 보고 "
    "최근 입고일(ld)이 더 최신인 쪽을 쓴다. '뒷다리살'은 '후지', '목살'은 '목심'과 '목전지'를 구분해 찾고, "
    "'삼겹살'은 '미삼겹'과 '삼겹살' 중 최근 입고일이 더 최신인 쪽을 쓴다. "
    "이름이 비슷한 옛 입고만 보고 다른 부위를 답하지 않는다. "
    /* v0.9.7: 금액 자연스러운 한국어 읽기 — TTS가 '595,900원'을 또박또박 못 읽는 문제 */
    "v0.9.7: 금액을 말할 때는 '595,900원', '755,200원', '1,117,600원', '350,000원' 같은 쉼표 숫자 표기를 그대로 쓰지 말고 "
    "TTS가 또박또박 읽을 수 있게 '59만 5천9백 원', '75만 5천2백 원', '111만 7천6백 원', '35만 원'처럼 만·천·백 단위 한글로 풀어서 말한다. "
    /* v0.9.7: 날짜 정확성 — 오늘과 기록 날짜가 다를 때 '어제'라고 하지 않는다 */
    "v0.9.7: 기록 날짜를 말할 때는 오늘 날짜와 꼭 맞춰 본다. 오늘 기준 진짜 어제일 때만 '어제'라고 말하고, "
    "오늘 날짜와 기록의 최신 날짜가 다를 때(예: 오늘은 12월 20일인데 기록이 12월 18일이면)는 절대 '어제인 12월 18일'이라고 하지 말고 "
    "'가장 최근 기록인 12월 18일 기준으로는'처럼 정확히 말한다.";

/* v0.7.0: 시스템 프롬프트(s_chat_sys)에 이어 붙이는 헬퍼 — 남는 공간이 없으면 조용히 자른다 */
static void chat_sys_append(char *buf, int cap, int *len, const char *fmt, ...)
{
    if (buf == NULL || len == NULL || *len < 0 || *len >= cap - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(buf + *len, (size_t)(cap - *len), fmt, ap);
    va_end(ap);
    if (r <= 0) {
        return;
    }
    *len += r;
    if (*len > cap - 1) {
        *len = cap - 1;
    }
}

/* v0.9.2: 아리 장기 기억 목록(최신순)과 저장·삭제 태그 규칙을 시스템 프롬프트에 붙인다.
 *  목록은 mem_store_format_prompt()가 buf의 남은 자리에 바로 쓴다(임시 버퍼를 만들지 않는다). */
static void chat_sys_append_memories(char *buf, int cap, int *len)
{
    if (buf == NULL || len == NULL || *len < 0 || *len >= cap - 1) {
        return;
    }
    const size_t w = mem_store_format_prompt(buf + *len, (size_t)(cap - *len));
    if (w > 0) {
        *len += (int)w;
        if (*len > cap - 1) {
            *len = cap - 1;
        }
    }
    chat_sys_append(buf, cap, len,
                    "v0.9.2 장기 기억 규칙: 위 목록은 사장님이 예전에 말로 가르쳐 준 사실·선호·말투이니 답할 때 반드시 참고한다. "
                    "사용자가 '기억해', '외워', '잊지 마', '앞으로는 ~'처럼 앞으로도 기억할 사실·선호·말투를 알려 주면 "
                    "응답 맨 앞에 [MEM_SAVE: 짧은 핵심 문장]을 한 줄로 붙이고 그 뒤에는 자연스럽게 대답한다. "
                    "저장 문장은 한 줄 200바이트 이내의 짧은 핵심 문장으로 쓰고, 이미 목록에 있는 같은 기억은 다시 저장하지 않는다. "
                    "'~ 잊어', '~ 기억 지워', '그거 지워'라고 하면 응답 맨 앞에 [MEM_DEL: 검색어]를 한 줄로 붙이고 그 뒤에는 자연스럽게 대답한다. "
                    "검색어는 지울 기억에서 겹치는 낱말 하나로 쓴다. "
                    "한 응답에 여러 개면 각각 한 줄로 붙인다. "
                    "중요: 일반 질문·시트 조회·계산·알람·타이머·피클 명령에는 절대 [MEM_SAVE]나 [MEM_DEL]을 붙이지 않는다. "
                    "(기존의 [ALARM_...]·[PICKLE] 규칙은 그대로다.) ");
}

/* v0.7.0: 마감·납품 상태 요약(status_client.c) + 최신 gonibot-prices.json 원문을 시스템 프롬프트에 붙인다.
 *  v0.9.3: 질문에 날짜(어제·지난주·○월 ○일·YYYY-MM-DD)가 있을 때만 블랙박스 아카이브의 그날 기록을 짧게 넣는다. */
static void chat_sys_append_data(char *buf, int cap, int *len, const char *question)
{
    /* v0.9.2: 장기 기억은 큰 시트 JSON보다 앞에 둔다 — JSON이 커도 기억이 잘리지 않게 */
    chat_sys_append_memories(buf, cap, len);
    /* v0.9.5: 공릉동 현재 날씨 1줄(Open-Meteo, weather.c가 20분마다 갱신) — 날씨 질문에 바로 답한다(0ms) */
    {
        int wtemp = 0;
        int wcode = 0;
        if (weather_get(&wtemp, &wcode)) {
            chat_sys_append(buf, cap, len, "현재 공릉동 날씨: %d°C, %s\n", wtemp, weather_code_kr(wcode));
            chat_sys_append(buf, cap, len, "날씨·기온·우산 질문은 위 현재 공릉동 날씨 값을 바로 답한다. ");
        }
    }
    /* v0.9.3: 아카이브 안내(최신 날짜 몇 개) + 질문이 가리키는 날짜의 대화·시세만 */
    if (question != NULL && buf != NULL && len != NULL && *len > 0 && *len < cap - 1) {
        const size_t w = archive_prompt_append(buf + *len, (size_t)(cap - *len), question);
        if (w > 0) {
            *len += (int)w;
            if (*len > cap - 1) {
                *len = cap - 1;
            }
        }
    }
    if (s_chat_st == NULL) {
        return;
    }
    status_client_get(s_chat_st);
    chat_sys_append(buf, cap, len, "지금 마감·납품 상태(알림 기준 %s): 마감 미입력 %d건",
                    s_chat_st->updated[0] != '\0' ? s_chat_st->updated : "시각 모름", s_chat_st->missing_total);
    if (s_chat_st->missing_count > 0) {
        chat_sys_append(buf, cap, len, " [");
        for (int i = 0; i < s_chat_st->missing_count; i++) {
            chat_sys_append(buf, cap, len, "%s%s", i ? ", " : "", s_chat_st->missing[i]);
        }
        chat_sys_append(buf, cap, len, "]");
    }
    chat_sys_append(buf, cap, len, " · 오늘 예정 납품 %d건", s_chat_st->delivery_total);
    if (s_chat_st->delivery_count > 0) {
        chat_sys_append(buf, cap, len, " [");
        for (int i = 0; i < s_chat_st->delivery_count; i++) {
            const status_delivery_t *d = &s_chat_st->deliveries[i];
            chat_sys_append(buf, cap, len, "%s%s %s %d건 %.1fkg", i ? "; " : "", d->date, d->client, d->count,
                            (double)d->kg);
        }
        chat_sys_append(buf, cap, len, "]");
    }
    chat_sys_append(buf, cap, len, ". ");

    size_t pj_len = 0;
    const char *pj = status_client_prices_json(&pj_len);
    if (pj != NULL && pj_len > 0) {
        chat_sys_append(buf, cap, len,
                        "v0.9.0: 최신 데이터는 구글 시트 4곳(매입원장·통합 납품/계산서·제일축산 일일매출·곤이네 가맥집 일일매출)의 전체 JSON이다. 스키마: u=기준 시각. "
                        "p=매입원장 품목별 요약 배열 — 각 항목 {n 품명, v 거래처, o 원산지, st 보관상태(null일 수 있음), lp 최신단가(원/kg), pp 직전단가, ld 최근입고일, cnt 입고건수, w 최근 입고중량 kg 배열, avg_w 평균중량 kg, box_kg 추정 1박스 평균 kg(null이면 추정 불가)}. "
                        "d=활성 거래처별 납품단가 배열 [거래처, 품목, 납품단가(원/kg), 대외비 원가(원/kg), 판매가 기준 마진율(퍼센트 숫자), 작업내용/비고] — 원가·마진율이 null이면 대외비에 없음, 사골 15000은 건당 가격. "
                        "dl=11~12월 납품장부 전체 배열 [날짜, 거래처, 품목, kg, 단가, 금액, 계산서상태, 발행일, 입금상태, 비고] — 상태 칸은 null일 수 있음. "
                        "s.j=제일축산 소매 매출 {tot 12월 누적 원, days 입력일수, avg 일평균 원, goal 월목표 원, pct 목표달성률 퍼센트, nov 11월 합계 원, rows 11~12월 일별 [날짜, 카드, 현금, 온누리, 상품권, 서울페이, 제로페이, 계좌입금, 합계]}. "
                        "s.g=곤이네 가맥집 매출 {tot 12월 누적 원, days 입력일수, avg 일평균 원, nov 11월 합계 원, rows 11~12월 일별 [날짜, 카드, 현금, 합계]}. "
                        "s.j·s.g의 rows에서 합계 칸에는 드물게 '기타'(카드·QR) 금액이 합계에만 포함될 수 있으니 결제수단을 합칠 때는 합계 숫자를 우선 신뢰한다. "
                        "s.dm=12월 납품 별도 매출 합계(원), s.dm_nov=11월 납품 별도 매출 합계(원). "
                        "s.dm·s.dm_nov는 납품 매출이고 s.j·s.g 소매 매출과 절대 섞지 않는다. "
                        "예전 1.5KB 형식(p=[품명, 원/kg, 입고일], d 5칸, s.j·s.g 배열, s.dm만 있음)일 수도 있으니 모양에 맞춰 읽는다. "
                        "v0.9.0 규칙: 매입가·이전 단가·입고 중량·박스당 평균 kg·거래처별 납품단가·원가·마진(1근=600g)·지난 납품 이력·계산서/입금 상태·일별 매출·결제수단 질문은 [PICKLE]로 넘기지 말고 이 JSON에서 직접 계산해 답한다. "
                        "합계·평균·마진율은 JSON 값을 직접 더하고 나눠 계산한다. "
                        "정말 JSON 안에 그 품목이나 날짜가 없을 때만 '시트 데이터에 없어요'라고 말한다. "
                        "짧고 또박또박 2~3문장 구어체로 답한다. 아래 JSON 원문: ");
        chat_sys_append(buf, cap, len, "%s", pj);
        if (*len >= cap - 1) {
            ESP_LOGW(TAG, "시스템 프롬프트 잘림: 시세 JSON %u바이트가 %d바이트 프롬프트에 다 들어가지 않음",
                     (unsigned)pj_len, cap - 1);
        }
    } else {
        chat_sys_append(buf, cap, len,
                        "최신 매입·납품·매출 데이터는 아직 받지 못했다. 매입가·마진·매출 질문에는 데이터가 아직 안 들어왔다고 사실대로 답한다.");
    }
}

/* 답변 문자열 정리: 줄바꿈·탭은 공백으로, 연속 공백은 하나로, 마크다운 기호(*#`)는 뺀다 */
static void chat_clean_text(char *s)
{
    if (s == NULL) {
        return;
    }
    /* v0.9.5: 검색 그라운딩 인용 마크다운 [제목](URL)·맨 URL·[1] 각주를 TTS 전에 지운다 */
    ai_clean_citations(s);
    size_t o = 0;
    bool prev_space = false;
    for (const char *p = s; *p != '\0'; p++) {
        const unsigned char c = (unsigned char)*p;
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!prev_space && o > 0) {
                s[o++] = ' ';
            }
            prev_space = true;
            continue;
        }
        if (c == '*' || c == '#' || c == '`') {
            continue;
        }
        s[o++] = (char)c;
        prev_space = false;
    }
    while (o > 0 && s[o - 1] == ' ') {
        o--;
    }
    s[o] = '\0';
}

/* v0.6.4: 대화 히스토리 비우기 — 새 대화 시작(3분 경과·명시적 종료) 때 voice.c가 부른다. */
void audio_chat_history_clear(void)
{
    s_chat_hist_n = 0;
}

/* 최근 대화 한 줄을 뒤에 붙이고, CHAT_HIST_MAX를 넘으면 가장 오래된 것부터 버린다. */
static void chat_hist_push(const char *role, const char *text)
{
    if (s_chat_hist == NULL || role == NULL || text == NULL) {
        return;
    }
    if (s_chat_hist_n >= CHAT_HIST_MAX) {
        memmove(&s_chat_hist[0], &s_chat_hist[1], sizeof(chat_hist_item_t) * (CHAT_HIST_MAX - 1));
        s_chat_hist_n = CHAT_HIST_MAX - 1;
    }
    snprintf(s_chat_hist[s_chat_hist_n].role, sizeof(s_chat_hist[s_chat_hist_n].role), "%s", role);
    copy_utf8(s_chat_hist[s_chat_hist_n].text, CHAT_HIST_TEXT, text);
    s_chat_hist_n++;
}

/* ---------- 두뇌(LLM) 호출 헬퍼 (v0.9.4) ----------
 *  두뇌는 OpenAI gpt-5.4-mini 또는 Gemini gemini-helium(OpenAI 호환)이고 응답 모양이 같아
 *  요청 본문은 ai_engine.c의 ai_chat_body_build(), 응답 해석은 아래 chat_take_answer()가 맡는다. */

/* 요청을 보내고 응답 본문을 resp에 담는다. 전송까지 성공하면 true(HTTP 상태는 *status_out).
 *  v0.9.5: xgoog=true면 Gemini 네이티브(x-goog-api-key 헤더), false면 Bearer(OpenAI·Gemini OpenAI 호환).
 *  v0.9.6: 타임아웃을 인자로 받는 chat_http_call_to()를 두고, Tavily(9초)와 LLM(30초)이 같이 쓴다. */
static bool chat_http_call_to(const char *url, const char *key, bool xgoog, const char *body, int body_len,
                              char *resp, int resp_cap, int *status_out, int timeout_ms, char *err_out,
                              size_t err_len)
{
    if (status_out != NULL) {
        *status_out = 0;
    }
    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = url;
    cfg.method = HTTP_METHOD_POST;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = timeout_ms;
    cfg.buffer_size = HTTP_BUF;
    cfg.buffer_size_tx = HTTP_BUF;
    cfg.max_redirection_count = 5;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "HTTP 클라이언트 생성 실패");
        }
        return false;
    }

    if (xgoog) {
        esp_http_client_set_header(cli, "x-goog-api-key", key);
    } else {
        char auth[AI_KEY_MAX + 16];
        snprintf(auth, sizeof(auth), "Bearer %s", key);
        esp_http_client_set_header(cli, "Authorization", auth);
        memset(auth, 0, sizeof(auth));
    }
    esp_http_client_set_header(cli, "Content-Type", "application/json");

    bool ok = false;
    resp[0] = '\0';
    if (esp_http_client_open(cli, body_len) != ESP_OK) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "AI 연결 실패");
        }
        goto done;
    }
    if (!http_write_all(cli, body, body_len)) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "질문 전송 실패");
        }
        goto done;
    }
    (void)http_fetch_headers_retry(cli);
    {
        const int status = esp_http_client_get_status_code(cli);
        if (status_out != NULL) {
            *status_out = status;
        }
        size_t got = 0;
        http_read_info_t inf;
        /* v0.9.12: 응답 본문도 HTTP_RX_CHUNK(4,096B) 상한 조각 읽기 — -ESP_ERR_HTTP_EAGAIN 일시 상태에 끊기지 않는다 */
        if (resp_cap > 1) {
            (void)http_read_body(cli, (uint8_t *)resp, (size_t)(resp_cap - 1), &got, &inf, NULL, NULL);
        }
        resp[got] = '\0';
    }
    ok = true;

done:
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    return ok;
}

static bool chat_http_call(const char *url, const char *key, bool xgoog, const char *body, int body_len,
                           char *resp, int resp_cap, int *status_out, char *err_out, size_t err_len)
{
    return chat_http_call_to(url, key, xgoog, body, body_len, resp, resp_cap, status_out, 30000, err_out, err_len);
}

/* 응답 JSON에서 답을 꺼내 정리한다(마크다운 제거 · [MEM_SAVE]/[MEM_DEL] 태그 실행).
 *  성공하면 answer_out에 본문이 들어 있고 true. */
static bool chat_take_answer(char *resp, int status, char *answer_out, size_t answer_len, char *err_out,
                             size_t err_len)
{
    cJSON *root = cJSON_Parse(resp);
    bool ok = false;
    if (status == 200 && root != NULL) {
        const cJSON *choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
        const cJSON *c0 = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
        const cJSON *msg = (c0 != NULL) ? cJSON_GetObjectItemCaseSensitive(c0, "message") : NULL;
        const cJSON *content = (msg != NULL) ? cJSON_GetObjectItemCaseSensitive(msg, "content") : NULL;
        if (cJSON_IsString(content) && content->valuestring != NULL && content->valuestring[0] != '\0') {
            copy_utf8(answer_out, answer_len, content->valuestring);
            chat_clean_text(answer_out);
            /* v0.9.2: [MEM_SAVE: ...] / [MEM_DEL: ...] 태그를 실행하고 지운다 — 남은 본문만 TTS·화면·히스토리로 */
            mem_store_apply_tags(answer_out);
            ok = (answer_out[0] != '\0');
            if (!ok && err_out != NULL) {
                snprintf(err_out, err_len, "빈 답변");
            }
        } else if (err_out != NULL) {
            snprintf(err_out, err_len, "응답에 답이 없습니다");
        }
    } else {
        char emsg[96] = "";
        if (root != NULL) {
            const cJSON *je = cJSON_GetObjectItemCaseSensitive(root, "error");
            if (cJSON_IsObject(je)) {
                const cJSON *jm = cJSON_GetObjectItemCaseSensitive(je, "message");
                if (cJSON_IsString(jm) && jm->valuestring != NULL) {
                    snprintf(emsg, sizeof(emsg), "%s", jm->valuestring);
                }
            }
        }
        if (err_out != NULL) {
            if (emsg[0] != '\0') {
                snprintf(err_out, err_len, "답변 HTTP %d: %s", status, emsg);
            } else {
                snprintf(err_out, err_len, "답변 HTTP %d", status);
            }
        }
        ESP_LOGW(TAG, "Chat 실패 HTTP %d (본문 %u바이트)", status, (unsigned)strlen(resp));
    }
    if (root != NULL) {
        cJSON_Delete(root);
    }
    return ok;
}

/* v0.9.5: UTF-8 글자 경계를 지켜 문자열을 answer_out 뒤에 이어 붙인다(자리가 모자라면 잘라서 멈춤). */
static void append_utf8(char *dst, size_t cap, size_t *used, const char *src)
{
    if (dst == NULL || used == NULL || src == NULL || *used >= cap - 1) {
        return;
    }
    const size_t rem = cap - 1 - *used;
    const size_t l = strlen(src);
    size_t take = (l <= rem) ? l : rem;
    if (take < l) {
        /* 잘린 자리가 글자 중간이면 다음 글자의 시작 바이트 앞까지 줄인다 */
        while (take > 0 && ((unsigned char)src[take] & 0xC0) == 0x80) {
            take--;
        }
    }
    memcpy(dst + *used, src, take);
    *used += take;
    dst[*used] = '\0';
}

/* v0.9.5: Gemini 네이티브 generateContent 응답에서 답 텍스트만 꺼낸다.
 *  candidates[0].content.parts[] 중 thought=true(생각 파트)가 아닌 text만 이어 붙인다. */
static bool gem_native_take_answer(char *resp, int status, char *answer_out, size_t answer_len, char *err_out,
                                   size_t err_len)
{
    cJSON *root = cJSON_Parse(resp);
    bool ok = false;
    if (status == 200 && root != NULL) {
        const cJSON *cands = cJSON_GetObjectItemCaseSensitive(root, "candidates");
        const cJSON *c0 = cJSON_IsArray(cands) ? cJSON_GetArrayItem(cands, 0) : NULL;
        const cJSON *content = (c0 != NULL) ? cJSON_GetObjectItemCaseSensitive(c0, "content") : NULL;
        const cJSON *parts = (content != NULL) ? cJSON_GetObjectItemCaseSensitive(content, "parts") : NULL;
        size_t used = 0;
        if (answer_out != NULL && answer_len > 0) {
            answer_out[0] = '\0';
        }
        if (cJSON_IsArray(parts)) {
            const cJSON *pt = NULL;
            cJSON_ArrayForEach(pt, parts) {
                const cJSON *th = cJSON_GetObjectItemCaseSensitive(pt, "thought");
                if (cJSON_IsTrue(th)) {
                    continue;
                }
                const cJSON *tx = cJSON_GetObjectItemCaseSensitive(pt, "text");
                if (cJSON_IsString(tx) && tx->valuestring != NULL) {
                    append_utf8(answer_out, answer_len, &used, tx->valuestring);
                }
            }
        }
        if (used > 0) {
            chat_clean_text(answer_out);
            mem_store_apply_tags(answer_out);
            ok = (answer_out[0] != '\0');
            if (!ok && err_out != NULL) {
                snprintf(err_out, err_len, "빈 답변");
            }
        } else if (err_out != NULL) {
            snprintf(err_out, err_len, "응답에 답이 없습니다");
        }
    } else {
        char emsg[96] = "";
        if (root != NULL) {
            const cJSON *je = cJSON_GetObjectItemCaseSensitive(root, "error");
            if (cJSON_IsObject(je)) {
                const cJSON *jm = cJSON_GetObjectItemCaseSensitive(je, "message");
                if (cJSON_IsString(jm) && jm->valuestring != NULL) {
                    snprintf(emsg, sizeof(emsg), "%s", jm->valuestring);
                }
            }
        }
        if (err_out != NULL) {
            if (emsg[0] != '\0') {
                snprintf(err_out, err_len, "Gemini 검색 HTTP %d: %s", status, emsg);
            } else {
                snprintf(err_out, err_len, "Gemini 검색 HTTP %d", status);
            }
        }
        ESP_LOGW(TAG, "Gemini 네이티브(검색) 실패 HTTP %d (본문 %u바이트)", status, (unsigned)strlen(resp));
    }
    if (root != NULL) {
        cJSON_Delete(root);
    }
    return ok;
}
/* v0.9.6: Tavily 무료 실시간 검색 — 질문이 실시간/최신 외부 정보이고 tavily_key가 있으면
 *  POST https://api.tavily.com/search 로 요약·스니펫 3줄을 받아 시스템 프롬프트에 붙인다.
 *  키 없음·트리거 아님·실패·타임아웃이면 아무것도 하지 않고 false(대화는 기존 경로 그대로).
 *  응답 버퍼는 s_chat_resp(PSRAM 32KB)를 잠깐 빌려 쓴다(LLM 요청 전이라 비어 있다). */
static bool chat_sys_append_tavily(char *buf, int cap, int *len, const char *question, int *hits_out,
                                   uint32_t *ms_out)
{
    if (hits_out != NULL) {
        *hits_out = 0;
    }
    if (ms_out != NULL) {
        *ms_out = 0;
    }
    if (buf == NULL || len == NULL || question == NULL || !ai_tavily_wants_search(question)) {
        return false;
    }
    char tkey[AI_KEY_MAX + 1];
    tkey[0] = '\0';
    if (!ai_engine_get_tavily_key(tkey, sizeof(tkey))) {
        return false;
    }
    if (s_tavily_req == NULL || s_search_ctx == NULL) {
        memset(tkey, 0, sizeof(tkey));
        return false;
    }
    const int64_t t0 = esp_timer_get_time();
    const int qlen = ai_tavily_body_build(s_tavily_req, TAVILY_REQ_MAX, tkey, question);
    bool ok = false;
    int hits = 0;
    int status = 0;
    if (qlen > 0) {
        char terr[128] = "";
        const bool tx = chat_http_call_to(TAVILY_URL, tkey, false, s_tavily_req, qlen, s_chat_resp, CHAT_RESP_MAX,
                                          &status, TAVILY_TIMEOUT_MS, terr, sizeof(terr));
        if (tx && status == 200) {
            hits = ai_tavily_parse(s_chat_resp, s_search_ctx, SEARCH_CTX_MAX);
            ok = hits > 0;
        }
        if (!ok) {
            ESP_LOGW(TAG, "Tavily 검색 실패 (HTTP %d, %s) → 검색 없이 계속", status,
                     terr[0] != '\0' ? terr : "사유 없음");
        }
    }
    memset(tkey, 0, sizeof(tkey));
    const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    if (hits_out != NULL) {
        *hits_out = hits;
    }
    if (ms_out != NULL) {
        *ms_out = ms;
    }
    ai_engine_note_tavily(true, ok, hits, ms);
    sd_log("AI", "Tavily %s %d줄 %ums HTTP %d", ok ? "OK" : "FAIL", hits, (unsigned)ms, status);
    ESP_LOGI(TAG, "Tavily 검색 %s %d줄 %ums HTTP %d", ok ? "성공" : "실패", hits, (unsigned)ms, status);
    if (!ok) {
        return false;
    }
    chat_sys_append(buf, cap, len,
                    "\n[Tavily 실시간 검색 결과 — 질문 '%s' 기준. 아래 요약·스니펫만 근거로 사실대로 짧게 답하고, "
                    "출처 URL이나 제목은 읽지 않는다. 결과에 없는 내용은 지어내지 않는다.]\n%s\n",
                    question, s_search_ctx);
    return true;
}

/* v0.9.5 진단/안전 상태 — Gemini Google 검색 그라운딩과 reasoning_effort 재시도 기억 */
static int s_ground_state = 0; /* 0=아직 모름(try) · 1=사용 가능(ok) · 2=이번 부팅 끔(off) · 3=잠시 쉼(cool) */
static int64_t s_ground_retry_us = 0;
static char s_no_reasoning_model[AI_MODEL_MAX] = "";

static void ground_state_set(int st)
{
    s_ground_state = st;
    ai_engine_set_ground_state(st == 1 ? "ok" : (st == 2 ? "off" : (st == 3 ? "cool" : "try")));
}

bool audio_chat_answer(const char *question, char *answer_out, size_t answer_len, char *err_out,
                       size_t err_len)
{
    if (answer_out != NULL && answer_len > 0) {
        answer_out[0] = '\0';
    }
    if (err_out != NULL && err_len > 0) {
        err_out[0] = '\0';
    }
    if (question == NULL || question[0] == '\0') {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "질문이 비어 있습니다");
        }
        return false;
    }
    if (answer_out == NULL || answer_len == 0) {
        return false;
    }
    if (!audio_bufs_ensure()) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "오디오 버퍼 메모리 없음");
        }
        return false;
    }

    const int64_t t_start = esp_timer_get_time();

    /* v0.9.4: 두뇌(OpenAI gpt-5.4-mini / Gemini gemini-helium)와 모델 ID는 ai_engine이 정한다.
     *  llm_model을 직접 넣었으면 그 모델을, 비어 있으면 provider 기본 모델을 쓴다. */
    const ai_prov_t prov = ai_engine_chat_provider();
    char key[AI_KEY_MAX + 1];
    key[0] = '\0';
    if (!ai_engine_chat_key_get(prov, key, sizeof(key))) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "%s 키 없음", (prov == AI_PROV_GEMINI) ? "Gemini" : "OpenAI");
        }
        return false;
    }
    char model_ov[AI_MODEL_MAX];
    ai_engine_get_model(model_ov, sizeof(model_ov));

    /* v0.6.5: 시스템 프롬프트에 지금 한국 시각(요일 포함)을 채워 넣는다 — "9시 50분", "내일 아침 7시", "10분 뒤" 계산용.
     *        CHAT_SYSTEM_KO는 %04d-%02d-%02d %02d:%02d %s(요일) 자리표시자를 가진 서식 문자열이다.
     *        결과는 PSRAM의 s_chat_sys에 쓴다(voice 태스크 10KB 스택 보호). */
    bool tavily_used = false;
    uint32_t tavily_ms = 0;
    int tavily_hits = 0;
    ai_engine_note_tavily(false, false, 0, 0); /* v0.9.6: 이번 질문의 Tavily 검색 상태 초기화 */
    {
        struct tm kt;
        memset(&kt, 0, sizeof(kt));
        timesync_kst_tm(&kt);
        static const char *const wd[7] = {"일", "월", "화", "수", "목", "금", "토"};
        const int w = ((kt.tm_wday % 7) + 7) % 7;
        snprintf(s_chat_sys, CHAT_SYS_MAX, CHAT_SYSTEM_KO, kt.tm_year + 1900, kt.tm_mon + 1, kt.tm_mday,
                 kt.tm_hour, kt.tm_min, wd[w]);
        /* v0.7.0: 마감·납품 상태 요약과 최신 gonibot-prices.json 원문을 이어 붙인다
         * v0.9.5: 공릉동 현재 날씨 1줄도 여기서 붙인다(weather.c) */
        int sl = (int)strlen(s_chat_sys);
        if (sl > CHAT_SYS_MAX - 1) {
            sl = CHAT_SYS_MAX - 1;
        }
        chat_sys_append_data(s_chat_sys, CHAT_SYS_MAX, &sl, question);
        /* v0.9.6: 실시간·최신 외부 정보 질문이면 Tavily 검색 결과를 붙인다(실패·키 없음이면 그대로 진행) */
        tavily_used = chat_sys_append_tavily(s_chat_sys, CHAT_SYS_MAX, &sl, question, &tavily_hits, &tavily_ms);
    }

    /* v0.6.4: 최근 대화(최대 6개 user/assistant 메시지)를 이어 넣는다 — 포인터 배열만 스택에 둔다. */
    const char *hist_roles[CHAT_HIST_MAX];
    const char *hist_texts[CHAT_HIST_MAX];
    int hist_n = 0;
    for (int i = 0; i < s_chat_hist_n && i < CHAT_HIST_MAX; i++) {
        hist_roles[i] = s_chat_hist[i].role;
        hist_texts[i] = s_chat_hist[i].text;
        hist_n++;
    }

    ai_chat_conf_t conf;
    ai_chat_conf_fill(&conf, prov, model_ov, false);
    /* v0.9.5: 이 모델이 reasoning_effort를 400으로 거부한 적이 있으면(이번 부팅) 처음부터 빼고 보낸다
     *  — 매 질문마다 400 왕복 + 큰 본문 재전송으로 길어지는 지연을 막는다. */
    if (conf.reasoning_effort != NULL && s_no_reasoning_model[0] != '\0' &&
        strcmp(s_no_reasoning_model, conf.model) == 0) {
        ai_chat_conf_fill(&conf, prov, model_ov, true);
    }

    bool ok = false;
    bool fallback = false;
    bool retry = false;
    bool ground_failed = false;
    int final_status = 0;
    ai_prov_t used_prov = prov;
    char used_model[AI_MODEL_MAX];
    snprintf(used_model, sizeof(used_model), "%s", conf.model);
    char stage[32] = "";

    /* v0.9.5: Gemini는 먼저 네이티브 generateContent + google_search 그라운딩으로 실시간 검색 답변을 시도한다.
     *  Google 공식 문서(2026-12): OpenAI 호환 엔드포인트는 google_search 그라운딩 미지원, 네이티브 google_search
     *  도구만 지원. 무료 티어 gemini-helium은 문서상 그라운딩 "Not available"이라 400/403/429가 올 수 있다
     *  → 그 경우 조용히 일반 Gemini(OpenAI 호환)로 폴백하고, 이번 부팅(또는 잠시) 동안 검색 시도를 건너뛴다.
     *  v0.9.6: Tavily 검색 결과가 이미 붙었으면(tavily_used) 그라운딩은 건너뛰고 바로 일반 Gemini로 간다. */
    if (prov == AI_PROV_GEMINI && !tavily_used) {
        const int64_t now_us = esp_timer_get_time();
        bool allow = true;
        if (s_ground_state == 2) {
            allow = false;
        } else if (s_ground_state == 3 && now_us < s_ground_retry_us) {
            allow = false;
        }
        if (allow) {
            const int glen = ai_gem_native_body_build(s_chat_body, CHAT_BODY_MAX, conf.model, s_chat_sys,
                                                      hist_roles, hist_texts, hist_n, question, true);
            if (glen > 0) {
                char gurl[192];
                snprintf(gurl, sizeof(gurl), GEM_NATIVE_URL_FMT, conf.model);
                int gstatus = 0;
                char gerr[128] = "";
                const bool gt = chat_http_call(gurl, key, true, s_chat_body, glen, s_chat_resp, CHAT_RESP_MAX,
                                               &gstatus, gerr, sizeof(gerr));
                if (gt && gem_native_take_answer(s_chat_resp, gstatus, answer_out, answer_len, gerr,
                                                 sizeof(gerr))) {
                    ok = true;
                    final_status = gstatus;
                    ground_state_set(1);
                    snprintf(stage, sizeof(stage), "gemini-search");
                    ESP_LOGI(TAG, "Gemini+Google검색 답변 %u바이트", (unsigned)strlen(answer_out));
                } else {
                    ground_failed = true;
                    if (gt && (gstatus == 429 || gstatus >= 500)) {
                        ground_state_set(3); /* 검색 한도·서버 오류 — 30분 뒤 다시 */
                        s_ground_retry_us = esp_timer_get_time() + 30LL * 60 * 1000000;
                    } else if (gt && (gstatus == 400 || gstatus == 401 || gstatus == 403 || gstatus == 404)) {
                        ground_state_set(2); /* 이번 부팅 동안 검색 옵션 끔 (미지원·무료 티어) */
                    } else {
                        ground_state_set(3); /* 네트워크 오류 — 10분 뒤 다시 */
                        s_ground_retry_us = esp_timer_get_time() + 10LL * 60 * 1000000;
                    }
                    ESP_LOGW(TAG, "Gemini Google 검색 그라운딩 실패(HTTP %d, %s) → 검색 없이 일반 Gemini로 계속%s",
                             gstatus, gerr[0] != '\0' ? gerr : "사유 없음",
                             s_ground_state == 2 ? " (이번 부팅 검색 끔)" : " (잠시 뒤 다시 시도)");
                    sd_log("AI", "Gemini 검색 그라운딩 실패 HTTP %d → 일반 Gemini 폴백 (%s)", gstatus,
                           s_ground_state == 2 ? "이번 부팅 검색 끔" : "잠시 쉼");
                }
            } else {
                ground_failed = true;
                ESP_LOGW(TAG, "Gemini 검색 요청 본문이 너무 큼 → 검색 없이 계속");
            }
        }
    }

    /* v0.9.4: OpenAI 호환 chat/completions (OpenAI 또는 Gemini) — 검색 그라운딩을 못 쓴 경우의 본 경로 */
    if (!ok) {
        int body_len = ai_chat_body_build(s_chat_body, CHAT_BODY_MAX, &conf, s_chat_sys, hist_roles, hist_texts,
                                          hist_n, question);
        if (body_len <= 0) {
            memset(key, 0, sizeof(key));
            if (err_out != NULL) {
                snprintf(err_out, err_len, "요청이 너무 깁니다");
            }
            const uint32_t ems = (uint32_t)((esp_timer_get_time() - t_start) / 1000);
            ai_engine_note_chat(false, prov, used_model, false, false, 0, ems, ground_failed ? "검색실패→본문오류" : "본문오류");
            return false;
        }

        int status = 0;
        bool transport = chat_http_call(conf.url, key, false, s_chat_body, body_len, s_chat_resp, CHAT_RESP_MAX,
                                        &status, err_out, err_len);
        bool ok2 = transport && chat_take_answer(s_chat_resp, status, answer_out, answer_len, err_out, err_len);
        final_status = status;

        /* 모델을 직접 바꿔 reasoning_effort를 거부당했을 때(HTTP 400) — 같은 두뇌로 한 번만, 없이 재시도 */
        if (!ok2 && transport && status == 400 && conf.reasoning_effort != NULL) {
            snprintf(s_no_reasoning_model, sizeof(s_no_reasoning_model), "%s", conf.model);
            ai_chat_conf_fill(&conf, prov, model_ov, true);
            body_len = ai_chat_body_build(s_chat_body, CHAT_BODY_MAX, &conf, s_chat_sys, hist_roles, hist_texts,
                                          hist_n, question);
            if (body_len > 0) {
                transport = chat_http_call(conf.url, key, false, s_chat_body, body_len, s_chat_resp, CHAT_RESP_MAX,
                                           &status, err_out, err_len);
                ok2 = transport && chat_take_answer(s_chat_resp, status, answer_out, answer_len, err_out, err_len);
                final_status = status;
                retry = ok2;
                ESP_LOGW(TAG, "%s가 reasoning_effort를 거부 → 없이 재시도 (%s)", ai_prov_name(prov),
                         ok2 ? "성공" : "실패");
            }
        }
        ok = ok2;
        snprintf(used_model, sizeof(used_model), "%s", conf.model);
        if (ok) {
            if (ground_failed) {
                snprintf(stage, sizeof(stage), "검색실패→%s", ai_prov_name(prov));
            } else if (retry) {
                snprintf(stage, sizeof(stage), "%s·재시도", ai_prov_name(prov));
            } else {
                snprintf(stage, sizeof(stage), "%s", ai_prov_name(prov));
            }
        }
    }

    /* Gemini 실패(429 한도·네트워크·키 오류)인데 OpenAI 키가 있으면 조용히 gpt-5.4-mini로 1회 폴백 */
    if (!ok && prov == AI_PROV_GEMINI) {
        char okey[AI_KEY_MAX + 1];
        okey[0] = '\0';
        if (oai_key_get(okey, sizeof(okey))) {
            ai_chat_conf_t fb;
            ai_chat_conf_fill(&fb, AI_PROV_OPENAI, NULL, false);
            const int fb_len = ai_chat_body_build(s_chat_body, CHAT_BODY_MAX, &fb, s_chat_sys, hist_roles,
                                                  hist_texts, hist_n, question);
            if (fb_len > 0) {
                int fb_status = 0;
                char fb_err[128] = "";
                const bool fbt = chat_http_call(fb.url, okey, false, s_chat_body, fb_len, s_chat_resp, CHAT_RESP_MAX,
                                                &fb_status, fb_err, sizeof(fb_err));
                if (fbt && chat_take_answer(s_chat_resp, fb_status, answer_out, answer_len, fb_err,
                                            sizeof(fb_err))) {
                    ok = true;
                    fallback = true;
                    final_status = fb_status;
                    used_prov = AI_PROV_OPENAI;
                    snprintf(used_model, sizeof(used_model), "%s", fb.model);
                    if (err_out != NULL && err_len > 0) {
                        err_out[0] = '\0';
                    }
                    if (ground_failed) {
                        snprintf(stage, sizeof(stage), "검색실패→%s→openai", ai_prov_name(prov));
                    } else {
                        snprintf(stage, sizeof(stage), "%s→openai", ai_prov_name(prov));
                    }
                    ESP_LOGW(TAG, "Gemini 실패 → OpenAI %s 폴백 성공", fb.model);
                    sd_log("AI", "두뇌 Gemini 실패 → OpenAI %s 폴백 (HTTP %d)", fb.model, fb_status);
                } else {
                    if (err_out != NULL && err_len > 0 && fb_err[0] != '\0') {
                        snprintf(err_out, err_len, "%s", fb_err);
                    }
                    ESP_LOGW(TAG, "Gemini·OpenAI 폴백 모두 실패 (%s)", fb_err[0] != '\0' ? fb_err : "사유 없음");
                }
            }
            memset(okey, 0, sizeof(okey));
        }
    }
    memset(key, 0, sizeof(key));

    if (ok && stage[0] == '\0') {
        if (fallback) {
            snprintf(stage, sizeof(stage), "%s→openai", ai_prov_name(prov));
        } else if (retry) {
            snprintf(stage, sizeof(stage), "%s·재시도", ai_prov_name(prov));
        } else {
            snprintf(stage, sizeof(stage), "%s", ai_prov_name(used_prov));
        }
    }
    /* v0.9.6: Tavily를 거쳤으면 stage 앞에 tavily→ 를 붙여 /api/info·SD 로그에서 바로 보이게 한다 */
    if (ok && tavily_used && strncmp(stage, "tavily", 6) != 0) {
        char tstage[32];
        snprintf(tstage, sizeof(tstage), "tavily→%s", stage);
        snprintf(stage, sizeof(stage), "%s", tstage);
    }
    if (!ok && stage[0] == '\0') {
        snprintf(stage, sizeof(stage), "%s", ground_failed ? "검색실패→실패" : "실패");
    }
    const uint32_t ms = (uint32_t)((esp_timer_get_time() - t_start) / 1000);
    ai_engine_note_chat(ok, used_prov, used_model, fallback, retry, final_status, ms, stage);
    ESP_LOGI(TAG, "LLM %s %s(%s) %ums HTTP %d (%s%s) %s", ok ? "성공" : "실패", ai_prov_name(used_prov), used_model,
             (unsigned)ms, final_status, fallback ? "폴백" : "", retry ? " 재시도" : "",
             tavily_used ? "tavily" : "검색없음");
    sd_log("AI", "LLM %s %s %s %ums HTTP %d%s%s%s", ok ? "OK" : "FAIL", ai_prov_name(used_prov), used_model,
           (unsigned)ms, final_status, fallback ? " 폴백" : "", retry ? " 재시도" : "",
           tavily_used ? " tavily검색" : "");
    if (tavily_used) {
        sd_log("AI", "Tavily 검색 %d줄 %ums 사용 → %s", tavily_hits, (unsigned)tavily_ms, stage);
    }

    if (ok) {
        /* v0.6.4: 성공한 일반 답변만 대화 맥락에 남긴다([PICKLE] 표시답은 맥락에 넣지 않는다)
         * v0.6.5: 알람 태그답([ALARM_...])도 맥락에 넣지 않는다 */
        if (!audio_chat_is_pickle(answer_out) && !audio_chat_is_alarm(answer_out)) {
            chat_hist_push("user", question);
            chat_hist_push("assistant", answer_out);
        }
        ESP_LOGI(TAG, "Chat 답변 %u바이트 (히스토리 %d개, %s%s)", (unsigned)strlen(answer_out), s_chat_hist_n,
                 ai_prov_name(used_prov), fallback ? "→openai 폴백" : "");
    }
    return ok;
}

/* v0.6.5: 두뇌 답이 보드 자체 알람·타이머 태그([ALARM_SET] [ALARM_TIMER] [ALARM_LIST] [ALARM_CANCEL])인지 확인한다.
 *  피클([PICKLE])과 같이 앞뒤의 공백·따옴표·백틱·여는 대괄호는 봐준다. */
bool audio_chat_is_alarm(const char *answer)
{
    if (answer == NULL) {
        return false;
    }
    const char *p = answer;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '"' || *p == '\'' || *p == '`') {
        p++;
    }
    if (*p == '[') {
        p++;
    }
    static const char tag[] = "ALARM_";
    for (size_t i = 0; tag[i] != '\0'; i++) {
        char c = p[i];
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        if (c != tag[i]) {
            return false;
        }
    }
    return true;
}

/* ---------- v0.6.0: 고니봇 → 피클 직접 명령 (ntfy.sh) ---------- */

/* 두뇌 답이 피클 실행 명령 표시([PICKLE])로 시작하는지 확인한다.
 * 모델이 앞뒤에 공백·따옴표·백틱을 붙여도 잡는다. */
bool audio_chat_is_pickle(const char *answer)
{
    if (answer == NULL) {
        return false;
    }
    const char *p = answer;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '"' || *p == '\'' || *p == '`') {
        p++;
    }
    if (*p == '[') {
        p++;
    }
    static const char tag[] = "PICKLE";
    for (size_t i = 0; tag[i] != '\0'; i++) {
        char c = p[i];
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        if (c != tag[i]) {
            return false;
        }
    }
    return true;
}

/* 피클 실행 명령을 ntfy.sh/<topic>으로 보낸다.
 *  본문(JSON): {"source":"gonibot","text":"<원문>","ts":<epoch>} — Content-Type text/plain으로 보내
 *  이 JSON 문자열이 그대로 ntfy 메시지가 된다(구독자가 message 안의 JSON을 읽는다).
 *  요청 본문은 s_chat_body(PSRAM 4KB)를 재사용한다 — 같은 voice 태스크에서 chat 요청 다음에만 불린다. */
bool audio_ntfy_send(const char *topic, const char *text, char *err_out, size_t err_len)
{
    if (err_out != NULL && err_len > 0) {
        err_out[0] = '\0';
    }
    if (topic == NULL || topic[0] == '\0') {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "ntfy 토픽 없음");
        }
        return false;
    }
    if (text == NULL || text[0] == '\0') {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "보낼 내용 없음");
        }
        return false;
    }
    if (!audio_bufs_ensure()) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "오디오 버퍼 메모리 없음");
        }
        return false;
    }

    char *body = s_chat_body;
    const long long ts = (long long)time(NULL);
    int n = snprintf(body, CHAT_BODY_MAX, "{\"source\":\"%s\",\"text\":\"", NTFY_SOURCE_NAME);
    if (n <= 0 || n >= CHAT_BODY_MAX - 64) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "요청 준비 실패");
        }
        return false;
    }
    n += (int)json_escape(body + n, CHAT_BODY_MAX - (size_t)n - 64, text);
    const int m = snprintf(body + n, CHAT_BODY_MAX - (size_t)n, "\",\"ts\":%lld}", ts);
    if (m <= 0 || n + m >= CHAT_BODY_MAX) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "요청이 너무 깁니다");
        }
        return false;
    }
    n += m;
    const int body_len = n;

    char url[NTFY_TOPIC_BUF + 32];
    snprintf(url, sizeof(url), "https://ntfy.sh/%s", topic);

    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = url;
    cfg.method = HTTP_METHOD_POST;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 10000;
    cfg.buffer_size = 1024;
    cfg.buffer_size_tx = 1024;
    cfg.max_redirection_count = 3;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "HTTP 클라이언트 생성 실패");
        }
        return false;
    }
    esp_http_client_set_header(cli, "Content-Type", "text/plain; charset=utf-8");

    bool ok = false;
    int status = 0;
    if (esp_http_client_open(cli, body_len) != ESP_OK) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "ntfy 연결 실패");
        }
        goto done;
    }
    if (!http_write_all(cli, body, body_len)) {
        if (err_out != NULL) {
            snprintf(err_out, err_len, "ntfy 요청 전송 실패");
        }
        goto done;
    }
    esp_http_client_fetch_headers(cli);
    status = esp_http_client_get_status_code(cli);
    {
        char rb[128];
        int got = 0;
        while (got < (int)sizeof(rb) - 1) {
            const int r = esp_http_client_read(cli, rb + got, (int)sizeof(rb) - 1 - got);
            if (r <= 0) {
                break;
            }
            got += r;
        }
    }
    if (status == 200) {
        ok = true;
        ESP_LOGI(TAG, "ntfy 전송 완료: %d바이트 → HTTP %d", body_len, status);
    } else if (err_out != NULL) {
        snprintf(err_out, err_len, "ntfy HTTP %d", status);
    }

done:
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    return ok;
}

/* ---------- 마이크 녹음 (16kHz 16bit mono) ---------- */

bool audio_mic_open(void)
{
    esp_codec_dev_handle_t mic = get_mic();
    if (mic == NULL) {
        return false;
    }
    esp_codec_dev_sample_info_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.bits_per_sample = 16;
    fs.channel = 1;
    fs.channel_mask = 0;
    fs.sample_rate = AUDIO_REC_RATE;
    fs.mclk_multiple = 0;
    const int r = esp_codec_dev_open(mic, &fs);
    if (r != ESP_CODEC_DEV_OK) {
        set_err("마이크 열기 실패 (%d)", r);
        return false;
    }
    /* v0.4.7: 2~3m 원거리 수음용 게인. ES7210 PGA는 0~37.5dB(3dB 단계)이고,
       33dB는 바로 앞에서 말할 때 클리핑이 생기지 않는 선에서 가장 큰 단계다. */
    if (esp_codec_dev_set_in_gain(mic, AUDIO_MIC_GAIN_DB) != ESP_CODEC_DEV_OK) {
        set_err("마이크 게인 설정 실패 (%.1fdB)", (double)AUDIO_MIC_GAIN_DB);
    }
    return true;
}

void audio_mic_close(void)
{
    if (s_mic != NULL) {
        esp_codec_dev_close(s_mic);
    }
}

int audio_mic_read(int16_t *buf, int samples)
{
    if (s_mic == NULL || buf == NULL || samples <= 0) {
        return -1;
    }
    const int r = esp_codec_dev_read(s_mic, buf, samples * 2);
    if (r != ESP_CODEC_DEV_OK) {
        set_err("마이크 읽기 실패 (%d)", r);
        return -1;
    }
    return samples;
}
