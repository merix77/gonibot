/*
 * 고니봇 눈 애니메이션
 *
 * 루나(Loona) 스타일의 입체 발광 눈을 LVGL 9 이미지 버퍼로 직접 그린다.
 * - 가운데는 흰빛, 중간은 노랑, 바깥은 주황으로 번지는 480x480 AMOLED용 눈
 * - 깜빡임 / 시선 이동 / 터치 반응(기쁨·놀람·윙크·졸림)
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

#define EYE_W 232
#define EYE_H 216
#define EYE_PX_BYTES 4 /* ARGB8888 (B,G,R,A) */

/* 화면 배치 (480x480): 눈 중심 x=158 / 322, y=250 */
#define EYE_TOP_Y   142
#define EYE_LEFT_X  42
#define EYE_RIGHT_X 206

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

typedef struct {
    lv_obj_t *img;
    uint8_t *base; /* 표정 원본 (ARGB8888) */
    uint8_t *view; /* 화면에 표시되는 버퍼 */
    lv_image_dsc_t dsc;
} eye_view_t;

static eye_view_t s_eyes[2];
static bool s_ready = false;
static int s_palette_idx = 0;
static eshape_t s_shape[2] = {SH_OPEN, SH_OPEN};

static eye_expr_t s_expr = EYE_EXPR_NEUTRAL;
static uint32_t s_expr_until = 0;

static float s_open = 1.0f;
static float s_applied_open = -1.0f;

static bool s_blinking = false;
static uint32_t s_blink_t0 = 0;
static uint32_t s_next_blink = 0;

static int s_gaze_x = 0, s_gaze_y = 0;
static int s_gaze_tx = 0, s_gaze_ty = 0;
static uint32_t s_next_gaze = 0;

static uint32_t s_wake_t0 = 0;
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

