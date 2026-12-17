/*
 * 고니봇 화면 두 모드
 *   시계 모드 : 탁상시계 화면(작은 눈 + 큰 시계 + 날짜 + 날씨)
 *   큰 눈 모드: v0.1.0처럼 화면 가득 큰 눈 2개 + 터치마다 표정
 *
 * - 시계 모드에서 화면을 누르면 큰 눈 모드로 깨어난다.
 * - 큰 눈 모드에서 10초 동안 터치가 없으면 시계 모드로 돌아간다.
 * - 상단 상태줄(OK/SETUP, 버전, 배터리)은 두 모드 모두에서 보인다.
 */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "lvgl.h"

#include "app_config.h"
#include "deskclock.h"
#include "eye.h"
#include "wifi_mgr.h"

static const char *TAG = "ui";

#define IDLE_BACK_MS 10000
#define IDLE_TICK_MS 200

static lv_obj_t *s_clock;
static lv_obj_t *s_face;

static lv_obj_t *s_lbl_link;
static lv_obj_t *s_lbl_bat;
static lv_obj_t *s_lbl_ver;

static char s_last_link[40];
static char s_last_bat[24];

static ui_mode_t s_mode = UI_MODE_CLOCK;
static uint32_t s_last_touch;

static void apply_mode(void)
{
    if (s_clock == NULL || s_face == NULL) {
        return;
    }
    if (s_mode == UI_MODE_FACE) {
        lv_obj_set_hidden(s_clock, true);
        lv_obj_set_hidden(s_face, false);
        eye_wake();
        ESP_LOGI(TAG, "큰 눈 모드 (터치하면 표정이 바뀝니다)");
    } else {
        lv_obj_set_hidden(s_face, true);
        lv_obj_set_hidden(s_clock, false);
        ESP_LOGI(TAG, "탁상시계 모드");
    }
}

void ui_set_mode(ui_mode_t mode)
{
    s_last_touch = lv_tick_get();
    if (mode == s_mode) {
        apply_mode();
        return;
    }
    s_mode = mode;
    apply_mode();
}

ui_mode_t ui_get_mode(void)
{
    return s_mode;
}

static void screen_pressed_cb(lv_event_t *e)
{
    (void)e;
    s_last_touch = lv_tick_get();
    if (s_mode == UI_MODE_CLOCK) {
        ui_set_mode(UI_MODE_FACE);
    } else {
        eye_react();
    }
}

static void idle_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_mode == UI_MODE_FACE && (lv_tick_get() - s_last_touch) >= IDLE_BACK_MS) {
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

void ui_init(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);
    lv_obj_add_event_cb(scr, screen_pressed_cb, LV_EVENT_PRESSED, NULL);

    /* 시계 모드 레이어 */
    s_clock = make_layer(scr);
    deskclock_init(s_clock);
    eye_mini_init(s_clock);

    /* 큰 눈 모드 레이어 (처음에는 숨김) */
    s_face = make_layer(scr);
    eye_init(s_face);
    lv_obj_set_hidden(s_face, true);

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

    /* 상단 오른쪽: 배터리 */
    s_lbl_bat = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_bat, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_bat, lv_color_hex(0x8A8A8A), 0);
    lv_label_set_text(s_lbl_bat, "--%");
    lv_obj_align(s_lbl_bat, LV_ALIGN_TOP_RIGHT, -16, 10);

    s_last_link[0] = '\0';
    s_last_bat[0] = '\0';
    s_last_touch = lv_tick_get();

    lv_timer_create(idle_timer_cb, IDLE_TICK_MS, NULL);

    ESP_LOGI(TAG, "화면 준비 완료 (탁상시계 모드 v%s)", FW_VERSION);
}

void ui_set_link(int state)
{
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

void ui_set_battery(int percent, bool charging)
{
    char buf[24];
    if (percent < 0) {
        snprintf(buf, sizeof(buf), "%s", charging ? "--+" : "--%");
    } else {
        snprintf(buf, sizeof(buf), "%d%%%s", percent, charging ? "+" : "");
    }
    if (strcmp(buf, s_last_bat) == 0) {
        return;
    }
    snprintf(s_last_bat, sizeof(s_last_bat), "%s", buf);
    lv_label_set_text(s_lbl_bat, buf);

    uint32_t color = 0x8A8A8A;
    if (percent >= 0) {
        if (percent <= 15) {
            color = 0xFF5A4A;
        } else if (percent <= 35) {
            color = 0xFFB020;
        } else {
            color = 0xC8C8C8;
        }
    }
    lv_obj_set_style_text_color(s_lbl_bat, lv_color_hex(color), 0);
}

void ui_set_ip(const char *ip)
{
    deskclock_set_link(ip, wifi_mgr_state() != WIFI_MGR_CONNECTED);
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
    if (c->expr >= 0) {
        /* 표정을 보여 주려면 큰 눈 모드여야 한다 */
        if (ui_get_mode() != UI_MODE_FACE) {
            ui_set_mode(UI_MODE_FACE);
        }
        eye_set_expression((eye_expr_t)c->expr, 6000);
    }
    if (c->note != NULL) {
        deskclock_set_note(c->note);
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

static bool post_cmd(int expr, int color, int mode, const char *note)
{
    ui_cmd_t *c = (ui_cmd_t *)malloc(sizeof(*c));
    if (c == NULL) {
        return false;
    }
    c->expr = expr;
    c->color = color;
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
        ui_cmd_t c = {.expr = expr, .color = color, .mode = mode, .note = NULL};
        cmd_apply(&c); /* 스프라이트를 지금 바로 다시 그리고 invalidate까지 한다 */
        ui_unlock();
        return true;
    }
    ESP_LOGW(TAG, "LVGL 락 500ms 시간 초과 → lv_async_call로 예약");
    return post_cmd(expr, color, mode, NULL);
}

bool ui_apply_mode(int mode)
{
    if (ui_lock(500)) {
        ui_set_mode((ui_mode_t)mode);
        ui_unlock();
        return true;
    }
    ESP_LOGW(TAG, "LVGL 락 500ms 시간 초과 → lv_async_call로 예약");
    return post_cmd(-1, -1, mode, NULL);
}

void ui_post_note(const char *note)
{
    if (ui_lock(100)) {
        deskclock_set_note(note);
        ui_unlock();
        return;
    }
    if (!post_cmd(-1, -1, -1, (note == NULL) ? "" : note)) {
        ESP_LOGW(TAG, "화면 안내 문구 예약 실패");
    }
}
