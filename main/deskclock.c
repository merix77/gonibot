/*
 * 고니봇 탁상시계 화면 (사용자가 고른 3안, v0.3.0 큰 시계 → v0.4.12 초대형 시계)
 *
 *   상단 상태줄: OK / v0.4.12 / 배터리 %      (ui.c가 그림, y 10~30)
 *   그 아래     : 알림 배지 알약               (alerts.c가 그림, y 38~74)
 *   중앙        : 초대형 디지털 시계 HH:MM (KST, 184px 글리프 잉크 y 103~244)
 *   그 아래     : 12월 18일 금요일              (y 294~316)
 *   그 아래     : 공릉동 3°C · 흐림             (y 364~385)
 *   맨 아래     : 터치 안내 ↔ 접속 IP           (y 436~456)
 *
 * v0.4.12: 작은 눈(eye.c mini, y 88~152)을 시계 화면에서 뺐다. 침대에서 안 보인다는
 * 요청에 따라 그 자리를 시계에 내주고 140px → 184px로 키웠다(터치·"자비스"로 큰 눈을
 * 깨우는 동작은 ui.c가 그대로 맡는다).
 * 좌표는 480x480 AMOLED 배치(미리보기 gonibot_v0412_preview.png)에 맞춘 값이다.
 * 폰트는 한글이 들어 있는 main/fonts 아래 C 파일을 쓴다.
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

/* 184px 시계 폰트(글리프 잉크 높이 142px, 라벨 위쪽 여백 44~49px)를 기준으로 맞춘 좌표.
 * "23:59" 폭 458px → 좌우 여백 11px씩 남기고 480px 화면을 거의 다 채운다. */
#define Y_CLOCK   58
#define Y_DATE    290
#define Y_WEATHER 361
#define Y_HINT    (-24)

/* v0.4.2: 날씨 줄은 오른쪽 [녹음] 버튼(x 398~462, y 348~388)을 피해 왼쪽으로 붙인다.
   폭 370을 화면 가운데에서 왼쪽으로 55px 옮기면 x 0~370 이라 버튼과 28px 여유가 생긴다. */
#define WEATHER_W  370
#define WEATHER_DX (-55)

#define COLOR_CLOCK   0xF2E2B0
#define COLOR_DATE    0xD8D8DE
#define COLOR_WEATHER 0xAFC8E8
#define COLOR_HINT    0x6E6E78

static lv_obj_t *s_lbl_clock;
static lv_obj_t *s_lbl_date;
static lv_obj_t *s_lbl_weather;
static lv_obj_t *s_lbl_hint;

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
    /* v0.4.2: 날씨 줄이 길어져도 오른쪽 [녹음] 버튼(x=398)과 겹치지 않게 폭을 제한한다 */
    lv_label_set_long_mode(s_lbl_weather, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_lbl_weather, WEATHER_W);
    lv_obj_align(s_lbl_weather, LV_ALIGN_TOP_MID, WEATHER_DX, Y_WEATHER);

    s_lbl_hint = make_label(parent, &gonibot_font_hint16, COLOR_HINT);
    lv_label_set_text(s_lbl_hint, "");
    lv_obj_align(s_lbl_hint, LV_ALIGN_BOTTOM_MID, 0, Y_HINT);

    s_last_clock[0] = '\0';
    s_last_date[0] = '\0';
    s_last_weather[0] = '\0';
    s_last_hint[0] = '\0';
    s_note[0] = '\0';
    s_ip[0] = '\0';

    ESP_LOGI(TAG, "탁상시계 화면 준비 완료");
}

void deskclock_set_note(const char *note)
{
    const char *n = (note == NULL) ? "" : note;
    snprintf(s_note, sizeof(s_note), "%s", n);
    s_last_hint[0] = '\0'; /* 다음 tick에서 다시 계산 */
}

void deskclock_set_link(const char *ip, bool setup)
{
    snprintf(s_ip, sizeof(s_ip), "%s", (ip == NULL) ? "" : ip);
    s_setup = setup;
    s_last_hint[0] = '\0';
}

/* 하단 줄: OTA 같은 임시 안내 > 설정 모드 안내 > 터치 안내 ↔ IP 순환 */
static void update_hint(void)
{
    char buf[64];

    if (s_note[0] != '\0') {
        snprintf(buf, sizeof(buf), "%s", s_note);
    } else if (s_setup) {
        snprintf(buf, sizeof(buf), "Wi-Fi SETUP · %s", (s_ip[0] != '\0') ? s_ip : AP_IP);
    } else if (s_ip[0] == '\0') {
        snprintf(buf, sizeof(buf), "터치하면 눈이 크게 깨어나요");
    } else {
        /* 6초 안내 → 3초 IP 반복 */
        const uint32_t phase = (lv_tick_get() / 1000) % 9;
        if (phase < 6) {
            snprintf(buf, sizeof(buf), "터치하면 눈이 크게 깨어나요");
        } else {
            snprintf(buf, sizeof(buf), "http://%s", s_ip);
        }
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
    timesync_kst_tm(&t);
    const bool time_ok = timesync_valid();

    char buf[48];

    /* 시계 — 시각을 아직 못 맞췄으면 1970년 대신 --:-- */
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

    /* 날짜: 12월 17일 목요일 */
    if (time_ok) {
        snprintf(buf, sizeof(buf), "%d월 %d일 %s요일", t.tm_mon + 1, t.tm_mday,
                 s_weekday_kr[t.tm_wday % 7]);
    } else {
        snprintf(buf, sizeof(buf), " ");
    }
    if (strcmp(buf, s_last_date) != 0) {
        snprintf(s_last_date, sizeof(s_last_date), "%s", buf);
        lv_label_set_text(s_lbl_date, buf);
        lv_obj_align(s_lbl_date, LV_ALIGN_TOP_MID, 0, Y_DATE);
    }

    /* 날씨: 공릉동 5°C · 비 */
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
