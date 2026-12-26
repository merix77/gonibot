/* v2.0.0 화면 UI — 탁상시계 한 화면 + 오버레이(알림 팝업 / 무드등 / 볼륨 OSD)
 *  - v2.0.2: 상단 왼쪽 link·SD 라벨을 둥근 AMOLED 모서리 안쪽(40,24)/(104,26)으로 이동.
 *  - v2.0.11: 수면 중 밝기 1~100% 확장 · 수면 중/아침(04~13시) 화면 터치·옆 버튼 → 10초 기본 밝기(최소 70%) 부스트 ·
 *             ui_battery_charging()/ui_battery_vbus() 캐시 getter · 충전선 새 연결 순간 '충전 연결' 짧은 팝업. */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lvgl.h"
#include "nvs.h"

#include "app_config.h"
#include "analog_clock.h"
#include "brief_player.h"
#include "csi_motion.h"
#include "deskclock.h"
#include "fonts/gonibot_fonts.h"
#include "sd_store.h"
#include "timesync.h"
#include "wifi_mgr.h"

static const char *TAG = "ui";

#define UI_TICK_MS 100
#define NIGHT_START_HOUR 23
#define NIGHT_END_HOUR   7

static lv_obj_t *s_clock;
static lv_obj_t *s_mood;   /* 주황빛 무드등 오버레이 */
static lv_obj_t *s_popup;  /* 알림 팝업 오버레이 */
static lv_obj_t *s_popup_card;
static lv_obj_t *s_popup_title;
static lv_obj_t *s_popup_body;
static lv_obj_t *s_osd;
static lv_obj_t *s_osd_lbl;
static lv_obj_t *s_osd_bar;

static lv_obj_t *s_lbl_link;
static lv_obj_t *s_lbl_bat;
static lv_obj_t *s_lbl_ver;
static lv_obj_t *s_lbl_sd;

static char s_last_link[40];
static char s_last_bat[40];
static uint32_t s_last_bat_color = 0;
static int s_bat_percent = -1; /* v2.0.10: 마지막 배터리 잔량(0~100, 모르면 -1) — 아날로그 시계 배터리 아이콘·% 라벨이 읽는다 */
static bool s_bat_charging = false; /* v2.0.11: 마지막 충전 중 여부 캐시 — ui_battery_charging() */
static bool s_bat_vbus = false;     /* v2.0.11: 마지막 USB 전원 연결 여부 캐시 — ui_battery_vbus() */
static bool s_bat_seen = false;     /* v2.0.11: 첫 배터리 읽기 전에는 충전 연결 팝업을 띄우지 않는다 */
static int8_t s_sd_lbl_on = -1;

static bool s_ui_inited = false;

/* ---------- 다른 태스크 → LVGL 타이머로 넘기는 요청 ---------- */
static SemaphoreHandle_t s_req_mtx = NULL;
typedef struct {
    char title[48];
    char body[1280]; /* v2.0.6: 귀가 환영 매출 분석·내일 날씨 본문 (160 → 1280B) */
    uint32_t ms;
} popup_req_t;
static popup_req_t s_popup_req;
static volatile bool s_popup_req_pending = false;

static char s_note_req[64];
static uint32_t s_note_req_ms = 0;
static volatile bool s_note_req_pending = false;

/* ---------- 오버레이·밝기 상태 (LVGL 타이머만 만진다) ---------- */
static bool s_popup_shown = false;
static int64_t s_popup_until_us = 0;
static bool s_mood_shown = false;
static char s_note_cur[64] = "";
static int64_t s_note_until_us = 0;
static int64_t s_osd_until_us = 0;

static volatile bool s_sleeping_req = false;
static volatile bool s_lamp_req = false;
static volatile int64_t s_lamp_until_us = 0;
static volatile int64_t s_boost_until_us = 0;
static volatile int64_t s_touch_boost_until_us = 0; /* v2.0.11: 수면 중·아침 조작 밝기 부스트 만료 시각 */

static bool s_sleeping = false;
static bool s_night_mode = true;
static int s_day_bright = BRIGHT_DAY_DEFAULT;
static int s_sleep_bright = BRIGHT_SLEEP_DEFAULT;
static bool s_bright_cfg_loaded = false;
static int s_bright = -1;
static bool s_bright_dirty = true;

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static bool night_hour(int hour)
{
    return (hour >= NIGHT_START_HOUR) || (hour < NIGHT_END_HOUR);
}

