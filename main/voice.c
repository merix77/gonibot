/* 고니봇 음성 기능 — 녹음·STT·음성메모·브리핑 낭독·"아리야" 호출어
 * (v0.4.0 호출어 "고니야" → v0.4.10 "자비스" → v0.4.16 "아리야/아리아"로 교체
 *  v0.4.11: "차비스" 계열 인식 추가 + 집/가게 적응형 VAD 감도)
 * v0.5.0: "아리야" 호출 뒤 말한 질문은 즉석 음성 비서로 — STT(gpt-transcribe/Groq) → 두뇌(gpt-5.4-mini/Gemini) 답변
 *         (정육 원가·마진 계산 포함) → OpenAI TTS로 바로 들려주고, 화면에 들은 말·답 요약을 띄운다.
 *         메모·호출 응답 캐시 저장은 SD카드(/sdcard) 우선, 없으면 SPIFFS(/storage)로 폴백한다. */
#include "voice.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_config.h"
#include "ai_engine.h"
#include "alarm.h"
#include "audio.h"
#include "memo_store.h"
#include "oai_key.h"
#include "power.h"
#include "archive_store.h"
#include "sd_store.h"
#include "sound_pack.h"
#include "status_client.h"
#include "voice_memo.h"
#include "timesync.h"
#include "ui.h"
#include "wifi_mgr.h"

static const char *TAG = "voice";

/* v0.6.2 — 옆 물리 버튼 2개 (Waveshare 보드 스키매틱 KEYS 블록 기준, app_config.h BTN_* 참고)
 *   - Key3 "+/KEY"  = GPIO18 (active low, 외부 10K 풀업) : 짧게 → 볼륨 +10 · 1초 이상 길게 → 녹음 시작/중지(기존 KEY3 기능)
 *   - Key2 "BOOT/-" = GPIO0  (active low, 외부 10K 풀업) : 짧게 → 볼륨 -10
 * v0.6.3 — 가운데 물리 버튼 Key1 "PWR" = GPIO16(SYS_OUT 모스펫 T1 경유, active high)
 *   짧게 누르면(1.5초 미만) 큰 눈·알림 상세·마감 체크 화면에서 탁상시계로 즉시 복귀한다.
 *   음성 녹음·변환·재생 중에는 방해하지 않는다. AXP2101 INTSTS2 bit3(짧은 누름 IRQ)도 같이 확인한다. */
#define BTN_PLUS_GPIO  ((gpio_num_t)BTN_VOL_PLUS_GPIO)
#define BTN_MINUS_GPIO ((gpio_num_t)BTN_VOL_MINUS_GPIO)
#define PWR_BTN_PIN    ((gpio_num_t)BTN_PWR_GPIO)
#define BTN_DEBOUNCE_MS 40
#define BTN_POLL_MS 15
#define PWR_AXP_POLL_TICKS 10 /* 버튼 폴링 10번(약 150ms)마다 AXP2101 INTSTS2 bit3 확인 */
#define PWR_DEDUPE_MS 500     /* GPIO16과 AXP2101 비트가 같은 누름을 두 번 알려도 한 번만 처리 */

#define HOTWORD_FRAME_SAMPLES (AUDIO_REC_RATE * 30 / 1000) /* 30ms = 480 샘플 */
#define WAKE_PRE_MS           400   /* 호출어 앞부분("아리야" 첫 음절이 시작되기 전 여유) */
#define WAKE_POST_MS          900   /* v0.4.7: 1400 → 900 (호출어 뒤 여유. 무음이 이어지면 더 일찍 끊는다) */
#define WAKE_MIN_POST_MS      400   /* v0.4.7: 이만큼은 반드시 녹음해 "아리야" 뒷부분이 잘리지 않게 */
#define WAKE_SILENCE_MS       450   /* v0.4.7: 연속 무음이 이만큼 이어지면 녹음을 즉시 끝내고 STT로 넘어간다 */
#define WAKE_COOLDOWN_MS      800   /* v0.4.7: 호출어 아님 판정 후 다시 듣기 시작할 때까지 (1500틱=1.5초 → 0.8초) */
/* v0.4.11 — 집(조용한 방)과 가게(시끄러운 곳)에 함께 맞는 VAD 감도
 *  실물(집 방) 유휴 mic_rms = 17(peak 31)인데 v0.4.9 문턱이 550이라 2~3m 침대 거리 말소리를 거의 못 잡았다
 *  (발화 감지 1회·호출어 인정 0회, 들은 말 "차비스!"). 가게 오탐의 주원인이던 Whisper prompt 메아리는
 *  v0.4.9에서 prompt=NULL로 이미 막았으므로, 문턱은 바탕 소음에 비례해 자동으로만 올라가면 된다.
 * v0.9.6: 실물 제보 "가까이서 불러야 하네" — 집의 고정 하한만 200 → 170, 후보 피크 220 → 180으로 15~18% 낮춘다.
 *  가게(바탕 소음 200 → 문턱 860)는 바탕 소음×4+60이 지배해 v0.9.6 때와 같이 조용한 집에서만 더 멀리서도 잡힌다.
 *  호출어 감시의 마지막 STT 피크(VOICE_STT_MIN_PEAK)도 같이 낮춰야 2~3m의 작은 "아리야"가 STT로 간다.
 * v0.9.13: 실기 가게(바탕 소음 102 → 문턱 346)에서 소음이 계속 문턱을 넘어 1시간 214회 STT를 부른 문제로 ×3+40 → ×4+60,
 *  LOUD_FRAMES 2 → 3. 집 유휴 17 → 17×4+60=128 < 최소 170 이라 조용한 방 문턱은 그대로다. */
#define VOICE_VAD_MIN_RMS     170   /* v0.9.6: 200 → 170 (집 유휴 17 → 최소 170 그대로, v0.9.13 ×4+60에도 영향 없음) */
#define VOICE_VAD_NOISE_MULT  4     /* v0.4.11: 2.5 → 3 · v0.9.13: 3 → 4 (실기 가게 바탕 소음 ~102 → 문턱 448, 집 17→128→최소 170 그대로) */
#define VOICE_VAD_NOISE_ADD   60    /* v0.4.11: 40 · v0.9.13: 60 — 가게 소음 문턱 346 → 468로 올려 잦은 오발화를 줄임 (집 하한 170엔 영향 없음) */
#define VOICE_VAD_NOISE_INIT  100   /* v0.4.11: 감시 시작 때 바탕 소음 초기값 — v0.9.13 문턱식(×4+60)으로 첫 문턱 460(집 유휴 17로 몇 초 안에 내려와 하한 170) */
#define VOICE_SPEECH_RMS      250   /* v0.4.7: 900 → 500 → v0.4.11: 250 (조용한 방 원거리 명령이 무음 취급돼 취소되지 않게) */
#define VOICE_END_SILENCE_MS  2800  /* v0.7.1: 1500 → 2800 (말 끝나기 전에 "생각 중"으로 끊기지 않게 — 어미가 흐려진 뒤 2.8초 기다린다) */
#define VOICE_WAKE_LOUD_FRAMES 3    /* v0.4.9: 3 → v0.4.11: 2 → v0.9.13: 3 (30ms 프레임 3개 = 90ms 연속 — 자동문·칼질·접시 소리의 한두 프레임 튐을 걸러낸다) */
/* v0.9.11: 큐·미룸 칸 — [테스트 멘트 재생] 명령이 녹음/호출어 루프에서 씹히지 않게 한다 */
#define VOICE_CMD_QUEUE_LEN   16    /* v0.9.11: 8 → 16 (감시 루프가 잠깐 바쁠 때 여러 번 눌러도 안 밀리게) */
#define VOICE_CMD_DEFER_MAX   16    /* 녹음 중 들어온 다른 명령을 녹음이 끝난 뒤로 미뤄 두는 칸 수 (큐와 같은 크기) */
/* v0.4.8 */
#define VOICE_STT_MIN_PEAK    180   /* v0.4.9: 450 → v0.4.11: 220 → v0.9.6: 180 (집 원거리 호출어 후보 피크 하한) */
#define WAKE_CMD_WAIT_MS      4000  /* "네, 말씀하세요" 뒤 명령을 기다리는 시간 (2초 → 4초) */
#define WAKE_ACK_GAP_MS       120   /* 응답 재생이 끝난 뒤 마이크를 열기 전 여유 (자기 목소리 재녹음 방지) */

/* v0.6.4 — 아리와 연속 대화 (맥락 유지 + 후속 청취)
 *  - audio_chat_answer()가 최근 4~6개(user/assistant) 메시지를 Chat messages에 이어 넣는다.
 *  - 답변 TTS를 마치면 바로 idle로 끝내지 않고 짧은 여유 뒤 다시 마이크를 열어 후속 말을 듣는다.
 *  - 마지막 대화에서 CONV_HIST_TIMEOUT_MS(3분)가 지났거나 명시적으로 끝냈으면 히스토리를 비운다.
 *  (상수 CONV_HIST_TIMEOUT_MS·CONV_MAX_TURNS·CONV_LISTEN_WAIT_MS·CONV_FOLLOWUP_GAP_MS는 app_config.h) */

