#pragma once

/*
 * v0.9.4 — AI 두뇌(LLM)·듣기(STT) 엔진 선택 (main/ai_engine.c)
 *
 *  v0.9.3까지는 두뇌·듣기·말하기가 모두 OpenAI 한 곳(gpt-4o-mini · whisper-1 · tts-1)이었다.
 *  v0.9.4는 말하기(tts-1)만 그대로 두고, 두뇌와 듣기를 골라 쓸 수 있게 한다.
 *   - 두뇌: OpenAI `gpt-5.4-mini`(기본) / Gemini 무료 `gemini-helium`(OpenAI 호환 엔드포인트)
 *   - 듣기: OpenAI `gpt-transcribe`(기본) / Groq `whisper-large-v3-turbo`(무료·초고속, `groq_key`가 있으면 자동)
 *   - Gemini 지정인데 호출이 실패(429 한도·네트워크·키 오류)하고 OpenAI 키가 있으면 1회 조용히 폴백
 *
 *  요청 본문(JSON)과 STT multipart 머리말을 여기서 만들어 audio.c가 그대로 보낸다.
 *  순수 구간(AI_PURE_BEGIN~END)은 파일·NVS·HTTP를 건드리지 않아 호스트 단위 시험에서 그대로 컴파일한다.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

typedef enum {
    AI_PROV_OPENAI = 0,
    AI_PROV_GEMINI = 1
} ai_prov_t;

/* Chat(두뇌) 요청 한 번에 필요한 값 */
typedef struct {
    ai_prov_t prov;
    char model[AI_MODEL_MAX];     /* 실제 보낼 모델 ID (오버라이드 또는 기본값) */
    int max_tokens;               /* 출력 상한 (OpenAI=max_completion_tokens, Gemini=max_tokens) */
    const char *url;              /* chat completions 엔드포인트 */
    const char *reasoning_effort; /* "none"(OpenAI) · "minimal"(Gemini) · NULL(보내지 않음) */
    bool use_max_completion_tokens; /* true: max_completion_tokens (OpenAI) / false: max_tokens (Gemini) */
    bool send_temperature;        /* false면 temperature를 아예 보내지 않는다(추론 모델 400 방지) */
    float temperature;
} ai_chat_conf_t;

/* STT(듣기) 요청 한 번에 필요한 값 */
typedef struct {
    bool groq;
    char model[AI_MODEL_MAX];
    const char *url;
    bool send_language; /* Groq whisper는 language=ko를 받는다. gpt-transcribe는 languages만 받아 보내지 않음 */
} ai_stt_conf_t;

typedef struct {
    uint32_t chat_ok;      /* 성공한 두뇌 호출 (폴백 포함) */
    uint32_t chat_fail;    /* 모두 실패한 횟수 */
    uint32_t fallback_ok;  /* Gemini 실패 → OpenAI 폴백 성공 횟수 */
    uint32_t stt_ok;
    uint32_t stt_fail;
    /* v0.9.5 진단 — 마지막 호출의 엔진·소요시간(ms)·HTTP 상태 (/api/info·sd_log로 병목 확인) */
    char last_stt_prov[8];       /* "groq" | "openai" | "" */
    char last_stt_model[AI_MODEL_MAX];
    bool last_stt_ok;
    int last_stt_status;
    uint32_t last_stt_ms;
    char last_chat_prov[8];      /* 실제 답을 낸 두뇌: "gemini" | "openai" | "" */
    char last_chat_model[AI_MODEL_MAX];
    bool last_chat_ok;
    bool last_chat_fallback;     /* Gemini 실패 → OpenAI 폴백 */
    bool last_chat_retry;        /* 400 → reasoning_effort 없이 재시도 */
    int last_chat_status;
    uint32_t last_chat_ms;       /* 재시도·폴백까지 포함한 전체 소요 */
    char last_chat_stage[32];    /* gemini-search | gemini | 검색실패→gemini | tavily→gemini 등 */
    char ground_state[12];       /* Gemini Google 검색 그라운딩: try | ok | off | cool */
    /* v0.9.6: Tavily 검색 — 마지막 질문에서 썼는지, 몇 건, 몇 ms 걸렸는지 */
    bool last_tavily_used;       /* tavily_key가 있고 트리거에 걸려 호출했는지 */
    bool last_tavily_ok;         /* 200 + 요약/스니펫 1건 이상 */
    int last_tavily_hits;        /* 주입한 줄 수(요약 + 스니펫) */
    uint32_t last_tavily_ms;
} ai_stats_t;

