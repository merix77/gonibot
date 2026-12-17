/* 고니봇 음성 기능 — 녹음·STT·음성메모·브리핑 낭독·"고니야" 호출어 (v0.4.0) */
#include "voice.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_config.h"
#include "audio.h"
#include "memo_store.h"
#include "oai_key.h"
#include "status_client.h"
#include "ui.h"
#include "wifi_mgr.h"

static const char *TAG = "voice";

#define KEY3_GPIO GPIO_NUM_18
#define KEY3_DEBOUNCE_MS 60

#define HOTWORD_FRAME_SAMPLES (AUDIO_REC_RATE * 30 / 1000) /* 30ms = 480 샘플 */
#define WAKE_PRE_MS           400   /* 호출어 앞부분("고니"가 시작되기 전 여유) */
#define WAKE_POST_MS          900   /* v0.4.7: 1400 → 900 (호출어 뒤 여유. 무음이 이어지면 더 일찍 끊는다) */
#define WAKE_MIN_POST_MS      400   /* v0.4.7: 이만큼은 반드시 녹음해 "고니야" 뒷부분이 잘리지 않게 */
#define WAKE_SILENCE_MS       450   /* v0.4.7: 연속 무음이 이만큼 이어지면 녹음을 즉시 끝내고 STT로 넘어간다 */
#define WAKE_COOLDOWN_MS      800   /* v0.4.7: 호출어 아님 판정 후 다시 듣기 시작할 때까지 (1500틱=1.5초 → 0.8초) */
#define VOICE_VAD_MIN_RMS     400   /* v0.4.7: 700 → 400 (2~3m 거리 말소리. 게인 33dB와 함께 맞춤) */
#define VOICE_SPEECH_RMS      500   /* v0.4.7: 900 → 500 (원거리 말소리를 침묵으로 오판해 녹음을 취소하지 않게) */

typedef enum {
    CMD_NONE = 0,
    CMD_RECORD_START,
    CMD_RECORD_STOP,
    CMD_RECORD_CANCEL,
    CMD_RECORD_TOGGLE,
    CMD_PLAY_MEMO,
    CMD_DINGDONG,
    CMD_BRIEFING,
    CMD_KEY_PRESS,
} voice_cmd_t;

typedef struct {
    int cmd;
    int arg;
} voice_msg_t;

static QueueHandle_t s_q = NULL;
static SemaphoreHandle_t s_st_mtx = NULL;
static TaskHandle_t s_voice_task = NULL;
static TaskHandle_t s_key_task = NULL;

static voice_status_t s_status;
static volatile bool s_recording = false;
static volatile bool s_hotword = false;

/* PSRAM 버퍼 (부팅 때 한 번 할당) */
static uint8_t *s_rec_buf = NULL; /* 44 + 16k*2*10 = 320,044 bytes */
static uint8_t *s_wake_buf = NULL; /* 44 + (400+1400)ms = 57,644 bytes */
static int16_t *s_pre_ring = NULL; /* 400ms = 6,400 samples */

static void *alloc_big(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(n, MALLOC_CAP_8BIT);
    }
    return p;
}

/* ---------- 상태 (뮤텍스 보호) ---------- */

static void st_set_state(const char *state, bool recording)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        snprintf(s_status.state, sizeof(s_status.state), "%s", state);
        s_status.recording = recording;
        xSemaphoreGive(s_st_mtx);
    }
}

static void st_set_error(const char *err)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        snprintf(s_status.last_error, sizeof(s_status.last_error), "%s", (err == NULL) ? "" : err);
        xSemaphoreGive(s_st_mtx);
    }
}

static void st_set_text(const char *text)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        snprintf(s_status.last_text, sizeof(s_status.last_text), "%s", (text == NULL) ? "" : text);
        xSemaphoreGive(s_st_mtx);
    }
}

static void st_set_memo_id(int id)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_status.last_memo_id = id;
        xSemaphoreGive(s_st_mtx);
    }
}

static void st_set_record_sec(int sec)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_status.record_sec = sec;
        xSemaphoreGive(s_st_mtx);
    }
}

