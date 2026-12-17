/*
 * 고니봇 눈 애니메이션
 *
 * 루나(Loona) 스타일의 입체 발광 눈을 LVGL 9 이미지 버퍼로 직접 그린다.
 * - 가운데는 흰빛, 중간은 노랑, 바깥은 주황으로 번지는 480x480 AMOLED용 눈
 * - 깜빡임 / 시선 이동 / 터치 반응(기쁨·놀람·윙크·졸림)
 *
 * 같은 렌더러로 두 쌍을 그린다.
 *   big  : 232x216 스프라이트 2개, 전체 화면(큰 눈 모드)
 *   mini : 64x64 스프라이트 2개, v0.3.0~v0.4.11 시계 화면의 작은 눈
 *          (v0.4.12: 시계를 키우려고 시계 화면에서 빼서 지금은 초기화하지 않는다)
 *
 * 렌더링은 LVGL 타이머(= LVGL 태스크) 안에서만 일어나므로 별도 락이 필요 없다.
 */
#include "eye.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

static const char *TAG = "eye";

#define EYE_PX_BYTES 4 /* ARGB8888 (B,G,R,A) */

typedef struct {
    uint8_t r, g, b;
} rgb_t;

typedef struct {
    const char *key;
    rgb_t core, mid, edge;
} palette_t;

static const palette_t s_palettes[] = {
    {"orange", {255, 252, 236}, {255, 196, 70}, {255, 96, 0}},
    {"amber", {255, 250, 226}, {255, 216, 120}, {255, 152, 16}},
    {"red", {255, 240, 236}, {255, 138, 108}, {226, 34, 10}},
    {"ice", {242, 252, 255}, {150, 224, 255}, {20, 140, 255}},
};
#define PALETTE_NUM ((int)(sizeof(s_palettes) / sizeof(s_palettes[0])))

typedef enum {
    SH_OPEN = 0,
    SH_WIDE,
    SH_SLEEPY,
    SH_CLOSED,
    SH_ARC,
} eshape_t;

/* 눈 한 쌍의 기하 파라미터 */
typedef struct {
    int w, h;          /* 스프라이트 크기 */
    float rx, ry;      /* 기본 눈 반지름 */
    float arc_r, arc_t, arc_yc, arc_th; /* 웃는 눈 아치 */
    float halo;        /* 빛 번짐 (d=1 바깥으로 halo*rx 만큼) */
    float highlight;   /* 유리알 하이라이트 세기 */
    int left_x, top_y; /* 왼쪽 눈 스프라이트 위치 */
    int dx;            /* 두 눈의 x 간격 */
} geom_t;

/* 화면 배치 (480x480): 큰 눈 중심 x=158 / 322, y=250 */
static const geom_t G_BIG = {
    .w = 232, .h = 216,
    .rx = 44.0f, .ry = 54.0f,
    .arc_r = 62.0f, .arc_t = 14.0f, .arc_yc = 40.0f, .arc_th = 1.0f,
    .halo = 0.95f, .highlight = 0.55f,
    .left_x = 42, .top_y = 142, .dx = 164,
};

/* 참고: 탁상시계의 작은 눈 — v0.4.12부터 시계 화면에서 빼서 호출하는 곳이 없다.
 * 중심 (205,120) / (275,120), 지름 58px(번짐 포함) */
static const geom_t G_MINI = {
    .w = 64, .h = 64,
    .rx = 15.0f, .ry = 16.5f,
    .arc_r = 21.0f, .arc_t = 4.8f, .arc_yc = 13.6f, .arc_th = 1.0f,
    .halo = 0.95f, .highlight = 0.90f,
    .left_x = 173, .top_y = 88, .dx = 70,
};

typedef struct {
    const geom_t *g;
    lv_obj_t *img[2];
    uint8_t *base[2]; /* 표정 원본 (ARGB8888) */
    uint8_t *view[2]; /* 화면에 표시되는 버퍼 */
    lv_image_dsc_t dsc[2];
    eshape_t shape[2];

    float open;
    float applied_open;
    bool blinking;
    uint32_t blink_t0;
    uint32_t next_blink;
    int gaze_x, gaze_y, gaze_tx, gaze_ty;
    uint32_t next_gaze;
    uint32_t wake_t0;
    bool ready;
} pair_t;

static pair_t s_big;
static pair_t s_mini;
static bool s_color_ready = false;

static int s_palette_idx = 0;
static eye_expr_t s_expr = EYE_EXPR_NEUTRAL;
static uint32_t s_expr_until = 0;
static lv_timer_t *s_timer = NULL;

