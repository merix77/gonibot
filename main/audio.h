#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 고니봇 오디오 (v0.4.0) — ES8311 스피커(GPIO46 PA) + ES7210 듀얼 마이크
 *
 * - 모든 재생/녹음 함수는 한 태스크(voice 태스크)에서 순서대로 호출한다.
 *   (스피커와 마이크가 같은 I2S 채널을 반이중으로 함께 쓰므로 동시에 열지 않는다)
 * - 초기화는 BSP의 bsp_audio_codec_speaker_init()/bsp_audio_codec_microphone_init()을
 *   처음 필요할 때 한 번 호출한다. (공유 I2C 핸들은 BSP가 관리)
 * - OpenAI 키는 NVS("oai_key")에서 읽는다. 코드·저장소에 하드코딩하지 않는다.
 */

/* 스피커 볼륨 0~100 (NVS "vol", 기본 70)
 * v0.6.2: 재생 중(코덱 열림)이면 esp_codec_dev_set_out_vol()로 즉시 반영하고, 소프트 게인도 다음 조각부터 바뀐다. */
int audio_volume_get(void);
bool audio_volume_set(int vol);
/* v0.6.5: 알람이 울리는 동안만 쓰는 임시 볼륨(0~100, -1이면 해제). NVS "vol"과 화면 표시 값은 그대로 둔다. */
void audio_volume_temp_set(int vol);

/* v0.9.8: 스피커 저음 컷 EQ (NVS "spk_eq", 기본 ON)
 *  ON이면 WAV 음성 재생 경로에서 250Hz 2차 버터워스 하이패스 + 3kHz +2dB 프레즌스 + 소프트 리미터를 적용한다.
 *  짧은 차임·알람·부팅 비프(play_tone)는 그대로다. */
bool audio_spk_eq_get(void);
bool audio_spk_eq_set(bool on);

/* v0.9.8: TTS 모델·성우 설정 (NVS "tts_model" · "tts_voice")
 *  모델: "tts-1"(기본) | "tts-1-hd" · 성우: alloy(기본) ash coral echo fable onyx nova sage shimmer (공식 9종)
 *  바꾸면 TTS SD 캐시 키에 모델·성우가 들어가 예전 성우 캐시가 나오지 않는다. */
const char *audio_tts_model_get(void);
const char *audio_tts_voice_get(void);
bool audio_tts_model_set(const char *model);
bool audio_tts_voice_set(const char *voice);

/* v0.6.5: 재생 도중 즉시 멈춰야 할 때 쓰는 중단 플래그(기본 NULL = 기존 그대로).
 *  play_tone()·wav_stream_play()가 조각(64~128ms)마다 확인한다. 알람 울림(voice.c)만 켜고 끈다. */
void audio_play_abort_set(volatile bool *flag);

/* 효과음 — 16kHz 16bit mono PCM을 직접 만들어 ES8311로 재생 */
bool audio_play_dingdong(void); /* 딩(1318Hz) → 동(1046Hz) */
/* v0.9.6: 효과음 3종 세트 — ① 호출어 확인음(상승 2음 D5→A5, SD 커스텀 호출음이 없을 때 voice.c가 부른다)
 *  ② 생각 중 전환음(A4→G4, 118ms, 낮게) ③ 답변 시작 직전 준비 차임(E5, 100ms + 50ms 무음).
 *  모두 기존 s_tone_buf 조각 합성만 쓴다(새 버퍼·스택 없음, 음소거 0%면 울리지 않는다). */
bool audio_play_wake_chime(void);
bool audio_play_think_cue(void);
bool audio_play_answer_cue(void);
/* v0.9.6: 내장 전환 차임을 PCM WAV(16kHz 16bit mono)로 파일에 쓴다 — 부팅 때 SD /sdcard/sounds에
 *  wake.wav·think.wav·reply.wav 가 없으면 sound_pack이 한 번 만들어 둔다(나중에 PC·웹에서 교체 가능).
 *  kind: 0=wake, 1=think, 2=reply. */
