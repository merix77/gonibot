/*
 * 고니봇 v0.3.0 — 마감·납품 알림 배지 + 상세 화면
 *
 * 시계 화면 배치 (480x480):
 *   상태줄(y 10~30) 아래, 초대형 시계 잉크(y 103~244) 위의 빈 띠 y=38~74 에 알약 배지를 둔다.
 *   (v0.4.12에서 작은 눈이 빠지고 시계가 184px로 커져도 이 띠는 그대로다.)
 *
 * 알림 상세 화면 (상단 상태줄 아래부터):
 *   [알림 상세]  (12-17 11:08 기준)
 *   미입력 매출
 *     제일 12/16
 *     곤이네 12/14~16
 *   예정 납품
 *   ┌ 12/18 · 오늘, 한식뷔페 ────────┐
 *   │ 4건 · 45.0kg                  │
 *   └───────────────────────────────┘
 *   화면을 누르면 시계로 돌아갑니다
 */
#include "alerts.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "lvgl.h"

#include "fonts/gonibot_fonts.h"
#include "timesync.h"

static const char *TAG = "alerts";

#define SCR_W 480

/* ---- 시계 화면 배지 ---- */
#define PILL_Y      38
#define PILL_H      36
#define PILL_PAD_X  16
#define PILL_GAP    16 /* v0.6.0: 터치 영역을 좌우로 4px씩 넓혀도(ext click) 겹치지 않게 10→16 */
#define PILL_EXT_CLICK 4 /* v0.6.0: 알약 바깥 4px까지 터치 인정 → 터치 영역 높이 36+8 = 44px (손가락 최소 44px) */

/* ---- 알림 상세 화면 ---- */
/* 상단 y 10~30은 ui.c의 상태줄(OK / v0.3.0 / 배터리)이 항상 그 위에 그려지므로 비워 둔다 */
#define AL_TITLE_Y      40
#define AL_UPDATED_Y    71
#define AL_MISS_HDR_X   28
#define AL_MISS_HDR_Y   104
#define AL_MISS_X       40
#define AL_MISS_Y0      134
#define AL_MISS_STEP    31
#define AL_DELIV_HDR_X  28
#define AL_DELIV_HDR_Y  232
#define AL_CARD_X       28
#define AL_CARD_W       424
#define AL_CARD_H       78
#define AL_CARD_Y0      262
#define AL_CARD_STEP    86
#define AL_CARD_PAD_X   18
#define AL_CARD_L1_Y    4
#define AL_CARD_L2_Y    42
#define AL_HINT_Y       (-14)

#define COL_PILL_MISS     0xFF8A1E
#define COL_PILL_MISS_TX  0x1E0E00
#define COL_PILL_DELIV    0x1E88E5
#define COL_PILL_DELIV_TX 0xFFFFFF
#define COL_PILL_OK       0x2E9E5B
#define COL_PILL_OK_TX    0xFFFFFF

#define COL_TITLE      0xF2E2B0
#define COL_SUB        0x8A8A92
#define COL_MISS_HDR   0xFF9A3C
#define COL_DELIV_HDR  0x55C8FF
#define COL_TEXT       0xF2F2F5
#define COL_DIM        0x8A8A92
#define COL_CARD_BG    0x0F1B2A
#define COL_CARD_BD    0x1E4A6E
#define COL_CARD_L1    0xE8F1FF
#define COL_CARD_L2    0x55D0FF
#define COL_HINT       0x6E6E78

enum { PILL_MISS = 0, PILL_DELIV = 1, PILL_OK = 2, PILL_NUM = 3 };

static lv_obj_t *s_pill[PILL_NUM];

static lv_obj_t *s_al_updated;
static lv_obj_t *s_al_miss[3];
static lv_obj_t *s_al_card[2];
static lv_obj_t *s_al_card_l1[2];
static lv_obj_t *s_al_card_l2[2];

static uint32_t s_detail_gen = 0;
static bool s_detail_done = false;

/* 배지 마지막으로 그린 내용 (같으면 LVGL을 다시 건드리지 않는다) */
static struct {
    char miss[48];
    char deliv[72];
    char ok[24];
    bool vis[PILL_NUM];
} s_badge_last;

