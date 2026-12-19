/*
 * 고니봇 화면 세 모드 (v0.3.0)
 *   시계 모드 : 탁상시계 화면(초대형 시계 + 날짜 + 날씨 + 알림 배지) — v0.4.12 작은 눈 제거
 *   큰 눈 모드: v0.1.0처럼 화면 가득 큰 눈 2개 + 터치마다 표정
 *   알림 상세 : 미입력 매출·예정 납품 내역 (배지를 누르면 열림)
 *
 * - v0.6.0: 시계 화면 터치로는 큰 눈으로 넘어가지 않는다. 큰 눈은 "아리야" 호출(voice.c → ui_voice_listen)이나
 *   웹 [큰 눈 모드] 버튼으로만 깨어난다. 상단 알약 배지를 누르면 바로 그 화면으로 간다 —
 *   왼쪽(마감 미입력) → 퇴근 전 마감 체크, 오른쪽(오늘/내일 납품)·OK → 알림 상세. (v0.5.0의 [마감 체크] 버튼 제거)
 * - 큰 눈 모드·알림 상세·마감 체크에서 10초 동안 터치가 없으면 시계 모드로 돌아간다.
 * - 알림 상세·마감 체크에서 항목 바깥을 누르면 바로 시계 모드로 돌아간다.
 * - 상단 상태줄(OK/SETUP, 버전, 배터리)은 모든 모드에서 보인다.
 */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "nvs.h"

#include "alerts.h"
#include "alarm.h"
#include "app_config.h"
#include "closing.h"
#include "deskclock.h"
#include "eye.h"
#include "fonts/gonibot_fonts.h"
#include "memo_store.h"
#include "mic_gauge.h"
#include "sd_store.h"
#include "timesync.h"
#include "voice.h"
#include "voice_memo.h"
#include "wifi_mgr.h"

static const char *TAG = "ui";

#define IDLE_BACK_MS 10000
#define IDLE_TICK_MS 200

static lv_obj_t *s_clock;
static lv_obj_t *s_face;
static lv_obj_t *s_alert;
static lv_obj_t *s_check; /* v0.5.0: 퇴근 전 마감 체크 화면 */
/* v0.6.6: 알람 울림 표시 — 탁상시계 화면은 그대로 두고 화면 바깥 테두리만 굵게 깜빡이는 오버레이.
 *  이전(v0.6.5)의 주황 바탕 전체 화면은 없앴다. 테두리 안쪽은 완전 투명(시계·날짜·날씨·배지 그대로 보임). */
static lv_obj_t *s_alarm;      /* 화면 전체를 덮는 투명 터치 영역 (누르면 알람 끄기) */
static lv_obj_t *s_alarm_bar[4]; /* 위·아래·왼·오른 테두리 막대 4개 */
static int s_alarm_col_idx = 0;  /* 지금 테두리 색 순번 (ALARM_BLINK_COLS) */
#define ALARM_BORDER_W   14      /* 테두리 굵기 (px) */
#define ALARM_BLINK_MS   900     /* 색이 바뀌는 간격 — 너무 빠르지 않게 0.9초(눈 편한 속도, 사용자 요청) */
/* v0.6.6: 알람 테두리 색 순환 — 빨강 → 주황 → 노랑 → 초록 → 파랑 → 보라 (사용자 지정) */
static const uint32_t s_alarm_blink_cols[] = {0xFF3B30, 0xFF9500, 0xFFD60A, 0x34C759, 0x007AFF, 0xAF52DE};
#define ALARM_BLINK_N ((int)(sizeof(s_alarm_blink_cols) / sizeof(s_alarm_blink_cols[0])))

static lv_obj_t *s_lbl_link;
static lv_obj_t *s_lbl_bat;
static lv_obj_t *s_lbl_ver;
static lv_obj_t *s_lbl_sd; /* v0.6.6: SD카드 인식 표시 — 파랑(마운트됨)/빨강(안 됨) 작은 "SD" */
static int8_t s_sd_lbl_on = -1; /* 마지막 SD 표시 색 상태 (0/1, -1 = 첫 적용) */

/* v0.6.6: 탁상시계 배경 이미지 (/sdcard/bg/wallpaper.bin, 480x480 RGB565) — 시계 레이어 맨 뒤에 깔고
 *  어두운 반투명 막을 한 겹 덮는다. 꺼 두거나 파일이 없으면 두 객체 모두 만들어지지 않아
 *  기존 검은 탁상시계 화면과 1px도 다르지 않다. */
static lv_obj_t *s_wall;
static lv_obj_t *s_wall_dim;
static uint8_t *s_wall_buf;
static lv_image_dsc_t s_wall_dsc;
static lv_obj_t *s_listen_lbl; /* 큰 눈 모드 아래 음성 상태 문구 (v0.4.0) */
static lv_obj_t *s_heard_lbl;  /* v0.5.0: 즉석 음성 비서 — 들은 말 (화면 위쪽 작은 회색 줄) */
static lv_obj_t *s_rec_btn;    /* 시계 화면 [녹음] 버튼 (v0.4.0) */
/* v0.6.0: 시계 화면 오른쪽 아래 [마감 체크] 버튼(s_check_btn)은 없앴다 — 상단 '마감 미입력' 배지를 누르면 열린다 */

/* v0.6.2: 물리 볼륨 버튼을 누를 때 잠깐 뜨는 소리 크기 바(OSD) */
static lv_obj_t *s_osd;
static lv_obj_t *s_osd_lbl;
static lv_obj_t *s_osd_bar;
static uint32_t s_osd_until; /* 숨길 시각(lv_tick, 0=숨김) */
static void osd_timer_cb(lv_timer_t *t);

#define LISTEN_LBL_W 456
#define LISTEN_LBL_BOTTOM (-12)
#define HEARD_LBL_Y 48

static char s_last_link[40];
static char s_last_bat[40];
static uint32_t s_last_bat_color = 0;

static bool s_ui_inited = false; /* v0.9.7: ui_init 완료 전에는 밝기 조절하지 않는다 */
static ui_mode_t s_mode = UI_MODE_CLOCK;
static uint32_t s_last_touch;
static bool s_listening = false;
static uint32_t s_listen_seq = 0; /* v0.4.8: 새 듣기 세션이 시작되면 이전 복귀 예약을 무효로 한다 */
static uint32_t s_note_until = 0; /* ui_post_note 임시 문구 만료 시각 (0=없음) */

static void apply_mode(void)
{
    if (s_clock == NULL || s_face == NULL || s_alert == NULL || s_check == NULL) {
        return;
    }
    /* v0.6.6: 알람 울림 중에도 탁상시계 화면은 그대로 보인다 (테두리만 깜빡임) */
    lv_obj_set_hidden(s_clock, s_mode != UI_MODE_CLOCK && s_mode != UI_MODE_ALARM);
    lv_obj_set_hidden(s_face, s_mode != UI_MODE_FACE);
    lv_obj_set_hidden(s_alert, s_mode != UI_MODE_ALERT);
    lv_obj_set_hidden(s_check, s_mode != UI_MODE_CHECK);
    if (s_alarm != NULL) {
        lv_obj_set_hidden(s_alarm, s_mode != UI_MODE_ALARM);
    }
    if (s_mode == UI_MODE_FACE) {
        eye_wake();
        ESP_LOGI(TAG, "큰 눈 모드 (터치하면 표정이 바뀝니다)");
    } else if (s_mode == UI_MODE_ALERT) {
        ESP_LOGI(TAG, "알림 상세 화면");
    } else if (s_mode == UI_MODE_CHECK) {
        closing_update(NULL); /* 열 때 바로 최신 상태로 */
        ESP_LOGI(TAG, "퇴근 전 마감 체크 화면");
    } else if (s_mode == UI_MODE_ALARM) {
        ESP_LOGI(TAG, "알람 울림 화면");
    } else {
        ESP_LOGI(TAG, "탁상시계 모드");
    }
}