/* v0.4.7: 호출어 감시 중 마이크 레벨·VAD 진단값 (웹 /api/info에서 바로 확인) */
static void st_set_mic(int rms, int peak, int noise, int thresh)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        s_status.mic_rms = rms;
        s_status.mic_rms_peak = peak;
        s_status.noise_rms = noise;
        s_status.vad_thresh = thresh;
        xSemaphoreGive(s_st_mtx);
    }
}

static void st_bump_vad(void)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        s_status.vad_hits++;
        xSemaphoreGive(s_st_mtx);
    }
}

static void st_set_heard(const char *text, bool wake)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        snprintf(s_status.last_heard, sizeof(s_status.last_heard), "%s",
                 (text == NULL) ? "" : text);
        if (wake) {
            s_status.wake_hits++;
        }
        xSemaphoreGive(s_st_mtx);
    }
}

void voice_get_status(voice_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        memcpy(out, &s_status, sizeof(*out));
        xSemaphoreGive(s_st_mtx);
    }
    out->hotword = s_hotword;
    out->oai_key_set = oai_key_is_set();
    out->recording = s_recording;
    out->mic_gain_db = (int)AUDIO_MIC_GAIN_DB;
}

/* ---------- 큐 ---------- */

static bool send_cmd(int cmd, int arg)
{
    if (s_q == NULL) {
        return false;
    }
    const voice_msg_t m = {.cmd = cmd, .arg = arg};
    return xQueueSend(s_q, &m, 0) == pdTRUE;
}

bool voice_record_start(int max_sec)
{
    return send_cmd(CMD_RECORD_START, max_sec);
}

bool voice_record_stop(void)
{
    return send_cmd(CMD_RECORD_STOP, 0);
}

bool voice_record_toggle(void)
{
    return send_cmd(CMD_RECORD_TOGGLE, 0);
}

bool voice_record_cancel(void)
{
    return send_cmd(CMD_RECORD_CANCEL, 0);
}

bool voice_play_memo_index(int index)
{
    return send_cmd(CMD_PLAY_MEMO, index);
}

bool voice_play_dingdong(void)
{
    return send_cmd(CMD_DINGDONG, 0);
}

bool voice_play_briefing(void)
{
    return send_cmd(CMD_BRIEFING, 0);
}

bool voice_hotword_get(void)
{
    return s_hotword;
}

bool voice_hotword_set(bool on)
{
    if (on && !oai_key_is_set()) {
        ESP_LOGW(TAG, "상시 호출어는 OpenAI 키를 입력한 뒤 켤 수 있습니다");
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, NVS_KEY_HOTWORD, on ? 1 : 0);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    if (e != ESP_OK) {
        return false;
    }
    s_hotword = on;
    ESP_LOGI(TAG, "상시 호출어(고니야) %s", on ? "ON" : "OFF");
    return true;
}

/* ---------- WAV 헤더 ---------- */

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

/* 16kHz 16bit mono PCM WAV 헤더 (44바이트) */
static void wav_write_header(uint8_t *h, uint32_t pcm_bytes)
{
    memcpy(h, "RIFF", 4);
    wr_le32(h + 4, pcm_bytes + 36);
    memcpy(h + 8, "WAVEfmt ", 8);
    wr_le32(h + 16, 16); /* fmt 청크 크기 */
    wr_le16(h + 20, 1);  /* PCM */
    wr_le16(h + 22, 1);  /* mono */
    wr_le32(h + 24, AUDIO_REC_RATE);
    wr_le32(h + 28, AUDIO_REC_RATE * 2); /* byte rate */
    wr_le16(h + 32, 2);  /* block align */
    wr_le16(h + 34, 16); /* bits per sample */
    memcpy(h + 36, "data", 4);
    wr_le32(h + 40, pcm_bytes);
}

/* ---------- 녹음 캡처 ---------- */

/* s_rec_buf+44에 PCM을 채우고 샘플 수(16bit mono 샘플)를 돌려준다.
 * 취소/너무 짧음이면 0. stop_on_silence=true면 발화 후 1.5초 침묵에 멈추고
 * 2초 동안 아무 소리도 없으면 취소한다 ("고니야" 호출 후 명령 녹음용). */
