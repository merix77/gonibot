/* v0.6.7: 실시간 마이크 레벨 이퀄라이저 게이지 — 탁상시계·큰 눈 화면 공용 (mic_gauge.h 참고) */
#include "mic_gauge.h"

#include <string.h>

#include "voice.h"

#define G_BARS      5
#define G_MAX       4      /* 동시에 만들 수 있는 게이지 수 (시계 1 + 큰 눈 1 + 여유) */
#define G_GAP       8      /* 칸 사이 간격(px) — 가로 폭에서 자동 계산 */
#define G_TICK_MS   100    /* 갱신 주기 (80~120ms 권장) */

/* 칸별 높이 비율(%) — 가운데가 가장 크고 양쪽이 작은 막대 모양 */
static const int s_factor[G_BARS] = {55, 80, 100, 82, 60};

/* 색: 조용함(어두운 시안) → 초록 → 노랑 → 주황 */
#define G_COL_LOW  0x1E4E58
#define G_COL_MID  0x34C759
#define G_COL_HIGH 0xFFD60A
#define G_COL_MAX  0xFF9C33
#define G_COL_TRACK 0x15242A

typedef struct {
    lv_obj_t *root;
    lv_obj_t *col[G_BARS];  /* 어두운 바탕 칸 */
    lv_obj_t *fill[G_BARS]; /* 아래에서부터 차오르는 색 칸 */
    int16_t bar_w;
    int16_t h;
    int16_t last_h[G_BARS];
    uint32_t last_col;
} mic_gauge_t;

static mic_gauge_t s_g[G_MAX];
static int s_n = 0;
static lv_timer_t *s_timer = NULL;
static int s_disp = 0; /* 표시용 스무딩 레벨 0~100 */

