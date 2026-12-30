/* v2.0.7 — 잠꼬대 자동 녹음 (잠듬 감지 → 소리 감지 클립 WAV → SD 하루치 보관)
 *  - v2.0.11: 오감지 차단 — ES7210 마이크를 연 직후 0.5초(25조각) 팝 노이즈 프레임은 링버퍼에도 넣지 않고 폐기하고,
 *             문턱 이상이 0.2초(10조각) 연속으로 들어왔을 때만 클립을 시작한다(sleep_rec_loud_sustained · sleep_rec_discard_chunk).
 *  - v2.0.12: 뒤 6초 조용하면 마감(SLEEP_REC_POST_SEC 6)으로 잠깐 끊긴 잠꼬대를 한 클립으로 병합,
 *             클립 시작 뒤 문턱 이상(loud) 조각 누적이 1.0초(50조각, SLEEP_REC_MIN_LOUD_CHUNKS) 미만이면
 *             마감 때 파일을 지우고 "짧은 잡음 버림" 로그를 남긴다(sleep_rec_keep_clip).
 *
 *  - csi_motion enter_sleep() → sleep_rec_on_sleep() : 무장 + 오래된 날짜 폴더 정리 요청
 *    finalize_report_at_wake() → sleep_rec_on_wake() : 진행 중 클립을 정상 마감(헤더 크기 기록)하고 정지
 *  - 마이크: 보드 내장 ES7210 (bsp_audio_codec_microphone_init, v0.4.x 아리 시절 검증값 16kHz 16bit mono · 33dB)
 *    스피커(ES8311)와 같은 I2S 를 반이중으로 쓰므로 brief_player_bus_lock() 안에서만 열고,
 *    스피커 작업이 대기 중(brief_player_bus_wanted)이면 마이크를 닫고 클립을 정상 마감한 뒤 양보한다.
 *  - 버퍼: 앞 2초 프리롤 링(64,000B) + 20ms 조각(640B) 모두 PSRAM. 녹음 태스크 스택도 PSRAM 우선.
 *  - 클립: /sdcard/sleep_rec/YYYY-MM-DD/HHMMSS.wav — 먼저 44B 헤더 자리를 쓰고, 마감 때 data 크기로 다시 쓴다.
 *    문턱(절대값 평균) 이상이면 시작 → 6초 연속 조용하면 마감 → 최대 60초 → 1초 미만 또는 문턱 이상 1초(50조각) 미만은 삭제.
 *  - 보관: 하루치만 — 부팅 후 날짜 유효 시 1회, 새 잠듬 시작 때 오늘(KST)이 아닌 날짜 폴더를 모두 지운다.
 *    날짜 폴더당 클립은 최대 200개(상한 도달 시 새 클립을 시작하지 않는다).
 */
#include "sleep_rec.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "bsp/esp-bsp.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_config.h"
#include "brief_player.h"
#include "csi_motion.h"
#include "sd_store.h"
#include "timesync.h"

static const char *TAG = "sleeprec";

#define PREROLL_FRAMES (SLEEP_REC_RATE * SLEEP_REC_PREROLL_SEC)
#define POST_FRAMES    (SLEEP_REC_RATE * SLEEP_REC_POST_SEC)
#define MAX_FRAMES     (SLEEP_REC_RATE * SLEEP_REC_MAX_SEC)
#define MIN_FRAMES     (SLEEP_REC_RATE * SLEEP_REC_MIN_SEC)
#define EPOCH_VALID_MIN 1704067200LL /* 2024-01-01 UTC — 이보다 작으면 시각 미동기화 */

/* ---------- 상태 ---------- */
static volatile bool s_en = true;
static volatile int s_sens = SLEEP_REC_SENS_DEFAULT;
static volatile bool s_armed = false;
static volatile bool s_recording = false;
static volatile bool s_mic_open = false;
static volatile bool s_mic_err = false;
static volatile int s_clips_today = 0;
static volatile bool s_cleanup_req = false;
static volatile bool s_stop_req = false;
static bool s_inited = false;
static int s_loud_run = 0;     /* v2.0.11: IDLE 에서 문턱 이상이 연속으로 들어온 조각 수 */
static int s_warmup_chunks = 0; /* v2.0.11: 마이크를 연 직후 버릴 남은 팝 노이즈 조각 수 */

/* ---------- 큰 버퍼 (PSRAM, 녹음 태스크 시작 때 할당) ---------- */
static int16_t *s_ring = NULL;  /* 앞 2초 프리롤 링 (32,000프레임 = 64,000B) */
static int16_t *s_chunk = NULL; /* 20ms 조각 (320프레임 = 640B) */
static int s_ring_pos = 0;      /* 다음에 쓸 링 인덱스 */
static int s_ring_fill = 0;     /* 링에 들어 있는 유효 프레임 (최대 PREROLL_FRAMES) */

static esp_codec_dev_handle_t s_mic = NULL;