static void bright_cfg_load(void)
{
    if (s_bright_cfg_loaded) {
        return;
    }
    s_bright_cfg_loaded = true;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 1;
        if (nvs_get_u8(h, NVS_KEY_NIGHT_MODE, &v) == ESP_OK) {
            s_night_mode = (v != 0);
        }
        v = BRIGHT_DAY_DEFAULT;
        if (nvs_get_u8(h, NVS_KEY_BR_DAY, &v) == ESP_OK) {
            s_day_bright = (v < 10) ? 10 : ((v > 100) ? 100 : (int)v);
        }
        v = BRIGHT_SLEEP_DEFAULT;
        if (nvs_get_u8(h, NVS_KEY_BR_SLEEP, &v) == ESP_OK) {
            s_sleep_bright = (v < 1) ? 1 : ((v > 100) ? 100 : (int)v); /* v2.0.11: 1~20 → 1~100 */
        }
        nvs_close(h);
    }
}

static void nvs_save_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_u8(h, key, v) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

int ui_day_bright_get(void)
{
    bright_cfg_load();
    return s_day_bright;
}

bool ui_day_bright_set(int pct)
{
    bright_cfg_load();
    if (pct < 10) {
        pct = 10;
    }
    if (pct > 100) {
        pct = 100;
    }
    s_day_bright = pct;
    s_bright_dirty = true;
    nvs_save_u8(NVS_KEY_BR_DAY, (uint8_t)pct);
    return true;
}

int ui_sleep_bright_get(void)
{
    bright_cfg_load();
    return s_sleep_bright;
}

bool ui_sleep_bright_set(int pct)
{
    bright_cfg_load();
    if (pct < 1) {
        pct = 1;
    }
    if (pct > 100) {
        pct = 100;
    }
    s_sleep_bright = pct;
    s_bright_dirty = true;
    nvs_save_u8(NVS_KEY_BR_SLEEP, (uint8_t)pct);
    return true;
}

bool ui_night_mode_get(void)
{
    bright_cfg_load();
    return s_night_mode;
}

bool ui_night_mode_set(bool on)
{
    bright_cfg_load();
    s_night_mode = on;
    s_bright_dirty = true;
    nvs_save_u8(NVS_KEY_NIGHT_MODE, on ? 1 : 0);
    ESP_LOGI(TAG, "자동 야간모드 %s", on ? "ON" : "OFF");
    return true;
}

int ui_brightness_current(void)
{
    return (s_bright >= 0) ? s_bright : ui_day_bright_get();
}

bool ui_sleeping(void)
{
    return s_sleeping;
}

/* ---------- 밝기 계산·적용 ---------- */
static void brightness_apply(void)
{
    if (!s_ui_inited) {
        return;
    }
    const int64_t t = now_us();
    const bool lamp = s_sleeping && s_lamp_req && t < s_lamp_until_us;
    const bool boost = (t < s_boost_until_us) || s_popup_shown;
    const bool touch_boost = (t < s_touch_boost_until_us); /* v2.0.11: 수면 중·아침 조작 10초 부스트 */

    int target;
    if (s_sleeping) {
        target = s_sleep_bright;
        if (lamp) {
            target = BRIGHT_MOOD_PCT;
        }
    } else {
        int hour = 12;
        const bool synced = timesync_synced();
        if (synced) {
            struct tm kt;
            memset(&kt, 0, sizeof(kt));
            timesync_kst_tm(&kt);
            hour = kt.tm_hour;
        }
        target = (s_night_mode && synced && night_hour(hour)) ? BRIGHT_NIGHT_PCT : s_day_bright;
    }
    if (touch_boost) {
        /* v2.0.11: 수면 중(또는 아침 조작) 밝기 잠금 해제 — 기본 밝기(최소 70%)로 즉시 켠다 */
        const int tb = (s_day_bright > BRIGHT_TOUCH_BOOST_MIN) ? s_day_bright : BRIGHT_TOUCH_BOOST_MIN;
        if (target < tb) {
            target = tb;
        }
    }
    if (boost && target < BRIGHT_WAKE_BOOST) {
        target = BRIGHT_WAKE_BOOST;
    }
    if (target < 1) {
        target = 1;
    }
    if (target != s_bright || s_bright_dirty) {
        if (bsp_display_brightness_set(target) == ESP_OK) {
            if (s_bright != target) {
                ESP_LOGI(TAG, "백라이트 %d%% → %d%% (수면=%d 무드등=%d 부스트=%d 터치=%d)", (s_bright < 0) ? 100 : s_bright, target,
                         s_sleeping ? 1 : 0, lamp ? 1 : 0, boost ? 1 : 0, touch_boost ? 1 : 0);
            }
            s_bright = target;
        }
        s_bright_dirty = false;
    }
    if (lamp != s_mood_shown && s_mood != NULL) {
        s_mood_shown = lamp;
        lv_obj_set_hidden(s_mood, !lamp);
        if (lamp) {
            lv_obj_move_foreground(s_mood);
        }
    }
}