void ui_set_mode(ui_mode_t mode)
{
    /* v0.6.5: 알람이 울리는 동안에는 시계로 돌아가거나(끔) 알람 화면을 다시 보이는 것만 허용한다.
     *  (웹 [큰 눈 모드] 같은 다른 화면 전환이 알람 화면을 가리지 않게) */
    if (s_mode == UI_MODE_ALARM && mode != UI_MODE_CLOCK && mode != UI_MODE_ALARM) {
        ESP_LOGI(TAG, "알람 울림 중 — 화면 전환(%d) 무시", (int)mode);
        return;
    }
    s_last_touch = lv_tick_get();
    if (mode == s_mode) {
        apply_mode();
        return;
    }
    s_mode = mode;
    apply_mode();
}

void ui_mark_touch(void)
{
    s_last_touch = lv_tick_get();
}

ui_mode_t ui_get_mode(void)
{
    return s_mode;
}

const char *ui_mode_key(void)
{
    switch (s_mode) {
    case UI_MODE_FACE:
        return "face";
    case UI_MODE_ALERT:
        return "alert";
    case UI_MODE_CHECK:
        return "check";
    case UI_MODE_ALARM:
        return "alarm";
    default:
        return "clock";
    }
}

/* v0.6.5: 알람 화면을 누르면 알람을 끄고 시계로 돌아간다 (울림 루프는 alarm_ring_stop()을 보고 멈춘다) */
static void alarm_layer_cb(lv_event_t *e)
{
    (void)e;
    s_last_touch = lv_tick_get();
    alarm_ring_stop();
    if (s_mode == UI_MODE_ALARM) {
        ui_set_mode(UI_MODE_CLOCK);
    }
    ESP_LOGI(TAG, "알람 화면 터치 → 알람 끄기");
}

/* v0.6.0: 상단 알약 배지 터치 — 왼쪽(마감 미입력, code 0)은 마감 체크, 오른쪽(납품, code 1)·OK(code 2)는 알림 상세 */
static void badge_clicked_cb(lv_event_t *e)
{
    const int code = (int)(intptr_t)lv_event_get_user_data(e);
    s_last_touch = lv_tick_get();
    if (s_mode != UI_MODE_CLOCK) {
        return;
    }
    if (code == 0) {
        ui_set_mode(UI_MODE_CHECK);
    } else {
        ui_set_mode(UI_MODE_ALERT);
    }
    ESP_LOGI(TAG, "상단 배지 터치(code=%d) → %s", code, ui_mode_key());
}

/* v0.6.0: 화면 자체 터치는 LV_EVENT_CLICKED로 통일한다(배지·녹음 버튼과 같은 이벤트 종류).
 *  - 시계 화면 터치: 아무 일도 하지 않는다 — 실수로 만져도 눈 화면으로 넘어가지 않는다.
 *  - 큰 눈: 표정을 바꾼다(eye_react).
 *  - 알림 상세·마감 체크: 항목 바깥을 누르면 시계로 복귀. */
static void screen_pressed_cb(lv_event_t *e)
{
    /* 배지(알약)·녹음 버튼·마감 체크 카드 등 자식 위젯에서 올라온 클릭은 무시하고 화면 자체 터치만 처리 */
    if (lv_event_get_target(e) != lv_screen_active()) {
        return;
    }
    s_last_touch = lv_tick_get();
    /* v0.9.3: 음성 메모 녹음 중이면 화면 터치 = 저장하고 멈춤 */
    if (vm_rec_active()) {
        vm_rec_stop();
        return;
    }
    if (s_listening) {
        /* v0.8.0: 말하는 중 큰 눈 화면 터치 → 답변 재생 즉시 끊기(바지-인) */
        voice_tts_abort();
        return; /* 음성 듣기 중에는 표정/모드를 바꾸지 않는다 */
    }
    if (s_mode == UI_MODE_FACE) {
        eye_react();
    } else if (s_mode == UI_MODE_ALERT || s_mode == UI_MODE_CHECK) {
        ui_set_mode(UI_MODE_CLOCK);
    }
    /* UI_MODE_CLOCK: v0.6.0 — 터치로 눈을 깨우지 않는다. "아리야" 호출 때만 큰 눈이 깨어난다. */
}

/* 시계 화면 [녹음] 버튼 — 누를 때마다 녹음 시작/중지 */
static void rec_btn_cb(lv_event_t *e)
{
    (void)e;
    s_last_touch = lv_tick_get();
    voice_record_toggle();
    ESP_LOGI(TAG, "화면 녹음 버튼 → 음성 태스크에 요청");
}

static void idle_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_note_until != 0 && (int32_t)(lv_tick_get() - s_note_until) >= 0) {
        s_note_until = 0;
        deskclock_set_note(""); /* 임시 안내 문구는 8초 뒤 지우고 기본 안내로 돌아간다 */
    }
    if (!s_listening && (s_mode == UI_MODE_FACE || s_mode == UI_MODE_ALERT || s_mode == UI_MODE_CHECK) &&
        (lv_tick_get() - s_last_touch) >= IDLE_BACK_MS) {
        ui_set_mode(UI_MODE_CLOCK);
    }
}

static lv_obj_t *make_layer(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_size(o, 480, 480);
    lv_obj_set_pos(o, 0, 0);
    return o;
}

static void alarm_strips_color(int idx)
{
    if (idx < 0 || idx >= ALARM_BLINK_N) {
        idx = 0;
    }
    s_alarm_col_idx = idx;
    const uint32_t col = s_alarm_blink_cols[idx];
    for (int i = 0; i < 4; i++) {
        if (s_alarm_bar[i] != NULL) {
            lv_obj_set_style_bg_color(s_alarm_bar[i], lv_color_hex(col), 0);
            lv_obj_set_hidden(s_alarm_bar[i], false);
        }
    }
}

/* v0.6.6: 알람 테두리 깜빡임 — 알람 울림 화면일 때만 900ms마다 테두리 막대 4개의 색을 다음 색으로 바꾼다
 *  (빨강 → 주황 → 노랑 → 초록 → 파랑 → 보라 순환, 띠 영역만 갱신) */
static void alarm_blink_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_alarm == NULL || s_mode != UI_MODE_ALARM || lv_obj_is_hidden(s_alarm)) {
        return;
    }
    alarm_strips_color((s_alarm_col_idx + 1) % ALARM_BLINK_N);
}

