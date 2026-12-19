#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "app_config.h"

/*
 * 마감·납품 알림 상태 — 비공개 GitHub Gist(gonibot-status.json)를 폴링한다.
 *
 *   GET https://gist.githubusercontent.com/merix77/<gist_id>/raw/gonibot-status.json
 *
 * JSON 예:
 * {
 *   "sales_missing": ["제일 12/16", "곤이네 12/14~16"],
 *   "deliveries": [
 *     {"date": "12/18", "client": "오늘, 한식뷔페", "count": 4, "kg": 45.0}
 *   ],
 *   "updated": "12-17 11:08",
 *   "briefing_text": "좋은 아침입니다 ...",           (선택, v0.4.0)
 *   "briefing_audio_url": "https://.../brief.wav",    (선택, v0.4.0)
 *   "ntfy_topic": "gonibot-xxxx"                      (선택, v0.6.0 — 피클 명령 전달용 비밀 토픽)
 * }
 *
 * - Wi-Fi가 붙은 직후 1회, 그 뒤 5분마다 (실패하면 1분 뒤) 폴링한다.
 * - 금액·원가 같은 민감한 값은 넣지 않는다(저장소가 공개라 최소 요약만).
 * - 주소는 NVS(키 "st_url")에 저장한 값으로 바꿀 수 있고, 비우면 기본 Gist 주소를 쓴다.
 */

#define STATUS_URL_MAX      200
#define STATUS_MAX_MISSING  6   /* 화면에 저장해 두는 최대 개수 */
#define STATUS_MAX_DELIVERY 4

typedef struct {
    char date[12];
    char client[40];
    int count;
    float kg;
} status_delivery_t;

typedef struct {
    uint32_t gen;          /* 데이터가 갱신될 때마다 +1 (화면 다시 그리기 판단용) */
    bool valid;            /* 한 번이라도 정상 데이터를 받았는지 */
    bool fetching;         /* 지금 요청 중인지 */
    bool last_ok;          /* 마지막 요청 성공 여부 */
    int last_status;       /* 마지막 HTTP 상태 코드 (0 = 연결 실패) */
    int64_t fetched_epoch; /* 마지막 성공 UNIX 시각 (0 = 모름) */
    int missing_total;     /* sales_missing 배열 전체 개수 */
    int missing_count;     /* missing[]에 저장된 개수 */
    char missing[STATUS_MAX_MISSING][40];
    int delivery_total;    /* deliveries 배열 전체 개수 */
    int delivery_count;    /* deliveries[]에 저장된 개수 */
    status_delivery_t deliveries[STATUS_MAX_DELIVERY];
    char updated[24];      /* gist의 updated 문자열 (예: "12-17 11:08") */
    char error[64];        /* 마지막 실패 사유 (성공하면 "") */
    char briefing_text[1024];      /* v0.4.0: 아침 브리핑 글 (선택 필드, v0.4.13: 512→1024바이트 — 한글 170자 넘는 브리핑 잘림 수정) */
    char briefing_audio_url[STATUS_URL_MAX]; /* v0.4.0: 브리핑 WAV 주소 (선택 필드) */
    char ntfy_topic[NTFY_TOPIC_BUF]; /* v0.6.0: Gist "ntfy_topic" — 피클 실행 명령을 보낼 ntfy 토픽 (영문·숫자·-·_ 1~64자) */
} status_snapshot_t;

void status_client_start(void);

/* 지금 바로 새로고침 요청 (폴링 태스크를 깨운다) */
void status_client_request_refresh(void);
/* v0.4.13: 웹 [상태 새로고침] 버튼용 — 즉시 Gist를 다시 받는다 */
void status_client_refresh_now(void);

/* 현재 스냅샷 복사 (뮤텍스 보호) */
void status_client_get(status_snapshot_t *out);

/* 기본(내장) gist RAW 주소 */
const char *status_client_default_url(void);

/* 사용할 주소 변경. "" 또는 NULL이면 기본 Gist 주소로 되돌린다. NVS에 저장. */
bool status_client_set_url(const char *url);

/* 지금 쓰는 주소 */
void status_client_get_url(char *out, size_t len);

/* v0.6.0 — 피클 명령 전달용 ntfy 토픽.
 *  우선순위: 웹에서 저장한 NVS "ntfy_topic" 오버라이드 > Gist JSON의 "ntfy_topic" > 없음("").
 *  "https://ntfy.sh/<토픽>" 전체 주소를 넣어도 마지막 경로 조각(토픽)만 꺼내 정규화한다.
 *  허용 글자: 영문·숫자·-·_ 1~64자 (ntfy 규칙). 그 밖의 값은 버린다. */
void status_client_get_ntfy_topic(char *out, size_t len);
/* effective(지금 쓰는 토픽)와 source("nvs"|"gist"|"")를 함께 돌려준다 */
void status_client_get_ntfy_topic_info(char *effective, size_t eff_len, char *source, size_t src_len);
/* NVS 오버라이드 저장. "" 또는 NULL이면 오버라이드 삭제(Gist 값 사용). 형식이 틀리면 false */
bool status_client_set_ntfy_topic(const char *topic);

/* v0.7.0 — 비공개 Gist gonibot-prices.json (매입가·납품단가·마진·매출 데이터)
 *  v0.9.0: 시트 4곳 전체 JSON(64KB 이내) — 구 1.5KB 압축 스키마와 함께 받는다(하위 호환).
 *  같은 폴링 태스크가 5분마다(부팅 직후·[지금 새로고침] 시) 함께 받는다.
 *  1차 GitHub Gist API(files["gonibot-prices.json"]["content"]) → 실패 시 raw Gist URL 폴백.
 *  받은 원문은 PSRAM 64KB 버퍼에 두고 SD카드(/sdcard)가 마운트돼 있으면 /sdcard/gonibot_prices.json에 백업한다. */
typedef struct {
    bool valid;          /* 한 번이라도 정상 JSON을 받았는지 (SD 백업 포함) */
    bool last_ok;        /* 마지막 Gist 요청 성공 여부 */
    bool on_sd;          /* SD카드에 백업 파일이 저장돼 있는지 */
    int last_status;     /* 마지막 HTTP 상태 코드 (0 = 연결 실패) */
    int64_t fetched_epoch; /* 마지막 성공 UNIX 시각 (0 = 모름) */
    char updated[24];    /* JSON의 기준 시각 u (예: "12-19 10:55") */
    int purchase_count;  /* p(매입) 배열 개수 */
    int delivery_count;  /* d(납품) 배열 개수 */
    int delivery_log_count; /* v0.9.0: dl(11~12월 납품장부) 배열 개수 — 구 스키마에는 없어 0 */
    char error[64];      /* 마지막 실패 사유 (성공하면 "") */
} prices_info_t;

/* 현재 시세 정보 복사 (뮤텍스 보호) */
void status_client_get_prices_info(prices_info_t *out);
/* 최신 gonibot-prices.json 원문(UTF-8, NUL 종료) 포인터. 아직 없으면 NULL + *len_out=0.
 *  PSRAM 버퍼를 가리키며 복사하지 않는다 — 읽는 동안 다음 수신이 같은 버퍼를 덮어쓰진 않는다
 *  (수신 버퍼와 번갈아 바뀐다). */
const char *status_client_prices_json(size_t *len_out);
