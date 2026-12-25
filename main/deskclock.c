/*
 * 고니봇 v2.0.0 탁상시계 화면 (사용자가 고른 3안 — v0.4.12 초대형 184px 시계 그대로)
 *
 *   상단 상태줄: OK / v2.0.0 / 배터리 %      (ui.c가 그림, y 10~30)
 *   그 아래     : 14칸 모션 반응 바           (y 80~89 · v0.9 KITT 스캐너 자리 → Wi-Fi CSI 움직임 바)
 *   중앙        : 초대형 디지털 시계 HH:MM (KST, 184px 글리프 잉크 y 103~244)
 *   그 아래     : 12월 24일 목요일             (y 294~316)
 *   그 아래     : 공릉동 3°C · 흐림            (y 361~388)
 *   맨 아래     : 안내(임시 문구/수면 요약) ↔ 접속 IP (y 436~456)
 *
 * v2.0.0: ① 음성 게이지(mic_gauge)·KITT 애니메이션·호출어 안내·알람 안내를 제거하고
 *            그 자리를 Wi-Fi CSI 모션 반응 바로 바꿨다 (움직임 0~100 → 14칸).
 *         ② 하단 안내는 임시 문구(수면 요약 등)가 없으면 http://<IP> 를 그대로 보여 준다.
 * 좌표는 480x480 AMOLED 배치 그대로다.
 */
#include "deskclock.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "lvgl.h"

#include "app_config.h"
#include "fonts/gonibot_fonts.h"
#include "timesync.h"
#include "weather.h"

static const char *TAG = "clock";

#define Y_CLOCK   58
#define Y_DATE    290
#define Y_WEATHER 361
#define Y_HINT    (-24)

#define WEATHER_W  370
#define WEATHER_DX (-55)

#define COLOR_CLOCK   0xF2E2B0
#define COLOR_DATE    0xD8D8DE
#define COLOR_WEATHER 0xAFC8E8
#define COLOR_HINT    0x6E6E78

/* 14칸 모션 반응 바 — 예전 KITT 스캐너 자리(y 80~89, x 33~447, 14칸 × 24px · 간격 6px) */
#define MOT_X        33
#define MOT_Y        80
#define MOT_W        414
#define MOT_H        10
#define MOT_SEG_N    14
#define MOT_SEG_W    24
#define MOT_SEG_H    8
#define MOT_SEG_GAP  6
#define MOT_COL_OFF  0x1C2029
#define MOT_COL_LOW  0x2DD4BF /* 1차 구간 (움직임 적음) */
#define MOT_COL_MID  0xFFB020 /* 35~69 */
#define MOT_COL_HI   0xFF5A5F /* 70+ */

static lv_obj_t *s_lbl_clock;
static lv_obj_t *s_lbl_date;
static lv_obj_t *s_lbl_weather;
static lv_obj_t *s_lbl_hint;

static lv_obj_t *s_mot_bar;
static lv_obj_t *s_mot_seg[MOT_SEG_N];
static uint32_t s_mot_col[MOT_SEG_N];
static int s_mot_score = -1;
static bool s_mot_active = false;

static char s_last_clock[8];
static char s_last_date[40];
static char s_last_weather[48];
static char s_last_hint[64];

static char s_note[64];
static char s_ip[20];
static bool s_setup = false;

static const char *const s_weekday_kr[7] = {"일", "월", "화", "수", "목", "금", "토"};

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_style_text_letter_space(lbl, 0, 0);
    lv_obj_set_clickable(lbl, false);
    return lbl;
}

static uint32_t mot_seg_color(int idx, int score, bool active)
{
    /* 켜진 칸 수: score 0~100 → 0~14칸 (움직임이 있으면 최소 1칸) */
    int lit = (score * MOT_SEG_N + 50) / 100;
    if (active && lit < 1) {
        lit = 1;
    }
    if (lit > MOT_SEG_N) {
        lit = MOT_SEG_N;
    }
    if (idx >= lit) {
        return MOT_COL_OFF;
    }
    /* 칸 위치(전체 대비 %)로 색 구분 — 바 오른쪽은 강한 움직임 구간 */
    const int pct = (idx + 1) * 100 / MOT_SEG_N;
    if (pct > 70) {
        return MOT_COL_HI;
    }
    if (pct > 35) {
        return MOT_COL_MID;
    }
    return MOT_COL_LOW;
}

