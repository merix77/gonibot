/* v2.0.0 — 초경량 스피커·WAV 재생기 (ES8311 · 볼륨/EQ · 딩동 · 브리핑/알림 WAV)
 * v2.0.6 — 부팅/재부팅 완료 딩동 1회(brief_player_play_boot_ding) · 귀가 환영 안내(딩동 → welcome WAV,
 *          우선순위 딩동 > 알림 > 귀가 환영 > 아침 브리핑)
 * v2.0.7 — 백색소음(ambient) 재생·페이드아웃·상태 코드 제거 · 반이중 오디오 버스 게이트(wanted + 잠금)
 *          — 스피커 재생 중에는 잠꼬대 녹음(sleep_rec) 마이크가 열려 있지 않게 한다 */
#include "brief_player.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "bsp/esp-bsp.h"
#include "esp_codec_dev.h"
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_config.h"
#include "csi_motion.h"
#include "sd_store.h"
#include "sleep_rec.h"
#include "status_client.h"
#include "timesync.h"
#include "ui.h"

static const char *TAG = "brief";

#define AUDIO_PI          3.14159265358979323846f
#define HTTP_BUF          4096
#define HTTP_RX_CHUNK     4096
#define HTTP_EAGAIN_RETRY 2
#define TONE_BUF_SAMPLES  2048
#define WAV_DATA_UNKNOWN  0xFFFFFFFFu

static SemaphoreHandle_t s_mtx = NULL;
static SemaphoreHandle_t s_sem = NULL;

/* v2.0.7: 반이중 오디오 버스 — 스피커(ES8311)와 마이크(ES7210, sleep_rec)를 동시에 열지 않는다. */
static SemaphoreHandle_t s_bus_mtx = NULL;
static volatile bool s_bus_wanted = false;

/* 스피커 작업 전: wanted 를 세우고 버스 잠금을 잡는다(잠꼬대 녹음 태스크는 wanted 를 보고 마이크를 닫고 양보).
 * 잠금을 잡은 뒤 마이크가 아직 열려 있으면 잠시 양보하며 닫힐 때까지 기다린다. */
static void audio_bus_take(void)
{
    s_bus_wanted = true;
    if (s_bus_mtx == NULL) {
        return;
    }
    for (int i = 0; i < 60; i++) {
        if (xSemaphoreTake(s_bus_mtx, pdMS_TO_TICKS(50)) != pdTRUE) {
            continue;
        }
        if (!sleep_rec_mic_open()) {
            return; /* 마이크 닫힘 확인 — 스피커를 열어도 된다 */
        }
        xSemaphoreGive(s_bus_mtx); /* 녹음 태스크가 마이크를 닫게 잠금을 잠시 내놓는다 */
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    ESP_LOGW(TAG, "오디오 버스 잠금 대기 초과 — 그대로 재생");
    (void)xSemaphoreTake(s_bus_mtx, pdMS_TO_TICKS(50));
}

static void audio_bus_give(void)
{
    s_bus_wanted = false;
    if (s_bus_mtx != NULL) {
        xSemaphoreGive(s_bus_mtx);
    }
}

bool brief_player_bus_lock(uint32_t timeout_ms)
{
    if (s_bus_mtx == NULL) {
        return false;
    }
    return xSemaphoreTake(s_bus_mtx, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void brief_player_bus_unlock(void)
{
    if (s_bus_mtx != NULL) {
        xSemaphoreGive(s_bus_mtx);
    }
}

bool brief_player_bus_wanted(void)
{
    return s_bus_wanted;
}

/* ---------- 큰 버퍼 (PSRAM, 지연 할당) ---------- */
static uint8_t *s_in = NULL;   /* WAV 읽기 버퍼 4KB */
static int16_t *s_mono = NULL; /* 스테레오/8bit → mono 변환 4KB */
static int16_t *s_tone = NULL; /* 효과음 PCM 4KB */
static status_snapshot_t *s_st = NULL; /* Gist 스냅샷 (PSRAM, 스택에 두지 않음) */

static void *big_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

static bool bufs_ensure(void)
{
    if (s_in == NULL) {
        s_in = (uint8_t *)big_alloc(HTTP_BUF);
    }
    if (s_mono == NULL) {
        s_mono = (int16_t *)big_alloc(HTTP_BUF * sizeof(int16_t)); /* 8bit mono 4096프레임도 수용 */
    }
    if (s_tone == NULL) {
        s_tone = (int16_t *)big_alloc(TONE_BUF_SAMPLES * sizeof(int16_t));
    }
    return s_in != NULL && s_mono != NULL && s_tone != NULL;
}

/* ---------- NVS 도우미 ---------- */
static bool nvs_get_u8_def(const char *key, uint8_t def, uint8_t *out)
{
    uint8_t v = def;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, key, &v) != ESP_OK) {
            v = def;
        }
        nvs_close(h);
    }
    *out = v;
    return true;
}

static bool nvs_set_u8_commit(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, key, v);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

static bool nvs_get_str_copy(const char *key, char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return false;
    }
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t l = len;
    const bool ok = (nvs_get_str(h, key, out, &l) == ESP_OK);
    nvs_close(h);
    if (!ok) {
        out[0] = '\0';
    }
    return ok;
}

/* ---------- 볼륨 · EQ 설정 ---------- */
static int s_vol = -1;
static int s_spk_eq = -1;
static esp_codec_dev_handle_t s_spk = NULL;
static volatile bool s_spk_open = false;

int brief_player_volume_get(void)
{
    if (s_vol < 0) {
        uint8_t v = AUDIO_VOL_DEFAULT;
        nvs_get_u8_def(NVS_KEY_VOL, AUDIO_VOL_DEFAULT, &v);
        s_vol = (v > 100) ? 100 : (int)v;
    }
    return s_vol;
}

bool brief_player_volume_set(int vol)
{
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    s_vol = vol;
    if (s_spk != NULL && s_spk_open) {
        esp_codec_dev_set_out_vol(s_spk, vol);
    }
    return nvs_set_u8_commit(NVS_KEY_VOL, (uint8_t)vol);
}

bool brief_player_spk_eq_get(void)
{
    if (s_spk_eq < 0) {
        uint8_t v = 1;
        nvs_get_u8_def(NVS_KEY_SPK_EQ, 1, &v);
        s_spk_eq = (v != 0) ? 1 : 0;
    }
    return s_spk_eq != 0;
}

