/*
 * 고니봇 v2.0.10 — 아날로그 36mm 스윕 시계 모드 (LVGL 레이어 · NVS 설정 · SD 다이얼 교체 · HUD)
 *
 *  화면 구성 (480×480 AMOLED):
 *    s_root   480×480  아날로그 모드에서만 보이는 레이어 (디지털 모드면 숨김)
 *      s_canvas 466×466 @ (7,7) — 정중앙. 모서리가 둥근 정사각형 전체(원형 마스크 없음)
 *        s_dial_img  RGB565 466×466 다이얼 — SD 업로드본(base) 위에 HUD(양옆 움직임 선 + 코너 아이콘)를
 *                    합성한 버퍼(dial_buf). 원본은 dial_base 에 따로 보관해 다시 그릴 때 복원한다.
 *        s_date_lbl  3시 사이클로프스 날짜 (FreeSans 29px Regular 숫자 0~9 · 검정) — 자정 즉시 갱신
 *        s_temp_lbl  좌하 현재 온도 (FreeSans 26px Regular · 샴페인 골드 #E8C67A · 예: -14°)
 *        s_bat_lbl   v2.0.10 우상 배터리 아래 % (FreeSansBold 12px · 골드/빨강/회색 · 예: 91% · 18% · --%)
 *        s_hand_img  ARGB8888 바늘 레이어 (시→분→초 + 중앙 캡) — 날짜·온도·배터리% 라벨 위에 합성된다
 *
 *  바늘·움직임 선 갱신: 40ms(25fps) LVGL 타이머.
 *    gettimeofday() 의 소수초(s = tm_sec + tv_usec/1e6)로 연속 각도를 계산하고,
 *    CSI 모션 점수(0~100)로 양옆 금색 선 길이(half = 6 + 132×score/100)를 부드럽게 늘리고 줄인다.
 *    바뀐 영역만 lv_obj_invalidate_area() 로 다시 그린다. 수면 중(ui_sleeping) 또는 알림 팝업 중
 *    (ui_popup_active)에는 정수 초만(1fps 절전).
 *  HUD 아이콘: Wi-Fi 연결(mode>0) · 배터리 잔량(ui_battery_percent) · SD 마운트 · 날씨 코드(WMO)가
 *              바뀔 때만 다시 그린다. v2.0.10: 우상 SD 아이콘 → 배터리 아이콘, SD 는 그 아래 작은 별(★).
 */
#include "analog_clock.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"

#include "app_config.h"
#include "clock_hud.h"
#include "clock_render.h"
#include "csi_motion.h"
#include "deskclock.h"
#include "fonts/gonibot_fonts.h"
#include "sd_store.h"
#include "timesync.h"
#include "ui.h"
#include "weather.h"
#include "wifi_mgr.h"

static const char *TAG = "analog";

#define TICK_MS        40 /* 25fps 오토매틱 스윕 */
#define CANVAS_X       7  /* (480 - 466) / 2 — 466×466 캔버스를 화면 정중앙에 */
#define CANVAS_Y       7
#define DIRTY_CAP      8192
#define DATE_TEXT_COLOR 0x16161A
#define TEMP_COLOR     0xE8C67A /* 샴페인 골드 */
#define TEMP_DIM_COLOR 0x8A7C5C /* 날씨 값 없을 때 은은하게 */
/* gonibot_font_date29(FreeSans 29) 글리프 잉크는 줄 상자(30px) 가운데보다 1.5px 위 → +2px 보정해 잉크 중심을 맞춘다 */
#define DATE_INK_Y_OFF 2
/* 좌하 온도 라벨 위치(캔버스 기준 · 글리프 잉크 왼쪽 위 ~ (34, 403)) */
#define TEMP_LBL_X     34
#define TEMP_LBL_Y     400
/* v2.0.10 우상 배터리 % 라벨 — 배터리 아이콘(397..426) 아래 가운데 · 잉크 중심 y=61.5 (줄 상자 중심과 잉크 1px 차이 보정) */
#define BAT_TXT_CX        411 /* 아이콘 가운데 x */
#define BAT_TXT_CY        62  /* 라벨 줄 상자 중심 y → 잉크 중심 61 */
#define BAT_COLOR_NORMAL  0xD4AE5F /* 21~100% 샴페인 골드 */
#define BAT_COLOR_LOW     0xFF453A /* 0~20% 빨강 경고 */
#define BAT_COLOR_UNKNOWN 0x666666 /* 수치 없음(--%) 회색 */

