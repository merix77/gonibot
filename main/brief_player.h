#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v2.0.0 — 초경량 스피커·WAV 재생기 (기존 audio.c 175KB에서 ES8311 초기화·볼륨·딩동·
 *        PSRAM 다운로드 후 메모리 WAV 재생만 떼어 낸 모듈)
 *
 *  - 단일 오디오 태스크(내부 SRAM 스택 16KB)가 스피커를 혼자 쓴다.
 *  - 우선순위: 딩동 > 알림(ntfy) > 아침 브리핑 > 백색소음.
 *    알림/브리핑이 재생되면 백색소음은 잠시 멈췄다가 끝나면 다시 이어서 틀어 준다.
 *  - 수면 판정 시 백색소음은 자동 페이드아웃한다.
 *  - 알림/브리핑 재생 중 화면 터치·물리 버튼 → brief_player_abort() 로 즉시 중단.
 */

typedef enum {
    BP_IDLE = 0,
    BP_DING,
    BP_ALERT,
    BP_BRIEF,
    BP_AMBIENT,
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

/* ---------- 아침 브리핑 ---------- */
void brief_player_play_briefing_manual(void); /* 지금 바로 최신 브리핑 재생 */
void brief_player_wake_briefing(void);        /* 기상 감지 → 오늘 날짜 브리핑이면 1회 자동 낭독 대기 */
bool brief_player_brief_played_today(void);
bool brief_player_brief_downloading(void);

/* ---------- 백색소음 (/sdcard/ambient 폴더의 wav) ---------- */
bool brief_player_ambient_start(const char *filename);
void brief_player_ambient_stop(void);
void brief_player_ambient_fadeout(void); /* 잠들면 서서히 페이드아웃 후 정지 */
bool brief_player_ambient_playing(void);
bool brief_player_ambient_wanted(void);
const char *brief_player_ambient_current(void);