void deskclock_set_motion(int score, bool active)
{
    if (s_mot_bar == NULL) {
        return;
    }
    if (score < 0) {
        score = 0;
    }
    if (score > 100) {
        score = 100;
    }
    if (score == s_mot_score && active == s_mot_active) {
        return;
    }
    s_mot_score = score;
    s_mot_active = active;
    bool changed = false;
    for (int i = 0; i < MOT_SEG_N; i++) {
        const uint32_t col = mot_seg_color(i, score, active);
        if (col != s_mot_col[i]) {
            s_mot_col[i] = col;
            lv_obj_set_style_bg_color(s_mot_seg[i], lv_color_hex(col), 0);
            changed = true;
        }
    }
    if (changed) {
        lv_obj_invalidate(s_mot_bar);
    }
}

void deskclock_init(lv_obj_t *parent)
{
    s_lbl_clock = make_label(parent, &gonibot_font_clock184, COLOR_CLOCK);
    lv_label_set_text(s_lbl_clock, "--:--");
    lv_obj_align(s_lbl_clock, LV_ALIGN_TOP_MID, 0, Y_CLOCK);

    s_lbl_date = make_label(parent, &gonibot_font_date24, COLOR_DATE);
    lv_label_set_text(s_lbl_date, "");
    lv_obj_align(s_lbl_date, LV_ALIGN_TOP_MID, 0, Y_DATE);

    s_lbl_weather = make_label(parent, &gonibot_font_weather22, COLOR_WEATHER);
    lv_label_set_text(s_lbl_weather, "");
    lv_label_set_long_mode(s_lbl_weather, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_lbl_weather, WEATHER_W);
    lv_obj_align(s_lbl_weather, LV_ALIGN_TOP_MID, WEATHER_DX, Y_WEATHER);

    s_lbl_hint = make_label(parent, &gonibot_font_hint16, COLOR_HINT);
    lv_label_set_text(s_lbl_hint, "");
    lv_obj_align(s_lbl_hint, LV_ALIGN_BOTTOM_MID, 0, Y_HINT);

    /* v2.0.0: 14칸 모션 반응 바 (예전 KITT 스캐너 자리) */
    s_mot_bar = lv_obj_create(parent);
    lv_obj_set_scrollable(s_mot_bar, false);
    lv_obj_set_clickable(s_mot_bar, false);
    lv_obj_set_style_radius(s_mot_bar, MOT_H / 2, 0);
    lv_obj_set_style_bg_color(s_mot_bar, lv_color_hex(MOT_COL_OFF), 0);
    lv_obj_set_style_bg_opa(s_mot_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_mot_bar, 0, 0);
    lv_obj_set_style_pad_all(s_mot_bar, 0, 0);
    lv_obj_set_style_shadow_width(s_mot_bar, 0, 0);
    lv_obj_set_size(s_mot_bar, MOT_W, MOT_H);
    lv_obj_set_pos(s_mot_bar, MOT_X, MOT_Y);
    for (int i = 0; i < MOT_SEG_N; i++) {
        lv_obj_t *seg = lv_obj_create(s_mot_bar);
        lv_obj_set_scrollable(seg, false);
        lv_obj_set_clickable(seg, false);
        lv_obj_set_style_radius(seg, 4, 0);
        lv_obj_set_style_bg_color(seg, lv_color_hex(MOT_COL_OFF), 0);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(seg, 0, 0);
        lv_obj_set_style_pad_all(seg, 0, 0);
        lv_obj_set_style_shadow_width(seg, 0, 0);
        lv_obj_set_size(seg, MOT_SEG_W, MOT_SEG_H);
        lv_obj_set_pos(seg, i * (MOT_SEG_W + MOT_SEG_GAP), 1);
        s_mot_seg[i] = seg;
        s_mot_col[i] = MOT_COL_OFF;
    }
    s_mot_score = -1;
    s_mot_active = false;
    deskclock_set_motion(0, false);

    s_last_clock[0] = '\0';
    s_last_date[0] = '\0';
    s_last_weather[0] = '\0';
    s_last_hint[0] = '\0';
    s_note[0] = '\0';
    s_ip[0] = '\0';

    ESP_LOGI(TAG, "탁상시계 화면 준비 완료 (184px 시계 + 모션 반응 바)");
}