typedef enum {
    CMD_NONE = 0,
    CMD_RECORD_START,
    CMD_RECORD_STOP,
    CMD_RECORD_CANCEL,
    CMD_RECORD_TOGGLE,
    CMD_PLAY_MEMO,
    CMD_DINGDONG,
    CMD_BRIEFING,
    CMD_ALARM_SOUND_TEST, /* v0.6.6: 커스텀 알람음 테스트 재생 */
    CMD_KEY_PRESS,
    CMD_VOICE_MEMO, /* v0.9.3: 웹에서 긴 음성 메모 녹음 시작 */
    CMD_TTS_TEST,   /* v0.9.8: 웹 [테스트 멘트 재생] — 스피커 EQ·성우·모델 비교용 */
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

/* v0.6.4: 연속 대화 상태
 *  s_conv_listening — 후속 청취 중(녹음 캡처 중). key_task의 PWR 짧은 누름이 이때는 취소로 동작한다.
 *  s_conv_cancel    — 후속 청취를 취소하라는 표시(PWR 등). capture_pcm 루프가 보고 즉시 빠져나간다.
 *  s_conv_last_us   — 마지막으로 답을 마친 시각(esp_timer_get_time, µs). 3분 판정과 히스토리 초기화에 쓴다.
 *  s_conv_hist_clear— 이전 대화가 명시적으로 끝나 다음 대화는 새로 시작해야 함. */
static volatile bool s_conv_listening = false;
static volatile bool s_conv_cancel = false;
static int64_t s_conv_last_us = 0;
static bool s_conv_hist_clear = true;

/* v0.8.0: 답변 TTS 바지-인(말하는 중 즉시 끊기) 상태
 *  s_tts_playing — 답변 TTS 재생 중(큰 눈 터치·PWR·녹음 버튼으로 끊을 수 있다)
 *  s_tts_abort   — 끊기 요청 플래그(audio_play_abort_set으로 audio.c 재생 루프에도 넘긴다) */
static volatile bool s_tts_playing = false;
static volatile bool s_tts_abort = false;
/* v0.9.11: 웹 [테스트 멘트 재생]이 큐에 들어온 시각(ms) — 핫워드 감시 루프가 처리할 때까지 기다린 시간을 [TTS] 로그에 남긴다 */
static volatile uint32_t s_tts_test_req_ms = 0;

static bool do_briefing(void);                  /* v0.6.4: 성공 여부를 돌려준다 */
static void conversation_followup_loop(int turn); /* v0.6.4: TTS 뒤 자동 후속 청취 */
static void do_alarm_ring(int slot);              /* v0.6.5: 보드 자체 알람 울림 */

/* v0.6.5: 알람 울림 TTS 캐시 (PSRAM, 울리는 동안만 잠잠 할당하고 끝나면 해제) */
static uint8_t *s_alarm_wav = NULL;
static size_t s_alarm_wav_len = 0;

/* PSRAM 버퍼 (부팅 때 한 번 할당) */
static uint8_t *s_rec_buf = NULL; /* 44 + 16k*2*10 = 320,044 bytes */
static uint8_t *s_wake_buf = NULL; /* 44 + (400+1400)ms = 57,644 bytes */
static int16_t *s_pre_ring = NULL; /* 400ms = 6,400 samples */

/* v0.4.8: "네, 주인님!" 응답 캐시 (부팅 뒤 TTS 1회 → SPIFFS 파일 + PSRAM · v0.6.0 문구 변경)
 *  - 호출될 때마다 TTS API를 부르지 않고 이 WAV를 바로 재생한다 (0.05초 안에 소리 시작). */
static uint8_t *s_wake_wav = NULL;
static size_t s_wake_wav_len = 0;
static volatile bool s_wake_cache_running = false;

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

/* v0.5.0: 즉석 음성 비서 답변 (웹 상태창·진단용) */
static void st_set_answer(const char *answer)
{
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        snprintf(s_status.last_answer, sizeof(s_status.last_answer), "%s", (answer == NULL) ? "" : answer);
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

/* ---------- v0.6.7: 탁상시계·큰 눈 화면 실시간 마이크 레벨 게이지용 ----------
 *  새 마이크 스트림을 열지 않고, hotword_monitor_loop(30ms 프레임)와 capture_pcm(100ms 조각을 v0.6.9부터
 *  30ms 서브프레임 3.3개로 나눠 발행)이 이미 읽은 PCM의 RMS를 그대로 받아 0~100으로 정규화한 뒤
 *  어택/릴리즈 스무딩해서 atomic 하나에 쓴다.
 *  voice 태스크 한 곳에서만 쓰고, UI(LVGL) 타이머는 voice_get_mic_level()로 읽기만 한다. */
/* v0.6.8: 감도 개선 — 예전 선형(FULL 2000)은 보통 말소리(RMS 250~500)가 12~25%밖에 안 돼 게이지가 거의 안 움직였다.
 *  바닥(FLOOR)을 눌러 두고 그 위에서 빨리 오르다 큰 소리에서 부드럽게 포화되는 곡선:
 *    t = (rms - FLOOR) * 100 / (rms - FLOOR + HALF)
 *  집 유휴 RMS 20~60 → 0~4% · 말소리 250 → 44% · 600 → 69% · 1500 → 85% · 4000 → 94%. */
#define MIC_LEVEL_FLOOR_RMS 50 /* 이 RMS 이하는 0% (집 유휴 ~17) */
#define MIC_LEVEL_HALF_RMS 250 /* (rms - FLOOR)가 이 값일 때 50% */
static atomic_int s_mic_level = 0;          /* 표시용 0~100 (스무딩된 값) */
static atomic_llong s_mic_level_us = 0;     /* 마지막 갱신 시각 (esp_timer_get_time, µs) */

static void mic_level_publish(int rms)
{
    const int d = rms - MIC_LEVEL_FLOOR_RMS;
    int t = (d > 0) ? (d * 100) / (d + MIC_LEVEL_HALF_RMS) : 0;
    if (t < 0) {
        t = 0;
    } else if (t > 100) {
        t = 100;
    }
    int cur = atomic_load_explicit(&s_mic_level, memory_order_relaxed);
    if (t > cur) {
        cur += (t - cur + 1) >> 1; /* 어택: 빠르게 (30ms 프레임 2~3개) */
    } else if (t < cur) {
        cur -= (cur - t + 3) >> 2; /* 릴리즈: 천천히 (약 0.4초에 걸쳐 내려간다) */
    }
    if (cur < 0) {
        cur = 0;
    } else if (cur > 100) {
        cur = 100;
    }
    atomic_store_explicit(&s_mic_level, cur, memory_order_relaxed);
    atomic_store_explicit(&s_mic_level_us, esp_timer_get_time(), memory_order_relaxed);
}

/* v0.9.3: 음성 메모 녹음(voice_memo.c 태스크)도 같은 마이크 게이지를 움직이게 공개 래퍼 */
void voice_mic_level_publish(int rms)
{
    mic_level_publish(rms);
}

int voice_get_mic_level(void)
{
    const long long last = atomic_load_explicit(&s_mic_level_us, memory_order_relaxed);
    /* 400ms 넘게 갱신이 없으면 마이크가 닫힌 것(스피커 재생·대기 등) → 0. UI가 부드럽게 내린다. */
    if (last == 0 || (esp_timer_get_time() - last) > 400000) {
        return 0;
    }
    return atomic_load_explicit(&s_mic_level, memory_order_relaxed);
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

/* ==== HOTWORD_GATE_PURE_BEGIN ==== */
/* v0.9.13: 호출어 확인 STT 과금·폭주 게이트 — 순수 구간(호스트 단위 시험용). voice 태스크 한 곳에서만 쓴다.
 *  실기 로그(2026-12-21 19:17~20:00, 가게 KT_GiGA_8D24)에서 매장 소음에 반응해 호출어 인정 0회인 채로
 *  OpenAI 유료 STT를 1시간에 180여 회(전체 214회) 호출했다 → 호출어 모니터의 STT에만 간격·백오프·시간당 상한을 건다.
 *  본 명령(호출 성공 뒤 질문·버튼·웹 녹음·알람 음성 끄기)은 이 게이트를 타지 않는다. */
typedef struct {
    int64_t window_start_us; /* 현재 1시간 창 시작 (0 = 아직 없음) */
    int calls;               /* 이번 창의 호출어 확인 STT 횟수 (무료+유료) */
    int paid;                /* 이번 창의 OpenAI 유료(예상·폴백 포함) 호출어 확인 횟수 */
    int streak;              /* 연속 호출어 미인정 횟수 (호출어 인정 시 0) */
    unsigned total;          /* 부팅 후 누적 호출어 확인 STT 횟수 */
    int64_t next_ok_us;      /* 다음 호출어 확인 STT 허용 시각 */
    bool limit_logged;       /* 이번 창의 상한 휴식 로그를 이미 남겼는지 */
    bool paid_now;           /* 마지막 판정: 지금 유료(OpenAI)로 가는 상태인지 (표시용) */
} hw_gate_t;

enum {
    HW_GATE_OK = 0,    /* 지금 호출어 확인 STT 해도 됨 */
    HW_GATE_WAIT = 1,  /* 간격·백오프 대기 중 */
    HW_GATE_LIMIT = 2, /* 1시간 창 상한 — 창이 끝날 때까지 휴식 */
};

static hw_gate_t s_hw_gate; /* voice 태스크가 쓰고, voice_get_status()가 읽기만 한다 */

/* 1시간 창을 굴린다 — 첫 판정이거나 창이 끝났으면 새 창을 연다. */
static void hw_gate_roll(hw_gate_t *g, int64_t now_us)
{
    if (now_us <= 0) {
        now_us = 1;
    }
    if (g->window_start_us == 0 || (now_us - g->window_start_us) >= (int64_t)HOTWORD_STT_WINDOW_MS * 1000) {
        g->window_start_us = now_us;
        g->calls = 0;
        g->paid = 0;
        g->limit_logged = false;
    }
}

/* 지금 호출어 확인 STT를 해도 되는가. wait_ms_out에는 남은 대기(WAIT) 또는 휴식(LIMIT) 시간(ms). */
static int hw_gate_check(hw_gate_t *g, int64_t now_us, bool paid_now, int64_t *wait_ms_out)
{
    g->paid_now = paid_now;
    hw_gate_roll(g, now_us);
    int64_t wait_ms = 0;
    int verdict = HW_GATE_OK;
    const int64_t win_end = g->window_start_us + (int64_t)HOTWORD_STT_WINDOW_MS * 1000;
    if (g->calls >= HOTWORD_STT_MAX_PER_HOUR || g->paid >= HOTWORD_STT_PAID_MAX_PER_HOUR) {
        verdict = HW_GATE_LIMIT;
        wait_ms = (win_end > now_us) ? (win_end - now_us) / 1000 : 0;
    } else if (now_us < g->next_ok_us) {
        verdict = HW_GATE_WAIT;
        wait_ms = (g->next_ok_us - now_us) / 1000;
    }
    if (wait_ms_out != NULL) {
        *wait_ms_out = wait_ms;
    }
    return verdict;
}

/* 호출어 확인 STT를 막 보냈다 — 횟수 기록 (유료 예상이면 유료 횟수도 +1). */
static void hw_gate_note_call(hw_gate_t *g, bool paid_pred)
{
    g->calls++;
    g->total++;
    if (paid_pred) {
        g->paid++;
    }
}

/* 다음 호출까지 최소 간격(ms) — 연속 미인정 횟수(streak)와 유료 여부·실패 여부로 정한다.
 *  streak 0(호출어 인정)이면 기본 간격, streak 1→기본, 2→기본+STEP, ... 상한에서 멈춘다. */
static int hw_gate_gap_ms(int streak, bool paid, bool failed)
{
    const int extra_n = (streak > 1) ? (streak - 1) : 0;
    if (paid) {
        int gap = HOTWORD_STT_PAID_MIN_GAP_MS + extra_n * HOTWORD_STT_PAID_STEP_MS;
        if (gap > HOTWORD_STT_PAID_MAX_GAP_MS) {
            gap = HOTWORD_STT_PAID_MAX_GAP_MS;
        }
        if (failed && gap < HOTWORD_STT_PAID_ERR_GAP_MS) {
            gap = HOTWORD_STT_PAID_ERR_GAP_MS;
        }
        return gap;
    }
    int gap = HOTWORD_STT_MIN_GAP_MS + extra_n * HOTWORD_STT_BACKOFF_STEP_MS;
    if (gap > HOTWORD_STT_MAX_GAP_MS) {
        gap = HOTWORD_STT_MAX_GAP_MS;
    }
    if (failed && gap < HOTWORD_STT_ERR_GAP_MS) {
        gap = HOTWORD_STT_ERR_GAP_MS;
    }
    return gap;
}

/* STT 결과 반영: 호출어 인정이면 streak 0, 아니면(미인정·실패) +1 뒤 다음 허용 시각을 정한다.
 *  paid_pred(호출 전 예상 유료)와 paid_actual(실제 OpenAI 요청 여부)이 다르면(폴백) 유료 횟수를 +1 보정. */
static void hw_gate_note_result(hw_gate_t *g, int64_t now_us, bool ok, bool woke, bool paid_pred, bool paid_actual,
                                int *gap_ms_out)
{
    if (paid_actual && !paid_pred) {
        g->paid++;
    }
    if (ok && woke) {
        g->streak = 0;
    } else {
        g->streak++;
        if (g->streak > 8) {
            g->streak = 8; /* 간격 상한이 있어 더 셀 필요 없음 */
        }
    }
    const int gap = hw_gate_gap_ms(g->streak, paid_pred || paid_actual, !ok);
    g->next_ok_us = now_us + (int64_t)gap * 1000;
    if (gap_ms_out != NULL) {
        *gap_ms_out = gap;
    }
}
/* ==== HOTWORD_GATE_PURE_END ==== */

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
    /* v0.9.13: 호출어 확인 STT 게이트 상태 (/api/info 「호출어」 카드 한 줄 표시용) */
    out->wake_stt_total = s_hw_gate.total;
    out->wake_stt_hour = (unsigned)s_hw_gate.calls;
    out->wake_stt_hour_paid = (unsigned)s_hw_gate.paid;
    out->wake_stt_max_hour = HOTWORD_STT_MAX_PER_HOUR;
    out->wake_stt_paid_max_hour = HOTWORD_STT_PAID_MAX_PER_HOUR;
    out->wake_stt_paid_now = s_hw_gate.paid_now;
    {
        const int64_t now_us = esp_timer_get_time();
        const int64_t win_end = s_hw_gate.window_start_us + (int64_t)HOTWORD_STT_WINDOW_MS * 1000;
        int rest_sec = 0;
        int wait_sec = 0;
        if (s_hw_gate.window_start_us != 0 && win_end > now_us &&
            (s_hw_gate.calls >= HOTWORD_STT_MAX_PER_HOUR || s_hw_gate.paid >= HOTWORD_STT_PAID_MAX_PER_HOUR)) {
            rest_sec = (int)((win_end - now_us + 999999) / 1000000);
        } else if (s_hw_gate.next_ok_us > now_us) {
            wait_sec = (int)((s_hw_gate.next_ok_us - now_us + 999999) / 1000000);
        }
        out->wake_stt_rest_sec = rest_sec;
        out->wake_stt_wait_sec = wait_sec;
    }
    out->oai_key_set = oai_key_is_set();
    out->recording = s_recording;
    out->mic_gain_db = (int)AUDIO_MIC_GAIN_DB;
    /* v0.4.8 진단 — 메모 저장소 상태와 호출 응답 캐시 여부 */
    out->memo_count = memo_store_count();
    /* v0.9.6: uint64_t 원본 용량을 그대로 KB로 (128GB=124,868,608KB → uint32에 들어간다) */
    out->memo_free_kb = memo_kb_u32(memo_store_free_bytes());
    out->memo_total_kb = memo_kb_u32(memo_store_total_bytes());
    out->memo_on_sd = memo_store_on_sd();
    out->wake_reply_cached = (s_wake_wav != NULL);
    snprintf(out->memo_error, sizeof(out->memo_error), "%s", memo_store_last_error());
    /* v0.9.5 진단: voice 태스크 스택 하이워터마크(바이트) — 재부팅 원인 추적·여유 확인 */
    if (s_voice_task != NULL) {
        out->stack_free = (int)uxTaskGetStackHighWaterMark(s_voice_task);
    }
}

/* v0.4.14: 브리핑 낭독·음성 처리 중이면 KITT 스캐너를 더 밝고 빠르게 — SPIFFS 조희 없이 상태만 읽는다 */
bool voice_is_active(void)
{
    if (s_recording) {
        return true;
    }
    bool active = false;
    if (s_st_mtx != NULL && xSemaphoreTake(s_st_mtx, pdMS_TO_TICKS(5)) == pdTRUE) {
        active = (strcmp(s_status.state, "playing") == 0) ||
                 (strcmp(s_status.state, "transcribing") == 0);
        xSemaphoreGive(s_st_mtx);
    }
    return active;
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

/* v0.6.6: 커스텀 알람음(/sdcard/sounds/alarm.wav) 테스트 재생 — 없으면 기본 딩동 */
bool voice_play_alarm_sound_test(void)
{
    return send_cmd(CMD_ALARM_SOUND_TEST, 0);
}

/* v0.9.8: 웹 [테스트 멘트 재생] — phrase 0/1 두 문구 중 하나를 TTS로 재생 */
bool voice_play_tts_test(int phrase)
{
    const bool ok = send_cmd(CMD_TTS_TEST, phrase == 1 ? 1 : 0);
    if (ok) {
        s_tts_test_req_ms = (uint32_t)(esp_timer_get_time() / 1000); /* v0.9.11: 대기 시간 측정 시작 */
    }
    return ok;
}

bool voice_hotword_get(void)
{
    return s_hotword;
}

bool voice_hotword_set(bool on)
{
    if (on && !ai_engine_stt_ready()) {
        ESP_LOGW(TAG, "상시 호출어는 음성인식 키(OpenAI 또는 Groq)를 저장한 뒤 켤 수 있습니다");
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
    ESP_LOGI(TAG, "상시 호출어(아리야) %s", on ? "ON" : "OFF");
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
 * 취소/너무 짧음이면 0. stop_on_silence=true면 발화 후 2.8초(VOICE_END_SILENCE_MS) 침묵에 멈추고
 * no_speech_cancel_ms 동안 아무 소리도 없으면 취소한다 ("아리야" 호출 후 명령 녹음용).
 * peak_out에는 녹음 중 가장 큰 100ms RMS를 넣는다 (v0.4.8: 너무 조용한 클립 판정). */
static int capture_pcm(int max_sec, bool stop_on_silence, int no_speech_cancel_ms, bool *cancelled,
                       bool *saw_speech, int *peak_out)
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
    int peak = 0;
    /* v0.9.11: 녹음 중 들어온 다른 명령(테스트 멘트 재생·메모 재생 등)을 버리지 않고 녹음이 끝난 뒤 처리하도록 모아 둔다.
     *  예전에는 “그 밖의 명령은 녹음 중에는 버린다”여서 호출어·후속 듣기 중 눌린 [테스트 멘트 재생]이 통째로 사라졌다. */
    voice_msg_t defer[VOICE_CMD_DEFER_MAX];
    int defer_n = 0;

    while (total < max_samples && !stop && !cancel) {
        /* ==== CMD_DRAIN_PURE_BEGIN ==== */
        voice_msg_t m;
        while (xQueueReceive(s_q, &m, 0) == pdTRUE) {
            if (m.cmd == CMD_RECORD_CANCEL) {
                cancel = true;
            } else if (m.cmd == CMD_RECORD_STOP || m.cmd == CMD_RECORD_TOGGLE ||
                       m.cmd == CMD_KEY_PRESS) {
                stop = true;
            } else {
                if (defer_n < VOICE_CMD_DEFER_MAX) {
                    defer[defer_n++] = m;
                }
                /* v0.9.11: 아직 말이 없을 때 테스트 멘트 재생 요청이 오면 듣기를 바로 접고, 녹음이 끝난 뒤 그 명령을 처리한다.
                 *  (호출어 뒤 4초 명령 대기·후속 청취 5초 대기 동안 테스트 버튼이 몇 초씩 묻히거나 씹히지 않게) */
                if (m.cmd == CMD_TTS_TEST && stop_on_silence && !speech) {
                    cancel = true;
                }
            }
        }
        /* ==== CMD_DRAIN_PURE_END ==== */
        if (stop || cancel) {
            break;
        }
        /* v0.6.4: 후속 청취 중 PWR 등으로 취소되면 캡처를 바로 빠져나간다 */
        if (s_conv_cancel) {
            cancel = true;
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
        /* v0.6.9: 화면 게이지는 시계 화면(hotword_monitor_loop)과 같은 30ms 서브프레임 RMS로 발행한다.
         * 100ms 평균 RMS는 음절 피크가 뭉개져 게이지가 시계 화면보다 낮고 둔하게 움직였다.
         * 녹음/VAD용 rms(위 100ms 평균)와 VOICE_SPEECH_RMS 판정은 위 그대로 두고 게이지 호출만 나눈다. */
        int max_sub_rms = 0;
        for (int off = 0; off < n; off += HOTWORD_FRAME_SAMPLES) {
            const int len = (n - off < HOTWORD_FRAME_SAMPLES) ? (n - off) : HOTWORD_FRAME_SAMPLES;
            int64_t ssum = 0;
            for (int i = 0; i < len; i++) {
                const int32_t v = dst[total + off + i];
                ssum += (int64_t)v * v;
            }
            const int sub_rms = (int)sqrtf((float)ssum / (float)len);
            if (sub_rms > max_sub_rms) {
                max_sub_rms = sub_rms; /* v0.7.1: 30ms 음절 피크 (100ms 평균이 낮아도 말하는 중인지 판단) */
            }
            mic_level_publish(sub_rms); /* v0.6.9: 30ms 서브프레임마다 */
        }
        if (rms > peak) {
            peak = rms;
        }
        /* v0.7.1: 발화 시작 판정은 기존처럼 100ms 평균(rms)만 본다(소음 오발화 방지).
         * 이미 발화가 시작된 뒤에는 어미가 흐려져 100ms 평균이 250 아래로 떨어져도
         * 30ms 음절 피크(max_sub_rms)가 살아 있으면 말하는 중으로 보고 침묵 시간을 리셋한다. */
        if (rms > VOICE_SPEECH_RMS) {
            speech = true;
            silence_ms = 0;
        } else if (speech && max_sub_rms > VOICE_SPEECH_RMS) {
            silence_ms = 0;
        } else {
            silence_ms += 100;
        }
        total += n;
        st_set_record_sec(total / AUDIO_REC_RATE);

        if (stop_on_silence) {
            if (!speech) {
                if (no_speech_cancel_ms > 0 &&
                    total >= AUDIO_REC_RATE * no_speech_cancel_ms / 1000) {
                    /* v0.4.11: 4초 동안 "발화"(VOICE_SPEECH_RMS 250) 판정이 한 번도 없어도,
                     * 그 사이 100ms 피크가 호출어를 잡았던 수준(VOICE_VAD_MIN_RMS 200)을 넘었으면
                     * 조용한 방의 작은 말소리로 보고 취소하지 않는다(예전: "못 들었어요"). */
                    if (peak >= VOICE_VAD_MIN_RMS) {
                        speech = true; /* 이후로는 2.8초 침묵 규칙으로만 끝난다 */
                    } else {
                        cancel = true; /* 이 시간 동안 아무 소리도 없으면 취소 */
                        break;
                    }
                }
            } else if (silence_ms >= VOICE_END_SILENCE_MS) {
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
    if (peak_out != NULL) {
        *peak_out = peak;
    }
    /* v0.9.11: 녹음 중 모아 둔 다른 명령을 큐에 돌려놓는다 (마이크는 닫혔고 voice 태스크가 곧 처리한다) */
    if (s_q != NULL) {
        for (int i = 0; i < defer_n; i++) {
            if (xQueueSend(s_q, &defer[i], 0) != pdTRUE) {
                sd_log("VOICE", "명령 %d 재큐 실패 (큐 가득)", defer[i].cmd);
            }
        }
    }
    if (cancel || total < AUDIO_REC_RATE / 4) {
        return 0;
    }
    return total;
}

/* ---------- "네, 주인님!" 응답 캐시 (v0.4.8, v0.6.0 문구 변경) ----------
 *  매번 TTS API를 부르면 1~2초가 더 걸린다. 부팅 뒤 OpenAI 키가 있고 Wi-Fi가 붙으면
 *  "네, 주인님!"을 딱 한 번 TTS로 받아 저장소(WAKE_REPLY_NAME = wake_reply_master.wav)에 저장하고
 *  PSRAM에도 올려 둔다. 호출어가 인정되면 이 WAV를 바로 재생한다(API 호출 없음).
 *  캐시가 아직 없으면 기존처럼 딩동만 울린다. */

static void wake_reply_free(void)
{
    if (s_wake_wav != NULL) {
        heap_caps_free(s_wake_wav);
        s_wake_wav = NULL;
        s_wake_wav_len = 0;
    }
}

static bool wake_reply_load_file(void)
{
    /* v0.5.0: 호출 응답 캐시도 SD카드 우선(/sdcard/wake_reply_master.wav), 없으면 /storage */
    char path[96];
    if (!memo_store_cache_path(WAKE_REPLY_NAME, path, sizeof(path))) {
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
    if (sz < 64 || sz > WAKE_REPLY_MAX) {
        fclose(fp);
        return false;
    }
    rewind(fp);
    uint8_t *buf = (uint8_t *)alloc_big((size_t)sz);
    if (buf == NULL) {
        fclose(fp);
        return false;
    }
    const size_t r = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (r != (size_t)sz || memcmp(buf, "RIFF", 4) != 0) {
        heap_caps_free(buf);
        return false;
    }
    wake_reply_free();
    s_wake_wav_len = (size_t)sz; /* 길이를 먼저 넣고 포인터를 바꿔 재생 중인 쪽이 헛값을 보지 않게 */
    s_wake_wav = buf;
    ESP_LOGI(TAG, "호출 응답 캐시 재사용: %u바이트", (unsigned)s_wake_wav_len);
    return true;
}

static void wake_reply_save_file(const uint8_t *wav, size_t len)
{
    char path[96];
    if (!memo_store_cache_path(WAKE_REPLY_NAME, path, sizeof(path))) {
        ESP_LOGW(TAG, "호출 응답 캐시 경로를 만들지 못했습니다");
        return;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        ESP_LOGW(TAG, "호출 응답 캐시 파일을 열지 못했습니다: %s (errno %d)", path, errno);
        return;
    }
    const size_t w = fwrite(wav, 1, len, fp);
    fclose(fp);
    if (w != len) {
        ESP_LOGW(TAG, "호출 응답 캐시 파일 쓰기 실패 (%u/%u)", (unsigned)w, (unsigned)len);
    }
}

/* TTS 1회 → 파일 + PSRAM */
static bool wake_reply_fetch(void)
{
    uint8_t *buf = (uint8_t *)alloc_big(WAKE_REPLY_MAX);
    if (buf == NULL) {
        ESP_LOGW(TAG, "호출 응답 캐시 버퍼 할당 실패");
        return false;
    }
    size_t len = 0;
    if (!audio_tts_wav_buffer(WAKE_REPLY_TEXT, buf, WAKE_REPLY_MAX, &len)) {
        ESP_LOGW(TAG, "호출 응답 TTS 실패: %s", audio_last_error());
        heap_caps_free(buf);
        return false;
    }
    wake_reply_save_file(buf, len);
    wake_reply_free();
    s_wake_wav_len = len;
    s_wake_wav = buf;
    ESP_LOGI(TAG, "호출 응답 캐시 준비 완료: \"%s\" %u바이트", WAKE_REPLY_TEXT, (unsigned)len);
    return true;
}

static bool wake_reply_ready(void)
{
    return s_wake_wav != NULL && s_wake_wav_len > 44;
}

/* 캐시된 응답을 재생한다 (블로킹). 캐시가 없으면 false */
static bool wake_reply_play(void)
{
    if (!wake_reply_ready()) {
        return false;
    }
    return audio_play_wav_memory(s_wake_wav, s_wake_wav_len);
}

/* 캐시 준비 태스크 — 키·Wi-Fi가 준비되면 SPIFFS 파일을 읽고, 없으면 TTS로 한 번 받는다 */
static void wake_cache_task(void *arg)
{
    (void)arg;
    const char *last = "";
    for (int i = 0; i < 12 && !wake_reply_ready(); i++) {
        if (oai_key_is_set() && wifi_mgr_state() == WIFI_MGR_CONNECTED) {
            if (wake_reply_load_file() || wake_reply_fetch()) {
                break;
            }
            last = audio_last_error();
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    if (!wake_reply_ready()) {
        ESP_LOGW(TAG, "호출 응답 캐시를 만들지 못했습니다 (%s) — 딩동으로 대신합니다",
                 (last[0] != '\0') ? last : "키/Wi-Fi 없음");
    }
    s_wake_cache_running = false;
    vTaskDelete(NULL);
}

/* 필요하면 캐시 태스크를 (다시) 띄운다 — 호출어 감시 루프에서도 부른다 */
static void wake_cache_kick(void)
{
    if (wake_reply_ready() || s_wake_cache_running) {
        return;
    }
    if (!oai_key_is_set() || wifi_mgr_state() != WIFI_MGR_CONNECTED) {
        return;
    }
    s_wake_cache_running = true;
    /* v0.9.13: 6144 → 10240 — 캐시 파일이 없을 때 이 태스크가 호출 응답 TTS(HTTPS/TLS 핸드셰이크)를 직접 받는다.
     *  ttspair(8192)처럼 TLS 핸드셰이크 여유를 주고, 호출 응답을 만드는 voice 태스크(10240→12288)와 같은 크기로 둔다. */
    if (xTaskCreate(wake_cache_task, "wakecache", 10240, NULL, 3, NULL) != pdPASS) {
        s_wake_cache_running = false;
        ESP_LOGW(TAG, "호출 응답 캐시 태스크 생성 실패");
    }
}

bool voice_voice_memo_start(void)
{
    return send_cmd(CMD_VOICE_MEMO, 0);
}

bool voice_voice_memo_stop(void)
{
    if (!vm_rec_active()) {
        return false;
    }
    vm_rec_stop();
    return true;
}

bool voice_voice_memo_cancel(void)
{
    if (!vm_rec_active()) {
        return false;
    }
    vm_rec_cancel();
    return true;
}

/* ---------- 녹음 → 저장 → STT ---------- */

/* v0.4.8: Whisper가 무음·잡음에 대해 뱉는 유튜브 자막류 환각 문장.
 *  이런 글이 오면 메모 텍스트로 저장하지 않고 "최근 변환 글"도 지운다. */
static bool stt_is_hallucination(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    char norm[192];
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0' && o < sizeof(norm) - 1; p++) {
        const unsigned char c = *p;
        if (c < 0x80) {
            if (isalnum(c)) {
                norm[o++] = (char)tolower(c);
            }
        } else if (c >= 0x80) {
            norm[o++] = (char)c; /* 한글 UTF-8 바이트 그대로 */
        }
    }
    norm[o] = '\0';
    if (o < 2) {
        return true; /* 한 글자짜리 잡음 */
    }
    static const char *const junk[] = {
        "업로드동의", "시청해주셔서", "구독과좋아요", "구독좋아요", "좋아요와구독",
        "구독과함께", "알림설정", "mbc뉴스", "kbs뉴스", "sbs뉴스", "jtbc뉴스", "ytn",
        "다음영상", "이영상", "영상편집", "자막", "뉴스를전해", "뉴스입니다",
        "thanksforwatching", "subscribe", "subtitles", "amaraorg", "transcribedby",
    };
    for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) {
        if (strstr(norm, junk[i]) != NULL) {
            return true;
        }
    }
    return false;
}

/* v0.4.8: Whisper는 무음·잡음에서 prompt 글을 그대로 따라 읽는(메아리) 경우가 있다.
 *  prompt에 넣은 매장 용어가 두 개 이상 겹치면 메아리로 보고 메모 텍스트에서 뺐다.
 *  v0.4.9: 호출어 감시에는 prompt를 보내지 않으므로 이 필터는 본 명령 녹음에만 쓰인다.
 *  v0.5.0: "아리야" 질문이 "삼겹살 목살 갈비 마진 계산해줘"처럼 정육 용어를 두 개 이상 담아도
 *    막히지 않게 바꿨다. 힌트 문장(STT_PROMPT_KO = 고니봇, 알람, 세금계산서, 납품, 마감, 삼겹살,
 *    목살, 갈비, 정육, 아리야)의 절반 이상(5개)이 겹치거나, 앞 세 단어(알람→계산서→납품)가
 *    순서대로 나올 때만 메아리로 본다. */
static bool stt_is_prompt_echo(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    static const char *const words[] = {"알람", "계산서", "납품", "마감", "삼겹살", "목살", "갈비", "정육", "고니봇"};
    int hits = 0;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strstr(text, words[i]) != NULL) {
            hits++;
        }
    }
    if (hits >= 5) {
        return true;
    }
    const char *a = strstr(text, "알람");
    if (a != NULL) {
        const char *b = strstr(a + 1, "계산서");
        if (b != NULL && strstr(b + 1, "납품") != NULL) {
            return true;
        }
    }
    return false;
}

/* v0.6.0: 고니봇 → 피클 직접 명령. AI 두뇌가 [PICKLE]로 분류하면 ntfy 토픽으로 원문을 보내고
 *  "피클에 전달했어요!"를 TTS로 바로 들려준다. 토픽이 없으면 안내만 한다. */
static void do_pickle_dispatch(const char *heard)
{
    char topic[NTFY_TOPIC_BUF];
    status_client_get_ntfy_topic(topic, sizeof(topic));
    const char *reply;
    char nerr[128] = "";
    st_set_answer("");
    st_set_error("");

    if (topic[0] == '\0') {
        reply = PICKLE_REPLY_NO_TOPIC; /* "피클 연결이 아직 설정되지 않았어요" */
        st_set_error("피클 ntfy 토픽 없음 (Gist ntfy_topic 또는 웹 설정)");
        ESP_LOGW(TAG, "피클 명령이지만 ntfy 토픽이 없습니다: \"%.120s\"", heard);
    } else {
        st_set_state("transcribing", false);
        ui_voice_listen(true, "피클에 전달 중");
        ui_post_note("피클에 전달 중");
        const bool sent = audio_ntfy_send(topic, heard, nerr, sizeof(nerr));
        if (sent) {
            reply = PICKLE_REPLY_OK; /* "피클에 전달했어요!" */
            st_set_error("");
            ESP_LOGI(TAG, "피클 명령 전달: \"%.120s\"", heard);
        } else {
            reply = PICKLE_REPLY_FAILED;
            st_set_error(nerr[0] != '\0' ? nerr : "피클 전달 실패");
            ESP_LOGW(TAG, "피클 명령 전달 실패: %s", nerr);
        }
    }

    st_set_answer(reply);
    st_set_state("playing", false);
    ui_voice_qa(heard, reply, 120000);
    const bool spoke = audio_tts_speak(reply);
    st_set_state("idle", false);
    if (!spoke) {
        st_set_error(audio_last_error());
        ui_post_note("안내 소리 재생 실패");
        ui_voice_qa(heard, reply, 4000);
    } else {
        ui_post_note(reply);
        ui_voice_qa(heard, reply, 6000);
    }
}

/* ---------- v0.6.5: 보드 자체 알람·타이머 명령 ---------------------------- */

#define ALARM_TTS_TRIES_MAX 2 /* 알람 TTS 문장을 받지 못했을 때 다시 시도하는 최대 횟수 */

/* v0.9.14: AI 태그가 알람·타이머 설정 태그인지 (앞쪽 공백·따옴표·여는 대괄호 허용, 대소문자 무시) */
static bool alarm_tag_starts(const char *tag, const char *want)
{
    if (tag == NULL || want == NULL) {
        return false;
    }
    const char *p = tag;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '"' || *p == '\'' || *p == '`') {
        p++;
    }
    if (*p == '[') {
        p++;
    }
    for (size_t i = 0; want[i] != '\0'; i++) {
        char c = p[i];
        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        if (c != want[i]) {
            return false;
        }
    }
    return true;
}

/* v0.9.14: AI 알람 태그 인자에서 HH:MM만 뽑아 화면 문구("알람 설정 완료: 07:50")를 통일한다 */
static void alarm_tag_hhmm(const char *tag, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return;
    }
    out[0] = '\0';
    for (const char *p = tag; p != NULL && *p != '\0'; p++) {
        if (*p != ':') {
            continue;
        }
        const char *q = p;
        while (q > tag && isdigit((unsigned char)q[-1])) {
            q--;
        }
        if (q == p || (p - q) > 2 || !isdigit((unsigned char)p[1])) {
            continue;
        }
        const int h = atoi(q);
        const int m = atoi(p + 1);
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
            snprintf(out, cap, "%02d:%02d", h, m);
            return;
        }
    }
}

/* v0.6.5: AI 두뇌가 [ALARM_SET]·[ALARM_TIMER]·[ALARM_LIST]·[ALARM_CANCEL] 태그로 답하면
 * 피클(ntfy)로 보내지 않고 보드 안 알람 모듈(main/alarm.c)이 실행하고 TTS로 답한다.
 * v0.9.14: 설정 태그면 먼저 "네, 알겠습니다." → 실제 저장·확인 결과 문구(성공: "… 알람 설정해 뒀습니다." / 실패: ALARM_FAIL_TEXT). */
static void do_alarm_command(const char *heard, const char *tag)
{
    char reply[320] = "";
    st_set_answer("");
    st_set_error("");
    const bool is_set = alarm_tag_starts(tag, "ALARM_SET") || alarm_tag_starts(tag, "ALARM_TIMER");
    if (is_set) {
        st_set_state("playing", false);
        ui_voice_listen(true, ALARM_ACK_TEXT);
        audio_tts_speak(ALARM_ACK_TEXT);
    }
    if (!alarm_handle_tag(tag, timesync_epoch(), reply, sizeof(reply)) || reply[0] == '\0') {
        snprintf(reply, sizeof(reply), "알람 명령을 처리하지 못했어요.");
        st_set_error("알람 태그 해석 실패");
    }
    char disp[160];
    snprintf(disp, sizeof(disp), "%s", reply);
    if (alarm_tag_starts(tag, "ALARM_SET") && strstr(reply, ALARM_DONE_SUFFIX) != NULL) {
        char hhmm[8];
        alarm_tag_hhmm(tag, hhmm, sizeof(hhmm));
        if (hhmm[0] != '\0') {
            snprintf(disp, sizeof(disp), "알람 설정 완료: %s", hhmm);
        }
    }
    st_set_answer(reply);
    st_set_state("playing", false);
    ui_voice_qa(heard, disp, 120000);
    const bool spoke = audio_tts_speak(reply);
    st_set_state("idle", false);
    if (!spoke) {
        st_set_error(audio_last_error());
        ui_post_note("안내 소리 재생 실패");
        ui_voice_qa(heard, disp, 4000);
    } else {
        ui_post_note(disp);
        ui_voice_qa(heard, disp, 6000);
    }
    ESP_LOGI(TAG, "알람 명령: \"%.120s\" → \"%.120s\" → \"%s\"", heard, tag, reply);
    sd_log("ALARM", "명령 \"%.70s\" → \"%.80s\"", heard, reply);
}

/* v0.9.14: 음성 알람 설정 — 호출어("아리야") 뒤 명령과 버튼 [녹음] 일반 녹음 공통.
 *  STT 문장에 명확한 알람·타이머 설정 의도가 있으면 AI 두뇌를 거치지 않고 바로:
 *    ① "네, 알겠습니다." 먼저 재생(짧은 캐시 문구 — SD TTS 캐시)
 *    ② alarm_add_abs/alarm_add_timer(NVS 커밋 포함) + 슬롯 확인(alarm_voice_commit)
 *    ③ 성공했을 때만 "○○시 ○○분 알람 설정해 뒀습니다." / 실패면 "알람 저장에 실패했습니다. 웹에서 확인해 주세요."
 *  v0.9.13 호출어 감시용 STT 게이트와 무관한 본 명령 경로다(사용자가 직접 말한 명시적 알람 명령).
 *  반환 true = 알람 설정 요청으로 처리했음(호출자가 일반 메모 안내를 다시 말하지 않는다). */
static bool try_voice_alarm_set(const char *text)
{
    const time_t now = timesync_epoch();
    const bool clock_ok = timesync_valid();
    alarm_voice_intent_t it;
    memset(&it, 0, sizeof(it));
    const alarm_voice_parse_t pr = alarm_voice_parse_set(text, now, clock_ok, &it);
    if (pr == ALARM_VOICE_NONE) {
        return false;
    }

    st_set_error("");
    st_set_state("playing", false);

    /* ① 먼저 짧게 "네, 알겠습니다." — 같은 문구는 SD TTS 캐시에서 바로 재생된다 */
    ui_voice_listen(true, ALARM_ACK_TEXT);
    ui_voice_qa(text, ALARM_ACK_TEXT, 120000);
    audio_tts_speak(ALARM_ACK_TEXT);

    /* ② 실제 저장 + NVS 커밋 + 슬롯 확인 */
    alarm_voice_outcome_t oc;
    alarm_voice_commit(&it, now, &oc);

    /* ③ 저장 성공이 확인됐을 때만 완료 문구 — 실패면 실패 사실을 그대로 말한다 */
    st_set_answer(oc.reply);
    if (!oc.ok) {
        st_set_error(oc.reason);
    }
    st_set_state("playing", false);
    ui_voice_qa(text, oc.display, 120000);
    const bool spoke = audio_tts_speak(oc.reply);
    st_set_state("idle", false);
    if (!spoke) {
        ui_post_note("안내 소리 재생 실패");
    } else {
        ui_post_note(oc.ok ? oc.display : oc.reply);
    }
    ui_voice_qa(text, oc.display, 6000);

    if (oc.ok) {
        ESP_LOGI(TAG, "알람 음성 설정 OK: \"%s\" → %s (slot=%d)", text, oc.reply, oc.slot);
        if (oc.kind == ALARM_KIND_ABS) {
            sd_log("ALARM", "음성 설정 OK %s — %s (slot=%d, \"%.60s\")", oc.hhmm, oc.reply, oc.slot, text);
        } else {
            sd_log("ALARM", "음성 타이머 OK %d초 (%s) — %s (slot=%d, \"%.60s\")", oc.timer_sec, oc.speech, oc.reply,
                   oc.slot, text);
        }
    } else {
        ESP_LOGW(TAG, "알람 음성 설정 FAIL: \"%s\" — %s", text, oc.reason);
        sd_log("ALARM", "음성 설정 FAIL %s — \"%.60s\"", oc.reason, text);
    }
    return true;
}

/* 알람 반복 사이 대기 — 100ms 조각으로 나누어 끄기 요청(alarm_ring_stop)에 빨리 반응한다 */
static bool alarm_wait_ms(int ms)
{
    const int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    while (esp_timer_get_time() < end) {
        if (alarm_ring_stop_requested()) {
            return true;
        }
        int chunk = (int)((end - esp_timer_get_time()) / 1000);
        if (chunk > 100) {
            chunk = 100;
        }
        if (chunk < 10) {
            chunk = 10;
        }
        vTaskDelay(pdMS_TO_TICKS(chunk));
    }
    return alarm_ring_stop_requested();
}

/* v0.6.6: 커스텀 알람음 — SD카드에 /sdcard/sounds/alarm.wav가 있으면 기본 딩동 대신 그 WAV를
 *  재생하고, 없거나 재생에 실패하면 예전처럼 딩동으로 폴백한다. voice 태스크에서만 부른다.
 *  v0.9.1: 기본 딩동은 스피커를 한 번만 열고 160ms 워밍업 뒤 "딩-동"을 두 번 이어 내는
 *  audio_play_alarm_chime()으로 바꿨다(첫 음이 잘려 "삡" 한 번만 들리던 문제). */
static bool alarm_sound_play(void)
{
    /* v0.9.3: 효과음 팩(sound_pack)에서 고른 알람음 — 없으면 v0.6.6 alarm.wav, 그다음 기본 딩-동 2연속 */
    if (snd_play(SND_SLOT_ALARM)) {
        return true;
    }
    return audio_play_alarm_chime();
}

/* v0.9.1: 알람 울림 중 음성 끄기 — 인식된 문장에 끄기 키워드가 있는지.
 *  공백·문장부호는 무시하고 이어 붙인 compact 문자열에서 여러 글자 키워드를 찾고,
 *  "꺼"·"ok"처럼 짧아서 다른 낱말 안에 우연히 들어가기 쉬운 말은 낱말 경계(tokens)로만 인정한다.
 *  ("알겠어", "알람 멈춰", "그만", "꺼줘", "꺼", "오케이", "됐어" → true / "꺼내 줘", "꺼져", "book" → false)
 *  호스트 단위 테스트에서 이 함수 본문만 떼어 컴파일할 수 있게 한 함수 안에 모두 들어 있다. */
static bool alarm_voice_stop_match(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    char compact[192];
    char tokens[200]; /* 앞뒤와 낱말 사이를 공백 하나로 둘러싼 형태: " 꺼 멈춰 " */
    size_t co = 0;
    size_t to = 0;
    tokens[to++] = ' ';
    bool in_token = false;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0' && co + 4 < sizeof(compact); p++) {
        const unsigned char c = *p;
        if (c < 0x80) {
            if (isalnum(c)) {
                const char lc = (char)tolower(c);
                compact[co++] = lc;
                if (to + 2 < sizeof(tokens)) {
                    if (!in_token) {
                        tokens[to++] = ' ';
                    }
                    tokens[to++] = lc;
                }
                in_token = true;
            } else {
                in_token = false;
            }
        } else {
            compact[co++] = (char)c; /* 한글 UTF-8 바이트 그대로 */
            if (to + 2 < sizeof(tokens)) {
                if (!in_token) {
                    tokens[to++] = ' ';
                }
                tokens[to++] = (char)c;
            }
            in_token = true;
        }
    }
    compact[co] = '\0';
    if (to + 1 < sizeof(tokens)) {
        tokens[to++] = ' ';
    }
    tokens[to] = '\0';

    static const char *const phrases[] = {
        "알겠어", "알았어", "알람멈", "알람꺼", "알람정지", "알람끝", "알람그만",
        "멈춰", "멈추", "그만", "꺼줘", "됐어", "오케이", "확인", "일어났",
        "중지", "정지", "시끄", "조용",
    };
    for (size_t i = 0; i < sizeof(phrases) / sizeof(phrases[0]); i++) {
        if (strstr(compact, phrases[i]) != NULL) {
            return true;
        }
    }
    /* 한 글자 "꺼"와 "ok"는 낱말 단위로만: "꺼" / "꺼요" / "꺼라" / "꺼버려" / "ok" / "okay" */
    static const char *const words[] = {
        " 꺼 ", " 꺼요 ", " 꺼라 ", " 꺼버려 ", " 꺼버려줘 ", " ok ", " okay ",
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strstr(tokens, words[i]) != NULL) {
            return true;
        }
    }
    return false;
}

/* v0.9.1: 알람 울림 중 음성 끄기 — 30ms 서브프레임 RMS로 말소리를 잡아 s_rec_buf+44에 녹음한다.
 *  ALARM_VOICE_LISTEN_MS(3초) 동안 마이크를 열어 말소리(30ms RMS > VOICE_VAD_MIN_RMS)를 기다리고,
 *  말소리가 시작되면 첫 음절이 잘리지 않게 90ms 앞 여유부터 최대 ALARM_VOICE_MAX_REC_MS까지 이어 녹음한다.
 *  유효 발화(누적 ALARM_VOICE_MIN_SPEECH_MS 이상 & 피크 VOICE_STT_MIN_PEAK 이상)면 녹음한 샘플 수를
 *  s_rec_buf+44 첫 칸부터 돌려주고, 없으면 0. alarm_ring_stop_requested()(버튼·터치 끄기)면 즉시 빠져나온다. */
static int alarm_voice_capture(void)
{
    if (s_rec_buf == NULL) {
        return 0;
    }
    if (!audio_mic_open()) {
        ESP_LOGW(TAG, "알람 음성 끄기: 마이크 열기 실패 — %s", audio_last_error());
        return 0;
    }
    int16_t *dst = (int16_t *)(s_rec_buf + 44);
    const int frame = HOTWORD_FRAME_SAMPLES; /* 30ms = 480 샘플 */
    const int listen_frames = ALARM_VOICE_LISTEN_MS / 30;
    const int max_speech_samples = AUDIO_REC_RATE * ALARM_VOICE_MAX_REC_MS / 1000;
    const int max_total = AUDIO_REC_RATE * (ALARM_VOICE_LISTEN_MS + ALARM_VOICE_MAX_REC_MS) / 1000; /* 5.5초 < s_rec_buf 10초 */
    int total = 0;
    int speech_start = -1; /* 발화 시작 샘플 위치 (3프레임 = 90ms 앞 여유 포함) */
    int speech_ms = 0;
    int silence_ms = 0;
    int peak = 0;
    bool done = false;
    for (int f = 0; f < listen_frames + ALARM_VOICE_MAX_REC_MS / 30 && !done; f++) {
        if (alarm_ring_stop_requested()) {
            break;
        }
        if (total + frame > max_total) {
            break;
        }
        const int n = audio_mic_read(dst + total, frame);
        if (n <= 0) {
            break;
        }
        int64_t sum = 0;
        for (int i = 0; i < n; i++) {
            const int32_t v = dst[total + i];
            sum += (int64_t)v * v;
        }
        const int rms = (int)sqrtf((float)sum / (float)n);
        if (rms > peak) {
            peak = rms;
        }
        mic_level_publish(rms);
        if (rms > VOICE_VAD_MIN_RMS) {
            if (speech_start < 0) {
                speech_start = total - 3 * frame;
                if (speech_start < 0) {
                    speech_start = 0;
                }
            }
            speech_ms += 30;
            silence_ms = 0;
        } else if (speech_start >= 0) {
            silence_ms += 30;
            if (silence_ms >= ALARM_VOICE_END_SILENCE_MS) {
                done = true;
            }
        }
        total += n;
        if (speech_start >= 0 && total - speech_start >= max_speech_samples) {
            done = true;
        }
        if (speech_start < 0 && (f + 1) >= listen_frames) {
            break; /* 듣기 시간 3초 동안 말소리가 없음 */
        }
    }
    audio_mic_close();
    if (speech_start < 0 || speech_ms < ALARM_VOICE_MIN_SPEECH_MS || peak < VOICE_STT_MIN_PEAK) {
        return 0;
    }
    int samples = total - speech_start;
    if (samples > max_speech_samples) {
        samples = max_speech_samples;
    }
    if (speech_start > 0) {
        memmove(dst, dst + speech_start, (size_t)samples * sizeof(int16_t));
    }
    return samples;
}

/* v0.9.1: 알람 반복 사이 대기 — 기존 alarm_wait_ms(ALARM_RING_WAIT_MS) 구간에 음성 끄기 감지를 얹는다.
 *  스피커가 닫힌 반이중 상태라 자기 소리 오탐이 없다.
 *  1) 120ms 여운 뒤 약 3초 마이크를 열어 말소리를 잡는다 (버튼·터치 끄기 요청이 오면 즉시 true).
 *  2) 유효 발화가 있으면 Whisper STT로 바꿔 끄기 키워드(alarm_voice_stop_match)가 있으면
 *     alarm_ring_stop() + sd_log + 짧은 확인 비프 → true (울림 종료·화면 복귀).
 *  3) 말소리가 없거나 키워드가 아니면 남은 시간만큼 기존처럼 쉬고 false (다음 반복 계속).
 *  듣기 키(OpenAI 또는 Groq)가 없으면 기존 alarm_wait_ms()로 안전 폴백. */
static bool alarm_wait_voice_or_stop(void)
{
    if (!ai_engine_stt_ready() || s_rec_buf == NULL) {
        return alarm_wait_ms(ALARM_RING_WAIT_MS);
    }
    if (alarm_wait_ms(120)) {
        return true; /* 재생 여운 뒤 마이크 열기 */
    }
    const int64_t t0 = esp_timer_get_time();
    const int samples = alarm_voice_capture();
    if (alarm_ring_stop_requested()) {
        return true;
    }
    if (samples > 0) {
        wav_write_header(s_rec_buf, (uint32_t)samples * 2);
        const size_t wav_len = 44 + (size_t)samples * 2;
        char heard[MEMO_TEXT_MAX] = "";
        char err[128] = "";
        if (audio_stt_wav(s_rec_buf, wav_len, heard, sizeof(heard), err, sizeof(err), STT_PROMPT_KO)) {
            if (heard[0] != '\0' && !stt_is_hallucination(heard) && !stt_is_prompt_echo(heard)) {
                ESP_LOGI(TAG, "알람 중 들은 말: \"%.120s\"", heard);
                if (alarm_voice_stop_match(heard)) {
                    alarm_ring_stop();
                    sd_log("ALARM", "음성으로 끔: \"%.70s\"", heard);
                    audio_play_abort_set(NULL); /* 끄기 플래그가 켜진 뒤라 확인 비프는 중단 없이 재생 */
                    audio_play_beep(1568, 90);
                    ESP_LOGI(TAG, "알람 음성 끄기: \"%.120s\"", heard);
                    return true;
                }
            }
        } else if (err[0] != '\0') {
            ESP_LOGW(TAG, "알람 음성 끄기 STT 실패: %s", err);
        }
    }
    if (alarm_ring_stop_requested()) {
        return true;
    }
    const int elapsed_ms = (int)((esp_timer_get_time() - t0) / 1000);
    const int remain = ALARM_RING_WAIT_MS - elapsed_ms;
    return alarm_wait_ms(remain > 0 ? remain : 200);
}

/* v0.6.5: 알람 울림 — 화면(UI_MODE_ALARM) + 딩동 + TTS("고니 님, 오전 9시 50분 알람입니다!")를
 * 사용자가 끄거나 ALARM_RING_TIMEOUT_MS(2분)가 될 때까지 ALARM_RING_WAIT_MS 간격으로 반복한다.
 * 끄기: 가운데 PWR·옆 물리 버튼(+/KEY·BOOT/-)·화면 터치 → alarm_ring_stop() → 중단 플래그를
 * audio_play_abort_set()으로 넘겨 재생 중인 소리도 조각(64~128ms) 단위로 바로 멈춘다.
 * v0.9.1: 떨림 사이 반이중 대기에서 "알겠어"/"알람 멈춰" 같은 음성 끄기도 듣는다(alarm_wait_voice_or_stop).
 * 울린 일회성 알람은 alarm_ring_finish()에서 비활성화하고 NVS에 저장한다. */
static void do_alarm_ring(int slot)
{
    alarm_slot_t it;
    if (!alarm_get(slot, &it)) {
        alarm_ring_finish(slot);
        return;
    }
    const time_t now = timesync_epoch();
    char hhmm[16];
    char when[64];
    char desc[80];
    char speech[160];
    alarm_format_kst(it.target, hhmm, sizeof(hhmm));
    alarm_format_speech(it.target, now, when, sizeof(when));
    if (it.kind == ALARM_KIND_TIMER) {
        char dur[32];
        if (it.label[0] != '\0') {
            snprintf(dur, sizeof(dur), "%s", it.label);
        } else {
            alarm_format_duration(it.timer_sec, dur, sizeof(dur));
        }
        snprintf(desc, sizeof(desc), "%s 타이머", dur);
        snprintf(speech, sizeof(speech), "고니 님, %s 타이머 시간입니다!", dur);
    } else {
        snprintf(desc, sizeof(desc), "%s 알람", when);
        snprintf(speech, sizeof(speech), "고니 님, %s 알람입니다!", when);
    }
    st_set_error("");
    st_set_answer(desc);
    st_set_state("playing", false); /* KITT 스캐너 활발 모드 */
    ui_show_alarm(hhmm, desc);
    ESP_LOGI(TAG, "알람 울림 시작: slot=%d kind=%d %s — \"%s\"", slot, it.kind, hhmm, speech);
    sd_log("ALARM", "울림 시작 slot=%d %s — %s%s", slot, hhmm, desc,
           (snd_selected(SND_SLOT_ALARM)[0] != '\0' ||
            (memo_store_on_sd() && sd_alarm_sound_exists())) ? " (커스텀 알람음)" : " (기본 딩동)");

    /* 볼륨: 0%(음소거)는 존중하고, 1~59%면 울림 동안만 60%로 올려 확실히 들리게 (NVS vol은 그대로) */
    const int vol0 = audio_volume_get();
    const bool boosted = (vol0 > 0 && vol0 < ALARM_TEMP_MIN_VOL);
    if (boosted) {
        audio_volume_temp_set(ALARM_TEMP_MIN_VOL);
    }
    audio_play_abort_set(alarm_ring_stop_ptr());

    /* TTS 문장은 첫 회에 한 번만 받아 PSRAM에 캐시해 반복 재생한다 (API 절약 + 반복이 바로 시작) */
    if (s_alarm_wav == NULL) {
        s_alarm_wav = (uint8_t *)alloc_big(ALARM_TTS_BUF_MAX);
    }
    s_alarm_wav_len = 0;
    int tts_tries = 0;

    const int64_t t_start = esp_timer_get_time();
    bool timed_out = false;
    while (!alarm_ring_stop_requested()) {
        if ((esp_timer_get_time() - t_start) >= (int64_t)ALARM_RING_TIMEOUT_MS * 1000) {
            timed_out = true;
            break;
        }
        alarm_sound_play();
        if (alarm_ring_stop_requested()) {
            break;
        }
        if (s_alarm_wav_len > 0) {
            audio_play_wav_memory(s_alarm_wav, s_alarm_wav_len);
        } else if (oai_key_is_set() && s_alarm_wav != NULL && tts_tries < ALARM_TTS_TRIES_MAX) {
            tts_tries++;
            if (audio_tts_wav_buffer(speech, s_alarm_wav, ALARM_TTS_BUF_MAX, &s_alarm_wav_len)) {
                if (s_alarm_wav_len > 0) {
                    audio_play_wav_memory(s_alarm_wav, s_alarm_wav_len);
                }
            } else {
                s_alarm_wav_len = 0;
                ESP_LOGW(TAG, "알람 TTS 실패(%d/%d): %s", tts_tries, ALARM_TTS_TRIES_MAX, audio_last_error());
            }
        }
        /* v0.9.1: 대기 중 음성 끄기 감지 — "알겠어"/"알람 멈춰" 등이면 여기서 끄고 빠져나온다 */
        if (alarm_wait_voice_or_stop()) {
            break;
        }
    }
    const bool stopped = alarm_ring_stop_requested();
    audio_play_abort_set(NULL);
    if (boosted) {
        audio_volume_temp_set(-1);
    }
    if (s_alarm_wav != NULL) {
        heap_caps_free(s_alarm_wav);
        s_alarm_wav = NULL;
    }
    s_alarm_wav_len = 0;
    alarm_ring_finish(slot); /* 일회성 알람 자동 비활성화 + NVS 저장 + 울림 상태 해제 */
    st_set_state("idle", false);
    ui_return_to_clock();
    ESP_LOGI(TAG, "알람 종료: slot=%d (%s)", slot, stopped ? "사용자가 끔" : (timed_out ? "2분 시간 초과" : "종료"));
    sd_log("ALARM", "울림 종료 slot=%d (%s)", slot, stopped ? "사용자가 끔" : (timed_out ? "2분 시간 초과" : "종료"));
}

/* ---------- v0.6.4: 음성 브리핑 명령 · 연속 대화 ---------- */

/* 공백·문장부호를 지우고 영문 소문자/숫자/한글(UTF-8)만 남긴다 (브리핑·종료 의사 판정용) */
static void norm_ko(const char *text, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return;
    }
    size_t o = 0;
    if (text != NULL) {
        for (const unsigned char *p = (const unsigned char *)text; *p != '\0' && o + 4 < cap; p++) {
            const unsigned char c = *p;
            if (c < 0x80) {
                if (isalnum(c)) {
                    out[o++] = (char)tolower(c);
                }
            } else {
                out[o++] = (char)c; /* 한글 UTF-8 바이트 그대로 */
            }
        }
    }
    out[o] = '\0';
}

/* v0.6.4: "아리야" 뒤 말한 내용이 오늘 브리핑을 바로 들으라는 요청인지.
 *  "브리핑"이 들어가고, 설정·변경·알람 같은 다른 작업(예: "브리핑 알림 설정", "브리핑 문구 변경")이
 *  아니면 브리핑 재생(do_briefing)으로 보낸다. */
static bool is_briefing_request(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    char norm[256];
    norm_ko(text, norm, sizeof(norm));
    if (strstr(norm, "브리핑") == NULL && strstr(norm, "briefing") == NULL) {
        return false;
    }
    static const char *const other[] = {"설정", "변경", "바꿔", "바꾸", "수정", "등록", "예약",
                                        "알람", "알림", "리마인더", "타이머", "스케줄", "취소", "삭제",
                                        "보내", "전달", "만들", "작성", "꺼", "켜"};
    for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
        if (strstr(norm, other[i]) != NULL) {
            return false;
        }
    }
    return true;
}

