/*
 * 고니봇 v2.0.9 — 아날로그 36mm 스윕 시계 순수 렌더러 (LVGL 비의존)
 *
 *  [1] 각도  clock_angles() — 소수 초까지 연속 보간하는 오토매틱 스윕 각도
 *  [2] 기본 다이얼 clock_render_default_dial() — 무로고 블랙·골드 36mm 다이얼 (RGB565)
 *  [3] 바늘  clock_render_hands() — 샴페인 골드 3면 배톤 바늘 + 중앙 캡 (ARGB8888 레이어)
 *
 *  좌표계: 466×466 캔버스, 중심 (233, 233), 실물 36mm = 377px 지름.
 *  각도: 12시 = 0°, 시계방향 +. 길이 방향 u = (sin θ, -cos θ), 오른쪽 수직 v = (cos θ, sin θ).
 *  ARGB8888 픽셀 메모리 순서는 LVGL(lv_color32_t) 과 같은 B, G, R, A (straight alpha).
 */
#include "clock_render.h"

#include <math.h>
#include <string.h>

#define PI_F  3.14159265358979323846f
#define TAU_F 6.28318530717958647692f

static inline float clampf(float v, float lo, float hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline float lerpf(float a, float b, float t)
{
    return a + (b - a) * t;
}

static inline uint16_t rgb565f(float r, float g, float b)
{
    int ri = (int)(r + 0.5f);
    int gi = (int)(g + 0.5f);
    int bi = (int)(b + 0.5f);
    if (ri < 0) {
        ri = 0;
    } else if (ri > 255) {
        ri = 255;
    }
    if (gi < 0) {
        gi = 0;
    } else if (gi > 255) {
        gi = 255;
    }
    if (bi < 0) {
        bi = 0;
    } else if (bi > 255) {
        bi = 255;
    }
    return (uint16_t)(((ri & 0xF8) << 8) | ((gi & 0xFC) << 3) | (bi >> 3));
}

/* ============================================================================
 * [1] 바늘 각도 — 오토매틱 스윕 (소수 초까지 연속 보간, 25fps 면 프레임당 0.24°)
 * ========================================================================== */
void clock_angles(double sec_in_minute, int hour, int minute, float *hour_deg, float *min_deg, float *sec_deg)
{
    double s = sec_in_minute;
    if (!(s >= 0.0)) { /* NaN · 음수 방어 */
        s = 0.0;
    }
    if (s >= 60.0) {
        s = fmod(s, 60.0);
    }
    const int m = ((minute % 60) + 60) % 60;
    const int h12 = ((hour % 12) + 12) % 12;
    if (sec_deg != NULL) {
        *sec_deg = (float)(s * 6.0);                             /* 1초 = 6° */
    }
    if (min_deg != NULL) {
        *min_deg = (float)(((double)m + s / 60.0) * 6.0);        /* 1분 = 6° */
    }
    if (hour_deg != NULL) {
        *hour_deg = (float)(((double)h12 + (double)m / 60.0 + s / 3600.0) * 30.0); /* 1시간 = 30° */
    }
}

/* ============================================================================
 * [2] 기본 무로고 36mm 다이얼 — 순수 블랙 배경 · 플루티드 골드 베젤 · 10포인트 바 마커 · 3시 흰 날짜창
 * ========================================================================== */
#define DEF_CX       233.0f
#define DEF_CY       233.0f
#define DEF_R        188.5f /* 377px 지름 / 2 */
#define DEF_BEZEL_IN 167.0f
#define DEF_FLUTES   72.0f

/* AA 원(원점 기준 반지름 d)의 알파: 경계 ±0.5px */
static inline float disc_cov(float d, float radius)
{
    return clampf(0.5f - (d - radius), 0.0f, 1.0f);
}

/* 축 정렬 직사각형(a∈[a0,a1], p∈[p0,p1]) SDF — 바깥이 + */
static inline float rect_sdf(float a, float p, float a0, float a1, float p0, float p1)
{
    const float da = fmaxf(a0 - a, a - a1);
    const float dp = fmaxf(p0 - p, p - p1);
    return fmaxf(da, dp);
}

void clock_render_default_dial(uint16_t *dst)
{
    if (dst == NULL) {
        return;
    }
    memset(dst, 0, CLOCK_DIAL_BYTES); /* 순수 블랙 */

    const float cx = DEF_CX;
    const float cy = DEF_CY;
    const float r_out = DEF_R;
    const float r_face = 161.5f;      /* 문자판 반지름 */
    const int x0 = (int)floorf(cx - r_out - 1.0f);
    const int x1 = (int)ceilf(cx + r_out + 1.0f);
    const int y0 = (int)floorf(cy - r_out - 1.0f);
    const int y1 = (int)ceilf(cy + r_out + 1.0f);

    /* 날짜창 중심(캔버스 중심 기준 상대 좌표) — 3시 방향 */
    const float wcx = (float)CLOCK_DATE_CX - DEF_CX;
    const float wcy = (float)CLOCK_DATE_CY - DEF_CY;

    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= CLOCK_CANVAS_H) {
            continue;
        }
        const float py = (y + 0.5f) - cy;
        const int row = y * CLOCK_CANVAS_W;
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= CLOCK_CANVAS_W) {
                continue;
            }
            const float px = (x + 0.5f) - cx;
            const float r = sqrtf(px * px + py * py);
            if (r > r_out + 1.0f) {
                continue; /* 다이얼 밖은 순수 블랙 */
            }
            const float th = atan2f(px, -py); /* 0 = 12시, 시계방향 + */

            /* 프리멀티플라이드 누적 — 마지막에 검정 배경 위 결과 그대로 RGB565 */
            float ar = 0.0f, ag = 0.0f, ab = 0.0f, aa = 0.0f;