static lv_obj_t *s_root;
static lv_obj_t *s_canvas;
static lv_obj_t *s_dial_img;
static lv_obj_t *s_date_lbl;
static lv_obj_t *s_temp_lbl;
static lv_obj_t *s_bat_lbl; /* v2.0.10: 우상 배터리 아래 % 라벨 */
static lv_obj_t *s_hand_img;
static lv_timer_t *s_timer;

static uint8_t *s_dial_buf;     /* PSRAM 434,312 B — 466×466 RGB565 LE (HUD 합성 결과) */
static uint8_t *s_dial_base;    /* PSRAM 434,312 B — SD 다이얼 원본(또는 기본 다이얼) */
static uint32_t *s_layer;       /* PSRAM 868,624 B — 466×466 ARGB8888 바늘 레이어 */
static uint32_t *s_dirty_list;  /* 이전 프레임에 칠한 픽셀 목록 (32KB) */
static lv_image_dsc_t s_dial_dsc;
static lv_image_dsc_t s_hand_dsc;
static clock_dirty_t s_dirty;

static bool s_inited;
static volatile int s_mode;     /* 0 = 디지털 · 1 = 아날로그 36mm */
static volatile int s_dx;       /* 날짜창 미세조정 (-30~+30) */
static volatile int s_dy;
static volatile int s_mode_pending = -1; /* LVGL 락을 못 잡았을 때 타이머가 대신 적용 */
static volatile bool s_reload_req;
static int s_reload_wait;
static bool s_has_dial;

static bool s_force_full = true;       /* 다음 그리기에서 화면 전체 invalidate */
static bool s_have_prev;
static clock_rect_t s_prev_bb[3];
static float s_prev_ang[3];
static float s_last_hr, s_last_mn, s_last_sc;
static char s_date_txt[8];
static int s_slow_sec = -1;

/* HUD 상태 */
static clock_hud_state_t s_hud;
static char s_temp_txt[16];
static char s_bat_txt[8]; /* v2.0.10: 마지막으로 라벨에 쓴 배터리 글자 (예: 91% · --%) */
static uint32_t s_bat_color; /* v2.0.10: 마지막으로 라벨에 쓴 배터리 색 */
static float s_half = CLOCK_HUD_SIDE_HALF_MIN;     /* 화면에 그릴 움직임 선 반길이 (부드럽게 따라감) */
static float s_drawn_half = -1.0f;                  /* 마지막으로 그린 half (0 이하 = 아직 없음) */

/* ---------- NVS 저장 ---------- */
static void nvs_save_clk_mode(int mode)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_u8(h, NVS_KEY_CLK_MODE, (uint8_t)(mode ? 1 : 0)) == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
    }
}

static void nvs_save_clk_offset(int dx, int dy)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_i8(h, NVS_KEY_CLK_DX, (int8_t)dx) == ESP_OK && nvs_set_i8(h, NVS_KEY_CLK_DY, (int8_t)dy) == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
    }
}

static int clamp_off(int v, int lim)
{
    if (v < -lim) {
        return -lim;
    }
    if (v > lim) {
        return lim;
    }
    return v;
}

/* ---------- 날짜 라벨 배치 (라벨 상자 중심 → 잉크 중심 보정 DATE_INK_Y_OFF) ---------- */
static void place_date_label_locked(void)
{
    if (s_date_lbl == NULL) {
        return;
    }
    const int ox = (CLOCK_DATE_CX - (int)CLOCK_PIVOT_CX) + (int)s_dx;
    const int oy = (CLOCK_DATE_CY - (int)CLOCK_PIVOT_CY) + DATE_INK_Y_OFF + (int)s_dy;
    lv_obj_align(s_date_lbl, LV_ALIGN_CENTER, ox, oy);
}

/* ---------- 바늘 그리기 + 바뀐 영역만 invalidate ---------- */
static void invalidate_canvas_rect(lv_obj_t *obj, const clock_rect_t *r)
{
    lv_area_t a;
    a.x1 = r->x1 + CANVAS_X;
    a.y1 = r->y1 + CANVAS_Y;
    a.x2 = r->x2 + CANVAS_X;
    a.y2 = r->y2 + CANVAS_Y;
    lv_obj_invalidate_area(obj, &a);
}