static inline float lerpf(float a, float b, float t)
{
    return a + (b - a) * t;
}

static inline float ease_in_out(float t)
{
    if (t <= 0.0f) {
        return 0.0f;
    }
    if (t >= 1.0f) {
        return 1.0f;
    }
    return t * t * (3.0f - 2.0f * t);
}

/* ---------- 스프라이트 렌더링 ---------- */

static void render_shape(uint8_t *dst, const geom_t *g, eshape_t shape, const palette_t *pal)
{
    const int W = g->w, H = g->h;
    const float cx = (float)W * 0.5f;
    const float cy = (float)H * 0.5f;

    float rx = g->rx, ry = g->ry, bright = 1.0f;

    switch (shape) {
    case SH_WIDE:
        rx = g->rx * 1.11f;
        ry = g->ry * 1.04f;
        bright = 1.06f;
        break;
    case SH_SLEEPY:
        rx = g->rx;
        ry = g->ry * 0.41f;
        break;
    case SH_CLOSED:
        rx = g->rx;
        ry = g->ry * 0.15f;
        break;
    default:
        break;
    }

    /* 하이라이트 감쇠 계수: 눈 크기에 맞춰 스케일 */
    const float hscale = (g->rx / 44.0f) * (g->rx / 44.0f);
    const float hden = 110.0f * hscale + 0.001f;

    for (int y = 0; y < H; y++) {
        uint8_t *row = dst + (size_t)y * (size_t)W * EYE_PX_BYTES;
        const float dy = (float)y + 0.5f - cy;
        for (int x = 0; x < W; x++) {
            const float dx = (float)x + 0.5f - cx;
            float d;
            float vfade = 1.0f;
            float ends = 1.0f;

            if (shape == SH_ARC) {
                const float ay = dy - g->arc_yc;
                const float r = sqrtf(dx * dx + ay * ay);
                d = fabsf(r - g->arc_r) / g->arc_t;
                /* 위쪽 원호만 남기고 좌우 끝은 부드럽게 줄인다 */
                const float phi = atan2f(ay, dx);
                const float u = fabsf(phi + 1.5707963f) / g->arc_th;
                if (u >= 1.0f) {
                    ends = 0.0f;
                } else if (u > 0.62f) {
                    const float f = 1.0f - (u - 0.62f) / 0.38f;
                    ends = f * f;
                }
            } else {
                const float nx = dx / rx;
                const float ny = dy / ry;
                d = sqrtf(nx * nx + ny * ny);
                vfade = 1.0f - 0.14f * (dy / ry);
            }

            float r, gg, b, k;
            if (d < 0.48f) {
                const float t = d / 0.48f;
                r = lerpf(pal->core.r, pal->mid.r, t);
                gg = lerpf(pal->core.g, pal->mid.g, t);
                b = lerpf(pal->core.b, pal->mid.b, t);
                k = 1.0f;
            } else if (d < 1.0f) {
                const float t = (d - 0.48f) / 0.52f;
                r = lerpf(pal->mid.r, pal->edge.r, t);
                gg = lerpf(pal->mid.g, pal->edge.g, t);
                b = lerpf(pal->mid.b, pal->edge.b, t);
                k = 1.0f;
            } else {
                const float e = d - 1.0f;
                if (e < g->halo) {
                    const float f = 1.0f - e / g->halo;
                    k = f * f;
                } else {
                    k = 0.0f;
                }
                r = pal->edge.r;
                gg = pal->edge.g;
                b = pal->edge.b;
            }

            k *= bright * vfade * ends;

            /* 유리알 느낌의 하이라이트 */
            const float hx = dx + 0.34f * rx;
            const float hy = dy + 0.40f * ry;
            const float hd = (hx * hx + hy * hy) / hden;
            const float hl = g->highlight * k / (1.0f + hd);

            float R = r * k + 255.0f * hl;
            float G = gg * k + 248.0f * hl;
            float B = b * k + 232.0f * hl;
            if (R > 255.0f) R = 255.0f;
            if (G > 255.0f) G = 255.0f;
            if (B > 255.0f) B = 255.0f;
            if (R < 0.0f) R = 0.0f;
            if (G < 0.0f) G = 0.0f;
            if (B < 0.0f) B = 0.0f;

            /* 알파 = 밝기. 겹쳐도 검정으로 덮이지 않고 빛이 더해진다. */
            const float m = (R > G) ? ((R > B) ? R : B) : ((G > B) ? G : B);
            uint8_t *px = row + (size_t)x * EYE_PX_BYTES;
            if (m < 1.0f) {
                px[0] = 0;
                px[1] = 0;
                px[2] = 0;
                px[3] = 0;
            } else {
                const float inv = 255.0f / m;
                float sr = R * inv;
                float sg = G * inv;
                float sb = B * inv;
                if (sr > 255.0f) sr = 255.0f;
                if (sg > 255.0f) sg = 255.0f;
                if (sb > 255.0f) sb = 255.0f;
                px[0] = (uint8_t)sb;
                px[1] = (uint8_t)sg;
                px[2] = (uint8_t)sr;
                px[3] = (uint8_t)m;
            }
        }
    }
}