static int capture_pcm(int max_sec, bool stop_on_silence, bool *cancelled, bool *saw_speech)
{
    if (s_rec_buf == NULL) {
        return -1;
    }
    if (!audio_mic_open()) {
        st_set_error(audio_last_error());
        return -1;
    }

    int16_t *dst = (int16_t *)(s_rec_buf + 44);
    const int chunk = AUDIO_REC_RATE / 10; /* 100ms = 1600 샘플 */
    const int max_samples = AUDIO_REC_RATE * max_sec;
    int total = 0;
    int silence_ms = 0;
    bool speech = false;
    bool stop = false;
    bool cancel = false;

    while (total < max_samples && !stop && !cancel) {
        voice_msg_t m;
        while (xQueueReceive(s_q, &m, 0) == pdTRUE) {
            if (m.cmd == CMD_RECORD_CANCEL) {
                cancel = true;
            } else if (m.cmd == CMD_RECORD_STOP || m.cmd == CMD_RECORD_TOGGLE ||
                       m.cmd == CMD_KEY_PRESS) {
                stop = true;
            }
            /* 그 밖의 명령은 녹음 중에는 버린다 */
        }
        if (stop || cancel) {
            break;
        }

        const int want = (max_samples - total < chunk) ? (max_samples - total) : chunk;
        const int n = audio_mic_read(dst + total, want);
        if (n <= 0) {
            audio_mic_close();
            st_set_error(audio_last_error());
            return -1;
        }

        int64_t sum = 0;
        for (int i = 0; i < n; i++) {
            const int32_t v = dst[total + i];
            sum += (int64_t)v * v;
        }
        const int rms = (int)sqrtf((float)sum / (float)n);
        if (rms > VOICE_SPEECH_RMS) {
            speech = true;
            silence_ms = 0;
        } else {
            silence_ms += 100;
        }
        total += n;
        st_set_record_sec(total / AUDIO_REC_RATE);

        if (stop_on_silence) {
            if (!speech) {
                if (total >= AUDIO_REC_RATE * 2) { /* 2초 동안 조용하면 취소 */
                    cancel = true;
                    break;
                }
            } else if (silence_ms >= 1500) {
                stop = true;
                break;
            }
        }
    }
    audio_mic_close();

    if (cancelled != NULL) {
        *cancelled = cancel;
    }
    if (saw_speech != NULL) {
        *saw_speech = speech;
    }
    if (cancel || total < AUDIO_REC_RATE / 4) {
        return 0;
    }
    return total;
}

/* ---------- 녹음 → 저장 → STT ---------- */

static void do_record_cmd(int max_sec, bool from_wake)
{
    if (max_sec <= 0 || max_sec > AUDIO_REC_MAX_SEC) {
        max_sec = AUDIO_REC_MAX_SEC;
    }
    if (s_rec_buf == NULL) {
        st_set_error("녹음 메모리 없음");
        return;
    }

    st_set_error("");
    st_set_state("recording", true);
    st_set_record_sec(0);
    st_set_text("");
    s_recording = true;

    ui_voice_listen(true, from_wake ? "듣고 있어요" : "녹음 중");
    if (from_wake) {
        audio_play_dingdong();
    } else {
        audio_play_beep(880, 70);
    }

    bool cancelled = false;
    bool speech = false;
    const int samples = capture_pcm(max_sec, from_wake, &cancelled, &speech);
    s_recording = false;

    if (samples <= 0) {
        if (cancelled) {
            st_set_error("녹음 취소됨");
            ui_post_note("녹음 취소됨");
        } else {
            st_set_error("녹음이 너무 짧습니다");
            ui_post_note("녹음 너무 짧음");
        }
        st_set_state("idle", false);
        st_set_record_sec(0);
        ui_voice_listen(false, NULL);
        return;
    }

    wav_write_header(s_rec_buf, (uint32_t)samples * 2);
    const size_t wav_len = 44 + (size_t)samples * 2;

    char text[MEMO_TEXT_MAX] = "";
    char err[128] = "";
    if (oai_key_is_set()) {
        st_set_state("transcribing", false);
        ui_voice_listen(true, "생각 중");
        ui_post_note("음성 변환 중");
        if (!audio_stt_wav(s_rec_buf, wav_len, text, sizeof(text), err, sizeof(err))) {
            st_set_error(err[0] != '\0' ? err : "음성 변환 실패");
        }
    }

    if (text[0] != '\0') {
        st_set_text(text);
    }

    const int id = memo_store_save(s_rec_buf, wav_len, text);
    if (id < 0) {
        st_set_error("메모 저장 실패");
        ui_post_note("메모 저장 실패");
    } else {
        st_set_memo_id(id);
        ui_post_note((text[0] != '\0') ? "메모 저장됨" : "녹음 저장됨");
    }

    st_set_record_sec(0);
    st_set_state("idle", false);
    ui_voice_listen(false, NULL);
    ESP_LOGI(TAG, "녹음 완료: %d샘플, id=%d, STT=%s", samples, id, text[0] ? "있음" : "없음");
}