/* v0.6.4: 후속 대화에서 사용자가 끝내려는 말인지("그만", "됐어", "고마워", "수고했어", "종료" 등).
 *  짧은 문장(한글 8자 정도, 정규화 24바이트 이하)에서만 종료 의사로 본다. */
static bool is_end_intent(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    char norm[96];
    norm_ko(text, norm, sizeof(norm));
    const size_t len = strlen(norm);
    if (len == 0 || len > 24) {
        return false;
    }
    static const char *const stems[] = {"그만", "됐", "고마", "고맙", "감사", "수고",
                                       "종료", "끝", "잘가", "잘있어", "빠이"};
    for (size_t i = 0; i < sizeof(stems) / sizeof(stems[0]); i++) {
        if (strstr(norm, stems[i]) != NULL) {
            return true;
        }
    }
    return false;
}

/* v0.8.0: Whisper 결과가 말이 끝나지 않은 미완성 문장인지.
 *  - 말끝이 "..." / "…" / "," / "—" 로 끝나면 미완성
 *  - 마지막 낱말(문장부호·공백을 뗀 뒤)이 "음", "어", "그", "저기", "잠깐", "잠깐만", "그러니까", "그니까",
 *    "근데", "그런데", "그리고", "있잖아", "아니", "말이야" 이면 미완성 (앞이 공백·문장 시작일 때만) */
