#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v2.0.0 — 초경량 스피커·WAV 재생기 (기존 audio.c 175KB에서 ES8311 초기화·볼륨·딩동·
 *        PSRAM 다운로드 후 메모리 WAV 재생만 떼어 낸 모듈)
 *
 *  - 단일 오디오 태스크(내부 SRAM 스택 16KB)가 스피커를 혼자 쓴다.
 *  - 우선순위: 딩동 > 알림(ntfy) > 귀가 환영 > 아침 브리핑.
 *  - v2.0.7: 백색소음(ambient) 기능 제거 — 잠들면 자동 종료하던 /sdcard/ambient 반복 재생·페이드아웃 삭제.
 *  - v2.0.7: 반이중 오디오 버스 게이트 — 스피커(ES8311)와 마이크(ES7210, sleep_rec)는 같은 I2S 를
 *            반이득으로 나눠 쓰므로 동시에 열지 않는다. 스피커 작업이 들어오면 오디오 태스크가
 *            wanted 를 세우고 잠금을 잡으며, 잠꼬대 녹음 태스크는 그걸 보고 마이크를 닫고 양보한다.
 *  - 알림/브리핑 재생 중 화면 터치·물리 버튼 → brief_player_abort() 로 즉시 중단.
 */

typedef enum {
    BP_IDLE = 0,
    BP_DING,
    BP_ALERT,
    BP_BRIEF,
} bp_state_t;

void brief_player_init(void);

/* ---------- 볼륨·스피커 EQ (NVS "vol" · "spk_eq") ---------- */
int brief_player_volume_get(void);
bool brief_player_volume_set(int vol);
bool brief_player_spk_eq_get(void);
bool brief_player_spk_eq_set(bool on);

/* ---------- 현재 상태 ---------- */
bp_state_t brief_player_state(void);
bool brief_player_is_busy(void);
const char *brief_player_state_name(void);

/* ---------- 즉시 중단 ---------- */
void brief_player_abort(void);

/* ---------- 알림 (ntfy) — 딩동 → WAV repeats회(기본 3) 반복 후 자동 종료 ---------- */
/* wav는 PSRAM에 받아 둔 WAV 버퍼의 소유권을 넘긴다(재생 끝나면 이 모듈이 해제). NULL이면 딩동만. */
bool brief_player_play_alert(uint8_t *wav, size_t len, int repeats, const char *title, const char *body);
/* 한 번만 딩동 (귀가 환영 등) */
void brief_player_play_dingdong(void);

/* v2.0.6: 부팅/재부팅 완료 딩동 — 지연 초기화(brief_player_init) 직후 호출, 부팅당 1회만 울린다 */
void brief_player_play_boot_ding(void);

/* v2.0.6: 귀가 환영 안내 — 딩동 1회 후 welcome_audio_url WAV 1회 재생 (url이 비면 딩동만) */
bool brief_player_play_welcome(const char *url);

/* v2.0.15: 마감 분석 듣기 전용 — 웹 [마감 분석 듣기] 버튼에서 호출. 귀가 환영(welcome_*)과 완전 분리.
 * v2.0.16: 자정 넘김 허용 — 가장 최근 closing WAV를 재생하고, title로 날짜를 표시한다.
 *  - url 있음: 팝업 title + text(최대 1280B) 표시 후 closing WAV 1회 재생(딩동 없음). true 반환.
 *  - url 없음: 팝업 "마감 분석 음성이 아직 없어요." 안내 후 false 반환. */
bool brief_player_play_closing(const char *url, const char *text, const char *title);

/* v2.0.22: 마감 분석 즉시 갱신·재생 공용 경로 — 웹 [마감 분석 듣기] 버튼과 ntfy play_closing 명령이 공유한다.
 *  status_client_refresh_now(STATUS_CLOSING_REFRESH_WAIT_MS) 후 가장 최근 closing_* 를 1회 재생하고,
 *  제목 규칙(오늘이면 "오늘 마감 분석", 다른 날짜면 "M월 D일 마감 분석", 그 밖은 "마감 분석")과
 *  음성 없음 안내 팝업을 여기서 한 번만 정한다. source 는 SD 로그 구분용 문자열이다.
 *  반환값은 재생 요청 시작 여부(out->started 와 같다). out 은 NULL 가능. */
typedef struct {
    bool refreshed;  /* 즉시 Gist 재조회 성공 여부 */
    bool ready;      /* 재생할 closing_audio_url 이 있었는지 */
    bool started;    /* brief_player_play_closing 재생 요청 시작 여부 */
    char date[12];   /* closing_date ("YYYY-MM-DD", 없으면 빈 문자열) */
    char today[12];  /* 오늘 KST ("YYYY-MM-DD", 시각 무효면 빈 문자열) */
    char title[40];  /* 팝업 제목 */
} brief_closing_result_t;
bool brief_player_play_closing_latest(const char *source, brief_closing_result_t *out);

/* ---------- 아침 브리핑 ---------- */
void brief_player_play_briefing_manual(void); /* 지금 바로 최신 브리핑 재생 */
void brief_player_wake_briefing(void);        /* 기상 감지 → 오늘 날짜 브리핑이면 1회 자동 낭독 대기 */
bool brief_player_brief_played_today(void);
bool brief_player_brief_downloading(void);

/* ---------- v2.0.7 반이중 오디오 버스 게이트 (sleep_rec.c 잠꼬대 녹음용) ----------
 *  - brief_player_bus_lock(): 한 청크 동안 버스를 잠근다. 잠근 뒤 wanted 가 켜져 있으면 마이크를 닫고 반납한다.
 *  - brief_player_bus_wanted(): 스피커 재생 직전(오디오 태스크가 잠금을 기다리는 중) true.
 *  - 스피커 작업은 wanted=true → 잠금 → 재생 → wanted=false 순서라, 잠금을 잡은 시점엔 마이크가 닫혀 있다. */
bool brief_player_bus_lock(uint32_t timeout_ms);
void brief_player_bus_unlock(void);
bool brief_player_bus_wanted(void);
