#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/*
 * v0.9.3 — SD 이사용 PIN 암호화 비밀 백업 (main/secrets_store.c)
 *
 *  SD카드를 PC에 꽂아도 Wi-Fi 비밀번호·OpenAI API 키가 평문으로 보이지 않게,
 *  사용자가 정한 4~6자리 PIN으로 암호화해 /sdcard/gonibot_secrets.enc 한 파일에 둔다.
 *   - 키: PBKDF2-HMAC-SHA256(salt 16B 랜덤, 20,000회) → 32B
 *   - 암호: AES-256-GCM(nonce 12B 랜덤, tag 16B)
 *   - 파일: 매직 "GBSEC1\0\0"(8B) + iter(4B BE) + salt(16) + iv(12) + tag(16) + ciphertext
 *   - PIN은 어디에도 저장하지 않는다(펌웨어·NVS·SD 모두). 백업/복원할 때만 웹에서 받는다.
 *   - 평문 JSON은 메모리에서만 만들고 절대 SD·로그에 남기지 않는다.
 *   - 잘못된 PIN/변조는 GCM 태그 검증에서 거부되고 NVS 기존 값은 그대로 둔다.
 *   - PIN 5회 연속 실패하면 30초 동안 더 시도하지 않는다(무차별 대입 완화).
 *   - v0.9.4: gem_key·groq_key·llm_prov·llm_model 필드를 더한다. 예전(v0.9.3) 백업에 그 필드가
 *     없어도 에러 없이 기존 키만 복원한다(하위 호환, ver는 1 그대로).
 */

#define SECS_FILE       "/sdcard/gonibot_secrets.enc"
#define SECS_TMP_FILE   "/sdcard/gonibot_secrets.tmp"
#define SECS_MAGIC      "GBSEC1\0\0" /* 8바이트 고정 */
#define SECS_MAGIC_LEN  8
#define SECS_ITER       20000u
#define SECS_ITER_MIN   1000u
#define SECS_ITER_MAX   200000u
#define SECS_SALT_LEN   16
#define SECS_IV_LEN     12
#define SECS_TAG_LEN    16
#define SECS_KEY_LEN    32
#define SECS_HEADER_LEN (SECS_MAGIC_LEN + 4 + SECS_SALT_LEN + SECS_IV_LEN + SECS_TAG_LEN) /* 56 */
#define SECS_PLAIN_MAX  (6 * 1024) /* v0.9.4: Gemini·Groq 키와 두뇌 선택 필드 추가 (4KB → 6KB) */
#define SECS_MAX_WIFI   3
#define SECS_SSID_MAX   33
#define SECS_PASS_MAX   65
#define SECS_URL_MAX    200
#define SECS_TOPIC_MAX  80
#define SECS_PIN_MIN    4
#define SECS_PIN_MAX    6

typedef struct {
    int iter;
    uint8_t salt[SECS_SALT_LEN];
    uint8_t iv[SECS_IV_LEN];
    uint8_t tag[SECS_TAG_LEN];
    size_t ct_len; /* ciphertext 길이 (파일 전체 - SECS_HEADER_LEN) */
} secs_header_t;

typedef struct {
    bool exists;
    uint32_t size;
    int64_t mtime;
    int fail_count;
    int lock_sec; /* PIN 연속 실패 잠금 남은 초 (0=없음) */
} secs_status_t;

/* ---------- 순수 함수 (호스트 단위 시험 대상) ---------- */

/* PIN: 앞뒤 공백 없이 4~6글자, 영문/숫자만 (오타·공백·한글 거부) */
bool secs_pin_valid(const char *pin);

/* 헤더 만들기: 매직 8B + iter(4B BE) + salt + iv + tag. 쓴 바이트 수(56) */
size_t secs_header_build(uint8_t *dst, size_t cap, uint32_t iter, const uint8_t salt[SECS_SALT_LEN],
                         const uint8_t iv[SECS_IV_LEN], const uint8_t tag[SECS_TAG_LEN]);

/* 헤더 읽기. 0=정상, -1=짧음(헤더만 포함), -2=매직 불일치, -3=iter 범위 밖 */
int secs_header_parse(const uint8_t *buf, size_t len, secs_header_t *out);

/* 32bit big-endian */
void secs_put_u32be(uint8_t *p, uint32_t v);
uint32_t secs_get_u32be(const uint8_t *p);

/* 평문 JSON 이스케이프 (쓴 바이트 수) */
size_t secs_json_escape(char *dst, size_t cap, const char *src);

/* 평평한 JSON에서 문자열/정수 읽기 (배열 안 객체 조각에도 쓸 수 있다) */
bool secs_json_str(const char *json, const char *key, char *out, size_t cap);
bool secs_json_int(const char *json, const char *key, int *out);

/* ---------- SD카드 암호화 백업 ---------- */

/* 파일 존재·크기·수정 시각만 (비밀값 없음) */
void secrets_status(secs_status_t *out);

/* 현재 NVS의 Wi-Fi·API 키를 PIN으로 암호화해 저장. 실패 시 err 에 사유 */
bool secrets_backup(const char *pin, char *err, size_t errlen);

/* PIN으로 풀어 NVS에 복원. PIN이 틀리거나 변조면 false + err ("PIN이 맞지 않아요") */
bool secrets_restore(const char *pin, char *err, size_t errlen);

const char *secrets_last_error(void);
