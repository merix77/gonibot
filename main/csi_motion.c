/* v2.0.2 — Wi-Fi CSI 모션·수면·기상 감지 (ESP-IDF 기본 CSI API, espectre 방식)
 *  - v2.0.25: csi_rx_cb() 에 패킷 평균 진폭(AGC) 정규화 + 패킷 길이 일관성 필터 추가 — 날것 진폭(|I|+|Q|) 비교로
 *             기준선(s_floor)이 4.3~4.8 로 높게 뜨고 점수가 1~2 에 눌리던 문제 수정. norm = (amp << 10) / mean_amp
 *             (평균 ≈ 1024 = 1.0배의 4배 스케일). 서브캐리어 수·길이가 다른 패킷(비콘·다른 대역폭 등)은 버리고
 *             3초 이상 계속 다르면 새 스트림으로 자동 재잠금·기준선 재설정(s_stream_gen).
 *  - v2.0.14: 수면 진입 1틱 리셋 버그 수정 — 0.2초짜리 단 1틱 score >= 12 로 15분 조용 타이머(s_quiet_since)가 통째로
 *             리셋되던 것을 순수 함수 csi_quiet_step() 으로 분리(짧은 튐 유예 SLEEP_QUIET_GRACE_S 10초 · 큰 움직임
 *             CSI_PEAK_BOOST_SCORE 70+ 3초 연속은 즉시 리셋 · SLEEP_QUIET_PURE). 상태 csi_quiet_state_t · csi_quiet_reset.
 *             24시간 타임라인 5분 슬롯을 단순 평균 대신 1초(5틱) 창 평균의 최댓값으로 저장(csi_timeline_step · csi_timeline_t ·
 *             CSI_TL_WIN_TICKS · TIMELINE_PURE) — 0.2초 단발 튐은 5틱 평균으로 완화, 1초 이상 움직임은 0 으로 뭉개지지 않는다.
 *  - v2.0.13: 귀가 환영 s_empty 조기 해제 버그 수정 — 빈 방에서 점수가 20~44 를 먼저 지나가도 s_empty 를 바로 끄지 않고
 *             후보 창(HOME_WELCOME_WINDOW_S 60초)을 열어 45점 또는 15초 연속 active 면 발동, 아니면 해제
 *             (순수 함수 csi_welcome_step · WELCOME_EMPTY_PURE). 1틱 노이즈는 후보만 취소하고 빈 방 유지.
 *  - v2.0.11: 자동 수면 진입 00:00~05:59(SLEEP_START_HOUR 0 · SLEEP_START_END_HOUR 6 · && 검사) ·
 *             귀가 환영 20:00~23:59 · 미마감 폴백 기본 환영 문구(+캐시 날씨) · 아침 기상 판정 30초 멈춤 허용 ·
 *             수동 수면 해제(기상) 버튼 · 야간 화장실 케어 무드등 제거(기존 NVS bit0 무시).
 *  - v2.0.2: CSI 태스크 스택을 PSRAM 으로 (NVS·플래시 쓰기 없음 확인; 실패 시 내부 SRAM 폴백).
 *  - v2.0.1: csi_rx_cb() 안의 float/fabsf 를 전부 걷어 내고 순수 int32 고정소수점(Q8, ×256)만 쓴다.
 *            Wi-Fi 드라이버 콜백에서 FPU 를 쓰면 Coprocessor/FPU 패닉으로 즉시 재부팅(부트루프)이 난다.
 *            float 변환은 CSI 태스크의 process_tick() 에서만 한다.
 *  - v2.0.1: CSI 하드웨어는 부팅 15초(CSI_BOOT_DELAY_MS) 뒤에만 켠다 — 설령 CSI 가 다시 문제를 일으켜도
 *            부팅 직후 15초 동안은 웹 UI(/api/state·OTA·CSI 끄기)가 무조건 살아 있다. */
#include "csi_motion.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

#include "app_config.h"
#include "away_alert.h"
#include "brief_player.h"
#include "sd_store.h"
#include "sleep_rec.h"
#include "status_client.h"
#include "timesync.h"
#include "ui.h"
#include "weather.h"
#include "wifi_mgr.h"

static const char *TAG = "csi";

#define CSI_MAX_SC 64
#define CSI_WARM_TICKS 5 /* 첫 1초는 기준선이 잡힐 때까지 점수 0 */

/* ---------- CSI 콜백 누적값 (Wi-Fi 태스크가 쓰고 CSI 태스크가 읽는다) ----------
 * v2.0.1: 전부 정수 — Q8(×256) 고정소수점. 콜백 안에는 float/double/fabsf/malloc/로그가 하나도 없다.
 *
 * IRAM_ATTR 확인: ESP-IDF 의 Wi-Fi CSI RX 콜백(wifi_csi_cb_t)은 ISR 이 아니라 Wi-Fi 드라이버 태스크
 * 컨텍스트에서 호출된다(esp_wifi.h 문서: "called in the context of Wi-Fi task"). 따라서 IRAM_ATTR 는
 * 필요 없고, 붙이면 IRAM 만 잡아먹는다. 콜백은 flash 상수·코드만 쓰고 블로킹하지 않는다. */
#define CSI_FP_SHIFT 8
#define CSI_FP_ONE   (1 << CSI_FP_SHIFT) /* 256 → Q8 */
/* v2.0.25: AGC 정규화 진폭 — 패킷 평균 진폭(|I|+|Q| 평균)이 1.0배가 되게 나눈 값을 4배(<<10) 스케일로 쓴다.
 * norm 평균 ≈ 1024 → process_tick 에서 ÷256 하면 "패킷 평균 대비 4배 스케일의 상대 변화량"이 된다.
 * amp 최대 256 → amp << 10 = 262,144 로 int32_t 안전, diff 합(64개)도 int32_t 안전. */
#define CSI_NORM_SHIFT 10
#define CSI_MEAN_MIN   4 /* 패킷 평균 진폭이 이보다 작으면 무의미 패킷으로 버린다 */
#define CSI_SC_MISMATCH_REBASE_MS 3000 /* 잠근 패킷과 다른 길이가 이만큼 계속되면 새 스트림으로 재잠금 */

static int32_t s_base_sc[CSI_MAX_SC]; /* v2.0.25: 정규화 Q10 — (amp << 10) / mean_amp (평균 ≈ 1024) */
static volatile bool s_sc_init = false;
static volatile int s_ref_len = 0;       /* v2.0.25: 잠근 패킷 data->len (0 = 미잠금) */
static volatile int s_ref_start = 0;     /* v2.0.25: 잠근 패킷의 첫 서브캐리어 인덱스 */
static volatile int s_ref_sc = 0;        /* v2.0.25: 잠근 패킷의 서브캐리어 수 (진단 로그용) */
static volatile int64_t s_mis_since_ms = 0; /* v2.0.25: 길이 불일치 시작 시각(ms), 0 = 없음 */
static volatile int s_mis_cnt = 0;      /* v2.0.25: 불일치 창에서 버린 패킷 수 */
static volatile int s_match_cnt = 0;    /* v2.0.25: 불일치 창에서 잠근 스트림으로 들어온 패킷 수 */
static volatile uint32_t s_stream_gen = 0;  /* v2.0.25: 패킷 스트림 (재)잠금 세대 — process_tick 이 기준선 재계산 */
static volatile uint32_t s_acc_diff = 0; /* Q8 합계 (process_tick 에서 ÷256) */
static volatile uint32_t s_acc_cnt = 0;
static volatile uint32_t s_acc_max = 0;  /* Q8 최댓값 (process_tick 에서 ÷256) */
static volatile uint32_t s_pkts = 0;

static inline int32_t csi_abs8(int8_t v)
{
    const int32_t x = (int32_t)v;
    return (x < 0) ? -x : x;
}

/* CSI 콜백 — malloc·로그·블로킹·FPU(float/double/fabsf) 금지. 순수 정수 누적만 한다.
 * v2.0.25: 잠근 패킷과 서브캐리어 수·길이가 다른 패킷은 버리고, 패킷 평균 진폭으로 나눈 정규화 진폭으로 비교한다. */
static void csi_rx_cb(void *ctx, wifi_csi_info_t *data)
{
    (void)ctx;
    if (data == NULL || data->buf == NULL || data->len < 8) {
        return;
    }
    const int raw_len = (int)data->len;
    int n = raw_len / 2;
    if (n > CSI_MAX_SC) {
        n = CSI_MAX_SC;
    }
    const int start = data->first_word_invalid ? 2 : 0;
    const int sc_cnt = n - start;
    if (sc_cnt < 4) {
        return;
    }
    const int8_t *b = data->buf;

    /* v2.0.25: 패킷 일관성 필터 — 첫 유효 패킷의 길이·시작 인덱스에 잠근다(서브캐리어 수 sc_cnt 가 같은 스트림만 유지).
     * 잠근 스트림과 다른 패킷(비콘·관리 프레임·다른 대역폭 등)은 건너뛰고, 그런 패킷만 3초 넘게 계속되면
     * 새 스트림으로 자동 재잠금해 기준선을 다시 잡는다. */
    if (s_ref_len == 0) {
        s_ref_len = raw_len;
        s_ref_start = start;
        s_ref_sc = sc_cnt;
        s_mis_since_ms = 0;
        s_mis_cnt = 0;
        s_match_cnt = 0;
    } else if (raw_len != s_ref_len || start != s_ref_start) {
        /* 다른 패킷은 버리되, 이 창에서 불일치가 우세하고 3초를 넘기면 새 스트림으로 자동 재잠금 */
        const int64_t now_ms = esp_timer_get_time() / 1000;
        if (s_mis_since_ms == 0) {
            s_mis_since_ms = now_ms;
            s_mis_cnt = 0;
            s_match_cnt = 0;
        }
        s_mis_cnt++;
        if (now_ms - s_mis_since_ms < CSI_SC_MISMATCH_REBASE_MS || s_mis_cnt <= s_match_cnt) {
            return;
        }
        s_ref_len = raw_len; /* 자동 재기준화 */
        s_ref_start = start;
        s_ref_sc = sc_cnt;
        s_mis_since_ms = 0;
        s_mis_cnt = 0;
        s_match_cnt = 0;
        s_sc_init = false;
    } else if (s_mis_since_ms != 0) {
        /* 잠근 스트림 패킷이 들어옴 — 이 창에서 잠근 스트림이 우세해지면 창을 닫는다 (패킷은 그대로 처리) */
        s_match_cnt++;
        if (s_match_cnt >= s_mis_cnt) {
            s_mis_since_ms = 0;
            s_mis_cnt = 0;
            s_match_cnt = 0;
        }
    }

    /* 패킷 평균 진폭(AGC 레벨) — 이걸로 나누면 TX 파워·AGC 게인 차이가 사라진다 */
    int32_t sum = 0;
    for (int i = start; i < n; i++) {
        sum += csi_abs8(b[2 * i]) + csi_abs8(b[2 * i + 1]);
    }
    const int32_t mean = sum / sc_cnt;
    if (mean < CSI_MEAN_MIN) {
        return; /* 거의 0인 무의미 패킷 */
    }

    if (!s_sc_init) {
        for (int i = 0; i < CSI_MAX_SC; i++) {
            s_base_sc[i] = 0;
        }
        for (int i = start; i < n; i++) {
            const int32_t amp = csi_abs8(b[2 * i]) + csi_abs8(b[2 * i + 1]);
            s_base_sc[i] = (amp << CSI_NORM_SHIFT) / mean;
        }
        s_sc_init = true;
        s_stream_gen++;
        s_pkts++;
        return;
    }
    int32_t diff = 0;
    for (int i = start; i < n; i++) {
        const int32_t amp = csi_abs8(b[2 * i]) + csi_abs8(b[2 * i + 1]);
        const int32_t norm = (amp << CSI_NORM_SHIFT) / mean; /* 정규화 진폭 (평균 ≈ 1024) */
        const int32_t base = s_base_sc[i];
        int32_t d = norm - base;
        if (d < 0) {
            d = -d;
        }
        diff += d;
        /* 느린 기준선 EMA: base += (norm - base) / 256 (≈ 0.004, 약 19pps에서 τ≈13초) — 정수 나눗셈만 */
        s_base_sc[i] = base + (norm - base) / CSI_FP_ONE;
    }
    diff /= sc_cnt; /* Q8 평균 — process_tick ÷256 후 "평균 대비 4배 스케일의 상대 변화량" */
    s_acc_diff += (uint32_t)diff;
    s_acc_cnt++;
    if ((uint32_t)diff > s_acc_max) {
        s_acc_max = (uint32_t)diff;
    }
    s_pkts++;
}

/* ---------- 모션 상태 ---------- */
static volatile bool s_en = true;
static volatile int s_sens = CSI_SENS_DEFAULT;
static volatile int s_score = 0;
static volatile int s_peak = 0;
static volatile bool s_active = false;
static volatile uint32_t s_pps = 0;
static volatile float s_floor = 1.0f;
static volatile float s_thr = 2.0f;
static volatile int s_state = 0; /* 0 = 깨어 있음, 1 = 수면 중 */
static volatile bool s_hw_on = false; /* v2.0.4: CSI 하드웨어 ON 상태 가시화용 (/api/state csi.hw_on) */

static float s_sm = 0.0f;
static bool s_calib = false;

static uint32_t s_opt = V2OPT_DEFAULT;