static uint32_t lerp_col(uint32_t a, uint32_t b, int t) /* t 0..256 */
{
    const int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    const int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    const int r = ar + ((br - ar) * t) / 256;
    const int g = ag + ((bg - ag) * t) / 256;
    const int bl = ab + ((bb - ab) * t) / 256;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

static uint32_t gauge_color(int lvl)
{
    if (lvl <= 0) {
        return G_COL_LOW;
    }
    if (lvl < 35) {
        return lerp_col(G_COL_LOW, G_COL_MID, lvl * 256 / 35);
    }
    if (lvl < 70) {
        return lerp_col(G_COL_MID, G_COL_HIGH, (lvl - 35) * 256 / 35);
    }
    return lerp_col(G_COL_HIGH, G_COL_MAX, (lvl - 70) * 256 / 30);
}

/* 큰 눈·알림 상세 화면에서는 부모 레이어가 숨겨지므로 그동안은 그리지 않는다 */
static bool gauge_shown(const lv_obj_t *o)
{
    while (o != NULL) {
        if (lv_obj_is_hidden(o)) {
            return false;
        }
        o = lv_obj_get_parent(o);
    }
    return true;
}

static void gauge_render(mic_gauge_t *g, int lvl)
{
    const uint32_t col = gauge_color(lvl);
    bool col_changed = false;
    for (int i = 0; i < G_BARS; i++) {
        if (g->fill[i] == NULL) {
            continue;
        }
        int hpx = ((lvl * s_factor[i]) / 100) * g->h / 100;
        if (hpx > 0 && hpx < 3) {
            hpx = 3; /* 아주 작은 값도 점처럼 보이게 */
        }
        if (hpx > g->h) {
            hpx = g->h;
        }
        if (hpx != g->last_h[i]) {
            g->last_h[i] = (int16_t)hpx;
            if (hpx <= 0) {
                lv_obj_set_hidden(g->fill[i], true);
            } else {
                lv_obj_set_hidden(g->fill[i], false);
                lv_obj_set_height(g->fill[i], hpx);
            }
        }
        if (col != g->last_col) {
            lv_obj_set_style_bg_color(g->fill[i], lv_color_hex(col), 0);
            col_changed = true;
        }
    }
    g->last_col = col;
    (void)col_changed;
}

static void gauge_timer_cb(lv_timer_t *t)
{
    (void)t;
    bool any = false;
    for (int i = 0; i < s_n; i++) {
        if (s_g[i].root != NULL && gauge_shown(s_g[i].root)) {
            any = true;
        }
    }
    if (!any) {
        s_disp = 0; /* 숨은 화면에서는 조용히 0으로 — 다시 보일 때 처음부터 부드럽게 올라온다 */
        return;
    }

    const int target = voice_get_mic_level();
    if (target > s_disp) {
        s_disp += (target - s_disp + 1) / 2; /* 어택: 빠르게 */
    } else if (target < s_disp) {
        s_disp -= (s_disp - target + 2) / 3; /* 릴리즈: 부드럽게 */
        if (s_disp < target) {
            s_disp = target;
        }
    }
    if (s_disp < 0) {
        s_disp = 0;
    } else if (s_disp > 100) {
        s_disp = 100;
    }

    for (int i = 0; i < s_n; i++) {
        if (s_g[i].root != NULL && gauge_shown(s_g[i].root)) {
            gauge_render(&s_g[i], s_disp);
        }
    }
}

lv_obj_t *mic_gauge_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    if (parent == NULL || s_n >= G_MAX || w <= 0 || h <= 0) {
        return NULL;
    }
    mic_gauge_t *g = &s_g[s_n];
    memset(g, 0, sizeof(*g));
    g->h = (int16_t)h;
    g->bar_w = (int16_t)((w - (G_BARS - 1) * G_GAP) / G_BARS);
    if (g->bar_w < 4) {
        g->bar_w = 4;
    }
    g->last_col = 0xFFFFFFFFu;

    g->root = lv_obj_create(parent);
    lv_obj_set_scrollable(g->root, false);
    lv_obj_set_clickable(g->root, false);
    lv_obj_set_style_bg_opa(g->root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g->root, 0, 0);
    lv_obj_set_style_pad_all(g->root, 0, 0);
    lv_obj_set_style_shadow_width(g->root, 0, 0);
    lv_obj_set_size(g->root, w, h);
    lv_obj_set_pos(g->root, x, y);

    for (int i = 0; i < G_BARS; i++) {
        lv_obj_t *col = lv_obj_create(g->root);
        lv_obj_set_scrollable(col, false);
        lv_obj_set_clickable(col, false);
        lv_obj_set_style_radius(col, g->bar_w / 2, 0);
        lv_obj_set_style_bg_color(col, lv_color_hex(G_COL_TRACK), 0);
        lv_obj_set_style_bg_opa(col, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(col, 0, 0);
        lv_obj_set_style_pad_all(col, 0, 0);
        lv_obj_set_style_shadow_width(col, 0, 0);
        lv_obj_set_size(col, g->bar_w, h);
        lv_obj_set_pos(col, i * (g->bar_w + G_GAP), 0);
        g->col[i] = col;

        lv_obj_t *fill = lv_obj_create(col);
        lv_obj_set_scrollable(fill, false);
        lv_obj_set_clickable(fill, false);
        lv_obj_set_style_radius(fill, g->bar_w / 2, 0);
        lv_obj_set_style_bg_color(fill, lv_color_hex(G_COL_LOW), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(fill, 0, 0);
        lv_obj_set_style_pad_all(fill, 0, 0);
        lv_obj_set_style_shadow_width(fill, 0, 0);
        lv_obj_set_size(fill, g->bar_w, 1);
        lv_obj_align(fill, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_hidden(fill, true);
        g->fill[i] = fill;
        g->last_h[i] = 0;
    }

    s_n++;
    if (s_timer == NULL) {
        s_timer = lv_timer_create(gauge_timer_cb, G_TICK_MS, NULL);
    }
    return g->root;
}
