#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_config.h"

/*
 * 고니봇 음성 기능 (v0.4.0)
 *  - KEY3(GPIO18) 버튼 · 화면 [녹음] 버튼 · 웹 [음성 녹음]: 16kHz 16bit mono WAV 녹음
 *    → SPIFFS /storage/memos 저장 → OpenAI 키가 있으면 Whisper로 텍스트 변환
 *  - 웹 [녹음 중지/취소] · 재생 · 다운로드
 *  - 아침 브리핑(gonibot-status.json의 briefing_audio_url 또는 briefing_text) 낭독
 *  - 상시 호출어 "고니야": VAD로 발화를 잡아 Whisper로 호출어 판별 → 딩동 + 큰 눈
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
    char last_error[128];
} voice_status_t;

void voice_init(void);
void voice_get_status(voice_status_t *out);

bool voice_record_start(int max_sec); /* 0이면 최대 10초 */
bool voice_record_stop(void);
bool voice_record_toggle(void);
bool voice_record_cancel(void);

bool voice_play_memo_index(int index); /* 0 = 가장 최근 메모 */
bool voice_play_dingdong(void);
bool voice_play_briefing(void);

bool voice_hotword_set(bool on); /* OpenAI 키 없으면 켤 수 없음(false) */
bool voice_hotword_get(void);