/* ---------- 타임라인 (5분 × 288칸 = 24시간) ---------- */
/* v2.0.14: 5분(1,500틱) 단순 평균은 짧은 75점 피크를 0.25 → 0 으로 뭉개 밤새 그래프가 바닥선으로 평평해졌다.
 *  슬롯마다 1초(CSI_TL_WIN_TICKS 5틱) 창 평균의 최댓값(slot_max)을 저장한다 — 0.2초 단발 튐 1개는 5틱 평균으로 완화되고,
 *  1초 이상 움직임은 제 높이로 선명하게 남는다. */
typedef struct {
    uint8_t tl[288];   /* 확정된 5분 슬롯 값 (0~100) */
    int slot_idx;      /* 진행 중인 슬롯 (-1 = 없음) */
    uint32_t slot_max; /* 진행 중인 슬롯의 1초 창 평균 최댓값 */
    uint32_t win_sum;  /* 진행 중인 1초 창 합 */
    uint32_t win_cnt;  /* 진행 중인 1초 창 틱 수 (0..CSI_TL_WIN_TICKS) */
} csi_timeline_t;

static csi_timeline_t s_tl_state;
static char s_day_str[12] = "";

/* ---------- 수면 세션 ---------- */
/* v2.0.11: 아침 기상 판정용 누적 활성 움직임 상태 (csi_wake_run_step 참고) */
typedef struct {
    int64_t run_start; /* 움직임 누적 시도 시작 시각 (기상 시각으로 기록) */
    int64_t acc_s;     /* 누적 활성 움직임 (초) */
    int64_t last_on;   /* 마지막으로 active 가 참이었던 시각 */
    int64_t pause_s;   /* active 가 거짓으로 바뀐 시각 (0 = 지금 active) */
} csi_wake_run_t;

static int64_t s_sleep_start = 0;      /* epoch sec — 잠든 시각 */
/* v2.0.14: 수면 진입 조용 판정 상태 (csi_quiet_step 참고) — 기존 s_quiet_since 낱개 변수를 대체 */
typedef struct {
    int64_t quiet_since; /* epoch sec — 조용해지기 시작한 시각 (0 = 없음) */
    int64_t spike_since; /* epoch sec — 문턱 이상(>= SLEEP_QUIET_SCORE) 연속 시작 (0 = 없음) */
    int64_t big_since;   /* epoch sec — 큰 움직임(>= CSI_PEAK_BOOST_SCORE) 연속 시작 (0 = 없음) */
} csi_quiet_state_t;

static csi_quiet_state_t s_quiet;
static csi_wake_run_t s_wake_run;      /* v2.0.11: 아침 기상 판정용 누적 활성 움직임 상태 */
static int s_toss_cnt = 0;
static int64_t s_last_toss = 0;
static int s_awake_cnt = 0;
static char s_awake_times[3][8];
static int64_t s_last_awaken = 0;
static bool s_lamp_on = false;
static int64_t s_lamp_until = 0;
/* v2.0.13: 빈 방 → 귀가 환영 상태 (csi_welcome_step 참고) */
typedef struct {
    bool empty;              /* 빈 방 상태 (HOME_EMPTY_MIN 분 무움직임) */
    int64_t last_motion;     /* 깨어 있을 때 마지막 움직임 · 빈 방 확정 시각 */
    int64_t candidate_since; /* 빈 방에서 첫 후보(20~44) 시작 시각 (0 = 없음) */
    int64_t last_seen;       /* 후보 중 마지막 움직임 시각 */
    int64_t active_since;    /* 후보 중 연속 active 시작 시각 (0 = 없음) */
    int64_t cooldown_until;  /* 귀가 환영 재발동 금지 시각 */
} csi_home_state_t;

static csi_home_state_t s_home;
/* v2.0.23: 귀가 환영 자동 재생 하루 1회 제한 — 마지막 자동 재생 날짜 (KST YYYY-MM-DD) 를 SD 파일에 보존.
 * csi_task 는 PSRAM 스택이므로 NVS 가 아니라 SD 파일(sd_store)만 쓴다. */
static char s_welcome_day[12] = "";
static bool s_welcome_day_loaded = false;
static int64_t s_boost_until = 0;
static int64_t s_last_wake_epoch = 0;
static bool s_week_loaded = false;
/* v2.0.15: 아침 움직임 브리핑 폴백 상태 — 하루 1회만 발동 */
static char s_bf_day[12] = "";
static int s_bf_score_ticks = 0;
static int s_bf_active_ticks = 0;
static int64_t s_bf_refresh_at = 0; /* v2.0.17: 오늘 브리핑 없을 때 즉시 재조회 요청 간격 */
static int64_t s_bf_log_at = 0;     /* v2.0.20: 브리핑 스킵 사유 SD 로그 스로틀 */
static int s_bf_log_reason = -1;
/* v2.0.20: 자동 기상 지정 시각(KST 분, 웹 설정·NVS) · 수면 스냅샷 상태 */
static int s_wake_min = WAKE_AUTO_DEFAULT_MIN;
static bool s_snap_checked = false;   /* 부팅 후 시간동기화 뒤 스냅샷 복원 1회 시도 */
static int64_t s_snap_saved_at = 0;
static bool s_suppress_brief = false; /* 오후 마감 복원 등 브리핑을 울리면 안 되는 마감 */
static volatile bool s_hw_reset_pending = false; /* v2.0.21: CSI 하드웨어 시작 → 빈 방 타이머 리셋 대기 */
static int64_t s_hw_warmup_until = 0;           /* v2.0.21: 이 시각까지 빈 방 확정·환영·외출 알림 보류 */

static sleep_report_t s_report;
static sleep_day_t s_week[14];
static int s_week_n = 0;

/* ---------- 시간 도우미 (KST = UTC+9) ---------- */
static void epoch_kst(int64_t epoch, struct tm *t)
{
    const time_t k = (time_t)(epoch + 9 * 3600);
    gmtime_r(&k, t);
}

static void fmt_hhmm(int64_t epoch, char out[8])
{
    struct tm t;
    epoch_kst(epoch, &t);
    snprintf(out, 8, "%02d:%02d", t.tm_hour, t.tm_min);
}

static void fmt_date(int64_t epoch, char out[12])
{
    struct tm t;
    epoch_kst(epoch, &t);
    snprintf(out, 12, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

static int minute_of_day(int64_t epoch)
{
    struct tm t;
    epoch_kst(epoch, &t);
    return t.tm_hour * 60 + t.tm_min;
}

static void fmt_duration(int mins, char *out, size_t len)
{
    if (mins < 0) {
        mins = 0;
    }
    const int h = mins / 60;
    const int m = mins % 60;
    if (h > 0) {
        snprintf(out, len, "%d시간 %d분", h, m);
    } else {
        snprintf(out, len, "%d분", m);
    }
}

/* ---------- NVS ---------- */
static bool nvs_save_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u8(h, key, v);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

static bool nvs_save_u32(const char *key, uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_set_u32(h, key, v);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}

static void config_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t u8;
    if (nvs_get_u8(h, NVS_KEY_CSI_EN, &u8) == ESP_OK) {
        s_en = (u8 != 0);
    }
    if (nvs_get_u8(h, NVS_KEY_CSI_SENS, &u8) == ESP_OK) {
        s_sens = (u8 < 10) ? 10 : ((u8 > 100) ? 100 : (int)u8);
    }
    uint32_t u32;
    if (nvs_get_u32(h, NVS_KEY_V2OPT, &u32) == ESP_OK) {
        s_opt = u32;
    }
    /* v2.0.11: 야간 화장실 케어 무드등 제거 — 기존 NVS bit0(V2OPT_MOOD) 이 켜져 있어도 무시한다 */
    s_opt &= ~V2OPT_MOOD;
    if (nvs_get_u32(h, NVS_KEY_WAKE_MIN, &u32) == ESP_OK && u32 >= WAKE_AUTO_MIN_MIN && u32 <= WAKE_AUTO_MAX_MIN) {
        s_wake_min = (int)u32;
    }
    nvs_close(h);
}

/* ---------- v2.0.20 수면 세션 스냅샷 (재부팅 보존) · v2.0.21 SD 파일로 이전 ----------
 * enter_sleep·뒤척임·각성·1분 주기로 활성 세션을 SD 파일(session.bin)에 저장하고, 정상 마감 시 지운다.
 * 부팅 후 시간동기화가 되면 1회 복원(야간~아침) 또는 마감 저장(오후 이후)해 기록 유실을 막는다.
 * v2.0.20 은 NVS blob 이었는데, csi_task 가 PSRAM 스택이라 NVS(SPI 플래시) 호출이 캐시 정지 assert
 * 패닉을 냈다(2027-01-01 00:13 실기). SD(FATFS/SDMMC)는 PSRAM 스택에서 안전하므로 SD 로 옮겼다. */
#define SLEEP_SNAP_MAGIC 0x534C5031u /* "SLP1" */
typedef struct {
    uint32_t magic;
    uint32_t ver; /* 1 */
    int64_t sleep_start;
    int64_t last_toss;
    int64_t last_awaken;
    int64_t saved_at;
    int32_t toss_cnt;
    int32_t awake_cnt;
    char awake_times[3][8];
    uint32_t cksum; /* 위 필드 단순 합 (손상 검출용) */
} sleep_snap_t;

static uint32_t sleep_snap_cksum(const sleep_snap_t *s)
{
    uint32_t c = s->magic + s->ver + (uint32_t)s->sleep_start + (uint32_t)(s->sleep_start >> 32) +
                 (uint32_t)s->last_toss + (uint32_t)s->last_awaken + (uint32_t)s->saved_at +
                 (uint32_t)s->toss_cnt * 131u + (uint32_t)s->awake_cnt * 137u;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 8; j++) {
            c += (uint32_t)(uint8_t)s->awake_times[i][j] * (uint32_t)(i * 8 + j + 1);
        }
    }
    return c;
}

static void sleep_snap_save(int64_t now, bool force)
{
    if (s_state != 1 || s_sleep_start <= 0) {
        return;
    }
    if (!force && s_snap_saved_at > 0 && (now - s_snap_saved_at) < SLEEP_SNAP_PERIOD_S) {
        return; /* 과도한 SD 쓰기 방지 */
    }
    sleep_snap_t s;
    memset(&s, 0, sizeof(s));
    s.magic = SLEEP_SNAP_MAGIC;
    s.ver = 1;
    s.sleep_start = s_sleep_start;
    s.last_toss = s_last_toss;
    s.last_awaken = s_last_awaken;
    s.saved_at = now;
    s.toss_cnt = s_toss_cnt;
    s.awake_cnt = s_awake_cnt;
    memcpy(s.awake_times, s_awake_times, sizeof(s.awake_times));
    s.cksum = sleep_snap_cksum(&s);
    if (sd_sleep_snap_save(&s, sizeof(s))) {
        s_snap_saved_at = now;
    }
}

static void sleep_snap_erase(void)
{
    sd_sleep_snap_clear();
    s_snap_saved_at = 0;
}

/* ---------- 수면 점수 (호스트 단위 시험용 순수 함수) ---------- */
/* ==== SLEEP_SCORE_PURE_BEGIN ==== */
int csi_calc_time_pts(int mins)
{
    if (mins <= 0) {
        return 0;
    }
    if (mins <= 420) {
        return (mins * 40) / 420; /* 7시간을 만점 기준으로 */
    }
    if (mins <= 540) {
        return 40; /* 7~9시간 만점 */
    }
    const int over = mins - 540;
    const int p = 40 - (over * 40) / 180;
    return (p < 0) ? 0 : p;
}

int csi_calc_toss_pts(int toss)
{
    if (toss <= 3) {
        return 30;
    }
    const int p = 30 - ((toss - 3) * 30) / 17; /* 20회면 0점 */
    return (p < 0) ? 0 : p;
}

int csi_calc_awake_pts(int aw)
{
    static const int tab[] = {20, 16, 12, 8, 4, 0};
    if (aw < 0) {
        aw = 0;
    }
    return tab[(aw > 5) ? 5 : aw];
}

/* 규칙성: 지난 기록들의 잠든 시각 평균과 오늘 잠든 시각의 차이 (분) */
int csi_calc_reg_pts(int sleep_mod, const int *prev_sleep_mods, int n)
{
    int sum = 0, c = 0;
    for (int i = 0; i < n; i++) {
        int m = prev_sleep_mods[i];
        if (m < 0) {
            continue;
        }
        if (m < 12 * 60) {
            m += 24 * 60; /* 00:30 → 24:30 (저녁 23시대와 이어 비교) */
        }
        sum += m;
        c++;
    }
    if (c == 0) {
        return 8; /* 기록이 없으면 기본 8점 */
    }
    const int avg = sum / c;
    int cur = (sleep_mod < 12 * 60) ? sleep_mod + 24 * 60 : sleep_mod;
    int diff = cur - avg;
    if (diff < 0) {
        diff = -diff;
    }
    if (diff > 12 * 60) {
        diff = 24 * 60 - diff;
    }
    if (diff <= 30) {
        return 10;
    }
    if (diff <= 60) {
        return 8;
    }
    if (diff <= 90) {
        return 6;
    }
    if (diff <= 120) {
        return 4;
    }
    return 2;
}
/* ==== SLEEP_SCORE_PURE_END ==== */

