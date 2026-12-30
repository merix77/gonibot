#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v2.0.7 — 잠꼬대 자동 녹음 (잠듬 감지 → 소리 감지 클립 → SD 하루치 보관)
 *
 *  - v2.0.11: ES7210 마이크를 연 직후 0.5초(25조각) 팝 노이즈는 링버퍼에도 넣지 않고 버리며,
 *             문턱 이상이 0.2초(10조각) 연속일 때만 클립을 시작한다(loud_sustained/discard_chunk).
 *  - v2.0.12: 뒤 6초 조용하면 마감(SLEEP_REC_POST_SEC 6) — 잠깐 끊긴 잠꼬대를 한 클립으로 병합.
 *             클립을 저장하는 조건에 문턱 이상(loud) 누적 1.0초(50조각) 이상을 더해 단발 잡음은 버린다
 *             (sleep_rec_keep_clip). 쿼리 f 값의 %2F/%2f 는 '/' 로 디코딩한다(sleep_rec_decode_rel).
 *  - csi_motion 의 enter_sleep()(잠듬 감지) 때 sleep_rec_on_sleep() 으로 무장,
 *    finalize_report_at_wake()(기상 판정) 때 sleep_rec_on_wake() 로 정지한다.
 *  - 보드 내장 ES7210 듀얼 마이크(bsp_audio_codec_microphone_init, 16kHz 16-bit mono, 게인 33dB)
 *    으로 20ms 조각을 읽어 앞 2초 프리롤(PSRAM 링)을 유지하고,
 *    절대값 평균이 문턱 이상이면 클립을 시작해 뒤 6초 조용하면 마감(최대 60초, 1초 미만 또는 문턱 이상 1초 미만 버림).
 *  - 저장: /sdcard/sleep_rec/YYYY-MM-DD/HHMMSS.wav (PCM WAV 16kHz 16bit mono). 하루치(오늘 날짜 폴더)만 유지.
 *  - 녹음 태스크 스택은 PSRAM 우선(xTaskCreatePinnedToCoreWithCaps) — 내부 SRAM 여유 확보, NVS 는 만지지 않는다.
 *  - 스피커(brief_player)와 같은 I2S 를 반이중으로 쓰므로 brief_player_bus_lock() 안에서만 마이크를 연다.
 */

typedef enum {
    SLEEP_REC_OFF = 0,   /* 꺼짐 */
    SLEEP_REC_IDLE = 1,  /* 대기 (깨어 있음 — 수면 감지 전) */
    SLEEP_REC_ARMED = 2, /* 수면 감지로 녹음 무장 — 소리 감지 중 */
    SLEEP_REC_REC = 3,   /* 클립 기록 중 */
    SLEEP_REC_ERR = 4,   /* 마이크 오류 */
} sleep_rec_state_t;

typedef struct {
    bool en;          /* 잠꼬대 녹음 ON/OFF (NVS rec_en, 기본 ON) */
    int sens;         /* 소리 감지 민감도 10~100 (NVS rec_thr, 높을수록 작은 소리도 잡음) */
    int thr;          /* 현재 문턱 진폭 (절대값 평균 0~32767) */
    int state;        /* sleep_rec_state_t */
    bool armed;       /* 잠듬 감지로 녹음 무장됨 */
    bool recording;   /* 지금 클립을 쓰는 중 */
    int clips_today;  /* 오늘 날짜 폴더의 클립 수 */
} sleep_rec_info_t;

/* ---------- 상태머신 (순수 함수 — 호스트 단위 시험용) ---------- */
#define SLEEP_REC_SM_IDLE 0
#define SLEEP_REC_SM_REC  1

#define SLEEP_REC_EV_NONE       0
#define SLEEP_REC_EV_START      1
#define SLEEP_REC_EV_STOP       2
#define SLEEP_REC_EV_STOP_MAX   3
#define SLEEP_REC_EV_STOP_SHORT 4

typedef struct {
    int state;        /* SLEEP_REC_SM_IDLE / SLEEP_REC_SM_REC */
    int clip_frames;  /* 현재 클립 누적 프레임 (프리롤 포함) */
    int quiet_frames; /* 클립 끝에서 연속으로 문턱 아래였던 프레임 */
} sleep_rec_sm_t;

/* ---------- 공개 API ---------- */
void sleep_rec_init(void);
void sleep_rec_get_info(sleep_rec_info_t *out);
bool sleep_rec_set_enabled(bool en);
bool sleep_rec_set_sens(int sens);
bool sleep_rec_mic_open(void);                 /* 반이중 버스 게이트(brief_player)가 확인 */
void sleep_rec_on_sleep(int64_t sleep_epoch);  /* csi_motion enter_sleep → 자동 녹음 무장 */
void sleep_rec_on_wake(void);                  /* csi_motion finalize_report_at_wake → 정지 */
void sleep_rec_refresh_count(void);            /* 웹 삭제 뒤 오늘 클립 수 갱신 */

/* ---------- 순수 함수 ---------- */
int sleep_rec_thr_for_sens(int sens);          /* 민감도 10~100 → 문턱 진폭 (절대값 평균) */
int sleep_rec_abs_avg(const int16_t *pcm, int samples);
void sleep_rec_wav_header(uint8_t hdr[44], uint32_t pcm_bytes); /* 16kHz 16-bit mono PCM WAV */
bool sleep_rec_rel_path_ok(const char *rel);   /* "YYYY-MM-DD/HHMMSS.wav" 만 허용 (경로 탈출 차단) */
bool sleep_rec_date_ok(const char *date);      /* "YYYY-MM-DD" 형식 */
bool sleep_rec_old_date_folder(const char *name, const char *keep_date); /* v2.0.20: 최근 3일 이전 날짜 폴더만 정리 대상 */
int sleep_rec_sm_step(sleep_rec_sm_t *sm, bool loud, int frames, int preroll_frames, int post_frames, int max_frames,
                      int min_frames);
bool sleep_rec_loud_sustained(int *run, bool loud, int need); /* v2.0.11: need 조각 연속 문턱 이상 */
bool sleep_rec_discard_chunk(int *remain);                     /* v2.0.11: 마이크 열기 직후 초기 조각 폐기 */
bool sleep_rec_keep_clip(int frames, int min_frames, int loud_chunks, int min_loud_chunks); /* v2.0.12: 길이·loud 누적 최소 조건 */
bool sleep_rec_decode_rel(char *rel);                          /* v2.0.12: 쿼리 f 의 %2F/%2f → '/' (제자리, 그 외 %XX 는 거부) */