void ui_init(void)
{
    s_ui_inited = true;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);
    lv_obj_add_event_cb(scr, screen_pressed_cb, LV_EVENT_CLICKED, NULL);

    /* 시계 모드 레이어 (v0.4.12: 작은 눈 없이 시계만 — 침대에서도 보이게 시계를 키웠다) */
    s_clock = make_layer(scr);
    deskclock_init(s_clock);

    /* 시계 화면 오른쪽 아래 [녹음] 버튼 (v0.4.0) */
    s_rec_btn = lv_obj_create(s_clock);
    lv_obj_set_scrollable(s_rec_btn, false);
    lv_obj_set_clickable(s_rec_btn, true);
    lv_obj_set_style_radius(s_rec_btn, 14, 0);
    lv_obj_set_style_bg_color(s_rec_btn, lv_color_hex(0x2A1606), 0);
    lv_obj_set_style_bg_opa(s_rec_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_rec_btn, 1, 0);
    lv_obj_set_style_border_color(s_rec_btn, lv_color_hex(0xFF9C33), 0);
    lv_obj_set_style_pad_all(s_rec_btn, 0, 0);
    lv_obj_set_style_shadow_width(s_rec_btn, 0, 0);
    lv_obj_set_size(s_rec_btn, 64, 40);
    lv_obj_set_pos(s_rec_btn, 398, 348);
    lv_obj_add_event_cb(s_rec_btn, rec_btn_cb, LV_EVENT_CLICKED, NULL);
    {
        lv_obj_t *lbl = lv_label_create(s_rec_btn);
        lv_obj_set_style_text_font(lbl, &gonibot_font_hint16, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFC247), 0);
        lv_obj_set_clickable(lbl, false);
        lv_label_set_text(lbl, "녹음");
        lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
    }

    /* 알림 상세 레이어 (처음에는 숨김) */
    s_alert = make_layer(scr);
    lv_obj_set_hidden(s_alert, true);

    /* 시계 화면 배지 + 알림 상세 내용 */
    alerts_init(s_clock, s_alert, badge_clicked_cb);

    /* v0.6.0: 퇴근 전 마감 체크 레이어 (처음에는 숨김) — 시계 상단 '마감 미입력' 배지를 누르면 열린다 */
    s_check = make_layer(scr);
    lv_obj_set_hidden(s_check, true);
    closing_init(s_check);

    /* 큰 눈 모드 레이어 (처음에는 숨김) */
    s_face = make_layer(scr);
    eye_init(s_face);
    lv_obj_set_hidden(s_face, true);

    /* v0.6.6: 알람 울림 오버레이 (처음에는 숨김) — 탁상시계 화면 위에 화면 바깥 테두리만 굵게 깜빡인다.
     *  안쪽은 완전 투명이라 큰 시계·날짜·날씨·배지가 그대로 보이고, 화면 아무 곳이나 누르면 꺼진다.
     *  상단 상태줄·소리 크기 바(s_osd)는 이 레이어 뒤에 만들어져 그대로 위에 뜬다. */
    s_alarm = lv_obj_create(scr);
    lv_obj_set_scrollable(s_alarm, false);
    lv_obj_set_clickable(s_alarm, true);
    lv_obj_set_style_radius(s_alarm, 0, 0);
    lv_obj_set_style_bg_opa(s_alarm, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_alarm, 0, 0);
    lv_obj_set_style_pad_all(s_alarm, 0, 0);
    lv_obj_set_style_shadow_width(s_alarm, 0, 0);
    lv_obj_set_size(s_alarm, 480, 480);
    lv_obj_set_pos(s_alarm, 0, 0);
    lv_obj_add_event_cb(s_alarm, alarm_layer_cb, LV_EVENT_CLICKED, NULL);
    {
        /* 위·아래·왼·오른 테두리 막대 — 한꺼번에 480x480 전체를 다시 보내지 않고 테두리 띠만 갱신되게 나눴다 */
        static const int16_t bar_xywh[4][4] = {
            {0, 0, 480, ALARM_BORDER_W},                              /* 위 */
            {0, 480 - ALARM_BORDER_W, 480, ALARM_BORDER_W},           /* 아래 */
            {0, ALARM_BORDER_W, ALARM_BORDER_W, 480 - 2 * ALARM_BORDER_W}, /* 왼 */
            {480 - ALARM_BORDER_W, ALARM_BORDER_W, ALARM_BORDER_W, 480 - 2 * ALARM_BORDER_W}, /* 오른 */
        };
        for (int i = 0; i < 4; i++) {
            lv_obj_t *bar = lv_obj_create(s_alarm);
            lv_obj_set_scrollable(bar, false);
            lv_obj_set_clickable(bar, false);
            lv_obj_set_style_radius(bar, 0, 0);
            lv_obj_set_style_bg_color(bar, lv_color_hex(s_alarm_blink_cols[0]), 0);
            lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(bar, 0, 0);
            lv_obj_set_style_pad_all(bar, 0, 0);
            lv_obj_set_style_shadow_width(bar, 0, 0);
            lv_obj_set_size(bar, bar_xywh[i][2], bar_xywh[i][3]);
            lv_obj_set_pos(bar, bar_xywh[i][0], bar_xywh[i][1]);
            s_alarm_bar[i] = bar;
        }
        lv_timer_create(alarm_blink_timer_cb, ALARM_BLINK_MS, NULL);
    }
    lv_obj_set_hidden(s_alarm, true);

    /* 큰 눈 아래 음성 상태 문구 (v0.4.0: "듣고 있어요" 등)
     * v0.5.0: 즉석 음성 비서 답변을 여러 줄로 보여 줄 수 있게 폭 고정 + 줄바꿈 + 가운데 정렬 */
    s_listen_lbl = lv_label_create(s_face);
    lv_obj_set_style_text_font(s_listen_lbl, &gonibot_font_alert22, 0);
    lv_obj_set_style_text_color(s_listen_lbl, lv_color_hex(0xFFC247), 0);
    lv_obj_set_style_text_align(s_listen_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_clickable(s_listen_lbl, false);
    lv_obj_set_width(s_listen_lbl, LISTEN_LBL_W);
    lv_label_set_long_mode(s_listen_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(s_listen_lbl, "");
    lv_obj_align(s_listen_lbl, LV_ALIGN_BOTTOM_MID, 0, LISTEN_LBL_BOTTOM);
    lv_obj_set_hidden(s_listen_lbl, true);

    /* v0.5.0: 들은 말 — 큰 눈 위쪽 빈 띠(y 48)에 작은 회색 한 줄로 */
    s_heard_lbl = lv_label_create(s_face);
    lv_obj_set_style_text_font(s_heard_lbl, &gonibot_font_hint16, 0);
    lv_obj_set_style_text_color(s_heard_lbl, lv_color_hex(0xA0A0AA), 0);
    lv_obj_set_style_text_align(s_heard_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_clickable(s_heard_lbl, false);
    lv_obj_set_width(s_heard_lbl, LISTEN_LBL_W);
    lv_label_set_long_mode(s_heard_lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_heard_lbl, "");
    lv_obj_align(s_heard_lbl, LV_ALIGN_TOP_MID, 0, HEARD_LBL_Y);
    lv_obj_set_hidden(s_heard_lbl, true);

    /* v0.6.8: 큰 눈 화면 마이크 레벨 게이지 — 눈 이미지 아래 빈 띠에 가운데에서 양쪽으로 퍼지는 수평 바.
     *  눈 스프라이트(G_BIG): top_y 142 + h 216 = 아래 끝 y 358, 시선 이동 ±5 → 최대 363.
     *  답변 문구(alert22 line_height 27, 최대 3줄 = 81px, bottom -12) → 위 끝 y 387.
     *  그 사이 y 370~380(높이 10)·폭 240(가운데 X=240, x 120~360) — 눈·문구와 겹침 0px(각 7px 여유). */
    mic_gauge_create_center(s_face, (480 - 240) / 2, 370, 240, 10);

    /* 상단 왼쪽: Wi-Fi 상태 */
    s_lbl_link = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_link, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(0x8A8A8A), 0);
    lv_label_set_text(s_lbl_link, "...");
    lv_obj_set_pos(s_lbl_link, 16, 10);

    /* 상단 가운데: 버전 */
    s_lbl_ver = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_ver, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_ver, lv_color_hex(0x5A5A5A), 0);
    lv_label_set_text(s_lbl_ver, "v" FW_VERSION);
    lv_obj_align(s_lbl_ver, LV_ALIGN_TOP_MID, 0, 12);

    /* v0.6.6: SD카드 인식 표시 — 상단 왼쪽 Wi-Fi 상태(SETUP 포함)와 가운데 버전 사이 빈 자리에 작게.
     *  항상 보이며, SD카드가 마운트되면 파란색(#4A9EFF), 아니면 빨간색(#FF4D4F)으로 바뀐다. */
    s_lbl_sd = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_sd, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_sd, lv_color_hex(memo_store_on_sd() ? 0x4A9EFF : 0xFF4D4F), 0);
    lv_label_set_text(s_lbl_sd, "SD");
    lv_obj_set_pos(s_lbl_sd, 72, 12);

    /* 상단 오른쪽: 배터리 */
    s_lbl_bat = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_bat, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_bat, lv_color_hex(0x8A8A8A), 0);
    lv_label_set_text(s_lbl_bat, "--%");
    lv_obj_align(s_lbl_bat, LV_ALIGN_TOP_RIGHT, -16, 10);

    /* v0.6.2: 소리 크기 바(OSD) — scr의 마지막 자식이라 시계·큰 눈·알림·마감 체크 어느 모드에서도
     *  맨 위에 뜬다. 터치는 통과시키고(clickable=false), 2초 뒤 osd_timer_cb가 스스로 숨긴다. */
    s_osd = lv_obj_create(scr);
    lv_obj_set_scrollable(s_osd, false);
    lv_obj_set_clickable(s_osd, false);
    lv_obj_set_style_radius(s_osd, 26, 0);
    lv_obj_set_style_bg_color(s_osd, lv_color_hex(0x0E1116), 0);
    lv_obj_set_style_bg_opa(s_osd, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_osd, 2, 0);
    lv_obj_set_style_border_color(s_osd, lv_color_hex(0xFF9C33), 0);
    lv_obj_set_style_pad_all(s_osd, 0, 0);
    lv_obj_set_style_shadow_width(s_osd, 0, 0);
    lv_obj_set_size(s_osd, 320, 104);
    lv_obj_align(s_osd, LV_ALIGN_CENTER, 0, 0);
    {
        s_osd_lbl = lv_label_create(s_osd);
        lv_obj_set_style_text_font(s_osd_lbl, &gonibot_font_alert22, 0);
        lv_obj_set_style_text_color(s_osd_lbl, lv_color_hex(0xFFC247), 0);
        lv_obj_set_clickable(s_osd_lbl, false);
        lv_label_set_text(s_osd_lbl, "볼륨 70%");
        lv_obj_align(s_osd_lbl, LV_ALIGN_TOP_MID, 0, 16);

        s_osd_bar = lv_bar_create(s_osd);
        lv_obj_set_clickable(s_osd_bar, false);
        lv_obj_set_size(s_osd_bar, 256, 18);
        lv_obj_align(s_osd_bar, LV_ALIGN_TOP_MID, 0, 62);
        lv_bar_set_range(s_osd_bar, 0, 100);
        lv_obj_set_style_bg_color(s_osd_bar, lv_color_hex(0x2A2F36), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_osd_bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(s_osd_bar, 9, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_osd_bar, lv_color_hex(0xFF9C33), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(s_osd_bar, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_osd_bar, 9, LV_PART_INDICATOR);
        lv_bar_set_value(s_osd_bar, 70, LV_ANIM_OFF);
    }
    lv_obj_set_hidden(s_osd, true);
    s_osd_until = 0;
    lv_timer_create(osd_timer_cb, 100, NULL);

    s_last_link[0] = '\0';
    s_last_bat[0] = '\0';
    s_last_touch = lv_tick_get();

    lv_timer_create(idle_timer_cb, IDLE_TICK_MS, NULL);

    /* v0.4.2: 회전 모듈은 화면 전체 프레임을 모아서 한 번에 내보낸다.
       첫 프레임이 빈 화면으로 나가지 않도록 화면 전체를 한 번 무효화해 둔다. */
    lv_obj_invalidate(scr);

    ESP_LOGI(TAG, "화면 준비 완료 (탁상시계 모드 v%s)", FW_VERSION);
}

void ui_set_link(int state)
{
    char buf[40];
    uint32_t color;
    if (s_lbl_sd != NULL) {
        /* v0.6.6: SD카드 인식 표시 — 마운트됨 = 파랑, 안 됨 = 빨강 (항상 표시) */
        const bool on_sd = memo_store_on_sd();
        const uint32_t col = on_sd ? 0x4A9EFF : 0xFF4D4F;
        if (s_sd_lbl_on != (int8_t)(on_sd ? 1 : 0)) {
            s_sd_lbl_on = on_sd ? 1 : 0;
            lv_obj_set_style_text_color(s_lbl_sd, lv_color_hex(col), 0);
        }
    }
    switch (state) {
    case 2:
        snprintf(buf, sizeof(buf), "OK");
        color = 0x3DDC84;
        break;
    case 1:
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " ..");
        color = 0x9A9A9A;
        break;
    default:
        snprintf(buf, sizeof(buf), "SETUP");
        color = 0xFF9A2E;
        break;
    }
    if (strcmp(buf, s_last_link) == 0) {
        return;
    }
    snprintf(s_last_link, sizeof(s_last_link), "%s", buf);
    lv_label_set_text(s_lbl_link, buf);
    lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(color), 0);
}