#define D_OVER(rr, gg, bb, cc)                                                         \
    do {                                                                               \
        float c_ = (cc);                                                               \
        if (c_ > 0.0f) {                                                               \
            if (c_ > 1.0f) {                                                           \
                c_ = 1.0f;                                                             \
            }                                                                          \
            ar = (rr) * c_ + ar * (1.0f - c_);                                         \
            ag = (gg) * c_ + ag * (1.0f - c_);                                         \
            ab = (bb) * c_ + ab * (1.0f - c_);                                         \
            aa = c_ + aa * (1.0f - c_);                                                \
        }                                                                              \
    } while (0)

            /* --- ① 문자판: 깊은 검정 선버스트 --- */
            if (r < r_face + 0.75f) {
                const float cov = clampf(r_face + 0.5f - r, 0.0f, 1.0f);
                const float rr = clampf(r / r_face, 0.0f, 1.0f);
                const float sun = 0.5f + 0.5f * cosf(th * 12.0f + 0.4f); /* 12줄기 선버스트 */
                const float sun2 = sun * sun * (3.0f - 2.0f * sun);
                const float v = (11.0f + 15.0f * sun2) * (1.0f - 0.60f * powf(rr, 1.6f)) + 4.0f * (1.0f - rr);
                D_OVER(v * 0.94f, v * 0.97f, v * 1.07f, cov); /* 살짝 푸른 검정 */
            }

            /* --- ② 분 트랙: 얇은 원 + 60분 눈금 (5분 단위 굵게) --- */
            if (r > 146.0f && r < 157.0f) {
                const float ring = clampf(0.5f - (fabsf(r - 155.4f) - 0.42f), 0.0f, 1.0f);
                D_OVER(198, 170, 106, ring);
                const float tm = th * (60.0f / TAU_F);
                const float mf = floorf(tm + 0.5f);
                const float dm = fabsf(tm - mf) * (TAU_F / 60.0f) * r; /* 가장 가까운 분선까지 호 길이 px */
                const int mi = ((int)mf % 60 + 60) % 60;
                const bool major = (mi % 5) == 0;
                const float hw = major ? 0.95f : 0.45f;
                const float rr0 = major ? 148.4f : 151.2f;
                const float rr1 = major ? 155.4f : 154.6f;
                const float crad = clampf(0.5f - (fabsf(r - (rr0 + rr1) * 0.5f) - (rr1 - rr0) * 0.5f), 0.0f, 1.0f);
                const float cang = clampf(hw - dm + 0.5f, 0.0f, 1.0f);
                D_OVER(major ? 216 : 152, major ? 188 : 130, major ? 120 : 78, crad * cang);
            }

            /* --- ③ 아워 마커: 10포인트 골드 바(1·2·4·5·6·7·8·9·10·11시) + 12시 더블 바톤 --- */
            if (r > 122.0f && r < 149.5f) {
                const float hf = th * (12.0f / TAU_F);
                const int hi = (((int)floorf(hf + 0.5f)) % 12 + 12) % 12; /* 0 = 12시 */
                if (hi != 3) {                                              /* 3시 자리는 날짜창 */
                    const float ha = (float)hi * (TAU_F / 12.0f);
                    const float sa = sinf(ha), ca = cosf(ha);
                    const float a = px * sa - py * ca; /* 12시 방향이 +a */
                    const float p = px * ca + py * sa; /* 수직 +p (오른쪽) */
                    float sd;
                    if (hi == 0) {
                        const float ap = fabsf(p); /* 12시: 더블 바톤 */
                        sd = fmaxf(rect_sdf(a, 0.0f, 122.5f, 147.5f, 0.0f, 0.0f), fmaxf(2.6f - ap, ap - 5.8f));
                    } else {
                        sd = rect_sdf(a, p, 125.5f, 147.5f, -2.9f, 2.9f);
                    }
                    const float cov = clampf(0.5f - sd, 0.0f, 1.0f);
                    if (cov > 0.0f) {
                        const float t = clampf(p / 1.6f + 0.5f, 0.0f, 1.0f); /* 왼쪽 밝은 면 → 오른쪽 진한 면 */
                        const float cr = lerpf(244.0f, 168.0f, t);
                        const float cg = lerpf(230.0f, 138.0f, t);
                        const float cb = lerpf(194.0f, 86.0f, t);
                        /* 바깥 0.8px 는 진한 브론즈 테두리 */
                        const float rim = clampf(0.5f - (sd + 0.9f), 0.0f, 1.0f);
                        D_OVER(lerpf(cr, 72.0f, rim), lerpf(cg, 54.0f, rim), lerpf(cb, 28.0f, rim), cov);
                    }
                }
            }

            /* --- ④ 3시 날짜창: 흰 라운드 사각형 + 골드 테두리 --- */
            {
                const float qx = px - wcx;
                const float qy = py - wcy;
                const float hx = (float)CLOCK_DATE_WIN_W * 0.5f;
                const float hy = (float)CLOCK_DATE_WIN_H * 0.5f;
                const float rad = 6.0f;
                const float ax = fabsf(qx) - (hx - rad);
                const float ay = fabsf(qy) - (hy - rad);
                const float ox = fmaxf(ax, 0.0f), oy = fmaxf(ay, 0.0f);
                const float sd = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(ax, ay), 0.0f) - rad;
                if (sd < 1.0f) {
                    const float cf = clampf(0.5f - sd, 0.0f, 1.0f);
                    const float inner = clampf(0.5f - (sd + 1.8f), 0.0f, 1.0f);
                    D_OVER(168, 138, 86, cf - inner); /* 골드 테두리 1.8px */
                    D_OVER(248, 248, 244, inner);     /* 흰 날짜창 */
                }
            }

            /* --- ⑤ 안쪽 얇은 골드 링(리호트) --- */
            if (r > 159.0f && r < 168.0f) {
                const float cov = clampf(0.5f - (fabsf(r - 163.3f) - 3.1f), 0.0f, 1.0f);
                if (cov > 0.0f) {
                    const float sh = 0.60f + 0.28f * cosf(2.0f * (th + 0.7f)) + 0.12f * (-sinf(th));
                    const float v = clampf(sh, 0.0f, 1.0f);
                    D_OVER(lerpf(118.0f, 250.0f, v), lerpf(90.0f, 226.0f, v), lerpf(38.0f, 166.0f, v), cov);
                }
            }

            /* --- ⑥ 플루티드 베젤 (72 플루트 골드) --- */
            if (r > 166.0f) {
                const float cov_out = clampf(r_out + 0.5f - r, 0.0f, 1.0f);
                const float cov_in = clampf(r - 166.5f, 0.0f, 1.0f);
                const float cov = cov_out * cov_in;
                if (cov > 0.0f) {
                    const float rb = clampf((r - DEF_BEZEL_IN) / (r_out - DEF_BEZEL_IN), 0.0f, 1.0f);
                    float f = 0.5f + 0.5f * cosf(th * DEF_FLUTES);
                    f = f * f * (3.0f - 2.0f * f);
                    f = powf(f, 1.35f);
                    const float rad = sinf(PI_F * rb); /* 가운데 밝고 안팎 어둡게 */
                    const float light = 0.58f + 0.42f * (-sinf(th)); /* 위쪽(12시)이 밝게 */
                    float v = (0.12f + 0.88f * f) * (0.45f + 0.55f * rad) * light;
                    v = clampf(v, 0.0f, 1.0f);
                    D_OVER(lerpf(96.0f, 255.0f, v), lerpf(72.0f, 238.0f, v), lerpf(28.0f, 182.0f, v), cov);
                }
            }
