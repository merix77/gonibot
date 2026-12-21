#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

/*
 * 고니봇 음성 기능 (v0.4.0)
 *  - KEY3(GPIO18, "+/KEY") 버튼 · 화면 [녹음] 버튼 · 웹 [음성 녹음]: 16kHz 16bit mono WAV 녹음
 *    (v0.6.2: "+/KEY"는 짧게 누르면 볼륨 +10, 1초 이상 길게 누르면 녹음 시작/중지 — "BOOT/-"(GPIO0)는 볼륨 -10)
 *    → SPIFFS /storage/memo_NNNN.wav 저장 → OpenAI 키가 있으면 Whisper로 텍스트 변환
 *  - 웹 [녹음 중지/취소] · 재생 · 다운로드
 *  - 아침 브리핑(gonibot-status.json의 briefing_audio_url 또는 briefing_text) 낭독
 *  - 상시 호출어 "아리야/아리아" (v0.4.16, 이전 "고니야"·"자비스"): VAD로 발화를 잡아 Whisper로 호출어 판별 → 딩동 + 큰 눈
 *    ("듣고 있어요") + 8초 명령 녹음 → 메모 저장 (OpenAI 키가 있을 때만)
 *
 * 모든 명령은 큐로 voice 태스크에 넘긴다 (어느 태스크에서 호출해도 안전).
 */

typedef struct {
    char state[16];                 /* "idle" | "recording" | "transcribing" | "playing" | "hotword" */
    bool recording;
    int record_sec;                 /* 녹음 중 경과 초 */
    bool hotword;
    bool oai_key_set;
    int last_memo_id;
    char last_text[MEMO_TEXT_MAX];  /* 마지막 STT 결과 */
    char last_answer[512];          /* v0.5.0: 즉석 음성 비서(gpt-5.4-mini/Gemini) 마지막 답변 (v0.7.0: 320→512 — 2~3문장 답변 잘림 방지) */
    char last_error[128];
    /* v0.4.7 진단 — 마이크가 소리를 실제로 얼마 크기로 듣는지 (/api/info, /api/voice/status) */
    int mic_rms;                    /* 최근 30ms 프레임 RMS */
    int mic_rms_peak;               /* 최근 약 1초 최대 RMS */
    int noise_rms;                  /* 추정 바탕 소음 */
    int vad_thresh;                 /* 지금 발화로 보는 기준 */
    int mic_gain_db;                /* 마이크 입력 게인(dB) */
    unsigned vad_hits;              /* 발화로 잡힌 횟수 */
    unsigned wake_hits;             /* 호출어로 인정된 횟수 */
    char last_heard[128];           /* 호출어 판별용으로 변환된 글 (Whisper가 뭐라고 들었는지) */
    /* v0.4.8 진단 — 메모 저장소 */
    int memo_count;                 /* 저장된 메모 개수 */
    uint32_t memo_free_kb;          /* v0.9.6: 저장소 남은 공간(KB, uint32 — 128GB SD도 정확히) */
    uint32_t memo_total_kb;         /* v0.9.6: 저장소 전체 크기(KB, uint32) */
    bool memo_on_sd;                /* v0.5.0: SD카드(/sdcard)에 저장 중이면 true, 아니면 SPIFFS(/storage) */
    bool wake_reply_cached;         /* "네, 주인님!" 응답 WAV 캐시 준비됨 (v0.6.0) */
    char memo_error[96];            /* 마지막 메모 저장 실패 사유 */
    int stack_free;                 /* v0.9.5 진단: voice 태스크 남은 스택(바이트, 하이워터마크) */
    /* v0.9.13: 호출어 확인 STT 과금 안전장치(hw_gate_*) 상태 — 웹 「호출어」 카드 한 줄 표시용 */
    unsigned wake_stt_total;        /* 부팅 후 호출어 확인 STT 횟수 */
    unsigned wake_stt_hour;         /* 현재 1시간 창 호출어 확인 STT 횟수 */
    unsigned wake_stt_hour_paid;    /* 그중 OpenAI 유료(예상·폴백 포함) 횟수 */
    unsigned wake_stt_max_hour;     /* 시간당 총 상한 (HOTWORD_STT_MAX_PER_HOUR) */
    unsigned wake_stt_paid_max_hour; /* 시간당 유료 상한 (HOTWORD_STT_PAID_MAX_PER_HOUR) */
    int wake_stt_wait_sec;          /* 다음 호출어 확인까지 남은 초 (0=지금 가능) */
    int wake_stt_rest_sec;          /* 1시간 상한으로 휴식 중 남은 초 (0=휴식 아님) */
    bool wake_stt_paid_now;         /* 지금 호출어 STT가 OpenAI 유료로 갈 상황인지 */
} voice_status_t;

void voice_init(void);
void voice_get_status(voice_status_t *out);
/* v0.4.14: 녹음·변환·재생(브리핑 포함) 중인지 가벼운 상태 읽기 — KITT 스캐너 활성 판정용 */
bool voice_is_active(void);
/* v0.8.0: 답변을 말하는 중 즉시 끊기(바지-인) — 큰 눈 화면 터치(ui.c)·PWR·녹음 버튼이 부른다.
 *  재생 중이면 중단 플래그를 세우고 true, 재생 중이 아니면 false. */
bool voice_tts_abort(void);
/* v0.6.7: 실시간 마이크 레벨 0~100 (호출어 감시·녹음 루프가 이미 읽은 PCM의 RMS를 어택/릴리즈 스무딩해
 *  atomic으로 노출). 새 마이크 스트림을 열지 않는다. 400ms 넘게 갱신이 없으면(마이크 닫힘·재생 중) 0. */
int voice_get_mic_level(void);
/* v0.9.3: 녹음 중인 다른 태스크(음성 메모)가 같은 게이지 값을 올리게 한다 */
void voice_mic_level_publish(int rms);

bool voice_record_start(int max_sec); /* 0이면 최대 10초 */
bool voice_record_stop(void);
bool voice_record_toggle(void);
bool voice_record_cancel(void);

bool voice_play_memo_index(int index); /* 0 = 가장 최근 메모 */
bool voice_play_dingdong(void);
bool voice_play_briefing(void);
/* v0.6.6: 커스텀 알람음(/sdcard/sounds/alarm.wav) 테스트 재생 — 없으면 기본 딩동 */
bool voice_play_alarm_sound_test(void);
/* v0.9.8: 웹 [테스트 멘트 재생] — 스피커 EQ·TTS 모델·성우 비교 청취용(phrase 0/1) */
bool voice_play_tts_test(int phrase);

/* v0.9.3: SD 음성 녹음 메모 — 웹 [녹음] 버튼에서 시작/저장/취소 (음성 태스크 큐로 넘긴다) */
bool voice_voice_memo_start(void);
bool voice_voice_memo_stop(void);
bool voice_voice_memo_cancel(void);

bool voice_hotword_set(bool on); /* OpenAI 키 없으면 켤 수 없음(false) */
bool voice_hotword_get(void);
