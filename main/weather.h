#pragma once

#include <stdbool.h>
#include <stdint.h>

/* 공릉동 현재 날씨 (Open-Meteo, API 키 불필요)
 *  - Wi-Fi가 연결되면 1회, 그 뒤 20분마다 갱신
 *  - 값은 락 없이 읽을 수 있도록 원자적 크기(int)로 보관한다 */

void weather_start(void);

/* 유효한 값이 있으면 true. temp_c는 섭씨(정수), code는 WMO 날씨 코드 */
bool weather_get(int *temp_c, int *code);

/* WMO 코드 → 한국어 ("맑음", "비" …) */
const char *weather_code_kr(int code);

/* v0.4.5: 진단용 마지막 실패 사유 ("", "connect: …", "HTTP 502 len 0", "parse: …") */
const char *weather_last_error(void);
