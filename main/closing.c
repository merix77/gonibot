/*
 * 고니봇 v0.6.0 — 퇴근 전 마감 체크 화면
 *
 * 시계 화면 위쪽 왼쪽 배지('마감 미입력 N', v0.5.0의 [마감 체크] 버튼을 대신함)을 누르면 열리는 레이어.
 * (웹 화면 모드의 📋 마감 체크, POST /api/mode?m=check 로도 열린다.)
 *
 *    퇴근 전 마감 체크                 (y 40)
 *    12월 18일 금요일 · 12-18 08:54 기준  (y 71)
 *    ┌────────────────────────────────┐
 *    │ [✓] 제일축산 마감 입력            │  y 108
 *    │     미입력 남음 12/16~17          │
 *    ├────────────────────────────────┤
 *    │ [ ] 곤이네 마감 입력   오늘 마감 미입력 │  y 190
 *    ├────────────────────────────────┤
 *    │ [ ] 오늘 납품 확인   오늘 10건 · 89.0kg│  y 272
 *    └────────────────────────────────┘
 *    항목을 눌러 체크하세요 / 모두 확인 완료 — 퇴근하세요!   (y 364)
 *    바깥을 누르면 시계로 돌아갑니다                       (y -14)
 *
 *  - 상태 문구는 Gist(gonibot-status.json)의 sales_missing("제일 12/16~17", "곤이네 12/13~17")
 *    날짜 범위에 오늘이 들어 있는지, deliveries의 date("12/18")가 오늘인지로 판정한다.
 *  - 터치 체크는 체크박스 카드 어디를 눌러도 토글되고, NVS("chk_date" u32 YYYYMMDD, "chk_bits" u8)에
 *    날짜와 함께 저장한다. 날이 바뀌면 자동으로 0으로 돌아간다.
 */
#include "closing.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "nvs.h"

#include "app_config.h"
#include "fonts/gonibot_fonts.h"
#include "timesync.h"
#include "ui.h"

static const char *TAG = "closing";

#define SCR_W 480

/* 레이아웃 (480x480) — 상단 상태줄 y 10~30은 ui.c가 그리므로 비워 둔다 */
#define CL_TITLE_Y     40
#define CL_SUB_Y       71
#define CL_CARD_X      24
#define CL_CARD_W      432
#define CL_CARD_H      74
#define CL_CARD_Y0     108
#define CL_CARD_STEP   82
#define CL_BOX_X       14
#define CL_BOX_Y       20
#define CL_BOX_SIZE    34
#define CL_TXT_X       64
#define CL_L1_Y        7
#define CL_L2_Y        43
#define CL_SUM_Y       362
#define CL_HINT_Y      (-14)

#define COL_TITLE      0xF2E2B0
#define COL_SUB        0x8A8A92
#define COL_CARD_BG    0x10161F
#define COL_CARD_BD    0x27394D
#define COL_TEXT       0xF2F2F5
#define COL_ORANGE     0xFF9A3C
#define COL_GREEN      0x3DDC84
#define COL_BLUE       0x55C8FF
#define COL_DIM        0x7E7E8A
#define COL_HINT       0x6E6E78
#define COL_BOX_BG     0x1A1A22
#define COL_BOX_BD     0x7A7A88

#define ROW_NUM 3
static const char *const s_row_name[ROW_NUM] = {"제일축산 마감 입력", "곤이네 마감 입력", "오늘 납품 확인"};

static lv_obj_t *s_sub;
static lv_obj_t *s_card[ROW_NUM];
static lv_obj_t *s_box[ROW_NUM];
static lv_obj_t *s_check[ROW_NUM];
static lv_obj_t *s_l1[ROW_NUM];
static lv_obj_t *s_l2[ROW_NUM];
static lv_obj_t *s_summary;
static lv_obj_t *s_hint;

static uint32_t s_chk_date = 0; /* YYYYMMDD */
static uint8_t s_bits = 0;

