#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_config.h"

/*
 * OpenAI API 키 보관 (v0.4.0)
 *
 * - 보안 원칙: 키는 코드·저장소에 절대 넣지 않는다. 로컬 웹 설정 페이지에서
 *   사용자가 직접 입력한 값만 기기의 NVS(네임스페이스 "gonibot", 키 "oai_key")에 저장한다.
 * - 웹/로그에는 키 값을 절대 돌려주거나 찍지 않는다. (설정 여부만 노출)
 */

/* 저장된 키 복사. 없으면 false. out은 NUL 종료. */
bool oai_key_get(char *out, size_t len);

/* 키 저장. NULL 또는 ""이면 삭제. 앞뒤 공백은 제거하고, 비정상 길이는 거부한다. */
bool oai_key_set(const char *key);

bool oai_key_is_set(void);