#undef D_OVER
            if (aa > 0.0f) {
                dst[row + x] = rgb565f(ar, ag, ab); /* 프리멀티플라이드 → 검정 배경 위 최종색 */
            }
        }
    }
}

/* ============================================================================
 * [3] 바늘 — 샴페인 골드 3면 배톤 (밝은 면 #F4E6C2 · 몸통 #A88A56 · 진한 브론즈 #48361C) + 중앙 캡
 * ========================================================================== */
typedef struct {
    uint8_t b, g, r, a; /* LVGL ARGB8888 = B, G, R, A */
} px32_t;

typedef struct {
    float len;   /* 중심 → 끝 (px) */
    float tail;  /* 중심 → 꼬리 끝 (px, 반대 방향) */
    float width; /* 꼬리 쪽 폭 (px) */
    float tip;   /* 끝 폭 = width × tip */
    float ext;   /* 뾰족 끝 여분 (px) */
    uint8_t hi[3], mid[3], lo[3];
} clock_hand_spec_t;

/* 사용자 최종 확정 치수 (2026-12-26 08:40) — 시 → 분 → 초 순서로 칠한다(초침이 맨 위, 실제 시계와 같음) */
static const clock_hand_spec_t s_hands[3] = {
    /* 시침  length 94 · tail 17 · width 8.5 · #F8EAC6 / #AA8C56 / #48361C */
    {94.0f, 17.0f, 8.5f, 0.42f, 0.8f, {248, 234, 198}, {170, 140, 86}, {72, 54, 28}},
    /* 분침  length 133 · tail 20 · width 6.5 · #FCEFCE / #A58652 / #44321A */
    {133.0f, 20.0f, 6.5f, 0.42f, 0.8f, {252, 239, 206}, {165, 134, 82}, {68, 50, 26}},
    /* 초침  length 148 · tail 37 · width 2.4 · #FFF3D4 / #B6985F / #543E1E */
    {148.0f, 37.0f, 2.4f, 0.28f, 1.2f, {255, 243, 212}, {182, 152, 95}, {84, 62, 30}},
};