static void render_hands_locked(float hr, float mn, float sc)
{
    if (!s_inited || s_layer == NULL) {
        return;
    }
    if (!s_force_full && s_have_prev) {
        /* 0.02° = 반지름 150px 에서 0.05px — 화면에 보이는 변화가 없으면 다시 그리지 않는다 */
        if (fabsf(hr - s_last_hr) < 0.02f && fabsf(mn - s_last_mn) < 0.02f && fabsf(sc - s_last_sc) < 0.02f) {
            return;
        }
    }

    clock_rect_t bb[3];
    clock_render_hands(s_layer, &s_dirty, hr, mn, sc, bb);
    if (s_dirty.overflow) {
        /* 목록이 넘쳤다면(사실상 없음) 레이어를 비우고 전체 다시 그리기 */
        memset(s_layer, 0, CLOCK_LAYER_BYTES);
        s_dirty.n = 0;
        s_dirty.overflow = 0;
        clock_render_hands(s_layer, &s_dirty, hr, mn, sc, bb);
        s_force_full = true;
    }

    if (s_force_full || !s_have_prev) {
        lv_obj_invalidate(s_canvas); /* 다이얼 + 날짜 + 온도 + 바늘 전체 */
    } else {
        const float ang[3] = {hr, mn, sc};
        for (int i = 0; i < 3; i++) {
            if (fabsf(ang[i] - s_prev_ang[i]) < 0.02f) {
                continue; /* 안 움직인(또는 눈에 띄지 않는) 바늘은 다시 그리지 않는다 */
            }
            clock_rect_t u;
            u.x1 = (bb[i].x1 < s_prev_bb[i].x1) ? bb[i].x1 : s_prev_bb[i].x1;
            u.y1 = (bb[i].y1 < s_prev_bb[i].y1) ? bb[i].y1 : s_prev_bb[i].y1;
            u.x2 = (bb[i].x2 > s_prev_bb[i].x2) ? bb[i].x2 : s_prev_bb[i].x2;
            u.y2 = (bb[i].y2 > s_prev_bb[i].y2) ? bb[i].y2 : s_prev_bb[i].y2;
            invalidate_canvas_rect(s_hand_img, &u);
        }
    }
    for (int i = 0; i < 3; i++) {
        s_prev_bb[i] = bb[i];
    }
    s_prev_ang[0] = hr;
    s_prev_ang[1] = mn;
    s_prev_ang[2] = sc;
    s_last_hr = hr;
    s_last_mn = mn;
    s_last_sc = sc;
    s_have_prev = true;
    s_force_full = false;
}

/* ---------- v2.0.10 배터리 % 라벨 배치 (466×466 캔버스 중심 233,233 기준 가운데 정렬) ---------- */
static void place_bat_label_locked(void)
{
    if (s_bat_lbl == NULL) {
        return;
    }
    lv_obj_align(s_bat_lbl, LV_ALIGN_CENTER, BAT_TXT_CX - (int)CLOCK_PIVOT_CX, BAT_TXT_CY - (int)CLOCK_PIVOT_CY);
}