bool audio_write_cue_wav(int kind, const char *path);
bool audio_play_beep(int freq_hz, int ms);
/* v0.9.1: 알람 전용 딩-동 2연속 — 스피커를 한 번만 열고 160ms 무음 워밍업 뒤
 *  딩(1318Hz 160ms) → 50ms 무음 → 동(1046Hz 220ms) → 180ms 무음 → 딩 → 동 → 60ms 무음
 *  (진폭 0.60, 8ms 페이드). 조각마다 중단 플래그(audio_play_abort_set)를 확인한다. */
bool audio_play_alarm_chime(void);
/* v0.6.7: 부팅 비프음("삐빅") 전용 — 스피커를 한 번만 열고 160ms 무음 워밍업 뒤
 *  1568Hz 160ms → 70ms 무음 → 2093Hz 240ms → 60ms 무음(진폭 0.72, 8ms 페이드).
 *  볼륨 0%(음소거)면 즉시 false(무음 유지). 볼륨 1~74%는 이 비프 동안만 75%로 임시 상향하고
 *  끝나면 원복한다(NVS "vol"·audio_volume_get() 불변). 기존 audio_play_beep()은 그대로다. */
bool audio_play_boot_beep(void);

/* WAV(PCM 16bit/8bit, mono/stereo → mono 다운믹스) 재생.
 * 지원 샘플레이트 8~48kHz.
 * v0.4.13: 출력 PCM에는 볼륨 비례 소프트 게인(100%에서 ×2.4 → v0.6.2 ×3.5, 소프트 니+클램프)이 들어간다.
 *  - memory: 메모리에서 바로 재생 (TTS·브리핑·응답 캐시)
 *  - url: WAV 전체를 PSRAM(최대 AUDIO_WAV_BUF_MAX)에 받은 뒤 메모리에서 재생 (끊김 방지) */
bool audio_play_wav_memory(const uint8_t *wav, size_t len);
bool audio_play_wav_file(const char *path);
bool audio_play_wav_url(const char *url, int timeout_ms);

/* OpenAI TTS(/v1/audio/speech, response_format=wav)로 글을 읽어 준다. 키 없으면 false.
 * v0.4.13: WAV 전체를 PSRAM에 받은 뒤 audio_play_wav_memory()로 재생 (스트리밍 끊김 제거). */
bool audio_tts_speak(const char *text);
/* v0.9.6: 답변 시작 직전 준비 차임(audio_play_answer_cue) 뒤 재생하는 답변용 TTS — 내용은 audio_tts_speak와 같다 */
bool audio_tts_speak_answer(const char *text);

/* v0.9.5 진단: 마지막 TTS 준비(캐시 읽기 또는 OpenAI 받기, 재생 시간 제외) 소요 ms와 SD 캐시 히트 여부 */
void audio_tts_last_info(uint32_t *ms, bool *cache_hit);

/* v0.9.4: TTS WAV를 재생하지 않고 메모리로 받는다 ("네, 주인님!" 캐시용).
 * dst는 RIFF WAV로 채워지고, 성공하면 true + *out_len(바이트). */
bool audio_tts_wav_buffer(const char *text, uint8_t *dst, size_t cap, size_t *out_len);

/* v0.9.6: 문장 사이 텀 최소화 — 첫 문장을 재생하는 동안 두 번째 문장 TTS를 PSRAM에 미리 받아
 *  이어서 재생한다. 실패·메모리 부족 시에는 audio_tts_speak(first) → audio_tts_speak(second)로 폴백.
 *  중단 플래그(audio_play_abort_set)가 켜지면 바로 멈춘다. */
bool audio_tts_speak_pair(const char *first, const char *second);