bool brief_player_spk_eq_set(bool on)
{
    s_spk_eq = on ? 1 : 0;
    return nvs_set_u8_commit(NVS_KEY_SPK_EQ, (uint8_t)(on ? 1 : 0));
}

/* ---------- 코덱 (BSP ES8311) ---------- */
static esp_codec_dev_handle_t get_spk(void)
{
    if (s_spk == NULL) {
        s_spk = bsp_audio_codec_speaker_init();
        if (s_spk == NULL) {
            ESP_LOGW(TAG, "스피커(ES8311) 초기화 실패");
        }
    }
    return s_spk;
}

static bool spk_open(uint32_t rate)
{
    if (rate < 8000 || rate > 48000) {
        ESP_LOGW(TAG, "지원하지 않는 샘플레이트: %u Hz", (unsigned)rate);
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
        ESP_LOGW(TAG, "스피커 열기 실패 (%d)", r);
        return false;
    }
    s_spk_open = true;
    esp_codec_dev_set_out_vol(spk, brief_player_volume_get());
    return true;
}

static void spk_close(void)
{
    s_spk_open = false;
    if (s_spk != NULL) {
        esp_codec_dev_close(s_spk);
    }
}

/* ---------- 소프트 게인·EQ (기존 audio.c SPKDSP 그대로) ---------- */
typedef struct {
    float b0, b1, b2, a1, a2;
    float z1, z2;
} biquad_t;

static void biquad_reset(biquad_t *f)
{
    f->z1 = 0.0f;
    f->z2 = 0.0f;
}

static inline float biquad_step(biquad_t *f, float x)
{
    const float y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return y;
}

static void biquad_hpf_init(biquad_t *f, uint32_t rate, float cutoff_hz, float q)
{
    if (rate < 8000u) {
        rate = 8000u;
    }
    const float w0 = 6.28318530718f * cutoff_hz / (float)rate;
    const float cw = cosf(w0), sw = sinf(w0);
    const float alpha = sw / (2.0f * q);
    const float a0 = 1.0f + alpha;
    f->b0 = ((1.0f + cw) * 0.5f) / a0;
    f->b1 = -(1.0f + cw) / a0;
    f->b2 = ((1.0f + cw) * 0.5f) / a0;
    f->a1 = (-2.0f * cw) / a0;
    f->a2 = (1.0f - alpha) / a0;
    biquad_reset(f);
}

static void biquad_peak_init(biquad_t *f, uint32_t rate, float center_hz, float q, float gain_db)
{
    if (rate < 8000u) {
        rate = 8000u;
    }
    const float amp = powf(10.0f, gain_db / 40.0f);
    const float w0 = 6.28318530718f * center_hz / (float)rate;
    const float cw = cosf(w0), sw = sinf(w0);
    const float alpha = sw / (2.0f * q);
    const float a0 = 1.0f + alpha / amp;
    f->b0 = (1.0f + alpha * amp) / a0;
    f->b1 = (-2.0f * cw) / a0;
    f->b2 = (1.0f - alpha * amp) / a0;
    f->a1 = (-2.0f * cw) / a0;
    f->a2 = (1.0f - alpha / amp) / a0;
    biquad_reset(f);
}

