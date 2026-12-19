#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

/*
 * v0.9.2 — 아리 장기 기억 저장소 (main/memory_store.c)
 *
 *  - 사장님이 말로 가르쳐 준 사실·선호·말투를 한 파일로 저장한다.
 *    SD카드가 마운트돼 있으면 /sdcard/ari_memory.json, 아니면 SPIFFS 폴백(/storage/ari_memory.json).
 *    (경로·마운트는 memo_store.c의 SD 우선 마운트와 memo_store_root()를 그대로 재활용한다)
 *  - 파일 형식: [{"id":1,"t":"목전지 1박스는 약 18.7kg","ts":"12-19 14:00"}]
 *    최대 ARI_MEM_MAX(100)건, 항목당 ARI_MEM_TEXT_MAX(200바이트 UTF-8).
 *  - 쓰기는 임시 파일(.tmp)에 모두 쓴 뒤 rename으로 바꿔 끼운다(중간에 끊겨도 이전 파일 유지).
 *  - 여러 태스크(httpd·voice)가 함께 부르므로 뮤텍스로 보호한다.
 *  - 데이터는 부팅 뒤 한 번 PSRAM에 올려 두고 메모리에서 읽고 쓴다(22KB 남짓 — 내부 SRAM을 아낀다).
 */

typedef struct {
    int id;
    char t[ARI_MEM_TEXT_MAX + 1]; /* 기억 문장 (UTF-8) */
    char ts[ARI_MEM_TS_MAX];       /* 저장 시각 "MM-DD HH:MM" (KST) */
} ari_mem_item_t;

/* 저장소 준비: memo_store_init()으로 SD/SPIFFS 마운트를 보장하고 ari_memory.json을 읽어 온다.
 *  여러 번 불러도 안전하다. 이후 모든 함수도 처음 호출 때 스스로 부른다. */
void mem_store_init(void);

/* 기억 추가. 중복(완전 일치)이면 새로 넣지 않고 기존 id를 *out_id에 돌려준다.
 *  성공하면 true(+ *out_id), 실패(빈 문자열·저장 실패)하면 false. out_id는 NULL이어도 된다. */
bool mem_store_add(const char *text, int *out_id);

/* id로 한 건 삭제 */
bool mem_store_del_id(int id);

/* keyword가 문장 안에 들어간 기억을 모두 삭제(부분 일치, ASCII 대소문자 무시). 삭제한 건수 반환 */
int mem_store_del_match(const char *keyword);

/* 전부 삭제 */
void mem_store_clear(void);

/* 지금 저장된 기억 건수 */
int mem_store_count(void);

/* 지금 쓰는 저장소 이름: "SD" 또는 "SPIFFS" */
const char *mem_store_backend_name(void);

/* 시스템 프롬프트에 넣을 장기 기억 목록을 buf에 쓴다(최신순). NUL 종료, 넘치면 안전하게 자른다.
 *  돌려주는 값은 쓴 바이트 수(NUL 제외). 기억이 없으면 없다는 문장을 쓴다. */
size_t mem_store_format_prompt(char *buf, size_t len);

/* 목록 복사(최신순). out은 최대 max개, 복사한 건수를 돌려준다. 웹 API가 쓴다. */
int mem_store_list(ari_mem_item_t *out, int max);

/* AI 두뇌(gpt-5.4-mini·Gemini) 응답에서 [MEM_SAVE: ...] / [MEM_DEL: ...] 태그를 찾아 실행하고 문자열에서 지운다.
 *  - [MEM_SAVE: 문장] → mem_store_add()
 *  - [MEM_DEL: 검색어] → mem_store_del_match()
 *  태그가 여러 개여도 모두 처리한다. 태그를 지우고 남은 문자열이 비면 짧은 안내 문장을 채운다.
 *  돌려주는 값은 처리한 태그 수. */
int mem_store_apply_tags(char *text);

/* 마지막 저장 실패 사유 (성공하면 "") */
const char *mem_store_last_error(void);