/* v0.5.0: 보드 내 즉석 음성 비서 — STT로 받은 질문을 OpenAI Chat(gpt-5.4-mini) 또는 Gemini로 보내
 *  1~2문장 한국어 답을 받는다. 정육 원가·마진 계산 규칙(1근=600g, 판매가 기준 마진율 포함)은
 *  시스템 프롬프트에 들어 있다. 성공하면 true + answer_out(UTF-8, 줄바꿈 정리), 실패 시 err_out에 사유.
 *  v0.6.5: 시스템 프롬프트에 현재 한국 시각과 알람·타이머 태그 규칙([ALARM_SET] 등)을 넣어
 *  알람 명령은 피클이 아니라 보드가 직접 처리하게 한다. 받은 답은 호출한 쪽에서 audio_tts_speak(answer)로 스피커에 들려준다. */
bool audio_chat_answer(const char *question, char *answer_out, size_t answer_len, char *err_out,
                       size_t err_len);

/* v0.6.4: 연속 대화 맥락(최근 user/assistant 메시지 최대 6개)을 비운다.
 *  audio_chat_answer()가 성공한 일반 답변을 맥락에 쌓고, 다음 질문의 messages에 이어 넣는다.
 *  새 "아리야" 대화가 3분 이상 지났거나 이전 대화가 명시적으로 끝났을 때 voice.c가 부른다. */
void audio_chat_history_clear(void);

/* v0.6.0: Chat 답이 피클 실행 명령 표시([PICKLE])로 시작하는지 */
bool audio_chat_is_pickle(const char *answer);
/* v0.6.5: Chat 답이 보드 자체 알람·타이머 태그([ALARM_SET] [ALARM_TIMER] [ALARM_LIST] [ALARM_CANCEL])인지 */
bool audio_chat_is_alarm(const char *answer);

/* v0.6.0: 피클 실행 명령을 ntfy.sh/<topic>으로 HTTPS POST한다.
 *  본문: {"source":"gonibot","text":"<원문>","ts":<epoch>} (text/plain으로 보내 JSON 문자열이 그대로 ntfy 메시지가 된다)
 *  성공(HTTP 200)하면 true, 실패 시 err_out에 사유. */
bool audio_ntfy_send(const char *topic, const char *text, char *err_out, size_t err_len);

/* OpenAI Whisper STT(/v1/audio/transcriptions) — WAV 바이트를 보내 텍스트를 받는다.
 * 성공 시 true (text_out은 빈 문자열일 수 있음). 실패 시 err_out에 사유.
 *
 * v0.4.9: prompt 는 Whisper에 함께 보내는 한국어 힌트(고유명사·매장 용어)다.
 *   - NULL 또는 빈 문자열이면 prompt 필드 자체를 넣지 않는다 → 호출어 감시(hotword)용.
 *     힌트에 호출어가 들어 있으면 가게 소음·작은 잡음에도 Whisper가 힌트 첫 단어를
 *     메아리처럼 뱉어 저절로 녹음이 시작되는 오탐이 생기므로, 감시 단계는 힌트 없이 보낸다.
 *   - 본 명령 녹음에는 STT_PROMPT_KO 를 넘겨 인식률만 높인다. (v0.4.16 호출어: "아리야"/"아리아") */
bool audio_stt_wav(const uint8_t *wav, size_t len, char *text_out, size_t text_len, char *err_out,
                   size_t err_len, const char *prompt);

/* v0.9.13: 호출어 확인 STT 과금 안전장치용 —
 *  audio_stt_hotword_paid_now(): 지금 호출어 STT를 보내면 OpenAI 유료로 갈 상황인지(OpenAI 키만 있음·Groq 쿨다운 중),
 *  audio_stt_last_paid(): 직전 audio_stt_wav()가 실제로 OpenAI에 요청을 보냈는지(Groq 실패 폴백 포함). */
bool audio_stt_hotword_paid_now(void);
bool audio_stt_last_paid(void);

/* 마이크 녹음 — 16kHz 16bit mono */
bool audio_mic_open(void);
void audio_mic_close(void);
/* samples(샘플 수)만큼 채워 읽는다. 읽은 샘플 수(0..samples), 실패 시 <0 */
int audio_mic_read(int16_t *buf, int samples);

bool audio_spk_ready(void);
const char *audio_last_error(void);