/* ==== SLEEP_WINDOW_PURE_BEGIN ==== */
/* v2.0.11: 시간 구간 판정 (KST 시 h — 순수 함수)
 *  - 자동 수면 진입: 00:00~05:59 (SLEEP_START_HOUR 0 · SLEEP_START_END_HOUR 6)
 *    반드시 && 로 검사한다. (h >= 0 || h < 6) 처럼 || 를 쓰면 24시간 내내 참이 되는 치명적 버그가 난다.
 *  - 귀가 환영: 20:00~23:59 · 기상 판정: 04:00~13:00 */
int csi_is_night_hour(int h)
{
    return (h >= SLEEP_START_HOUR && h < SLEEP_START_END_HOUR) ? 1 : 0;
}

int csi_is_welcome_hour(int h)
{
    return (h >= HOME_WELCOME_START_HOUR && h < HOME_WELCOME_END_HOUR) ? 1 : 0;
}

int csi_is_wake_hour(int h)
{
    return (h >= WAKE_START_HOUR && h < WAKE_END_HOUR) ? 1 : 0;
}
/* ==== SLEEP_WINDOW_PURE_END ==== */

/* ==== WAKE_RUN_PURE_BEGIN ==== */
/* v2.0.11: 아침 기상 판정 — 30초 이하 짧은 멈춤은 리셋하지 않고 누적 활성 움직임(acc_s)을 그대로 이어 간다.
 *  active 가 30초(pause_max_s) 넘게 계속 거짓이면 1(리셋)을 돌려준다. 그 외에는 0.
 *  멈춰 있던 시간은 acc_s 에 더하지 않는다. 반환 1 일 때는 호출측이 run_start·acc_s 로 중간 각성을 판정한 뒤 지운다. */
int csi_wake_run_step(csi_wake_run_t *r, bool active, int64_t now, int pause_max_s)
{
    if (r == NULL) {
        return 0;
    }
    if (active) {
        if (r->run_start == 0) {
            r->run_start = now;
            r->acc_s = 0;
            r->last_on = now;
            r->pause_s = 0;
        } else if (r->pause_s != 0) {
            r->pause_s = 0; /* 30초 이하 짧은 멈춤 뒤 재개 — 멈춘 시간은 누적하지 않는다 */
            r->last_on = now;
        } else if (now > r->last_on) {
            r->acc_s += now - r->last_on;
            r->last_on = now;
        }
        return 0;
    }
    if (r->run_start == 0) {
        return 0;
    }
    if (r->pause_s == 0) {
        /* 방금 active 가 거짓이 됨 — 그 순간부터 멈춤 시간을 세고, 누적 활성 시간은 그대로 둔다 */
        r->pause_s = now;
    }
    if ((now - r->pause_s) > (int64_t)pause_max_s) {
        return 1; /* 30초 초과 조용 → 리셋 */
    }
    return 0;
}
/* ==== WAKE_RUN_PURE_END ==== */

/* ==== WELCOME_EMPTY_PURE_BEGIN ==== */
#define CSI_WELCOME_NONE    0
#define CSI_WELCOME_TRIGGER 1
/* v2.0.13: 빈 방 → 귀가 환영 판정 (순수 함수 — 호스트 C 단위 시험용)
 *  기존 버그: 빈 방(s_home.empty)에서 사람이 들어올 때 점수가 20~44 를 먼저 지나가면 score >= 45 를 못 채운 채
 *  s_empty = false 가 먼저 실행돼 귀가 환영이 영영 울리지 않았다.
 *  수정: 빈 방 해제와 '들어오는 중(후보)' 추적을 분리한다.
 *   - empty == false: motion(active || score >= 20) 이면 last_motion = now,
 *                     아니면 HOME_EMPTY_MIN(30분) 무움직임일 때 empty = true.
 *   - empty == true & motion:
 *       · eligible == false (옵션 OFF · 환영 시간 외 · 쿨다운 중) → 발동 없이 즉시 empty = false, last_motion = now (기존 동작).
 *       · score >= HOME_WELCOME_SCORE(45) → CSI_WELCOME_TRIGGER, empty = false, last_motion = now, 쿨다운 설정.
 *       · 20~44 후보 → 후보 창(HOME_WELCOME_WINDOW_S 60초) 시작. 창 안에서
 *         active 가 HOME_WELCOME_ACTIVE_S(15초) 이상 연속이면 살살 들어와도 CSI_WELCOME_TRIGGER.
 *         창이 60초를 넘기면 문턱 미달로 보고 empty = false (발동 없음).
 *   - empty == true & !motion: 후보 중 HOME_WELCOME_CANCEL_S(5초) 조용하면 후보만 취소 —
 *       empty 는 그대로 두고 last_motion 도 건드리지 않는다 (1틱짜리 전파 노이즈 방어).
 *  반환: CSI_WELCOME_TRIGGER(1) 이면 호출측이 trigger_welcome(now, score) 를 부른다. 그 외 0. */
int csi_welcome_step(csi_home_state_t *st, int64_t now, int score, bool active, bool eligible)
{
    if (st == NULL) {
        return CSI_WELCOME_NONE;
    }
    const bool motion = active || score >= 20;
    if (!st->empty) {
        if (motion) {
            st->last_motion = now;
        } else if (st->last_motion > 0 && (now - st->last_motion) >= (int64_t)HOME_EMPTY_MIN * 60) {
            st->empty = true;
            st->candidate_since = 0;
            st->last_seen = 0;
            st->active_since = 0;
        }
        return CSI_WELCOME_NONE;
    }

    /* ----- 빈 방 ----- */
    if (!motion) {
        if (st->candidate_since != 0 && (now - st->last_seen) >= (int64_t)HOME_WELCOME_CANCEL_S) {
            st->candidate_since = 0; /* 짧은 노이즈 — 빈 방 유지 */
            st->last_seen = 0;
            st->active_since = 0;
        }
        return CSI_WELCOME_NONE;
    }

    if (!eligible) {
        /* 옵션 OFF · 환영 시간 외 · 쿨다운 중 — 발동하지 않고 바로 빈 방 해제 */
        st->empty = false;
        st->last_motion = now;
        st->candidate_since = 0;
        st->last_seen = 0;
        st->active_since = 0;
        return CSI_WELCOME_NONE;
    }

    if (score >= HOME_WELCOME_SCORE) {
        st->empty = false;
        st->last_motion = now;
        st->candidate_since = 0;
        st->last_seen = 0;
        st->active_since = 0;
        st->cooldown_until = now + (int64_t)HOME_COOLDOWN_MIN * 60;
        return CSI_WELCOME_TRIGGER;
    }

    /* 20~44 후보 — 창 안에서 문턱(45) 또는 연속 active 15초를 기다린다 */
    if (st->candidate_since == 0) {
        st->candidate_since = now;
        st->active_since = 0;
    }
    st->last_seen = now;
    if (active) {
        if (st->active_since == 0) {
            st->active_since = now;
        }
        if ((now - st->active_since) >= (int64_t)HOME_WELCOME_ACTIVE_S) {
            /* 15초 이상 연속 active — 살살 들어와도 사람이 움직이는 것으로 보고 발동 */
            st->empty = false;
            st->last_motion = now;
            st->candidate_since = 0;
            st->last_seen = 0;
            st->active_since = 0;
            st->cooldown_until = now + (int64_t)HOME_COOLDOWN_MIN * 60;
            return CSI_WELCOME_TRIGGER;
        }
    } else {
        st->active_since = 0;
    }
    if ((now - st->candidate_since) >= (int64_t)HOME_WELCOME_WINDOW_S) {
        /* 60초 창 만료 — 환영 없이 빈 방 해제 (뒤늦게 큰 움직임이 와도 울리지 않는다) */
        st->empty = false;
        st->last_motion = now;
        st->candidate_since = 0;
        st->last_seen = 0;
        st->active_since = 0;
    }
    return CSI_WELCOME_NONE;
}

/* 깨어남(기상 · 수면 해제) · 부팅 초기화 — 빈 방·후보를 지우고 지금을 마지막 움직임으로 */
void csi_welcome_reset(csi_home_state_t *st, int64_t now)
{
    if (st == NULL) {
        return;
    }
    st->empty = false;
    st->last_motion = now;
    st->candidate_since = 0;
    st->last_seen = 0;
    st->active_since = 0;
}
/* ==== WELCOME_EMPTY_PURE_END ==== */

/* ==== SLEEP_QUIET_PURE_BEGIN ==== */
/* v2.0.14: 수면 진입 조용 판정 (순수 함수 — 호스트 C 단위 시험용)
 *  기존 버그: sleep_engine_tick 의 `if (score < SLEEP_QUIET_SCORE)` 가 0.2초짜리 단 1틱만 score >= 12 로 튀어도
 *  quiet_since = 0 으로 15분 타이머를 통째로 리셋해, 실환경(sens=82)에서 수면 진입이 영구 실패했다.
 *  수정: 문턱 이상이 들어와도 바로 리셋하지 않고 유예한다.
 *   - score < SLEEP_QUIET_SCORE(12): 조용함 — spike_since·big_since 를 지우고 quiet_since 를 시작/유지.
 *   - score >= 12: spike_since 를 기록. 연속 SLEEP_QUIET_GRACE_S(10초) 이상 이어질 때만 quiet_since 리셋.
 *     단, 큰 움직임 score >= CSI_PEAK_BOOST_SCORE(70) 이 SLEEP_QUIET_BIG_RESET_S(3초) 이상 연속이면 즉시 리셋.
 *   - 그 밖의 짧은 튐(0.2초~수 초)은 무시하고 quiet_since 를 그대로 유지한다.
 *  반환: 1 이면 조용함 유지(quiet_since 유효 — 15분 경과 판정 가능), 0 이면 조용 상태 아님(리셋됨). */
void csi_quiet_reset(csi_quiet_state_t *st)
{
    if (st == NULL) {
        return;
    }
    st->quiet_since = 0;
    st->spike_since = 0;
    st->big_since = 0;
}

int csi_quiet_step(csi_quiet_state_t *st, int64_t now, int score)
{
    if (st == NULL) {
        return 0;
    }
    if (score < SLEEP_QUIET_SCORE) {
        st->spike_since = 0;
        st->big_since = 0;
        if (st->quiet_since == 0) {
            st->quiet_since = now;
        }
        return 1;
    }
    if (st->spike_since == 0) {
        st->spike_since = now;
    }
    if (score >= CSI_PEAK_BOOST_SCORE) {
        if (st->big_since == 0) {
            st->big_since = now;
        }
        if ((now - st->big_since) >= (int64_t)SLEEP_QUIET_BIG_RESET_S) {
            csi_quiet_reset(st); /* 진짜 큰 움직임 3초 이상 연속 — 즉시 리셋 */
            return 0;
        }
    } else {
        st->big_since = 0;
    }
    if ((now - st->spike_since) >= (int64_t)SLEEP_QUIET_GRACE_S) {
        csi_quiet_reset(st); /* 문턱 이상 10초 이상 연속 — 깨어 있는 것으로 보고 리셋 */
        return 0;
    }
    return (st->quiet_since != 0) ? 1 : 0; /* 짧은 튐 — 유예 중, quiet_since 유지 */
}
/* ==== SLEEP_QUIET_PURE_END ==== */

/* ==== TIMELINE_PURE_BEGIN ==== */
/* v2.0.14: 24시간 타임라인 5분 슬롯 — 1초(CSI_TL_WIN_TICKS 5틱) 창 평균의 최댓값 (순수 함수 — 호스트 C 단위 시험용) */
void csi_timeline_reset(csi_timeline_t *t)
{
    if (t == NULL) {
        return;
    }
    memset(t->tl, 0, sizeof(t->tl));
    t->slot_idx = -1;
    t->slot_max = 0;
    t->win_sum = 0;
    t->win_cnt = 0;
}

/* 진행 중인 1초 창이 끝났을 때 창 평균(반올림)을 슬롯 최댓값에 반영한다 */
static void csi_timeline_flush_window(csi_timeline_t *t)
{
    if (t->win_cnt == 0) {
        return;
    }
    const uint32_t avg = (t->win_sum + t->win_cnt / 2) / t->win_cnt;
    if (avg > t->slot_max) {
        t->slot_max = avg;
    }
    t->win_sum = 0;
    t->win_cnt = 0;
}

/* 200ms 틱마다 score 를 넣는다. 반환값: 확정된 슬롯이면 그 슬롯 번호, 아니면 -1 (로깅·시험용) */
int csi_timeline_step(csi_timeline_t *t, int slot, int score)
{
    if (t == NULL) {
        return -1;
    }
    if (slot < 0) {
        slot = 0;
    }
    if (slot > 287) {
        slot = 287;
    }
    int done = -1;
    if (slot != t->slot_idx) {
        csi_timeline_flush_window(t);
        if (t->slot_idx >= 0) {
            t->tl[t->slot_idx] = (uint8_t)((t->slot_max > 255) ? 255 : t->slot_max);
            done = t->slot_idx;
        }
        t->slot_idx = slot;
        t->slot_max = 0;
    }
    if (score < 0) {
        score = 0;
    }
    if (score > 100) {
        score = 100;
    }
    t->win_sum += (uint32_t)score;
    t->win_cnt++;
    if (t->win_cnt >= (uint32_t)CSI_TL_WIN_TICKS) {
        csi_timeline_flush_window(t);
    }
    return done;
}

