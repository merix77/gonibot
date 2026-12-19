/*
 * 고니봇 탁상시계 화면 (사용자가 고른 3안, v0.3.0 큰 시계 → v0.4.12 초대형 시계)
 *
 *   상단 상태줄: OK / v0.6.0 / 배터리 %      (ui.c가 그림, y 10~30)
 *   그 아래     : 알림 배지 알약               (alerts.c가 그림, y 38~74)
 *   그 아래     : KITT 빨간 스캐너 불빛        (v0.4.14, y 80~89 · v0.6.0 좌우 끝까지 14칸 LED 왕복)
 *   중앙        : 초대형 디지털 시계 HH:MM (KST, 184px 글리프 잉크 y 103~244)
 *   그 아래     : 12월 18일 금요일              (y 294~316)
 *   그 아래     : 공릉동 3°C · 흐림             (y 364~385)
 *   맨 아래     : 터치 안내 ↔ 접속 IP           (y 436~456)
 *
 * v0.4.12: 작은 눈(eye.c mini, y 88~152)을 시계 화면에서 뺐다. 침대에서 안 보인다는
 * 요청에 따라 그 자리를 시계에 내주고 140px → 184px로 키웠다(터치·"아리야"로 큰 눈을
 * 깨우는 동작은 ui.c가 그대로 맡는다).
 * 좌표는 480x480 AMOLED 배치(미리보기 gonibot_v0414_kitt_preview.png)에 맞춘 값이다.
 * 폰트는 한글이 들어 있는 main/fonts 아래 C 파일을 쓴다.
 *
 * v0.4.14: 전격 Z작전 키트(KITT) 빨간 스캐너 불빛 — 배지(y 38~74) 아래·시계 잉크(y 103) 위의
 * 빈 띠 y=80~89(배지와 6px, 시계 잉크와 14px 여백)에 둥근 막대와 LED를 둔다.
 * v0.6.0: 사용자 요청("키트 불빛을 좌우로 좀더 가게")으로 스캐너 폭을 250px(8칸) → 414px(14칸,
 *   x 33~447, 좌우 여백 33px)로 넓혔다. y 위치와 막대 높이(10px)·LED 높이(8px)는 그대로다.
 *   LED 14칸 × 24px, 간격 6px → 14×24 + 13×6 = 414px. 머리 이동 속도도 넓어진 폭에 맞춰
 *   올렸다(110 Q8/틱 → 왕복 약 2.4초).
 * v0.6.3: 속도 출렁임 수정 — 고정 틱당 step 대신 esp_timer_get_time() 실제 경과 시간(dt_ms, 1~120ms 제한)으로
 *   이동량을 계산하고, s_kitt_lively와 무관하게 항상 일정 속도(2750 Q8/s ≈ 2.4초 1왕복)로 왕복한다.
 *   s_kitt_lively는 밝기(88%/100%)·꼬리 길이(2.6/3.2칸)에만 쓴다.
 * 이 막대는 시계 화면 레이어(s_clock) 안에만 있어 큰 눈·알림 상세 화면에서는 보이지 않는다.
 * screen_rot.c의 무효화 규칙으로 갱신 밴드는 가로 480px가 되므로, 띠 높이를 10px로 얇게
 * 유지한다(프레임당 480×12×2 ≈ 11.5KB 전송).
 */
#include "deskclock.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"

#include "alarm.h"
#include "app_config.h"
#include "fonts/gonibot_fonts.h"
#include "mic_gauge.h"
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

/* v0.4.14: KITT 스캐너 (배지 아래 y 80~89 · 시계 잉크 y 103 위, 가운데 정렬)
 * v0.6.0: 8칸 250px → 14칸 414px (x 33~447). 좌우 여백만 남기고 화면 끝까지 쓸어간다. */