void ui_set_battery(int percent, bool charging, bool vbus)
{
    /* v0.5.0: 충전 표시. 배터리 라벨은 lv_font_montserrat_16이라 LV_SYMBOL_CHARGE(0xF0E7 번개),
     * LV_SYMBOL_USB(0xF287) 글리프가 들어 있다(lv_font_montserrat_16.c unicode_list_1에 61671·62087 확인).
     *  - 충전 중(charging): 초록색 번개 + 잔량 (예: "⚡ 8%")
     *  - USB만 꽂힘(vbus, 충전 중은 아님): 하늘색 USB 표 + 잔량 (예: USB표 100%)
     *  - 배터리로 동작: 기존처럼 잔량별 색(15% 이하 빨강, 35% 이하 주황, 그 외 밝은 회색) */
    char buf[32];
    uint32_t color = 0x8A8A8A;
    if (charging) {
        if (percent < 0) {
            snprintf(buf, sizeof(buf), LV_SYMBOL_CHARGE " --%%");
        } else {
            snprintf(buf, sizeof(buf), LV_SYMBOL_CHARGE " %d%%", percent);
        }
        color = 0x3DDC84; /* 충전 중 = 초록 */
    } else if (vbus) {
        if (percent < 0) {
            snprintf(buf, sizeof(buf), LV_SYMBOL_USB " --%%");
        } else {
            snprintf(buf, sizeof(buf), LV_SYMBOL_USB " %d%%", percent);
        }
        color = 0x55C8FF; /* 케이블 꽂힘(충전 중 아님) = 하늘색 */
    } else if (percent < 0) {
        snprintf(buf, sizeof(buf), "--%%");
    } else {
        snprintf(buf, sizeof(buf), "%d%%", percent);
        if (percent <= 15) {
            color = 0xFF5A4A;
        } else if (percent <= 35) {
            color = 0xFFB020;
        } else {
            color = 0xC8C8C8;
        }
    }
    if (strcmp(buf, s_last_bat) == 0 && color == s_last_bat_color) {
        return;
    }
    snprintf(s_last_bat, sizeof(s_last_bat), "%s", buf);
    s_last_bat_color = color;
    lv_label_set_text(s_lbl_bat, buf);
    lv_obj_set_style_text_color(s_lbl_bat, lv_color_hex(color), 0);
}

void ui_set_ip(const char *ip)
{
    deskclock_set_link(ip, wifi_mgr_state() != WIFI_MGR_CONNECTED);
}

void ui_set_status(const status_snapshot_t *st)
{
    alerts_update(st);
    closing_update(st); /* v0.5.0: 마감 체크 화면도 같은 스냅샷으로 갱신 */
}

void ui_set_note(const char *note)
{
    deskclock_set_note(note);
}

/* ---------- 다른 태스크에서 화면 건드리기 ---------- */

bool ui_lock(uint32_t timeout_ms)
{
    /* BSP는 bool로 선언했지만 실제로는 esp_err_t(0=성공)를 돌려준다. */
    return bsp_display_lock(timeout_ms) == 0;
}

void ui_unlock(void)
{
    bsp_display_unlock();
}

typedef struct {
    int expr;
    int color;
    int theme; /* v0.9.7: 눈 테마 (>=0이면 적용) */
    int mode;
    char *note;
} ui_cmd_t;