/* ---------- 현재 클립 ---------- */
static FILE *s_fp = NULL;
static char s_clip_rel[32] = ""; /* "YYYY-MM-DD/HHMMSS.wav" */
static char s_clip_path[112] = "";
static int s_clip_written = 0; /* 파일에 쓴 PCM 프레임 수 */
static int s_clip_loud_chunks = 0; /* v2.0.12: 클립 시작 뒤 문턱 이상(loud) 조각 누적 */
static sleep_rec_sm_t s_sm;

/* 시작 실패 백오프(열기 실패·상한 도달 때 20ms 마다 재시도하지 않게) */
static int64_t s_start_fail_ms = 0;
static int64_t s_cap_log_ms = 0;

static void *big_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

/* ---------- NVS 도우미 (httpd·초기화에서만 호출 — 녹음 태스크는 NVS 를 만지지 않는다) ---------- */
static void nvs_get_u8_def(const char *key, uint8_t def, uint8_t *out)
{
    uint8_t v = def;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, key, &v) != ESP_OK) {
            v = def;
        }
        nvs_close(h);
    }
    *out = v;
}

static bool nvs_set_u8_commit(const char *key, uint8_t v)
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

static int clamp_sens(int sens)
{
    if (sens < SLEEP_REC_SENS_MIN) {
        sens = SLEEP_REC_SENS_MIN;
    }
    if (sens > SLEEP_REC_SENS_MAX) {
        sens = SLEEP_REC_SENS_MAX;
    }
    return sens;
}

/* ================================================================ 순수 함수 (호스트 단위 시험용) */

/* 민감도 10~100 → 문턱 진폭(절대값 평균). 실측: 조용한 집 방 유휴 RMS 17(평균 ~15), 2~3m 말소리 RMS 170+.
 *  v0.4.x 아리 시절 ES7210 33dB 게인 기준 — 기본 sens 70 ≈ 430(평균), 낮게(10) ≈ 1090, 높게(100) ≈ 100. */
int sleep_rec_thr_for_sens(int sens)
{
    sens = clamp_sens(sens);
    const int thr = 1200 - 11 * sens;
    return (thr < 100) ? 100 : thr;
}

/* 20ms 조각 에너지 — 절대값 평균 (0~32767, 정수만) */
int sleep_rec_abs_avg(const int16_t *pcm, int samples)
{
    if (pcm == NULL || samples <= 0) {
        return 0;
    }
    int64_t sum = 0;
    for (int i = 0; i < samples; i++) {
        int32_t v = pcm[i];
        if (v < 0) {
            v = -v;
        }
        sum += v;
    }
    return (int)(sum / samples);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

/* 44바이트 PCM WAV 헤더 — 16kHz · 16-bit · mono (block align 2, byte rate 32,000) */
void sleep_rec_wav_header(uint8_t hdr[44], uint32_t pcm_bytes)
{
    if (hdr == NULL) {
        return;
    }
    memcpy(hdr, "RIFF", 4);
    wr_le32(hdr + 4, 36u + pcm_bytes);
    memcpy(hdr + 8, "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    wr_le32(hdr + 16, 16);
    wr_le16(hdr + 20, 1);  /* PCM */
    wr_le16(hdr + 22, 1);  /* mono */
    wr_le32(hdr + 24, SLEEP_REC_RATE);
    wr_le32(hdr + 28, SLEEP_REC_RATE * 2u); /* byte rate = rate × block align */
    wr_le16(hdr + 32, 2);                   /* block align = 16bit × 1ch */
    wr_le16(hdr + 34, 16);                  /* bits per sample */
    memcpy(hdr + 36, "data", 4);
    wr_le32(hdr + 40, pcm_bytes);
}

static bool all_digits(const char *s, int n)
{
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
    }
    return true;
}

static int two_digits(const char *s)
{
    return (s[0] - '0') * 10 + (s[1] - '0');
}

/* "YYYY-MM-DD" 날짜 폴더 형식 (월 01~12, 일 01~31) */
bool sleep_rec_date_ok(const char *date)
{
    if (date == NULL || strlen(date) != 10) {
        return false;
    }
    if (date[4] != '-' || date[7] != '-') {
        return false;
    }
    if (!all_digits(date, 4) || !all_digits(date + 5, 2) || !all_digits(date + 8, 2)) {
        return false;
    }
    const int m = two_digits(date + 5);
    const int d = two_digits(date + 8);
    return m >= 1 && m <= 12 && d >= 1 && d <= 31;
}

/* 경로 검증 — 정확히 "YYYY-MM-DD/HHMMSS.wav" 21자만 허용.
 *  숫자·하이픈·한 개의 '/'·".wav" 외 문자 불가 → "..", 추가 '/', 백슬래시, 공백, 한글 모두 차단. */
bool sleep_rec_rel_path_ok(const char *rel)
{
    if (rel == NULL || strlen(rel) != 21) {
        return false;
    }
    if (rel[10] != '/' || rel[17] != '.') {
        return false;
    }
    /* 앞 10자는 날짜 "YYYY-MM-DD" (sleep_rec_date_ok 는 10자 전용이라 여기서 직접 검사) */
    if (rel[4] != '-' || rel[7] != '-' || !all_digits(rel, 4) || !all_digits(rel + 5, 2) || !all_digits(rel + 8, 2)) {
        return false;
    }
    const int mon = two_digits(rel + 5);
    const int day = two_digits(rel + 8);
    if (mon < 1 || mon > 12 || day < 1 || day > 31) {
        return false;
    }
    /* 날짜 뒤: rel[10]='/' rel[11..16]=HHMMSS rel[17..20]=".wav" */
    if (!all_digits(rel + 11, 6)) {
        return false;
    }
    if (strncmp(rel + 17, ".wav", 4) != 0) {
        return false;
    }
    const int hh = two_digits(rel + 11);
    const int mm = two_digits(rel + 13);
    const int ss = two_digits(rel + 15);
    return hh <= 23 && mm <= 59 && ss <= 59;
}

/* 날짜 문자열 → 일수 (days-from-civil, 순수 함수) */
static int64_t date_to_days(const char *d)
{
    int y = (d[0] - '0') * 1000 + (d[1] - '0') * 100 + (d[2] - '0') * 10 + (d[3] - '0');
    const int m = two_digits(d + 5);
    const int day = two_digits(d + 8);
    y -= (m <= 2) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2u) / 5u + (unsigned)day - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097 + (int64_t)doe;
}