#define KITT_X        33
#define KITT_Y        80
#define KITT_W        414
#define KITT_H        10
#define KITT_SEG_N    14
#define KITT_SEG_W    24
#define KITT_SEG_H    8
#define KITT_SEG_GAP  6
#define KITT_TICK_MS  40
#define KITT_MAX_POS  ((KITT_SEG_N - 1) * 256) /* Q8 고정소수점 0..13칸 */
#define KITT_STEP_CALM   110                    /* 40ms 틱 기준 이동량(Q8) — 3328/110 ≈ 30틱 한쪽 → 약 2.4초에 1왕복 */
#define KITT_SPEED_Q8_S (KITT_STEP_CALM * (1000 / KITT_TICK_MS)) /* v0.6.3: 2750 Q8/초 — 항상 일정한 속도 */
#define KITT_DT_MIN_MS 1
#define KITT_DT_MAX_MS 120                      /* LVGL 타이머가 크게 밀려도 한 번에 1.3칸 넘게 튀지 않게 */
#define KITT_COL_OFF  0x220404
#define KITT_COL_RED  0xFF1E1E
#define KITT_COL_CORE 0xFF6666

static lv_obj_t *s_lbl_clock;
static lv_obj_t *s_lbl_date;
static lv_obj_t *s_lbl_weather;
static lv_obj_t *s_lbl_hint;

static lv_obj_t *s_kitt_bar;
static lv_obj_t *s_kitt_seg[KITT_SEG_N];
static uint32_t s_kitt_col[KITT_SEG_N];
static int32_t s_kitt_pos; /* Q8 (1칸 = 256) */
static int32_t s_kitt_frac; /* Q8·ms 누적 나머지 — dt_ms가 40의 배수가 아니어도 평균 속도 일정 */
static int8_t s_kitt_dir = 1;
static bool s_kitt_lively = false;
static int64_t s_kitt_last_us; /* v0.6.3: 직전 타이머 호출 시각 (esp_timer_get_time) */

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

/* ---------- v0.4.14 KITT 스캐너 불빛 ---------- */