static void cmd_apply(ui_cmd_t *c)
{
    if (c->mode >= 0) {
        ui_set_mode((ui_mode_t)c->mode);
    }
    if (c->color >= 0) {
        eye_set_color(c->color);
    }
    if (c->theme >= 0) {
        /* v0.9.7: 테마를 보여 주려면 큰 눈 모드여야 한다 */
        if (ui_get_mode() != UI_MODE_FACE) {
            ui_set_mode(UI_MODE_FACE);
        }
        eye_set_theme(c->theme);
    }
    if (c->expr >= 0) {
        /* 표정을 보여 주려면 큰 눈 모드여야 한다 */
        if (ui_get_mode() != UI_MODE_FACE) {
            ui_set_mode(UI_MODE_FACE);
        }
        eye_set_expression((eye_expr_t)c->expr, 6000);
    }
    if (c->note != NULL) {
        deskclock_set_note(c->note);
        s_note_until = (c->note[0] != '\0') ? (lv_tick_get() + 8000) : 0;
        free(c->note);
        c->note = NULL;
    }
}

/* LVGL 태스크에서 실행되는 콜백 (락을 잡을 필요 없음) */
static void cmd_async_cb(void *arg)
{
    ui_cmd_t *c = (ui_cmd_t *)arg;
    cmd_apply(c);
    free(c);
}

static bool post_cmd(int expr, int color, int mode, int theme, const char *note)
{
    ui_cmd_t *c = (ui_cmd_t *)malloc(sizeof(*c));
    if (c == NULL) {
        return false;
    }
    c->expr = expr;
    c->color = color;
    c->theme = theme;
    c->mode = mode;
    c->note = NULL;
    if (note != NULL) {
        const size_t n = strlen(note) + 1;
        c->note = (char *)malloc(n);
        if (c->note == NULL) {
            free(c);
            return false;
        }
        memcpy((void *)c->note, note, n);
    }
    /* lv_timer_create()는 내부적으로 락을 잡지 않으므로 LVGL 태스크와 겹치지 않게 감싼다 */
    lv_lock();
    const lv_result_t r = lv_async_call(cmd_async_cb, c);
    lv_unlock();
    if (r != LV_RESULT_OK) {
        free(c->note);
        free(c);
        return false;
    }
    ESP_LOGI(TAG, "화면 명령을 LVGL 태스크로 넘김 (expr=%d color=%d mode=%d)", expr, color, mode);
    return true;
}

bool ui_apply_face(int expr, int color)
{
    /* 큰 눈 모드에서만 표정이 보이므로 필요하면 모드도 함께 바꾼다 */
    const int mode = (expr >= 0) ? (int)UI_MODE_FACE : -1;

    if (ui_lock(500)) {
        ui_cmd_t c = {.expr = expr, .color = color, .theme = -1, .mode = mode, .note = NULL};
        cmd_apply(&c); /* 스프라이트를 지금 바로 다시 그리고 invalidate까지 한다 */
        ui_unlock();
        return true;
    }
    ESP_LOGW(TAG, "LVGL 락 500ms 시간 초과 → lv_async_call로 예약");
    return post_cmd(expr, color, mode, -1, NULL);
}

bool ui_apply_mode(int mode)
{
    if (ui_lock(500)) {
        ui_set_mode((ui_mode_t)mode);
        ui_unlock();
        return true;
    }
    ESP_LOGW(TAG, "LVGL 락 500ms 시간 초과 → lv_async_call로 예약");
    return post_cmd(-1, -1, mode, -1, NULL);
}

/* v0.9.7: 눈 테마 3종(EMO·미니·오렌지) 적용 — 큰 눈 모드로 전환해 바로 보여 준다. NVS 저장 포함. */
bool ui_apply_eye_theme(int theme)
{
    if (theme < 0 || theme >= eye_theme_count()) {
        return false;
    }
    if (ui_lock(500)) {
        ui_cmd_t c = {.expr = -1, .color = -1, .theme = theme, .mode = -1, .note = NULL};
        cmd_apply(&c);
        ui_unlock();
        return true;
    }
    ESP_LOGW(TAG, "LVGL 락 500ms 시간 초과 → lv_async_call로 예약");
    return post_cmd(-1, -1, -1, theme, NULL);
}

/* ---------- v0.6.3: PWR 버튼 짧은 누름 → 탁상시계로 즉시 복귀 ---------- */

/* 시계가 아닌 화면이거나 음성 상태 문구가 떠 있으면 정리하고 시계 모드로 돌린다.
 * s_listen_seq를 올려 예약된 ui_voice_listen_done 복귀 타이머가 나중에 돌지 않게 한다. */
static bool return_to_clock_apply(void)
{
    if (s_mode == UI_MODE_CLOCK && !s_listening) {
        return false;
    }
    s_listening = false;
    s_listen_seq++; /* 예약된 listen_done 타이머 무효화 */
    if (s_listen_lbl != NULL) {
        lv_obj_set_hidden(s_listen_lbl, true);
    }
    if (s_heard_lbl != NULL) {
        lv_obj_set_hidden(s_heard_lbl, true);
    }
    if (s_mode != UI_MODE_CLOCK) {
        ui_set_mode(UI_MODE_CLOCK);
    } else {
        s_last_touch = lv_tick_get();
    }
    return true;
}

static void clock_async_cb(void *arg)
{
    (void)arg;
    return_to_clock_apply();
}

bool ui_return_to_clock(void)
{
    if (ui_lock(200)) {
        const bool changed = return_to_clock_apply();
        ui_unlock();
        return changed;
    }
    /* 락을 못 잡았으면 LVGL 태스크에 넘긴다 */
    ESP_LOGW(TAG, "시계 복귀: LVGL 락 200ms 시간 초과 → lv_async_call로 예약");
    lv_lock();
    const lv_result_t r = lv_async_call(clock_async_cb, NULL);
    lv_unlock();
    return r == LV_RESULT_OK;
}

static void redraw_async_cb(void *arg)
{
    (void)arg;
    lv_obj_invalidate(lv_screen_active());
}

bool ui_redraw_all(void)
{
    if (ui_lock(500)) {
        lv_obj_invalidate(lv_screen_active());
        ui_unlock();
        return true;
    }
    lv_lock();
    const lv_result_t r = lv_async_call(redraw_async_cb, NULL);
    lv_unlock();
    return r == LV_RESULT_OK;
}

void ui_post_note(const char *note)
{
    const char *n = (note == NULL) ? "" : note;
    if (ui_lock(100)) {
        deskclock_set_note(n);
        s_note_until = (n[0] != '\0') ? (lv_tick_get() + 8000) : 0;
        ui_unlock();
        return;
    }
    if (!post_cmd(-1, -1, -1, -1, n)) {
        ESP_LOGW(TAG, "화면 안내 문구 예약 실패");
    }
}

/* ---------- v0.6.2: 소리 크기 바(OSD) ---------- */

static void osd_apply(int vol)
{
    if (s_osd == NULL || s_osd_lbl == NULL || s_osd_bar == NULL) {
        return;
    }
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    lv_label_set_text_fmt(s_osd_lbl, "볼륨 %d%%", vol);
    lv_bar_set_value(s_osd_bar, vol, LV_ANIM_OFF);
    lv_obj_set_hidden(s_osd, false);
    lv_obj_move_foreground(s_osd); /* 어떤 레이어가 위에 있어도 맨 위에 */
    s_osd_until = lv_tick_get() + VOLUME_OSD_MS;
    ESP_LOGI(TAG, "소리 크기 바: 볼륨 %d%%", vol);
}

static void osd_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_osd != NULL && s_osd_until != 0 && (int32_t)(lv_tick_get() - s_osd_until) >= 0) {
        s_osd_until = 0;
        lv_obj_set_hidden(s_osd, true);
    }
}

static void osd_async_cb(void *arg)
{
    osd_apply((int)(intptr_t)arg);
}

bool ui_show_volume_osd(int vol)
{
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    if (ui_lock(200)) {
        osd_apply(vol);
        ui_unlock();
        return true;
    }
    /* LVGL 락을 못 잡았으면 LVGL 태스크에 넘긴다 */
    lv_lock();
    const lv_result_t r = lv_async_call(osd_async_cb, (void *)(intptr_t)vol);
    lv_unlock();
    return r == LV_RESULT_OK;
}