static inline int16_t soft_limit(int32_t v)
{
    const int32_t knee = 26624;
    const int32_t head = 32767 - knee;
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

static int32_t gain_q8(void)
{
    int vol = brief_player_volume_get();
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    return 256 + ((AUDIO_SOFT_GAIN_MAX_Q8 - 256) * vol) / 100;
}

static void apply_gain(int16_t *buf, int samples, int32_t gq8)
{
    if (buf == NULL || samples <= 0) {
        return;
    }
    for (int i = 0; i < samples; i++) {
        const int32_t v = ((int32_t)buf[i] * gq8 + 128) >> 8;
        buf[i] = soft_limit(v);
    }
}

/* EQ ON 경로: HPF → 프레즌스 → 게인(+페이드) → 소프트 리미터 */
static void apply_eq_voice(int16_t *buf, int samples, biquad_t *hp, biquad_t *pk, int32_t gq8, float fade)
{
    for (int i = 0; i < samples; i++) {
        float y = biquad_step(hp, (float)buf[i]);
        y = biquad_step(pk, y);
        int32_t v = (int32_t)(y >= 0.0f ? (y + 0.5f) : (y - 0.5f));
        v = (int32_t)((float)v * (float)gq8 * fade / 256.0f);
        buf[i] = soft_limit(v);
    }
}

/* ---------- 작업 상태 ---------- */
static volatile bool s_abort = false;
static volatile int s_state = BP_IDLE;
static volatile bool s_busy = false;
static volatile bool s_brief_downloading = false;

static volatile bool s_ding_pending = false;
static bool s_boot_ding_fired = false; /* v2.0.6: 부팅당 1회 부팅 완료 딩동 */
static bool s_alert_pending = false;
typedef struct {
    uint8_t *wav;
    size_t len;
    int repeats;
    char title[48];
    char body[120];
} alert_job_t;
static alert_job_t s_alert;

static bool s_brief_pending = false;
typedef struct {
    bool manual;
    bool wake;      /* 기상 자동 낭독 (딩동 선행) */
    bool cache_ok;  /* today.wav 캐시 먼저 확인 */
    char date[12];  /* YYYY-MM-DD (""=오늘/최신) */
    char url[STATUS_URL_MAX];
} brief_job_t;
static brief_job_t s_brief;

/* v2.0.6: 귀가 환영 안내 작업 — 딩동 1회 후 welcome_audio_url WAV 1회 재생 */
typedef struct {
    char url[STATUS_URL_MAX];
} welcome_job_t;
static bool s_welcome_pending = false;
static welcome_job_t s_welcome;

/* v2.0.15: 마감 분석 듣기 전용 작업 — 웹 [마감 분석 듣기] 버튼에서만 들어온다(귀가 환영과 완전 분리).
 *  팝업 "오늘 마감 분석" + closing_audio_url WAV 1회 재생(딩동 없음) · PSRAM 2.5MB 버퍼는 재생 후 해제. */
typedef struct {
    char url[STATUS_URL_MAX];
} closing_job_t;
static bool s_closing_pending = false;
static closing_job_t s_closing;

static bool s_wake_armed = false;
static char s_wake_day[12] = "";
static int64_t s_wake_arm_ms = 0;
static int64_t s_wake_poll_ms = 0;
static int64_t s_wake_log_ms = 0;
static char s_played_date[12] = "";

static void notify_task(void)
{
    if (s_sem != NULL) {
        xSemaphoreGive(s_sem);
    }
}

static void wait_task(uint32_t ms)
{
    if (s_sem != NULL) {
        xSemaphoreTake(s_sem, pdMS_TO_TICKS(ms));
    } else {
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
}

static void update_idle_state(void)
{
    if (s_busy) {
        return;
    }
    s_state = BP_IDLE;
}

bp_state_t brief_player_state(void)
{
    return (bp_state_t)s_state;
}

bool brief_player_is_busy(void)
{
    return s_busy;
}

const char *brief_player_state_name(void)
{
    switch ((bp_state_t)s_state) {
    case BP_DING:
        return "ding";
    case BP_ALERT:
        return "alert";
    case BP_BRIEF:
        return "brief";
    default:
        return "idle";
    }
}

/* ---------- 효과음: 딩동 ---------- */
static bool tone_write(int freq_hz, int ms, float amp)
{
    const int total = AUDIO_TONE_RATE * ms / 1000;
    const int fade = AUDIO_TONE_RATE * 8 / 1000;
    int pos = 0;
    while (pos < total) {
        if (s_abort) {
            return false;
        }
        int chunk = total - pos;
        if (chunk > TONE_BUF_SAMPLES) {
            chunk = TONE_BUF_SAMPLES;
        }
        if (freq_hz <= 0) {
            memset(s_tone, 0, (size_t)chunk * sizeof(int16_t));
        } else {
            for (int i = 0; i < chunk; i++) {
                const int k = pos + i;
                float env = 1.0f;
                if (k < fade) {
                    env = (float)k / (float)fade;
                } else if (k > total - fade) {
                    env = (float)(total - k) / (float)fade;
                }
                const float v = sinf(2.0f * AUDIO_PI * (float)freq_hz * (float)k / (float)AUDIO_TONE_RATE) * amp * env;
                s_tone[i] = (int16_t)(v * 32767.0f);
            }
            apply_gain(s_tone, chunk, gain_q8());
        }
        if (esp_codec_dev_write(s_spk, s_tone, chunk * 2) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "스피커 쓰기 실패");
            return false;
        }
        pos += chunk;
    }
    return true;
}

/* 스피커를 한 번만 열고 140ms 무음 워밍업(앰프 기동) 뒤 딩(1318Hz) → 동(1046Hz) */
static bool play_dingdong_once(void)
{
    if (brief_player_volume_get() <= 0) {
        return false; /* 음소거 0%는 울리지 않는다 */
    }
    if (!bufs_ensure() || get_spk() == NULL || !spk_open(AUDIO_TONE_RATE)) {
        return false;
    }
    const bool ok = tone_write(0, 140, 0.0f) && tone_write(1318, 170, 0.42f) && tone_write(0, 40, 0.0f) &&
                    tone_write(1046, 260, 0.42f) && tone_write(0, 50, 0.0f);
    spk_close();
    return ok;
}

/* ---------- WAV 소스 ---------- */
typedef struct {
    int kind; /* 0 = 메모리, 1 = 파일 */
    const uint8_t *mem;
    size_t mem_len;
    size_t mem_pos;
    FILE *fp;
} wav_src_t;

typedef struct {
    uint16_t format;
    uint16_t channels;
    uint16_t bits;
    uint32_t rate;
    uint32_t data_remaining;
} wav_info_t;

typedef enum { WAV_OK = 0, WAV_ERR, WAV_ABORT } wav_res_t;

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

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
        } else {
            r = (int)fread(dst + got, 1, (size_t)(n - got), s->fp);
            if (r <= 0) {
                break;
            }
        }
        got += r;
    }
    return got;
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