/* ---------- HUD: 코너 아이콘 + 좌하 온도 라벨 + 우상 배터리 % 라벨 ---------- */
static void sync_status_locked(bool force)
{
    if (!s_inited || s_dial_buf == NULL || s_dial_base == NULL) {
        return;
    }
    const bool wifi = (wifi_mgr_state() == WIFI_MGR_CONNECTED);
    const bool sd = sd_store_ready();
    int temp_c = 0, code = -1;
    const bool wok = weather_get(&temp_c, &code);
    const int kind = wok ? clock_hud_weather_kind(code) : -1;
    const int k = (kind < 0) ? CLOCK_WX_SUN : kind;
    const int bat = ui_battery_percent(); /* v2.0.10: 1초 상태 타이머가 캐시한 AXP2101 잔량 (모르면 -1) */
    const bool chg = ui_battery_charging(); /* v2.0.11: 충전 중 캐시 (추가 I2C 없음) */
    const bool vbus = ui_battery_vbus();     /* v2.0.11: USB 전원 연결 캐시 */
    char tbuf[16];
    if (wok) {
        snprintf(tbuf, sizeof(tbuf), "%d°", temp_c);
    } else {
        snprintf(tbuf, sizeof(tbuf), "--°");
    }

    const bool icons_changed = force || wifi != s_hud.wifi_connected || sd != s_hud.sd_ready ||
                               wok != s_hud.weather_valid || k != s_hud.weather_kind;
    const bool bat_changed = force || bat != s_hud.battery_percent || chg != s_hud.charging || vbus != s_hud.vbus;
    if (icons_changed || bat_changed) {
        s_hud.wifi_connected = wifi;
        s_hud.sd_ready = sd;
        s_hud.weather_valid = wok;
        s_hud.weather_kind = k;
        s_hud.battery_percent = bat;
        s_hud.charging = chg;
        s_hud.vbus = vbus;
        if (icons_changed) {
            clock_rect_t rc[4];
            clock_hud_draw_icons((uint16_t *)s_dial_buf, (const uint16_t *)s_dial_base, &s_hud, rc);
            for (int i = 0; i < 4; i++) {
                invalidate_canvas_rect(s_dial_img, &rc[i]);
            }
        } else {
            /* 배터리 잔량·충전 상태만 바뀌면 배터리 아이콘 영역만 base 에서 복원 후 다시 그린다 */
            const clock_rect_t rc = {CLOCK_HUD_BAT_X1, CLOCK_HUD_BAT_Y1, CLOCK_HUD_BAT_X2, CLOCK_HUD_BAT_Y2};
            clock_hud_restore((uint16_t *)s_dial_buf, (const uint16_t *)s_dial_base, &rc);
            clock_hud_draw_battery_state((uint16_t *)s_dial_buf, bat, chg, vbus);
            invalidate_canvas_rect(s_dial_img, &rc);
        }
    }

    /* v2.0.10 배터리 % 라벨 — 글자·색이 바뀔 때만 갱신 (수치 모르면 --% 회색) */
    char bbuf[8];
    if (bat < 0 || bat > 100) {
        snprintf(bbuf, sizeof(bbuf), "--%%");
    } else {
        snprintf(bbuf, sizeof(bbuf), "%d%%", bat);
    }
    const int level = clock_hud_battery_level(bat);
    const uint32_t bcol = (level == CLOCK_BAT_LOW) ? BAT_COLOR_LOW
                          : ((level == CLOCK_BAT_NORMAL) ? BAT_COLOR_NORMAL : BAT_COLOR_UNKNOWN);
    if (s_bat_lbl != NULL && (strcmp(bbuf, s_bat_txt) != 0 || bcol != s_bat_color)) {
        snprintf(s_bat_txt, sizeof(s_bat_txt), "%s", bbuf);
        s_bat_color = bcol;
        lv_label_set_text(s_bat_lbl, bbuf);
        lv_obj_set_style_text_color(s_bat_lbl, lv_color_hex(bcol), 0);
        place_bat_label_locked(); /* 100% ↔ 91% 처럼 폭이 바뀌어도 가운데 정렬 유지 */
        lv_obj_invalidate(s_bat_lbl);
    }

    if (strcmp(tbuf, s_temp_txt) != 0) {
        snprintf(s_temp_txt, sizeof(s_temp_txt), "%s", tbuf);
        if (s_temp_lbl != NULL) {
            lv_label_set_text(s_temp_lbl, tbuf);
            lv_obj_set_style_text_color(s_temp_lbl, lv_color_hex(wok ? TEMP_COLOR : TEMP_DIM_COLOR), 0);
            lv_obj_invalidate(s_temp_lbl);
        }
    }
}

/* ---------- HUD: 양옆 18K 금색 그라데이션 움직임 감지 선 ---------- */
static void sync_lines_locked(bool force)
{
    if (!s_inited || s_dial_buf == NULL || s_dial_base == NULL) {
        return;
    }
    int score = 0;
    bool active = false;
    csi_motion_peek(&score, &active);
    const float target = clock_hud_line_half(score);
    const bool slow = ui_sleeping() || ui_popup_active();
    if (force || slow) {
        s_half = target; /* 1fps 절전 중에는 바로 반영 */
    } else {
        const float d = target - s_half;
        if (fabsf(d) < 0.5f) {
            s_half = target;
        } else {
            s_half += d * 0.35f; /* 25fps 부드러운 보간 (약 0.2초에 95% 따라감) */
        }
    }
    if (!force && fabsf(s_half - s_drawn_half) < 0.01f) {
        return;
    }
    clock_rect_t rc[2];
    const int n = clock_hud_sidelines((uint16_t *)s_dial_buf, (const uint16_t *)s_dial_base, s_half, score, s_drawn_half, rc);
    s_drawn_half = s_half;
    for (int i = 0; i < n; i++) {
        invalidate_canvas_rect(s_dial_img, &rc[i]);
    }
}