/* ---------- 음성 상태 표시 (v0.4.0) ---------- */

static void ui_voice_listen_apply(bool on, const char *label)
{
    s_listening = on;
    if (on) {
        s_listen_seq++;
        /* v0.4.8: "아리야"로 깨어나면 바로 큰 눈 얼굴 모드로 전환 (눈이 작은 시계 화면이면 깨어난다) */
        if (s_mode != UI_MODE_FACE) {
            ui_set_mode(UI_MODE_FACE);
        } else {
            s_last_touch = lv_tick_get();
        }
        eye_set_expression(EYE_EXPR_SURPRISED, 15000);
        if (s_heard_lbl != NULL) {
            lv_obj_set_hidden(s_heard_lbl, true);
        }
        if (label != NULL && label[0] != '\0' && s_listen_lbl != NULL) {
            lv_label_set_text(s_listen_lbl, label);
            lv_obj_align(s_listen_lbl, LV_ALIGN_BOTTOM_MID, 0, LISTEN_LBL_BOTTOM);
            lv_obj_set_hidden(s_listen_lbl, false);
            lv_obj_move_foreground(s_listen_lbl);
        } else if (s_listen_lbl != NULL) {
            lv_obj_set_hidden(s_listen_lbl, true);
        }
    } else {
        if (s_listen_lbl != NULL) {
            lv_obj_set_hidden(s_listen_lbl, true);
        }
        if (s_heard_lbl != NULL) {
            lv_obj_set_hidden(s_heard_lbl, true);
        }
        if (s_mode == UI_MODE_FACE) {
            eye_set_expression(EYE_EXPR_HAPPY, 2500);
        }
        s_last_touch = lv_tick_get();
    }
}

/* 락을 못 잡았을 때 LVGL 태스크에서 실행 */
typedef struct {
    bool on;
    char *label;
} ui_listen_cmd_t;

static void listen_async_cb(void *arg)
{
    ui_listen_cmd_t *c = (ui_listen_cmd_t *)arg;
    ui_voice_listen_apply(c->on, c->label);
    free(c->label);
    free(c);
}

static bool ui_voice_listen_post(bool on, const char *label)
{
    ui_listen_cmd_t *c = (ui_listen_cmd_t *)malloc(sizeof(*c));
    if (c == NULL) {
        return false;
    }
    memset(c, 0, sizeof(*c));
    c->on = on;
    if (label != NULL) {
        const size_t n = strlen(label) + 1;
        c->label = (char *)malloc(n);
        if (c->label == NULL) {
            free(c);
            return false;
        }
        memcpy(c->label, label, n);
    }
    lv_lock();
    const lv_result_t r = lv_async_call(listen_async_cb, c);
    lv_unlock();
    if (r != LV_RESULT_OK) {
        free(c->label);
        free(c);
        return false;
    }
    return true;
}

bool ui_voice_listen(bool on, const char *label)
{
    if (ui_lock(500)) {
        ui_voice_listen_apply(on, label);
        ui_unlock();
        return true;
    }
    /* 락을 500ms 안에 못 잡아도 화면은 반드시 바뀌어야 한다 (v0.4.8: 무반응 방지) */
    ESP_LOGW(TAG, "음성 상태 표시: LVGL 락 시간 초과 → lv_async_call로 예약");
    return ui_voice_listen_post(on, label);
}

/* ---------- 음성 처리 끝 → 결과 문구 → 탁상시계 복귀 (v0.4.8) ---------- */

static void listen_done_timer_cb(lv_timer_t *t)
{
    /* user_data = 예약할 때의 듣기 세션 번호+1. 그 사이 "아리야"로 새로 듣기 시작했으면 복귀를 취소한다. */
    const uint32_t seq = (uint32_t)(uintptr_t)lv_timer_get_user_data(t);
    lv_timer_delete(t);
    if (seq != 0 && seq != s_listen_seq + 1) {
        return;
    }
    s_listening = false;
    if (s_listen_lbl != NULL) {
        lv_obj_set_hidden(s_listen_lbl, true);
    }
    if (s_heard_lbl != NULL) {
        lv_obj_set_hidden(s_heard_lbl, true);
    }
    if (s_mode == UI_MODE_FACE) {
        ui_set_mode(UI_MODE_CLOCK);
    }
}

static void ui_voice_listen_done_apply(const char *label, uint32_t hold_ms)
{
    s_listening = true; /* 유휴 10초 복귀 타이머가 먼저 돌지 않게 */
    s_listen_seq++;      /* 이전 복귀 예약을 무효로 */
    if (s_heard_lbl != NULL) {
        lv_obj_set_hidden(s_heard_lbl, true);
    }
    if (label != NULL && label[0] != '\0' && s_listen_lbl != NULL) {
        lv_label_set_text(s_listen_lbl, label);
        lv_obj_align(s_listen_lbl, LV_ALIGN_BOTTOM_MID, 0, LISTEN_LBL_BOTTOM);
        lv_obj_set_hidden(s_listen_lbl, false);
        lv_obj_move_foreground(s_listen_lbl);
    }
    if (s_mode == UI_MODE_FACE) {
        eye_set_expression(EYE_EXPR_HAPPY, 1600);
    }
    lv_timer_t *t = lv_timer_create(listen_done_timer_cb, (hold_ms > 0) ? hold_ms : 1,
                                    (void *)(uintptr_t)(s_listen_seq + 1));
    if (t != NULL) {
        lv_timer_set_repeat_count(t, 1);
    } else {
        s_listening = false;
        if (s_mode == UI_MODE_FACE) {
            ui_set_mode(UI_MODE_CLOCK);
        }
    }
}

typedef struct {
    char *label;
    uint32_t hold_ms;
} ui_done_cmd_t;

static void done_async_cb(void *arg)
{
    ui_done_cmd_t *c = (ui_done_cmd_t *)arg;
    ui_voice_listen_done_apply(c->label, c->hold_ms);
    free(c->label);
    free(c);
}

bool ui_voice_listen_done(const char *label, uint32_t hold_ms)
{
    if (ui_lock(500)) {
        ui_voice_listen_done_apply(label, hold_ms);
        ui_unlock();
        return true;
    }
    ESP_LOGW(TAG, "음성 복귀 예약: LVGL 락 시간 초과 → lv_async_call로 예약");
    ui_done_cmd_t *c = (ui_done_cmd_t *)malloc(sizeof(*c));
    if (c == NULL) {
        return false;
    }
    memset(c, 0, sizeof(*c));
    c->hold_ms = hold_ms;
    if (label != NULL) {
        const size_t n = strlen(label) + 1;
        c->label = (char *)malloc(n);
        if (c->label == NULL) {
            free(c);
            return false;
        }
        memcpy(c->label, label, n);
    }
    lv_lock();
    const lv_result_t r = lv_async_call(done_async_cb, c);
    lv_unlock();
    if (r != LV_RESULT_OK) {
        free(c->label);
        free(c);
        return false;
    }
    return true;
}

/* ---------- v0.5.0: 즉석 음성 비서 — 들은 말 + 답변 요약 표시 ---------- */

/* UTF-8 글자를 반 토막 내지 않고 max_chars글자까지만 dst에 복사한다.
 * 잘렸고 ellipsis=true면 끝에 "..."를 붙인다. */
static void copy_utf8_chars(char *dst, size_t cap, const char *src, int max_chars, bool ellipsis)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    dst[0] = '\0';
    if (src == NULL) {
        return;
    }
    size_t o = 0;
    int chars = 0;
    bool cut = false;
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0'; p++) {
        const bool lead = ((*p) & 0xC0) != 0x80;
        if (lead) {
            if (chars >= max_chars) {
                cut = true;
                break;
            }
            chars++;
        }
        if (o + 1 >= cap - 3) {
            cut = true;
            break;
        }
        dst[o++] = (char)*p;
    }
    if (cut && ellipsis && o + 3 < cap) {
        dst[o++] = '.';
        dst[o++] = '.';
        dst[o++] = '.';
    }
    dst[o] = '\0';
}