/* v2.0.9: 아날로그 36mm 시계 모드에서는 디지털 시계 위젯을 모두 숨긴다 (analog_clock 이 호출). */
void deskclock_set_visible(bool vis)
{
    if (s_lbl_clock == NULL) {
        return;
    }
    lv_obj_set_hidden(s_lbl_clock, !vis);
    lv_obj_set_hidden(s_lbl_date, !vis);
    lv_obj_set_hidden(s_lbl_weather, !vis);
    lv_obj_set_hidden(s_lbl_hint, !vis);
    lv_obj_set_hidden(s_mot_bar, !vis);
}

void deskclock_set_note(const char *note)
{
    const char *n = (note == NULL) ? "" : note;
    snprintf(s_note, sizeof(s_note), "%s", n);
    s_last_hint[0] = '\0';
}

void deskclock_set_link(const char *ip, bool setup)
{
    snprintf(s_ip, sizeof(s_ip), "%s", (ip == NULL) ? "" : ip);
    s_setup = setup;
    s_last_hint[0] = '\0';
}

static void update_hint(void)
{
    char buf[64];
    if (s_note[0] != '\0') {
        snprintf(buf, sizeof(buf), "%s", s_note);
    } else if (s_setup) {
        snprintf(buf, sizeof(buf), "Wi-Fi SETUP · %s", (s_ip[0] != '\0') ? s_ip : AP_IP);
    } else if (s_ip[0] != '\0') {
        snprintf(buf, sizeof(buf), "http://%s", s_ip);
    } else {
        snprintf(buf, sizeof(buf), "Wi-Fi 연결 중...");
    }
    if (strcmp(buf, s_last_hint) == 0) {
        return;
    }
    snprintf(s_last_hint, sizeof(s_last_hint), "%s", buf);
    lv_label_set_text(s_lbl_hint, buf);
    lv_obj_align(s_lbl_hint, LV_ALIGN_BOTTOM_MID, 0, Y_HINT);
}

void deskclock_tick(void)
{
    struct tm t;
    memset(&t, 0, sizeof(t));
    timesync_kst_tm(&t);
    const bool time_ok = timesync_valid();

    char buf[48];
    if (time_ok) {
        snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
    } else {
        snprintf(buf, sizeof(buf), "--:--");
    }
    if (strcmp(buf, s_last_clock) != 0) {
        snprintf(s_last_clock, sizeof(s_last_clock), "%s", buf);
        lv_label_set_text(s_lbl_clock, buf);
        lv_obj_align(s_lbl_clock, LV_ALIGN_TOP_MID, 0, Y_CLOCK);
    }

    if (time_ok) {
        snprintf(buf, sizeof(buf), "%d월 %d일 %s요일", t.tm_mon + 1, t.tm_mday, s_weekday_kr[t.tm_wday % 7]);
    } else {
        snprintf(buf, sizeof(buf), " ");
    }
    if (strcmp(buf, s_last_date) != 0) {
        snprintf(s_last_date, sizeof(s_last_date), "%s", buf);
        lv_label_set_text(s_lbl_date, buf);
        lv_obj_align(s_lbl_date, LV_ALIGN_TOP_MID, 0, Y_DATE);
    }

    int temp = 0, code = 0;
    if (weather_get(&temp, &code)) {
        snprintf(buf, sizeof(buf), "공릉동 %d°C · %s", temp, weather_code_kr(code));
    } else {
        snprintf(buf, sizeof(buf), "공릉동 --");
    }
    if (strcmp(buf, s_last_weather) != 0) {
        snprintf(s_last_weather, sizeof(s_last_weather), "%s", buf);
        lv_label_set_text(s_lbl_weather, buf);
        lv_obj_set_width(s_lbl_weather, WEATHER_W);
        lv_obj_align(s_lbl_weather, LV_ALIGN_TOP_MID, WEATHER_DX, Y_WEATHER);
    }

    update_hint();
}