/* 세로로 눌러 깜빡이는 모양을 만든다 (원본 행을 샘플링) */
static void squash_into(uint8_t *dst, const uint8_t *src, int W, int H, float open)
{
    const size_t row_bytes = (size_t)W * EYE_PX_BYTES;
    memset(dst, 0, row_bytes * (size_t)H);
    if (open >= 0.995f) {
        memcpy(dst, src, row_bytes * (size_t)H);
        return;
    }
    if (open < 0.02f) {
        open = 0.02f;
    }
    const float cy = (float)H * 0.5f;
    int rows = (int)((float)H * open);
    if (rows < 3) {
        rows = 3;
    }
    const int top = (H - rows) / 2;
    for (int y = 0; y < rows; y++) {
        const float sy = cy + ((float)y - (float)rows * 0.5f) / open;
        const int isy = (int)sy;
        if (isy < 0 || isy >= H) {
            continue;
        }
        memcpy(dst + (size_t)(top + y) * row_bytes, src + (size_t)isy * row_bytes, row_bytes);
    }
}

static void pair_apply_content(pair_t *p, int idx)
{
    if (!p->ready) {
        return;
    }
    squash_into(p->view[idx], p->base[idx], p->g->w, p->g->h, p->open);
    lv_obj_invalidate(p->img[idx]);
}

static void pair_apply_shapes(pair_t *p)
{
    if (!p->ready) {
        return;
    }
    const palette_t *pal = &s_palettes[s_palette_idx];
    for (int i = 0; i < 2; i++) {
        render_shape(p->base[i], p->g, p->shape[i], pal);
        pair_apply_content(p, i);
    }
    p->applied_open = p->open;
}

static void apply_all_shapes(void)
{
    pair_apply_shapes(&s_big);
    pair_apply_shapes(&s_mini);
}

static void pair_apply_expr(pair_t *p, eye_expr_t e)
{
    eshape_t l = SH_OPEN, r = SH_OPEN;
    switch (e) {
    case EYE_EXPR_HAPPY:
        l = SH_ARC;
        r = SH_ARC;
        break;
    case EYE_EXPR_SURPRISED:
        l = SH_WIDE;
        r = SH_WIDE;
        break;
    case EYE_EXPR_WINK:
        l = SH_ARC;
        r = SH_CLOSED;
        break;
    case EYE_EXPR_SLEEPY:
        l = SH_SLEEPY;
        r = SH_SLEEPY;
        break;
    default:
        l = SH_OPEN;
        r = SH_OPEN;
        break;
    }
    p->shape[0] = l;
    p->shape[1] = r;
    pair_apply_shapes(p);
}

static void apply_expr(eye_expr_t e)
{
    pair_apply_expr(&s_big, e);
    pair_apply_expr(&s_mini, e);
}

/* ---------- 애니메이션 ---------- */

static void pair_update_positions(pair_t *p)
{
    if (!p->ready) {
        return;
    }
    lv_obj_set_pos(p->img[0], p->g->left_x + p->gaze_x, p->g->top_y + p->gaze_y);
    lv_obj_set_pos(p->img[1], p->g->left_x + p->g->dx + p->gaze_x, p->g->top_y + p->gaze_y);
}

static void pair_set_open(pair_t *p, float open)
{
    if (open < 0.0f) {
        open = 0.0f;
    }
    if (open > 1.0f) {
        open = 1.0f;
    }
    p->open = open;
    if (fabsf(open - p->applied_open) < 0.008f) {
        return;
    }
    pair_apply_content(p, 0);
    pair_apply_content(p, 1);
    p->applied_open = open;
}

/* 시선 이동: 눈 크기에 맞춰 이동 범위를 줄인다 */
static int gaze_range_x(const pair_t *p)
{
    return (p->g->w > 100) ? 10 : 3;
}