static void ui_voice_qa_apply(const char *heard, const char *answer, uint32_t hold_ms)
{
    s_listening = true;
    s_listen_seq++;
    if (s_mode != UI_MODE_FACE) {
        ui_set_mode(UI_MODE_FACE);
    } else {
        s_last_touch = lv_tick_get();
    }
    if (s_heard_lbl != NULL) {
        if (heard != NULL && heard[0] != '\0') {
            char hb[200];
            static const char pre[] = "들은 말: ";
            const size_t plen = sizeof(pre) - 1;
            memcpy(hb, pre, plen);
            copy_utf8_chars(hb + plen, sizeof(hb) - plen, heard, 60, false);
            lv_label_set_text(s_heard_lbl, hb);
            lv_obj_set_hidden(s_heard_lbl, false);
            lv_obj_move_foreground(s_heard_lbl);
        } else {
            lv_obj_set_hidden(s_heard_lbl, true);
        }
    }
    if (s_listen_lbl != NULL) {
        if (answer != NULL && answer[0] != '\0') {
            char ab[220];
            /* 22px 글씨로 폭 456px → 한 줄 약 20자, 최대 3줄(60자)까지 보여 준다 */
            copy_utf8_chars(ab, sizeof(ab), answer, 60, true);
            lv_label_set_text(s_listen_lbl, ab);
            lv_obj_align(s_listen_lbl, LV_ALIGN_BOTTOM_MID, 0, LISTEN_LBL_BOTTOM);
            lv_obj_set_hidden(s_listen_lbl, false);
            lv_obj_move_foreground(s_listen_lbl);
        } else {
            lv_obj_set_hidden(s_listen_lbl, true);
        }
    }
    if (s_mode == UI_MODE_FACE) {
        eye_set_expression(EYE_EXPR_HAPPY, 1600);
    }
    lv_timer_t *t = lv_timer_create(listen_done_timer_cb, (hold_ms > 0) ? hold_ms : 1,
                                    (void *)(uintptr_t)(s_listen_seq + 1));
    if (t != NULL) {
        lv_timer_set_repeat_count(t, 1);
    } else {
        s_listening = false;
        if (s_mode == UI_MODE_FACE) {
            ui_set_mode(UI_MODE_CLOCK);
        }
    }
}

typedef struct {
    char *heard;
    char *answer;
    uint32_t hold_ms;
} ui_qa_cmd_t;
static char *dup_str(const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    const size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p != NULL) {
        memcpy(p, s, n);
    }
    return p;
}

static void qa_async_cb(void *arg)
{
    ui_qa_cmd_t *c = (ui_qa_cmd_t *)arg;
    ui_voice_qa_apply(c->heard, c->answer, c->hold_ms);
    free(c->heard);
    free(c->answer);
    free(c);
}

bool ui_voice_qa(const char *heard, const char *answer, uint32_t hold_ms)
{
    if (ui_lock(500)) {
        ui_voice_qa_apply(heard, answer, hold_ms);
        ui_unlock();
        return true;
    }
    ESP_LOGW(TAG, "음성 답변 표시: LVGL 락 시간 초과 → lv_async_call로 예약");
    ui_qa_cmd_t *c = (ui_qa_cmd_t *)malloc(sizeof(*c));
    if (c == NULL) {
        return false;
    }
    memset(c, 0, sizeof(*c));
    c->hold_ms = hold_ms;
    c->heard = dup_str(heard);
    c->answer = dup_str(answer);
    if ((heard != NULL && c->heard == NULL) || (answer != NULL && c->answer == NULL)) {
        free(c->heard);
        free(c->answer);
        free(c);
        return false;
    }
    lv_lock();
    const lv_result_t r = lv_async_call(qa_async_cb, c);
    lv_unlock();
    if (r != LV_RESULT_OK) {
        free(c->heard);
        free(c->answer);
        free(c);
        return false;
    }
    return true;
}

/* ---------- v0.6.5: 알람 울림 화면 ---------- */

static void ui_alarm_apply(const char *hhmm, const char *desc)
{
    (void)hhmm;
    (void)desc;
    if (s_alarm == NULL) {
        return;
    }
    /* 예약된 음성 복귀 타이머를 무효화하고 큰 눈 상태 문구를 숨긴다 */
    s_listening = false;
    s_listen_seq++;
    if (s_listen_lbl != NULL) {
        lv_obj_set_hidden(s_listen_lbl, true);
    }
    if (s_heard_lbl != NULL) {
        lv_obj_set_hidden(s_heard_lbl, true);
    }
    ui_set_mode(UI_MODE_ALARM);
    lv_obj_move_foreground(s_alarm);
    /* 테두리 색 순환을 처음(빨강)부터 다시 시작한다 */
    alarm_strips_color(0);
    lv_obj_move_foreground(s_alarm);
    s_last_touch = lv_tick_get();
}

typedef struct {
    char hhmm[16];
    char desc[80];
} ui_alarm_cmd_t;

static void alarm_async_cb(void *arg)
{
    ui_alarm_cmd_t *c = (ui_alarm_cmd_t *)arg;
    ui_alarm_apply(c->hhmm, c->desc);
    free(c);
}

bool ui_show_alarm(const char *hhmm, const char *desc)
{
    if (ui_lock(300)) {
        ui_alarm_apply(hhmm, desc);
        ui_unlock();
        return true;
    }
    ui_alarm_cmd_t *c = (ui_alarm_cmd_t *)calloc(1, sizeof(*c));
    if (c == NULL) {
        return false;
    }
    snprintf(c->hhmm, sizeof(c->hhmm), "%s", (hhmm != NULL) ? hhmm : "");
    snprintf(c->desc, sizeof(c->desc), "%s", (desc != NULL) ? desc : "");
    lv_lock();
    const lv_result_t r = lv_async_call(alarm_async_cb, c);
    lv_unlock();
    if (r != LV_RESULT_OK) {
        free(c);
        return false;
    }
    return true;
}


/* ---------- v0.6.6: 대기화면 커스텀 배경 ---------- */