/* 중앙 캡 — #CAAC70 (몸통) · #F2E2BC (안쪽 돔) · #A88A56 (핀) */
#define CAP_R      7.3f
#define CAP_R_IN   4.5f
#define CAP_R_PIN  1.9f
#define CAP_RIM    0.9f

typedef struct {
    float x[6], y[6];
    float nx[6], ny[6];
    int n;
} poly_t;

/* 볼록 다각형(CCW)의 모서리 바깥 법선을 미리 계산 */
static void poly_set(poly_t *p, const float (*v)[2], int n)
{
    p->n = n;
    for (int i = 0; i < n; i++) {
        const float x1 = v[i][0], y1 = v[i][1];
        const float x2 = v[(i + 1) % n][0], y2 = v[(i + 1) % n][1];
        p->x[i] = x1;
        p->y[i] = y1;
        const float ex = x2 - x1, ey = y2 - y1;
        const float inv = 1.0f / sqrtf(ex * ex + ey * ey);
        p->nx[i] = ey * inv;  /* CCW → 오른쪽이 바깥 */
        p->ny[i] = -ex * inv;
    }
}

/* 볼록 다각형 부호 있는 거리 (안쪽이 -, 바깥이 +) */
static inline float poly_sdf(const poly_t *p, float x, float y)
{
    float d = -1e30f;
    for (int i = 0; i < p->n; i++) {
        const float dd = (x - p->x[i]) * p->nx[i] + (y - p->y[i]) * p->ny[i];
        if (dd > d) {
            d = dd;
        }
    }
    return d;
}

static inline float poly_cov(const poly_t *p, float x, float y)
{
    const float c = 0.5f - poly_sdf(p, x, y);
    return (c <= 0.0f) ? 0.0f : ((c >= 1.0f) ? 1.0f : c);
}