static bool parse_wav_header(wav_src_t *s, wav_info_t *info)
{
    uint8_t hdr[12];
    if (src_read(s, hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        return false;
    }
    bool have_fmt = false;
    for (int guard = 0; guard < 16; guard++) {
        uint8_t ch[8];
        if (src_read(s, ch, 8) != 8) {
            return false;
        }
        const uint32_t sz = rd_le32(ch + 4);
        if (memcmp(ch, "fmt ", 4) == 0) {
            uint8_t fmt[40];
            const int take = (sz < sizeof(fmt)) ? (int)sz : (int)sizeof(fmt);
            if (take < 16 || src_read(s, fmt, take) != take) {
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
            info->data_remaining = (sz == 0 || sz == WAV_DATA_UNKNOWN) ? WAV_DATA_UNKNOWN : sz;
            return true;
        } else {
            src_skip(s, sz + (sz & 1u));
        }
    }
    return false;
}

/* WAV 하나를 끝까지 재생한다. s_abort 가 서면 WAV_ABORT 로 빠져나온다. */
static wav_res_t play_wav_src(wav_src_t *src)
{
    if (!bufs_ensure()) {
        return WAV_ERR;
    }
    wav_info_t w;
    memset(&w, 0, sizeof(w));
    if (!parse_wav_header(src, &w)) {
        ESP_LOGW(TAG, "WAV 헤더를 읽지 못했습니다");
        return WAV_ERR;
    }
    if (w.format != 1 || (w.bits != 16 && w.bits != 8) || (w.channels != 1 && w.channels != 2) || w.rate < 8000 ||
        w.rate > 48000) {
        ESP_LOGW(TAG, "지원하지 않는 WAV (fmt=%u %ubit %uch %uHz)", w.format, w.bits, w.channels, (unsigned)w.rate);
        return WAV_ERR;
    }
    esp_codec_dev_handle_t spk = get_spk();
    if (spk == NULL || !spk_open(w.rate)) {
        return WAV_ERR;
    }
    const bool eq_on = brief_player_spk_eq_get();
    biquad_t eq_hp, eq_pk;
    if (eq_on) {
        biquad_hpf_init(&eq_hp, w.rate, SPK_HPF_CUTOFF_HZ, SPK_HPF_Q);
        biquad_peak_init(&eq_pk, w.rate, SPK_PRESENCE_HZ, SPK_PRESENCE_Q, SPK_PRESENCE_DB);
    }
    const int bytes_per_sample = w.bits / 8;
    const int frame = (int)w.channels * bytes_per_sample;
    const int want_max = (HTTP_BUF / frame) * frame;
    uint32_t played = 0;
    wav_res_t res = WAV_OK;

    while (res == WAV_OK) {
        if (s_abort) {
            res = WAV_ABORT;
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
        } else if (w.bits == 16) {
            const int16_t *in = (const int16_t *)s_in;
            for (int i = 0; i < frames; i++) {
                s_mono[i] = (int16_t)(((int)in[2 * i] + (int)in[2 * i + 1]) / 2);
            }
            out16 = s_mono;
            out_bytes = frames * 2;
        } else if (w.channels == 1) {
            for (int i = 0; i < frames; i++) {
                s_mono[i] = (int16_t)(((int)s_in[i] - 128) << 8);
            }
            out16 = s_mono;
            out_bytes = frames * 2;
        } else {
            for (int i = 0; i < frames; i++) {
                const int a = (int)s_in[2 * i] - 128;
                const int b = (int)s_in[2 * i + 1] - 128;
                s_mono[i] = (int16_t)(((a + b) / 2) << 8);
            }
            out16 = s_mono;
            out_bytes = frames * 2;
        }
        const int32_t gq8 = gain_q8();
        if (gq8 > 0) {
            if (eq_on) {
                apply_eq_voice(out16, frames, &eq_hp, &eq_pk, gq8, 1.0f);
            } else {
                apply_gain(out16, frames, gq8);
            }
        } else {
            memset(out16, 0, (size_t)out_bytes);
        }
        if (esp_codec_dev_write(spk, out16, out_bytes) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "스피커 쓰기 실패");
            res = WAV_ERR;
            break;
        }
        played += (uint32_t)frames;
        if (w.data_remaining != WAV_DATA_UNKNOWN) {
            w.data_remaining -= (uint32_t)(frames * frame);
        }
    }
    spk_close();
    if (res == WAV_OK && played == 0) {
        ESP_LOGW(TAG, "WAV에 재생할 데이터가 없습니다");
        res = WAV_ERR;
    }
    return res;
}

static wav_res_t play_wav_memory(const uint8_t *wav, size_t len)
{
    if (wav == NULL || len < 44) {
        return WAV_ERR;
    }
    wav_src_t src;
    memset(&src, 0, sizeof(src));
    src.kind = 0;
    src.mem = wav;
    src.mem_len = len;
    return play_wav_src(&src);
}

/* ---------- HTTPS WAV 다운로드 (PSRAM 2.5MB, 1회만 받는다) ---------- */
static int64_t http_fetch_headers_retry(esp_http_client_handle_t cli)
{
    int64_t r = 0;
    for (int i = 0; i <= 2; i++) {
        r = esp_http_client_fetch_headers(cli);
        if (r != -(int64_t)ESP_ERR_HTTP_EAGAIN) {
            break;
        }
    }
    return r;
}

static uint8_t *http_download_wav(const char *url, size_t *len_out)
{
    if (len_out) {
        *len_out = 0;
    }
    if (url == NULL || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) {
        return NULL;
    }
    esp_http_client_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.url = url;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 30000;
    cfg.buffer_size = HTTP_BUF;
    cfg.buffer_size_tx = HTTP_BUF;
    cfg.max_redirection_count = 5;
    cfg.user_agent = "gonibot/" FW_VERSION;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        return NULL;
    }
    if (esp_http_client_open(cli, 0) != ESP_OK) {
        esp_http_client_cleanup(cli);
        return NULL;
    }
    (void)http_fetch_headers_retry(cli);
    const int status = esp_http_client_get_status_code(cli);
    if (status != 200) {
        ESP_LOGW(TAG, "WAV 응답 HTTP %d", status);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)big_alloc(AUDIO_WAV_BUF_MAX);
    if (buf == NULL) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return NULL;
    }
    size_t got = 0;
    int eagain = 0;
    bool ok = true;
    while (got < AUDIO_WAV_BUF_MAX) {
        if (s_abort) {
            ok = false;
            break;
        }
        const size_t remain = AUDIO_WAV_BUF_MAX - got;
        const int want = (remain > HTTP_RX_CHUNK) ? HTTP_RX_CHUNK : (int)remain;
        errno = 0;
        const int r = esp_http_client_read(cli, (char *)(buf + got), want);
        if (r < 0) {
            if (r == -ESP_ERR_HTTP_EAGAIN && eagain < HTTP_EAGAIN_RETRY) {
                eagain++;
                continue;
            }
            ok = false;
            break;
        }
        if (r == 0) {
            break;
        }
        eagain = 0;
        got += (size_t)r;
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    if (!ok || got < 64 || memcmp(buf, "RIFF", 4) != 0) {
        heap_caps_free(buf);
        return NULL;
    }
    if (len_out) {
        *len_out = got;
    }
    return buf;
}