static bool is_incomplete_utterance(const char *text)
{
    if (text == NULL) {
        return false;
    }
    const char *s = text;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') {
        s++;
    }
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\n' || s[len - 1] == '\r')) {
        len--;
    }
    if (len == 0) {
        return false;
    }
    /* 말끝이 말줄임표·쉼표·줄표면 아직 문장이 안 끝난 것이다 (UTF-8 "…" E2 80 A6, "—" E2 80 94) */
    if (len >= 3 && (memcmp(s + len - 3, "...", 3) == 0 ||
                     memcmp(s + len - 3, "\xE2\x80\xA6", 3) == 0 ||
                     memcmp(s + len - 3, "\xE2\x80\x94", 3) == 0)) {
        return true;
    }
    if (s[len - 1] == ',') {
        return true;
    }
    /* 끝 문장부호를 떼고 마지막 낱말을 본다 */
    while (len > 0) {
        const char c = s[len - 1];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '.' || c == ',' || c == '!' ||
            c == '?' || c == '~') {
            len--;
        } else if (len >= 3 && (memcmp(s + len - 3, "\xE2\x80\xA6", 3) == 0 ||
                                memcmp(s + len - 3, "\xE2\x80\x94", 3) == 0)) {
            len -= 3;
        } else {
            break;
        }
    }
    if (len == 0) {
        return false;
    }
    static const char *const fillers[] = {"잠깐만", "그러니까", "있잖아", "그런데", "그니까", "말이야",
                                          "잠깐", "저기", "근데", "그리고", "음", "어", "그", "아니"};
    for (size_t i = 0; i < sizeof(fillers) / sizeof(fillers[0]); i++) {
        const size_t fl = strlen(fillers[i]);
        if (len >= fl && memcmp(s + len - fl, fillers[i], fl) == 0) {
            if (len == fl) {
                return true;
            }
            /* 낱말 경계: 앞이 문자열 시작이거나 공백/문장부호여야 한다 ("먹었어"의 "어"는 제외) */
            const char prev = s[len - fl - 1];
            if (prev == ' ' || prev == '\t' || prev == '\n' || prev == '\r' || prev == ',' || prev == '.' ||
                prev == '!' || prev == '?' || prev == '~') {
                return true;
            }
        }
    }
    return false;
}