/* ---------- 공통 위젯 ---------- */

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_clickable(lbl, false);
    return lbl;
}

static lv_obj_t *make_pill(lv_obj_t *parent, lv_event_cb_t badge_cb, int code)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_scrollable(p, false);
    lv_obj_set_style_radius(p, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_outline_width(p, 0, 0);
    lv_obj_set_style_shadow_width(p, 0, 0);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(COL_PILL_MISS), 0);
    lv_obj_set_size(p, 10, PILL_H);
    lv_obj_set_clickable(p, true);
    /* v0.6.0: 터치 영역을 바깥 4px까지 늘려 높이 44px 확보(시각 크기는 그대로 36px).
     *  이벤트는 화면(screen_pressed_cb)과 같은 LV_EVENT_CLICKED로 통일한다 —
     *  손을 떼는 순간 한 번만 발생하므로, PRESSED에서 화면을 숨길 때 생기던
     *  "배지를 눌렀는데 화면 자체 터치로도 잡혀 눈 화면으로 넘어가는" 겹침이 없다. */
    lv_obj_set_ext_click_area(p, PILL_EXT_CLICK);
    lv_obj_add_event_cb(p, badge_cb, LV_EVENT_CLICKED, (void *)(intptr_t)code);

    lv_obj_t *lbl = lv_label_create(p);
    lv_obj_set_style_text_font(lbl, &gonibot_font_alert22, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_clickable(lbl, false);
    lv_label_set_text(lbl, "");

    lv_obj_set_hidden(p, true);
    return p;
}

static lv_obj_t *make_card(lv_obj_t *parent, int index)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_scrollable(card, false);
    lv_obj_set_clickable(card, false);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(COL_CARD_BG), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(COL_CARD_BD), 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_size(card, AL_CARD_W, AL_CARD_H);
    lv_obj_set_pos(card, AL_CARD_X, AL_CARD_Y0 + index * AL_CARD_STEP);

    const int lw = AL_CARD_W - 2 * AL_CARD_PAD_X;
    lv_obj_t *l1 = make_label(card, &gonibot_font_alert22, COL_CARD_L1);
    lv_obj_set_width(l1, lw);
    lv_label_set_long_mode(l1, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_pos(l1, AL_CARD_PAD_X, AL_CARD_L1_Y);

    lv_obj_t *l2 = make_label(card, &gonibot_font_alert22, COL_CARD_L2);
    lv_obj_set_width(l2, lw);
    lv_label_set_long_mode(l2, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_pos(l2, AL_CARD_PAD_X, AL_CARD_L2_Y);

    s_al_card_l1[index] = l1;
    s_al_card_l2[index] = l2;
    lv_obj_set_hidden(card, true);
    return card;
}

/* ---------- 초기화 ---------- */

void alerts_init(lv_obj_t *clock_layer, lv_obj_t *alert_layer, lv_event_cb_t badge_cb)
{
    /* 시계 화면 배지 3개 (미입력=0 · 납품=1 · OK=2) — code는 badge_cb의 user_data로 넘긴다 */
    for (int i = 0; i < PILL_NUM; i++) {
        s_pill[i] = make_pill(clock_layer, badge_cb, i);
    }
    memset(&s_badge_last, 0, sizeof(s_badge_last));

    /* 알림 상세 레이어 */
    lv_obj_t *title = make_label(alert_layer, &gonibot_font_alert22, COL_TITLE);
    lv_label_set_text(title, "알림 상세");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, AL_TITLE_Y);

    s_al_updated = make_label(alert_layer, &gonibot_font_hint16, COL_SUB);
    lv_label_set_text(s_al_updated, "");
    lv_obj_align(s_al_updated, LV_ALIGN_TOP_MID, 0, AL_UPDATED_Y);

    lv_obj_t *miss_hdr = make_label(alert_layer, &gonibot_font_alert22, COL_MISS_HDR);
    lv_label_set_text(miss_hdr, "미입력 매출");
    lv_obj_set_pos(miss_hdr, AL_MISS_HDR_X, AL_MISS_HDR_Y);

    for (int i = 0; i < 3; i++) {
        s_al_miss[i] = make_label(alert_layer, &gonibot_font_alert22, COL_TEXT);
        lv_obj_set_width(s_al_miss[i], SCR_W - 2 * AL_MISS_X);
        lv_label_set_long_mode(s_al_miss[i], LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(s_al_miss[i], "");
        lv_obj_set_pos(s_al_miss[i], AL_MISS_X, AL_MISS_Y0 + i * AL_MISS_STEP);
        lv_obj_set_hidden(s_al_miss[i], true);
    }

    lv_obj_t *deliv_hdr = make_label(alert_layer, &gonibot_font_alert22, COL_DELIV_HDR);
    lv_label_set_text(deliv_hdr, "예정 납품");
    lv_obj_set_pos(deliv_hdr, AL_DELIV_HDR_X, AL_DELIV_HDR_Y);

    for (int i = 0; i < 2; i++) {
        s_al_card[i] = make_card(alert_layer, i);
    }

    lv_obj_t *hint = make_label(alert_layer, &gonibot_font_hint16, COL_HINT);
    lv_label_set_text(hint, "화면을 누르면 시계로 돌아갑니다");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, AL_HINT_Y);

    s_detail_gen = 0;
    s_detail_done = false;
    ESP_LOGI(TAG, "알림 배지·상세 화면 준비 완료");
}