static int gaze_range_y(const pair_t *p)
{
    return (p->g->h > 100) ? 5 : 2;
}

static void pair_tick(pair_t *p, uint32_t now)
{
    if (!p->ready) {
        return;
    }

    /* 부팅/깨어날 때 눈 뜨기 */
    if (p->wake_t0 != 0) {
        const uint32_t e = now - p->wake_t0;
        if (e >= 460) {
            pair_set_open(p, 1.0f);
            p->wake_t0 = 0;
            p->next_blink = now + 1400 + esp_random() % 2400;
        } else {
            pair_set_open(p, ease_in_out((float)e / 460.0f));
        }
    } else {
        /* 깜빡임 (표정이 고정된 동안은 쉼) */
        if (!p->blinking && s_expr == EYE_EXPR_NEUTRAL && (int32_t)(now - p->next_blink) >= 0) {
            p->blinking = true;
            p->blink_t0 = now;
        }
        if (p->blinking) {
            const uint32_t e = now - p->blink_t0;
            if (e < 90) {
                pair_set_open(p, 1.0f - ease_in_out((float)e / 90.0f));
            } else if (e < 130) {
                pair_set_open(p, 0.03f);
            } else if (e < 300) {
                pair_set_open(p, ease_in_out((float)(e - 130) / 170.0f));
            } else {
                pair_set_open(p, 1.0f);
                p->blinking = false;
                p->next_blink = now + 2200 + esp_random() % 4200;
                if ((esp_random() % 100) < 14) {
                    p->next_blink = now + 170; /* 가끔 두 번 깜빡 */
                }
            }
        }
    }

    /* 시선 이동 */
    if ((int32_t)(now - p->next_gaze) >= 0) {
        p->next_gaze = now + 1100 + esp_random() % 3200;
        const int rx = gaze_range_x(p);
        const int ry = gaze_range_y(p);
        p->gaze_tx = (int)(esp_random() % (uint32_t)(2 * rx + 1)) - rx;
        p->gaze_ty = (int)(esp_random() % (uint32_t)(2 * ry + 1)) - ry;
    }
    if (p->gaze_x != p->gaze_tx || p->gaze_y != p->gaze_ty) {
        if (p->gaze_x < p->gaze_tx) {
            p->gaze_x += (p->gaze_tx - p->gaze_x > 3) ? 2 : 1;
        } else if (p->gaze_x > p->gaze_tx) {
            p->gaze_x -= (p->gaze_x - p->gaze_tx > 3) ? 2 : 1;
        }
        if (p->gaze_y < p->gaze_ty) {
            p->gaze_y += 1;
        } else if (p->gaze_y > p->gaze_ty) {
            p->gaze_y -= 1;
        }
        pair_update_positions(p);
    }
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    const uint32_t now = lv_tick_get();

    /* 표정 만료 */
    if (s_expr != EYE_EXPR_NEUTRAL && (int32_t)(now - s_expr_until) > 0) {
        s_expr = EYE_EXPR_NEUTRAL;
        apply_expr(EYE_EXPR_NEUTRAL);
    }

    pair_tick(&s_big, now);
    pair_tick(&s_mini, now);
}

/* ---------- 공개 API ---------- */

static void *alloc_sprite(int w, int h)
{
    const size_t bytes = (size_t)w * (size_t)h * EYE_PX_BYTES;
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    }
    return p;
}