/* ---------- 날짜 도우미 ---------- */
static void today_kst(char *out, size_t len)
{
    out[0] = '\0';
    if (!timesync_valid()) {
        return;
    }
    struct tm t;
    memset(&t, 0, sizeof(t));
    timesync_kst_tm(&t);
    snprintf(out, len, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

static void mark_played(const char *date)
{
    if (date == NULL || date[0] == '\0') {
        return;
    }
    snprintf(s_played_date, sizeof(s_played_date), "%s", date);
    /* v2.0.21: NVS → SD 파일. audio_task 가 PSRAM 스택이라 NVS(SPI 플래시) 호출 금지.
     * SD 가 없으면 RAM 값만 유지된다(재부팅 시 하루 1회 보장이 풀릴 수 있음 — SD 캐시와 같은 전제). */
    (void)sd_brief_played_save(date);
}

bool brief_player_brief_played_today(void)
{
    char today[12];
    today_kst(today, sizeof(today));
    return today[0] != '\0' && strcmp(s_played_date, today) == 0;
}

bool brief_player_brief_downloading(void)
{
    return s_brief_downloading;
}

/* ---------- 브리핑 작업 ---------- */
static void snapshot_get(void)
{
    if (s_st == NULL) {
        s_st = (status_snapshot_t *)big_alloc(sizeof(status_snapshot_t));
        if (s_st == NULL) {
            return;
        }
    }
    status_client_get(s_st);
}

static void do_brief_job(const brief_job_t *job)
{
    const int64_t t0 = esp_timer_get_time() / 1000;
    char today[12];
    today_kst(today, sizeof(today));
    char date[12];
    snprintf(date, sizeof(date), "%s", (job->date[0] != '\0') ? job->date : today);
    char url[STATUS_URL_MAX] = "";
    snprintf(url, sizeof(url), "%s", job->url);

    if (url[0] == '\0' || date[0] == '\0') {
        snapshot_get();
        if (s_st != NULL && s_st->valid) {
            if (url[0] == '\0') {
                snprintf(url, sizeof(url), "%s", s_st->briefing_audio_url);
            }
            if (date[0] == '\0') {
                snprintf(date, sizeof(date), "%s", (s_st->briefing_date[0] != '\0') ? s_st->briefing_date : today);
            }
        }
    }
    if (url[0] == '\0') {
        sd_log("BRIEF", "FAIL 브리핑 오디오 주소가 아직 없습니다 (%s)", job->manual ? "수동" : "기상");
        if (job->manual) {
            ui_show_popup("아침 브리핑", "아직 오늘 브리핑 오디오가 올라오지 않았어요.", 8000);
        }
        return;
    }

    uint8_t *wav = NULL;
    size_t len = 0;
    bool from_cache = false;
    if (job->cache_ok && today[0] != '\0' && strcmp(date, today) == 0) {
        wav = sd_brief_cache_load(date, &len);
        if (wav != NULL) {
            from_cache = true;
        }
    }
    if (wav == NULL) {
        s_brief_downloading = true;
        sd_log("BRIEF", "다운로드 date=%s url=%.90s", date, url);
        wav = http_download_wav(url, &len);
        s_brief_downloading = false;
        if (wav != NULL && today[0] != '\0' && strcmp(date, today) == 0) {
            if (sd_brief_cache_save(date, wav, len)) {
                sd_log("SD", "브리핑 캐시 저장 briefing/today.wav (%uKB)", (unsigned)(len / 1024));
            }
        }
    }
    if (wav == NULL) {
        sd_log("BRIEF", "FAIL WAV 받기 실패 date=%s %s", date, s_abort ? "(중단)" : "");
        return;
    }
    if (!from_cache) {
        sd_log("BRIEF", "WAV 수신 %uKB date=%s → 재생", (unsigned)(len / 1024), date);
    } else {
        sd_log("BRIEF", "캐시 재생 briefing/today.wav (%uKB) date=%s", (unsigned)(len / 1024), date);
    }

    if (job->wake && !s_abort) {
        (void)play_dingdong_once();
    }
    wav_res_t st = WAV_ERR;
    if (!s_abort) {
        st = play_wav_memory(wav, len);
    }
    heap_caps_free(wav);
    const int ms = (int)((esp_timer_get_time() / 1000) - t0);
    if (st == WAV_OK) {
        sd_log("BRIEF", "OK date=%s %s %dms", date, from_cache ? "cache" : "download", ms);
        if (today[0] != '\0' && strcmp(date, today) == 0) {
            mark_played(date);
        }
    } else if (st == WAV_ABORT || s_abort) {
        sd_log("BRIEF", "ABORT 재생 중단 date=%s %dms", date, ms);
    } else {
        sd_log("BRIEF", "FAIL 재생 실패 date=%s %dms", date, ms);
    }
}

/* ---------- v2.0.6 귀가 환영 안내 작업 ----------
 * 딩동 1회 → welcome_audio_url WAV 1회 재생(브리핑처럼 2.5MB PSRAM 버퍼에 받아 재생한 뒤 해제).
 * 다운로드 실패·주소 없음이어도 딩동은 울린다. */
static void do_welcome_job(const welcome_job_t *job)
{
    if (s_abort) {
        return;
    }
    (void)play_dingdong_once(); /* 음소거 0%·스피커 오류여도 아래 WAV 시도는 그대로 둔다 */
    if (job->url[0] == '\0' || s_abort) {
        sd_log("WELCOME", "딩동 1회 (오디오 주소 없음)");
        return;
    }
    const int64_t t0 = esp_timer_get_time() / 1000;
    sd_log("WELCOME", "다운로드 url=%.90s", job->url);
    size_t len = 0;
    uint8_t *wav = http_download_wav(job->url, &len);
    if (wav == NULL) {
        sd_log("WELCOME", "FAIL WAV 받기 실패 — 딩동만 재생");
        return;
    }
    sd_log("WELCOME", "WAV 수신 %uKB → 재생", (unsigned)(len / 1024));
    wav_res_t st = WAV_ERR;
    if (!s_abort) {
        st = play_wav_memory(wav, len);
    }
    heap_caps_free(wav);
    const int ms = (int)((esp_timer_get_time() / 1000) - t0);
    if (st == WAV_OK) {
        sd_log("WELCOME", "OK %dms", ms);
    } else if (st == WAV_ABORT || s_abort) {
        sd_log("WELCOME", "ABORT 재생 중단 %dms", ms);
    } else {
        sd_log("WELCOME", "FAIL 재생 실패 %dms", ms);
    }
}

/* ---------- v2.0.15 마감 분석 듣기 전용 작업 ----------
 * 딩동 없이 closing_audio_url WAV 1회 재생(브리핑·귀가 환영과 같은 2.5MB PSRAM 버퍼에 받아 재생 후 해제).
 * 재생 경로는 귀가 환영(welcome_*)과 완전히 분리되어 있고 같은 오디오 태스크·반이중 버스 게이트를 공유한다. */
static void do_closing_job(const closing_job_t *job)
{
    if (s_abort) {
        return;
    }
    if (job->url[0] == '\0') {
        sd_log("CLOSING", "FAIL 마감 분석 오디오 주소 없음");
        return;
    }
    const int64_t t0 = esp_timer_get_time() / 1000;
    sd_log("CLOSING", "다운로드 url=%.90s", job->url);
    size_t len = 0;
    uint8_t *wav = http_download_wav(job->url, &len);
    if (wav == NULL) {
        sd_log("CLOSING", "FAIL WAV 받기 실패");
        return;
    }
    sd_log("CLOSING", "WAV 수신 %uKB → 재생", (unsigned)(len / 1024));
    wav_res_t st = WAV_ERR;
    if (!s_abort) {
        st = play_wav_memory(wav, len);
    }
    heap_caps_free(wav);
    const int ms = (int)((esp_timer_get_time() / 1000) - t0);
    if (st == WAV_OK) {
        sd_log("CLOSING", "OK %dms", ms);
    } else if (st == WAV_ABORT || s_abort) {
        sd_log("CLOSING", "ABORT 재생 중단 %dms", ms);
    } else {
        sd_log("CLOSING", "FAIL 재생 실패 %dms", ms);
    }
}

/* ---------- 기상 브리핑 대기 ---------- */
static void poll_wake_armed(void)
{
    if (!s_wake_armed) {
        return;
    }
    const int64_t now = esp_timer_get_time() / 1000;
    if (now - s_wake_poll_ms < 5000) {
        return;
    }
    s_wake_poll_ms = now;
    char today[12];
    today_kst(today, sizeof(today));
    if (today[0] == '\0') {
        return;
    }
    if (strcmp(today, s_wake_day) != 0) {
        s_wake_armed = false;
        return;
    }
    /* v2.0.24: 대기 만료 6시간 → 15분. 이른 아침 뒤척임으로 대기가 걸린 뒤 몇 시간 뒤 브리핑이 도착하면
     *  가만히 누워 있어도 즉시 낭독되던 오발동을 막는다. */
    if (now - s_wake_arm_ms > 15LL * 60 * 1000) {
        sd_log("BRIEF", "기상 브리핑 대기 만료(15분) date=%s", today);
        s_wake_armed = false;
        return;
    }
    const csi_opts_t op = csi_motion_get_opts();
    if (!op.brief_wake) {
        s_wake_armed = false;
        return;
    }
    if (strcmp(s_played_date, today) == 0) {
        s_wake_armed = false;
        return;
    }
    snapshot_get();
    if (s_st == NULL || !s_st->valid) {
        return;
    }
    if (strcmp(s_st->briefing_date, today) == 0 && s_st->briefing_audio_url[0] != '\0') {
        xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100));
        memset(&s_brief, 0, sizeof(s_brief));
        s_brief.manual = false;
        s_brief.wake = true;
        s_brief.cache_ok = true;
        snprintf(s_brief.date, sizeof(s_brief.date), "%s", today);
        snprintf(s_brief.url, sizeof(s_brief.url), "%s", s_st->briefing_audio_url);
        s_brief_pending = true;
        s_wake_armed = false;
        xSemaphoreGive(s_mtx);
        sd_log("BRIEF", "오늘(%s) 브리핑 도착 — 기상 낭독 시작", today);
        notify_task();
    } else if (now - s_wake_log_ms > 60000) {
        s_wake_log_ms = now;
        sd_log("BRIEF", "오늘(%s) 브리핑 대기 중 (gist date=%.10s, url=%s)", today,
               s_st->briefing_date[0] ? s_st->briefing_date : "없음", s_st->briefing_audio_url[0] ? "있음" : "없음");
    }
}