/* v2.0.20: 날짜 폴더 정리 대상인지 — 최근 SLEEP_REC_KEEP_DAYS일(오늘·어제·그제) 이전만 true.
 *  미래 날짜·형식이 아닌 항목·keep_date 비정상이면 건드리지 않는다(false). */
bool sleep_rec_old_date_folder(const char *name, const char *keep_date)
{
    if (!sleep_rec_date_ok(name)) {
        return false;
    }
    if (!sleep_rec_date_ok(keep_date)) {
        return false;
    }
    return (date_to_days(keep_date) - date_to_days(name)) >= SLEEP_REC_KEEP_DAYS;
}

/* 프리롤/마감 상태머신 (순수 함수).
 *  - IDLE 에서 loud → 클립 시작(START), clip_frames = preroll_frames(방금 조각까지 포함한 프리롤 길이)
 *  - REC 에서 frames 누적, loud 면 quiet_frames=0 아니면 += frames
 *  - clip_frames >= max_frames → STOP_MAX, quiet_frames >= post_frames → STOP (clip_frames < min_frames 면 STOP_SHORT)
 *  반환값: SLEEP_REC_EV_* */
int sleep_rec_sm_step(sleep_rec_sm_t *sm, bool loud, int frames, int preroll_frames, int post_frames, int max_frames,
                      int min_frames)
{
    if (sm == NULL) {
        return SLEEP_REC_EV_NONE;
    }
    if (frames < 0) {
        frames = 0;
    }
    if (sm->state != SLEEP_REC_SM_REC) {
        sm->state = SLEEP_REC_SM_IDLE;
        sm->clip_frames = 0;
        sm->quiet_frames = 0;
        if (!loud) {
            return SLEEP_REC_EV_NONE;
        }
        sm->state = SLEEP_REC_SM_REC;
        sm->clip_frames = (preroll_frames > 0) ? preroll_frames : 0;
        sm->quiet_frames = 0;
        return SLEEP_REC_EV_START;
    }
    sm->clip_frames += frames;
    if (loud) {
        sm->quiet_frames = 0;
    } else {
        sm->quiet_frames += frames;
    }
    if (sm->clip_frames >= max_frames) {
        const int total = sm->clip_frames;
        sm->state = SLEEP_REC_SM_IDLE;
        sm->clip_frames = 0;
        sm->quiet_frames = 0;
        return (total < min_frames) ? SLEEP_REC_EV_STOP_SHORT : SLEEP_REC_EV_STOP_MAX;
    }
    if (sm->quiet_frames >= post_frames) {
        const int total = sm->clip_frames;
        sm->state = SLEEP_REC_SM_IDLE;
        sm->clip_frames = 0;
        sm->quiet_frames = 0;
        return (total < min_frames) ? SLEEP_REC_EV_STOP_SHORT : SLEEP_REC_EV_STOP;
    }
    return SLEEP_REC_EV_NONE;
}

/* v2.0.11: 문턱 이상 조각이 need 조각 연속으로 들어왔을 때만 true (순수 함수).
 *  loud 가 false 이면 연속 카운터를 0으로 되돌린다. need=10 → 20ms×10 = 0.2초. */
bool sleep_rec_loud_sustained(int *run, bool loud, int need)
{
    if (run == NULL || need <= 0) {
        return false;
    }
    if (!loud) {
        *run = 0;
        return false;
    }
    if (*run < need) {
        (*run)++;
    }
    return *run >= need;
}