/* v0.8.0: 미완성 문장이면 "계속 말씀하세요"로 짧게 이어 들어 앞 텍스트 뒤에 공백으로 붙인다.
 *  성공(이어 들음)이면 true, PWR 등으로 취소되면 *cancelled=true. */
static bool relisten_append(char *text, size_t cap, bool *cancelled)
{
    if (s_rec_buf == NULL || !ai_engine_stt_ready()) {
        return false;
    }
    ui_voice_listen(true, "계속 말씀하세요");
    ui_post_note("계속 말씀하세요");
    st_set_state("recording", true);
    s_recording = true;
    s_conv_listening = true;
    s_conv_cancel = false;
    st_set_record_sec(0);

    bool cancel = false;
    bool speech = false;
    int peak = 0;
    const int samples = capture_pcm(VOICE_WAKE_REC_SEC, true, CONV_LISTEN_WAIT_MS, &cancel, &speech, &peak);
    s_recording = false;
    s_conv_listening = false;
    st_set_record_sec(0);
    st_set_state("idle", false);
    if (s_conv_cancel) {
        s_conv_cancel = false;
        cancel = true;
    }
    if (cancel) {
        if (cancelled != NULL) {
            *cancelled = true;
        }
        return false;
    }
    if (samples <= 0 || peak < VOICE_STT_MIN_PEAK) {
        return false;
    }

    wav_write_header(s_rec_buf, (uint32_t)samples * 2);
    const size_t wav_len = 44 + (size_t)samples * 2;
    char more[MEMO_TEXT_MAX] = "";
    char err[128] = "";
    st_set_state("transcribing", false);
    ui_voice_listen(true, "생각 중");
    ui_post_note("음성 변환 중");
    audio_play_think_cue(); /* v0.9.6: 생각 중 전환음 (SD think.wav 우선, 없으면 내장 A4→G4) */
    if (!audio_stt_wav(s_rec_buf, wav_len, more, sizeof(more), err, sizeof(err), STT_PROMPT_KO)) {
        st_set_error(err[0] != '\0' ? err : "음성 변환 실패");
        return false;
    }
    if (more[0] == '\0' || stt_is_hallucination(more) || stt_is_prompt_echo(more)) {
        return false;
    }
    size_t cur = strlen(text);
    const size_t add = strlen(more);
    if (cur + 1 + add < cap) {
        if (cur > 0) {
            text[cur++] = ' ';
        }
        memcpy(text + cur, more, add + 1);
    }
    ESP_LOGI(TAG, "미완성 문장 이어 받음: \"%.160s\"", text);
    return true;
}

/* v0.8.0: 미완성 문장이면 최대 2회까지만 이어 듣는다. */
static void relisten_if_incomplete(char *text, size_t cap, bool *cancelled)
{
    if (cancelled != NULL) {
        *cancelled = false;
    }
    for (int tries = 0; tries < 2; tries++) {
        if (!is_incomplete_utterance(text)) {
            break;
        }
        bool cancel = false;
        if (!relisten_append(text, cap, &cancel)) {
            if (cancel && cancelled != NULL) {
                *cancelled = true;
            }
            break;
        }
        st_set_text(text);
        st_set_heard(text, false);
    }
}

/* v0.8.0: 말하는 중 즉시 끊기(바지-인) — 큰 눈 화면 터치(ui.c)·PWR·녹음 버튼이 부른다.
 *  답변 TTS 재생 중이면 중단 플래그를 세우고 true. 재생 중이 아니면 아무 일도 안 한다(false). */
bool voice_tts_abort(void)
{
    if (!s_tts_playing) {
        return false;
    }
    s_tts_abort = true;
    return true;
}

/* v0.8.0: 답변 첫 문장 끝(. ! ? 또는 줄바꿈) 위치 — 나머지 시작 인덱스. 0이면 분할 안 함. */
static size_t sentence_split_pos(const char *text)
{
    if (text == NULL) {
        return 0;
    }
    const size_t n = strlen(text);
    if (n < 16) {
        return 0; /* 아주 짧은 답변은 기존처럼 한 번에 재생 */
    }
    for (size_t i = 0; i < n; i++) {
        const char c = text[i];
        if (c == '.' || c == '!' || c == '?') {
            size_t j = i + 1;
            while (j < n && (text[j] == '.' || text[j] == '!' || text[j] == '?')) {
                j++;
            }
            if (j < n && (text[j] == ' ' || text[j] == '\n' || text[j] == '\t')) {
                size_t k = j;
                while (k < n && (text[k] == ' ' || text[k] == '\n' || text[k] == '\t')) {
                    k++;
                }
                if (k >= n) {
                    return 0; /* 끝 문장부호 뒤가 공백뿐이면 나눌 나머지가 없다 */
                }
                /* 첫 문장이 너무 짧으면(예: "네. ") 다음 문장 끝까지 합쳐서 첫 재생 */
                if (i >= 8 && (n - k) >= 6) {
                    return k;
                }
                i = j - 1; /* 다음 문장 끝을 계속 찾는다 */
                continue;
            }
        } else if (c == '\n') {
            size_t k = i + 1;
            while (k < n && (text[k] == ' ' || text[k] == '\n' || text[k] == '\t')) {
                k++;
            }
            if (k < n && i >= 8 && (n - k) >= 6) {
                return k;
            }
        }
    }
    return 0;
}

/* v0.8.0: 답변 TTS를 첫 문장 → 나머지로 나눠 첫 문장을 먼저 들려준다.
 *  재생 중 바지-인(터치·PWR·녹음 버튼)이 오면 현재/남은 문장을 바로 멈춘다.
 *  반환 true = 정상 재생(또는 사용자가 끊음), false = 재생 실패. *aborted_out = 사용자가 끊음. */
static bool speak_answer(char *text, bool *aborted_out)
{
    if (aborted_out != NULL) {
        *aborted_out = false;
    }
    s_tts_abort = false;
    s_tts_playing = true;
    audio_play_abort_set(&s_tts_abort);

    bool ok;
    const size_t split = sentence_split_pos(text);
    if (split == 0) {
        /* v0.9.6: 답변 시작 직전 준비 차임(E5) 뒤 재생 */
        ok = audio_tts_speak_answer(text);
    } else {
        const char saved = text[split];
        text[split] = '\0';
        /* v0.9.6: 첫 문장을 재생하는 동안 두 번째 문장 TTS를 미리 받아 문장 사이 텀을 없앤다.
         *  (실패하면 예전처럼 첫 문장 → 두 번째 문장 순차 재생으로 폴백) */
        ok = audio_tts_speak_pair(text, text + split);
        text[split] = saved;
    }
    const bool aborted = s_tts_abort;
    s_tts_playing = false;
    audio_play_abort_set(NULL);
    if (aborted_out != NULL) {
        *aborted_out = aborted;
    }
    if (aborted) {
        ESP_LOGI(TAG, "답변 재생 바지-인 — 말하는 중 즉시 끊김");
        return true;
    }
    return ok;
}

/* 새 "아리야" 대화 시작 때 — 지난 대화에서 3분 이상 지났거나 명시적으로 끝났으면 히스토리를 비운다. */
static void conv_history_prepare(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_conv_hist_clear || s_conv_last_us == 0 ||
        (now - s_conv_last_us) > (int64_t)CONV_HIST_TIMEOUT_MS * 1000) {
        audio_chat_history_clear();
        ESP_LOGI(TAG, "대화 히스토리 초기화 (새 대화 시작)");
    }
    s_conv_hist_clear = false;
}

static void conv_history_reset(void)
{
    audio_chat_history_clear();
    s_conv_last_us = 0;
    s_conv_hist_clear = true;
}

/* v0.6.4: 답변 TTS를 마친 뒤 후속 말을 자동으로 듣는 연속 대화 루프.
 *  turn은 지금까지 마친 턴 수(첫 질문을 마쳤으면 2턴째부터 듣는다). CONV_MAX_TURNS(8)턴에서 멈춘다.
 *  - 사용자가 이어서 말하면 맥락(audio.c 히스토리)을 그대로 이어 두뇌 답변 + TTS.
 *  - 후속 대답이 [PICKLE]이면 ntfy로 전달하고 대화를 마친다.
 *  - 말이 없거나(무음·너무 작음·무음 환각) 종료 의사를 보이면 루프를 끝내고 탁상시계로 돌아간다.
 *  - 후속 청취 중 PWR 버튼이 눌리면 key_task가 s_conv_cancel을 세우고 ui_return_to_clock()을 부른다.
 *    여기서는 그 표시를 보고 바로 빠져나와 시계 화면을 건드리지 않는다. */
static void conversation_followup_loop(int turn)
{
    while (turn < CONV_MAX_TURNS) {
        /* 답변 재생이 끝난 뒤 짧은 여유 뒤 후속 청취로 넘어간다. 이 틈에도 PWR 취소를 받는다. */
        s_conv_cancel = false;
        s_conv_listening = true;
        vTaskDelay(pdMS_TO_TICKS(CONV_FOLLOWUP_GAP_MS));
        if (s_conv_cancel) {
            s_conv_listening = false;
            s_conv_cancel = false;
            ESP_LOGI(TAG, "후속 청취 취소 → 대화 종료");
            return;
        }

        ui_voice_listen(true, "더 말씀하세요");
        ui_post_note("후속 질문 듣는 중");
        st_set_state("recording", true);
        s_recording = true;
        st_set_record_sec(0);

        bool cancelled = false;
        bool speech = false;
        int peak = 0;
        const int samples = capture_pcm(VOICE_WAKE_REC_SEC, true, CONV_LISTEN_WAIT_MS, &cancelled, &speech, &peak);
        s_recording = false;
        s_conv_listening = false;
        st_set_record_sec(0);
        st_set_state("idle", false);

        if (s_conv_cancel) {
            s_conv_cancel = false;
            ESP_LOGI(TAG, "후속 청취 취소(PWR 등) → 대화 종료");
            return; /* 시계 복귀는 PWR 쪽(ui_return_to_clock)이 이미 처리했다 */
        }
        if (samples <= 0 || peak < VOICE_STT_MIN_PEAK) {
            ESP_LOGI(TAG, "후속 말 없음(samples=%d, peak=%d, cancelled=%d) → 대화 종료", samples, peak,
                     cancelled ? 1 : 0);
            ui_voice_listen_done(NULL, 800);
            return;
        }

        wav_write_header(s_rec_buf, (uint32_t)samples * 2);
        const size_t wav_len = 44 + (size_t)samples * 2;
        char text[MEMO_TEXT_MAX] = "";
        char err[128] = "";
        if (!ai_engine_stt_ready()) {
            ui_voice_listen_done(NULL, 800);
            return;
        }
        st_set_state("transcribing", false);
        ui_voice_listen(true, "생각 중");
        ui_post_note("음성 변환 중");
        audio_play_think_cue(); /* v0.9.6: 생각 중 전환음 */
        if (!audio_stt_wav(s_rec_buf, wav_len, text, sizeof(text), err, sizeof(err), STT_PROMPT_KO)) {
            st_set_error(err[0] != '\0' ? err : "음성 변환 실패");
            ui_voice_listen_done("못 들었어요", 1600);
            return;
        }
        if (text[0] == '\0' || stt_is_hallucination(text) || stt_is_prompt_echo(text)) {
            ESP_LOGI(TAG, "후속 무음/환각 무시 → 대화 종료: \"%s\"", text);
            st_set_text("");
            ui_voice_listen_done(NULL, 800);
            return;
        }
        st_set_text(text);
        st_set_heard(text, false);

        /* v0.8.0: 미완성 문장(연결어·추임새로 끝남)이면 "계속 말씀하세요"로 최대 2번 이어 들어 붙인다 */
        bool relisten_cancelled = false;
        relisten_if_incomplete(text, sizeof(text), &relisten_cancelled);
        if (relisten_cancelled) {
            s_conv_cancel = false;
            ESP_LOGI(TAG, "후속 청취 이어 듣기 취소(PWR 등) → 대화 종료");
            return; /* 시계 복귀는 PWR 쪽이 이미 처리했다 */
        }

        if (is_end_intent(text)) {
            ESP_LOGI(TAG, "대화 종료 의사: \"%s\"", text);
            conv_history_reset();
            ui_voice_listen_done("네, 또 불러주세요", 1500);
            return;
        }
        if (is_briefing_request(text)) {
            /* 연속 대화 중 "브리핑 들려줘"도 같은 브리핑 재생으로 보낸다 */
            st_set_answer("브리핑 재생");
            ui_voice_listen(true, "브리핑 들려드릴게요");
            const bool ok = do_briefing();
            st_set_state("idle", false);
            ui_voice_listen_done(ok ? "브리핑 끝났어요" : "브리핑이 없어요", ok ? 2000 : 2500);
            return;
        }

        char answer[512] = ""; /* v0.7.0: 320→512 — 2~3문장 데이터 답변 잘림 방지 */
        char aerr[128] = "";
        st_set_answer("");
        st_set_state("transcribing", false);
        ui_voice_listen(true, "생각 중");
        ui_post_note("답변 생각 중");
        audio_play_think_cue(); /* v0.9.6: 생각 중 전환음 (답변 대기 직전) */
        if (!audio_chat_answer(text, answer, sizeof(answer), aerr, sizeof(aerr))) {
            st_set_error(aerr[0] != '\0' ? aerr : "답변 실패");
            ui_post_note("답변 실패");
            st_set_state("idle", false);
            ui_voice_listen_done("답변 실패", 2500);
            ESP_LOGW(TAG, "연속 답변 실패: %s", aerr[0] != '\0' ? aerr : "(사유 없음)");
            return;
        }
        if (audio_chat_is_alarm(answer)) {
            do_alarm_command(text, answer); /* v0.6.5: 보드 자체 알람·타이머 명령 */
            return;
        }
        if (audio_chat_is_pickle(answer)) {
            do_pickle_dispatch(text); /* 피클 명령이면 ntfy로 전달하고 대화를 마친다 */
            return;
        }
        s_conv_last_us = esp_timer_get_time();
        st_set_answer(answer);
        st_set_error("");
        st_set_state("playing", false);
        ui_voice_qa(text, answer, 120000);
        bool aborted = false;
        const bool spoke = speak_answer(answer, &aborted);
        st_set_state("idle", false);
        if (!spoke) {
            st_set_error(audio_last_error());
            ui_post_note("답변 소리 재생 실패");
            ui_voice_qa(text, answer, 4000);
            return;
        }
        if (aborted) {
            /* v0.8.0: 말하는 중 터치·PWR로 끊음 — 남은 문장을 버리고 바로 다음 질문을 듣는다 */
            ui_post_note("말하는 중 끊음");
            ESP_LOGI(TAG, "연속 답변 %d턴 바지-인 — 다음 질문 청취", turn);
            sd_log("CHAT", "후속%d Q \"%.50s\" → 말하는 중 끊음", turn, text);
            turn++;
            continue;
        }
        ui_post_note("답변 완료");
        ESP_LOGI(TAG, "연속 답변 %d턴: \"%.120s\"", turn, answer);
        sd_log("CHAT", "후속%d Q \"%.50s\" → A \"%.70s\"", turn, text, answer);
        archive_chat_append(text, answer); /* v0.9.3: 날짜별 블랙박스 아카이브 */
        turn++;
    }
    /* 안전 상한(CONV_MAX_TURNS)에 닿았다 */
    ui_voice_listen_done("네, 또 불러주세요", 1500);
}