/* straight-alpha 'over' 합성 + 새로 칠한 픽셀을 dirty 목록에 기록 */
static inline void layer_over(px32_t *layer, int idx, float r, float g, float b, float sa, clock_dirty_t *dirty)
{
    if (sa <= (1.0f / 512.0f)) {
        return;
    }
    px32_t *d = &layer[idx];
    const float da = (float)d->a * (1.0f / 255.0f);
    if (da <= 0.0f) {
        d->r = (uint8_t)(r + 0.5f);
        d->g = (uint8_t)(g + 0.5f);
        d->b = (uint8_t)(b + 0.5f);
        d->a = (uint8_t)(sa * 255.0f + 0.5f);
        if (dirty != NULL) {
            if (dirty->n < dirty->cap) {
                dirty->list[dirty->n++] = (uint32_t)idx;
            } else {
                dirty->overflow = 1;
            }
        }
        return;
    }
    const float oa = sa + da * (1.0f - sa);
    const float inv = 1.0f / oa;
    const float orr = (r * sa + (float)d->r * da * (1.0f - sa)) * inv;
    const float og = (g * sa + (float)d->g * da * (1.0f - sa)) * inv;
    const float ob = (b * sa + (float)d->b * da * (1.0f - sa)) * inv;
    d->r = (uint8_t)(orr + 0.5f);
    d->g = (uint8_t)(og + 0.5f);
    d->b = (uint8_t)(ob + 0.5f);
    d->a = (uint8_t)(oa * 255.0f + 0.5f);
}

static void draw_hand(px32_t *layer, clock_dirty_t *dirty, float deg, const clock_hand_spec_t *h, clock_rect_t *bb)
{
    const float th = deg * (PI_F / 180.0f);
    const float ux = sinf(th), uy = -cosf(th); /* 길이 방향 */
    const float vx = cosf(th), vy = sinf(th);  /* 오른쪽 수직 */

    const float L = h->len, T = h->tail, E = h->ext;
    const float hw = h->width * 0.5f;          /* 꼬리 쪽 반폭 */
    const float tw = h->width * h->tip;        /* 끝 반폭 */

    /* 로컬(a=길이, p=수직) 좌표 다각형 — 모두 CCW */
    const float vfull[5][2] = {{-T, -hw}, {L, -tw}, {L + E, 0.0f}, {L, tw}, {-T, hw}};
    const float vleft[4][2] = {{-T, -hw}, {L, -tw}, {L + E, 0.0f}, {-T, 0.0f}}; /* 밝은 면 */
    const float vright[4][2] = {{-T, 0.0f}, {L + E, 0.0f}, {L, tw}, {-T, hw}};  /* 몸통 면 */
    poly_t pf, pl, pr;
    poly_set(&pf, vfull, 5);
    poly_set(&pl, vleft, 4);
    poly_set(&pr, vright, 4);

    /* 캔버스 경계 상자 — 꼭짓점 회전 + AA 여유 2px */
    float x1 = 1e9f, y1 = 1e9f, x2 = -1e9f, y2 = -1e9f;
    for (int i = 0; i < 5; i++) {
        const float a = vfull[i][0], p = vfull[i][1];
        const float X = CLOCK_PIVOT_CX + a * ux + p * vx;
        const float Y = CLOCK_PIVOT_CY + a * uy + p * vy;
        if (X < x1) {
            x1 = X;
        }
        if (X > x2) {
            x2 = X;
        }
        if (Y < y1) {
            y1 = Y;
        }
        if (Y > y2) {
            y2 = Y;
        }
    }
    int ix1 = (int)floorf(x1) - 2, iy1 = (int)floorf(y1) - 2;
    int ix2 = (int)ceilf(x2) + 2, iy2 = (int)ceilf(y2) + 2;
    if (ix1 < 0) {
        ix1 = 0;
    }
    if (iy1 < 0) {
        iy1 = 0;
    }
    if (ix2 > CLOCK_CANVAS_W - 1) {
        ix2 = CLOCK_CANVAS_W - 1;
    }
    if (iy2 > CLOCK_CANVAS_H - 1) {
        iy2 = CLOCK_CANVAS_H - 1;
    }
    bb->x1 = ix1;
    bb->y1 = iy1;
    bb->x2 = ix2;
    bb->y2 = iy2;

    for (int y = iy1; y <= iy2; y++) {
        const float dy = (y + 0.5f) - CLOCK_PIVOT_CY;
        const int row = y * CLOCK_CANVAS_W;
        for (int x = ix1; x <= ix2; x++) {
            const float dx = (x + 0.5f) - CLOCK_PIVOT_CX;
            const float a = dx * ux + dy * uy;
            const float p = dx * vx + dy * vy;
            const float cf = poly_cov(&pf, a, p);
            if (cf <= 0.0f) {
                continue; /* 대부분의 픽셀은 여기서 빠진다 */
            }
            const int idx = row + x;
            layer_over(layer, idx, (float)h->lo[0], (float)h->lo[1], (float)h->lo[2], cf, dirty); /* 진한 베벨 바탕 */
            const float cl = poly_cov(&pl, a, p);
            if (cl > 0.0f) {
                layer_over(layer, idx, (float)h->hi[0], (float)h->hi[1], (float)h->hi[2], cl, dirty); /* 밝은 면 */
            }
            const float cr = poly_cov(&pr, a, p);
            if (cr > 0.0f) {
                layer_over(layer, idx, (float)h->mid[0], (float)h->mid[1], (float)h->mid[2], cr, dirty); /* 몸통 면 */
            }
        }
    }
}