/* ---------- 메모 재생 / 브리핑 / 딩동 ---------- */

static void do_play_memo_index(int index)
{
    memo_info_t info;
    if (!memo_store_get(index, &info)) {
        st_set_error("메모를 찾지 못했습니다");
        return;
    }
    uint8_t *wav = NULL;
    size_t len = 0;
    if (!memo_store_read(info.id, &wav, &len)) {
        st_set_error("메모 파일을 읽지 못했습니다");
        return;
    }
    st_set_state("playing", false);
    ui_post_note("메모 재생 중");
    const bool ok = audio_play_wav_memory(wav, len);
    heap_caps_free(wav);
    if (!ok) {
        st_set_error(audio_last_error());
    }
    st_set_state("idle", false);
}

static void do_briefing(void)
{
    status_snapshot_t st;
    status_client_get(&st);
    st_set_error("");
    st_set_state("playing", false);

    if (st.briefing_audio_url[0] != '\0') {
        ui_post_note("브리핑 재생 중");
        bool ok = audio_play_wav_url(st.briefing_audio_url, 20000);
        if (!ok && st.briefing_text[0] != '\0' && oai_key_is_set()) {
            ok = audio_tts_speak(st.briefing_text);
        }
        if (!ok) {
            st_set_error(audio_last_error());
        }
    } else if (st.briefing_text[0] != '\0') {
        if (!oai_key_is_set()) {
            st_set_error("OpenAI 키가 없어 브리핑 글을 읽지 못합니다");
        } else {
            ui_post_note("브리핑 재생 중");
            if (!audio_tts_speak(st.briefing_text)) {
                st_set_error(audio_last_error());
            }
        }
    } else {
        st_set_error("브리핑이 없습니다");
    }
    st_set_state("idle", false);
}

/* ---------- "고니야" 호출어 ---------- */

/* Whisper 결과에 호출어가 들어 있는지.
 *  v0.4.7: 오인식 보완 — 공백·문장부호를 모두 지우고 소문자로 맞춘 뒤 아래 조각 중 하나라도 있으면 호출어.
 *    고니 / 곤이 / 코니 / goni / gonnie — "고니야"·"고니야."·"Goniya"·"고니"·"곤이야"를 모두 잡고,
 *    한 글자짜리나 일반 단어("고기"·"거니" 등)는 잡지 않도록 2음절 이상만 허용한다.
 *    (호출어 판별은 VAD로 잡은 짧은 발화에만 돌기 때문에 일상 대화 오탐 가능성은 낮다.) */
static bool contains_wake_word(const char *text)
{
    if (text == NULL) {
        return false;
    }
    static const char *const pats[] = {"고니", "곤이", "코니", "goni", "gonni"};
    char norm[256];
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0' && o < sizeof(norm) - 1; p++) {
        const unsigned char c = *p;
        /* 영문·숫자만 남기고, 한글(UTF-8 3바이트, 0xE0~0xEF 시작)은 그대로 옮긴다 */
        if (c < 0x80) {
            if (isalnum(c)) {
                norm[o++] = (char)tolower(c);
            }
            continue;
        }
        if (c >= 0xE0 && c <= 0xEF && o + 3 < sizeof(norm)) {
            norm[o++] = (char)c;
            continue;
        }
        /* 한글 음절의 나머지 두 바이트(0x80~0xBF)를 그대로 옮긴다 */
        if (c >= 0x80 && c <= 0xBF && o > 0 && o < sizeof(norm) - 1) {
            norm[o++] = (char)c;
        }
    }
    norm[o] = '\0';
    for (size_t i = 0; i < sizeof(pats) / sizeof(pats[0]); i++) {
        if (strstr(norm, pats[i]) != NULL) {
            return true;
        }
    }
    return false;
}

