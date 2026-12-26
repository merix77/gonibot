/*
 * 고니봇 v2.0.10 — 아날로그 시계 HUD 순수 렌더러 (LVGL 비의존 · PC 단위 시험 가능)
 *
 *  [1] 양옆 18K 금색 그라데이션 움직임 감지 선 (clock_hud_sidelines)
 *  [2] 코너 아이콘 — Wi-Fi(좌상) · 배터리(우상) · SD 별 ★(우상 배터리 아래) · 날씨 그림(우하)
 *
 *  v2.0.10: 우상단 SD카드 아이콘 자리를 배터리(가로 윤곽선 + 양극 돌기 + 잔량 막대)로 바꾸고
 *           SD 표시는 배터리 아래 순수 검정 여백의 작은 5각 별로 내렸다. 배터리 % 숫자 라벨은 analog_clock.c.
 *
 *  모든 그리기는 466×466 RGB565 LE 버퍼(dst)에 알파 합성으로 직접 그린다.
 *  SD 다이얼 원본(base)은 따로 두고, 다시 그릴 영역을 base 에서 복원한 뒤 새로 칠한다.
 */
#include "clock_hud.h"

#include <math.h>
#include <string.h>

#define HUD_PI  3.14159265358979323846f
#define HUD_W   CLOCK_CANVAS_W
#define HUD_H   CLOCK_CANVAS_H