/* ---------- v0.9.3: SD카드 음성 녹음 메모 ---------- */

/* "아리야" 뒤 말한 내용이 음성 메모 녹음 요청인지.
 *  짧은 명령만 본다(정규화 18바이트=한글 6자 이하 + "음성메모" 계열) — 긴 문장 속 "녹음"에 걸리지 않게.
 *  "녹음 재생/삭제/몇 개/어떻게"처럼 다른 작업이면 녹음을 시작하지 않는다. */
static bool is_voice_memo_request(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    char norm[96];
    norm_ko(text, norm, sizeof(norm));
    if (norm[0] == '\0') {
        return false;
    }
    static const char *const neg[] = {"재생", "들려", "틀어", "삭제", "지워", "몇개", "목록",
                                      "어떻게", "방법", "취소", "중지", "멈춰", "그만", "보내"};
    for (size_t i = 0; i < sizeof(neg) / sizeof(neg[0]); i++) {
        if (strstr(norm, neg[i]) != NULL) {
            return false;
        }
    }
    static const char *const full[] = {"음성메모", "음성 메모", "보이스메모", "목소리메모", "메모녹음",
                                       "녹음메모", "보이스레코드", "녹음시작", "녹음할게", "녹음할래",
                                       "녹음좀", "녹음해줘", "녹음해"};
    for (size_t i = 0; i < sizeof(full) / sizeof(full[0]); i++) {
        char fn[64];
        norm_ko(full[i], fn, sizeof(fn));
        if (fn[0] != '\0' && strstr(norm, fn) != NULL) {
            return true;
        }
    }
    return (strstr(norm, "녹음") != NULL && strlen(norm) <= 18);
}

/* 음성 메모 녹음: vm 태스크가 마이크를 잡고 SD에 흘려 쓴다. 이 함수는 끝날 때까지 결과만 기다린다.
 *  진행 중 PWR·BOOT/-·+/KEY 길게·화면 터치 = 저장하고 멈춤(웹 [취소]는 저장 없이 버림). */
static void do_voice_memo(bool from_wake)
{
    st_set_error("");
    if (!vm_init() || !vm_ready()) {
        st_set_state("idle", false);
        st_set_error("SD카드가 연결되어 있지 않아요");
        ui_post_note("SD카드가 없어 저장할 수 없어요");
        sd_log("MEMO", "음성 메모 거절 — SD카드 없음");
        audio_play_beep(660, 140);
        if (oai_key_is_set()) {
            audio_tts_speak("SD카드가 연결되어 있지 않아서 음성 메모를 저장할 수 없어요.");
        }
        if (from_wake) {
            ui_voice_listen_done("SD카드가 없어요", 2500);
        } else {
            ui_voice_listen(false, NULL);
        }
        return;
    }
    if (!vm_rec_start(VOICE_MEMO_MAX_SEC)) {
        st_set_state("idle", false);
        st_set_error(vm_last_error());
        ui_post_note("녹음을 시작하지 못했어요");
        if (from_wake) {
            ui_voice_listen_done("녹음 시작 실패", 2200);
        } else {
            ui_voice_listen(false, NULL);
        }
        return;
    }

    st_set_state("recording", true);
    st_set_record_sec(0);
    s_recording = true;
    ui_voice_listen(true, "음성 메모 녹음 중");
    ui_post_note("음성 메모 녹음 중 — 버튼·화면을 누르면 저장");
    audio_play_beep(880, 70);
    ESP_LOGI(TAG, "음성 메모 녹음 시작 (최대 %d초)", VOICE_MEMO_MAX_SEC);
    sd_log("MEMO", "음성 메모 녹음 시작 (최대 %d초)", VOICE_MEMO_MAX_SEC);

    vm_rec_result_t r;
    memset(&r, 0, sizeof(r));
    bool done = false;
    const int rounds = (VOICE_MEMO_MAX_SEC * 1000 + 20000) / 500;
    for (int i = 0; i < rounds; i++) {
        if (vm_rec_wait(&r, 500)) {
            done = true;
            break;
        }
        st_set_record_sec((int)(vm_rec_elapsed_ms() / 1000));
    }
    if (!done) {
        ESP_LOGW(TAG, "음성 메모 녹음이 제한 시간을 넘겨 강제 종료");
        vm_rec_cancel();
        done = vm_rec_wait(&r, 5000);
    }
    s_recording = false;
    st_set_record_sec(0);
    st_set_state("idle", false);

    char msg[96];
    const unsigned secs = (r.dur_ds + 5) / 10;
    if (done && r.status == VM_REC_SAVED) {
        snprintf(msg, sizeof(msg), "저장했어요, %u초", secs);
        st_set_error("");
        ui_post_note("음성 메모 저장 완료");
        audio_play_beep(1568, 90);
        ESP_LOGI(TAG, "음성 메모 저장: %s (%u.%u초, %uKB)", r.name, (unsigned)(r.dur_ds / 10),
                 (unsigned)(r.dur_ds % 10), (unsigned)(r.bytes / 1024));
    } else if (done && r.status == VM_REC_CANCELLED) {
        snprintf(msg, sizeof(msg), "녹음 취소했어요");
        st_set_error("");
        ui_post_note("음성 메모 취소");
        audio_play_beep(660, 120);
    } else if (done && r.status == VM_REC_TOO_SHORT) {
        snprintf(msg, sizeof(msg), "너무 짧아서 저장 안 했어요");
        st_set_error("");
        ui_post_note("너무 짧은 녹음");
        audio_play_beep(660, 120);
    } else {
        const char *why = (done && r.error[0] != '\0') ? r.error : "녹음 저장 실패";
        snprintf(msg, sizeof(msg), "녹음 저장 실패");
        st_set_error(why);
        ui_post_note("음성 메모 실패");
        sd_log("ERR", "음성 메모 실패: %.80s", why);
    }
    if (from_wake) {
        ui_voice_listen_done(msg, 2500);
        /* 짧게 확인 음성 — 새 보드/API 키 없음이면 화면 문구·비프만 */
        if (oai_key_is_set() && done && r.status == VM_REC_SAVED) {
            char speak[96];
            snprintf(speak, sizeof(speak), "저장했어요. %u초 음성 메모.", secs);
            audio_tts_speak(speak);
        }
    } else {
        ui_voice_listen(false, NULL);
    }
}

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

    /* v0.4.8: "아리야"로 깨어나면 (1) 바로 큰 눈 얼굴 모드로 전환하고 (2) 딩동 + "네, 주인님!"를
     * 재생한 다음 (3) 잠깐 기다려 마이크를 연다. 재생이 끝난 뒤 마이크를 열어야 자기 목소리를
     * 다시 녹음하지 않는다 (audio_play_wav_memory는 동기 블로킹 재생). */
    if (from_wake) {
        ui_voice_listen(true, WAKE_REPLY_TEXT);
        if (!snd_play(SND_SLOT_WAKE)) {
            /* v0.9.6: SD 커스텀 호출음이 없으면 부드러운 상승 2음 차임(D5→A5). 차임도 못 울리면 기존 딩동 */
            if (!audio_play_wake_chime()) {
                audio_play_dingdong();
            }
        }
        if (!wake_reply_play()) {
            ESP_LOGI(TAG, "호출 응답 캐시 없음 — 딩동만 재생");
        }
        vTaskDelay(pdMS_TO_TICKS(WAKE_ACK_GAP_MS));
    } else {
        ui_voice_listen(true, "녹음 중");
        audio_play_beep(880, 70);
    }

    bool cancelled = false;
    bool speech = false;
    int peak = 0;
    const int samples = capture_pcm(max_sec, from_wake, from_wake ? WAKE_CMD_WAIT_MS : 2000, &cancelled,
                                    &speech, &peak);
    s_recording = false;

    if (samples <= 0) {
        const char *done = NULL;
        if (cancelled) {
            st_set_error("녹음 취소됨");
            ui_post_note("녹음 취소됨");
            done = from_wake ? "못 들었어요" : NULL;
        } else {
            st_set_error("녹음이 너무 짧습니다");
            ui_post_note("녹음 너무 짧음");
            done = from_wake ? "못 들었어요" : NULL;
        }
        st_set_state("idle", false);
        st_set_record_sec(0);
        if (from_wake) {
            ui_voice_listen_done(done, 1600);
        } else {
            ui_voice_listen(false, NULL);
        }
        return;
    }

    wav_write_header(s_rec_buf, (uint32_t)samples * 2);
    const size_t wav_len = 44 + (size_t)samples * 2;

    /* v0.4.9: 아주 조용한 클립(피크 < 450)은 Whisper 호출도 저장도 건너뛴다 (API 절약·오탐 방지) */
    const bool too_quiet = (peak < VOICE_STT_MIN_PEAK);

    char text[MEMO_TEXT_MAX] = "";
    char err[128] = "";
    if (too_quiet) {
        ESP_LOGI(TAG, "너무 조용한 녹음(피크 %d) — 변환·저장 건너뜀", peak);
        st_set_error("너무 조용해서 무시함");
        ui_post_note("무음 — 무시함");
        st_set_state("idle", false);
        st_set_record_sec(0);
        if (from_wake) {
            ui_voice_listen_done("못 들었어요", 1600);
        } else {
            ui_voice_listen(false, NULL);
        }
        return;
    }

    if (ai_engine_stt_ready()) {
        st_set_state("transcribing", false);
        ui_voice_listen(true, "생각 중");
        ui_post_note("음성 변환 중");
        audio_play_think_cue(); /* v0.9.6: 생각 중 전환음 */
        /* v0.4.9: 본 명령은 매장 용어 힌트(STT_PROMPT_KO)를 넣어 인식률을 높인다 */
        if (!audio_stt_wav(s_rec_buf, wav_len, text, sizeof(text), err, sizeof(err), STT_PROMPT_KO)) {
            st_set_error(err[0] != '\0' ? err : "음성 변환 실패");
        }
    }

    if (text[0] != '\0' && (stt_is_hallucination(text) || stt_is_prompt_echo(text))) {
        ESP_LOGW(TAG, "무음 환각/프롬프트 메아리 무시: \"%s\"", text);
        text[0] = '\0';
        st_set_text("");
    } else if (text[0] != '\0') {
        st_set_text(text);
    }

    const int id = memo_store_save(s_rec_buf, wav_len, text);
    const char *done = NULL;
    if (id < 0) {
        char why[128];
        snprintf(why, sizeof(why), "%s", memo_store_last_error());
        st_set_error(why[0] != '\0' ? why : "메모 저장 실패");
        ui_post_note("메모 저장 실패");
        done = "저장 실패";
        sd_log("ERR", "메모 저장 실패: %.80s", why[0] != '\0' ? why : "사유 없음");
    } else {
        st_set_memo_id(id);
        ui_post_note((text[0] != '\0') ? "메모 저장됨" : "녹음 저장됨");
        done = (text[0] != '\0') ? "메모 저장했어요" : "녹음 저장했어요";
        sd_log("MEMO", "저장 id=%d %uKB, STT=\"%.60s\"", id, (unsigned)(wav_len / 1024), text);
    }

    st_set_record_sec(0);
    st_set_state("idle", false);

    /* v0.9.14: 명시적 알람·타이머 설정 명령은 호출어·버튼/[녹음] 녹음 모두에서 바로 처리한다.
     *  AI 두뇌 호출 없이 alarm_voice_parse_set()으로 보수적으로 판정 → "네, 알겠습니다." → 실제 저장 확인 → 완료/실패 문구.
     *  v0.9.13 호출어 감시용 STT 게이트는 이 본 명령 경로를 막지 않는다. */
    if (text[0] != '\0' && try_voice_alarm_set(text)) {
        return;
    }

    /* v0.9.3: "녹음해"·"음성 메모"처럼 말하면 긴 음성 메모 녹음으로 넘어간다 (gpt·피클로 보내지 않음) */
    if (from_wake && text[0] != '\0' && is_voice_memo_request(text)) {
        st_set_answer("음성 메모 녹음");
        do_voice_memo(true);
        return;
    }

    /* v0.8.0: 말끝이 추임새·연결어로 끝난 미완성 문장이면 "계속 말씀하세요"로 최대 2번 이어 들어
     * 앞 텍스트에 이어 붙인다. 이어 들은 결과는 한 문장처럼 두뇌로 보낸다. */
    bool relisten_cancelled = false;
    if (from_wake && text[0] != '\0' && ai_engine_stt_ready()) {
        relisten_if_incomplete(text, sizeof(text), &relisten_cancelled);
        if (relisten_cancelled) {
            ESP_LOGI(TAG, "이어 듣기 취소(PWR 등) → 대화 종료");
            return; /* 시계 복귀는 PWR 쪽이 이미 처리했다 */
        }
    }

    /* v0.6.4: "아리야" 뒤 "브리핑"을 말하면(설정·변경 같은 다른 작업이 아니면) 두뇌나
     * 피클로 보내지 않고 바로 보드 안의 오늘 브리핑(briefing_text / briefing_audio_url)을 재생한다.
     * BRIEF_AUTOPLAY는 0 그대로다 — 새 브리핑이 와도 혼자 낭독하지 않고 이 음성 명령·웹 버튼으로만 듣는다. */
    if (from_wake && text[0] != '\0' && is_briefing_request(text)) {
        st_set_answer("브리핑 재생");
        st_set_error("");
        ui_voice_listen(true, "브리핑 들려드릴게요");
        const bool ok = do_briefing();
        st_set_state("idle", false);
        ui_voice_listen_done(ok ? "브리핑 끝났어요" : "브리핑이 없어요", ok ? 2000 : 2500);
        ESP_LOGI(TAG, "음성 브리핑 명령: \"%.120s\" (%s)", text, ok ? "ok" : "실패");
        return;
    }

    /* v0.5.0: "아리야"로 깨어나 말한 질문은 즉석 음성 비서로 답한다.
     *  STT 글 → 두뇌(OpenAI gpt-5.4-mini 또는 Gemini, 정육 원가·마진 규칙) → 답을 화면에 띄우고 TTS로 스피커에 읽어 준다.
     *  (녹음은 지금처럼 메모로도 저장해 둔다)
     * v0.6.4: 최근 대화 맥락을 이어 답하고, 답변 뒤에는 후속 말을 자동으로 듣는 연속 대화 루프로 넘어간다. */
    if (from_wake && text[0] != '\0' && ai_engine_chat_ready()) {
        conv_history_prepare(); /* 3분 경과·명시적 종료면 히스토리 초기화 */
        char answer[512] = ""; /* v0.7.0: 320→512 — 2~3문장 데이터 답변 잘림 방지 */
        char aerr[128] = "";
        st_set_answer("");
        st_set_state("transcribing", false); /* 답을 기다리는 동안에도 KITT 스캐너 활발 모드 */
        ui_voice_listen(true, "생각 중");
        ui_post_note("답변 생각 중");
        audio_play_think_cue(); /* v0.9.6: 생각 중 전환음 (답변 대기 직전) */
        if (audio_chat_answer(text, answer, sizeof(answer), aerr, sizeof(aerr))) {
            /* v0.6.5: 보드 자체 알람·타이머 태그([ALARM_...])면 피클로 보내지 않고 여기서 처리한다 */
            if (audio_chat_is_alarm(answer)) {
                do_alarm_command(text, answer);
                return;
            }
            /* v0.6.0: 피클 실행이 필요한 명령이면 ntfy로 전달하고 "피클에 전달했어요!"로 답한다 */
            if (audio_chat_is_pickle(answer)) {
                do_pickle_dispatch(text);
                return;
            }
            s_conv_last_us = esp_timer_get_time();
            st_set_answer(answer);
            st_set_error("");
            st_set_state("playing", false);
            /* 답을 화면에 띄운 채 TTS로 읽어 준다. 말하는 동안 화면 유지를 위해 긴 hold.
             * v0.8.0: 첫 문장을 먼저 들려주고 남은 문장을 이어 재생. 재생 중 터치·PWR로 끊으면 바로 다음 질문 청취. */
            ui_voice_qa(text, answer, 120000);
            bool aborted = false;
            const bool spoke = speak_answer(answer, &aborted);
            st_set_state("idle", false);
            if (!spoke && !ai_engine_tts_ready()) {
                /* v0.9.4: 두뇌·듣기는 Gemini/Groq(무료)로 돌려도 말하기는 OpenAI TTS라 키가 필요하다.
                 *  말하기 키가 없으면 답을 화면에만 남기고 대화를 계속하지 않는다(조용히 사라지지 않게 6초 유지). */
                st_set_error("말하기(TTS) 키가 없어 답을 화면에만 보여 줬어요");
                ui_post_note("화면에만 표시 (OpenAI TTS 키 없음)");
                ui_voice_qa(text, answer, 6000);
                st_set_state("idle", false);
                archive_chat_append(text, answer);
                sd_log("AI", "답변 화면 표시(TTS 키 없음): \"%.70s\"", answer);
            } else if (!spoke) {
                st_set_error(audio_last_error());
                ui_post_note("답변 소리 재생 실패");
                ui_voice_qa(text, answer, 4000);
            } else {
                if (aborted) {
                    ui_post_note("말하는 중 끊음");
                    ESP_LOGI(TAG, "즉석 답변 바지-인: \"%.80s\" — 다음 질문 청취", text);
                    sd_log("CHAT", "Q \"%.50s\" → 말하는 중 끊음", text);
                } else {
                    ui_post_note("답변 완료");
                    ESP_LOGI(TAG, "즉석 답변: \"%.120s\" (TTS ok)", answer);
                    sd_log("CHAT", "Q \"%.50s\" → A \"%.70s\"", text, answer);
                    archive_chat_append(text, answer); /* v0.9.3: 날짜별 블랙박스 아카이브 */
                }
                /* v0.6.4: 바로 시계로 돌아가지 않고 후속 말을 짧게 기다리며 직접 들어 준다 */
                conversation_followup_loop(2);
            }
            return;
        }
        st_set_error(aerr[0] != '\0' ? aerr : "답변 실패");
        ui_post_note("답변 실패");
        st_set_state("idle", false);
        ui_voice_listen_done("답변 실패", 2500);
        ESP_LOGW(TAG, "즉석 답변 실패: %s", aerr[0] != '\0' ? aerr : "(사유 없음)");
        sd_log("ERR", "답변 실패: %.80s", aerr[0] != '\0' ? aerr : "사유 없음");
        return;
    }

    /* v0.4.8: 호출어로 깨어난 경우 결과를 잠깐 보여 주고 탁상시계로 자연스럽게 돌아간다 */
    if (from_wake) {
        ui_voice_listen_done(done, 2000);
    } else {
        ui_voice_listen(false, NULL);
    }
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