/* ---------- 배지 ---------- */

static bool parse_md(const char *s, int *m, int *d)
{
    if (s == NULL) {
        return false;
    }
    return sscanf(s, "%d/%d", m, d) == 2;
}

/* 배지 문구 계산 */
static void compute_badges(const status_snapshot_t *st, char *miss, size_t miss_len,
                           char *deliv, size_t deliv_len, char *ok, size_t ok_len,
                           bool *show_miss, bool *show_deliv, bool *show_ok)
{
    miss[0] = deliv[0] = ok[0] = '\0';
    *show_miss = *show_deliv = *show_ok = false;

    if (!st->valid) {
        return; /* 아직 받은 데이터가 없으면 배지를 띄우지 않는다 */
    }

    if (st->missing_total > 0) {
        snprintf(miss, miss_len, "마감 미입력 %d", st->missing_total);
        *show_miss = true;
    }

    if (st->delivery_total > 0 && st->delivery_count > 0) {
        const char *date = st->deliveries[0].date;
        int cnt = 0;
        for (int i = 0; i < st->delivery_count; i++) {
            if (strcmp(st->deliveries[i].date, date) == 0) {
                cnt += st->deliveries[i].count;
            }
        }
        if (cnt <= 0) {
            cnt = st->delivery_count;
        }

        int m = 0, d = 0;
        int today_m = -1, today_d = -1, tom_m = -1, tom_d = -1;
        if (timesync_valid()) {
            struct tm t;
            timesync_kst_tm(&t);
            today_m = t.tm_mon + 1;
            today_d = t.tm_mday;
            const time_t tt = time(NULL) + 9 * 3600 + 86400;
            struct tm t2;
            gmtime_r(&tt, &t2);
            tom_m = t2.tm_mon + 1;
            tom_d = t2.tm_mday;
        }

        if (parse_md(date, &m, &d) && m == today_m && d == today_d) {
            snprintf(deliv, deliv_len, "오늘 납품 %d건", cnt);
        } else if (parse_md(date, &m, &d) && m == tom_m && d == tom_d) {
            snprintf(deliv, deliv_len, "내일 납품 %d건", cnt);
        } else if (date[0] != '\0') {
            snprintf(deliv, deliv_len, "%s 납품 %d건", date, cnt);
        } else {
            snprintf(deliv, deliv_len, "납품 %d건", cnt);
        }
        *show_deliv = true;
    }

    if (!*show_miss && !*show_deliv) {
        snprintf(ok, ok_len, "오늘 일정 OK");
        *show_ok = true;
    }
}