static inline float clampf(float v, float lo, float hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline int clampi(int v, int lo, int hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

/* ---------- RGB565 픽셀 도우미 ---------- */
static inline void unpack565(uint16_t p, int *r, int *g, int *b)
{
    const int r5 = (p >> 11) & 0x1F;
    const int g6 = (p >> 5) & 0x3F;
    const int b5 = p & 0x1F;
    *r = (r5 << 3) | (r5 >> 2);
    *g = (g6 << 2) | (g6 >> 4);
    *b = (b5 << 3) | (b5 >> 2);
}

static inline uint16_t pack565(int r, int g, int b)
{
    r = clampi(r, 0, 255);
    g = clampi(g, 0, 255);
    b = clampi(b, 0, 255);
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline void blend_px(uint16_t *dst, int x, int y, float r, float g, float b, float a)
{
    if (a <= 0.0f || x < 0 || x >= HUD_W || y < 0 || y >= HUD_H) {
        return;
    }
    if (a > 1.0f) {
        a = 1.0f;
    }
    const int idx = y * HUD_W + x;
    if (a >= 0.999f) {
        dst[idx] = pack565((int)(r + 0.5f), (int)(g + 0.5f), (int)(b + 0.5f));
        return;
    }
    int dr, dg, db;
    unpack565(dst[idx], &dr, &dg, &db);
    const float ia = 1.0f - a;
    dst[idx] = pack565((int)(r * a + (float)dr * ia + 0.5f), (int)(g * a + (float)dg * ia + 0.5f),
                       (int)(b * a + (float)db * ia + 0.5f));
}

/* ============================================================================
 * [0] 날씨 코드 분류 · 선 길이 · 그라데이션 색
 * ========================================================================== */
int clock_hud_weather_kind(int wmo_code)
{
    if (wmo_code < 0) {
        return -1;
    }
    if (wmo_code <= 1) {
        return CLOCK_WX_SUN; /* 0 맑음 · 1 대체로 맑음 */
    }
    if (wmo_code <= 3 || wmo_code == 45 || wmo_code == 48) {
        return CLOCK_WX_CLOUD; /* 2 구름 조금 · 3 흐림 · 45/48 안개 */
    }
    if ((wmo_code >= 71 && wmo_code <= 77) || wmo_code == 85 || wmo_code == 86) {
        return CLOCK_WX_SNOW; /* 71~77 눈 · 85/86 눈 소나기 */
    }
    if ((wmo_code >= 51 && wmo_code <= 67) || (wmo_code >= 80 && wmo_code <= 82) || wmo_code >= 95) {
        return CLOCK_WX_RAIN; /* 이슬비 · 비 · 소나기 · 천둥번개 */
    }
    return CLOCK_WX_CLOUD;
}

float clock_hud_line_half(int score)
{
    score = clampi(score, 0, 100);
    return CLOCK_HUD_SIDE_HALF_MIN + CLOCK_HUD_SIDE_HALF_SPAN * (float)score / 100.0f;
}

void clock_hud_line_color(float t, int *r, int *g, int *b, int *a)
{
    t = clampf(t, 0.0f, 1.0f);
    /* t:       0.0      0.45      0.82      1.0 */
    static const float pos[4] = {0.0f, 0.45f, 0.82f, 1.0f};
    /* 색: #FFF0B8 → #D4A84E → #5C4118 → #000000, 알파: 255 → 245 → 150 → 0 (자연스러운 페이드아웃) */
    static const float cr[4] = {255.0f, 212.0f, 92.0f, 0.0f};
    static const float cg[4] = {240.0f, 168.0f, 65.0f, 0.0f};
    static const float cb[4] = {184.0f, 78.0f, 24.0f, 0.0f};
    static const float ca[4] = {255.0f, 245.0f, 150.0f, 0.0f};
    int seg = 0;
    while (seg < 2 && t > pos[seg + 1]) {
        seg++;
    }
    const float span = pos[seg + 1] - pos[seg];
    const float u = clampf((t - pos[seg]) / span, 0.0f, 1.0f);
    const float rv = cr[seg] + (cr[seg + 1] - cr[seg]) * u;
    const float gv = cg[seg] + (cg[seg + 1] - cg[seg]) * u;
    const float bv = cb[seg] + (cb[seg + 1] - cb[seg]) * u;
    const float av = ca[seg] + (ca[seg + 1] - ca[seg]) * u;
    if (r != NULL) {
        *r = (int)(rv + 0.5f);
    }
    if (g != NULL) {
        *g = (int)(gv + 0.5f);
    }
    if (b != NULL) {
        *b = (int)(bv + 0.5f);
    }
    if (a != NULL) {
        *a = (int)(av + 0.5f);
    }
}

/* ============================================================================
 * [1] 양옆 움직임 감지 선 — 3px 코어 · y=233 대칭 · 18K 금 그라데이션
 * ========================================================================== */
void clock_hud_restore(uint16_t *dst, const uint16_t *base, const clock_rect_t *rc)
{
    if (dst == NULL || base == NULL || rc == NULL) {
        return;
    }
    const int x1 = clampi(rc->x1, 0, HUD_W - 1);
    const int x2 = clampi(rc->x2, 0, HUD_W - 1);
    const int y1 = clampi(rc->y1, 0, HUD_H - 1);
    const int y2 = clampi(rc->y2, 0, HUD_H - 1);
    for (int y = y1; y <= y2; y++) {
        memcpy(&dst[y * HUD_W + x1], &base[y * HUD_W + x1], (size_t)(x2 - x1 + 1) * sizeof(uint16_t));
    }
}

int clock_hud_sidelines(uint16_t *dst, const uint16_t *base, float half, int score, float prev_half,
                        clock_rect_t out[2])
{
    if (dst == NULL || base == NULL) {
        return 0;
    }
    score = clampi(score, 0, 100);
    if (!(half >= CLOCK_HUD_SIDE_HALF_MIN)) {
        half = CLOCK_HUD_SIDE_HALF_MIN;
    }
    if (half > CLOCK_HUD_SIDE_HALF_MAX) {
        half = CLOCK_HUD_SIDE_HALF_MAX;
    }
    float ph = prev_half;
    if (!(ph > 0.0f)) {
        ph = 0.0f;
    }
    if (ph > CLOCK_HUD_SIDE_HALF_MAX) {
        ph = CLOCK_HUD_SIDE_HALF_MAX;
    }
    const int ext = (int)ceilf(half);
    const int pext = (ph > 0.0f) ? (int)ceilf(ph) : 0;
    int rest = (ext > pext) ? ext : pext;
    if (rest > CLOCK_HUD_SIDE_CY) {
        rest = CLOCK_HUD_SIDE_CY;
    }

    /* 1) 직전·이번 범위 합집합의 세로줄을 원본 다이얼에서 복원 (줄이 줄어든 구간이 남지 않게) */
    for (int y = CLOCK_HUD_SIDE_CY - rest; y <= CLOCK_HUD_SIDE_CY + rest; y++) {
        const int row = y * HUD_W;
        for (int k = 0; k < CLOCK_HUD_SIDE_WIDTH; k++) {
            dst[row + CLOCK_HUD_SIDE_LEFT_X0 + k] = base[row + CLOCK_HUD_SIDE_LEFT_X0 + k];
            dst[row + CLOCK_HUD_SIDE_RIGHT_X0 + k] = base[row + CLOCK_HUD_SIDE_RIGHT_X0 + k];
        }
    }

    /* 2) 새 선 — 0% 는 은은한 점(반투명), 움직임이 클수록 선명·길게 */
    const float gain = 0.55f + 0.45f * (float)score / 100.0f;
    for (int dy = -ext; dy <= ext; dy++) {
        const float t = (float)((dy < 0) ? -dy : dy) / half;
        int r = 0, g = 0, b = 0, a8 = 0;
        clock_hud_line_color(t, &r, &g, &b, &a8);
        const float a = ((float)a8 / 255.0f) * gain;
        if (a <= 0.0f) {
            continue;
        }
        const int y = CLOCK_HUD_SIDE_CY + dy;
        if (y < 0 || y >= HUD_H) {
            continue;
        }
        for (int k = 0; k < CLOCK_HUD_SIDE_WIDTH; k++) {
            blend_px(dst, CLOCK_HUD_SIDE_LEFT_X0 + k, y, (float)r, (float)g, (float)b, a);
            blend_px(dst, CLOCK_HUD_SIDE_RIGHT_X0 + k, y, (float)r, (float)g, (float)b, a);
        }
    }

    if (out != NULL) {
        out[0].x1 = CLOCK_HUD_SIDE_LEFT_X0;
        out[0].x2 = CLOCK_HUD_SIDE_LEFT_X0 + CLOCK_HUD_SIDE_WIDTH - 1;
        out[0].y1 = CLOCK_HUD_SIDE_CY - rest;
        out[0].y2 = CLOCK_HUD_SIDE_CY + rest;
        out[1].x1 = CLOCK_HUD_SIDE_RIGHT_X0;
        out[1].x2 = CLOCK_HUD_SIDE_RIGHT_X0 + CLOCK_HUD_SIDE_WIDTH - 1;
        out[1].y1 = CLOCK_HUD_SIDE_CY - rest;
        out[1].y2 = CLOCK_HUD_SIDE_CY + rest;
    }
    return 2;
}

/* ============================================================================
 * [2] HUD 아이콘 공용 그리기 (안티앨리어싱 커버리지)
 * ========================================================================== */
static void hud_disc(uint16_t *dst, float cx, float cy, float rad, int cr, int cg, int cb, float alpha)
{
    const int x1 = (int)floorf(cx - rad - 1.5f), x2 = (int)ceilf(cx + rad + 1.5f);
    const int y1 = (int)floorf(cy - rad - 1.5f), y2 = (int)ceilf(cy + rad + 1.5f);
    for (int y = y1; y <= y2; y++) {
        const float dy = (float)y + 0.5f - cy;
        for (int x = x1; x <= x2; x++) {
            const float dx = (float)x + 0.5f - cx;
            const float cov = clampf(rad + 0.5f - sqrtf(dx * dx + dy * dy), 0.0f, 1.0f);
            if (cov > 0.0f) {
                blend_px(dst, x, y, (float)cr, (float)cg, (float)cb, alpha * cov);
            }
        }
    }
}

/* 원호: 중심(cx,cy) 반지름 r_mid 굵기 2·half_w · 각도 deg0..deg1 (PIL 규약: 0°=오른쪽, 시계방향 +) */
static void hud_arc(uint16_t *dst, float cx, float cy, float r_mid, float half_w, float deg0, float deg1, int cr,
                    int cg, int cb, float alpha)
{
    const float outer = r_mid + half_w + 1.5f;
    const int x1 = (int)floorf(cx - outer), x2 = (int)ceilf(cx + outer);
    const int y1 = (int)floorf(cy - outer), y2 = (int)ceilf(cy + outer);
    for (int y = y1; y <= y2; y++) {
        const float dy = (float)y + 0.5f - cy;
        for (int x = x1; x <= x2; x++) {
            const float dx = (float)x + 0.5f - cx;
            const float d = sqrtf(dx * dx + dy * dy);
            const float cov = clampf(half_w + 0.5f - fabsf(d - r_mid), 0.0f, 1.0f);
            if (cov <= 0.0f) {
                continue;
            }
            float ang = atan2f(dy, dx) * (180.0f / HUD_PI);
            if (ang < 0.0f) {
                ang += 360.0f;
            }
            float acov = 1.0f;
            if (ang < deg0) {
                acov = clampf(0.5f - (deg0 - ang) * (HUD_PI / 180.0f) * d, 0.0f, 1.0f);
            } else if (ang > deg1) {
                acov = clampf(0.5f - (ang - deg1) * (HUD_PI / 180.0f) * d, 0.0f, 1.0f);
            }
            if (acov > 0.0f) {
                blend_px(dst, x, y, (float)cr, (float)cg, (float)cb, alpha * cov * acov);
            }
        }
    }
}

/* 캡슐 선분 (양 끝 둥근) */
static void hud_line(uint16_t *dst, float ax, float ay, float bx, float by, float half_w, int cr, int cg, int cb,
                     float alpha)
{
    const float dx = bx - ax, dy = by - ay;
    const float len2 = dx * dx + dy * dy;
    const int x1 = (int)floorf(fminf(ax, bx) - half_w - 1.5f), x2 = (int)ceilf(fmaxf(ax, bx) + half_w + 1.5f);
    const int y1 = (int)floorf(fminf(ay, by) - half_w - 1.5f), y2 = (int)ceilf(fmaxf(ay, by) + half_w + 1.5f);
    for (int y = y1; y <= y2; y++) {
        const float py = (float)y + 0.5f - ay;
        for (int x = x1; x <= x2; x++) {
            const float px = (float)x + 0.5f - ax;
            float t = 0.0f;
            if (len2 > 1e-6f) {
                t = clampf((px * dx + py * dy) / len2, 0.0f, 1.0f);
            }
            const float qx = px - dx * t, qy = py - dy * t;
            const float cov = clampf(half_w + 0.5f - sqrtf(qx * qx + qy * qy), 0.0f, 1.0f);
            if (cov > 0.0f) {
                blend_px(dst, x, y, (float)cr, (float)cg, (float)cb, alpha * cov);
            }
        }
    }
}

/* 볼록 다각형 채움 (2×2 슈퍼샘플) — even-odd 규칙 */
static bool point_in_poly(const float *px, const float *py, int n, float x, float y)
{
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        if (((py[i] > y) != (py[j] > y)) && (x < (px[j] - px[i]) * (y - py[i]) / (py[j] - py[i]) + px[i])) {
            in = !in;
        }
    }
    return in;
}

static float sd_circle(float dx, float dy, float r)
{
    return sqrtf(dx * dx + dy * dy) - r;
}

static float sd_roundbox(float dx, float dy, float hx, float hy, float rad)
{
    const float qx = fabsf(dx) - (hx - rad);
    const float qy = fabsf(dy) - (hy - rad);
    const float ox = fmaxf(qx, 0.0f), oy = fmaxf(qy, 0.0f);
    return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0.0f) - rad;
}

/* 둥근 사각형 — outline=true 면 윤곽선(|sd|≤half_w), false 면 채움(sd≤0) */
static void hud_roundbox(uint16_t *dst, float cx, float cy, float hx, float hy, float rad, bool outline,
                         float half_w, int cr, int cg, int cb, float alpha)
{
    const float reach = (outline ? half_w : 0.0f) + 2.0f;
    const int x1 = (int)floorf(cx - hx - reach), x2 = (int)ceilf(cx + hx + reach);
    const int y1 = (int)floorf(cy - hy - reach), y2 = (int)ceilf(cy + hy + reach);
    for (int y = y1; y <= y2; y++) {
        const float dy = (float)y + 0.5f - cy;
        for (int x = x1; x <= x2; x++) {
            const float dx = (float)x + 0.5f - cx;
            const float sd = sd_roundbox(dx, dy, hx, hy, rad);
            const float cov = outline ? clampf(half_w + 0.5f - fabsf(sd), 0.0f, 1.0f) : clampf(0.5f - sd, 0.0f, 1.0f);
            if (cov > 0.0f) {
                blend_px(dst, x, y, (float)cr, (float)cg, (float)cb, alpha * cov);
            }
        }
    }
}

/* 볼록 다각형 채움 4×4 슈퍼샘플 (작은 별용 매끄러운 안티앨리어싱) */
static void hud_fill_poly4(uint16_t *dst, const float *px, const float *py, int n, int cr, int cg, int cb, float alpha)
{
    float fx1 = px[0], fx2 = px[0], fy1 = py[0], fy2 = py[0];
    for (int i = 1; i < n; i++) {
        fx1 = fminf(fx1, px[i]);
        fx2 = fmaxf(fx2, px[i]);
        fy1 = fminf(fy1, py[i]);
        fy2 = fmaxf(fy2, py[i]);
    }
    const int x1 = (int)floorf(fx1) - 1, x2 = (int)ceilf(fx2) + 1;
    const int y1 = (int)floorf(fy1) - 1, y2 = (int)ceilf(fy2) + 1;
    for (int y = y1; y <= y2; y++) {
        for (int x = x1; x <= x2; x++) {
            int hit = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    if (point_in_poly(px, py, n, (float)x + (0.125f + 0.25f * (float)sx),
                                      (float)y + (0.125f + 0.25f * (float)sy))) {
                        hit++;
                    }
                }
            }
            if (hit > 0) {
                blend_px(dst, x, y, (float)cr, (float)cg, (float)cb, alpha * (float)hit / 16.0f);
            }
        }
    }
}

