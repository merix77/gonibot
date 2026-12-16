/* 고니봇 화면: 눈 + 상단 상태바(Wi-Fi/배터리/버전) + 하단 IP 한 줄 */
#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "app_config.h"
#include "eye.h"

static const char *TAG = "ui";

static lv_obj_t *s_lbl_link;
static lv_obj_t *s_lbl_bat;
static lv_obj_t *s_lbl_ver;
static lv_obj_t *s_lbl_bottom;

static char s_last_link[40];
static char s_last_bat[24];
static char s_last_ip[40];
static char s_last_note[64];

static void screen_pressed_cb(lv_event_t *e)
{
    (void)e;
    eye_react();
}

void ui_init(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);
    lv_obj_add_event_cb(scr, screen_pressed_cb, LV_EVENT_PRESSED, NULL);

    eye_init(scr);

    /* 상단 왼쪽: Wi-Fi 상태 */
    s_lbl_link = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_link, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(0x8A8A8A), 0);
    lv_label_set_text(s_lbl_link, LV_SYMBOL_WIFI);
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

    /* 하단: IP / 안내 한 줄 */
    s_lbl_bottom = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lbl_bottom, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bottom, lv_color_hex(0x4A4A4A), 0);
    lv_label_set_text(s_lbl_bottom, "");
    lv_obj_align(s_lbl_bottom, LV_ALIGN_BOTTOM_MID, 0, -8);

    s_last_link[0] = '\0';
    s_last_bat[0] = '\0';
    s_last_ip[0] = '\0';
    s_last_note[0] = '\0';

    ESP_LOGI(TAG, "화면 준비 완료");
}

void ui_set_link(int state)
{
    char buf[40];
    uint32_t color;
    switch (state) {
    case 2:
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " OK");
        color = 0x3DDC84;
        break;
    case 1:
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " ..");
        color = 0x9A9A9A;
        break;
    default:
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " SETUP");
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
    char buf[40];
    if (ip == NULL || ip[0] == '\0') {
        buf[0] = '\0';
    } else {
        snprintf(buf, sizeof(buf), "%s", ip);
    }
    if (strcmp(buf, s_last_ip) == 0) {
        return;
    }
    snprintf(s_last_ip, sizeof(s_last_ip), "%s", buf);
    if (s_last_note[0] == '\0') {
        lv_label_set_text(s_lbl_bottom, buf);
    }
}

void ui_set_note(const char *note)
{
    const char *n = (note == NULL) ? "" : note;
    if (strcmp(n, s_last_note) == 0) {
        return;
    }
    snprintf(s_last_note, sizeof(s_last_note), "%s", n);
    if (n[0] != '\0') {
        lv_label_set_text(s_lbl_bottom, n);
    } else {
        lv_label_set_text(s_lbl_bottom, s_last_ip);
    }
}