/* 진행 중인 슬롯이 지금까지 보여 줄 값 — 확정 최댓값과 진행 중인 1초 창 평균 중 큰 쪽 */
uint8_t csi_timeline_live(const csi_timeline_t *t)
{
    if (t == NULL) {
        return 0;
    }
    uint32_t v = t->slot_max;
    if (t->win_cnt > 0) {
        const uint32_t cur = (t->win_sum + t->win_cnt / 2) / t->win_cnt;
        if (cur > v) {
            v = cur;
        }
    }
    return (uint8_t)((v > 255) ? 255 : v);
}
/* ==== TIMELINE_PURE_END ==== */

static void report_points(sleep_report_t *r)
{
    int total = r->p_time + r->p_toss + r->p_awake + r->p_reg;
    if (total < 0) {
        total = 0;
    }
    if (total > 100) {
        total = 100;
    }
    r->score = total;
}

static int prev_sleep_mods(int *out, int max)
{
    int n = 0;
    for (int i = 0; i < s_week_n && n < max; i++) {
        int hh = 0, mm = 0;
        if (sscanf(s_week[i].sleep_at, "%d:%d", &hh, &mm) == 2) {
            out[n++] = hh * 60 + mm;
        }
    }
    return n;
}

/* ---------- 주간 기록 ---------- */
static void week_push(const sleep_day_t *d)
{
    for (int i = 0; i < s_week_n; i++) {
        if (strcmp(s_week[i].date, d->date) == 0) {
            s_week[i] = *d; /* 같은 날 짜잔 기상을 하면 마지막 것 */
            return;
        }
    }
    if (s_week_n < 14) {
        s_week[s_week_n++] = *d;
    } else {
        memmove(&s_week[0], &s_week[1], sizeof(s_week[0]) * 13);
        s_week[13] = *d;
    }
}

static bool parse_csv_line(const char *line, sleep_report_t *r)
{
    char date[12] = "", sa[8] = "", wa[8] = "";
    int sm = 0, toss = 0, aw = 0, score = 0, pt = 0, pto = 0, pa = 0, pr = 0;
    const int n = sscanf(line, "%11[^,],%7[^,],%7[^,],%d,%d,%d,%d,%d,%d,%d,%d", date, sa, wa, &sm, &toss, &aw, &score,
                         &pt, &pto, &pa, &pr);
    if (n < 7 || date[0] != '2') {
        return false;
    }
    memset(r, 0, sizeof(*r));
    r->valid = true;
    snprintf(r->date, sizeof(r->date), "%s", date);
    snprintf(r->sleep_at, sizeof(r->sleep_at), "%s", sa);
    snprintf(r->wake_at, sizeof(r->wake_at), "%s", wa);
    r->sleep_min = sm;
    r->toss_cnt = toss;
    r->awake_cnt = aw;
    r->score = score;
    r->p_time = pt;
    r->p_toss = pto;
    r->p_awake = pa;
    r->p_reg = pr;
    return true;
}

static void week_load_from_sd(void)
{
    s_week_n = 0;
    memset(&s_report, 0, sizeof(s_report));
    if (!sd_store_ready() || !timesync_valid()) {
        return;
    }
    const time_t now = time(NULL);
    struct tm kt;
    epoch_kst((int64_t)now, &kt);
    int y = kt.tm_year + 1900;
    int m = kt.tm_mon + 1;
    char yms[2][8];
    int py = y, pm = m - 1;
    if (pm < 1) {
        pm = 12;
        py--;
    }
    snprintf(yms[0], sizeof(yms[0]), "%04d-%02d", py, pm);
    snprintf(yms[1], sizeof(yms[1]), "%04d-%02d", y, m);
    sleep_report_t last;
    bool have_last = false;
    for (int k = 0; k < 2; k++) {
        char path[64];
        if (!sd_sleep_csv_path(yms[k], path, sizeof(path))) {
            continue;
        }
        FILE *fp = fopen(path, "rb");
        if (fp == NULL) {
            continue;
        }
        char line[192];
        while (fgets(line, sizeof(line), fp) != NULL) {
            sleep_report_t r;
            if (!parse_csv_line(line, &r)) {
                continue;
            }
            sleep_day_t d;
            memset(&d, 0, sizeof(d));
            snprintf(d.date, sizeof(d.date), "%s", r.date);
            snprintf(d.sleep_at, sizeof(d.sleep_at), "%s", r.sleep_at);
            snprintf(d.wake_at, sizeof(d.wake_at), "%s", r.wake_at);
            d.sleep_min = r.sleep_min;
            d.toss_cnt = r.toss_cnt;
            d.awake_cnt = r.awake_cnt;
            d.score = r.score;
            week_push(&d);
            last = r;
            have_last = true;
        }
        fclose(fp);
    }
    if (have_last) {
        /* 마지막 기록이 오늘이거나 어제면 어젯밤 리포트로 보여 준다 */
        char today[12], yday[12];
        fmt_date((int64_t)now, today);
        fmt_date((int64_t)now - 24 * 3600, yday);
        if (strcmp(last.date, today) == 0 || strcmp(last.date, yday) == 0) {
            last.live = false;
            s_report = last;
        }
    }
    ESP_LOGI(TAG, "수면 기록 %d일 불러옴 (SD)", s_week_n);
}

/* ---------- 리포트 ---------- */
static void finalize_report_at_wake(int64_t now, int64_t wake_epoch)
{
    sleep_snap_erase(); /* v2.0.20: 정상 마감 — 스냅샷 삭제(중복 리포트 방지, 수동 해제 포함) */
    sleep_report_t r;
    memset(&r, 0, sizeof(r));
    r.valid = true;
    r.live = false;
    fmt_date(now, r.date);
    fmt_hhmm(s_sleep_start, r.sleep_at);
    fmt_hhmm(wake_epoch, r.wake_at);
    int dur = (int)((wake_epoch - s_sleep_start) / 60);
    if (dur < 0) {
        dur = 0;
    }
    r.sleep_min = dur;
    r.toss_cnt = s_toss_cnt;
    r.awake_cnt = s_awake_cnt;
    memcpy(r.awake_times, s_awake_times, sizeof(r.awake_times));
    r.p_time = csi_calc_time_pts(dur);
    r.p_toss = csi_calc_toss_pts(s_toss_cnt);
    r.p_awake = csi_calc_awake_pts(s_awake_cnt);
    int mods[14];
    const int nm = prev_sleep_mods(mods, 14);
    r.p_reg = csi_calc_reg_pts(minute_of_day(s_sleep_start), mods, nm);
    report_points(&r);

    s_report = r;

    /* SD CSV 저장 */
    char ym[8];
    snprintf(ym, sizeof(ym), "%.7s", r.date);
    char line[192];
    snprintf(line, sizeof(line), "%s,%s,%s,%d,%d,%d,%d,%d,%d,%d,%d", r.date, r.sleep_at, r.wake_at, r.sleep_min,
             r.toss_cnt, r.awake_cnt, r.score, r.p_time, r.p_toss, r.p_awake, r.p_reg);
    static const char HDR[] =
        "date,sleep_at,wake_at,sleep_min,toss,awake_cnt,score,time_pts,toss_pts,awake_pts,reg_pts\n";
    const bool saved = sd_sleep_csv_append(ym, HDR, line);

    sleep_day_t d;
    memset(&d, 0, sizeof(d));
    snprintf(d.date, sizeof(d.date), "%s", r.date);
    snprintf(d.sleep_at, sizeof(d.sleep_at), "%s", r.sleep_at);
    snprintf(d.wake_at, sizeof(d.wake_at), "%s", r.wake_at);
    d.sleep_min = r.sleep_min;
    d.toss_cnt = r.toss_cnt;
    d.awake_cnt = r.awake_cnt;
    d.score = r.score;
    week_push(&d);

    char durs[32];
    fmt_duration(r.sleep_min, durs, sizeof(durs));
    sd_log("SLEEP", "wake_at %s score=%d (%s, toss=%d, awake=%d, parts=%d/%d/%d/%d) csv=%s", r.wake_at, r.score, durs,
           r.toss_cnt, r.awake_cnt, r.p_time, r.p_toss, r.p_awake, r.p_reg, saved ? "저장" : "SD없음");

    s_state = 0;
    away_alert_reset(now); /* v2.0.15: 기상 — 빈 방·후보 초기화 */
    s_bf_score_ticks = 0;
    s_bf_active_ticks = 0;
    if (s_lamp_on) {
        s_lamp_on = false;
        ui_sleep_motion_lamp(false);
    }
    ui_set_sleeping(false);
    if ((s_opt & V2OPT_SHOW_SUMMARY) != 0) {
        char sum[64];
        snprintf(sum, sizeof(sum), "수면 %d점 · %s", r.score, durs);
        ui_show_sleep_summary(sum, 60000);
    }
    /* v2.0.7: 기상 판정 → 잠꼬대 녹음 정지 (진행 중인 클립은 정상 close) — 브리핑 재생보다 먼저 */
    sleep_rec_on_wake();
    if ((s_opt & V2OPT_BRIEF_WAKE) != 0 && !s_suppress_brief) {
        brief_player_wake_briefing();
    }
    s_suppress_brief = false;
}

static void build_live_report(sleep_report_t *r, int64_t now)
{
    memset(r, 0, sizeof(*r));
    r->valid = true;
    r->live = true;
    fmt_date(now, r->date);
    fmt_hhmm(s_sleep_start, r->sleep_at);
    fmt_hhmm(now, r->wake_at);
    int dur = (int)((now - s_sleep_start) / 60);
    if (dur < 0) {
        dur = 0;
    }
    r->sleep_min = dur;
    r->toss_cnt = s_toss_cnt;
    r->awake_cnt = s_awake_cnt;
    memcpy(r->awake_times, s_awake_times, sizeof(r->awake_times));
    r->p_time = csi_calc_time_pts(dur);
    r->p_toss = csi_calc_toss_pts(s_toss_cnt);
    r->p_awake = csi_calc_awake_pts(s_awake_cnt);
    int mods[14];
    const int nm = prev_sleep_mods(mods, 14);
    r->p_reg = csi_calc_reg_pts(minute_of_day(s_sleep_start), mods, nm);
    report_points(r);
}

/* ---------- 수면 엔진 ---------- */
static void enter_sleep(int64_t now, int64_t quiet_since)
{
    s_state = 1;
    s_sleep_start = quiet_since;
    csi_quiet_reset(&s_quiet); /* v2.0.14: 수면 진입 — 조용 타이머 상태 구조체 초기화 */
    away_alert_reset(now);     /* v2.0.15: 수면 중에는 외출 침입 감시·아침 폴백 카운터를 초기화 */
    s_bf_score_ticks = 0;
    s_bf_active_ticks = 0;
    s_toss_cnt = 0;
    s_last_toss = 0;
    s_awake_cnt = 0;
    memset(s_awake_times, 0, sizeof(s_awake_times));
    s_last_awaken = 0;
    memset(&s_wake_run, 0, sizeof(s_wake_run));
    s_lamp_on = false;
    s_lamp_until = 0;
    char sa[8];
    fmt_hhmm(quiet_since, sa);
    const int qm = (int)((now - quiet_since) / 60);
    ui_set_sleeping(true);
    sleep_snap_save(now, true); /* v2.0.20: 재부팅 보존 스냅샷 */
    /* v2.0.7: 백색소음 페이드아웃 → 잠꼬대 자동 녹음 무장 (소리 감지 클립을 SD 에 3일치 보관) */
    sleep_rec_on_sleep(quiet_since);
    sd_log("SLEEP", "sleep_at %s (quiet %dm, score=%d base=%.2f thr=%.2f)", sa, qm, (int)s_score, s_floor, s_thr);
    ESP_LOGI(TAG, "수면 시작 %s (조용 %d분)", sa, qm);
}

static void record_awaken(int64_t t)
{
    if (s_awake_cnt < 3) {
        fmt_hhmm(t, s_awake_times[s_awake_cnt]);
    }
    s_awake_cnt++;
    s_last_awaken = t;
    sleep_snap_save(t, true); /* v2.0.20: 카운터 변경 시 스냅샷 갱신 */
}

/* v2.0.6: 귀가 환영 — 빈 방 첫 움직임 뒤 오늘 날짜 귀가 안내를 팝업 + 음성으로 보여 준다.
 *  - status_client 의 welcome_date == 오늘(KST) 이고 welcome_text 가 있으면 그 문구를 팝업(30초)으로
 *    표시하고 welcome_audio_url 이 있으면 brief_player 로 딩동 1회 + 여성 음성 WAV 를 재생한다.
 *  - 아직 Gist 에 오늘 귀가 안내가 없으면 깔끔한 폴백 문구 + 딩동 1회만 울린다.
 *  - 기존 "오늘 날씨" 출력 로직은 v2.0.6 에서 걷어 냈다.
 *  - 스냅샷(약 3KB)은 PSRAM 에 잠시 잡고 csi 태스크(PSRAM 스택 8KB)에 두지 않는다. */
/* v2.0.6: welcome_date 가 오늘(KST "YYYY-MM-DD")과 같은지 — 순수 함수 */
static bool welcome_date_is_today(const char *welcome_date, const char *today)
{
    return welcome_date != NULL && today != NULL && today[0] != '\0' && strcmp(welcome_date, today) == 0;
}

/* v2.0.23: 자동 귀가 환영은 KST 날짜당 1회만 — 오늘 이미 재생된 날이면 스킵하고 쿨다운만 갱신.
 * 수동 테스트(arm_cooldown == false, csi_motion_welcome_test)는 이 제한을 받지 않는다. */
