#pragma once

/*
 * v0.6.7: 실시간 마이크 레벨 이퀄라이저 게이지 (탁상시계 화면·큰 눈 화면 공용)
 *
 * - voice_get_mic_level()의 0~100 값을 100ms LVGL 타이머로 읽어 다단 세로 바(5칸) 높이·색으로 그린다.
 * - 새 마이크 스트림을 열지 않는다 (voice.c가 이미 읽는 PCM의 RMS를 atomic으로 노출한 값을 쓰기만 함).
 * - 조용하면 어두운 시안, 말소리가 올라오면 초록 → 노랑 → 주황. 마이크가 닫히면 부드럽게 0으로 내려간다.
 * - 값(바 높이·색)이 실제로 바뀐 칸만 다시 그린다. 부모 레이어가 숨겨진 동안은 그리지 않는다.
 */

#include "lvgl.h"

/* parent 기준 (x, y)에 w×h 크기의 게이지를 만든다. 만든 루트 객체를 돌려준다(실패 시 NULL). */
lv_obj_t *mic_gauge_create(lv_obj_t *parent, int x, int y, int w, int h);

/* v0.6.8: 가운데에서 양쪽(좌·우)으로 대칭으로 퍼지는 수평 게이지 (큰 눈 화면용).
 *  같은 voice_get_mic_level() 값·같은 100ms 타이머·같은 색농도 단계를 쓴다.
 *  어두운 트랙 위에 가운데 정렬된 채움 바가 레벨에 비례해 좌우 같은 길이로 커진다. */
lv_obj_t *mic_gauge_create_center(lv_obj_t *parent, int x, int y, int w, int h);