/* 마이크를 열어 VAD로 발화를 잡고, Whisper로 호출어를 확인한다.
 * 호출어가 아니면 쿨다운 후 계속 감시하고, 호출어면 딩동 + 명령 녹음을 하고 돌아온다.
 * 큐에 다른 명령이 들어오면 마이크를 닫고 out_msg로 넘긴다 (반환 true). */
static bool hotword_monitor_loop(voice_msg_t *out_msg)
{
    const int pre_samples = AUDIO_REC_RATE * WAKE_PRE_MS / 1000;
    const int post_samples = AUDIO_REC_RATE * WAKE_POST_MS / 1000;
    const int min_post_samples = AUDIO_REC_RATE * WAKE_MIN_POST_MS / 1000;
    const int wake_max = pre_samples + post_samples + HOTWORD_FRAME_SAMPLES;
    int16_t *ring = s_pre_ring;
    int16_t *wake_pcm = (int16_t *)(s_wake_buf + 44);

    int ring_pos = 0;
    int ring_fill = 0;
    int noise_rms = 300;
    int loud_frames = 0;
    int peak_rms = 0;      /* v0.4.7 진단: 최근 1초 최대 RMS */
    int threshold = VOICE_VAD_MIN_RMS;
    TickType_t cooldown_until = 0;

    if (!audio_mic_open()) {
        st_set_error(audio_last_error());
        vTaskDelay(pdMS_TO_TICKS(2000));
        return false;
    }
    st_set_state("hotword", false);

    while (s_hotword && oai_key_is_set() && wifi_mgr_state() == WIFI_MGR_CONNECTED) {
        voice_msg_t m;
        if (xQueueReceive(s_q, &m, 0) == pdTRUE) {
            audio_mic_close();
            st_set_state("idle", false);
            *out_msg = m;
            return true;
        }

        int16_t frame[HOTWORD_FRAME_SAMPLES];
        const int n = audio_mic_read(frame, HOTWORD_FRAME_SAMPLES);
        if (n <= 0) {
            break;
        }

        int64_t sum = 0;
        for (int i = 0; i < n; i++) {
            const int32_t v = frame[i];
            sum += (int64_t)v * v;
        }
        const int rms = (int)sqrtf((float)sum / (float)n);

        for (int i = 0; i < n; i++) {
            ring[ring_pos] = frame[i];
            ring_pos++;
            if (ring_pos >= pre_samples) {
                ring_pos = 0;
            }
            if (ring_fill < pre_samples) {
                ring_fill++;
            }
        }

        /* v0.4.7: 바탕 소음의 2.5배를 발화 기준으로 (기존 3배 → 원거리 말소리가 더 잘 걸린다) */
        threshold = (noise_rms * 5) / 2;
        if (threshold < VOICE_VAD_MIN_RMS) {
            threshold = VOICE_VAD_MIN_RMS;
        }
        if (rms > threshold) {
            loud_frames++;
        } else {
            loud_frames = 0;
            noise_rms = (noise_rms * 63 + rms) >> 6;
        }

        /* 최근 1초 정도의 최대치 (프레임마다 조금씩 줄어든다) */
        if (rms > peak_rms) {
            peak_rms = rms;
        } else {
            peak_rms -= peak_rms >> 5; /* 30ms × 32 ≈ 1초 */
        }
        st_set_mic(rms, peak_rms, noise_rms, threshold);

        if (loud_frames < 2 || xTaskGetTickCount() < cooldown_until) {
            continue;
        }
        st_bump_vad();

        /* 호출어 후보 발화 캡처: 직전 400ms(링 버퍼) + 다음 최대 900ms.
         * v0.4.7: 400ms는 무조건 채우고, 그 뒤로 450ms 연속 무음이면 기다리지 않고 바로 STT로 넘긴다
         *         (기존에는 무조건 1400ms를 다 기다려 "고니야" 뒤 반응이 느렸다). */
        int total = 0;
        if (ring_fill >= pre_samples) {
            for (int i = 0; i < pre_samples && total < wake_max; i++) {
                wake_pcm[total++] = ring[(ring_pos + i) % pre_samples];
            }
        } else {
            for (int i = 0; i < ring_fill && total < wake_max; i++) {
                wake_pcm[total++] = ring[i];
            }
        }
        const int post_base = total;
        int quiet_ms = 0;
        while ((total - post_base) < post_samples && total < wake_max) {
            const int want = (post_samples - (total - post_base) < HOTWORD_FRAME_SAMPLES)
                                 ? (post_samples - (total - post_base))
                                 : HOTWORD_FRAME_SAMPLES;
            const int r = audio_mic_read(frame, want);
            if (r <= 0) {
                break;
            }
            int64_t s2 = 0;
            for (int i = 0; i < r; i++) {
                s2 += (int64_t)frame[i] * frame[i];
            }
            const int frms = (int)sqrtf((float)s2 / (float)r);
            for (int i = 0; i < r && total < wake_max; i++) {
                wake_pcm[total++] = frame[i];
            }
            if (frms > threshold) {
                quiet_ms = 0;
            } else {
                quiet_ms += (r * 1000) / AUDIO_REC_RATE;
            }
            if (frms > peak_rms) {
                peak_rms = frms;
            }
            if ((total - post_base) >= min_post_samples && quiet_ms >= WAKE_SILENCE_MS) {
                break;
            }
        }
        audio_mic_close();

        wav_write_header(s_wake_buf, (uint32_t)total * 2);
        char text[256] = "";
        char err[128] = "";
        st_set_state("transcribing", false);
        const bool ok = audio_stt_wav(s_wake_buf, 44 + (size_t)total * 2, text, sizeof(text), err,
                                      sizeof(err));
        if (!ok) {
            st_set_error(err[0] != '\0' ? err : "호출어 확인 실패");
        } else if (contains_wake_word(text)) {
            ESP_LOGI(TAG, "호출어 감지: \"%s\" (%dms 녹음)", text, total * 1000 / AUDIO_REC_RATE);
            st_set_heard(text, true);
            st_set_error("");
            do_record_cmd(VOICE_WAKE_REC_SEC, true);
            return false; /* 다음 루프에서 마이크를 다시 연다 */
        } else {
            ESP_LOGI(TAG, "호출어 아님: \"%s\"", text);
            st_set_heard(text, false);
        }

        /* 호출어가 아니면 빠르게 다시 듣는다 (v0.4.7: 700ms + 1.5초 → 300ms + 0.8초) */
        vTaskDelay(pdMS_TO_TICKS(300));
        if (!audio_mic_open()) {
            break;
        }
        ring_pos = 0;
        ring_fill = 0;
        loud_frames = 0;
        cooldown_until = xTaskGetTickCount() + pdMS_TO_TICKS(WAKE_COOLDOWN_MS);
        st_set_state("hotword", false);
    }

    audio_mic_close();
    st_set_state("idle", false);
    return false;
}