/* ---------- 오디오 태스크 ---------- */
static bool take_ding(void)
{
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100));
    const bool d = s_ding_pending;
    s_ding_pending = false;
    xSemaphoreGive(s_mtx);
    return d;
}

static bool take_alert(alert_job_t *out)
{
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100));
    const bool a = s_alert_pending;
    if (a) {
        *out = s_alert;
        memset(&s_alert, 0, sizeof(s_alert));
        s_alert_pending = false;
    }
    xSemaphoreGive(s_mtx);
    return a;
}

static bool take_brief(brief_job_t *out)
{
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100));
    const bool b = s_brief_pending;
    if (b) {
        *out = s_brief;
        memset(&s_brief, 0, sizeof(s_brief));
        s_brief_pending = false;
    }
    xSemaphoreGive(s_mtx);
    return b;
}

/* v2.0.6: 귀가 환영 안내 작업 꺼내기 */
static bool take_welcome(welcome_job_t *out)
{
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100));
    const bool w = s_welcome_pending;
    if (w) {
        *out = s_welcome;
        memset(&s_welcome, 0, sizeof(s_welcome));
        s_welcome_pending = false;
    }
    xSemaphoreGive(s_mtx);
    return w;
}

/* v2.0.15: 마감 분석 듣기 작업 꺼내기 */
static bool take_closing(closing_job_t *out)
{
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100));
    const bool c = s_closing_pending;
    if (c) {
        *out = s_closing;
        memset(&s_closing, 0, sizeof(s_closing));
        s_closing_pending = false;
    }
    xSemaphoreGive(s_mtx);
    return c;
}

static void clear_pending_all(void)
{
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200));
    s_ding_pending = false;
    if (s_alert_pending && s_alert.wav != NULL) {
        heap_caps_free(s_alert.wav);
    }
    memset(&s_alert, 0, sizeof(s_alert));
    s_alert_pending = false;
    s_brief_pending = false;
    s_welcome_pending = false;
    s_closing_pending = false;
    s_wake_armed = false;
    xSemaphoreGive(s_mtx);
}