static bool welcome_day_played_today(const char *today)
{
    if (!s_welcome_day_loaded) {
        s_welcome_day_loaded = true;
        if (!sd_welcome_day_load(s_welcome_day, sizeof(s_welcome_day))) {
            s_welcome_day[0] = '\0';
        }
    }
    return today != NULL && today[0] != '\0' && s_welcome_day[0] != '\0' && strcmp(s_welcome_day, today) == 0;
}

static void welcome_day_mark_played(const char *today)
{
    if (today == NULL || today[0] == '\0') {
        return;
    }
    snprintf(s_welcome_day, sizeof(s_welcome_day), "%s", today);
    s_welcome_day_loaded = true;
    if (!sd_welcome_day_save(s_welcome_day)) {
        sd_log("CSI", "귀가 환영 날짜 SD 저장 실패 — 재부팅 후 1회 더 재생될 수 있음");
    }
}

static bool welcome_present(int64_t now, int score, bool arm_cooldown)
{
    char today[12] = "";
    if (now > 0) {
        fmt_date(now, today);
    }
    if (arm_cooldown && welcome_day_played_today(today)) {
        s_home.cooldown_until = now + (int64_t)HOME_COOLDOWN_MIN * 60;
        sd_log("CSI", "오늘 귀가 환영 이미 재생됨 — 스킵 (%s, score=%d)", today, score);
        return false;
    }
    status_snapshot_t *st = (status_snapshot_t *)heap_caps_malloc(sizeof(*st), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (st == NULL) {
        st = (status_snapshot_t *)heap_caps_malloc(sizeof(*st), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    bool have_text = false;
    bool have_audio = false;
    if (st != NULL) {
        status_client_get(st);
        if (st->valid && welcome_date_is_today(st->welcome_date, today)) {
            have_text = st->welcome_text[0] != '\0';
            have_audio = st->welcome_audio_url[0] != '\0';
        }
    }
    if (have_text) {
        ui_show_popup("귀가 환영", st->welcome_text, WELCOME_POPUP_MS);
    } else {
        /* v2.0.11: 오늘자 welcome_date 가 없을 때는 매출 마감 문구 대신 매출 없는 기본 환영 문구를 보여 준다.
         *  현재 캐시된 날씨·온도(weather_get — 네트워크 요청 없음)가 있으면 함께 표시한다. */
        char fb[192];
        int tc = 0, wc = -1;
        if (weather_get(&tc, &wc) && wc >= 0) {
            snprintf(fb, sizeof(fb), "다녀오셨어요! 오늘도 고생 많으셨습니다.\n지금 공릉동 %d도 · %s", tc, weather_code_kr(wc));
        } else {
            snprintf(fb, sizeof(fb), "다녀오셨어요! 오늘도 고생 많으셨습니다.");
        }
        ui_show_popup("귀가 환영", fb, WELCOME_POPUP_MS);
    }
    if (have_audio) {
        brief_player_play_welcome(st->welcome_audio_url);
    } else {
        brief_player_play_dingdong();
    }
    if (arm_cooldown) {
        s_home.cooldown_until = now + (int64_t)HOME_COOLDOWN_MIN * 60;
        welcome_day_mark_played(today);
    }
    sd_log("CSI", "귀가 환영 모드 — 빈 방 첫 움직임 (score=%d) %s+%s", score, have_text ? "welcome_text" : "fallback",
           have_audio ? "audio" : "ding");
    if (st != NULL) {
        heap_caps_free(st);
    }
    return have_text || have_audio;
}

static void trigger_welcome(int64_t now, int score)
{
    (void)welcome_present(now, score, true);
}

/* v2.0.6: 웹 [귀가 안내 듣기] 테스트 — 같은 안내를 지금 바로 재생(쿨다운은 건드리지 않는다) */
bool csi_motion_welcome_test(void)
{
    const int64_t now = timesync_valid() ? (int64_t)time(NULL) : 0;
    return welcome_present(now, 0, false);
}

/* v2.0.15: 오늘(KST) 아침 브리핑이 상태 Gist 에 올라와 있는지 (스냅샷은 PSRAM 에 잡고 즉시 해제) */
/* v2.0.20: 오늘 브리핑 준비 여부 + 스킵 사유 로그용 briefing_date·valid 반환 */
static bool briefing_ready_today(const char *today, char *date_out, size_t date_len, bool *valid_out)
{
    if (date_out != NULL && date_len > 0) {
        date_out[0] = '\0';
    }
    if (valid_out != NULL) {
        *valid_out = false;
    }
    if (today == NULL || today[0] == '\0') {
        return false;
    }
    status_snapshot_t *st = (status_snapshot_t *)heap_caps_malloc(sizeof(*st), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (st == NULL) {
        st = (status_snapshot_t *)heap_caps_malloc(sizeof(*st), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (st == NULL) {
        return false;
    }
    bool ready = false;
    status_client_get(st);
    if (date_out != NULL && date_len > 0) {
        snprintf(date_out, date_len, "%s", st->briefing_date);
    }
    if (valid_out != NULL) {
        *valid_out = st->valid;
    }
    if (st->valid && strcmp(st->briefing_date, today) == 0 && st->briefing_audio_url[0] != '\0') {
        ready = true;
    }
    heap_caps_free(st);
    return ready;
}

/* v2.0.20: 브리핑 스킵 사유 SD 로그 (같은 사유는 5분 스로틀) */
enum { BF_SKIP_OPT = 1, BF_SKIP_PLAYED, BF_SKIP_NOT_READY, BF_SKIP_CRITERIA };
static bool bf_log_due(int64_t now, int reason)
{
    if (reason == s_bf_log_reason && (now - s_bf_log_at) < 300) {
        return false;
    }
    s_bf_log_reason = reason;
    s_bf_log_at = now;
    return true;
}

/* v2.0.15→v2.0.20: 수면 판정 없이도 아침(06:00~11:59) 오늘 브리핑 1회 자동 재생 (폴백).
 *  - 움직임 기준 완화: score >= 22 가 5틱(1초) 연속 또는 active 3틱 연속.
 *  - 자동 기상 지정 시각(기본 08:00) 이후에는 움직임이 적어도(재실 수준) 오늘 브리핑이 준비되면 재생.
 *  - 어제 브리핑은 읽지 않고(날짜 비교 유지), 미준비 시 60초 간격 즉시 재조회, 하루 1회 중복 방지 유지.
 *  - 재생/스킵 사유를 SD 로그에 남긴다(옵션 OFF·이미 재생·날짜 불일치·미준비·기준 미달). */
static void brief_fallback_tick(int64_t now, int score, bool active)
{
    char today[12];
    fmt_date(now, today);
    if ((s_opt & V2OPT_BRIEF_WAKE) == 0) {
        s_bf_score_ticks = 0;
        s_bf_active_ticks = 0;
        if (bf_log_due(now, BF_SKIP_OPT)) {
            sd_log("BRIEF", "아침 폴백 스킵 — 기상 브리핑 옵션 OFF");
        }
        return;
    }
    if (strcmp(s_bf_day, today) == 0) {
        return; /* 오늘 이미 폴백 발동 (당일 재생 완료 플래그와 별개의 중복 방지) */
    }
    if (brief_player_brief_played_today()) {
        snprintf(s_bf_day, sizeof(s_bf_day), "%s", today); /* 기상 경로에서 이미 재생됨 */
        if (bf_log_due(now, BF_SKIP_PLAYED)) {
            sd_log("BRIEF", "아침 폴백 스킵 — 오늘(%s) 이미 재생함", today);
        }
        return;
    }
    if (score >= BRIEF_FALLBACK_SCORE) {
        s_bf_score_ticks++;
    } else {
        s_bf_score_ticks = 0;
    }
    if (active) {
        s_bf_active_ticks++;
    } else {
        s_bf_active_ticks = 0;
    }
    const bool movement_ok = s_bf_score_ticks >= BRIEF_FALLBACK_SCORE_TICKS ||
                             s_bf_active_ticks >= BRIEF_FALLBACK_ACTIVE_TICKS;
    const bool time_ok = minute_of_day(now) >= s_wake_min;
    if (!movement_ok && !time_ok) {
        if (s_bf_log_reason != BF_SKIP_CRITERIA) { /* 기준 미달은 사유가 바뀔 때만 1회 (로그 과다 방지) */
            s_bf_log_reason = BF_SKIP_CRITERIA;
            s_bf_log_at = now;
            sd_log("BRIEF", "아침 폴백 대기 — 기준 미달 (score=%d, score연속=%d틱, active연속=%d틱, 자동기상 %02d:%02d 전)",
                   score, s_bf_score_ticks, s_bf_active_ticks, s_wake_min / 60, s_wake_min % 60);
        }
        return;
    }
    char bdate[12] = "";
    bool bvalid = false;
    if (!briefing_ready_today(today, bdate, sizeof(bdate), &bvalid)) {
        /* v2.0.17: 5분 폴링을 기다리지 않고 즉시 재조회를 요청한다(대기 없이 요청만, 60초 간격).
         * 어제 브리핑을 오늘 것처럼 읽지는 않는다. 도착하면 다음 틱에서 발동한다. */
        if (now - s_bf_refresh_at >= 60) {
            s_bf_refresh_at = now;
            if (bf_log_due(now, BF_SKIP_NOT_READY)) {
                sd_log("BRIEF", "아침 폴백 스킵 — 오늘(%s) 브리핑 미준비 (briefing_date=%s, gist_valid=%d) 즉시 재조회 요청",
                       today, bdate[0] ? bdate : "없음", bvalid ? 1 : 0);
            }
            status_client_refresh_now(0);
        }
        return;
    }
    snprintf(s_bf_day, sizeof(s_bf_day), "%s", today);
    sd_log("BRIEF", "아침 폴백 재생 — 오늘(%s) 브리핑 1회 자동 재생 (%s, score=%d, score연속=%d틱, active연속=%d틱)",
           today, time_ok && !movement_ok ? "지정 시각 경과" : "움직임", score, s_bf_score_ticks, s_bf_active_ticks);
    s_bf_score_ticks = 0;
    s_bf_active_ticks = 0;
    brief_player_wake_briefing();
}

/* v2.0.20: 부팅 후 시간동기화 뒤 스냅샷 복원 1회. 처리했으면 true(이번 틱 종료).
 *  - 유효(16시간 이내·손상 없음) + 야간~아침(h<12): s_state=1 복원 + 녹음 재무장.
 *  - 유효 + 오후 이후(h>=12): 재부팅 시각으로 마감 저장(브리핑 억제)해 기록만 보존.
 *  - 무효/오래됨/손상: 무시하고 스냅샷 삭제. */
static bool sleep_snap_restore(int64_t now, int h)
{
    sleep_snap_t s;
    memset(&s, 0, sizeof(s));
    size_t len = 0;
    if (!sd_sleep_snap_load(&s, sizeof(s), &len)) {
        return false; /* 스냅샷 없음 — 정상 */
    }
    bool ok = len == sizeof(s) && s.magic == SLEEP_SNAP_MAGIC && s.ver == 1 &&
              s.cksum == sleep_snap_cksum(&s) && s.sleep_start > 0 && s.sleep_start <= now &&
              (now - s.sleep_start) <= (int64_t)SLEEP_SNAP_MAX_H * 3600 &&
              s.toss_cnt >= 0 && s.toss_cnt <= TOSS_MAX && s.awake_cnt >= 0 && s.awake_cnt <= 50;
    for (int i = 0; ok && i < 3; i++) {
        const char *a = s.awake_times[i];
        if (a[0] == '\0') {
            continue;
        }
        ok = a[2] == ':' && a[5] == '\0';
        for (int j = 0; ok && j < 5; j++) {
            if (j != 2 && (a[j] < '0' || a[j] > '9')) {
                ok = false;
            }
        }
    }
    if (!ok) {
        sd_log("SLEEP", "수면 스냅샷 무시 — 손상/오래됨 (sleep_start=%lld, age_h=%lld)",
               (long long)s.sleep_start, s.sleep_start > 0 ? (long long)((now - s.sleep_start) / 3600) : -1LL);
        sleep_snap_erase();
        return false;
    }
    s_sleep_start = s.sleep_start;
    s_toss_cnt = (int)s.toss_cnt;
    s_last_toss = s.last_toss;
    s_awake_cnt = (int)s.awake_cnt;
    memcpy(s_awake_times, s.awake_times, sizeof(s_awake_times));
    s_last_awaken = s.last_awaken;
    memset(&s_wake_run, 0, sizeof(s_wake_run));
    if (h >= WAKE_END_HOUR) {
        s_state = 1;
        s_suppress_brief = true; /* 오후 마감 — 브리핑은 울리지 않는다 */
        sd_log("SLEEP", "수면 스냅샷 마감 저장 — 재부팅 시각을 기상으로 기록");
        finalize_report_at_wake(now, now);
        s_toss_cnt = 0;
        s_awake_cnt = 0;
        memset(s_awake_times, 0, sizeof(s_awake_times));
        return true;
    }
    s_state = 1;
    s_snap_saved_at = now;
    ui_set_sleeping(true);
    sleep_rec_on_sleep(s_sleep_start); /* 녹음 재무장 */
    char sa[8];
    fmt_hhmm(s_sleep_start, sa);
    sd_log("SLEEP", "수면 스냅샷 복원 — 취침 %s, 뒤척임 %d, 각성 %d (재부팅 보존)", sa, s_toss_cnt, s_awake_cnt);
    ESP_LOGI(TAG, "수면 세션 복원 (취침 %s)", sa);
    return true;
}

static void sleep_engine_tick(int64_t now, int score)
{
    if (!timesync_valid()) {
        return;
    }
    if (!s_week_loaded) {
        s_week_loaded = true;
        if (s_week_n == 0) {
            week_load_from_sd();
        }
    }
    struct tm kt;
    epoch_kst(now, &kt);
    const int h = kt.tm_hour;
    const bool night = csi_is_night_hour(h) != 0;     /* v2.0.11: 00:00~05:59 (&& 검사) */
    const bool morning = csi_is_wake_hour(h) != 0;    /* v2.0.20: 06:00~12:00 */
    const bool active = s_active;

    /* v2.0.21: CSI 하드웨어가 실제로 시작된 뒤 첫 틱 — 빈 방 타이머를 시작 시각으로 리셋하고
     * 60초 워밍업 동안 빈 방 확정·귀가 환영·외출 알림을 보류한다.
     * (페일세이프 OFF 동안 last_motion 이 부팅 시각에 묶여 수동 ON 1초 만에 빈 방 오탐하던 문제) */
    if (s_hw_reset_pending) {
        s_hw_reset_pending = false;
        csi_welcome_reset(&s_home, now);
        away_alert_reset(now);
        csi_quiet_reset(&s_quiet);
        s_hw_warmup_until = now + CSI_HW_WARMUP_S;
        sd_log("CSI", "CSI 시작 — 빈 방 타이머 리셋 · %d초 워밍업", CSI_HW_WARMUP_S);
    }

    /* v2.0.20: 부팅 후 시간동기화 뒤 수면 스냅샷 복원/마감 1회 */
    if (!s_snap_checked) {
        s_snap_checked = true;
        if (s_state == 0 && sleep_snap_restore(now, h)) {
            return;
        }
    }

    if (s_state == 0) {
        /* ----- 깨어 있음 ----- */
        /* v2.0.14: 0.2초짜리 1틱 튐으로 15분 조용 타이머가 통째로 리셋되던 버그 수정 —
         *  조용 판정은 순수 함수 csi_quiet_step() 으로 분리(짧은 튐 유예 SLEEP_QUIET_GRACE_S 10초 ·
         *  큰 움직임 CSI_PEAK_BOOST_SCORE 70+ 3초 연속은 즉시 리셋). 반환 1 이면 조용함 유지. */
        /* v2.0.18: 낮(!night)에 시작된 조용 타이머가 자정까지 이월돼 자정 즉시 수면 진입하던 버그 수정.
         * 밤이 아니면 조용 타이머를 리셋해, 자정 이후 15분 조용해야 수면으로 들어간다. */
        if (!night) {
            csi_quiet_reset(&s_quiet);
        }
        if (night && csi_quiet_step(&s_quiet, now, score) != 0) {
            if (night && (now - s_last_wake_epoch) > 12LL * 3600 &&
                (now - s_quiet.quiet_since) >= (int64_t)SLEEP_QUIET_MIN * 60) {
                enter_sleep(now, s_quiet.quiet_since);
                return;
            }
        }

        /* #7 귀가 환영 — v2.0.13: 빈 방 해제와 '들어오는 중(20~44)' 후보를 분리한 순수 판정(csi_welcome_step).
         *  - 빈 방에서 점수가 20~44 를 먼저 지나가도 s_empty 를 바로 끄지 않고 후보 창(60초)을 연다.
         *    창 안에 score >= HOME_WELCOME_SCORE(45) 또는 15초 연속 active 면 발동, 아니면 해제.
         *  - 1틱짜리 전파 노이즈는 후보만 취소하고 빈 방·마지막 움직임을 그대로 둔다.
         *  - 옵션 OFF · 환영 시간 외(20:00~23:59) · 쿨다운 중에는 발동 없이 기존처럼 즉시 해제. */
        const bool warmup = now < s_hw_warmup_until; /* v2.0.21: 워밍업 중 빈 방·환영 판정 보류 */
        const bool was_empty = s_home.empty;
        const bool welcome_ok = (s_opt & V2OPT_HOME) != 0 && csi_is_welcome_hour(h) != 0 && now >= s_home.cooldown_until;
        if (!warmup && csi_welcome_step(&s_home, now, score, active, welcome_ok) == CSI_WELCOME_TRIGGER) {
            trigger_welcome(now, score);
        }
        if (s_home.empty && !was_empty) {
            sd_log("CSI", "빈 방 감지 — %d분 무움직임", HOME_EMPTY_MIN);
        }
        /* #8 큰 움직임 피크 시 5초 30% (어두운 화면 포함, 깨어 있을 때) */
        if ((s_opt & V2OPT_WAKE_BOOST) != 0 && score >= CSI_PEAK_BOOST_SCORE && now >= s_boost_until) {
            s_boost_until = now + WAKE_BOOST_MS / 1000 + 2;
            ui_wake_boost_pulse(WAKE_BOOST_MS);
            sd_log("CSI", "큰 움직임 피크 score=%d → 화면 5초 30%% 부스트", score);
        }
        /* v2.0.15: 외출(출근 후 빈 방) 침입 알림 — 빈 방 30분 무움직임 뒤 확실한 움직임이면 ntfy 폰 푸시
         * v2.0.21: 워밍업 중에는 보류 (시작 직후 score 튐 오탐 방지) */
        if (!warmup) {
            away_alert_tick(now, score, active);
        }
        /* v2.0.15: 아침 움직임 브리핑 폴백 — 06:00~11:59 KST 에서만. 00:00~05:59 수면 시간대에는 절대 재생 안 함 */
        if (h >= BRIEF_FALLBACK_START_HOUR && h < BRIEF_FALLBACK_END_HOUR) {
            brief_fallback_tick(now, score, active);
        } else {
            s_bf_score_ticks = 0;
            s_bf_active_ticks = 0;
        }
        return;
    }

    /* ----- 수면 중 ----- */
    if (s_state != 1) {
        return; /* v2.0.11: 같은 순간 웹 수동 수면 해제(기상 처리)가 상태를 바꿨으면 아무것도 하지 않는다 */
    }
    /* v2.0.20: 자동 기상 — 지정 시각(기본 08:00, 웹 설정) 이후 움직임이 적어도 수면 마감·기상 전환.
     * 수동 [수면 해제]를 누르지 않아도 되고, finalize 가 아침 브리핑 대기를 건다. */
    if (morning && minute_of_day(now) >= s_wake_min && (now - s_sleep_start) >= 3600) {
        sd_log("SLEEP", "자동 기상 — 지정 시각 %02d:%02d 경과 (score=%d)", s_wake_min / 60, s_wake_min % 60, score);
        s_last_wake_epoch = now;
        finalize_report_at_wake(now, now);
        csi_quiet_reset(&s_quiet);
        memset(&s_wake_run, 0, sizeof(s_wake_run));
        csi_welcome_reset(&s_home, now);
        s_toss_cnt = 0;
        s_awake_cnt = 0;
        memset(s_awake_times, 0, sizeof(s_awake_times));
        return;
    }
    sleep_snap_save(now, false); /* v2.0.20: 1분 주기 스냅샷 (내부 스로틀) */
    /* 뒤척임 */
    if (score >= TOSS_SCORE && (now - s_last_toss) >= (int64_t)TOSS_GAP_MIN * 60 &&
        (now - s_sleep_start) >= 600) {
        s_toss_cnt++;
        s_last_toss = now;
        sleep_snap_save(now, true); /* v2.0.20: 카운터 변경 시 스냅샷 갱신 */
    }
    /* v2.0.11: #2 야간 화장실 케어 무드등 제거 — 수면 중 움직임은 뒤척임만 세고 화면을 켜지 않는다.
     *  (기존 NVS bit0(V2OPT_MOOD)이 켜져 있어도 무드등을 켜지 않도록 이 블록을 지웠다) */

    /* 연속 움직임 추적: 아침 3분 이상 → 기상
     *  v2.0.11: active 가 잠깐(30초 이하) 거짓이 돼도 리셋하지 않고 누적 활성 움직임을 이어 센다.
     *  30초 넘게 조용하면 리셋(그 전 누적이 2분 이상이면 중간 각성으로 기록). */
    if (active || s_wake_run.run_start != 0) {
        const int ev = csi_wake_run_step(&s_wake_run, active, now, WAKE_PAUSE_MAX_S);
        if (ev == 1) {
            if (s_wake_run.acc_s >= (int64_t)AWAKEN_MOTION_MIN * 60 && (s_wake_run.run_start - s_sleep_start) >= 10 * 60 &&
                (s_wake_run.run_start - s_last_awaken) >= (int64_t)AWAKEN_GAP_MIN * 60) {
                record_awaken(s_wake_run.run_start);
                char t[8];
                fmt_hhmm(s_wake_run.run_start, t);
                sd_log("SLEEP", "중간 각성 %s (누적 %d초, score=%d, %d회째)", t, (int)s_wake_run.acc_s, score, s_awake_cnt);
            }
            memset(&s_wake_run, 0, sizeof(s_wake_run));
        } else if (active && s_state == 1 && ((morning && s_wake_run.acc_s >= (int64_t)WAKE_MOTION_SEC) ||
                              (h >= WAKE_END_HOUR && s_wake_run.acc_s >= 60))) {
            /* v2.0.20: 아침 창 누적 45초(기존 3분 완화) · v2.0.24: 3분(180초)으로 복원 · 창을 지나 깨어난 경우 60초로 기상 처리 */
            const int64_t wake_at = s_wake_run.run_start;
            s_last_wake_epoch = now;
            finalize_report_at_wake(now, wake_at);
            csi_quiet_reset(&s_quiet);
            memset(&s_wake_run, 0, sizeof(s_wake_run));
            csi_welcome_reset(&s_home, now);
            s_toss_cnt = 0;
            s_awake_cnt = 0;
            memset(s_awake_times, 0, sizeof(s_awake_times));
            return;
        }
    }
}

/* ---------- 타임라인 틱 ---------- */
static void timeline_tick(int64_t now, int score)
{
    char day[12];
    fmt_date(now, day);
    if (strcmp(day, s_day_str) != 0) {
        snprintf(s_day_str, sizeof(s_day_str), "%s", day);
        csi_timeline_reset(&s_tl_state);
    }
    csi_timeline_step(&s_tl_state, minute_of_day(now) / 5, score);
}

/* ---------- 점수 계산 틱 (200ms) ---------- */
static void process_tick(int64_t dt_ms, uint32_t *prev_pkts, int *warm)
{
    /* v2.0.1: 콜백이 쌓은 Q8 정수값을 여기(CSI 태스크)에서만 float 로 바꾼다 */
    const float acc_diff = (float)s_acc_diff / (float)CSI_FP_ONE;
    const uint32_t acc_cnt = s_acc_cnt;
    const float acc_max = (float)s_acc_max / (float)CSI_FP_ONE;
    s_acc_diff = 0;
    s_acc_cnt = 0;
    s_acc_max = 0;

    const uint32_t total = s_pkts;
    const uint32_t dp = total - *prev_pkts;
    *prev_pkts = total;
    if (dt_ms > 0) {
        s_pps = (uint32_t)((uint32_t)dp * 1000u / (uint32_t)dt_ms);
    }

    /* v2.0.25: 패킷 스트림이 (재)잠금되면 기준선을 새로 잡는다 — 이전 스트림의 s_floor/s_sm 을 버린다 */
    static uint32_t s_gen_seen = 0;
    if (s_stream_gen != s_gen_seen) {
        s_gen_seen = s_stream_gen;
        s_calib = false;
        s_sm = 0.0f;
    }

    if (*warm < CSI_WARM_TICKS) {
        (*warm)++;
        s_score = 0;
        s_active = false;
        s_peak = 0;
        return;
    }

    int score = 0;
    const int sens = (int)s_sens;
    bool just_calib = false;
    if (acc_cnt == 0) {
        s_sm *= 0.85f; /* 패킷이 끊기면 서서히 가라앉힘 */
    } else {
        const float avg = acc_diff / (float)acc_cnt;
        if (!s_calib) {
            s_floor = (avg > 0.05f) ? avg : 0.05f;
            s_sm = avg;
            s_calib = true;
            just_calib = true; /* 기준선을 잡은 첫 틱은 점수 0 (기준선이 아직 없을 때의 오탐 방지) */
        }
        s_sm = s_sm * 0.6f + avg * 0.4f;
        if (s_sm < s_floor) {
            s_floor += (s_sm - s_floor) * 0.05f;
        } else {
            s_floor += (s_sm - s_floor) * 0.008f; /* 느린 상승 — 오래 움직여도 기준선이 크게 안 올라감 */
        }
        if (s_floor < 0.05f) {
            s_floor = 0.05f;
        }
    }
    const float thr_ratio = 1.6f + (float)(100 - sens) * 0.025f; /* sens 60 → 2.6배 */
    s_thr = s_floor * thr_ratio;
    const float v = (just_calib || acc_cnt == 0) ? s_sm : (s_sm * 0.7f + acc_max * 0.3f);
    if (!just_calib && v > s_floor) {
        const float span = s_thr - s_floor;
        if (span > 0.001f) {
            score = (int)((v - s_floor) / span * 35.0f);
        } else {
            score = 0;
        }
    }
    if (score < 0) {
        score = 0;
    }
    if (score > 100) {
        score = 100;
    }
    s_score = score;

    if (just_calib) {
        /* v2.0.25: 기준선 재설정 때만 1줄 — 과도한 SD 스팸 없음 */
        sd_log("CSI", "기준선 설정 sc=%d len=%d base=%.2f thr=%.2f sens=%d score=%d",
               (int)s_ref_sc, (int)s_ref_len, s_floor, s_thr, sens, score);
    }

    if (score >= CSI_ACTIVE_ON) {
        s_active = true;
    } else if (score <= CSI_ACTIVE_OFF) {
        s_active = false;
    }
    int pk = (int)((float)s_peak * 0.93f);
    if (score > pk) {
        pk = score;
    }
    s_peak = pk;

    if (timesync_valid()) {
        const int64_t now = (int64_t)time(NULL);
        timeline_tick(now, score);
        sleep_engine_tick(now, score);
    }
}

/* ---------- RTC 메모리 페일세이프 (v2.0.1 · v2.0.21 연속 패닉 카운터) ----------
 * v2.0.1: CSI 켠 상태에서 패닉/WDT 1회면 이번 부팅 CSI OFF (부트루프 무선 복구 통로 확보).
 * v2.0.21: 단발 패닉(CSI 무관 원인 포함)에도 수면·브리핑이 하루 종일 멈추는 문제가 있어,
 * 연속 패닉이 CSI_FAILSAFE_PANIC_MAX(3)회에 닿을 때만 OFF 한다. 1~2회는 CSI 를 켜 자동 복구하고,
 * CSI 켜진 채 CSI_FAILSAFE_STABLE_S(10분) 안정 구동하면 카운터를 리셋한다.
 * 페일세이프 OFF 중에도 CSI_FAILSAFE_RETRY_S(30분) 뒤 1회 자동 재시도하고, 화면 팝업으로 알린다.
 * (전원을 끊으면 RTC 메모리는 초기화되고 magic 이 맞지 않으면 카운터 0부터 시작한다.) */
#define CSI_RTC_MAGIC 0x43534931u /* "CSI1" */
RTC_NOINIT_ATTR static uint32_t s_rtc_csi_magic;
RTC_NOINIT_ATTR static uint32_t s_rtc_csi_active;
RTC_NOINIT_ATTR static uint32_t s_rtc_panic_streak; /* v2.0.21: 연속 패닉 횟수 */
static bool s_csi_failsafe = false;
static bool s_failsafe_was_en = false; /* 페일세이프로 끄기 전 설정값 (자동 재시도 복원용) */
static bool s_failsafe_retried = false;

/* ---------- Wi-Fi CSI 하드웨어 ---------- */
static int s_sock = -1;
static struct sockaddr_in s_gw;
static bool s_gw_logged = false;
/* v2.0.4: 패킷 0 보강 — 게이트웨이 ICMP Port Unreachable 을 무시하는 공유기(LG U+ 등)에서는
 * DHCP 가 준 DNS 서버(:53)로 표준 A 쿼리를 보내 "응답 패킷이 우리 STA 로 들어오게" 한다.
 * (CSI 콜백·esp_wifi_set_csi 방식은 그대로, promiscuous 모드도 켜지 않는다 — 트래픽만 상대를 바꿈) */
static struct sockaddr_in s_dns;
static bool s_dns_ok = false;

static bool csi_hw_start(void)
{
    wifi_csi_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.lltf_en = true;
    cfg.htltf_en = true;
    cfg.stbc_htltf2_en = true;
    cfg.ltf_merge_en = true;
    cfg.channel_filter_en = false; /* 부캐리어 독립 유지 (움직임 민감도) */
    cfg.manu_scale = false;
    cfg.shift = 0;
    cfg.dump_ack_en = false;
    /* v2.0.1: ESP-IDF 예제 순서(config → rx_cb → set_csi(true))대로 맞춘다 */
    esp_err_t e = esp_wifi_set_csi_config(&cfg);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi_config 실패: %s", esp_err_to_name(e));
        return false;
    }
    e = esp_wifi_set_csi_rx_cb(csi_rx_cb, NULL);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi_rx_cb 실패: %s", esp_err_to_name(e));
        return false;
    }
    e = esp_wifi_set_csi(true);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_set_csi(true) 실패: %s", esp_err_to_name(e));
        return false;
    }
    s_sc_init = false;
    s_ref_len = 0;
    s_ref_start = 0;
    s_ref_sc = 0;
    s_mis_since_ms = 0;
    s_mis_cnt = 0;
    s_match_cnt = 0;
    s_calib = false;
    s_rtc_csi_magic = CSI_RTC_MAGIC;
    s_rtc_csi_active = 1; /* 다음 부팅이 패닉이면 CSI 를 자동으로 끈다 */
    for (int i = 0; i < CSI_MAX_SC; i++) {
        s_base_sc[i] = 0;
    }
    s_acc_diff = 0;
    s_acc_cnt = 0;
    s_acc_max = 0;
    s_floor = 1.0f;
    s_thr = 2.0f;
    s_sm = 0.0f;
    sd_log("CSI", "CSI 활성화 sens=%d (CSI 콜백 등록 + esp_wifi_set_csi)", (int)s_sens);
    ESP_LOGI(TAG, "Wi-Fi CSI 활성화 (sens=%d)", (int)s_sens);
    return true;
}

static void csi_hw_stop(const char *why)
{
    esp_wifi_set_csi(false);
    s_hw_on = false;
    s_dns_ok = false;
    s_rtc_csi_active = 0;
    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
    }
    s_pps = 0;
    s_score = 0;
    s_active = false;
    s_peak = 0;
    sd_log("CSI", "CSI 비활성화 (%s)", why);
    ESP_LOGI(TAG, "Wi-Fi CSI 비활성화 (%s)", why);
}

static bool ping_open(void)
{
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (nif == NULL) {
        return false;
    }
    esp_netif_ip_info_t info;
    memset(&info, 0, sizeof(info));
    if (esp_netif_get_ip_info(nif, &info) != ESP_OK || info.gw.addr == 0) {
        return false;
    }
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock < 0) {
        return false;
    }
    memset(&s_gw, 0, sizeof(s_gw));
    s_gw.sin_family = AF_INET;
    s_gw.sin_port = htons(55055); /* 닫힌 UDP 포트 → 라우터가 ICMP Port Unreachable로 응답 */
    s_gw.sin_addr.s_addr = info.gw.addr;
    /* v2.0.4: DNS 유도용 목적지 — DHCP 메인 DNS 서버, 없으면 게이트웨이:53 */
    esp_netif_dns_info_t dns;
    memset(&dns, 0, sizeof(dns));
    memset(&s_dns, 0, sizeof(s_dns));
    s_dns.sin_family = AF_INET;
    s_dns.sin_port = htons(53);
    if (esp_netif_get_dns_info(nif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        dns.ip.type == ESP_IPADDR_TYPE_V4 && dns.ip.u_addr.ip4.addr != 0) {
        s_dns.sin_addr.s_addr = dns.ip.u_addr.ip4.addr;
    } else {
        s_dns.sin_addr.s_addr = info.gw.addr;
    }
    s_dns_ok = (s_dns.sin_addr.s_addr != 0);
    return true;
}

static void ping_send(void)
{
    if (s_sock >= 0) {
        const char b = 0;
        (void)sendto(s_sock, &b, 1, 0, (const struct sockaddr *)&s_gw, sizeof(s_gw));
    }
}

/* v2.0.4: DNS 표준 질의(example.com A IN) — 응답 패킷이 STA 로 들어와 CSI 콜백을 부른다 */
static void dns_probe_send(void)
{
    if (s_sock < 0 || !s_dns_ok) {
        return;
    }
    uint8_t q[32];
    int n = 0;
    q[n++] = 0x47;
    q[n++] = 0x4f; /* ID */
    q[n++] = 0x01;
    q[n++] = 0x00; /* RD */
    q[n++] = 0x00;
    q[n++] = 0x01; /* QDCOUNT = 1 */
    for (int i = 0; i < 6; i++) {
        q[n++] = 0; /* AN/NS/AR = 0 */
    }
    static const char qname[] = "\x07" "example" "\x03" "com"; /* 12바이트 + 끝 0 */
    for (size_t i = 0; i < sizeof(qname) - 1; i++) {
        q[n++] = (uint8_t)qname[i];
    }
    q[n++] = 0x00; /* root */
    q[n++] = 0x00;
    q[n++] = 0x01; /* QTYPE A */
    q[n++] = 0x00;
    q[n++] = 0x01; /* QCLASS IN */
    (void)sendto(s_sock, q, n, 0, (const struct sockaddr *)&s_dns, sizeof(s_dns));
    /* 돌아온 DNS 응답은 읽지 않고 버린다 (소켓 수신 버퍼가 차지 않게) */
    uint8_t sink[64];
    while (recvfrom(s_sock, sink, sizeof(sink), MSG_DONTWAIT, NULL, NULL) > 0) {
    }
}

/* ---------- CSI 태스크 (내부 SRAM 스택) ---------- */
static int64_t s_boot_ms = 0; /* csi_motion_init 시각 — CSI 하드웨어 시작 지연 기준 */
static void csi_task(void *arg)
{
    (void)arg;
    int64_t last_tick = esp_timer_get_time() / 1000;
    uint32_t prev_pkts = 0;
    int warm = 0;
    bool hw_on = false;
    bool delay_logged = false;
    int64_t hw_started_ms = 0;
    bool dns_mode = false; /* v2.0.4: 패킷 0 지속 시 DNS 응답 유도로 전환 */
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(CSI_PING_PERIOD_MS));
        const int64_t now_ms = esp_timer_get_time() / 1000;
        /* v2.0.1: 부팅 15초 동안은 CSI 하드웨어를 켜지 않는다 — 웹 UI·OTA·AP 설정 통로 확보 */
        const bool boot_ready = s_boot_ms > 0 && (now_ms - s_boot_ms) >= (int64_t)CSI_BOOT_DELAY_MS;
        if (boot_ready && !delay_logged) {
            delay_logged = true;
            sd_log("CSI", "부팅 %d초 경과 — CSI 하드웨어 시작 허용", (int)(CSI_BOOT_DELAY_MS / 1000));
            ESP_LOGI(TAG, "부팅 %d초 경과 — CSI 시작 허용", (int)(CSI_BOOT_DELAY_MS / 1000));
        }
        /* v2.0.21: CSI 켜진 채 10분 안정 구동 → 연속 패닉 카운터 리셋 */
        if (hw_on && s_rtc_panic_streak > 0 && s_boot_ms > 0 &&
            (now_ms - s_boot_ms) >= (int64_t)CSI_FAILSAFE_STABLE_S * 1000) {
            sd_log("CSI", "안정 구동 %d분 — 연속 패닉 카운터 리셋 (이전 %lu회)",
                   CSI_FAILSAFE_STABLE_S / 60, (unsigned long)s_rtc_panic_streak);
            s_rtc_panic_streak = 0;
        }
        /* v2.0.21: 페일세이프 OFF 30분 뒤 1회 자동 재시도 (원래 켜져 있던 경우만) */
        if (s_csi_failsafe && !s_failsafe_retried && s_failsafe_was_en && s_boot_ms > 0 &&
            (now_ms - s_boot_ms) >= (int64_t)CSI_FAILSAFE_RETRY_S * 1000) {
            s_failsafe_retried = true;
            s_csi_failsafe = false;
            s_en = true;
            sd_log("CSI", "페일세이프 %d분 경과 — CSI 자동 재시도", CSI_FAILSAFE_RETRY_S / 60);
            ESP_LOGW(TAG, "CSI 페일세이프 자동 재시도");
        }
        const bool want = boot_ready && s_en && (wifi_mgr_state() == WIFI_MGR_CONNECTED);
        if (want && !hw_on) {
            if (csi_hw_start()) {
                hw_on = true;
                s_hw_on = true;
                s_hw_reset_pending = true; /* v2.0.21: 빈 방 타이머 리셋 + 워밍업 (sleep_engine 첫 틱) */
                hw_started_ms = now_ms;
                dns_mode = false;
                warm = 0;
                prev_pkts = s_pkts;
                last_tick = now_ms;
                s_gw_logged = false;
            }
        } else if (!want && hw_on) {
            char why[32];
            snprintf(why, sizeof(why), "en=%d wifi=%d", s_en ? 1 : 0, (int)wifi_mgr_state());
            csi_hw_stop(why);
            hw_on = false;
            dns_mode = false;
        }
        if (!hw_on) {
            continue;
        }
        if (s_sock < 0) {
            if (!ping_open() && !s_gw_logged) {
                s_gw_logged = true;
                ESP_LOGW(TAG, "게이트웨이 주소를 못 얻어 CSI 유도 패킷을 보내지 못합니다");
            }
        }
        /* v2.0.4: 하드웨어는 켜졌는데 3초 넘게 패킷이 0이면 게이트웨이 ICMP 무응답으로 보고
         * DNS 질의로 전환한다 (이번 하드웨어 세션 동안 유지). CSI 콜백·설정은 그대로. */
        if (!dns_mode) {
            ping_send();
            if (s_pps == 0 && (now_ms - hw_started_ms) >= 3000) {
                if (s_sock >= 0 && s_dns_ok) {
                    dns_mode = true;
                    sd_log("CSI", "CSI 패킷 0 지속 — 게이트웨이 UDP 55055 무응답으로 보고 DNS 응답 유도로 전환");
                    ESP_LOGW(TAG, "CSI 패킷 0 — DNS 응답 유도로 전환");
                } else if (!s_gw_logged) {
                    s_gw_logged = true;
                    ESP_LOGW(TAG, "CSI 패킷 0 — UDP 소켓/DNS 주소 없음");
                }
            }
        }
        if (dns_mode) {
            dns_probe_send();
        }

        if (now_ms - last_tick < CSI_TICK_MS) {
            continue;
        }
        const int64_t dt = now_ms - last_tick;
        last_tick = now_ms;
        process_tick(dt, &prev_pkts, &warm);
    }
}