/* ---------- SD 다이얼 다시 읽기 (LVGL 락 보유) ---------- */
static void reload_dial_locked(void)
{
    if (!s_inited || s_dial_base == NULL || s_dial_buf == NULL) {
        return;
    }
    bool has = false;
    if (sd_store_ready() && sd_clock_dial_exists()) {
        const int n = sd_clock_dial_load(s_dial_base, CLOCK_DIAL_BYTES);
        if (n == CLOCK_DIAL_BYTES) {
            has = true;
        } else {
            ESP_LOGW(TAG, "SD 다이얼 읽기 실패 (%d B) → 기본 다이얼", n);
        }
    }
    if (!has) {
        clock_render_default_dial((uint16_t *)s_dial_base);
    }
    memcpy(s_dial_buf, s_dial_base, CLOCK_DIAL_BYTES);
    s_has_dial = has;
    lv_image_cache_drop(&s_dial_dsc);
    lv_image_set_src(s_dial_img, &s_dial_dsc);
    lv_obj_invalidate(s_dial_img);
    s_drawn_half = -1.0f;
    place_date_label_locked();
    lv_obj_invalidate(s_date_lbl);
    s_force_full = true; /* 바늘 레이어도 다음 틱에 전체 다시 invalidate */
    if (s_mode == 1) {
        sync_status_locked(true); /* base 가 바뀌었으니 아이콘 다시 합성 */
        sync_lines_locked(true);
    }
    ESP_LOGI(TAG, "다이얼: %s", has ? "SD /sdcard/clock/dial.rgb565" : "기본 무로고 다이얼");
    sd_log("CLOCK", "다이얼 %s", has ? "SD 업로드본 사용" : "기본 무로고 다이얼 복귀");
}

/* ---------- 모드 적용 (LVGL 락 보유) ---------- */
static void apply_mode_locked(int mode)
{
    mode = (mode != 0) ? 1 : 0;
    s_mode = mode;
    if (s_root == NULL) {
        return;
    }
    lv_obj_set_hidden(s_root, mode == 0);
    deskclock_set_visible(mode == 0);
    ui_status_bar_visible(mode == 0); /* 아날로그 모드에서는 상단 상태줄 대신 4코너 아이콘 */
    s_force_full = true;
    s_have_prev = false;
    s_date_txt[0] = '\0';
    s_slow_sec = -1;
    if (mode == 1) {
        sync_status_locked(true); /* 다이얼 위 3코너 아이콘 + 온도 라벨 */
        sync_lines_locked(true);  /* 양옆 움직임 선 */
        lv_obj_invalidate(s_root);
        /* 바로 한 번 그려 40ms 빈 화면을 없앤다 */
        struct tm tm;
        memset(&tm, 0, sizeof(tm));
        timesync_kst_tm(&tm);
        float hr = 0.0f, mn = 0.0f, sc = 0.0f;
        if (timesync_valid()) {
            struct timeval tv;
            memset(&tv, 0, sizeof(tv));
            gettimeofday(&tv, NULL);
            clock_angles((double)tm.tm_sec + (double)tv.tv_usec / 1000000.0, tm.tm_hour, tm.tm_min, &hr, &mn, &sc);
        }
        render_hands_locked(hr, mn, sc);
    }
    ESP_LOGI(TAG, "시계 모드 → %s (clk_mode=%d)", mode ? "아날로그 36mm" : "디지털", mode);
}