static void audio_task(void *arg)
{
    (void)arg;
    (void)bufs_ensure();
    while (true) {
        if (s_abort) {
            s_abort = false;
            clear_pending_all();
            if (s_busy) {
                /* 현재 재생 루프가 s_abort를 보고 스스로 빠져나온다 — 여기서는 다음 루프에 정리 */
            }
        }

        /* 1순위: 딩동 */
        if (take_ding()) {
            s_busy = true;
            s_state = BP_DING;
            audio_bus_take(); /* v2.0.7: 잠꼬대 녹음 마이크가 닫힐 때까지 기다렸다 스피커를 연다 */
            (void)play_dingdong_once();
            audio_bus_give();
            s_busy = false;
            update_idle_state();
            continue;
        }

        /* 2순위: 알림 (딩동 → WAV repeats회) */
        alert_job_t aj;
        if (take_alert(&aj)) {
            s_busy = true;
            s_state = BP_ALERT;
            if (aj.title[0] || aj.body[0]) {
                ui_show_popup(aj.title, aj.body, NTFY_POPUP_MS);
            }
            sd_log("NTFY", "알림 재생 시작: %.40s (%d회, %uKB)", aj.title[0] ? aj.title : aj.body, aj.repeats,
                   (unsigned)(aj.len / 1024));
            audio_bus_take();
            if (!s_abort) {
                (void)play_dingdong_once();
            }
            wav_res_t last = WAV_OK;
            if (aj.wav != NULL && aj.len >= 64) {
                for (int r = 0; r < aj.repeats && !s_abort; r++) {
                    last = play_wav_memory(aj.wav, aj.len);
                    if (last != WAV_OK) {
                        break;
                    }
                }
            }
            audio_bus_give();
            if (aj.wav != NULL) {
                heap_caps_free(aj.wav);
            }
            sd_log("NTFY", "알림 %s (%s)", s_abort ? "중단(터치·버튼)" : (last == WAV_OK ? "완료" : "재생오류"),
                   aj.title[0] ? aj.title : "");
            s_busy = false;
            update_idle_state();
            continue;
        }

        /* 2.5순위: 귀가 환영 안내 (v2.0.6 — 딩동 1회 → welcome WAV 1회) */
        welcome_job_t wj;
        if (take_welcome(&wj)) {
            s_busy = true;
            s_state = BP_BRIEF; /* 재생 중 중단·표시는 브리핑과 같은 경로를 쓴다 */
            audio_bus_take();
            do_welcome_job(&wj);
            audio_bus_give();
            s_busy = false;
            update_idle_state();
            continue;
        }

        /* 2.6순위: 마감 분석 듣기 (v2.0.15 — 웹 버튼 전용, 딩동 없이 closing WAV 1회) */
        closing_job_t cj;
        if (take_closing(&cj)) {
            s_busy = true;
            s_state = BP_BRIEF; /* 재생 중 중단·표시는 브리핑과 같은 경로를 쓴다 */
            audio_bus_take();
            do_closing_job(&cj);
            audio_bus_give();
            s_busy = false;
            update_idle_state();
            continue;
        }

        /* 3순위: 아침 브리핑 */
        brief_job_t bj;
        if (take_brief(&bj)) {
            s_busy = true;
            s_state = BP_BRIEF;
            audio_bus_take();
            do_brief_job(&bj);
            audio_bus_give();
            s_busy = false;
            update_idle_state();
            continue;
        }

        poll_wake_armed();
        if (take_brief(&bj)) {
            s_busy = true;
            s_state = BP_BRIEF;
            audio_bus_take();
            do_brief_job(&bj);
            audio_bus_give();
            s_busy = false;
            update_idle_state();
            continue;
        }

        update_idle_state();
        wait_task(1000);
    }
}

/* ---------- 공개 API ---------- */
bool brief_player_play_alert(uint8_t *wav, size_t len, int repeats, const char *title, const char *body)
{
    if (s_mtx == NULL) {
        return false;
    }
    if (repeats <= 0) {
        repeats = 1;
    }
    if (repeats > 10) {
        repeats = 10;
    }
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200));
    if (s_alert_pending && s_alert.wav != NULL) {
        heap_caps_free(s_alert.wav); /* 아직 재생 전인 이전 알림은 새 알림으로 교체 */
    }
    memset(&s_alert, 0, sizeof(s_alert));
    s_alert.wav = wav;
    s_alert.len = (wav != NULL) ? len : 0;
    s_alert.repeats = repeats;
    snprintf(s_alert.title, sizeof(s_alert.title), "%s", (title != NULL) ? title : "");
    snprintf(s_alert.body, sizeof(s_alert.body), "%s", (body != NULL) ? body : "");
    s_alert_pending = true;
    s_abort = false;
    xSemaphoreGive(s_mtx);
    notify_task();
    return true;
}

void brief_player_play_dingdong(void)
{
    s_ding_pending = true;
    notify_task();
}

/* v2.0.6: 부팅/재부팅 완료 딩동 — 부팅당 1회만 울린다 (지연 초기화 직후 호출) */
void brief_player_play_boot_ding(void)
{
    if (s_boot_ding_fired) {
        return;
    }
    s_boot_ding_fired = true;
    s_ding_pending = true;
    notify_task();
}

/* v2.0.6: 귀가 환영 안내 — 딩동 1회 후 welcome_audio_url WAV 1회 재생 */
bool brief_player_play_welcome(const char *url)
{
    if (s_mtx == NULL) {
        return false;
    }
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200));
    memset(&s_welcome, 0, sizeof(s_welcome));
    if (url != NULL) {
        snprintf(s_welcome.url, sizeof(s_welcome.url), "%s", url);
    }
    s_welcome_pending = true;
    s_abort = false;
    xSemaphoreGive(s_mtx);
    notify_task();
    return true;
}

/* v2.0.15: 마감 분석 듣기 전용 — 팝업 "오늘 마감 분석" + closing WAV 1회 재생.
 *  귀가 환영(welcome_*)과 완전히 분리된 경로다. url 이 비면 팝업 안내만 띄우고 false. */
bool brief_player_play_closing(const char *url, const char *text, const char *title)
{
    const char *popup_title = (title != NULL && title[0] != '\0') ? title : "마감 분석";
    if (url == NULL || url[0] == '\0' ||
        (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) {
        ui_show_popup(popup_title, "마감 분석 음성이 아직 없어요.", 8000);
        sd_log("CLOSING", "마감 분석 음성 없음 — 팝업 안내");
        return false;
    }
    if (s_mtx == NULL) {
        return false;
    }
    if (text != NULL && text[0] != '\0') {
        ui_show_popup(popup_title, text, CLOSING_POPUP_MS);
    } else {
        ui_show_popup(popup_title, "마감 분석 음성을 재생합니다.", CLOSING_POPUP_MS);
    }
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200));
    memset(&s_closing, 0, sizeof(s_closing));
    snprintf(s_closing.url, sizeof(s_closing.url), "%s", url);
    s_closing_pending = true;
    s_abort = false;
    xSemaphoreGive(s_mtx);
    sd_log("CLOSING", "마감 분석 재생 요청 — 팝업 30초 + WAV 1회");
    notify_task();
    return true;
}

/* v2.0.22: 웹 [마감 분석 듣기](api_closing_play_post)와 ntfy play_closing 명령의 공용 경로.
 *  5분 폴링을 기다리지 않고 즉시 Gist 재조회(최대 STATUS_CLOSING_REFRESH_WAIT_MS) 후 가장 최근
 *  closing_* 를 1회 재생한다(자정 넘김 허용). 스냅샷(~4KB)은 PSRAM(실패 시 내부) — 호출자 스택 보호.
 *  호출자는 최대 9초 대기할 수 있다(refresh_now 는 notify+대기만 하며 NVS·플래시 쓰기는 없다). */