/* ---------- 공개 API ---------- */
void csi_motion_init(void)
{
    s_boot_ms = esp_timer_get_time() / 1000;
    config_load();

    /* v2.0.21 페일세이프: 연속 패닉 카운터 — 3회 연속일 때만 CSI OFF, 1~2회는 자동 복구 */
    const esp_reset_reason_t rr = esp_reset_reason();
    const bool rtc_valid = (s_rtc_csi_magic == CSI_RTC_MAGIC);
    const bool crashed_after_csi = rtc_valid && (s_rtc_csi_active != 0) &&
                                   (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT ||
                                    rr == ESP_RST_WDT);
    if (!rtc_valid) {
        s_rtc_panic_streak = 0;
    }
    s_rtc_csi_magic = CSI_RTC_MAGIC;
    s_rtc_csi_active = 0;
    if (crashed_after_csi) {
        if (s_rtc_panic_streak < 100) {
            s_rtc_panic_streak++;
        }
        const char *rr_name = (rr == ESP_RST_PANIC) ? "PANIC" : (rr == ESP_RST_TASK_WDT) ? "TASK_WDT"
                              : (rr == ESP_RST_INT_WDT) ? "INT_WDT" : "WDT";
        if (s_rtc_panic_streak >= CSI_FAILSAFE_PANIC_MAX) {
            s_failsafe_was_en = s_en;
            s_en = false;
            s_csi_failsafe = true;
            sd_log("CSI", "페일세이프: 연속 패닉 %lu회(%s) — CSI 자동 OFF, %d분 뒤 자동 재시도 (웹에서 바로 켤 수도 있음)",
                   (unsigned long)s_rtc_panic_streak, rr_name, CSI_FAILSAFE_RETRY_S / 60);
            ESP_LOGW(TAG, "CSI 페일세이프 — 연속 패닉 %lu회로 이번 부팅은 CSI OFF",
                     (unsigned long)s_rtc_panic_streak);
            ui_show_popup("CSI 꺼짐", "연속 오류로 모션 감지가 꺼졌어요. 30분 뒤 자동 재시도합니다.", 30000);
        } else {
            sd_log("CSI", "직전 리셋 %s — 연속 패닉 %lu/%d회, CSI 자동 복구(켜고 시작)",
                   rr_name, (unsigned long)s_rtc_panic_streak, CSI_FAILSAFE_PANIC_MAX);
            ESP_LOGW(TAG, "직전 패닉 %lu/%d회 — CSI 자동 복구",
                     (unsigned long)s_rtc_panic_streak, CSI_FAILSAFE_PANIC_MAX);
        }
    } else if (rr != ESP_RST_PANIC && rr != ESP_RST_INT_WDT && rr != ESP_RST_TASK_WDT && rr != ESP_RST_WDT) {
        s_rtc_panic_streak = 0; /* 정상 재부팅·전원 인가 — 연속 패닉 아님 */
    }
    csi_timeline_reset(&s_tl_state);
    memset(&s_report, 0, sizeof(s_report));
    csi_welcome_reset(&s_home, (timesync_valid()) ? (int64_t)time(NULL) : 0);
    csi_quiet_reset(&s_quiet); /* v2.0.14: 부팅 초기화 — 조용 타이머 상태 구조체 */
    away_alert_reset((timesync_valid()) ? (int64_t)time(NULL) : 0); /* v2.0.15: 외출 침입 알림 빈 방·후보 초기화 */
    week_load_from_sd();
    /* v2.0.2: PSRAM 스택 — 내부 SRAM 8,192B 확보.
     *  - csi_task 는 모션·수면 판정, SD 로그(sd_log)·수면 CSV 읽기/쓰기, UDP 유도 패킷, CSI 하드웨어 on/off 만 한다.
     *    NVS 저장(csi_en·csi_sens·v2opt)은 웹 핸들러(httpd)가 부르는 csi_motion_set_enabled/sens/opt() 에서만
     *    일어나고 이 태스크 안에서는 NVS·SPI 플래시 연산을 하지 않는다.
     *    (SD 카드 FATFS 쓰기는 SDMMC 드라이버가 내부 DMA 버퍼로 처리하고 SPI 플래시 캐시를 건드리지 않는다)
     *  - ESP-IDF 에서 PSRAM 스택 태스크가 NVS/OTA 같은 SPI 플래시 연산을 부르면 캐시 정지 assert 로 죽으므로
     *    이 태스크 안에는 앞으로도 NVS·OTA·플래시 파일시스템 호출을 넣지 않는다.
     *  - PSRAM 할당 실패 시 내부 SRAM 스택으로 폴백한다. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(csi_task, "csi", 8192, NULL, 4, NULL, tskNO_AFFINITY,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(csi_task, "csi", 8192, NULL, 4, NULL);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "CSI 태스크 생성 실패");
    } else {
        ESP_LOGI(TAG, "CSI 모션 태스크 시작 (en=%d sens=%d opt=0x%lx) — PSRAM 스택, CSI 하드웨어는 부팅 %d초 뒤 시작",
                 s_en ? 1 : 0, (int)s_sens, (unsigned long)s_opt, (int)(CSI_BOOT_DELAY_MS / 1000));
    }
}

void csi_motion_get(csi_motion_info_t *out)
{
    if (out == NULL) {
        return;
    }
    out->en = s_en;
    out->sens = s_sens;
    out->active = s_active;
    out->score = s_score;
    out->peak = s_peak;
    out->pps = s_pps;
    out->pkts = s_pkts;
    out->base = s_floor;
    out->thr = s_thr;
    out->state = s_state;
    out->hw_on = s_hw_on;
    out->failsafe = s_csi_failsafe;
}

void csi_motion_peek(int *score, bool *active)
{
    if (score) {
        *score = s_score;
    }
    if (active) {
        *active = s_active;
    }
}

bool csi_motion_set_enabled(bool en)
{
    s_en = en;
    if (en) {
        s_csi_failsafe = false; /* 사용자가 웹에서 켰으면 페일세이프 해제 */
        s_rtc_panic_streak = 0; /* v2.0.21: 수동 ON 은 연속 패닉 카운터도 리셋 */
    } else {
        s_failsafe_was_en = false; /* v2.0.21: 수동 OFF 면 페일세이프 자동 재시도 취소 */
    }
    const bool ok = nvs_save_u8(NVS_KEY_CSI_EN, en ? 1 : 0);
    sd_log("CSI", "모션 감지 %s", en ? "ON" : "OFF");
    return ok;
}