/* ---------- 40ms 타이머 (LVGL 태스크 · LVGL 락 보유) ---------- */
static void analog_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_inited) {
        return;
    }
    if (s_mode_pending >= 0) {
        const int m = s_mode_pending;
        s_mode_pending = -1;
        apply_mode_locked(m);
    }
    if (s_reload_req) {
        s_reload_wait++;
        if (sd_store_ready() || s_reload_wait > 250) { /* SD 마운트는 ui_init 직후 — 최대 10초 대기 */
            s_reload_req = false;
            s_reload_wait = 0;
            reload_dial_locked();
        }
    }
    if (s_mode != 1) {
        return;
    }

    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    timesync_kst_tm(&tm);
    const bool ok = timesync_valid();

    /* 날짜창 — 자정 00:00:00 에 즉시 다음 날짜로 */
    char d[8];
    if (ok) {
        snprintf(d, sizeof(d), "%d", tm.tm_mday);
    } else {
        d[0] = '\0';
    }
    if (strcmp(d, s_date_txt) != 0) {
        snprintf(s_date_txt, sizeof(s_date_txt), "%s", d);
        lv_label_set_text(s_date_lbl, d);
        place_date_label_locked();
        lv_obj_invalidate(s_date_lbl);
    }

    /* HUD 아이콘·온도 — 값이 바뀔 때만 다시 그린다 */
    sync_status_locked(false);

    float hr = 0.0f, mn = 0.0f, sc = 0.0f;
    const bool slow = ui_sleeping() || ui_popup_active();
    if (ok) {
        if (slow) {
            /* 수면 중·알림 팝업 중: 1fps 절전 (정수 초) */
            if (tm.tm_sec == s_slow_sec) {
                return;
            }
            s_slow_sec = tm.tm_sec;
            clock_angles((double)tm.tm_sec, tm.tm_hour, tm.tm_min, &hr, &mn, &sc);
        } else {
            struct timeval tv;
            memset(&tv, 0, sizeof(tv));
            gettimeofday(&tv, NULL);
            s_slow_sec = -1;
            clock_angles((double)tm.tm_sec + (double)tv.tv_usec / 1000000.0, tm.tm_hour, tm.tm_min, &hr, &mn, &sc);
        }
    } else {
        s_slow_sec = -1; /* 시각 미동기 — 바늘은 12:00:00, 날짜는 비움 */
    }

    /* 양옆 움직임 선 (25fps 스윕 루프 안에서 함께 그린다) */
    sync_lines_locked(false);

    render_hands_locked(hr, mn, sc);
}