bool brief_player_play_closing_latest(const char *source, brief_closing_result_t *out)
{
    brief_closing_result_t res;
    memset(&res, 0, sizeof(res));
    snprintf(res.title, sizeof(res.title), "마감 분석");
    const char *src = (source != NULL && source[0] != '\0') ? source : "마감 분석";
    res.refreshed = status_client_refresh_now(STATUS_CLOSING_REFRESH_WAIT_MS);
    status_snapshot_t *st = (status_snapshot_t *)heap_caps_calloc(1, sizeof(*st), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (st == NULL) {
        st = (status_snapshot_t *)calloc(1, sizeof(*st));
    }
    today_kst(res.today, sizeof(res.today));
    if (st != NULL) {
        status_client_get(st);
        snprintf(res.date, sizeof(res.date), "%s", st->closing_date);
        /* v2.0.16: 자정 넘김 허용 — 날짜가 오늘이 아니어도 가장 최근 마감 분석을 재생한다. */
        res.ready = st->valid && st->closing_audio_url[0] != '\0';
        if (st->closing_date[0] != '\0' && res.today[0] != '\0' && strcmp(st->closing_date, res.today) == 0) {
            snprintf(res.title, sizeof(res.title), "오늘 마감 분석");
        } else if (strlen(st->closing_date) == 10) {
            int m = atoi(st->closing_date + 5);
            int d = atoi(st->closing_date + 8);
            if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
                snprintf(res.title, sizeof(res.title), "%d월 %d일 마감 분석", m, d);
            }
        }
        if (res.ready) {
            res.started = brief_player_play_closing(st->closing_audio_url, st->closing_text, res.title);
        } else {
            char body[128];
            if (!st->valid) {
                snprintf(body, sizeof(body), "상태를 불러오지 못했어요. 잠시 뒤 다시 눌러 주세요.");
            } else {
                snprintf(body, sizeof(body), "마감 분석 음성이 아직 없어요.");
            }
            ui_show_popup(res.title, body, 8000);
        }
        sd_log("CLOSING", "%s — Gist 즉시 갱신 %s · %s (date=%s, valid=%d)", src,
               res.refreshed ? "OK" : "실패/타임아웃",
               res.ready ? (res.started ? "마감 분석 재생 요청" : "재생 요청 실패") : "마감 분석 음성 없음",
               res.date[0] ? res.date : "없음", st->valid ? 1 : 0);
        heap_caps_free(st);
    } else {
        ui_show_popup(res.title, "메모리가 부족해 상태를 읽지 못했어요.", 8000);
        sd_log("CLOSING", "FAIL %s — 스냅샷 할당 실패", src);
    }
    if (out != NULL) {
        *out = res;
    }
    return res.started;
}

void brief_player_play_briefing_manual(void)
{
    if (s_mtx == NULL) {
        return;
    }
    xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200));
    memset(&s_brief, 0, sizeof(s_brief));
    s_brief.manual = true;
    s_brief.wake = false;
    s_brief.cache_ok = true;
    s_brief_pending = true;
    s_abort = false;
    xSemaphoreGive(s_mtx);
    notify_task();
}

void brief_player_wake_briefing(void)
{
#if BRIEF_AUTOPLAY
    if (!timesync_valid()) {
        return;
    }
    char today[12];
    today_kst(today, sizeof(today));
    if (today[0] == '\0') {
        return;
    }
    if (strcmp(s_played_date, today) == 0) {
        sd_log("BRIEF", "오늘(%s) 브리핑은 이미 읽었음 — 기상 자동 낭독 생략", today);
        return;
    }
    const csi_opts_t op = csi_motion_get_opts();
    if (!op.brief_wake) {
        return;
    }
    snprintf(s_wake_day, sizeof(s_wake_day), "%s", today);
    s_wake_arm_ms = esp_timer_get_time() / 1000;
    s_wake_poll_ms = 0;
    s_wake_armed = true;
    sd_log("BRIEF", "기상 감지 — 오늘(%s) 브리핑 대기 시작 (도착하면 1회 낭독)", today);
    notify_task();
#else
    (void)s_wake_armed;
#endif
}

void brief_player_abort(void)
{
    s_abort = true;
    notify_task();
}

void brief_player_init(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    if (s_sem == NULL) {
        s_sem = xSemaphoreCreateBinary();
    }
    if (s_bus_mtx == NULL) {
        s_bus_mtx = xSemaphoreCreateMutex();
    }
    (void)brief_player_volume_get();
    (void)brief_player_spk_eq_get();
    /* v2.0.21: 재생 날짜는 SD 파일 우선, 없으면 기존 NVS 값으로 마이그레이션(읽기만, 내부 스택인 init 에서) */
    if (!sd_brief_played_load(s_played_date, sizeof(s_played_date))) {
        nvs_get_str_copy(NVS_KEY_BRIEF_PLAY, s_played_date, sizeof(s_played_date));
    }
    if (s_st == NULL) {
        s_st = (status_snapshot_t *)big_alloc(sizeof(status_snapshot_t));
    }
    /* v2.0.21: PSRAM 스택으로 이전해 내부 SRAM 16KB 확보 (실패 시 내부 SRAM 폴백).
     * audio_task 안의 NVS 호출을 전부 제거했다: 재생 날짜는 SD 파일, 볼륨/EQ 는 init 에서
     * RAM 캐시에 올려둔 뒤 읽기만 한다. HTTPS·SD·I2S 재생은 PSRAM 스택에서 안전하다.
     * 이 태스크 안에 앞으로도 NVS·OTA·플래시 파일시스템 호출을 넣지 않는다. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(audio_task, "bpaudio", 16384, NULL, 5, NULL, tskNO_AFFINITY,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(audio_task, "bpaudio", 16384, NULL, 5, NULL);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "오디오 태스크 생성 실패");
    } else {
        ESP_LOGI(TAG, "스피커·브리핑 플레이어 준비 (vol %d%%, eq %s)", brief_player_volume_get(),
                 brief_player_spk_eq_get() ? "ON" : "OFF");
    }
}