bool csi_motion_set_sens(int sens)
{
    if (sens < 10) {
        sens = 10;
    }
    if (sens > 100) {
        sens = 100;
    }
    s_sens = sens;
    const bool ok = nvs_save_u8(NVS_KEY_CSI_SENS, (uint8_t)sens);
    sd_log("CSI", "민감도 %d 저장", sens);
    return ok;
}

csi_opts_t csi_motion_get_opts(void)
{
    csi_opts_t o;
    o.mood = false; /* v2.0.11: 야간 화장실 케어 무드등 제거 — API JSON 호환용 필드는 항상 false */
    o.home = (s_opt & V2OPT_HOME) != 0;
    o.wake_boost = (s_opt & V2OPT_WAKE_BOOST) != 0;
    o.show_summary = (s_opt & V2OPT_SHOW_SUMMARY) != 0;
    o.brief_wake = (s_opt & V2OPT_BRIEF_WAKE) != 0;
    return o;
}

static const char *opt_name(unsigned bit)
{
    switch (bit) {
    case V2OPT_MOOD:
        return "mood";
    case V2OPT_HOME:
        return "home";
    case V2OPT_WAKE_BOOST:
        return "wake_boost";
    case V2OPT_SHOW_SUMMARY:
        return "show_summary";
    case V2OPT_BRIEF_WAKE:
        return "brief_wake";
    default:
        return "opt";
    }
}