#define AI_STT_BOUNDARY "----gonibotBoundary7MA4YWxkTrZu0gW"

/* ---------- 순수 함수 (호스트 단위 시험 대상) ---------- */

const char *ai_prov_name(ai_prov_t prov);
ai_prov_t ai_prov_parse(const char *s, ai_prov_t dflt);

/* 실제 쓸 두뇌: llm_prov가 "openai"/"gemini"면 그대로, 비어 있으면 Gemini 키 유무로 정한다. */
ai_prov_t ai_prov_effective(const char *prov_nvs, bool gem_set, bool oai_set);

/* 모델 ID 형식: 1~63자, 영문·숫자·점·하이픈·밑줄만 */
bool ai_model_id_valid(const char *s);

/* 두뇌 설정 채우기. model_override가 비었거나 형식이 틀리면 provider 기본 모델.
 *  no_reasoning=true면 reasoning_effort를 보내지 않는다(모델이 그 파라미터를 거부할 때의 재시도용). */
int ai_chat_conf_fill(ai_chat_conf_t *out, ai_prov_t prov, const char *model_override, bool no_reasoning);

/* JSON 문자열 이스케이프 (쓴 바이트 수). dst가 모자라면 쓸 수 있는 데까지 쓰고 끝낸다. */
size_t ai_json_escape(char *dst, size_t cap, const char *src);

/* chat completions 요청 본문(JSON) 만들기. 성공 시 본문 길이, 실패 시 -1.
 *  history(최근 user/assistant 메시지)는 NULL이어도 되고, 남는 공간이 없으면 거기서 끊는다. */
int ai_chat_body_build(char *dst, size_t cap, const ai_chat_conf_t *conf, const char *system,
                       const char *const *hist_roles, const char *const *hist_texts, int hist_n,
                       const char *question);

/* 듣기 설정 채우기 (groq=true면 Groq whisper-large-v3-turbo) */
int ai_stt_conf_fill(ai_stt_conf_t *out, bool groq);

/* STT multipart 머리말(model·response_format·language(선택)·prompt(선택)·file 헤더) 만들기.
 *  성공 시 길이, 실패 시 0. 뒤에 WAV 본문을 붙이고 "\r\n--boundary--\r\n"로 끝낸다. */
size_t ai_stt_prefix_build(char *dst, size_t cap, const ai_stt_conf_t *conf, const char *prompt);

/* v0.9.5: Gemini 네이티브 generateContent 요청 본문(JSON) 만들기.
 *  contents는 단일 user 턴(이전 대화는 한 덩어리 텍스트로 붙인다 — MINIMAL thinking은
 *  멀티턴에서 thoughtSignature를 요구하므로 단일 턴으로 안전하게 보낸다).
 *  grounding=true면 tools:[{"google_search":{}}]를 넣는다. 성공 시 본문 길이, 실패 시 -1. */
int ai_gem_native_body_build(char *dst, size_t cap, const char *model, const char *system,
                             const char *const *hist_roles, const char *const *hist_texts, int hist_n,
                             const char *question, bool grounding);

/* v0.9.5: TTS로 읽기 전 인용 표시 제거 — [제목](URL) 링크·맨 URL·[1] 각주·빈 괄호를 제자리에서 지운다.
 *  [PICKLE]·[MEM_SAVE: ...]·[ALARM_...] 같은 대괄호 태그는 건드리지 않는다(숫자만 든 각주만). */