void ui_night_mode_tick(void)
{
    brightness_apply();
}

bool ui_set_sleeping(bool sleeping)
{
    s_sleeping_req = sleeping;
    s_bright_dirty = true;
    return true;
}

void ui_sleep_motion_lamp(bool on)
{
    if (on) {
        s_lamp_req = true;
        s_lamp_until_us = now_us() + (int64_t)MOOD_LAMP_HOLD_S * 1000000;
    } else {
        s_lamp_req = false;
        s_lamp_until_us = 0;
    }
    s_bright_dirty = true;
}

void ui_wake_boost_pulse(uint32_t ms)
{
    if (ms == 0) {
        ms = WAKE_BOOST_MS;
    }
    s_boost_until_us = now_us() + (int64_t)ms * 1000;
    s_bright_dirty = true;
}

/* v2.0.11: 수면 중 화면 터치·옆 버튼(+/-/PWR) 입력 → ms 동안 화면 밝기를 기본 밝기(최소 70%)로 즉시 부스트.
 *  만료되면 brightness_apply() 가 수면 밝기로 되돌린다. 어느 태스크에서 불러도 안전(값+플래그만). */
void ui_touch_boost(uint32_t ms)
{
    if (ms == 0) {
        ms = TOUCH_BOOST_MS;
    }
    s_touch_boost_until_us = now_us() + (int64_t)ms * 1000;
    s_bright_dirty = true;
}

void ui_show_sleep_summary(const char *text, uint32_t ms)
{
    ui_post_note_ms(text, ms);
}

/* ---------- 팝업·안내 (다른 태스크에서 불러도 안전) ---------- */
void ui_show_popup(const char *title, const char *body, uint32_t ms)
{
    if (s_req_mtx == NULL) {
        return;
    }
    xSemaphoreTake(s_req_mtx, pdMS_TO_TICKS(100));
    memset(&s_popup_req, 0, sizeof(s_popup_req));
    snprintf(s_popup_req.title, sizeof(s_popup_req.title), "%s", (title != NULL) ? title : "");
    snprintf(s_popup_req.body, sizeof(s_popup_req.body), "%s", (body != NULL) ? body : "");
    s_popup_req.ms = (ms > 0) ? ms : NTFY_POPUP_MS;
    s_popup_req_pending = true;
    xSemaphoreGive(s_req_mtx);
}

void ui_popup_dismiss(void)
{
    /* LVGL 타이머가 다음 틱에 내리고, 지금 보이는 팝업이면 바로 숨긴다 */
    if (!s_ui_inited || s_popup == NULL) {
        return;
    }
    if (ui_lock(100)) {
        if (s_popup_shown) {
            s_popup_shown = false;
            lv_obj_set_hidden(s_popup, true);
            s_bright_dirty = true;
        }
        ui_unlock();
    }
}

bool ui_popup_active(void)
{
    return s_popup_shown;
}

void ui_post_note(const char *note)
{
    ui_post_note_ms(note, 8000);
}

void ui_post_note_ms(const char *note, uint32_t ms)
{
    if (s_req_mtx == NULL) {
        return;
    }
    xSemaphoreTake(s_req_mtx, pdMS_TO_TICKS(100));
    snprintf(s_note_req, sizeof(s_note_req), "%s", (note != NULL) ? note : "");
    s_note_req_ms = (ms > 0) ? ms : 8000;
    s_note_req_pending = true;
    xSemaphoreGive(s_req_mtx);
}

