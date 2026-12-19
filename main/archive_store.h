#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/*
 * v0.9.3 — 연단위 블랙박스 아카이브 (main/archive_store.c)
 *
 *  SD카드(/sdcard)가 마운트된 경우에만, 미인식이면 조용히 아무 것도 하지 않는다.
 *   - 대화: /sdcard/archive/chat/YYYY-MM-DD.jsonl — 한 줄 {"t":"HH:MM:SS","q":"…","a":"…"}
 *   - 단가: /sdcard/archive/prices/YYYY-MM-DD.json — gonibot-prices.json 원문(그날 처음/바뀔 때만 저장)
 *  그래서 "어제 단가", "지난주에 뭐라고 했지" 같은 질문에 날짜별로 되짚을 수 있다.
 *  - 웹: GET /api/archive/dates · /api/archive/chat?date= · /api/archive/prices?date=
 *  - 시스템 프롬프트: 최신 날짜 몇 개만 알려 주고, 질문에 날짜(YYYY-MM-DD·○월 ○일·어제·지난주…)가
 *    있을 때만 그 날짜 파일을 읽어 짧게 주입한다(전체 덤프 금지 — 프롬프트 과부하 방지).
 *  - 날짜는 "YYYY-MM-DD" 숫자만 허용한다(path traversal 차단).
 */

#define ARCHIVE_DIR        "/sdcard/archive"
#define ARCHIVE_CHAT_DIR   "/sdcard/archive/chat"
#define ARCHIVE_PRICES_DIR "/sdcard/archive/prices"
#define ARCHIVE_DATE_LEN   10
#define ARCHIVE_CHAT_MAX   (64 * 1024)  /* 하루 대화 파일은 이만큼에서 끊고 새 파일(…_2)로 넘긴다 */
#define ARCHIVE_READ_MAX   (32 * 1024)  /* 웹 조회 한 번에 읽는 최대 바이트 */
#define ARCHIVE_PROMPT_MAX 3072         /* 프롬프트에 넣는 과거 기록 최대 바이트 */

/* ---------- 순수 함수 (호스트 단위 시험 대상) ---------- */

/* "YYYY-MM-DD" 형식이고 실제 달력 날짜인가 (숫자 4-2-2만 허용) */
bool archive_valid_date(const char *date);

/* 날짜 파일 경로. 날짜가 잘못됐으면 false (경로 이동 불가) */
bool archive_path_of(const char *dir, const char *date, const char *ext, char *out, size_t cap);

/* JSON 문자열 값 이스케이프. 쓴 바이트 수 (cap 넘으면 자름) */
size_t archive_json_escape(char *dst, size_t cap, const char *src);

/* 질문 문장에서 가리키는 날짜를 찾는다 (없으면 false).
 *  "2026-12-18" · "2026.12.18" · "12월 18일" · "어제" · "그제" · "지난주" · "지난달" · "오늘" */
bool archive_date_from_question(const char *q, time_t now, char out[ARCHIVE_DATE_LEN + 1]);

/* epoch(초) → KST "YYYY-MM-DD" */
void archive_date_of(time_t epoch, char out[ARCHIVE_DATE_LEN + 1]);

/* ---------- SD카드 아카이브 ---------- */

bool archive_init(void);
bool archive_ready(void);
const char *archive_last_error(void);

/* 오늘(KST) 대화 한 줄 append. q/a 가 비면 쓰지 않는다 */
void archive_chat_append(const char *q, const char *a);

/* 오늘(KST) 시세 스냅샷 저장 — 내용이 지난번과 같으면 건너뛴다 */
bool archive_prices_save(const char *json, size_t len);

/* 저장된 날짜 목록(대화·시세 합집합, 최신순). out 채운 개수, total_out 전체 */
int archive_dates(char (*out)[ARCHIVE_DATE_LEN + 1], int max, int *total_out);

/* 날짜 파일의 뒷부분(max_bytes) 또는 전체를 PSRAM 힙으로 읽는다. 반환 포인터는 heap_caps_free() */
char *archive_read_chat(const char *date, size_t max_bytes, size_t *out_len);
char *archive_read_prices(const char *date, size_t max_bytes, size_t *out_len);

/* 시스템 프롬프트에 붙일 아카이브 안내(+질문이 가리키는 날짜의 기록). 쓴 바이트 수 */
size_t archive_prompt_append(char *buf, size_t cap, const char *question);