/* 마지막으로 그린 문자열 (같으면 LVGL을 다시 건드리지 않는다) */
static char s_last_sub[96];
static char s_last_l2[ROW_NUM][96];
static char s_last_sum[96];
static uint8_t s_last_bits = 0xFF;

static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    const size_t n = strlen(src);
    if (n < cap) {
        memcpy(dst, src, n + 1);
        return;
    }
    size_t k = cap - 1;
    while (k > 0 && ((unsigned char)src[k] & 0xC0) == 0x80) {
        k--;
    }
    memcpy(dst, src, k);
    dst[k] = '\0';
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_clickable(lbl, false);
    return lbl;
}

static void set_label(lv_obj_t *lbl, const char *text, uint32_t color)
{
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
}

/* ---------- NVS 체크 상태 ---------- */

static uint32_t today_key(struct tm *out_tm, bool *valid)
{
    struct tm t;
    memset(&t, 0, sizeof(t));
    const bool ok = timesync_valid();
    if (ok) {
        timesync_kst_tm(&t);
    }
    if (out_tm != NULL) {
        *out_tm = t;
    }
    if (valid != NULL) {
        *valid = ok;
    }
    if (!ok) {
        return 0;
    }
    return (uint32_t)(t.tm_year + 1900) * 10000u + (uint32_t)(t.tm_mon + 1) * 100u + (uint32_t)t.tm_mday;
}

static void state_load(void)
{
    s_chk_date = 0;
    s_bits = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, NVS_KEY_CHK_DATE, &s_chk_date) != ESP_OK) {
            s_chk_date = 0;
        }
        if (nvs_get_u8(h, NVS_KEY_CHK_BITS, &s_bits) != ESP_OK) {
            s_bits = 0;
        }
        nvs_close(h);
    }
    s_bits &= 0x07;
}

static void state_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "체크 상태 NVS 열기 실패");
        return;
    }
    esp_err_t e = nvs_set_u32(h, NVS_KEY_CHK_DATE, s_chk_date);
    if (e == ESP_OK) {
        e = nvs_set_u8(h, NVS_KEY_CHK_BITS, s_bits);
    }
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "체크 상태 저장 실패 (%s)", esp_err_to_name(e));
    }
}

/* ---------- 터치 체크 ---------- */

static void row_clicked_cb(lv_event_t *e)
{
    const int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= ROW_NUM) {
        return;
    }
    s_bits ^= (uint8_t)(1u << idx);
    state_save();
    ui_mark_touch();
    closing_update(NULL);
    ESP_LOGI(TAG, "마감 체크 %s: %s (bits=0x%02x)", s_row_name[idx],
             (s_bits & (1u << idx)) ? "ON" : "OFF", (unsigned)s_bits);
}

/* ---------- 초기화 ---------- */