static void render_shape(uint8_t *dst, eshape_t shape, const palette_t *pal)
{
    const float cx = (float)EYE_W * 0.5f;
    const float cy = (float)EYE_H * 0.5f;
    const float HALO = 0.95f; /* d=1 바깥으로 0.95*ry 만큼 번지고 0으로 끝난다 */

    float rx = 44.0f, ry = 54.0f, bright = 1.0f;

    /* 웃는 눈 아치: 중심을 눈 아래쪽에 두고 위쪽 원호만 쓴다 */
    const float arc_r = 62.0f, arc_t = 14.0f, arc_yc = 40.0f, arc_th = 1.0f;

    switch (shape) {
    case SH_WIDE:
        rx = 49.0f;
        ry = 56.0f;
        bright = 1.06f;
        break;
    case SH_SLEEPY:
        rx = 44.0f;
        ry = 22.0f;
        break;
    case SH_CLOSED:
        rx = 44.0f;
        ry = 8.0f;
        break;
    default:
        break;
    }

    for (int y = 0; y < EYE_H; y++) {
        uint8_t *row = dst + (size_t)y * EYE_W * EYE_PX_BYTES;
        const float dy = (float)y + 0.5f - cy;
        for (int x = 0; x < EYE_W; x++) {
            const float dx = (float)x + 0.5f - cx;
            float d;
            float vfade = 1.0f;
            float ends = 1.0f;

            if (shape == SH_ARC) {
                const float ay = dy - arc_yc;
                const float r = sqrtf(dx * dx + ay * ay);
                d = fabsf(r - arc_r) / arc_t;
                /* 위쪽 원호만 남기고 좌우 끝은 부드럽게 줄인다 */
                const float phi = atan2f(ay, dx);
                const float u = fabsf(phi + 1.5707963f) / arc_th;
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

            float r, g, b, k;
            if (d < 0.48f) {
                const float t = d / 0.48f;
                r = lerpf(pal->core.r, pal->mid.r, t);
                g = lerpf(pal->core.g, pal->mid.g, t);
                b = lerpf(pal->core.b, pal->mid.b, t);
                k = 1.0f;
            } else if (d < 1.0f) {
                const float t = (d - 0.48f) / 0.52f;
                r = lerpf(pal->mid.r, pal->edge.r, t);
                g = lerpf(pal->mid.g, pal->edge.g, t);
                b = lerpf(pal->mid.b, pal->edge.b, t);
                k = 1.0f;
            } else {
                const float e = d - 1.0f;
                if (e < HALO) {
                    const float f = 1.0f - e / HALO;
                    k = f * f;
                } else {
                    k = 0.0f;
                }
                r = pal->edge.r;
                g = pal->edge.g;
                b = pal->edge.b;
            }

            k *= bright * vfade * ends;

            /* 유리알 느낌의 하이라이트 */
            const float hx = dx + 0.34f * rx;
            const float hy = dy + 0.40f * ry;
            const float hd = (hx * hx + hy * hy) / 110.0f;
            const float hl = 0.55f * k / (1.0f + hd);

            float R = r * k + 255.0f * hl;
            float G = g * k + 248.0f * hl;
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
static void squash_into(uint8_t *dst, const uint8_t *src, float open)
{
    const size_t bytes = (size_t)EYE_W * EYE_H * EYE_PX_BYTES;
    memset(dst, 0, bytes);
    if (open >= 0.995f) {
        memcpy(dst, src, bytes);
        return;
    }
    if (open < 0.02f) {
        open = 0.02f;
    }
    const float cy = (float)EYE_H * 0.5f;
    int rows = (int)((float)EYE_H * open);
    if (rows < 3) {
        rows = 3;
    }
    const int top = (EYE_H - rows) / 2;
    for (int y = 0; y < rows; y++) {
        const float sy = cy + ((float)y - (float)rows * 0.5f) / open;
        const int isy = (int)sy;
        if (isy < 0 || isy >= EYE_H) {
            continue;
        }
        memcpy(dst + (size_t)(top + y) * EYE_W * EYE_PX_BYTES,
               src + (size_t)isy * EYE_W * EYE_PX_BYTES,
               (size_t)EYE_W * EYE_PX_BYTES);
    }
}

static void apply_content(int idx)
{
    if (!s_ready) {
        return;
    }
    squash_into(s_eyes[idx].view, s_eyes[idx].base, s_open);
    lv_obj_invalidate(s_eyes[idx].img);
}

static void apply_shapes(void)
{
    if (!s_ready) {
        return;
    }
    const palette_t *pal = &s_palettes[s_palette_idx];
    for (int i = 0; i < 2; i++) {
        render_shape(s_eyes[i].base, s_shape[i], pal);
        apply_content(i);
    }
    s_applied_open = s_open;
}

static void apply_expr(eye_expr_t e)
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
    s_shape[0] = l;
    s_shape[1] = r;
    apply_shapes();
}

/* ---------- 애니메이션 ---------- */

static void update_positions(void)
{
    if (!s_ready) {
        return;
    }
    lv_obj_set_pos(s_eyes[0].img, EYE_LEFT_X + s_gaze_x, EYE_TOP_Y + s_gaze_y);
    lv_obj_set_pos(s_eyes[1].img, EYE_RIGHT_X + s_gaze_x, EYE_TOP_Y + s_gaze_y);
}

static void set_open(float open)
{
    if (open < 0.0f) {
        open = 0.0f;
    }
    if (open > 1.0f) {
        open = 1.0f;
    }
    s_open = open;
    if (fabsf(open - s_applied_open) < 0.008f) {
        return;
    }
    apply_content(0);
    apply_content(1);
    s_applied_open = open;
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_ready) {
        return;
    }
    const uint32_t now = lv_tick_get();

    /* 부팅 직후 눈 뜨기 */
    if (s_wake_t0 != 0) {
        const uint32_t e = now - s_wake_t0;
        if (e >= 460) {
            set_open(1.0f);
            s_wake_t0 = 0;
            s_next_blink = now + 1400 + esp_random() % 2400;
        } else {
            set_open(ease_in_out((float)e / 460.0f));
        }
    } else {
        /* 표정 만료 */
        if (s_expr != EYE_EXPR_NEUTRAL && (int32_t)(now - s_expr_until) > 0) {
            s_expr = EYE_EXPR_NEUTRAL;
            apply_expr(EYE_EXPR_NEUTRAL);
        }

        /* 깜빡임 */
        if (!s_blinking && s_expr == EYE_EXPR_NEUTRAL && (int32_t)(now - s_next_blink) >= 0) {
            s_blinking = true;
            s_blink_t0 = now;
        }
        if (s_blinking) {
            const uint32_t e = now - s_blink_t0;
            if (e < 90) {
                set_open(1.0f - ease_in_out((float)e / 90.0f));
            } else if (e < 130) {
                set_open(0.03f);
            } else if (e < 300) {
                set_open(ease_in_out((float)(e - 130) / 170.0f));
            } else {
                set_open(1.0f);
                s_blinking = false;
                s_next_blink = now + 2200 + esp_random() % 4200;
                if ((esp_random() % 100) < 14) {
                    s_next_blink = now + 170; /* 가끔 두 번 깜빡 */
                }
            }
        }
    }

    /* 시선 이동 */
    if ((int32_t)(now - s_next_gaze) >= 0) {
        s_next_gaze = now + 1100 + esp_random() % 3200;
        s_gaze_tx = (int)(esp_random() % 21) - 10;
        s_gaze_ty = (int)(esp_random() % 11) - 5;
    }
    if (s_gaze_x != s_gaze_tx || s_gaze_y != s_gaze_ty) {
        if (s_gaze_x < s_gaze_tx) {
            s_gaze_x += (s_gaze_tx - s_gaze_x > 3) ? 2 : 1;
        } else if (s_gaze_x > s_gaze_tx) {
            s_gaze_x -= (s_gaze_x - s_gaze_tx > 3) ? 2 : 1;
        }
        if (s_gaze_y < s_gaze_ty) {
            s_gaze_y += 1;
        } else if (s_gaze_y > s_gaze_ty) {
            s_gaze_y -= 1;
        }
        update_positions();
    }
}

/* ---------- 공개 API ---------- */

static void *alloc_sprite(void)
{
    const size_t bytes = (size_t)EYE_W * EYE_H * EYE_PX_BYTES;
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    }
    return p;
}

bool eye_init(lv_obj_t *parent)
{
    for (int i = 0; i < 2; i++) {
        s_eyes[i].base = alloc_sprite();
        s_eyes[i].view = alloc_sprite();
        if (s_eyes[i].base == NULL || s_eyes[i].view == NULL) {
            ESP_LOGE(TAG, "눈 버퍼 할당 실패 (PSRAM 확인 필요)");
            s_ready = false;
            return false;
        }
        memset(s_eyes[i].base, 0, (size_t)EYE_W * EYE_H * EYE_PX_BYTES);
        memset(s_eyes[i].view, 0, (size_t)EYE_W * EYE_H * EYE_PX_BYTES);

        lv_image_dsc_t *d = &s_eyes[i].dsc;
        memset(d, 0, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_ARGB8888;
        d->header.flags = 0;
        d->header.w = EYE_W;
        d->header.h = EYE_H;
        d->header.stride = EYE_W * EYE_PX_BYTES;
        d->data_size = (uint32_t)(EYE_W * EYE_H * EYE_PX_BYTES);
        d->data = (const uint8_t *)s_eyes[i].view;

        s_eyes[i].img = lv_image_create(parent);
        lv_image_set_src(s_eyes[i].img, d);
    }

    s_ready = true;
    s_palette_idx = 0;
    s_expr = EYE_EXPR_NEUTRAL;
    s_open = 0.0f;
    s_wake_t0 = lv_tick_get();
    apply_shapes();
    update_positions();
    s_next_gaze = lv_tick_get() + 900;
    s_next_blink = lv_tick_get() + 3000;

    if (s_timer == NULL) {
        s_timer = lv_timer_create(tick_cb, 25, NULL);
    }
    ESP_LOGI(TAG, "눈 초기화 완료 (%dx%d x2, 팔레트 %s)", EYE_W, EYE_H, s_palettes[0].key);
    return true;
}

void eye_set_expression(eye_expr_t expr, uint32_t hold_ms)
{
    if (!s_ready) {
        return;
    }
    s_expr = expr;
    s_expr_until = lv_tick_get() + hold_ms;
    s_blinking = false;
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
    if (index == s_palette_idx) {
        return;
    }
    s_palette_idx = index;
    apply_shapes();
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