/* LVGL 락을 잡은 상태에서 부른다. buf가 NULL이면 배경을 지우고 기존 검은 화면으로 되돌린다. */
static void wallpaper_apply_locked(uint8_t *buf)
{
    if (s_wall != NULL) {
        lv_image_cache_drop(&s_wall_dsc);
        lv_obj_delete(s_wall);
        s_wall = NULL;
    }
    if (s_wall_dim != NULL) {
        lv_obj_delete(s_wall_dim);
        s_wall_dim = NULL;
    }
    uint8_t *old = s_wall_buf;
    s_wall_buf = buf;
    if (buf != NULL && s_clock != NULL) {
        memset(&s_wall_dsc, 0, sizeof(s_wall_dsc));
        s_wall_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_wall_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_wall_dsc.header.w = SD_BG_W;
        s_wall_dsc.header.h = SD_BG_H;
        s_wall_dsc.header.stride = SD_BG_W * 2;
        s_wall_dsc.data_size = SD_BG_BYTES;
        s_wall_dsc.data = buf;

        s_wall = lv_image_create(s_clock);
        lv_obj_set_pos(s_wall, 0, 0);
        lv_obj_set_size(s_wall, SD_BG_W, SD_BG_H);
        lv_image_set_src(s_wall, &s_wall_dsc);
        lv_obj_move_to_index(s_wall, 0);

        /* 어두운 막(검정 60%) — 큰 시계·날짜·날씨가 배경 위에서도 잘 보이게 */
        s_wall_dim = lv_obj_create(s_clock);
        lv_obj_set_scrollable(s_wall_dim, false);
        lv_obj_set_clickable(s_wall_dim, false);
        lv_obj_set_style_radius(s_wall_dim, 0, 0);
        lv_obj_set_style_border_width(s_wall_dim, 0, 0);
        lv_obj_set_style_pad_all(s_wall_dim, 0, 0);
        lv_obj_set_style_shadow_width(s_wall_dim, 0, 0);
        lv_obj_set_style_bg_color(s_wall_dim, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(s_wall_dim, LV_OPA_60, 0);
        lv_obj_set_size(s_wall_dim, SD_BG_W, SD_BG_H);
        lv_obj_set_pos(s_wall_dim, 0, 0);
        lv_obj_move_to_index(s_wall_dim, 1);
    }
    if (old != NULL) {
        heap_caps_free(old);
    }
    if (s_clock != NULL) {
        lv_obj_invalidate(s_clock);
    }
}

typedef struct {
    uint8_t *buf;
} wall_async_t;

static void wallpaper_async_cb(void *arg)
{
    wall_async_t *w = (wall_async_t *)arg;
    wallpaper_apply_locked(w->buf);
    free(w);
}

/* SD카드의 배경 설정(NVS "bg_on")과 파일을 보고 탁상시계 배경을 다시 적용한다.
 * 파일 읽기(460KB)는 LVGL 락 밖에서 하고, 화면 반영만 락 안에서 한다. 다른 태스크(웹)에서 불러도 안전. */
bool ui_wallpaper_refresh(void)
{
    const bool want = sd_bg_on_get() && sd_bg_exists();
    uint8_t *buf = NULL;
    if (want) {
        buf = (uint8_t *)heap_caps_malloc(SD_BG_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf == NULL) {
            ESP_LOGW(TAG, "배경 이미지 버퍼 할당 실패 (%uKB)", (unsigned)(SD_BG_BYTES / 1024));
            return false;
        }
        FILE *fp = fopen(SD_BG_FILE, "rb");
        const size_t r = (fp != NULL) ? fread(buf, 1, SD_BG_BYTES, fp) : 0;
        if (fp != NULL) {
            fclose(fp);
        }
        if (r != SD_BG_BYTES) {
            ESP_LOGW(TAG, "배경 이미지 읽기 실패 (%u/%u바이트)", (unsigned)r, (unsigned)SD_BG_BYTES);
            heap_caps_free(buf);
            buf = NULL;
        }
    }
    if (ui_lock(500)) {
        wallpaper_apply_locked(buf);
        ui_unlock();
        ESP_LOGI(TAG, "탁상시계 배경 %s", (buf != NULL) ? "적용" : "기본 검정");
        return true;
    }
    wall_async_t *w = (wall_async_t *)malloc(sizeof(*w));
    if (w == NULL) {
        if (buf != NULL) {
            heap_caps_free(buf);
        }
        return false;
    }
    w->buf = buf;
    lv_lock();
    const lv_result_t r = lv_async_call(wallpaper_async_cb, w);
    lv_unlock();
    if (r != LV_RESULT_OK) {
        free(w);
        if (buf != NULL) {
            heap_caps_free(buf);
        }
        return false;
    }
    return true;
}

/* ---------- v0.9.7: 자동 야간 밝기 낮춤 (밤 23:00 ~ 아침 07:00, 기본 ON) ----------
 *  "자동 야간모드 없어 새벽에 깜깜하니까 눈부셔" 요청.
 *  - 시각 동기화(timesync_synced: SNTP/HTTP Date)가 된 뒤에만 동작한다. 미동기화면 낮 밝기 100% 유지.
 *  - 야간에는 백라이트를 18%(15~20% 범위)로 낮춘다. 0%는 절대 쓰지 않는다(어두운 방에서도 시계·눈이 또렷이 보임).
 *  - 오전 7시가 되면 100%로 자동 복귀. 설정은 NVS "night_mode" (없으면 ON).
 *  - 밝기는 BSP의 bsp_display_brightness_set()(CO5300 0x51 명령)을 그대로 쓴다. */
/* ==== NIGHT_PURE_BEGIN ==== */
#define NIGHT_START_HOUR 23  /* 밤 11시부터 */
#define NIGHT_END_HOUR   7   /* 아침 7시까지 */
#define NIGHT_BRIGHT_PCT 18  /* 야간 백라이트 % — 15~20%, 0% 금지 */
#define DAY_BRIGHT_PCT   100 /* 평소(낮) 백라이트 % */

/* KST 시(hour)가 야간 시간대인지 */
static bool night_hour_is_night(int hour)
{
    return (hour >= NIGHT_START_HOUR) || (hour < NIGHT_END_HOUR);
}

/* 설정 ON·시각 동기화·현재 시에 따른 목표 백라이트 % (미동기화·OFF면 항상 낮 밝기) */
static int night_target_brightness(bool enabled, bool synced, int hour)
{
    if (enabled && synced && night_hour_is_night(hour)) {
        return NIGHT_BRIGHT_PCT;
    }
    return DAY_BRIGHT_PCT;
}
/* ==== NIGHT_PURE_END ==== */

static bool s_night_mode = true;
static bool s_night_loaded = false;
static bool s_night_active = false;
static int s_night_bright = -1; /* 마지막으로 적용한 밝기 % (-1 = 아직 없음) */

static void night_mode_load(void)
{
    if (s_night_loaded) {
        return;
    }
    s_night_loaded = true;
    s_night_mode = true; /* 기본 ON */
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 1;
        if (nvs_get_u8(h, NVS_KEY_NIGHT_MODE, &v) == ESP_OK) {
            s_night_mode = (v != 0);
        }
        nvs_close(h);
    }
}

bool ui_night_mode_get(void)
{
    night_mode_load();
    return s_night_mode;
}

bool ui_night_active(void)
{
    return s_night_active;
}

int ui_night_brightness(void)
{
    return (s_night_bright >= 0) ? s_night_bright : DAY_BRIGHT_PCT;
}

void ui_night_mode_tick(void)
{
    if (!s_ui_inited) {
        return;
    }
    const bool enabled = ui_night_mode_get();
    const bool synced = timesync_synced();
    int hour = 12;
    if (synced) {
        struct tm kt;
        memset(&kt, 0, sizeof(kt));
        timesync_kst_tm(&kt);
        hour = kt.tm_hour;
    }
    const int target = night_target_brightness(enabled, synced, hour);
    const bool night = (target == NIGHT_BRIGHT_PCT);
    if (target != s_night_bright) {
        if (bsp_display_brightness_set(target) == ESP_OK) {
            const int prev = s_night_bright;
            s_night_bright = target;
            s_night_active = night;
            if (prev != -1 || night) {
                ESP_LOGI(TAG, "자동 야간모드: 백라이트 %d%% → %d%% (%s, 설정 %s, 시각동기화 %s)", prev < 0 ? 100 : prev,
                         target, night ? "야간 23:00~07:00" : "낮", enabled ? "ON" : "OFF", synced ? "됨" : "안됨");
                if (night) {
                    sd_log("UI", "자동 야간모드: 백라이트 18%%로 낮춤 (23:00~07:00)");
                }
            }
        } else {
            ESP_LOGW(TAG, "백라이트 밝기 %d%% 적용 실패", target);
        }
    } else {
        s_night_active = night;
    }
}

bool ui_night_mode_set(bool on)
{
    night_mode_load();
    s_night_mode = on;
    nvs_handle_t h;
    bool saved = false;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        esp_err_t e = nvs_set_u8(h, NVS_KEY_NIGHT_MODE, on ? 1 : 0);
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
        saved = (e == ESP_OK);
    }
    if (!saved) {
        ESP_LOGW(TAG, "자동 야간모드 설정을 NVS에 저장하지 못했습니다");
    }
    s_night_bright = -1; /* 다음 틱에서 바로 다시 적용 */
    ui_night_mode_tick();
    ESP_LOGI(TAG, "자동 야간모드 %s", on ? "ON" : "OFF");
    return saved;
}
