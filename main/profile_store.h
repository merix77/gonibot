#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * v0.9.3 — SD 이사 프로필 (main/profile_store.c)
 *
 *  보드를 새로 사서 SD카드만 옮겨 꽂아도 되게, 민감하지 않은 설정만 /sdcard/gonibot_profile.json
 *  한 파일로 미러링한다.
 *   - 담는 것: 볼륨 · 자동 회전 · 화면 방향 · 좌우 반전 · 상시 호출어 · 배경 적용 ·
 *             고른 알람/딩동/호출 효과음 이름
 *   - 담지 않는 것(보안): OpenAI API 키 · Wi-Fi SSID/비밀번호 · ntfy 토픽 — SD를 PC에 꽂으면
 *     평문으로 보이므로 절대 저장하지 않는다. 새 보드에서 한 번만 입력하면 된다.
 *   - 기억(ari_memory.json)·음성메모·블랙박스·효과음·TTS 캐시는 이미 SD에서 직접 읽으므로
 *     SD를 꽂는 순간 그대로 복원된다(이 파일과 무관).
 *   - 부팅: SD 마운트 + 프로필 있음 + 이 보드에 아직 적용 표시(NVS "prof_ok")가 없으면 자동 적용.
 *     프로필이 없으면 지금 설정으로 한 번 만들어 둔다(자동 저장은 그때만 — 다른 보드 SD를 덮지 않게).
 *   - 웹: [SD에 설정 저장] · [SD에서 설정 불러오기] (GET /api/profile · POST /api/profile/save|load)
 */

#define PROF_FILE "gonibot_profile.json"
#define PROF_VER  1

typedef struct {
    int vol;
    int auto_rot;
    int rot;
    int rot_swap;
    int hotword;
    int bg_on;
    char snd_alarm[48];
    char snd_chime[48];
    char snd_wake[48];
} prof_settings_t;

/* ---------- 순수 함수 (호스트 단위 시험 대상) ---------- */

/* 평평한(한 단계) JSON에서 정수/문자열 값 읽기. 없거나 형식이 틀리면 false */
bool prof_json_int(const char *json, const char *key, int *out);
bool prof_json_str(const char *json, const char *key, char *out, size_t cap);

/* 문자열 값 이스케이프 (쓴 바이트 수) */
size_t prof_json_escape(char *dst, size_t cap, const char *src);

/* 파일 경로 /sdcard/gonibot_profile.json */
bool prof_path_of(const char *root, char *out, size_t cap);

/* ---------- SD카드 프로필 ---------- */

bool profile_init(void);
bool profile_exists(void);
const char *profile_last_error(void);

/* 지금 보드 설정을 SD에 저장 */
bool profile_save(void);
/* SD 프로필을 이 보드에 적용. force=false 면 "이 보드에 아직 적용 안 됨(NVS prof_ok 없음)"일 때만 */
bool profile_load(bool force);

/* 부팅 때 한 번: 프로필이 없으면 만들어 두고, 있으면 새 보드일 때만 적용 */
void profile_boot_sync(void);