/* ---------- LVGL 잠금 ---------- */
bool ui_lock(uint32_t timeout_ms)
{
    return bsp_display_lock(timeout_ms) == 0;
}

void ui_unlock(void)
{
    bsp_display_unlock();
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

/* ---------- v2.0.9 상단 상태줄 표시 여부 (아날로그 시계 모드에서는 숨김) ---------- */
void ui_status_bar_visible(bool vis)
{
    if (s_lbl_link == NULL) {
        return;
    }
    lv_obj_set_hidden(s_lbl_link, !vis);
    if (s_lbl_sd != NULL) {
        lv_obj_set_hidden(s_lbl_sd, !vis);
    }
    if (s_lbl_ver != NULL) {
        lv_obj_set_hidden(s_lbl_ver, !vis);
    }
    if (s_lbl_bat != NULL) {
        lv_obj_set_hidden(s_lbl_bat, !vis);
    }
}

/* ---------- 소리 크기 바 (OSD) ---------- */
static void osd_apply(int vol)
{
    if (s_osd == NULL) {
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
    lv_obj_move_foreground(s_osd);
    s_osd_until_us = now_us() + (int64_t)VOLUME_OSD_MS * 1000;
}

typedef struct {
    int vol;
} osd_cmd_t;

static void osd_async_cb(void *arg)
{
    osd_cmd_t *c = (osd_cmd_t *)arg;
    osd_apply(c->vol);
    free(c);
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
    osd_cmd_t *c = (osd_cmd_t *)malloc(sizeof(*c));
    if (c == NULL) {
        return false;
    }
    c->vol = vol;
    lv_lock();
    const lv_result_t r = lv_async_call(osd_async_cb, c);
    lv_unlock();
    if (r != LV_RESULT_OK) {
        free(c);
        return false;
    }
    return true;
}

/* ---------- 터치: 재생 중단 + 팝업 닫기 ---------- */
/* 알림·브리핑 재생 중이거나 팝업이 떠 있을 때만 중단한다 (v2.0.7: 백색소음 제거 — 잠꼬대 녹음은 화면 터치와 무관) */
static bool playback_should_abort(void)
{
    const bp_state_t st = brief_player_state();
    return s_popup_shown || brief_player_is_busy() || st == BP_ALERT || st == BP_BRIEF || st == BP_DING;
}

static void screen_pressed_cb(lv_event_t *e)
{
    if (lv_event_get_target(e) != lv_screen_active()) {
        return;
    }
    /* v2.0.11: 수면 중이거나 아침(04:00~13:00) 조작이면 수면 밝기 잠금을 풀고 10초 동안 기본 밝기(최소 70%)로 켠다 */
    if (s_sleeping || csi_motion_morning_hours()) {
        ui_touch_boost(TOUCH_BOOST_MS);
    }
    if (playback_should_abort()) {
        brief_player_abort(); /* 플래그만 세운다 (재생 태스크가 빠져나옴) */
    }
    if (s_popup_shown) {
        s_popup_shown = false;
        lv_obj_set_hidden(s_popup, true);
        s_bright_dirty = true;
    }
}

/* ---------- 100ms 타이머 (LVGL 태스크에서만 돈다) ---------- */
static void ui_timer_cb(lv_timer_t *t)
{
    (void)t;
    const int64_t now = now_us();

    /* 1) 다른 태스크가 넣은 팝업 요청 */
    if (s_popup_req_pending && s_req_mtx != NULL) {
        popup_req_t req;
        xSemaphoreTake(s_req_mtx, pdMS_TO_TICKS(20));
        req = s_popup_req;
        s_popup_req_pending = false;
        xSemaphoreGive(s_req_mtx);
        if (s_popup_title != NULL) {
            lv_label_set_text(s_popup_title, req.title[0] ? req.title : "알림");
            /* v2.0.6: 긴 귀가 안내(매출 분석·내일 날씨)는 16px 폰트로 바꿔 480×480 안에 들어오게 한다 */
            lv_obj_set_style_text_font(s_popup_body, (strlen(req.body) > 700) ? &gonibot_font_hint16 : &gonibot_font_alert22, 0);
            lv_label_set_text(s_popup_body, req.body);
            lv_obj_set_hidden(s_popup, false);
            lv_obj_move_foreground(s_popup);
            s_popup_shown = true;
            s_popup_until_us = now + (int64_t)(req.ms ? req.ms : NTFY_POPUP_MS) * 1000;
            s_bright_dirty = true;
        }
    }

    /* 2) 팝업 30초 자동 복귀 */
    if (s_popup_shown && now >= s_popup_until_us) {
        s_popup_shown = false;
        lv_obj_set_hidden(s_popup, true);
        s_bright_dirty = true;
    }

    /* 3) 안내 문구 요청/만료 */
    if (s_note_req_pending && s_req_mtx != NULL) {
        char txt[64];
        uint32_t ms;
        xSemaphoreTake(s_req_mtx, pdMS_TO_TICKS(20));
        snprintf(txt, sizeof(txt), "%s", s_note_req);
        ms = s_note_req_ms;
        s_note_req_pending = false;
        xSemaphoreGive(s_req_mtx);
        snprintf(s_note_cur, sizeof(s_note_cur), "%s", txt);
        s_note_until_us = (txt[0] != '\0') ? (now + (int64_t)ms * 1000) : 0;
        deskclock_set_note(txt);
    } else if (s_note_cur[0] != '\0' && s_note_until_us != 0 && now >= s_note_until_us) {
        s_note_cur[0] = '\0';
        s_note_until_us = 0;
        deskclock_set_note("");
    }

    /* 4) OSD 만료 */
    if (s_osd != NULL && !lv_obj_is_hidden(s_osd) && s_osd_until_us != 0 && now >= s_osd_until_us) {
        s_osd_until_us = 0;
        lv_obj_set_hidden(s_osd, true);
    }

    /* 5) 수면 상태 반영 + 밝기·무드등 */
    if (s_sleeping_req != s_sleeping) {
        s_sleeping = s_sleeping_req;
        if (!s_sleeping) {
            s_lamp_req = false;
            s_lamp_until_us = 0;
        }
        s_bright_dirty = true;
    }
    if (!s_sleeping && s_lamp_req) {
        s_lamp_req = false;
    }
    if (s_lamp_req && now >= s_lamp_until_us) {
        s_lamp_req = false;
        s_bright_dirty = true;
    }
    brightness_apply();

    /* 6) 모션 반응 바 */
    int score = 0;
    bool active = false;
    csi_motion_peek(&score, &active);
    deskclock_set_motion(score, active);
}

/* ---------- 오버레이 생성 도우미 ---------- */
static lv_obj_t *make_layer(lv_obj_t *parent, bool clickable)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, clickable);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_size(o, 480, 480);
    lv_obj_set_pos(o, 0, 0);
    return o;
}