static bool pair_init(pair_t *p, lv_obj_t *parent, const geom_t *g)
{
    memset(p, 0, sizeof(*p));
    p->g = g;
    const size_t bytes = (size_t)g->w * (size_t)g->h * EYE_PX_BYTES;

    for (int i = 0; i < 2; i++) {
        p->base[i] = alloc_sprite(g->w, g->h);
        p->view[i] = alloc_sprite(g->w, g->h);
        if (p->base[i] == NULL || p->view[i] == NULL) {
            ESP_LOGE(TAG, "눈 버퍼 할당 실패 (%dx%d, PSRAM 확인 필요)", g->w, g->h);
            return false;
        }
        memset(p->base[i], 0, bytes);
        memset(p->view[i], 0, bytes);

        lv_image_dsc_t *d = &p->dsc[i];
        memset(d, 0, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_ARGB8888;
        d->header.flags = 0;
        d->header.w = g->w;
        d->header.h = g->h;
        d->header.stride = g->w * EYE_PX_BYTES;
        d->data_size = (uint32_t)bytes;
        d->data = (const uint8_t *)p->view[i];

        p->img[i] = lv_image_create(parent);
        lv_image_set_src(p->img[i], d);
        lv_obj_set_clickable(p->img[i], false);
    }

    p->ready = true;
    p->shape[0] = SH_OPEN;
    p->shape[1] = SH_OPEN;
    p->open = 0.0f;
    p->applied_open = -1.0f;
    p->wake_t0 = lv_tick_get();

    const uint32_t now = lv_tick_get();
    p->next_gaze = now + 900;
    p->next_blink = now + 3000;

    pair_apply_shapes(p);
    pair_update_positions(p);
    return true;
}

bool eye_init(lv_obj_t *parent)
{
    if (!pair_init(&s_big, parent, &G_BIG)) {
        return false;
    }
    s_palette_idx = 0;
    s_expr = EYE_EXPR_NEUTRAL;
    if (s_timer == NULL) {
        s_timer = lv_timer_create(tick_cb, 25, NULL);
    }
    ESP_LOGI(TAG, "큰 눈 초기화 완료 (%dx%d x2)", G_BIG.w, G_BIG.h);
    return true;
}

bool eye_mini_init(lv_obj_t *parent)
{
    if (!pair_init(&s_mini, parent, &G_MINI)) {
        return false;
    }
    if (s_timer == NULL) {
        s_timer = lv_timer_create(tick_cb, 25, NULL);
    }
    ESP_LOGI(TAG, "작은 눈 초기화 완료 (%dx%d x2)", G_MINI.w, G_MINI.h);
    return true;
}

void eye_wake(void)
{
    s_big.wake_t0 = lv_tick_get();
    s_big.blinking = false;
    s_big.next_blink = lv_tick_get() + 3000;
}

void eye_set_expression(eye_expr_t expr, uint32_t hold_ms)
{
    s_expr = expr;
    s_expr_until = lv_tick_get() + hold_ms;
    s_big.blinking = false;
    s_mini.blinking = false;
    apply_expr(expr);
}

eye_expr_t eye_get_expression(void)
{
    return s_expr;
}

void eye_react(void)
{
    const uint32_t r = esp_random() % 100;
    if (r < 45) {
        eye_set_expression(EYE_EXPR_HAPPY, 1300);
    } else if (r < 72) {
        eye_set_expression(EYE_EXPR_SURPRISED, 850);
    } else if (r < 90) {
        eye_set_expression(EYE_EXPR_WINK, 1100);
    } else {
        eye_set_expression(EYE_EXPR_SLEEPY, 900);
    }
}

void eye_set_color(int index)
{
    if (index < 0 || index >= PALETTE_NUM) {
        index = 0;
    }
    if (index == s_palette_idx && s_color_ready) {
        return;
    }
    s_color_ready = true;
    s_palette_idx = index;
    apply_all_shapes();
}

int eye_get_color(void)
{
    return s_palette_idx;
}

const char *eye_expr_key(eye_expr_t e)
{
    switch (e) {
    case EYE_EXPR_HAPPY:
        return "happy";
    case EYE_EXPR_SURPRISED:
        return "surprised";
    case EYE_EXPR_WINK:
        return "wink";
    case EYE_EXPR_SLEEPY:
        return "sleepy";
    default:
        return "neutral";
    }
}

int eye_expr_from_key(const char *key)
{
    if (key == NULL) {
        return -1;
    }
    if (strcmp(key, "neutral") == 0 || strcmp(key, "default") == 0) {
        return EYE_EXPR_NEUTRAL;
    }
    if (strcmp(key, "happy") == 0) {
        return EYE_EXPR_HAPPY;
    }
    if (strcmp(key, "surprised") == 0) {
        return EYE_EXPR_SURPRISED;
    }
    if (strcmp(key, "wink") == 0) {
        return EYE_EXPR_WINK;
    }
    if (strcmp(key, "sleepy") == 0) {
        return EYE_EXPR_SLEEPY;
    }
    return -1;
}

const char *eye_color_key(int index)
{
    if (index < 0 || index >= PALETTE_NUM) {
        index = 0;
    }
    return s_palettes[index].key;
}

int eye_color_from_key(const char *key)
{
    if (key == NULL) {
        return -1;
    }
    for (int i = 0; i < PALETTE_NUM; i++) {
        if (strcmp(key, s_palettes[i].key) == 0) {
            return i;
        }
    }
    return -1;
}

int eye_color_count(void)
{
    return PALETTE_NUM;
}