static uint32_t kitt_lerp_color(uint32_t a, uint32_t b, int t) /* t 0..256 */
{
    const int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    const int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    const int r = ar + ((br - ar) * t) / 256;
    const int g = ag + ((bg - ag) * t) / 256;
    const int bl = ab + ((bb - ab) * t) / 256;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

/* 밝기 b(0..256) → LED 색: 어두운 바탕(#220404) → 빨강(#FF1E1E), 아주 밝은 머리는 코어(#FF6666) */
static uint32_t kitt_seg_color(int b)
{
    if (b <= 0) {
        return KITT_COL_OFF;
    }
    uint32_t c = kitt_lerp_color(KITT_COL_OFF, KITT_COL_RED, b);
    if (b > 192) {
        c = kitt_lerp_color(c, KITT_COL_CORE, (b - 192) * 4);
    }
    return c;
}

/* 지금 위치(s_kitt_pos)로 14칸 밝기를 계산해 바뀐 칸만 색을 바꾸고 막대를 무효화한다.
 * 머리 한 칸(dist ≤ 0.65칸)은 가득, 꼬리는 진행 반대쪽으로 2.6칸(활발할 때 3.2칸)에 걸쳐 (1-x)^2. */
static void kitt_draw(bool force)
{
    if (s_kitt_bar == NULL) {
        return;
    }
    const int32_t tail_len = s_kitt_lively ? 819 : 666; /* 3.2칸 / 2.6칸 (Q8) */
    bool changed = false;

    for (int i = 0; i < KITT_SEG_N; i++) {
        const int32_t center = i * 256;
        int32_t dist = s_kitt_pos - center;
        if (dist < 0) {
            dist = -dist;
        }
        int b;
        if (dist <= 166) { /* 0.65칸 */
            b = 256;
        } else {
            const bool behind = (s_kitt_dir > 0) ? (center < s_kitt_pos) : (center > s_kitt_pos);
            if (!behind) {
                b = 0;
            } else {
                const int32_t xq = ((dist - 166) * 256) / tail_len;
                if (xq >= 256) {
                    b = 0;
                } else {
                    const int32_t rem = 256 - xq;
                    b = (int)((rem * rem) / 256);
                }
            }
        }
        if (!s_kitt_lively) {
            b = (b * 225) / 256; /* 평소에는 88% 밝기로 차분하게 */
        }
        const uint32_t col = kitt_seg_color(b);
        if (force || col != s_kitt_col[i]) {
            s_kitt_col[i] = col;
            lv_obj_set_style_bg_color(s_kitt_seg[i], lv_color_hex(col), 0);
            changed = true;
        }
    }
    if (changed) {
        lv_obj_invalidate(s_kitt_bar);
    }
}

/* 큰 눈·알림 상세 화면에서는 s_clock 레이어가 숨겨지므로 그동안은 그리지 않는다 */
static bool obj_shown_in_tree(const lv_obj_t *o)
{
    while (o != NULL) {
        if (lv_obj_is_hidden(o)) {
            return false;
        }
        o = lv_obj_get_parent(o);
    }
    return true;
}

static void kitt_timer_cb(lv_timer_t *t)
{
    (void)t;
    const int64_t now_us = esp_timer_get_time();
    /* v0.6.3: 실제 경과 시간으로 이동한다. LVGL 타이머가 다른 작업으로 밀려도 속도가 출렁이지 않는다.
     *  숨은 동안(큰 눈·알림 상세)은 시간만 기록해 두고, 다시 보일 때 그 공백을 반영하지 않는다. */
    if (s_kitt_bar == NULL || !obj_shown_in_tree(s_kitt_bar)) {
        s_kitt_last_us = now_us;
        return;
    }
    int32_t dt_ms = (s_kitt_last_us == 0) ? KITT_TICK_MS : (int32_t)((now_us - s_kitt_last_us) / 1000);
    s_kitt_last_us = now_us;
    if (dt_ms < KITT_DT_MIN_MS) {
        dt_ms = KITT_DT_MIN_MS;
    } else if (dt_ms > KITT_DT_MAX_MS) {
        dt_ms = KITT_DT_MAX_MS;
    }

    /* 속도는 s_kitt_lively로 2배 뛰지 않고 항상 일정(KITT_SPEED_Q8_S = 2750 Q8/s ≈ 2.4초 1왕복). */
    s_kitt_frac += KITT_SPEED_Q8_S * dt_ms;
    int32_t step = s_kitt_frac / 1000;
    s_kitt_frac -= step * 1000;
    if (step <= 0) {
        kitt_draw(false);
        return;
    }
    s_kitt_pos += (int32_t)s_kitt_dir * step;
    if (s_kitt_pos >= KITT_MAX_POS) {
        s_kitt_pos = 2 * KITT_MAX_POS - s_kitt_pos;
        s_kitt_dir = -1;
    } else if (s_kitt_pos <= 0) {
        s_kitt_pos = -s_kitt_pos;
        s_kitt_dir = 1;
    }
    if (s_kitt_pos < 0) {
        s_kitt_pos = 0;
    } else if (s_kitt_pos > KITT_MAX_POS) {
        s_kitt_pos = KITT_MAX_POS;
    }
    kitt_draw(false);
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

    /* v0.4.14: KITT 스캐너 — 어두운 붉은 바탕 막대 + 둥근 LED 14칸 (v0.6.0) */
    s_kitt_bar = lv_obj_create(parent);
    lv_obj_set_scrollable(s_kitt_bar, false);
    lv_obj_set_clickable(s_kitt_bar, false);
    lv_obj_set_style_radius(s_kitt_bar, KITT_H / 2, 0);
    lv_obj_set_style_bg_color(s_kitt_bar, lv_color_hex(KITT_COL_OFF), 0);
    lv_obj_set_style_bg_opa(s_kitt_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_kitt_bar, 0, 0);
    lv_obj_set_style_pad_all(s_kitt_bar, 0, 0);
    lv_obj_set_style_shadow_width(s_kitt_bar, 0, 0);
    lv_obj_set_size(s_kitt_bar, KITT_W, KITT_H);
    lv_obj_set_pos(s_kitt_bar, KITT_X, KITT_Y);
    for (int i = 0; i < KITT_SEG_N; i++) {
        lv_obj_t *seg = lv_obj_create(s_kitt_bar);
        lv_obj_set_scrollable(seg, false);
        lv_obj_set_clickable(seg, false);
        lv_obj_set_style_radius(seg, 4, 0);
        lv_obj_set_style_bg_color(seg, lv_color_hex(KITT_COL_OFF), 0);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(seg, 0, 0);
        lv_obj_set_style_pad_all(seg, 0, 0);
        lv_obj_set_style_shadow_width(seg, 0, 0);
        lv_obj_set_size(seg, KITT_SEG_W, KITT_SEG_H);
        lv_obj_set_pos(seg, i * (KITT_SEG_W + KITT_SEG_GAP), 1);
        s_kitt_seg[i] = seg;
        s_kitt_col[i] = KITT_COL_OFF;
    }
    s_kitt_pos = 0;
    s_kitt_frac = 0;
    s_kitt_last_us = 0;
    s_kitt_dir = 1;
    s_kitt_lively = false;
    kitt_draw(true);
    lv_timer_create(kitt_timer_cb, KITT_TICK_MS, NULL);

    /* v0.6.8: 실시간 마이크 레벨 게이지 — 날짜 아래·날씨 위 빈 띠에 큰 눈 화면과 같은 가운데 확장 수평 바.
     *  날짜 라벨(date24, line_height 29): y 290~319 · 날씨 라벨(weather22, 27): y 361~388.
     *  그 사이 y 335~345(높이 10)·폭 240(가운데 X=240, x 120~360) — 날짜·날씨와 각 16px 여유, 
     *  [녹음] 버튼(x 398~462, y 348~388)·시계 숫자(y 58~279)·하단 안내 줄(y 436~456)과 겹침 0px. */
    mic_gauge_create_center(parent, (480 - 240) / 2, 335, 240, 10);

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

void deskclock_set_lively(bool lively)
{
    s_kitt_lively = lively;
}

/* v0.6.5: 설정된 알람·타이머가 있으면 가장 빠른 것 하나를 하단 줄 안내용 문장으로 만든다.
 *  예: "오전 9시 50분 알람", "알람 2개 · 내일 오전 7시", "10분 타이머" (hint16 한 줄에 들어가는 길이) */
static bool alarm_hint_text(char *out, size_t cap)
{
    int slots[ALARM_MAX_SLOTS];
    const int n = alarm_collect(slots, ALARM_MAX_SLOTS);
    if (n <= 0) {
        return false;
    }
    alarm_slot_t it;
    if (!alarm_get(slots[0], &it)) {
        return false;
    }
    const time_t now = time(NULL);
    char what[48];
    if (it.kind == ALARM_KIND_TIMER) {
        char d[24];
        if (it.label[0] != '\0') {
            snprintf(d, sizeof(d), "%s", it.label);
        } else {
            alarm_format_duration(it.timer_sec, d, sizeof(d));
        }
        snprintf(what, sizeof(what), "%s 타이머", d);
    } else {
        char sp[40];
        alarm_format_speech(it.target, now, sp, sizeof(sp));
        snprintf(what, sizeof(what), "%s 알람", sp);
    }
    if (n == 1) {
        snprintf(out, cap, "%s", what);
    } else {
        snprintf(out, cap, "알람 %d개 · %s", n, what);
    }
    return true;
}

/* 하단 줄: OTA 같은 임시 안내 > 설정 모드 안내 > (알람 있으면 한 칸 끼워) "아리야" 안내 ↔ IP 순환 */
static void update_hint(void)
{
    char buf[64];

    if (s_note[0] != '\0') {
        snprintf(buf, sizeof(buf), "%s", s_note);
    } else if (s_setup) {
        snprintf(buf, sizeof(buf), "Wi-Fi SETUP · %s", (s_ip[0] != '\0') ? s_ip : AP_IP);
    } else {
        /* v0.6.5: 알람·타이머가 있으면 9초 주기 안내를 4s 안내 → 3s 알람 → 2s IP로 나눠 보여 준다.
         *  알람이 없으면 기존 그대로 (6초 안내 → 3초 IP). 시계 레이아웃은 건드리지 않는다. */
        char alarm_txt[64] = "";
        const bool has_alarm = alarm_hint_text(alarm_txt, sizeof(alarm_txt));
        const uint32_t phase = (lv_tick_get() / 1000) % 9;
        if (has_alarm) {
            if (phase < 4) {
                snprintf(buf, sizeof(buf), "\"아리야\"라고 부르면 깨어나요");
            } else if (phase < 7) {
                snprintf(buf, sizeof(buf), "%s", alarm_txt);
            } else if (s_ip[0] != '\0') {
                snprintf(buf, sizeof(buf), "http://%s", s_ip);
            } else {
                snprintf(buf, sizeof(buf), "%s", alarm_txt);
            }
        } else if (s_ip[0] == '\0') {
            snprintf(buf, sizeof(buf), "\"아리야\"라고 부르면 깨어나요");
        } else if (phase < 6) {
            snprintf(buf, sizeof(buf), "\"아리야\"라고 부르면 깨어나요");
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