static void popup_clicked_cb(lv_event_t *e)
{
    (void)e;
    brief_player_abort(); /* 팝업 터치 → 알림 재생 즉시 중단 */
    s_popup_shown = false;
    lv_obj_set_hidden(s_popup, true);
    s_bright_dirty = true;
    ESP_LOGI(TAG, "알림 팝업 터치 → 재생 중단·팝업 닫기");
}

void ui_init(void)
{
    bright_cfg_load();
    if (s_req_mtx == NULL) {
        s_req_mtx = xSemaphoreCreateMutex();
    }
    s_ui_inited = true;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);
    lv_obj_add_event_cb(scr, screen_pressed_cb, LV_EVENT_CLICKED, NULL);

    /* 시계 레이어 */
    s_clock = make_layer(scr, false);
    deskclock_init(s_clock);
    analog_clock_init(s_clock); /* v2.0.9: 아날로그 36mm 스윕 시계 레이어 (clk_mode=1 일 때 표시) */

    /* 주황빛 무드등 오버레이 (수면 중 움직임 때만) */
    s_mood = lv_obj_create(scr);
    lv_obj_set_scrollable(s_mood, false);
    lv_obj_set_clickable(s_mood, false);
    lv_obj_set_style_radius(s_mood, 0, 0);
    lv_obj_set_style_border_width(s_mood, 0, 0);
    lv_obj_set_style_pad_all(s_mood, 0, 0);
    lv_obj_set_style_shadow_width(s_mood, 0, 0);
    lv_obj_set_style_bg_color(s_mood, lv_color_hex(0xFF8C1A), 0);
    lv_obj_set_style_bg_opa(s_mood, LV_OPA_30, 0);
    lv_obj_set_size(s_mood, 480, 480);
    lv_obj_set_pos(s_mood, 0, 0);
    lv_obj_set_hidden(s_mood, true);

    /* 상단 상태줄: Wi-Fi / SD / 버전 / 배터리
     * v2.0.2: 480×480 둥근 AMOLED 모서리(반지름 ~80px)에 왼쪽 위 글자가 안 잘리도록 안쪽·아래로 보정.
     *  - link: (16,10) → (40,24). 잉크 왼쪽 위가 (40,27) 이라 모서리 원(80,80,r80) 안쪽 여유 ~13px.
     *  - SD:   (72,12) → (104,26). SETUP(montserrat_16, 약 54px) 잉크 끝 ~94px → 간격 ~10px.
     *  - OK(25px)·WIFI ..(32px) 도 같은 자리라 모든 state 에서 안 겹치고 안 잘린다. */
    s_lbl_link = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_link, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(0x8A8A8A), 0);
    lv_label_set_text(s_lbl_link, "...");
    lv_obj_set_pos(s_lbl_link, 40, 24);

    s_lbl_sd = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_sd, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_sd, lv_color_hex(sd_store_ready() ? 0x4A9EFF : 0xFF4D4F), 0);
    lv_label_set_text(s_lbl_sd, "SD");
    lv_obj_set_pos(s_lbl_sd, 104, 26);

    s_lbl_ver = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_ver, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_ver, lv_color_hex(0x5A5A5A), 0);
    lv_label_set_text(s_lbl_ver, "v" FW_VERSION);
    lv_obj_align(s_lbl_ver, LV_ALIGN_TOP_MID, 0, 12);

    s_lbl_bat = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_bat, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_bat, lv_color_hex(0x8A8A8A), 0);
    lv_label_set_text(s_lbl_bat, "--%");
    lv_obj_align(s_lbl_bat, LV_ALIGN_TOP_RIGHT, -16, 10);

    /* 알림 팝업 (화면 전체 어둡게 + 카드) */
    s_popup = make_layer(scr, true);
    lv_obj_set_style_bg_color(s_popup, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_popup, LV_OPA_70, 0);
    lv_obj_add_event_cb(s_popup, popup_clicked_cb, LV_EVENT_CLICKED, NULL);
    s_popup_card = lv_obj_create(s_popup);
    lv_obj_set_scrollable(s_popup_card, false);
    lv_obj_set_clickable(s_popup_card, false);
    lv_obj_set_style_radius(s_popup_card, 22, 0);
    lv_obj_set_style_bg_color(s_popup_card, lv_color_hex(0x111317), 0);
    lv_obj_set_style_bg_opa(s_popup_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_popup_card, 2, 0);
    lv_obj_set_style_border_color(s_popup_card, lv_color_hex(0xFFB020), 0);
    lv_obj_set_style_pad_all(s_popup_card, 20, 0);
    lv_obj_set_style_pad_row(s_popup_card, 10, 0);
    lv_obj_set_width(s_popup_card, 430);
    lv_obj_set_height(s_popup_card, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(s_popup_card, 456, 0); /* v2.0.6: 긴 본문도 화면 밖으로 넘치지 않게 막는다 */
    lv_obj_align(s_popup_card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_layout(s_popup_card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_popup_card, LV_FLEX_FLOW_COLUMN);

    s_popup_title = lv_label_create(s_popup_card);
    lv_obj_set_style_text_font(s_popup_title, &gonibot_font_alert22, 0);
    lv_obj_set_style_text_color(s_popup_title, lv_color_hex(0xFFC247), 0);
    lv_obj_set_clickable(s_popup_title, false);
    lv_obj_set_width(s_popup_title, 390);
    lv_label_set_long_mode(s_popup_title, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(s_popup_title, "알림");

    s_popup_body = lv_label_create(s_popup_card);
    lv_obj_set_style_text_font(s_popup_body, &gonibot_font_alert22, 0);
    lv_obj_set_style_text_color(s_popup_body, lv_color_hex(0xF2F4F8), 0);
    lv_obj_set_clickable(s_popup_body, false);
    lv_obj_set_width(s_popup_body, 390);
    lv_label_set_long_mode(s_popup_body, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(s_popup_body, "");

    lv_obj_set_hidden(s_popup, true);

    /* 소리 크기 바 (OSD) */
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
    lv_obj_set_hidden(s_osd, true);

    s_last_link[0] = '\0';
    s_last_bat[0] = '\0';

    ui_status_bar_visible(analog_clock_mode() == 0); /* v2.0.9: 부팅 시 아날로그 모드면 상태줄 숨김 */

    lv_timer_create(ui_timer_cb, UI_TICK_MS, NULL);
    lv_obj_invalidate(scr);
    s_bright_dirty = true;
    brightness_apply();

    ESP_LOGI(TAG, "화면 준비 완료 (탁상시계 + 모션 바 + 팝업/무드등 오버레이 v%s)", FW_VERSION);
}

void ui_set_link(int state)
{
    if (s_lbl_sd != NULL) {
        const bool on_sd = sd_store_ready();
        if (s_sd_lbl_on != (int8_t)(on_sd ? 1 : 0)) {
            s_sd_lbl_on = on_sd ? 1 : 0;
            lv_obj_set_style_text_color(s_lbl_sd, lv_color_hex(on_sd ? 0x4A9EFF : 0xFF4D4F), 0);
        }
    }
    if (s_lbl_link == NULL) {
        return;
    }
    char buf[40];
    uint32_t color;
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
    s_bat_percent = percent; /* v2.0.10: 상태줄 라벨과 별개로 항상 캐시 */
    const bool prev_vbus = s_bat_vbus;
    s_bat_charging = charging; /* v2.0.11: 아날로그 HUD 충전 표시용 캐시 (추가 I2C 읽기 없음) */
    s_bat_vbus = vbus;
    if (s_bat_seen && !prev_vbus && vbus) {
        /* v2.0.11: 충전선이 새로 연결되는 순간 짧은 '충전 연결' 팝업 — 수면 중에는 소리 없이 조용히 표시 */
        ui_show_popup("충전 연결", charging ? "충전 중입니다" : "USB 전원 연결됨", CHARGING_POPUP_MS);
        if (!s_sleeping && !brief_player_is_busy()) {
            brief_player_play_dingdong();
        }
        ESP_LOGI(TAG, "충전선 연결 → '충전 연결' 팝업 (%s)", s_sleeping ? "수면 중 · 무음" : "딩동");
    }
    s_bat_seen = true;
    if (s_lbl_bat == NULL) {
        return;
    }
    char buf[32];
    uint32_t color = 0x8A8A8A;
    if (charging) {
        if (percent < 0) {
            snprintf(buf, sizeof(buf), LV_SYMBOL_CHARGE " --%%");
        } else {
            snprintf(buf, sizeof(buf), LV_SYMBOL_CHARGE " %d%%", percent);
        }
        color = 0x3DDC84;
    } else if (vbus) {
        if (percent < 0) {
            snprintf(buf, sizeof(buf), LV_SYMBOL_USB " --%%");
        } else {
            snprintf(buf, sizeof(buf), LV_SYMBOL_USB " %d%%", percent);
        }
        color = 0x55C8FF;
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

/* v2.0.10: 마지막으로 읽은 배터리 잔량 — LVGL 태스크의 1초 상태 타이머가 ui_set_battery 로 채운다. 모르면 -1. */
int ui_battery_percent(void)
{
    return s_bat_percent;
}

/* v2.0.11: 마지막 충전 중 여부 캐시 — ui_set_battery 가 채우고 아날로그 HUD 가 읽는다 (추가 I2C 없음) */
bool ui_battery_charging(void)
{
    return s_bat_charging;
}

/* v2.0.11: 마지막 USB 전원(vbus) 연결 여부 캐시 — ui_set_battery 가 채운다 */
bool ui_battery_vbus(void)
{
    return s_bat_vbus;
}

void ui_set_ip(const char *ip)
{
    /* v2.0.1: CONNECTING(1) 중에는 "Wi-Fi SETUP" 이 아니라 "Wi-Fi 연결 중..." 을 보여 준다.
     *  (v2.0.0 은 state != CONNECTED 이면 모두 SETUP 문구라 연결 중에도 SETUP · 192.168.4.1 이 떠서 오해를 낳았다) */
    deskclock_set_link(ip, wifi_mgr_state() == WIFI_MGR_SETUP);
}

void ui_set_note(const char *note)
{
    snprintf(s_note_cur, sizeof(s_note_cur), "%s", (note != NULL) ? note : "");
    s_note_until_us = 0;
    deskclock_set_note(s_note_cur);
}