void ai_clean_citations(char *s);

/* v0.9.6: Tavily 무료 실시간 검색 — 순수 함수 3개(호스트 단위 시험 대상).
 *  · ai_tavily_wants_search: 질문이 실시간/최신 외부 정보(뉴스·환율·주가·시세·금리·오늘 경기 등)를 묻는지.
 *    공릉동 날씨·시간/날짜·가게 매입/납품/매출·장기 기억·알람·피클 명령은 제외한다.
 *  · ai_tavily_body_build: POST /search 본문 JSON (api_key·query·search_depth basic·max_results 3·include_answer)
 *  · ai_tavily_parse: 응답 JSON에서 answer + results[0..2]의 title/content를 뽑아 프롬프트용 글 생성.
 *    주입한 줄 수(1~4)를 돌려주고, 쓸 내용이 없으면 0을 돌려준다. */
bool ai_tavily_wants_search(const char *question);
int ai_tavily_body_build(char *dst, size_t cap, const char *api_key, const char *query);
int ai_tavily_parse(const char *json, char *out, size_t cap);

/* ---------- 기기 함수 (NVS·키) ---------- */

/* NVS에 저장된 원문 provider 문자열 (""=자동). 없으면 out="" */
void ai_engine_get_provider_raw(char *out, size_t len);
/* ""이면 자동으로 되돌리고, "openai"/"gemini"만 저장한다. */
bool ai_engine_set_provider(const char *prov);

bool ai_engine_get_gem_key(char *out, size_t len);
bool ai_engine_set_gem_key(const char *key);
bool ai_engine_gem_set(void);

bool ai_engine_get_groq_key(char *out, size_t len);
bool ai_engine_set_groq_key(const char *key);
bool ai_engine_groq_set(void);

/* v0.9.6: Tavily 검색 API 키 (NVS tavily_key, 무료 월 1,000건 — 선택) */
bool ai_engine_get_tavily_key(char *out, size_t len);
bool ai_engine_set_tavily_key(const char *key);
bool ai_engine_tavily_set(void);

void ai_engine_get_model(char *out, size_t len);
bool ai_engine_set_model(const char *model);

/* 지금 실효 두뇌 (자동 규칙 적용). Gemini를 골랐는데 Gemini 키가 없고 OpenAI 키가 있으면 OpenAI. */
ai_prov_t ai_engine_chat_provider(void);
/* 그 두뇌의 API 키 복사 (없으면 false) */
bool ai_engine_chat_key_get(ai_prov_t prov, char *out, size_t len);
/* 두뇌를 부를 수 있는가 (실효 두뇌의 키가 있는가) */
bool ai_engine_chat_ready(void);
/* 듣기를 쓸 수 있는가 (OpenAI gpt-transcribe 또는 Groq) */
bool ai_engine_stt_ready(void);
/* 말하기(TTS)를 쓸 수 있는가 (OpenAI 키 — v0.9.4는 tts-1 그대로) */
bool ai_engine_tts_ready(void);

/* 마지막 4글자만 복사 (웹 표시용). 키가 짧으면 있는 만큼. */
void ai_engine_tail4(const char *value, char *out, size_t len);

/* v0.9.5: 마지막 호출의 엔진·소요시간·HTTP 상태까지 기록 (카운터도 함께 갱신) */
void ai_engine_note_chat(bool ok, ai_prov_t prov, const char *model, bool fallback, bool retry, int status,
                         uint32_t ms, const char *stage);
void ai_engine_note_stt(bool ok, bool groq, const char *model, int status, uint32_t ms);
/* v0.9.6: 마지막 질문의 Tavily 검색 결과(사용 여부·성공·줄 수·소요 ms) */
void ai_engine_note_tavily(bool used, bool ok, int hits, uint32_t ms);
/* Gemini Google 검색 그라운딩 상태 문자열("try"/"ok"/"off"/"cool") */
void ai_engine_set_ground_state(const char *state);
void ai_engine_stats(ai_stats_t *out);