/* v2.0.11: 마이크 열기 직후 초기 조각(remain)을 버릴지 판단 (순수 함수).
 *  남은 폐기 조각이 있으면 하나 줄이고 true(이 조각은 링버퍼에도 넣지 않고 버림). */
bool sleep_rec_discard_chunk(int *remain)
{
    if (remain == NULL || *remain <= 0) {
        return false;
    }
    (*remain)--;
    return true;
}

/* v2.0.12: 마감한 클립을 저장할지 판단 (순수 함수).
 *  전체 프레임이 min_frames 이상이고, 문턱 이상(loud) 조각 누적이 min_loud_chunks 이상일 때만 true.
 *  50조각 × 20ms = 1.0초 — 49조각(0.98초)은 버리고 50조각(1.0초)부터 저장한다. */
bool sleep_rec_keep_clip(int frames, int min_frames, int loud_chunks, int min_loud_chunks)
{
    if (frames < min_frames) {
        return false;
    }
    if (min_loud_chunks <= 0) {
        return true;
    }
    return loud_chunks >= min_loud_chunks;
}

/* v2.0.12: 잠꼬대 파일 쿼리 값의 %2F/%2f 만 '/' 로 제자리 URL 디코딩 (순수 함수).
 *  - "YYYY-MM-DD%2FHHMMSS.wav" → "YYYY-MM-DD/HHMMSS.wav" (소문자 %2f 도 허용)
 *  - 그 밖의 %XX(%2e · %25 · %5c 등)나 잘못된 % 는 거부(false) — '..' 경로 탈출·이중 슬래시 차단.
 *  - 출력은 입력보다 길어지지 않으므로 제자리(in-place) 변환이 안전하다. */
bool sleep_rec_decode_rel(char *rel)
{
    if (rel == NULL) {
        return false;
    }
    const size_t n = strlen(rel);
    size_t r = 0;
    size_t w = 0;
    while (r < n) {
        if (rel[r] == '%') {
            if (r + 2 < n && rel[r + 1] == '2' && (rel[r + 2] == 'F' || rel[r + 2] == 'f')) {
                rel[w++] = '/';
                r += 3;
                continue;
            }
            return false; /* 허용하지 않은 인코딩 — 경로 검증 전에 거부 */
        }
        rel[w++] = rel[r++];
    }
    rel[w] = '\0';
    return true;
}

/* ================================================================ 녹음 (SD·마이크) */

static void epoch_kst(int64_t epoch, struct tm *t)
{
    const time_t k = (time_t)(epoch + 9 * 3600);
    gmtime_r(&k, t);
}

