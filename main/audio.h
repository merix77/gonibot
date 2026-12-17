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

/* 스피커 볼륨 0~100 (NVS "vol", 기본 70) */
int audio_volume_get(void);
bool audio_volume_set(int vol);

/* 효과음 — 16kHz 16bit mono PCM을 직접 만들어 ES8311로 재생 */
bool audio_play_dingdong(void); /* 딩(1318Hz) → 동(1046Hz) */
bool audio_play_beep(int freq_hz, int ms);

/* WAV(PCM 16bit/8bit, mono/stereo → mono 다운믹스) 재생.
 * 지원 샘플레이트 8~48kHz. 스트리밍이라 메모리에 전부 올리지 않는다. */
bool audio_play_wav_memory(const uint8_t *wav, size_t len);
bool audio_play_wav_file(const char *path);
bool audio_play_wav_url(const char *url, int timeout_ms);

/* OpenAI TTS(/v1/audio/speech, response_format=wav)로 글을 읽어 준다. 키 없으면 false */
bool audio_tts_speak(const char *text);

/* v0.4.8: TTS WAV를 재생하지 않고 메모리로 받는다 ("네, 말씀하세요" 캐시용).
 * dst는 RIFF WAV로 채워지고, 성공하면 true + *out_len(바이트). */
bool audio_tts_wav_buffer(const char *text, uint8_t *dst, size_t cap, size_t *out_len);

/* OpenAI Whisper STT(/v1/audio/transcriptions) — WAV 바이트를 보내 텍스트를 받는다.
 * 성공 시 true (text_out은 빈 문자열일 수 있음). 실패 시 err_out에 사유. */
bool audio_stt_wav(const uint8_t *wav, size_t len, char *text_out, size_t text_len, char *err_out,
                   size_t err_len);

/* 마이크 녹음 — 16kHz 16bit mono */
bool audio_mic_open(void);
void audio_mic_close(void);
/* samples(샘플 수)만큼 채워 읽는다. 읽은 샘플 수(0..samples), 실패 시 <0 */
int audio_mic_read(int16_t *buf, int samples);

bool audio_spk_ready(void);
const char *audio_last_error(void);