/* ---------- 초기화 (LVGL 락 보유 · ui_init 안에서 deskclock_init 다음) ---------- */
void analog_clock_init(lv_obj_t *parent)
{
    s_inited = false;
    s_mode = 0;
    s_dx = 0;
    s_dy = 0;
    memset(&s_hud, 0, sizeof(s_hud));
    s_hud.battery_percent = -1; /* v2.0.10: 첫 읽기 전까지 --% */
    s_temp_txt[0] = '\0';
    s_bat_txt[0] = '\0';
    s_bat_color = 0;
    s_half = CLOCK_HUD_SIDE_HALF_MIN;
    s_drawn_half = -1.0f;

    /* 1) NVS 설정 */
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        uint8_t m = 0;
        int8_t dx = 0, dy = 0;
        if (nvs_get_u8(h, NVS_KEY_CLK_MODE, &m) == ESP_OK) {
            s_mode = (m != 0) ? 1 : 0;
        }
        if (nvs_get_i8(h, NVS_KEY_CLK_DX, &dx) == ESP_OK) {
            s_dx = dx;
        }
        if (nvs_get_i8(h, NVS_KEY_CLK_DY, &dy) == ESP_OK) {
            s_dy = dy;
        }
        nvs_close(h);
    }
    s_dx = clamp_off((int)s_dx, CLOCK_DATE_DX_MAX);
    s_dy = clamp_off((int)s_dy, CLOCK_DATE_DY_MAX);

    /* 2) PSRAM 버퍼 (다이얼 합성본 434KB · 다이얼 원본 434KB · 바늘 레이어 868KB · 픽셀 목록 32KB) */
    s_dial_buf = (uint8_t *)heap_caps_calloc(1, CLOCK_DIAL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_dial_base = (uint8_t *)heap_caps_calloc(1, CLOCK_DIAL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_layer = (uint32_t *)heap_caps_calloc(1, CLOCK_LAYER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_dirty_list = (uint32_t *)heap_caps_malloc(DIRTY_CAP * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_dial_buf == NULL || s_dial_base == NULL || s_layer == NULL || s_dirty_list == NULL) {
        ESP_LOGE(TAG, "PSRAM 부족 — 아날로그 시계 비활성 (다이얼=%p 원본=%p 레이어=%p 목록=%p)", (void *)s_dial_buf,
                 (void *)s_dial_base, (void *)s_layer, (void *)s_dirty_list);
        if (s_dial_buf != NULL) {
            heap_caps_free(s_dial_buf);
            s_dial_buf = NULL;
        }
        if (s_dial_base != NULL) {
            heap_caps_free(s_dial_base);
            s_dial_base = NULL;
        }
        if (s_layer != NULL) {
            heap_caps_free(s_layer);
            s_layer = NULL;
        }
        if (s_dirty_list != NULL) {
            heap_caps_free(s_dirty_list);
            s_dirty_list = NULL;
        }
        return;
    }
    s_dirty.list = s_dirty_list;
    s_dirty.cap = DIRTY_CAP;
    s_dirty.n = 0;
    s_dirty.overflow = 0;

    /* 3) LVGL 오브젝트 */
    s_root = lv_obj_create(parent);
    lv_obj_set_scrollable(s_root, false);
    lv_obj_set_clickable(s_root, false);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_set_style_radius(s_root, 0, 0);
    lv_obj_set_size(s_root, 480, 480);
    lv_obj_set_pos(s_root, 0, 0);

    s_canvas = lv_obj_create(s_root);
    lv_obj_set_scrollable(s_canvas, false);
    lv_obj_set_clickable(s_canvas, false);
    lv_obj_set_style_bg_opa(s_canvas, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_canvas, 0, 0);
    lv_obj_set_style_pad_all(s_canvas, 0, 0);
    lv_obj_set_style_radius(s_canvas, 0, 0);
    lv_obj_set_size(s_canvas, CLOCK_CANVAS_W, CLOCK_CANVAS_H);
    lv_obj_set_pos(s_canvas, CANVAS_X, CANVAS_Y);

    /* 다이얼 이미지 (RGB565 · 466×466 모서리 둥근 정사각형 전체) */
    memset(&s_dial_dsc, 0, sizeof(s_dial_dsc));
    s_dial_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_dial_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_dial_dsc.header.flags = 0;
    s_dial_dsc.header.w = CLOCK_CANVAS_W;
    s_dial_dsc.header.h = CLOCK_CANVAS_H;
    s_dial_dsc.header.stride = CLOCK_CANVAS_W * 2;
    s_dial_dsc.data_size = CLOCK_DIAL_BYTES;
    s_dial_dsc.data = s_dial_buf;
    s_dial_img = lv_image_create(s_canvas);
    lv_obj_set_clickable(s_dial_img, false);
    lv_obj_set_pos(s_dial_img, 0, 0);
    lv_image_set_src(s_dial_img, &s_dial_dsc);

    /* 날짜 라벨 — 다이얼 위, 바늘 아래 (시침·분침·초침이 날짜창을 지나가며 덮는다)
     * FreeSans 29px Regular 숫자 0~9 전용 내장 폰트 (gonibot_font_date29) */
    s_date_lbl = lv_label_create(s_canvas);
    lv_obj_set_style_text_font(s_date_lbl, &gonibot_font_date29, 0);
    lv_obj_set_style_text_color(s_date_lbl, lv_color_hex(DATE_TEXT_COLOR), 0);
    lv_obj_set_style_text_letter_space(s_date_lbl, 0, 0);
    lv_obj_set_clickable(s_date_lbl, false);
    lv_label_set_text(s_date_lbl, "");
    place_date_label_locked();

    /* 좌하 현재 온도 라벨 — FreeSans 26px Regular · 샴페인 골드 (#E8C67A) */
    s_temp_lbl = lv_label_create(s_canvas);
    lv_obj_set_style_text_font(s_temp_lbl, &gonibot_font_temp26, 0);
    lv_obj_set_style_text_color(s_temp_lbl, lv_color_hex(TEMP_DIM_COLOR), 0);
    lv_obj_set_style_text_letter_space(s_temp_lbl, 0, 0);
    lv_obj_set_clickable(s_temp_lbl, false);
    lv_label_set_text(s_temp_lbl, "--°");
    lv_obj_set_pos(s_temp_lbl, TEMP_LBL_X, TEMP_LBL_Y);

    /* v2.0.10 우상 배터리 % 라벨 — FreeSansBold 12px (gonibot_font_bat12: 숫자·%·-) · 골드/빨강/회색 */
    s_bat_lbl = lv_label_create(s_canvas);
    lv_obj_set_style_text_font(s_bat_lbl, &gonibot_font_bat12, 0);
    lv_obj_set_style_text_color(s_bat_lbl, lv_color_hex(BAT_COLOR_UNKNOWN), 0);
    lv_obj_set_style_text_letter_space(s_bat_lbl, 0, 0);
    lv_obj_set_clickable(s_bat_lbl, false);
    lv_label_set_text(s_bat_lbl, "--%");
    place_bat_label_locked();

    /* 바늘 레이어 (ARGB8888 · straight alpha · B,G,R,A 바이트 순) */
    memset(&s_hand_dsc, 0, sizeof(s_hand_dsc));
    s_hand_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_hand_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    s_hand_dsc.header.flags = 0;
    s_hand_dsc.header.w = CLOCK_CANVAS_W;
    s_hand_dsc.header.h = CLOCK_CANVAS_H;
    s_hand_dsc.header.stride = CLOCK_CANVAS_W * 4;
    s_hand_dsc.data_size = CLOCK_LAYER_BYTES;
    s_hand_dsc.data = (const uint8_t *)s_layer;
    s_hand_img = lv_image_create(s_canvas);
    lv_obj_set_clickable(s_hand_img, false);
    lv_obj_set_pos(s_hand_img, 0, 0);
    lv_image_set_src(s_hand_img, &s_hand_dsc);

    /* 4) 기본 다이얼 먼저 (SD 마운트는 app_main 이 ui_init 다음에 하므로 곧 다시 읽는다) */
    clock_render_default_dial((uint16_t *)s_dial_base);
    memcpy(s_dial_buf, s_dial_base, CLOCK_DIAL_BYTES);
    s_has_dial = false;
    s_reload_req = true;
    s_reload_wait = 0;

    s_date_txt[0] = '\0';
    s_slow_sec = -1;
    s_force_full = true;
    s_have_prev = false;
    s_inited = true;

    apply_mode_locked(s_mode);

    s_timer = lv_timer_create(analog_timer_cb, TICK_MS, NULL);
    ESP_LOGI(TAG, "아날로그 36mm 시계 준비 (mode=%d dx=%d dy=%d · 다이얼 %uB×2 레이어 %uB PSRAM 여유 %uKB)", (int)s_mode,
             (int)s_dx, (int)s_dy, (unsigned)CLOCK_DIAL_BYTES, (unsigned)CLOCK_LAYER_BYTES,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

/* ---------- 공개 API (다른 태스크에서 불러도 안전) ---------- */
int analog_clock_mode(void)
{
    return s_mode;
}

int analog_clock_dx(void)
{
    return s_dx;
}

int analog_clock_dy(void)
{
    return s_dy;
}

bool analog_clock_has_dial(void)
{
    return s_has_dial;
}

void analog_clock_request_dial_reload(void)
{
    s_reload_wait = 0;
    s_reload_req = true;
}

void analog_clock_set_mode(int mode)
{
    mode = (mode != 0) ? 1 : 0;
    s_mode = mode; /* /api/state 가 즉시 새 값을 보게 */
    nvs_save_clk_mode(mode);
    if (!s_inited) {
        return;
    }
    if (ui_lock(1000)) {
        apply_mode_locked(mode);
        ui_unlock();
    } else {
        s_mode_pending = mode; /* LVGL 타이머가 다음 틱에 적용 */
    }
}

void analog_clock_set_date_offset(int dx, int dy)
{
    dx = clamp_off(dx, CLOCK_DATE_DX_MAX);
    dy = clamp_off(dy, CLOCK_DATE_DY_MAX);
    s_dx = dx;
    s_dy = dy;
    nvs_save_clk_offset(dx, dy);
    if (!s_inited || s_date_lbl == NULL) {
        return;
    }
    if (!ui_lock(500)) {
        return; /* LVGL 락을 못 잡으면 다음 타이머 틱의 place_date_label_locked 에서도 반영된다 */
    }
    lv_area_t old;
    lv_obj_get_coords(s_date_lbl, &old);
    place_date_label_locked();
    lv_obj_invalidate_area(s_canvas, &old); /* 옛 자리 지우기 */
    lv_obj_invalidate(s_date_lbl);
    ui_unlock();
}