static void today_kst(char *out, size_t len)
{
    out[0] = '\0';
    if (!timesync_valid()) {
        return;
    }
    struct tm t;
    memset(&t, 0, sizeof(t));
    timesync_kst_tm(&t);
    snprintf(out, len, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

static bool mic_open(void)
{
    if (s_mic == NULL) {
        s_mic = bsp_audio_codec_microphone_init();
        if (s_mic == NULL) {
            return false;
        }
    }
    esp_codec_dev_sample_info_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.bits_per_sample = 16;
    fs.channel = 1;
    fs.channel_mask = 0;
    fs.sample_rate = SLEEP_REC_RATE;
    fs.mclk_multiple = 0;
    if (esp_codec_dev_open(s_mic, &fs) != ESP_CODEC_DEV_OK) {
        return false;
    }
    (void)esp_codec_dev_set_in_gain(s_mic, SLEEP_REC_GAIN_DB);
    s_mic_open = true;
    return true;
}

static void mic_close(void)
{
    if (s_mic != NULL) {
        (void)esp_codec_dev_close(s_mic);
    }
    s_mic_open = false;
}

bool sleep_rec_mic_open(void)
{
    return s_mic_open;
}

/* 진행 중 클립 마감 — 헤더의 RIFF/data 크기를 실제 길이로 다시 쓰고 닫는다. discard=true 면 파일 삭제.
 *  v2.0.12: 전체 길이가 MIN_FRAMES 이상이고 문턱 이상(loud) 조각 누적이 SLEEP_REC_MIN_LOUD_CHUNKS(50조각 = 1.0초)
 *  이상일 때만 저장한다. 미만이면 파일을 지우고 "짧은 잡음 버림" 로그를 남긴다. */
static void finish_clip(bool discard)
{
    const int frames = s_clip_written;
    const int loud_chunks = s_clip_loud_chunks;
    bool saved = false;
    if (s_fp != NULL) {
        if (!discard && frames >= MIN_FRAMES &&
            sleep_rec_keep_clip(frames, MIN_FRAMES, loud_chunks, SLEEP_REC_MIN_LOUD_CHUNKS)) {
            uint8_t hdr[44];
            sleep_rec_wav_header(hdr, (uint32_t)frames * 2u);
            if (fseek(s_fp, 0, SEEK_SET) == 0) {
                if (fwrite(hdr, 1, 44, s_fp) == 44) {
                    saved = true;
                }
            }
        }
        fclose(s_fp);
        s_fp = NULL;
    }
    if (saved) {
        s_clips_today++;
        sd_log("SLEEP", "잠꼬대 클립 저장 %s (%d.%d초 · loud %d조각 · %uB)", s_clip_rel, frames / SLEEP_REC_RATE,
               (frames % SLEEP_REC_RATE) * 10 / SLEEP_REC_RATE, loud_chunks, (unsigned)(frames * 2 + 44));
    } else if (s_clip_path[0] != '\0') {
        remove(s_clip_path);
        if (!discard && frames >= MIN_FRAMES) {
            sd_log("SLEEP", "짧은 잡음 버림 %s (%d조각 < %d조각 · %d프레임)", s_clip_rel, loud_chunks,
                   SLEEP_REC_MIN_LOUD_CHUNKS, frames);
        } else {
            sd_log("SLEEP", "잠꼬대 클립 버림 %s (%d프레임 — 1초 미만)", s_clip_rel, frames);
        }
    }
    s_recording = false;
    s_loud_run = 0;
    s_sm.state = SLEEP_REC_SM_IDLE;
    s_sm.clip_frames = 0;
    s_sm.quiet_frames = 0;
    s_clip_rel[0] = '\0';
    s_clip_path[0] = '\0';
    s_clip_written = 0;
    s_clip_loud_chunks = 0;
}

/* 클립 파일 열기 + 44B 헤더 자리 + 프리롤 링(가장 오래된 것부터 = 방금 들린 조각 포함) 기록 */
static bool start_clip(int64_t now_epoch)
{
    const int64_t now_ms = esp_timer_get_time() / 1000;
    if (s_start_fail_ms != 0 && (now_ms - s_start_fail_ms) < 2000) {
        return false; /* 방금 실패 — 2초 뒤에 다시 시도 */
    }
    if (s_cap_log_ms != 0 && (now_ms - s_cap_log_ms) < 60000) {
        return false; /* 상한 도달 — 1분에 한 번만 다시 확인 */
    }
    if (now_epoch < EPOCH_VALID_MIN) {
        return false;
    }
    struct tm kt;
    epoch_kst(now_epoch, &kt);
    char date[12];
    snprintf(date, sizeof(date), "%04d-%02d-%02d", kt.tm_year + 1900, kt.tm_mon + 1, kt.tm_mday);
    const int count = sd_sleep_rec_count_day(date);
    if (count >= SLEEP_REC_MAX_FILES) {
        s_cap_log_ms = now_ms;
        sd_log("SLEEP", "잠꼬대 녹음 상한 %d개 도달(%s) — 새 클립을 저장하지 않습니다", SLEEP_REC_MAX_FILES, date);
        s_clips_today = count;
        return false;
    }
    if (!sd_sleep_rec_ensure_day(date)) {
        s_start_fail_ms = now_ms;
        sd_log("SLEEP", "잠꼬대 녹음 폴더를 만들지 못했습니다 (%s, sd=%s)", date, sd_store_ready() ? "ok" : "없음");
        return false;
    }
    char rel[40] = "";
    char path[112] = "";
    bool have_name = false;
    for (int bump = 0; bump < 10 && !have_name; bump++) {
        const int sec = kt.tm_hour * 3600 + kt.tm_min * 60 + kt.tm_sec + bump;
        if (sec >= 24 * 3600) {
            break;
        }
        snprintf(rel, sizeof(rel), "%s/%02d%02d%02d.wav", date, sec / 3600, (sec % 3600) / 60, sec % 60);
        if (!sleep_rec_rel_path_ok(rel) || !sd_sleep_rec_path(rel, path, sizeof(path))) {
            continue;
        }
        if (sd_path_exists(path)) {
            continue; /* 같은 초에 이미 클립이 있으면 다음 초 이름 */
        }
        have_name = true;
    }
    if (!have_name) {
        s_start_fail_ms = now_ms;
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        s_start_fail_ms = now_ms;
        sd_log("SLEEP", "잠꼬대 클립 파일 열기 실패: %s", path);
        return false;
    }
    uint8_t hdr[44];
    sleep_rec_wav_header(hdr, 0); /* 자리만 잡아 두고 마감 때 실제 크기로 다시 쓴다 */
    if (fwrite(hdr, 1, 44, fp) != 44) {
        fclose(fp);
        remove(path);
        s_start_fail_ms = now_ms;
        return false;
    }
    int written = 0;
    if (s_ring != NULL && s_ring_fill > 0) {
        const int start = (s_ring_pos - s_ring_fill + PREROLL_FRAMES) % PREROLL_FRAMES;
        const int first = (s_ring_fill <= PREROLL_FRAMES - start) ? s_ring_fill : (PREROLL_FRAMES - start);
        if (first > 0 && fwrite(&s_ring[start], sizeof(int16_t), (size_t)first, fp) == (size_t)first) {
            written += first;
        }
        const int second = s_ring_fill - first;
        if (second > 0 && fwrite(&s_ring[0], sizeof(int16_t), (size_t)second, fp) == (size_t)second) {
            written += second;
        }
        if (written != s_ring_fill) {
            fclose(fp);
            remove(path);
            s_start_fail_ms = now_ms;
            sd_log("SLEEP", "잠꼬대 프리롤 쓰기 실패 — 클립 시작 취소");
            return false;
        }
    }
    s_fp = fp;
    snprintf(s_clip_rel, sizeof(s_clip_rel), "%s", rel);
    snprintf(s_clip_path, sizeof(s_clip_path), "%s", path);
    s_clip_written = written;
    s_clip_loud_chunks = 0;
    s_recording = true;
    sd_log("SLEEP", "잠꼬대 클립 시작 %s (프리롤 %.1f초 · 문턱 %d)", rel, (double)written / (double)SLEEP_REC_RATE,
           sleep_rec_thr_for_sens(s_sens));
    return true;
}

/* 20ms 조각 하나 처리 — 링 갱신 → 상태머신 → (시작 | 파일에 추가 | 마감) */
static void process_chunk(int avg, int frames)
{
    const int thr = sleep_rec_thr_for_sens(s_sens);
    const bool loud = (avg >= thr);
    const bool was_rec = (s_sm.state == SLEEP_REC_SM_REC);
    /* v2.0.11: 잠듦 감지 뒤 클립 시작은 문턱 이상이 0.2초(10조각) 연속일 때만 — 짧은 기침·뒤척임 소리로 녹음이 시작되지 않는다 */
    const bool start_loud = was_rec ? loud : sleep_rec_loud_sustained(&s_loud_run, loud, SLEEP_REC_LOUD_CHUNKS);

    if (s_ring != NULL) {
        for (int i = 0; i < frames; i++) {
            s_ring[s_ring_pos] = s_chunk[i];
            s_ring_pos++;
            if (s_ring_pos >= PREROLL_FRAMES) {
                s_ring_pos = 0;
            }
        }
        s_ring_fill += frames;
        if (s_ring_fill > PREROLL_FRAMES) {
            s_ring_fill = PREROLL_FRAMES;
        }
    }

    const int ev = sleep_rec_sm_step(&s_sm, start_loud, frames, s_ring_fill, POST_FRAMES, MAX_FRAMES, MIN_FRAMES);

    if (!was_rec) {
        if (ev == SLEEP_REC_EV_START) {
            const int64_t now = timesync_valid() ? (int64_t)time(NULL) : 0;
            s_loud_run = 0; /* 다음 클립도 다시 0.2초 연속부터 */
            if (now > 0 && start_clip(now)) {
                /* start_clip 이 링(프리롤 + 방금 조각)을 파일에 썼다 — s_clip_written == s_sm.clip_frames */
                s_clip_loud_chunks = loud ? 1 : 0; /* v2.0.12: 시작을 확정한 방금 조각부터 loud 누적 */
            } else {
                s_sm.state = SLEEP_REC_SM_IDLE; /* 파일 못 열면 다음 조각부터 다시 */
                s_sm.clip_frames = 0;
                s_sm.quiet_frames = 0;
                s_clip_loud_chunks = 0;
            }
        }
        return;
    }

    /* 이미 기록 중 — 이 조각을 파일에 붙인다 (뒤 6초 조용한 꼬리도 클립에 포함) */
    if (loud) {
        s_clip_loud_chunks++; /* v2.0.12: 문턱 이상(loud) 조각 누적 — 50조각(1.0초) 미만이면 마감 때 폐기 */
    }
    if (s_fp != NULL) {
        if (fwrite(s_chunk, sizeof(int16_t), (size_t)frames, s_fp) == (size_t)frames) {
            s_clip_written += frames;
        } else {
            sd_log("SLEEP", "잠꼬대 클립 쓰기 실패 — 지금까지 저장분(%.1f초)만 마감", (double)s_clip_written / SLEEP_REC_RATE);
            finish_clip(false);
            s_start_fail_ms = esp_timer_get_time() / 1000;
            return;
        }
    }
    if (ev == SLEEP_REC_EV_STOP || ev == SLEEP_REC_EV_STOP_MAX || ev == SLEEP_REC_EV_STOP_SHORT) {
        finish_clip(ev == SLEEP_REC_EV_STOP_SHORT);
    }
}

static void sleep_rec_task(void *arg)
{
    (void)arg;
    s_ring = (int16_t *)big_alloc(PREROLL_FRAMES * sizeof(int16_t));
    s_chunk = (int16_t *)big_alloc(SLEEP_REC_CHUNK_FRAMES * sizeof(int16_t));
    if (s_ring == NULL || s_chunk == NULL) {
        ESP_LOGE(TAG, "잠꼬대 녹음 버퍼(PSRAM %uB) 할당 실패 — 녹음 비활성",
                 (unsigned)((PREROLL_FRAMES + SLEEP_REC_CHUNK_FRAMES) * sizeof(int16_t)));
        sd_log("SLEEP", "잠꼬대 녹음 버퍼 할당 실패 — 녹음 비활성");
        s_mic_err = true;
        vTaskDelete(NULL);
        return;
    }
    s_ring_pos = 0;
    s_ring_fill = 0;
    memset(&s_sm, 0, sizeof(s_sm));
    bool boot_cleaned = false;

    while (true) {
        /* 1) 부팅 후 날짜가 유효해지면 1회 오래된 날짜 폴더 정리 (+ 오늘 클립 수) */
        if (!boot_cleaned && timesync_valid()) {
            boot_cleaned = true;
            char today[12];
            today_kst(today, sizeof(today));
            const int n = sd_sleep_rec_cleanup_old(today);
            s_clips_today = sd_sleep_rec_count_day(today);
            sd_log("SLEEP", "잠꼬대 녹음 보관 정리(부팅) — 최근 %d일 이전 날짜 폴더 %d개 삭제 · 오늘 클립 %d개", SLEEP_REC_KEEP_DAYS, n,
                   s_clips_today);
        }
        /* 2) 새 잠듬 시작 → 오래된 날짜 폴더 정리 */
        if (s_cleanup_req) {
            s_cleanup_req = false;
            if (timesync_valid()) {
                char today[12];
                today_kst(today, sizeof(today));
                const int n = sd_sleep_rec_cleanup_old(today);
                s_clips_today = sd_sleep_rec_count_day(today);
                sd_log("SLEEP", "잠꼬대 녹음 보관 정리 — 최근 %d일 이전 날짜 폴더 %d개 삭제 · 오늘 클립 %d개", SLEEP_REC_KEEP_DAYS, n,
                       s_clips_today);
            }
        }

        const bool want_record = s_en && s_armed && !s_stop_req;
        if (!want_record) {
            /* 기상·끄기 → 진행 중 클립을 정상 마감(헤더 크기 기록)하고 마이크를 닫는다 */
            if (s_sm.state == SLEEP_REC_SM_REC) {
                finish_clip(false);
            }
            if (s_stop_req) {
                s_stop_req = false;
            }
            if (brief_player_bus_lock(100)) {
                if (s_mic_open) {
                    mic_close();
                }
                brief_player_bus_unlock();
            }
            s_mic_err = false;
            s_ring_pos = 0;
            s_ring_fill = 0;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* 3) 조각 하나 읽기 — 반이중 버스 잠금 안에서만 마이크를 연다 */
        if (!brief_player_bus_lock(100)) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (brief_player_bus_wanted() || !s_en || !s_armed || s_stop_req) {
            /* 스피커 재생이 곧 시작됨 → 클립 정상 마감 + 마이크 닫고 양보 (에코 오감지 방지) */
            if (s_sm.state == SLEEP_REC_SM_REC) {
                finish_clip(false);
            }
            if (s_mic_open) {
                mic_close();
            }
            brief_player_bus_unlock();
            if (s_stop_req) {
                s_stop_req = false;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (!s_mic_open) {
            if (!mic_open()) {
                brief_player_bus_unlock();
                if (!s_mic_err) {
                    sd_log("SLEEP", "잠꼬대 녹음 마이크(ES7210) 열기 실패 — 2초마다 다시 시도");
                }
                s_mic_err = true;
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
            if (s_mic_err) {
                sd_log("SLEEP", "잠꼬대 녹음 마이크 정상 — 녹음 재개");
            }
            s_mic_err = false;
            /* v2.0.11: 마이크를 열면 ES7210 팝 노이즈 0.5초(25조각)는 버리고 다시 0.2초 연속부터 센다 */
            s_warmup_chunks = SLEEP_REC_DISCARD_CHUNKS;
            s_loud_run = 0;
        }
        const int r = esp_codec_dev_read(s_mic, s_chunk, (int)(SLEEP_REC_CHUNK_FRAMES * sizeof(int16_t)));
        if (r != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "마이크 읽기 실패 (%d)", r);
            mic_close();
            if (s_sm.state == SLEEP_REC_SM_REC) {
                finish_clip(false);
            }
            brief_player_bus_unlock();
            if (!s_mic_err) {
                sd_log("SLEEP", "잠꼬대 녹음 마이크 읽기 실패 (%d) — 마이크를 닫고 다시 시도", r);
            }
            s_mic_err = true;
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        /* v2.0.11: 마이크 열기 직후 0.5초(25조각) 팝 노이즈는 링버퍼에도 넣지 않고 버린다 */
        if (!sleep_rec_discard_chunk(&s_warmup_chunks)) {
            const int avg = sleep_rec_abs_avg(s_chunk, SLEEP_REC_CHUNK_FRAMES);
            process_chunk(avg, SLEEP_REC_CHUNK_FRAMES);
        }
        /* 조각 끝에서도 스피커 대기 확인 — 마이크를 닫고 버스를 내놓는다 */
        if (brief_player_bus_wanted()) {
            if (s_sm.state == SLEEP_REC_SM_REC) {
                finish_clip(false);
            }
            if (s_mic_open) {
                mic_close();
            }
        }
        brief_player_bus_unlock();
    }
}

/* ================================================================ 공개 API */

void sleep_rec_init(void)
{
    if (s_inited) {
        return;
    }
    s_inited = true;
    uint8_t v = 1;
    nvs_get_u8_def(NVS_KEY_REC_EN, 1, &v);
    s_en = (v != 0);
    v = SLEEP_REC_SENS_DEFAULT;
    nvs_get_u8_def(NVS_KEY_REC_THR, SLEEP_REC_SENS_DEFAULT, &v);
    s_sens = clamp_sens((int)v);
    s_armed = false;
    s_recording = false;
    s_mic_err = false;
    s_clip_loud_chunks = 0;

    /* v2.0.7: PSRAM 스택 우선 — SD 파일 쓰기(FATFS/SDMMC)·I2S 마이크 읽기만 하고 NVS·SPI 플래시 쓰기는 없다.
     *  실패하면 내부 SRAM 스택으로 폴백. */
    BaseType_t tr = xTaskCreatePinnedToCoreWithCaps(sleep_rec_task, "sleeprec", SLEEP_REC_STACK, NULL, 4, NULL,
                                                    tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tr != pdPASS) {
        tr = xTaskCreate(sleep_rec_task, "sleeprec", SLEEP_REC_STACK, NULL, 4, NULL);
    }
    if (tr != pdPASS) {
        ESP_LOGE(TAG, "잠꼬대 녹음 태스크 생성 실패");
        s_mic_err = true;
    } else {
        ESP_LOGI(TAG, "잠꼬대 녹음 준비 (en=%d sens=%d 문턱=%d · PSRAM 스택 %uB · 프리롤 %d초)",
                 s_en ? 1 : 0, s_sens, sleep_rec_thr_for_sens(s_sens), (unsigned)SLEEP_REC_STACK, SLEEP_REC_PREROLL_SEC);
    }
}

void sleep_rec_get_info(sleep_rec_info_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->en = s_en;
    out->sens = s_sens;
    out->thr = sleep_rec_thr_for_sens(s_sens);
    out->armed = s_armed;
    out->recording = s_recording;
    out->clips_today = s_clips_today;
    if (!s_en) {
        out->state = SLEEP_REC_OFF;
    } else if (s_mic_err) {
        out->state = SLEEP_REC_ERR;
    } else if (s_recording) {
        out->state = SLEEP_REC_REC;
    } else if (s_armed) {
        out->state = SLEEP_REC_ARMED;
    } else {
        out->state = SLEEP_REC_IDLE;
    }
}

bool sleep_rec_set_enabled(bool en)
{
    s_en = en;
    if (!en) {
        s_armed = false;
    } else if (csi_motion_sleeping()) {
        s_armed = true; /* 자는 중에 켰으면 바로 무장 */
    }
    const bool ok = nvs_set_u8_commit(NVS_KEY_REC_EN, en ? 1 : 0);
    sd_log("SLEEP", "잠꼬대 녹음 %s", en ? "ON" : "OFF");
    return ok;
}

bool sleep_rec_set_sens(int sens)
{
    sens = clamp_sens(sens);
    s_sens = sens;
    const bool ok = nvs_set_u8_commit(NVS_KEY_REC_THR, (uint8_t)sens);
    sd_log("SLEEP", "잠꼬대 녹음 민감도 %d 저장 (문턱 %d)", sens, sleep_rec_thr_for_sens(sens));
    return ok;
}

void sleep_rec_on_sleep(int64_t sleep_epoch)
{
    (void)sleep_epoch;
    s_stop_req = false;
    s_armed = true;
    s_cleanup_req = true; /* 새 잠듬 시작 → 오래된 날짜 폴더 정리 */
    if (s_en) {
        sd_log("SLEEP", "잠꼬대 녹음 무장 — 잠듬 감지 → 소리 감지 클립 자동 녹음 (문턱 %d)", sleep_rec_thr_for_sens(s_sens));
    }
}

void sleep_rec_on_wake(void)
{
    if (!s_armed && !s_recording) {
        return;
    }
    s_armed = false;
    s_stop_req = true;
    sd_log("SLEEP", "잠꼬대 녹음 정지 — 기상 판정%s", s_recording ? " (진행 중 클립 정상 마감)" : "");
}

void sleep_rec_refresh_count(void)
{
    char today[12];
    today_kst(today, sizeof(today));
    if (today[0] != '\0') {
        s_clips_today = sd_sleep_rec_count_day(today);
    }
}