/* ---------- 메시지 처리 ---------- */

static void handle_msg(const voice_msg_t *m)
{
    switch (m->cmd) {
    case CMD_RECORD_START:
        do_record_cmd(m->arg > 0 ? m->arg : AUDIO_REC_MAX_SEC, false);
        break;
    case CMD_RECORD_TOGGLE:
    case CMD_KEY_PRESS:
        do_record_cmd(AUDIO_REC_MAX_SEC, false);
        break;
    case CMD_PLAY_MEMO:
        do_play_memo_index(m->arg);
        break;
    case CMD_DINGDONG:
        st_set_state("playing", false);
        if (!audio_play_dingdong()) {
            st_set_error(audio_last_error());
        }
        st_set_state("idle", false);
        break;
    case CMD_BRIEFING:
        do_briefing();
        break;
    default:
        break; /* STOP/CANCEL은 녹음 루프가 직접 처리한다 */
    }
}

/* ---------- 태스크 ---------- */

static void voice_task(void *arg)
{
    (void)arg;
    while (true) {
        if (s_hotword && oai_key_is_set() && s_wake_buf != NULL && s_pre_ring != NULL &&
            wifi_mgr_state() == WIFI_MGR_CONNECTED) {
            voice_msg_t pending;
            if (hotword_monitor_loop(&pending)) {
                handle_msg(&pending);
            }
            continue;
        }
        voice_msg_t m;
        if (xQueueReceive(s_q, &m, pdMS_TO_TICKS(100)) == pdTRUE) {
            handle_msg(&m);
        }
    }
}