static void pill_render(lv_obj_t *pill, const char *text, uint32_t bg, uint32_t fg, int *out_w)
{
    lv_obj_t *lbl = lv_obj_get_child(pill, 0);
    lv_obj_set_style_bg_color(pill, lv_color_hex(bg), 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(fg), 0);
    lv_label_set_text(lbl, text);

    lv_point_t sz;
    lv_text_get_size(&sz, text, &gonibot_font_alert22, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int w = sz.x + 2 * PILL_PAD_X;
    lv_obj_set_size(pill, w, PILL_H);
    lv_obj_set_pos(lbl, PILL_PAD_X, (PILL_H - sz.y) / 2);
    if (out_w != NULL) {
        *out_w = w;
    }
}

static void badges_update(const status_snapshot_t *st)
{
    char miss[48], deliv[72], ok[24];
    bool show_miss, show_deliv, show_ok;
    compute_badges(st, miss, sizeof(miss), deliv, sizeof(deliv), ok, sizeof(ok),
                   &show_miss, &show_deliv, &show_ok);

    if (strcmp(miss, s_badge_last.miss) == 0 && strcmp(deliv, s_badge_last.deliv) == 0 &&
        strcmp(ok, s_badge_last.ok) == 0 && show_miss == s_badge_last.vis[PILL_MISS] &&
        show_deliv == s_badge_last.vis[PILL_DELIV] && show_ok == s_badge_last.vis[PILL_OK]) {
        return; /* 바뀐 것이 없다 */
    }

    snprintf(s_badge_last.miss, sizeof(s_badge_last.miss), "%s", miss);
    snprintf(s_badge_last.deliv, sizeof(s_badge_last.deliv), "%s", deliv);
    snprintf(s_badge_last.ok, sizeof(s_badge_last.ok), "%s", ok);

    int w[2] = {0, 0};
    lv_obj_t *vis[2] = {NULL, NULL};
    int n = 0;

    if (show_miss) {
        pill_render(s_pill[PILL_MISS], miss, COL_PILL_MISS, COL_PILL_MISS_TX, &w[n]);
        vis[n++] = s_pill[PILL_MISS];
    }
    if (show_deliv) {
        pill_render(s_pill[PILL_DELIV], deliv, COL_PILL_DELIV, COL_PILL_DELIV_TX, &w[n]);
        vis[n++] = s_pill[PILL_DELIV];
    }
    if (show_ok) {
        pill_render(s_pill[PILL_OK], ok, COL_PILL_OK, COL_PILL_OK_TX, &w[0]);
        vis[0] = s_pill[PILL_OK];
        n = 1;
    }

    int total = 0;
    for (int i = 0; i < n; i++) {
        total += w[i] + (i > 0 ? PILL_GAP : 0);
    }
    int x = (SCR_W - total) / 2;
    for (int i = 0; i < n; i++) {
        lv_obj_set_pos(vis[i], x, PILL_Y);
        x += w[i] + PILL_GAP;
    }

    lv_obj_set_hidden(s_pill[PILL_MISS], !show_miss);
    lv_obj_set_hidden(s_pill[PILL_DELIV], !show_deliv);
    lv_obj_set_hidden(s_pill[PILL_OK], !show_ok);

    s_badge_last.vis[PILL_MISS] = show_miss;
    s_badge_last.vis[PILL_DELIV] = show_deliv;
    s_badge_last.vis[PILL_OK] = show_ok;
}

/* ---------- 상세 화면 ---------- */

static void detail_update(const status_snapshot_t *st, bool force)
{
    if (!force && s_detail_done && s_detail_gen == st->gen) {
        return;
    }
    s_detail_done = true;
    s_detail_gen = st->gen;

    /* 기준 시각: gist의 updated 문자열 우선, 없으면 마지막 성공 시각(KST) */
    char up[48] = "";
    if (st->updated[0] != '\0') {
        snprintf(up, sizeof(up), "%s 기준", st->updated);
    } else if (st->fetched_epoch > 0) {
        const time_t t = (time_t)st->fetched_epoch + 9 * 3600;
        struct tm tm;
        gmtime_r(&t, &tm);
        snprintf(up, sizeof(up), "%02d-%02d %02d:%02d 기준", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    }
    lv_label_set_text(s_al_updated, up);

    /* 미입력 매출 목록 */
    for (int i = 0; i < 3; i++) {
        char buf[64];
        if (st->missing_total == 0) {
            if (i == 0) {
                lv_label_set_text(s_al_miss[0], "없음");
                lv_obj_set_style_text_color(s_al_miss[0], lv_color_hex(COL_DIM), 0);
                lv_obj_set_hidden(s_al_miss[0], false);
            } else {
                lv_obj_set_hidden(s_al_miss[i], true);
            }
            continue;
        }
        if (i == 2 && st->missing_total > 3) {
            snprintf(buf, sizeof(buf), "+ 외 %d곳", st->missing_total - 2);
            lv_label_set_text(s_al_miss[i], buf);
            lv_obj_set_style_text_color(s_al_miss[i], lv_color_hex(COL_DIM), 0);
            lv_obj_set_hidden(s_al_miss[i], false);
        } else if (i < st->missing_count) {
            lv_label_set_text(s_al_miss[i], st->missing[i]);
            lv_obj_set_style_text_color(s_al_miss[i], lv_color_hex(COL_TEXT), 0);
            lv_obj_set_hidden(s_al_miss[i], false);
        } else {
            lv_obj_set_hidden(s_al_miss[i], true);
        }
    }

    /* 예정 납품 카드 */
    if (st->delivery_total == 0 || st->delivery_count == 0) {
        lv_label_set_text(s_al_card_l1[0], "없음");
        lv_obj_set_style_text_color(s_al_card_l1[0], lv_color_hex(COL_DIM), 0);
        lv_label_set_text(s_al_card_l2[0], "");
        lv_obj_set_hidden(s_al_card[0], false);
        lv_obj_set_hidden(s_al_card[1], true);
    } else {
        char l1[96], l2[48];
        const status_delivery_t *d = &st->deliveries[0];
        if (d->date[0] != '\0' && d->client[0] != '\0') {
            snprintf(l1, sizeof(l1), "%s · %s", d->date, d->client);
        } else if (d->client[0] != '\0') {
            snprintf(l1, sizeof(l1), "%s", d->client);
        } else {
            snprintf(l1, sizeof(l1), "%s", d->date);
        }
        if (d->count > 0) {
            snprintf(l2, sizeof(l2), "%d건 · %.1fkg", d->count, (double)d->kg);
        } else {
            snprintf(l2, sizeof(l2), "%.1fkg", (double)d->kg);
        }
        lv_label_set_text(s_al_card_l1[0], l1);
        lv_obj_set_style_text_color(s_al_card_l1[0], lv_color_hex(COL_CARD_L1), 0);
        lv_label_set_text(s_al_card_l2[0], l2);
        lv_obj_set_hidden(s_al_card[0], false);

        if (st->delivery_total >= 2) {
            if (st->delivery_total > 2) {
                snprintf(l1, sizeof(l1), "+ 외 %d건", st->delivery_total - 1);
                lv_label_set_text(s_al_card_l1[1], l1);
                lv_obj_set_style_text_color(s_al_card_l1[1], lv_color_hex(COL_DIM), 0);
                lv_label_set_text(s_al_card_l2[1], "");
            } else {
                d = &st->deliveries[1];
                if (d->date[0] != '\0' && d->client[0] != '\0') {
                    snprintf(l1, sizeof(l1), "%s · %s", d->date, d->client);
                } else if (d->client[0] != '\0') {
                    snprintf(l1, sizeof(l1), "%s", d->client);
                } else {
                    snprintf(l1, sizeof(l1), "%s", d->date);
                }
                if (d->count > 0) {
                    snprintf(l2, sizeof(l2), "%d건 · %.1fkg", d->count, (double)d->kg);
                } else {
                    snprintf(l2, sizeof(l2), "%.1fkg", (double)d->kg);
                }
                lv_label_set_text(s_al_card_l1[1], l1);
                lv_obj_set_style_text_color(s_al_card_l1[1], lv_color_hex(COL_CARD_L1), 0);
                lv_label_set_text(s_al_card_l2[1], l2);
            }
            lv_obj_set_hidden(s_al_card[1], false);
        } else {
            lv_obj_set_hidden(s_al_card[1], true);
        }
    }
}

void alerts_update(const status_snapshot_t *st)
{
    if (st == NULL) {
        return;
    }
    badges_update(st);
    detail_update(st, false);
}