static bool do_briefing(void)
{
    /* v0.4.13: 스냅샷이 2KB를 넘으므로 voice 태스크 스택(10KB)을 아끼려고 static으로 둔다.
     *  do_briefing은 voice 태스크 한 곳에서만 호출된다. */
    static status_snapshot_t st;
    status_client_get(&st);
    st_set_error("");
    st_set_state("playing", false);
    bool ok = false;

    if (st.briefing_audio_url[0] != '\0') {
        ui_post_note("브리핑 재생 중");
        ok = audio_play_wav_url(st.briefing_audio_url, 20000);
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
            ok = audio_tts_speak(st.briefing_text);
            if (!ok) {
                st_set_error(audio_last_error());
            }
        }
    } else {
        st_set_error("브리핑이 없습니다");
    }
    st_set_state("idle", false);
    sd_log("BRIEF", "브리핑 재생 %s%s", ok ? "성공" : "실패: ", ok ? "" : audio_last_error());
    return ok;
}

/* ---------- "아리야/아리아" 호출어 (v0.4.16, 이전 v0.4.10~v0.4.15 "자비스") ---------- */

/* Whisper 결과에 호출어가 들어 있는지.
 *  v0.4.7: 오인식 보완 — 공백·문장부호를 모두 지우고 소문자로 맞춘 뒤 아래 조각 중 하나라도 있으면 호출어.
 *  v0.4.9: "고미"·"구니"는 일반 단어·이름에서도 자주 잡혀 뺐다(예: "구니없다").
 *  v0.4.10: 사용자가 호출어를 "고니야" → **"자비스"**로 바꿨다. "고니" 계열은 모두 뺐다.
 *  v0.4.11: 실물에서 사용자가 "자비스!"라고 불렀는데 Whisper가 **"차비스!"**로 적어 호출어 인정이 0회였다 → 초성 혼동 표기 추가.
 *  v0.4.16: 사용자가 호출어를 **"아리"("아리야" / "아리아")**로 골랐다. "자비스" 계열은 모두 뺐다.
 *    - 한국어: 아리야 / 아리아 / 알이야 / 알리아 / 알리야 / 하리야 / 하리아
 *      — 공백·문장부호를 지우므로 "아리야!"·"아리 야"·"아리야."도 잡힌다(부분 일치).
 *      받침 ㄹ 이동(알이야·알리아·알리야)·ㅇ→ㅎ 혼동(하리야·하리아)처럼 Whisper가 바꿔 적기 쉬운 표기를 받아 둔다.
 *    - 영어: ariya / aria / arya — 한국어 설정이어도 Whisper가 가끔 로마자로 적는다.
 *    - **두 음절("아리"·"리야")과 일상어 혼동은 넣지 않는다**: "아리 3천원", "아니야"(부정),
 *      "아이야"·"아기야"·"아가야"(아이 호칭)는 보통 말과 겹쳐 오탐이 잦다.
 *    - 세 음절 이상 조각만 두어 "마리아"·"서비스" 같은 일반 단어는 걸리지 않게 한다.
 *  v0.9.8: 실기 캡처 — 마이크 RMS 정상(최근 최대 5994)인데 Whisper가 " 아래야."로 적어 호출어 인정 0회.
 *    아래야·아래아·아레야·아레아·아려야·아리여·아라야·알레야·알래야·하래야·하레야·아디야·야리야·아리애·아리에·area 등
 *    한국어 STT가 자주 바꿔 적는 3음절 변형을 추가했다. 앞뒤 공백·마침표·쉼표 등은 지우고 비교하므로 " 아래야."도 잡힌다.
 *    두 음절("아리"·"리야")은 일상어와 겹쳐 여전히 넣지 않는다. */