static void draw_cap(px32_t *layer, clock_dirty_t *dirty)
{
    const int ix1 = (int)floorf(CLOCK_PIVOT_CX - CAP_R - 2.0f), ix2 = (int)ceilf(CLOCK_PIVOT_CX + CAP_R + 2.0f);
    const int iy1 = (int)floorf(CLOCK_PIVOT_CY - CAP_R - 2.0f), iy2 = (int)ceilf(CLOCK_PIVOT_CY + CAP_R + 2.0f);
    for (int y = iy1; y <= iy2; y++) {
        if (y < 0 || y >= CLOCK_CANVAS_H) {
            continue;
        }
        const float dy = (y + 0.5f) - CLOCK_PIVOT_CY;
        const int row = y * CLOCK_CANVAS_W;
        for (int x = ix1; x <= ix2; x++) {
            if (x < 0 || x >= CLOCK_CANVAS_W) {
                continue;
            }
            const float dx = (x + 0.5f) - CLOCK_PIVOT_CX;
            const float d = sqrtf(dx * dx + dy * dy);
            const float cov = disc_cov(d, CAP_R);
            if (cov <= 0.0f) {
                continue;
            }
            /* 캡 본체 (#CAAC70) → 바깥 가장자리 어두운 테두리 (88,66,32) */
            float r = 202.0f, g = 172.0f, b = 112.0f;
            const float t_rim = clampf(d - (CAP_R - CAP_RIM), 0.0f, 1.0f);
            r = lerpf(r, 88.0f, t_rim);
            g = lerpf(g, 66.0f, t_rim);
            b = lerpf(b, 32.0f, t_rim);
            /* 안쪽 돔 (#F2E2BC) */
            const float t_in = clampf(CAP_R_IN - d + 0.5f, 0.0f, 1.0f);
            r = lerpf(r, 242.0f, t_in);
            g = lerpf(g, 226.0f, t_in);
            b = lerpf(b, 188.0f, t_in);
            /* 가운데 핀 (#A88A56) */
            const float t_pin = clampf(CAP_R_PIN - d + 0.5f, 0.0f, 1.0f);
            r = lerpf(r, 168.0f, t_pin);
            g = lerpf(g, 138.0f, t_pin);
            b = lerpf(b, 86.0f, t_pin);
            layer_over(layer, row + x, r, g, b, cov, dirty);
        }
    }
}

void clock_clear_hands(uint32_t *layer, clock_dirty_t *dirty)
{
    if (layer == NULL || dirty == NULL) {
        return;
    }
    for (int i = 0; i < dirty->n; i++) {
        layer[dirty->list[i]] = 0u; /* 투명 (A=0) */
    }
    dirty->n = 0;
    dirty->overflow = 0;
}

void clock_render_hands(uint32_t *layer, clock_dirty_t *dirty, float hr_deg, float mn_deg, float sc_deg,
                        clock_rect_t bb_out[3])
{
    if (layer == NULL || dirty == NULL) {
        return;
    }
    px32_t *px = (px32_t *)layer;
    clock_clear_hands(layer, dirty);

    const float ang[3] = {hr_deg, mn_deg, sc_deg};
    for (int i = 0; i < 3; i++) {
        clock_rect_t bb = {0, 0, -1, -1};
        draw_hand(px, dirty, ang[i], &s_hands[i], &bb);
        if (bb_out != NULL) {
            bb_out[i] = bb;
        }
    }
    draw_cap(px, dirty);
}