bool csi_motion_set_opt(unsigned bit, bool on)
{
    if (bit == V2OPT_MOOD) {
        on = false; /* v2.0.11: 무드등 제거 — 기존 NVS bit0 나 웹의 mood:true 를 받아도 항상 꺼짐 유지 */
    }
    if (on) {
        s_opt |= bit;
    } else {
        s_opt &= ~bit;
    }
    const bool ok = nvs_save_u32(NVS_KEY_V2OPT, s_opt);
    sd_log("CSI", "옵션 %s=%s", opt_name(bit), on ? "ON" : "OFF");
    return ok;
}

void csi_motion_timeline(uint8_t out[288])
{
    if (out == NULL) {
        return;
    }
    memcpy(out, s_tl_state.tl, 288);
    if (s_tl_state.slot_idx >= 0 && s_tl_state.slot_idx < 288) {
        out[s_tl_state.slot_idx] = csi_timeline_live(&s_tl_state); /* v2.0.14: 진행 중인 슬롯도 1초 창 최댓값 반영 */
    }
}

void csi_motion_sleep_report(sleep_report_t *out)
{
    if (out == NULL) {
        return;
    }
    if (s_state == 1 && timesync_valid()) {
        build_live_report(out, (int64_t)time(NULL));
        return;
    }
    *out = s_report;
}

int csi_motion_week(sleep_day_t *out, int max)
{
    if (out == NULL || max <= 0) {
        return 0;
    }
    int n = 0;
    const int start = (s_week_n > max) ? (s_week_n - max) : 0;
    for (int i = start; i < s_week_n && n < max; i++) {
        out[n++] = s_week[i];
    }
    return n;
}

void csi_motion_sleep_clear(void)
{
    sd_sleep_csv_clear_all();
    s_week_n = 0;
    memset(&s_report, 0, sizeof(s_report));
    sd_log("SLEEP", "수면 기록 초기화 (CSV 삭제 + 메모리 비움)");
    ESP_LOGI(TAG, "수면 기록 초기화");
}

bool csi_motion_sleeping(void)
{
    return s_state == 1;
}

/* v2.0.20: 자동 기상 지정 시각(KST 분) 조회/설정 — 웹 설정, NVS 저장, 06:00~11:00 범위 */
int csi_motion_wake_min_get(void)
{
    return s_wake_min;
}

bool csi_motion_wake_min_set(int mins)
{
    if (mins < WAKE_AUTO_MIN_MIN) {
        mins = WAKE_AUTO_MIN_MIN;
    }
    if (mins > WAKE_AUTO_MAX_MIN) {
        mins = WAKE_AUTO_MAX_MIN;
    }
    s_wake_min = mins;
    const bool ok = nvs_save_u32(NVS_KEY_WAKE_MIN, (uint32_t)mins);
    sd_log("SLEEP", "자동 기상 시각 %02d:%02d 저장", mins / 60, mins % 60);
    return ok;
}

/* 지금이 아침 기상 시간(06:00~12:00 KST)인지 — ui.c 수면 밝기 잠금 해제(조작 부스트) 판단용 */
bool csi_motion_morning_hours(void)
{
    if (!timesync_valid()) {
        return false;
    }
    struct tm kt;
    memset(&kt, 0, sizeof(kt));
    timesync_kst_tm(&kt);
    return csi_is_wake_hour(kt.tm_hour) != 0;
}

/* v2.0.11: 수동 수면 해제(기상 처리) — 웹 [수면 해제 (기상 처리)] 버튼(POST /api/cfg {"action":"wake"}).
 *  수면 중(s_state == 1)이고 시각이 유효하면 지금 시각으로 즉시 finalize_report_at_wake() 를 불러
 *  수면 CSV 저장·밝기 복귀(ui_set_sleeping(false))·잠꼬대 녹음 정지(sleep_rec_on_wake)를 수행하고 true.
 *  수면 중이 아니면 아무것도 하지 않고 false. */
bool csi_motion_wake_manual(void)
{
    if (s_state != 1 || !timesync_valid()) {
        return false;
    }
    const int64_t now = (int64_t)time(NULL);
    const int64_t wake_at = (s_wake_run.run_start > 0 && s_wake_run.run_start <= now) ? s_wake_run.run_start : now;
    s_state = 0; /* csi 태스크가 같은 순간 기상 처리에 다시 들어가지 않게 먼저 깨어 있음으로 */
    s_last_wake_epoch = now;
    finalize_report_at_wake(now, wake_at);
    csi_quiet_reset(&s_quiet);
    memset(&s_wake_run, 0, sizeof(s_wake_run));
    csi_welcome_reset(&s_home, now);
    away_alert_reset(now); /* v2.0.15 */
    s_toss_cnt = 0;
    s_awake_cnt = 0;
    memset(s_awake_times, 0, sizeof(s_awake_times));
    sd_log("SLEEP", "수면 해제(기상 처리) — 웹 버튼");
    ESP_LOGI(TAG, "수동 수면 해제(기상 처리)");
    return true;
}