void closing_init(lv_obj_t *layer)
{
    lv_obj_t *title = make_label(layer, &gonibot_font_alert22, COL_TITLE);
    lv_label_set_text(title, "퇴근 전 마감 체크");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, CL_TITLE_Y);

    s_sub = make_label(layer, &gonibot_font_hint16, COL_SUB);
    lv_label_set_text(s_sub, "");
    lv_obj_align(s_sub, LV_ALIGN_TOP_MID, 0, CL_SUB_Y);

    for (int i = 0; i < ROW_NUM; i++) {
        lv_obj_t *card = lv_obj_create(layer);
        lv_obj_set_scrollable(card, false);
        lv_obj_set_clickable(card, true);
        lv_obj_set_style_radius(card, 16, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(COL_CARD_BG), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(COL_CARD_BD), 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_set_style_shadow_width(card, 0, 0);
        lv_obj_set_size(card, CL_CARD_W, CL_CARD_H);
        lv_obj_set_pos(card, CL_CARD_X, CL_CARD_Y0 + i * CL_CARD_STEP);
        lv_obj_add_event_cb(card, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_card[i] = card;

        lv_obj_t *box = lv_obj_create(card);
        lv_obj_set_scrollable(box, false);
        lv_obj_set_clickable(box, false);
        lv_obj_set_style_radius(box, 9, 0);
        lv_obj_set_style_bg_color(box, lv_color_hex(COL_BOX_BG), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(box, 2, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(COL_BOX_BD), 0);
        lv_obj_set_style_pad_all(box, 0, 0);
        lv_obj_set_style_shadow_width(box, 0, 0);
        lv_obj_set_size(box, CL_BOX_SIZE, CL_BOX_SIZE);
        lv_obj_set_pos(box, CL_BOX_X, CL_BOX_Y);
        s_box[i] = box;

        lv_obj_t *chk = lv_label_create(box);
        lv_obj_set_style_text_font(chk, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(chk, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_clickable(chk, false);
        lv_label_set_text(chk, LV_SYMBOL_OK);
        lv_obj_center(chk);
        lv_obj_set_hidden(chk, true);
        s_check[i] = chk;

        s_l1[i] = make_label(card, &gonibot_font_alert22, COL_TEXT);
        lv_label_set_text(s_l1[i], s_row_name[i]);
        lv_obj_set_pos(s_l1[i], CL_TXT_X, CL_L1_Y);

        s_l2[i] = make_label(card, &gonibot_font_hint16, COL_DIM);
        lv_obj_set_width(s_l2[i], CL_CARD_W - CL_TXT_X - 14);
        lv_label_set_long_mode(s_l2[i], LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(s_l2[i], "");
        lv_obj_set_pos(s_l2[i], CL_TXT_X, CL_L2_Y);
    }

    s_summary = make_label(layer, &gonibot_font_alert22, COL_DIM);
    lv_label_set_text(s_summary, "");
    lv_obj_align(s_summary, LV_ALIGN_TOP_MID, 0, CL_SUM_Y);

    s_hint = make_label(layer, &gonibot_font_hint16, COL_HINT);
    lv_label_set_text(s_hint, "항목을 눌러 체크 · 바깥을 누르면 시계로 돌아갑니다");
    lv_obj_align(s_hint, LV_ALIGN_BOTTOM_MID, 0, CL_HINT_Y);

    memset(s_last_sub, 0, sizeof(s_last_sub));
    memset(s_last_l2, 0, sizeof(s_last_l2));
    memset(s_last_sum, 0, sizeof(s_last_sum));
    s_last_bits = 0xFF;

    state_load();
    closing_update(NULL);
    ESP_LOGI(TAG, "마감 체크 화면 준비 완료 (체크 날짜 %u, 비트 0x%02x)", (unsigned)s_chk_date,
             (unsigned)s_bits);
}

/* ---------- Gist 상태 판정 ---------- */

/* '제일 12/16~17' 같은 항목에서 접두사(제일/곤이) 뒤의 날짜 범위를 읽는다.
 * end_txt에는 접두사 뒤 부분("12/16~17")을 담는다. */
static bool parse_missing_range(const char *entry, const char *prefix, int *m1, int *d1, int *m2,
                                int *d2, char *end_txt, size_t end_len)
{
    if (entry == NULL || prefix == NULL) {
        return false;
    }
    const size_t plen = strlen(prefix);
    if (strncmp(entry, prefix, plen) != 0) {
        return false;
    }
    const char *p = entry + plen;
    while (*p != '\0' && !(*p >= '0' && *p <= '9')) {
        p++; /* "곤이네 12/13~17"처럼 접두사 뒤에 남는 글자(네 등)와 공백을 건너뛰고 날짜부터 */
    }
    if (end_txt != NULL && end_len > 0) {
        copy_utf8(end_txt, end_len, p);
    }
    int m = 0, d = 0;
    if (sscanf(p, "%d/%d", &m, &d) != 2) {
        return false;
    }
    int e_m = m, e_d = d;
    const char *tilde = strchr(p, '~');
    if (tilde != NULL) {
        if (sscanf(tilde + 1, "%d/%d", &e_m, &e_d) != 2) {
            if (sscanf(tilde + 1, "%d", &e_d) == 1) {
                e_m = m;
            } else {
                e_m = m;
                e_d = d;
            }
        }
    }
    *m1 = m;
    *d1 = d;
    *m2 = e_m;
    *d2 = e_d;
    return true;
}

static int date_ord(int m, int d)
{
    return m * 100 + d;
}

static bool range_has_today(int m1, int d1, int m2, int d2, int tm_m, int tm_d)
{
    const int start = date_ord(m1, d1);
    int end = date_ord(m2, d2);
    int today = date_ord(tm_m, tm_d);
    const bool wrap = (end < start); /* 해 넘어가는 범위 (12/31~1/1) */
    if (wrap) {
        end += 1200;
        if (today < start) {
            today += 1200; /* 새해 1월 날짜를 이어 붙여 비교 */
        }
    }
    return today >= start && today <= end;
}

static bool parse_md(const char *s, int *m, int *d)
{
    return s != NULL && sscanf(s, "%d/%d", m, d) == 2;
}

static const char *const s_store_prefix[2] = {"제일", "곤이"};

/* ---------- 다시 그리기 ---------- */

void closing_update(const status_snapshot_t *st)
{
    /* 1.8KB 스냅샷 — 내부 SRAM을 아끼려고 PSRAM 힙에 한 번만 잡는다 (실패 시 내부 RAM) */
    static status_snapshot_t *s_st = NULL;
    if (s_st == NULL) {
        s_st = (status_snapshot_t *)heap_caps_calloc(1, sizeof(*s_st),
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_st == NULL) {
            s_st = (status_snapshot_t *)heap_caps_calloc(1, sizeof(*s_st), MALLOC_CAP_8BIT);
        }
    }
    if (s_st == NULL) {
        return; /* 메모리 부족 — 다음 1초 타이머에 다시 시도한다 */
    }
    if (st != NULL) {
        *s_st = *st;
    }
    const status_snapshot_t *pst = s_st;

    struct tm tm_now;
    bool time_ok = false;
    const uint32_t key = today_key(&tm_now, &time_ok);
    if (key != 0 && key != s_chk_date) {
        s_chk_date = key;
        s_bits = 0;
        state_save();
        ESP_LOGI(TAG, "새 날(%u) — 마감 체크 초기화", (unsigned)key);
    }

    static const char *const wd[7] = {"일", "월", "화", "수", "목", "금", "토"};
    char sub[96];
    if (time_ok) {
        const char *upd = (pst->valid && pst->updated[0] != '\0')
                              ? pst->updated
                              : (pst->valid ? "기준 시각 없음" : "알림 데이터 없음");
        snprintf(sub, sizeof(sub), "%d월 %d일 %s요일 · %s", tm_now.tm_mon + 1, tm_now.tm_mday,
                 wd[tm_now.tm_wday % 7], upd);
    } else {
        snprintf(sub, sizeof(sub), "시각 동기화 전 · %s",
                 pst->valid ? (pst->updated[0] ? pst->updated : "기준 시각 없음") : "알림 데이터 없음");
    }
    if (strcmp(sub, s_last_sub) != 0) {
        snprintf(s_last_sub, sizeof(s_last_sub), "%s", sub);
        lv_label_set_text(s_sub, sub);
    }

    for (int i = 0; i < 2; i++) {
        char text[96];
        uint32_t color = COL_DIM;
        if (!pst->valid) {
            snprintf(text, sizeof(text), "알림 상태 없음");
            color = COL_DIM;
        } else {
            bool found = false;
            bool today_missing = false;
            char last_txt[64] = "";
            for (int k = 0; k < pst->missing_count; k++) {
                int m1 = 0, d1 = 0, m2 = 0, d2 = 0;
                char t[64] = "";
                if (!parse_missing_range(pst->missing[k], s_store_prefix[i], &m1, &d1, &m2, &d2, t,
                                         sizeof(t))) {
                    continue;
                }
                found = true;
                copy_utf8(last_txt, sizeof(last_txt), t);
                if (time_ok && range_has_today(m1, d1, m2, d2, tm_now.tm_mon + 1, tm_now.tm_mday)) {
                    today_missing = true;
                }
            }
            if (today_missing) {
                snprintf(text, sizeof(text), "오늘 마감 미입력");
                color = COL_ORANGE;
            } else if (found) {
                snprintf(text, sizeof(text), "미입력 남음 %s", last_txt);
                color = COL_ORANGE;
            } else {
                snprintf(text, sizeof(text), "미입력 없음");
                color = COL_GREEN;
            }
        }
        if (strcmp(text, s_last_l2[i]) != 0) {
            snprintf(s_last_l2[i], sizeof(s_last_l2[i]), "%s", text);
            set_label(s_l2[i], text, color);
        }
    }

    /* 오늘 납품 합계 */
    {
        char text[96];
        uint32_t color = COL_DIM;
        if (!pst->valid) {
            snprintf(text, sizeof(text), "알림 상태 없음");
            color = COL_DIM;
        } else {
            int cnt = 0;
            float kg = 0.0f;
            for (int k = 0; k < pst->delivery_count; k++) {
                int m = 0, d = 0;
                if (!time_ok) {
                    break;
                }
                if (parse_md(pst->deliveries[k].date, &m, &d) && m == tm_now.tm_mon + 1 &&
                    d == tm_now.tm_mday) {
                    cnt += pst->deliveries[k].count;
                    kg += pst->deliveries[k].kg;
                }
            }
            if (cnt > 0 || kg > 0.0f) {
                snprintf(text, sizeof(text), "오늘 %d건 · %.1fkg", cnt, (double)kg);
                color = COL_BLUE;
            } else if (time_ok) {
                snprintf(text, sizeof(text), "오늘 납품 없음");
                color = COL_DIM;
            } else {
                snprintf(text, sizeof(text), "시각 동기화 전");
                color = COL_DIM;
            }
        }
        if (strcmp(text, s_last_l2[2]) != 0) {
            snprintf(s_last_l2[2], sizeof(s_last_l2[2]), "%s", text);
            set_label(s_l2[2], text, color);
        }
    }

    /* 체크박스 표시 */
    if (s_bits != s_last_bits) {
        s_last_bits = s_bits;
        for (int i = 0; i < ROW_NUM; i++) {
            const bool on = (s_bits & (1u << i)) != 0;
            lv_obj_set_style_bg_color(s_box[i], lv_color_hex(on ? 0x2E9E5B : COL_BOX_BG), 0);
            lv_obj_set_style_border_color(s_box[i], lv_color_hex(on ? 0x2E9E5B : COL_BOX_BD), 0);
            lv_obj_set_style_border_width(s_box[i], on ? 0 : 2, 0);
            lv_obj_set_hidden(s_check[i], !on);
        }
    }

    /* 요약 줄 */
    {
        char sum[96];
        uint32_t color = COL_DIM;
        if (s_bits == 0x07) {
            snprintf(sum, sizeof(sum), "모두 확인 완료 — 퇴근하세요!");
            color = COL_GREEN;
        } else {
            int done = 0;
            for (int i = 0; i < ROW_NUM; i++) {
                if (s_bits & (1u << i)) {
                    done++;
                }
            }
            snprintf(sum, sizeof(sum), "항목을 눌러 체크하세요 (%d/3)", done);
            color = COL_DIM;
        }
        if (strcmp(sum, s_last_sum) != 0) {
            snprintf(s_last_sum, sizeof(s_last_sum), "%s", sum);
            set_label(s_summary, sum, color);
        }
    }
}

int closing_checked_bits(void)
{
    return (int)s_bits;
}