/* ---------- 좌상: Wi-Fi ---------- */
void clock_hud_draw_wifi(uint16_t *dst, bool connected)
{
    if (dst == NULL) {
        return;
    }
    const float alpha = connected ? 0.92f : 0.32f; /* 연결 시 골드 · 미연결 시 은은하게 */
    const float cx = 58.0f, cy = 60.0f;
    hud_arc(dst, cx, cy, 20.0f, 1.3f, 222.0f, 318.0f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
    hud_arc(dst, cx, cy, 13.0f, 1.3f, 222.0f, 318.0f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
    hud_arc(dst, cx, cy, 6.5f, 1.3f, 222.0f, 318.0f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
    hud_disc(dst, cx, cy + 1.0f, 2.6f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
}

/* ---------- v2.0.10 우상: 배터리 (가로형 윤곽선 + 양극 돌기 + 잔량 막대) ----------
 *  시안 bat_top_sd_star_v2.png 비율 그대로 — 외형 397..421 × 39.5..53.5 (가로 24 · 세로 14, 획 2px),
 *  양극 돌기 422.5..426.5 × 43..50, 안쪽 잔량 막대 399.5..419.5 × 41.5..51.5 (가로 20).
 *  % 숫자 텍스트는 FreeSans Bold 12px LVGL 라벨(analog_clock.c · gonibot_font_bat12)이 바로 아래에 그린다. */
#define BAT_CX         409.25f
#define BAT_CY         46.5f
#define BAT_HX         12.0f
#define BAT_HY         7.0f
#define BAT_RAD        2.5f
#define BAT_STROKE     1.0f /* 반두께 1.0 → 2px 획 */
#define BAT_NUB_CX     424.5f
#define BAT_NUB_CY     46.5f
#define BAT_NUB_HX     2.0f
#define BAT_NUB_HY     3.5f
#define BAT_NUB_RAD    1.0f
#define BAT_IN_X0      399.5f /* 잔량 막대 왼쪽 끝 */
#define BAT_IN_Y0      41.5f
#define BAT_IN_H       10.0f
#define BAT_IN_W       20.0f /* 100% 일 때 최대 가로 길이 */

int clock_hud_battery_level(int percent)
{
    if (percent < 0 || percent > 100) {
        return CLOCK_BAT_UNKNOWN;
    }
    return (percent <= CLOCK_HUD_BAT_LOW_PCT) ? CLOCK_BAT_LOW : CLOCK_BAT_NORMAL;
}

int clock_hud_battery_fill_w(int percent, int inner_w)
{
    if (inner_w <= 0 || percent < 0 || percent > 100) {
        return 0;
    }
    int w = (inner_w * percent + 50) / 100; /* 반올림 */
    if (percent > 0 && w < 1) {
        w = 1; /* 1% 라도 빈 막대로 보이지 않게 최소 1px */
    }
    if (w > inner_w) {
        w = inner_w;
    }
    return w;
}

void clock_hud_draw_battery(uint16_t *dst, int percent)
{
    clock_hud_draw_battery_state(dst, percent, false, false);
}

/* ---------- v2.0.11 충전 중 작은 번개(⚡) — 배터리 안쪽 가운데 (405.4..414.0 × 39.9..53.3) ----------
 *  BAT 영역(394..430 × 36..57) 안에만 그린다. 4×4 슈퍼샘플 even-odd 채움. */
static void bat_draw_bolt(uint16_t *dst, int cr, int cg, int cb)
{
    static const float px[6] = {412.6f, 405.4f, 409.0f, 406.9f, 414.0f, 410.3f};
    static const float py[6] = {39.9f, 47.4f, 47.4f, 53.3f, 45.6f, 45.6f};
    hud_fill_poly4(dst, px, py, 6, cr, cg, cb, 1.0f);
}

/* v2.0.11: charging → 초록(#30D158) + 번개 · vbus && !charging → 초록 테두리(잔량 막대는 잔량 색 그대로).
 *  charging 중에는 잔량 막대를 옅은 초록(알파 0.42)으로 그려 번개가 항상 잘 보이게 한다. */
void clock_hud_draw_battery_state(uint16_t *dst, int percent, bool charging, bool vbus)
{
    if (dst == NULL) {
        return;
    }
    const int level = clock_hud_battery_level(percent);
    int cr, cg, cb;
    if (level == CLOCK_BAT_LOW) {
        cr = CLOCK_HUD_BAT_RED_R;
        cg = CLOCK_HUD_BAT_RED_G;
        cb = CLOCK_HUD_BAT_RED_B;
    } else if (level == CLOCK_BAT_NORMAL) {
        cr = CLOCK_HUD_BAT_GOLD_R;
        cg = CLOCK_HUD_BAT_GOLD_G;
        cb = CLOCK_HUD_BAT_GOLD_B;
    } else {
        cr = CLOCK_HUD_DIM_R;
        cg = CLOCK_HUD_DIM_G;
        cb = CLOCK_HUD_DIM_B;
    }
    int or_r = cr, or_g = cg, or_b = cb; /* 윤곽선·양극 돌기 색 */
    int fl_r = cr, fl_g = cg, fl_b = cb; /* 잔량 막대 색 */
    float fl_a = 1.0f;
    if (charging) {
        or_r = CLOCK_HUD_BAT_CHG_R;
        or_g = CLOCK_HUD_BAT_CHG_G;
        or_b = CLOCK_HUD_BAT_CHG_B;
        fl_r = or_r;
        fl_g = or_g;
        fl_b = or_b;
        fl_a = 0.42f; /* 번개(초록 100%)가 드러나도록 막대는 옅게 */
    } else if (vbus) {
        or_r = CLOCK_HUD_BAT_CHG_R; /* USB 전원 연결(충전 중 아님) → 초록 테두리 유지 */
        or_g = CLOCK_HUD_BAT_CHG_G;
        or_b = CLOCK_HUD_BAT_CHG_B;
    }
    /* 1) 양극 돌기 (오른쪽) */
    hud_roundbox(dst, BAT_NUB_CX, BAT_NUB_CY, BAT_NUB_HX, BAT_NUB_HY, BAT_NUB_RAD, false, 0.0f, or_r, or_g, or_b, 1.0f);
    /* 2) 잔량 막대 — 왼쪽부터 percent 비율만큼 (모르면 빈 막대) */
    const int fw = clock_hud_battery_fill_w(percent, (int)BAT_IN_W);
    if (fw > 0) {
        hud_roundbox(dst, BAT_IN_X0 + (float)fw * 0.5f, BAT_IN_Y0 + BAT_IN_H * 0.5f, (float)fw * 0.5f, BAT_IN_H * 0.5f,
                     1.0f, false, 0.0f, fl_r, fl_g, fl_b, fl_a);
    }
    /* 3) 윤곽선 (둥근 사각형 테두리 2px) */
    hud_roundbox(dst, BAT_CX, BAT_CY, BAT_HX, BAT_HY, BAT_RAD, true, BAT_STROKE, or_r, or_g, or_b, 1.0f);
    /* 4) 충전 중 — 작은 번개(⚡) */
    if (charging) {
        bat_draw_bolt(dst, CLOCK_HUD_BAT_CHG_R, CLOCK_HUD_BAT_CHG_G, CLOCK_HUD_BAT_CHG_B);
    }
}

/* ---------- v2.0.10 SD 별(★) — 배터리 아래 순수 검정 여백 (중심 431.5, 92.5 · 바깥 반지름 6.4 · 안쪽 2.7) ---------- */
#define STAR_CX     431.5f
#define STAR_CY     92.5f
#define STAR_R_OUT  6.4f
#define STAR_R_IN   2.7f

void clock_hud_draw_sd_star(uint16_t *dst, bool ready)
{
    if (dst == NULL) {
        return;
    }
    const int cr = ready ? CLOCK_HUD_BAT_GOLD_R : CLOCK_HUD_DIM_R;
    const int cg = ready ? CLOCK_HUD_BAT_GOLD_G : CLOCK_HUD_DIM_G;
    const int cb = ready ? CLOCK_HUD_BAT_GOLD_B : CLOCK_HUD_DIM_B;
    float px[10], py[10];
    for (int i = 0; i < 10; i++) {
        const float ang = (-90.0f + 36.0f * (float)i) * (HUD_PI / 180.0f);
        const float r = ((i & 1) == 0) ? STAR_R_OUT : STAR_R_IN;
        px[i] = STAR_CX + r * cosf(ang);
        py[i] = STAR_CY + r * sinf(ang);
    }
    hud_fill_poly4(dst, px, py, 10, cr, cg, cb, 1.0f);
}

/* ---------- 우하: 날씨 그림 (해 / 구름 / 비 / 눈) ---------- */
/* 구름 합집합 SDF — (dx, dy) 는 구름 중심 기준 */
static float cloud_sdf(float dx, float dy)
{
    float d = sd_circle(dx, dy + 5.5f, 8.5f);         /* 위 가운데 뭉게구름 */
    d = fminf(d, sd_circle(dx + 10.0f, dy + 0.5f, 6.3f)); /* 왼쪽 뭉게 */
    d = fminf(d, sd_circle(dx - 10.0f, dy - 0.5f, 7.0f)); /* 오른쪽 뭉게 */
    d = fminf(d, sd_roundbox(dx, dy - 1.5f, 16.0f, 6.0f, 5.0f)); /* 아래 바닥 */
    return d;
}

static void hud_cloud(uint16_t *dst, float cx, float cy, float alpha)
{
    const int x1 = (int)floorf(cx - 20.0f), x2 = (int)ceilf(cx + 20.0f);
    const int y1 = (int)floorf(cy - 16.0f), y2 = (int)ceilf(cy + 10.0f);
    for (int y = y1; y <= y2; y++) {
        for (int x = x1; x <= x2; x++) {
            const float sd = cloud_sdf((float)x + 0.5f - cx, (float)y + 0.5f - cy);
            const float inside = clampf(0.5f - sd, 0.0f, 1.0f);
            if (inside <= 0.0f) {
                continue;
            }
            blend_px(dst, x, y, (float)CLOCK_HUD_GOLD_R, (float)CLOCK_HUD_GOLD_G, (float)CLOCK_HUD_GOLD_B,
                     0.16f * inside); /* 옅은 채움 */
            const float inner = clampf(0.5f - (sd + 2.0f), 0.0f, 1.0f);
            const float outline = inside - inner;
            if (outline > 0.0f) {
                blend_px(dst, x, y, (float)CLOCK_HUD_GOLD_R, (float)CLOCK_HUD_GOLD_G, (float)CLOCK_HUD_GOLD_B,
                         alpha * outline);
            }
        }
    }
}

static void wx_draw_sun(uint16_t *dst, float cx, float cy, float alpha)
{
    const float r = 8.0f;
    hud_disc(dst, cx, cy, r, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, 0.165f); /* 옅은 채움 */
    hud_arc(dst, cx, cy, r, 1.0f, 0.0f, 360.0001f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
    for (int i = 0; i < 8; i++) {
        const float a = (float)i * 45.0f * (HUD_PI / 180.0f);
        hud_line(dst, cx + cosf(a) * 12.0f, cy + sinf(a) * 12.0f, cx + cosf(a) * 16.5f, cy + sinf(a) * 16.5f, 1.0f,
                 CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
    }
}

void clock_hud_draw_weather(uint16_t *dst, int kind)
{
    if (dst == NULL) {
        return;
    }
    const float alpha = 0.92f;
    switch (kind) {
    case CLOCK_WX_SUN:
        wx_draw_sun(dst, 410.0f, 414.0f, alpha);
        break;
    case CLOCK_WX_CLOUD:
        hud_cloud(dst, 410.0f, 411.0f, alpha);
        break;
    case CLOCK_WX_RAIN:
        hud_cloud(dst, 410.0f, 405.0f, alpha);
        hud_line(dst, 400.5f, 423.5f, 397.5f, 431.5f, 1.0f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
        hud_line(dst, 410.5f, 423.5f, 407.5f, 431.5f, 1.0f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
        hud_line(dst, 420.5f, 423.5f, 417.5f, 431.5f, 1.0f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
        break;
    case CLOCK_WX_SNOW: {
        hud_cloud(dst, 410.0f, 402.0f, alpha);
        static const float fx[3] = {399.0f, 410.0f, 421.0f};
        static const float fy[3] = {426.0f, 428.0f, 426.0f};
        for (int i = 0; i < 3; i++) {
            for (int k = 0; k < 3; k++) {
                const float a = (float)k * 60.0f * (HUD_PI / 180.0f);
                hud_line(dst, fx[i] - cosf(a) * 3.2f, fy[i] - sinf(a) * 3.2f, fx[i] + cosf(a) * 3.2f,
                         fy[i] + sinf(a) * 3.2f, 0.7f, CLOCK_HUD_GOLD_R, CLOCK_HUD_GOLD_G, CLOCK_HUD_GOLD_B, alpha);
            }
        }
        break;
    }
    default:
        break;
    }
}

int clock_hud_draw_icons(uint16_t *dst, const uint16_t *base, const clock_hud_state_t *st, clock_rect_t out[4])
{
    if (dst == NULL || base == NULL || st == NULL) {
        return 0;
    }
    const clock_rect_t rc[4] = {
        {CLOCK_HUD_WIFI_X1, CLOCK_HUD_WIFI_Y1, CLOCK_HUD_WIFI_X2, CLOCK_HUD_WIFI_Y2},
        {CLOCK_HUD_BAT_X1, CLOCK_HUD_BAT_Y1, CLOCK_HUD_BAT_X2, CLOCK_HUD_BAT_Y2},
        {CLOCK_HUD_STAR_X1, CLOCK_HUD_STAR_Y1, CLOCK_HUD_STAR_X2, CLOCK_HUD_STAR_Y2},
        {CLOCK_HUD_WX_X1, CLOCK_HUD_WX_Y1, CLOCK_HUD_WX_X2, CLOCK_HUD_WX_Y2},
    };
    for (int i = 0; i < 4; i++) {
        clock_hud_restore(dst, base, &rc[i]);
        if (out != NULL) {
            out[i] = rc[i];
        }
    }
    clock_hud_draw_wifi(dst, st->wifi_connected);
    clock_hud_draw_battery_state(dst, st->battery_percent, st->charging, st->vbus);
    clock_hud_draw_sd_star(dst, st->sd_ready);
    if (st->weather_valid) {
        clock_hud_draw_weather(dst, st->weather_kind);
    }
    return 4;
}