/* KEY3(GPIO18) — 누르면(active low) 큐에 KEY_PRESS를 넣는다 */
static void key_task(void *arg)
{
    (void)arg;
    gpio_config_t io;
    memset(&io, 0, sizeof(io));
    io.pin_bit_mask = 1ULL << KEY3_GPIO;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGW(TAG, "KEY3(GPIO18) 설정 실패");
        vTaskDelete(NULL);
        return;
    }

    int stable = 1;
    int last = 1;
    TickType_t last_change = xTaskGetTickCount();
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(20));
        const int lvl = gpio_get_level(KEY3_GPIO) ? 1 : 0;
        if (lvl != last) {
            last = lvl;
            last_change = xTaskGetTickCount();
        } else if (lvl != stable && (xTaskGetTickCount() - last_change) >= pdMS_TO_TICKS(KEY3_DEBOUNCE_MS)) {
            stable = lvl;
            if (stable == 0) {
                ESP_LOGI(TAG, "KEY3 눌림");
                send_cmd(CMD_KEY_PRESS, 0);
            }
        }
    }
}

void voice_init(void)
{
    if (s_voice_task != NULL) {
        return;
    }
    if (s_st_mtx == NULL) {
        s_st_mtx = xSemaphoreCreateMutex();
    }
    if (s_q == NULL) {
        s_q = xQueueCreate(8, sizeof(voice_msg_t));
    }
    memset(&s_status, 0, sizeof(s_status));
    snprintf(s_status.state, sizeof(s_status.state), "idle");

    /* 버퍼: /storage 메모 + 녹음/호출어 PSRAM */
    memo_store_init();

    const size_t rec_bytes = 44 + (size_t)AUDIO_REC_RATE * 2 * AUDIO_REC_MAX_SEC;
    const size_t wake_bytes =
        44 + (size_t)AUDIO_REC_RATE * 2 * (WAKE_PRE_MS + WAKE_POST_MS) / 1000 + HOTWORD_FRAME_SAMPLES * 2;
    const size_t ring_bytes = (size_t)AUDIO_REC_RATE * WAKE_PRE_MS / 1000 * sizeof(int16_t);
    s_rec_buf = (uint8_t *)alloc_big(rec_bytes);
    s_wake_buf = (uint8_t *)alloc_big(wake_bytes);
    s_pre_ring = (int16_t *)alloc_big(ring_bytes);
    if (s_rec_buf == NULL || s_wake_buf == NULL || s_pre_ring == NULL) {
        ESP_LOGW(TAG, "PSRAM 버퍼 할당 실패 (녹음 %u / 호출어 %u / 링 %u바이트)",
                 (unsigned)rec_bytes, (unsigned)wake_bytes, (unsigned)ring_bytes);
    }

    /* 상시 호출어 설정 복원 — OpenAI 키가 없으면 꺼 둔다 */
    uint8_t hw = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_HOTWORD, &hw) != ESP_OK) {
            hw = 0;
        }
        nvs_close(h);
    }
    s_hotword = (hw != 0) && oai_key_is_set();

    /* v0.4.6: KEY3 폴링 태스크는 GPIO 읽기·큐 전송만 하므로 스택 2.5KB를 PSRAM에 둔다 (실패 시 내부 RAM). */
    if (xTaskCreatePinnedToCoreWithCaps(key_task, "key", 2560, NULL, 4, &s_key_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
        xTaskCreate(key_task, "key", 2560, NULL, 4, &s_key_task) != pdPASS) {
        ESP_LOGW(TAG, "KEY3 태스크 생성 실패");
        s_key_task = NULL;
    }
    if (xTaskCreate(voice_task, "voice", 10240, NULL, 4, &s_voice_task) != pdPASS) {
        ESP_LOGE(TAG, "음성 태스크 생성 실패");
        s_voice_task = NULL;
        return;
    }
    ESP_LOGI(TAG, "음성 기능 시작 (볼륨 %d%%, OpenAI 키 %s, 상시 호출어 %s, 메모 %d개)",
             audio_volume_get(), oai_key_is_set() ? "있음" : "없음", s_hotword ? "ON" : "OFF",
             memo_store_count());
}