static bool contains_wake_word(const char *text)
{
    if (text == NULL) {
        return false;
    }
    static const char *const pats[] = {"아리야", "아리아", "알이야", "알리아", "알리야",
                                       "하리야", "하리아",
                                       /* v0.9.8: 한국어 STT 오인식 변형 (아래/아레/아려/아라 + 야/아/여 끝) */
                                       "아래야", "아래아", "아래여", "아레야", "아레아", "아레여",
                                       "아려야", "아려아", "아리여", "아라야", "알레야", "알래야",
                                       "하래야", "하레야", "아디야", "야리야", "아리애", "아리에",
                                       "ariya", "aria", "arya", "area"};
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
    int noise_rms = VOICE_VAD_NOISE_INIT; /* v0.4.11: 300 → 100 (조용한 방에서 첫 수 초 안에 문턱이 200으로 내려오게) */
    int loud_frames = 0;
    int peak_rms = 0;      /* v0.4.7 진단: 최근 1초 최대 RMS */
    int threshold = VOICE_VAD_MIN_RMS;
    TickType_t cooldown_until = 0;
    int64_t paid_checked_us = 0; /* v0.9.13: 유료 직행 여부는 최대 1초에 한 번만 NVS에서 읽는다 */
    bool paid_now = false;

    if (!audio_mic_open()) {
        st_set_error(audio_last_error());
        vTaskDelay(pdMS_TO_TICKS(2000));
        return false;
    }
    st_set_state("hotword", false);

    while (s_hotword && ai_engine_stt_ready() && wifi_mgr_state() == WIFI_MGR_CONNECTED) {
        wake_cache_kick(); /* v0.4.8: "네, 말씀하세요" 응답 캐시가 없으면 준비해 둔다 */
        voice_msg_t m;
        if (xQueueReceive(s_q, &m, 0) == pdTRUE) {
            audio_mic_close();
            st_set_state("idle", false);
            *out_msg = m;
            return true;
        }
        /* v0.6.5: 도래한 자체 알람이 있으면 마이크를 닫고 돌아가 — 음성 태스크가 알람을 울린다 */
        if (timesync_valid() && alarm_has_due(timesync_epoch())) {
            audio_mic_close();
            st_set_state("idle", false);
            return false;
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
        mic_level_publish(rms); /* v0.6.7: 화면 게이지용 */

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

        /* v0.4.11: 집(조용함)·가게(시끄러움)에 함께 맞는 적응형 기준 — 바탕 소음 ×NOISE_MULT + NOISE_ADD, 최소 VOICE_VAD_MIN_RMS.
         *  v0.9.13: ×3+40 → ×4+60. 집 : 유휴 RMS 17 → 17×4+60 = 128 → 최소값 170 그대로(침대 2~3m 말소리도 넘는다).
         *  가게: 바탕 소음 102 → 468 (v0.9.12까지 346), 200 → 860 으로 자동 상승. 장소가 바뀌면 따라간다. */
        threshold = noise_rms * VOICE_VAD_NOISE_MULT + VOICE_VAD_NOISE_ADD;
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

        if (loud_frames < VOICE_WAKE_LOUD_FRAMES || xTaskGetTickCount() < cooldown_until) {
            continue;
        }
        /* v0.9.13: 호출어 확인 STT 게이트 — 1시간 창 상한(총 20·유료 4) · 최소 간격 · 연속 미인정 백오프.
         *  막혀 있으면 후보 캡처(STT)를 아예 하지 않고 다시 듣는다(프레임 읽기·마이크 게이지는 계속).
         *  Groq 쿨다운 등으로 OpenAI 유료 직행이면 간격을 더 길게(30초~180초) 잡아 과금을 최소화한다. */
        {
            const int64_t now_us = esp_timer_get_time();
            if (paid_checked_us == 0 || (now_us - paid_checked_us) >= 1000000) {
                paid_checked_us = now_us;
                paid_now = audio_stt_hotword_paid_now();
            }
            int64_t gate_wait_ms = 0;
            const int gate = hw_gate_check(&s_hw_gate, now_us, paid_now, &gate_wait_ms);
            if (gate == HW_GATE_LIMIT) {
                if (!s_hw_gate.limit_logged) {
                    s_hw_gate.limit_logged = true;
                    sd_log("WAKE", "호출어 확인 %ld초 휴식 — 최근 1시간 %d/%d회(유료 %d/%d) 상한",
                           (long)((gate_wait_ms + 999) / 1000), s_hw_gate.calls, HOTWORD_STT_MAX_PER_HOUR,
                           s_hw_gate.paid, HOTWORD_STT_PAID_MAX_PER_HOUR);
                }
                loud_frames = 0;
                continue;
            }
            if (gate == HW_GATE_WAIT) {
                loud_frames = 0;
                continue;
            }
        }
        st_bump_vad();

        /* 호출어 후보 발화 캡처: 직전 400ms(링 버퍼) + 다음 최대 900ms.
         * v0.4.7: 400ms는 무조건 채우고, 그 뒤로 450ms 연속 무음이면 기다리지 않고 바로 STT로 넘긴다
         *         (기존에는 무조건 1400ms를 다 기다려 "아리야" 뒤 반응이 느렸다). */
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
            /* v0.9.11: 호출어 후보를 담는 동안(최대 1.3초) 큐에 명령이 오면 STT까지 가지 않고 바로 그 명령을 처리하러 나간다.
             *  (전에는 후보 캡처 + 호출어 STT 가 끝나야만 큐를 봐서 [테스트 멘트 재생]이 몇 초 뒤에야 재생됐다) */
            voice_msg_t qm;
            if (xQueueReceive(s_q, &qm, 0) == pdTRUE) {
                audio_mic_close();
                st_set_state("idle", false);
                *out_msg = qm;
                return true;
            }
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
            mic_level_publish(frms); /* v0.6.7: 화면 게이지용 */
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

        /* v0.9.11: 호출어 STT로 넘어가기 직전 마지막 확인 — 방금 큐에 들어온 명령이 있으면 STT를 건너뛰고 처리 */
        {
            voice_msg_t qm;
            if (xQueueReceive(s_q, &qm, 0) == pdTRUE) {
                st_set_state("idle", false);
                *out_msg = qm;
                return true;
            }
        }

        /* v0.4.9: 클립 전체 피크가 VOICE_STT_MIN_PEAK보다 낮으면(부스럭거림) Whisper 호출을 건너뛰고 다시 듣는다
         * v0.4.11: 450 → 220 (조용한 방 2~3m 호출어 후보를 버리지 않게) */
        int clip_peak = 0;
        for (int i = 0; i + HOTWORD_FRAME_SAMPLES <= total; i += HOTWORD_FRAME_SAMPLES) {
            int64_t s3 = 0;
            for (int k = 0; k < HOTWORD_FRAME_SAMPLES; k++) {
                const int32_t v = wake_pcm[i + k];
                s3 += (int64_t)v * v;
            }
            const int r3 = (int)sqrtf((float)s3 / (float)HOTWORD_FRAME_SAMPLES);
            if (r3 > clip_peak) {
                clip_peak = r3;
            }
        }
        if (clip_peak < VOICE_STT_MIN_PEAK) {
            ESP_LOGI(TAG, "발화 후보가 너무 작음 (피크 %d < %d) — STT 건너뜀", clip_peak,
                     VOICE_STT_MIN_PEAK);
            goto reopen;
        }

        wav_write_header(s_wake_buf, (uint32_t)total * 2);
        char text[256] = "";
        char err[128] = "";
        st_set_state("transcribing", false);
        /* v0.9.13: 게이트에 이번 호출을 기록(유료 예상이면 유료 횟수 +1) — 결과에 따라 다음 허용 시각을 정한다 */
        const bool paid_pred = audio_stt_hotword_paid_now();
        hw_gate_note_call(&s_hw_gate, paid_pred);
        /* v0.4.9: 호출어 감시는 prompt 없이(NULL) 보낸다 — v0.4.8은 힌트 첫 단어가 호출어라
         * 소음에도 Whisper가 힌트를 메아리로 돌려주어 저절로 녹음되는 오탐이 있었다.
         * v0.4.16: 힌트(STT_PROMPT_KO)에는 "아리야"만 덧붙이고, 호출어 감시는 계속 NULL이다. */
        const bool ok = audio_stt_wav(s_wake_buf, 44 + (size_t)total * 2, text, sizeof(text), err,
                                      sizeof(err), NULL);
        const bool paid_actual = audio_stt_last_paid();
        if (!ok) {
            const char *why = err[0] != '\0' ? err : "호출어 확인 실패";
            st_set_error(why);
            int gap_ms = 0;
            /* v0.9.13: 실패(HTTP -1·write=-1 등) 뒤에는 15초(유료 45초) 이상 쉬고 다시 — 즉시 연타 금지 */
            hw_gate_note_result(&s_hw_gate, esp_timer_get_time(), false, false, paid_pred, paid_actual, &gap_ms);
            /* v0.9.8: "음성 전송 실패" 같은 호출어 확인 STT 실패 사유를 SD 로그에 남긴다 */
            sd_log("WAKE", "호출어 확인 STT 실패 (%.1fs): %.100s · 다음 확인 %d초 뒤", (double)total / AUDIO_REC_RATE, why,
                   gap_ms / 1000);
        } else if (contains_wake_word(text) && !stt_is_hallucination(text)) {
            ESP_LOGI(TAG, "호출어 감지: \"%s\" (%dms 녹음)", text, total * 1000 / AUDIO_REC_RATE);
            st_set_heard(text, true);
            st_set_error("");
            int gap_ms = 0;
            hw_gate_note_result(&s_hw_gate, esp_timer_get_time(), true, true, paid_pred, paid_actual, &gap_ms);
            sd_log("WAKE", "호출어 감지: \"%.80s\"", text);
            do_record_cmd(VOICE_WAKE_REC_SEC, true);
            return false; /* 다음 루프에서 마이크를 다시 연다 */
        } else {
            ESP_LOGI(TAG, "호출어 아님: \"%s\"", text);
            st_set_heard(text, false);
            int gap_ms = 0;
            /* v0.9.13: 연속 미인정이면 간격을 점진적으로 늘린다(8초→45초, 유료 직행이면 30초→180초) */
            hw_gate_note_result(&s_hw_gate, esp_timer_get_time(), true, false, paid_pred, paid_actual, &gap_ms);
            sd_log("WAKE", "호출어 아님 — 다음 확인 %d초 뒤 (연속 %d회 · %s · 1시간 %d/%d회, 유료 %d/%d)",
                   gap_ms / 1000, s_hw_gate.streak, (paid_pred || paid_actual) ? "유료" : "무료",
                   s_hw_gate.calls, HOTWORD_STT_MAX_PER_HOUR, s_hw_gate.paid, HOTWORD_STT_PAID_MAX_PER_HOUR);
        }

        /* 호출어가 아니면 다시 듣는다 (v0.4.7: 300ms + 0.8초) — 실제 STT 간격은 v0.9.13 게이트가 정한다 */
    reopen:
        /* v0.9.11: 다시 듣기 전 300ms 쉬기 전에 큐부터 본다 — 쌓인 명령이 있으면 바로 처리 */
        {
            voice_msg_t qm;
            if (xQueueReceive(s_q, &qm, 0) == pdTRUE) {
                audio_mic_close();
                st_set_state("idle", false);
                *out_msg = qm;
                return true;
            }
        }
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
    case CMD_VOICE_MEMO:
        do_voice_memo(false);
        break;
    case CMD_DINGDONG:
        st_set_state("playing", false);
        if (!snd_play(SND_SLOT_CHIME) && !audio_play_dingdong()) {
            st_set_error(audio_last_error());
        }
        st_set_state("idle", false);
        break;
    case CMD_BRIEFING:
        do_briefing();
        break;
    case CMD_ALARM_SOUND_TEST:
        st_set_state("playing", false);
        if (!alarm_sound_play()) {
            st_set_error(audio_last_error());
        }
        st_set_state("idle", false);
        break;
    case CMD_TTS_TEST: {
        /* v0.9.11: 테스트 멘트 재생 — 진입·결과를 SD 로그 [TTS]에 남기고, 이전 재생에서 남은 중단 플래그가
         *  새 재생을 막지 않도록 play_abort를 NULL로 되돌린 뒤 재생한다. */
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        const uint32_t req_ms = s_tts_test_req_ms;
        const uint32_t waited_ms = (req_ms != 0) ? (now_ms - req_ms) : 0;
        const int phrase = (m->arg == 1) ? 1 : 0;
        s_tts_abort = false;
        audio_play_abort_set(NULL);
        st_set_error("");
        st_set_state("playing", false);
        sd_log("TTS", "테스트 시작 phrase=%d 대기=%ums", phrase, (unsigned)waited_ms);
        const int64_t t0 = esp_timer_get_time();
        const bool ok = audio_tts_speak(phrase == 1 ? AUDIO_TEST_PHRASE_2 : AUDIO_TEST_PHRASE_1);
        const int ms = (int)((esp_timer_get_time() - t0) / 1000);
        s_tts_test_req_ms = 0;
        if (ok) {
            sd_log("TTS", "테스트 OK phrase=%d 재생=%dms 대기=%ums", phrase, ms, (unsigned)waited_ms);
        } else {
            st_set_error(audio_last_error());
            if (strstr(audio_last_error(), "재생 중단") != NULL) {
                sd_log("TTS", "테스트 ABORT phrase=%d %dms", phrase, ms);
            } else {
                sd_log("TTS", "테스트 FAIL phrase=%d %dms — %.80s", phrase, ms, audio_last_error());
            }
        }
        st_set_state("idle", false);
        break;
    }
    default:
        break; /* STOP/CANCEL은 녹음 루프가 직접 처리한다 */
    }
}

/* ---------- 태스크 ---------- */

/* v0.6.6: 부팅·재부팅 준비 직후 짧은 "삐빅" 비프음 1회.
 *  v0.6.7: 실제 출력은 audio_play_boot_beep() 한 곳에서 한다 — 스피커를 한 번만 열고 160ms 무음
 *  워밍업 뒤 1568Hz 160ms → 2093Hz 240ms(진폭 0.72). 볼륨 0%(음소거)면 그 함수가 스스로 건너뛴다. */
static void boot_beep_once(void)
{
    vTaskDelay(pdMS_TO_TICKS(150)); /* 코덱/태스크가 자리 잡을 짧은 여유 */
    const int vol = audio_volume_get();
    const bool ok = audio_play_boot_beep();
    sd_log("BOOT", "부팅 비프음 %s (볼륨 %d%%)",
           vol <= 0 ? "생략 — 음소거" : (ok ? "재생" : "실패"), vol);
}

static void voice_task(void *arg)
{
    (void)arg;
    boot_beep_once();
    while (true) {
        /* v0.6.5: 보드 자체 알람 확인 — 도래한 알람이 있으면 지금 울리게 한다.
         *  상시 호출어 감시 중에는 hotword_monitor_loop가 30ms마다 alarm_has_due()를 보고 빠져나오고,
         *  큐 대기(100ms) 중에는 이 자리에서 0.1초 안에 잡는다. */
        if (!alarm_ring_active() && timesync_valid()) {
            const int aslot = alarm_take_due(timesync_epoch());
            if (aslot >= 0) {
                do_alarm_ring(aslot);
                continue;
            }
        }
        if (s_hotword && ai_engine_stt_ready() && s_wake_buf != NULL && s_pre_ring != NULL &&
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

/* v0.6.2: 물리 버튼으로 볼륨을 ±10 바꾸고 화면에 소리 크기 바를 띄운다.
 *  audio_volume_set()이 재생 중이면 열린 코덱에도 즉시 반영하고 NVS "vol"에 저장한다.
 *  이 태스크는 NVS를 쓰므로 스택을 내부 RAM에 둬야 한다(플래시 쓰기 중에는 PSRAM 스택을 쓸 수 없음). */
static void button_volume_step(int delta)
{
    const int cur = audio_volume_get();
    int vol = cur + delta;
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    if (vol != cur) {
        audio_volume_set(vol);
    }
    ui_show_volume_osd(vol);
    ESP_LOGI(TAG, "물리 버튼 볼륨 %+d → %d%%", delta, vol);
}

/* v0.6.3: PWR 버튼 짧은 누름 → 시계가 아닌 화면(큰 눈·알림 상세·마감 체크)이면 탁상시계로 즉시 복귀.
 *  음성 녹음·변환·재생 중에는 방해하지 않는다(그대로 진행).
 * v0.6.4: 연속 대화의 후속 청취 중에는 취소로 동작한다 — s_conv_cancel을 세우고 시계로 돌아간다.
 *  후속 청취 중에는 녹음 캡처로 s_recording=true라 voice_is_active()가 참이므로 이 검사를 먼저 한다. */
static void pwr_back_to_clock(const char *source)
{
    /* v0.9.3: 음성 메모 녹음 중이면 PWR = 저장하고 멈춤 (시계 복귀 아님) */
    if (vm_rec_active()) {
        vm_rec_stop();
        ESP_LOGI(TAG, "PWR 짧게 누름(%s) → 음성 메모 저장", source);
        return;
    }
    /* v0.6.5: 알람이 울리는 중이면 PWR은 알람 끄기 — 소리·반복을 멈추고 알람 화면을 닫아 시계로 돌린다 */
    if (alarm_ring_active()) {
        alarm_ring_stop();
        ui_return_to_clock();
        ESP_LOGI(TAG, "PWR 짧게 누름(%s) → 알람 끄기", source);
        return;
    }
    /* v0.8.0: 답변을 말하는 중이면 PWR 짧은 누름은 즉시 끊기(바지-인) — 시계로 돌아가지 않고 다음 질문 청취 */
    if (voice_tts_abort()) {
        ESP_LOGI(TAG, "PWR 짧게 누름(%s) → 말하는 중 재생 중단", source);
        return;
    }
    if (s_conv_listening) {
        s_conv_cancel = true;
        if (ui_return_to_clock()) {
            ESP_LOGI(TAG, "PWR 짧게 누름(%s) → 후속 청취 취소, 탁상시계 복귀", source);
        }
        return;
    }
    if (voice_is_active()) {
        ESP_LOGI(TAG, "PWR 짧게 누름(%s) — 음성 처리 중이라 시계 복귀를 건너뜀", source);
        return;
    }
    if (ui_return_to_clock()) {
        ESP_LOGI(TAG, "PWR 짧게 누름(%s) → 탁상시계 모드로 복귀", source);
    }
}

typedef struct {
    gpio_num_t pin;
    const char *name;
    int pressed_level; /* 0 = active low (+/KEY·BOOT/-), 1 = active high (PWR/SYS_OUT) */
    bool is_pwr;
    int stable; /* 디바운스된 레벨 (pressed_level=눌림, 반대=뗌) */
    int last;
    TickType_t last_change;
    TickType_t pressed_at;
    bool long_fired;
} btn_t;

/* 물리 버튼 폴링 — +/KEY·BOOT/-: 짧게 볼륨 / "+/KEY" 길게 녹음 토글, PWR: 짧게 시계 복귀 */
static void key_task(void *arg)
{
    (void)arg;
    btn_t btns[3] = {
        {.pin = BTN_PLUS_GPIO, .name = "+/KEY(GPIO18)", .pressed_level = 0, .is_pwr = false, .long_fired = false},
        {.pin = BTN_MINUS_GPIO, .name = "BOOT/-(GPIO0)", .pressed_level = 0, .is_pwr = false, .long_fired = false},
        {.pin = PWR_BTN_PIN, .name = "PWR(GPIO16)", .pressed_level = 1, .is_pwr = true, .long_fired = false},
    };
    gpio_config_t io;
    memset(&io, 0, sizeof(io));
    io.pin_bit_mask = (1ULL << BTN_VOL_PLUS_GPIO) | (1ULL << BTN_VOL_MINUS_GPIO);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGW(TAG, "물리 버튼(GPIO%d·GPIO%d) 설정 실패", BTN_VOL_PLUS_GPIO, BTN_VOL_MINUS_GPIO);
        vTaskDelete(NULL);
        return;
    }
    /* v0.6.3: PWR(GPIO16/SYS_OUT) — 누르면 T1(BSS138)이 꺼져 R8 10K가 VCC3V3로 당기므로 active high.
     *  평소에는 T1이 켜져 LOW로 확실히 눌려 있으니 내부 풀업/풀다운 없이 입력으로만 읽는다. */
    gpio_config_t io_pwr;
    memset(&io_pwr, 0, sizeof(io_pwr));
    io_pwr.pin_bit_mask = (1ULL << BTN_PWR_GPIO);
    io_pwr.mode = GPIO_MODE_INPUT;
    io_pwr.pull_up_en = GPIO_PULLUP_DISABLE;
    io_pwr.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_pwr.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&io_pwr) != ESP_OK) {
        ESP_LOGW(TAG, "PWR 버튼(GPIO%d) 설정 실패 — PWR 시계 복귀는 AXP2101 비트로만 확인", BTN_PWR_GPIO);
        btns[2].pin = GPIO_NUM_NC;
    }
    ESP_LOGI(TAG, "물리 버튼 시작: +/KEY=GPIO%d(짧게 볼륨+%d · 길게 녹음), BOOT/-=GPIO%d(볼륨-%d), PWR=GPIO%d(짧게 시계 복귀)",
             BTN_VOL_PLUS_GPIO, BTN_VOL_STEP, BTN_VOL_MINUS_GPIO, BTN_VOL_STEP, BTN_PWR_GPIO);

    /* v0.6.3: 부팅 때 남아 있는 AXP2101 PKEY Short Press 플래그를 먼저 비운다 */
    power_pwr_short_press_clear();

    TickType_t now = xTaskGetTickCount();
    for (int i = 0; i < 3; i++) {
        if (btns[i].pin == GPIO_NUM_NC) {
            btns[i].stable = 0;
            btns[i].last = 0;
        } else {
            btns[i].last = gpio_get_level(btns[i].pin) ? 1 : 0;
            btns[i].stable = btns[i].last; /* 전원 켜느라 누르고 있던 상태를 '눌림'으로 오인하지 않게 */
        }
        btns[i].last_change = now;
        btns[i].pressed_at = now;
    }
    TickType_t pwr_last_action = 0;
    uint32_t pwr_poll_cnt = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(BTN_POLL_MS));
        now = xTaskGetTickCount();
        for (int i = 0; i < 3; i++) {
            btn_t *b = &btns[i];
            if (b->pin == GPIO_NUM_NC) {
                continue;
            }
            const int lvl = gpio_get_level(b->pin) ? 1 : 0;
            if (lvl != b->last) {
                b->last = lvl;
                b->last_change = now;
            } else if (lvl != b->stable && (now - b->last_change) >= pdMS_TO_TICKS(BTN_DEBOUNCE_MS)) {
                b->stable = lvl;
                if (b->stable == b->pressed_level) {
                    /* 눌림 확정 — 길게 누르기 판정은 아래에서 계속 본다 */
                    b->pressed_at = now;
                    b->long_fired = false;
                    ESP_LOGI(TAG, "%s 눌림 (level %d)", b->name, lvl);
                } else if (b->is_pwr) {
                    /* v0.6.3: PWR를 1.5초 안에 뗐으면 짧은 누름 → 시계 복귀 */
                    const TickType_t held = now - b->pressed_at;
                    if (!b->long_fired && held < pdMS_TO_TICKS(BTN_PWR_SHORT_MAX_MS)) {
                        if (pwr_last_action == 0 || (now - pwr_last_action) >= pdMS_TO_TICKS(PWR_DEDUPE_MS)) {
                            pwr_last_action = now;
                            pwr_back_to_clock("GPIO16");
                        }
                    } else {
                        ESP_LOGI(TAG, "%s 길게 누름(%ums) — 시계 복귀 안 함 (AXP2101 6초 전원 꺼짐은 그대로)",
                                 b->name, (unsigned)(held * 1000 / configTICK_RATE_HZ));
                    }
                } else if (!b->long_fired && (now - b->pressed_at) < pdMS_TO_TICKS(BTN_LONG_PRESS_MS)) {
                    /* 짧게 눌렀다 뗌 → 볼륨 ±10 + 소리 크기 바.
                     * v0.6.5: 알람이 울리는 중이면 볼륨 대신 알람 끄기 */
                    if (alarm_ring_active()) {
                        alarm_ring_stop();
                        ui_return_to_clock();
                        ESP_LOGI(TAG, "%s 짧게 누름 → 알람 끄기", b->name);
                    } else if (vm_rec_active()) {
                        /* v0.9.3: 음성 메모 녹음 중이면 버튼 = 저장하고 멈춤 (볼륨 아님) */
                        vm_rec_stop();
                        ESP_LOGI(TAG, "%s 짧게 누름 → 음성 메모 저장", b->name);
                    } else {
                        button_volume_step((i == 0) ? BTN_VOL_STEP : -BTN_VOL_STEP);
                    }
                }
            }
            /* "+/KEY"를 1초 이상 누르고 있으면 녹음 시작/중지 (기존 KEY3 기능)
             * v0.6.5: 알람 울림 중이면 녹음 대신 알람 끄기 */
            if (i == 0 && b->stable == b->pressed_level && !b->long_fired &&
                (now - b->pressed_at) >= pdMS_TO_TICKS(BTN_LONG_PRESS_MS)) {
                b->long_fired = true;
                if (alarm_ring_active()) {
                    alarm_ring_stop();
                    ui_return_to_clock();
                    ESP_LOGI(TAG, "%s 길게 누름 → 알람 끄기", b->name);
                } else if (vm_rec_active()) {
                    /* v0.9.3: 음성 메모 녹음 중이면 +/KEY 길게 = 저장하고 멈춤 */
                    vm_rec_stop();
                    ESP_LOGI(TAG, "%s 길게 누름 → 음성 메모 저장", b->name);
                } else if (voice_tts_abort()) {
                    /* v0.8.0: 답변을 말하는 중이면 녹음 버튼(+/KEY 길게)은 즉시 끊기(바지-인) */
                    ESP_LOGI(TAG, "%s 길게 누름 → 말하는 중 재생 중단", b->name);
                } else {
                    ESP_LOGI(TAG, "%s 길게 누름 → 녹음 시작/중지", b->name);
                    send_cmd(CMD_KEY_PRESS, 0);
                }
            }
        }
        /* v0.6.3: AXP2101 INTSTS2(0x49) bit3 PKEY Short Press IRQ도 약 150ms마다 확인한다.
         *  GPIO16 모스펫 경로와 같은 누름을 두 번 알릴 수 있어 PWR_DEDUPE_MS 안에는 한 번만 처리. */
        if (++pwr_poll_cnt >= PWR_AXP_POLL_TICKS) {
            pwr_poll_cnt = 0;
            if (power_pwr_short_press_take()) {
                if (pwr_last_action == 0 || (now - pwr_last_action) >= pdMS_TO_TICKS(PWR_DEDUPE_MS)) {
                    pwr_last_action = now;
                    pwr_back_to_clock("AXP2101 PKEY short");
                }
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
        s_q = xQueueCreate(VOICE_CMD_QUEUE_LEN, sizeof(voice_msg_t));
    }
    memset(&s_status, 0, sizeof(s_status));
    snprintf(s_status.state, sizeof(s_status.state), "idle");

    /* 버퍼: /storage 메모 + 녹음/호출어 PSRAM */
    memo_store_init();
    /* v0.9.6: SD카드가 있으면 /sdcard/sounds 에 기본 전환 차임(wake·think·reply.wav)이 없을 때 1회 생성 */
    snd_seed_defaults();
    if (memo_store_on_sd()) {
        sd_log("BOOT", "v%s 부팅 — SD카드 마운트됨 (%lluMB 중 %lluMB 남음), 메모 %d건", FW_VERSION,
               (unsigned long long)(memo_store_total_bytes() / (1024ULL * 1024ULL)),
               (unsigned long long)(memo_store_free_bytes() / (1024ULL * 1024ULL)), memo_store_count());
    }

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

    /* 상시 호출어 설정 복원 — 듣기 키(OpenAI 또는 Groq)가 없으면 꺼 둔다 */
    uint8_t hw = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_HOTWORD, &hw) != ESP_OK) {
            hw = 0;
        }
        nvs_close(h);
    }
    s_hotword = (hw != 0) && ai_engine_stt_ready();

    /* v0.6.2: 물리 버튼 태스크 — 볼륨 변경 때 NVS "vol"을 쓰므로 스택을 내부 RAM에 둔다 (4KB). */
    if (xTaskCreate(key_task, "btn", 4096, NULL, 4, &s_key_task) != pdPASS) {
        ESP_LOGW(TAG, "물리 버튼 태스크 생성 실패");
        s_key_task = NULL;
    }
    /* v0.9.13: 10240 → 12288 — voice 태스크는 호출어 확인·본 명령 STT, TTS, 채팅 모두 HTTPS(TLS) 핸드셰이크를 이 스택에서 한다.
     *  PANIC(4) 두 건이 모두 호출어 STT 직후·직전에 났고(실측 백트레이스 없음), status 태스크(12288)처럼 2KB 여유를 더 준다. */
    if (xTaskCreate(voice_task, "voice", 12288, NULL, 4, &s_voice_task) != pdPASS) {
        ESP_LOGE(TAG, "음성 태스크 생성 실패");
        s_voice_task = NULL;
        return;
    }
    ESP_LOGI(TAG, "음성 기능 시작 (볼륨 %d%%, 두뇌 %s 키 %s, 듣기 키 %s, 상시 호출어 %s, 저장소 %s, 메모 %d개, 남은 공간 %lluKB)",
             audio_volume_get(), ai_prov_name(ai_engine_chat_provider()),
             ai_engine_chat_ready() ? "있음" : "없음", ai_engine_stt_ready() ? "있음" : "없음",
             s_hotword ? "ON" : "OFF",
             memo_store_on_sd() ? "SD카드" : "SPIFFS", memo_store_count(),
             (unsigned long long)memo_kb_of(memo_store_free_bytes()));
    /* v0.4.8: "네, 말씀하세요!" 응답 캐시를 미리 준비해 둔다 (키·Wi-Fi가 준비된 뒤 동작) */
    wake_cache_kick();
}
