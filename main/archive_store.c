/* v0.9.3 — 연단위 블랙박스 아카이브 (main/archive_store.c)
 *
 *  SD카드가 마운트돼 있을 때만 기록한다(SPIFFS 폴백이면 조용히 건너뛴다 — 용량이 매우 작다).
 *   - /sdcard/archive/chat/YYYY-MM-DD.jsonl  : {"t":"14:23:05","q":"들은 말","a":"아리 답"}
 *   - /sdcard/archive/prices/YYYY-MM-DD.json : gonibot-prices.json 원문 (그날 처음/바뀔 때만)
 *  날짜는 KST(UTC+9) 기준. 파일 이름은 "YYYY-MM-DD" 숫자만 받아 path traversal 을 원천 차단한다.
 *  웹 조회는 파일 뒷부분만(최대 ARCHIVE_READ_MAX) PSRAM 힙으로 읽어 httpd 스택을 지킨다.
 *  시스템 프롬프트에는 최근 날짜 몇 개만 알려 주고, 질문에 날짜가 있을 때만 그 파일을 짧게 넣는다.
 */
#include "archive_store.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ==== ARC_PURE_BEGIN ==== */

#define ARC_KST_OFFSET (9 * 3600)

static int days_in_month(int y, int m)
{
    static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) {
        return 0;
    }
    if (m == 2) {
        const bool leap = ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
        return leap ? 29 : 28;
    }
    return dim[m - 1];
}

bool archive_valid_date(const char *date)
{
    if (date == NULL || strlen(date) != ARCHIVE_DATE_LEN) {
        return false;
    }
    for (int i = 0; i < ARCHIVE_DATE_LEN; i++) {
        if (i == 4 || i == 7) {
            if (date[i] != '-') {
                return false;
            }
        } else if (!isdigit((unsigned char)date[i])) {
            return false;
        }
    }
    const int y = (date[0] - '0') * 1000 + (date[1] - '0') * 100 + (date[2] - '0') * 10 + (date[3] - '0');
    const int m = (date[5] - '0') * 10 + (date[6] - '0');
    const int d = (date[8] - '0') * 10 + (date[9] - '0');
    if (y < 2020 || y > 2100 || m < 1 || m > 12 || d < 1) {
        return false;
    }
    return d <= days_in_month(y, m);
}

bool archive_path_of(const char *dir, const char *date, const char *ext, char *out, size_t cap)
{
    if (out != NULL && cap > 0) {
        out[0] = '\0';
    }
    if (dir == NULL || dir[0] == '\0' || ext == NULL || out == NULL || cap == 0 ||
        !archive_valid_date(date)) {
        return false;
    }
    /* 확장자도 글자·숫자만(경로 이동 불가) */
    for (const char *e = ext; *e != '\0'; e++) {
        if (!isalnum((unsigned char)*e) || (size_t)(e - ext) >= 6) {
            return false;
        }
    }
    if (ext[0] == '\0') {
        return false;
    }
    const int n = snprintf(out, cap, "%s/%s.%s", dir, date, ext);
    return n > 0 && (size_t)n < cap;
}

size_t archive_json_escape(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return 0;
    }
    size_t o = 0;
    if (src != NULL) {
        for (const unsigned char *p = (const unsigned char *)src; *p != '\0'; p++) {
            const unsigned char c = *p;
            const char *rep = NULL;
            char tmp[8];
            if (c == '"') {
                rep = "\\\"";
            } else if (c == '\\') {
                rep = "\\\\";
            } else if (c == '\n') {
                rep = "\\n";
            } else if (c == '\r') {
                rep = "\\r";
            } else if (c == '\t') {
                rep = "\\t";
            } else if (c < 0x20) {
                snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned)c);
                rep = tmp;
            }
            if (rep != NULL) {
                const size_t rl = strlen(rep);
                if (o + rl + 1 >= cap) {
                    break;
                }
                memcpy(dst + o, rep, rl);
                o += rl;
            } else {
                if (o + 2 >= cap) {
                    break;
                }
                dst[o++] = (char)c;
            }
        }
    }
    dst[o] = '\0';
    return o;
}

void archive_date_of(time_t epoch, char out[ARCHIVE_DATE_LEN + 1])
{
    if (out == NULL) {
        return;
    }
    out[0] = '\0';
    if (epoch <= 0) {
        return;
    }
    const time_t kst = epoch + ARC_KST_OFFSET;
    struct tm t;
#if defined(_WIN32)
    gmtime_s(&t, &kst);
#else
    gmtime_r(&kst, &t);
#endif
    snprintf(out, ARCHIVE_DATE_LEN + 1, "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

static bool make_date(int y, int m, int d, char out[ARCHIVE_DATE_LEN + 1])
{
    if (y < 2020 || y > 2100 || m < 1 || m > 12 || d < 1 || d > days_in_month(y, m)) {
        return false;
    }
    snprintf(out, ARCHIVE_DATE_LEN + 1, "%04d-%02d-%02d", y, m, d);
    return true;
}

/* 숫자 몇 개를 읽는다. 실패하면 false */
static bool read_int(const char **pp, int *out)
{
    const char *p = *pp;
    if (p == NULL || !isdigit((unsigned char)*p)) {
        return false;
    }
    int v = 0;
    int digits = 0;
    while (isdigit((unsigned char)*p) && digits < 4) {
        v = v * 10 + (*p - '0');
        p++;
        digits++;
    }
    *pp = p;
    *out = v;
    return digits > 0;
}

static size_t utf8_len(const char *s)
{
    const unsigned char c = (unsigned char)s[0];
    if (c < 0x80) {
        return 1;
    }
    if ((c & 0xE0) == 0xC0) {
        return 2;
    }
    if ((c & 0xF0) == 0xE0) {
        return 3;
    }
    if ((c & 0xF8) == 0xF0) {
        return 4;
    }
    return 1;
}

/* 공백을 건너뛰고 구분자(한 글자)를 지나간 뒤 뒤따르는 공백도 건너뛴다.
 *  seps 는 ASCII("-./")와 한글("년월일", UTF-8 3바이트)을 섞을 수 있어 글자 단위로 비교한다. */
static bool skip_sep(const char **pp, const char *seps)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    bool matched = false;
    for (const char *s = seps; *s != '\0';) {
        const size_t l = utf8_len(s);
        if (strncmp(p, s, l) == 0) {
            p += l;
            matched = true;
            break;
        }
        s += l;
    }
    if (!matched) {
        return false;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    *pp = p;
    return true;
}

bool archive_date_from_question(const char *q, time_t now, char out[ARCHIVE_DATE_LEN + 1])
{
    if (out == NULL) {
        return false;
    }
    out[0] = '\0';
    if (q == NULL || q[0] == '\0' || now <= 0) {
        return false;
    }
    const time_t kst = now + ARC_KST_OFFSET;
    struct tm t;
#if defined(_WIN32)
    gmtime_s(&t, &kst);
#else
    gmtime_r(&kst, &t);
#endif
    const int today_y = t.tm_year + 1900;
    const int today_m = t.tm_mon + 1;
    const int today_d = t.tm_mday;
    /* "작년/지난해/재작년 12월 18일"처럼 연도를 말로 줄 때 */
    int year_back = 0;
    if (strstr(q, "재작년") != NULL || strstr(q, "제작년") != NULL) {
        year_back = 2;
    } else if (strstr(q, "작년") != NULL || strstr(q, "지난해") != NULL || strstr(q, "작년도") != NULL) {
        year_back = 1;
    }

    /* 1) YYYY-MM-DD / YYYY.MM.DD / YYYY/MM/DD */
    for (const char *p = q; *p != '\0'; p++) {
        if (!isdigit((unsigned char)*p)) {
            continue;
        }
        if (p != q) {
            const char prev = *(p - 1);
            if (isdigit((unsigned char)prev)) {
                continue;
            }
        }
        const char *s = p;
        int y = 0, m = 0, d = 0;
        if (!read_int(&s, &y) || y < 2020 || y > 2100) {
            continue;
        }
        if (!skip_sep(&s, "-./") || !read_int(&s, &m) || !skip_sep(&s, "-./") || !read_int(&s, &d)) {
            continue;
        }
        if (make_date(y, m, d, out)) {
            return true;
        }
    }

    /* 2) YYYY년 M월 D일 / M월 D일 (공백·년/월/일 표기 모두) */
    for (const char *p = q; *p != '\0'; p++) {
        if (!isdigit((unsigned char)*p)) {
            continue;
        }
        if (p != q && isdigit((unsigned char)*(p - 1))) {
            continue;
        }
        const char *s0 = p;
        int a = 0, b = 0, c = 0;
        if (!read_int(&s0, &a)) {
            continue;
        }
        /* YYYY년 M월 D일 */
        const char *s1 = s0;
        if (a >= 2020 && a <= 2100 && skip_sep(&s1, "년") && read_int(&s1, &b) && skip_sep(&s1, "월") &&
            read_int(&s1, &c) && skip_sep(&s1, "일")) {
            if (make_date(a, b, c, out)) {
                return true;
            }
        }
        /* M월 D일 (연도가 없으면 올해, 미래면 작년) */
        const char *s2 = s0;
        if (a >= 1 && a <= 12 && skip_sep(&s2, "월") && read_int(&s2, &b) && skip_sep(&s2, "일") &&
            b >= 1 && b <= 31) {
            const int yy = today_y - year_back;
            if (make_date(yy, a, b, out)) {
                return true;
            }
            if (year_back == 0 && make_date(today_y - 1, a, b, out)) {
                return true;
            }
        }
    }

    /* 3) 상대 날짜 */
    struct tm base;
    memcpy(&base, &t, sizeof(base));
    base.tm_hour = 12;
    base.tm_min = 0;
    base.tm_sec = 0;
    if (strstr(q, "오늘") != NULL) {
        return make_date(today_y, today_m, today_d, out);
    }
    if (strstr(q, "그제") != NULL || strstr(q, "엊그제") != NULL) {
        const time_t d = kst - 2 * 86400;
        archive_date_of(d - ARC_KST_OFFSET, out);
        return out[0] != '\0';
    }
    if (strstr(q, "어제") != NULL || strstr(q, "어저께") != NULL) {
        const time_t d = kst - 86400;
        archive_date_of(d - ARC_KST_OFFSET, out);
        return out[0] != '\0';
    }
    if (strstr(q, "지난주") != NULL || strstr(q, "저번주") != NULL || strstr(q, "지난 주") != NULL) {
        const time_t d = kst - 7 * 86400;
        archive_date_of(d - ARC_KST_OFFSET, out);
        return out[0] != '\0';
    }
    if (strstr(q, "지난달") != NULL || strstr(q, "저번달") != NULL || strstr(q, "지난 달") != NULL) {
        int y = today_y;
        int m = today_m - 1;
        if (m < 1) {
            m = 12;
            y--;
        }
        int d = today_d;
        const int dim = days_in_month(y, m);
        if (d > dim) {
            d = dim;
        }
        return make_date(y, m, d, out);
    }
    return false;
}

/* ==== ARC_PURE_END ==== */

/* ==== ARC_DEVICE_BEGIN ==== */

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "memo_store.h"
#include "sd_store.h"
#include "timesync.h"

static const char *TAG = "archive";

static bool s_inited = false;
static bool s_ready = false;
static char s_last_err[96] = "";
static SemaphoreHandle_t s_mtx = NULL;
static uint32_t s_price_hash = 0;
static char s_price_hash_date[ARCHIVE_DATE_LEN + 1] = "";

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_err, sizeof(s_last_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_last_err);
}

const char *archive_last_error(void)
{
    return s_last_err;
}

static void arc_lock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreTake(s_mtx, pdMS_TO_TICKS(2000));
    }
}

static void arc_unlock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreGive(s_mtx);
    }
}

bool archive_ready(void)
{
    return s_ready && sd_store_ready();
}

bool archive_init(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    if (s_inited) {
        return s_ready;
    }
    s_inited = true;
    if (!sd_store_ready()) {
        s_ready = false;
        return false;
    }
    (void)mkdir(ARCHIVE_DIR, 0777);
    (void)mkdir(ARCHIVE_CHAT_DIR, 0777);
    (void)mkdir(ARCHIVE_PRICES_DIR, 0777);
    struct stat st;
    if (stat(ARCHIVE_CHAT_DIR, &st) != 0 || !S_ISDIR(st.st_mode) || stat(ARCHIVE_PRICES_DIR, &st) != 0 ||
        !S_ISDIR(st.st_mode)) {
        set_err("아카이브 폴더를 만들지 못했습니다");
        s_ready = false;
        return false;
    }
    s_ready = true;
    return true;
}

static void today_kst(char out[ARCHIVE_DATE_LEN + 1])
{
    time_t now = time(NULL);
    if (now <= 0 && timesync_valid()) {
        now = timesync_epoch();
    }
    archive_date_of(now, out);
}

static void now_hms(char *out, size_t cap)
{
    out[0] = '\0';
    time_t now = time(NULL);
    if (now <= 0) {
        now = timesync_epoch();
    }
    if (now <= 0) {
        snprintf(out, cap, "--:--:--");
        return;
    }
    const time_t kst = now + ARC_KST_OFFSET;
    struct tm t;
    gmtime_r(&kst, &t);
    snprintf(out, cap, "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
}

/* v0.9.5: 대화 아카이브 버퍼(약 4.2KB) — PSRAM 우선, 없으면 내부 RAM. */
#define ARC_CHAT_EQ_MAX   512
#define ARC_CHAT_EA_MAX   1536
#define ARC_CHAT_LINE_MAX 2200

static void *arc_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(n, MALLOC_CAP_8BIT);
    }
    return p;
}

void archive_chat_append(const char *q, const char *a)
{
    if (q == NULL || q[0] == '\0' || a == NULL || a[0] == '\0') {
        return;
    }
    if (!archive_init() || !archive_ready()) {
        return;
    }
    char date[ARCHIVE_DATE_LEN + 1];
    today_kst(date);
    char path[96];
    if (!archive_path_of(ARCHIVE_CHAT_DIR, date, "jsonl", path, sizeof(path))) {
        return;
    }
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > ARCHIVE_CHAT_MAX) {
        /* 하루 파일이 커지면 날짜_2.jsonl 로 넘어간다 — 조회 때 날짜_*.jsonl 를 모두 읽는다 */
        int n = 2;
        char alt[96];
        while (n < 100) {
            snprintf(alt, sizeof(alt), "%s/%s_%d.jsonl", ARCHIVE_CHAT_DIR, date, n);
            struct stat st2;
            if (stat(alt, &st2) != 0 || st2.st_size <= ARCHIVE_CHAT_MAX) {
                snprintf(path, sizeof(path), "%s", alt);
                break;
            }
            n++;
        }
    }
    char ts[16];
    now_hms(ts, sizeof(ts));
    /* v0.9.5: 답변 직후 재부팅 원인 — eq·ea·line 4.2KB를 voice 태스크(10KB) 스택에 두면
     *  호출어 감시 프레임(hotword_monitor_loop)과 do_record_cmd 프레임이 살아 있는 상태에서
     *  이 함수의 프레임 + newlib snprintf/fopen 이 스택을 넘어 패닉 재부팅했다.
     *  큰 버퍼는 PSRAM 힙(없으면 내부 RAM)으로 옮기고 스택에는 포인터만 둔다.
     *  세 버퍼는 따로 할당한다 — 한 덩어리로 잡으면 GCC가 snprintf(line, …, eq, ea)의
     *  restrict 겹침 경고(-Werror=restrict)를 낸다. */
    char *eq = (char *)arc_alloc(ARC_CHAT_EQ_MAX);
    char *ea = (char *)arc_alloc(ARC_CHAT_EA_MAX);
    char *line = (char *)arc_alloc(ARC_CHAT_LINE_MAX);
    if (eq == NULL || ea == NULL || line == NULL) {
        if (eq != NULL) {
            heap_caps_free(eq);
        }
        if (ea != NULL) {
            heap_caps_free(ea);
        }
        if (line != NULL) {
            heap_caps_free(line);
        }
        set_err("대화 로그 버퍼 메모리 없음");
        return;
    }
    archive_json_escape(eq, ARC_CHAT_EQ_MAX, q);
    archive_json_escape(ea, ARC_CHAT_EA_MAX, a);
    const int n = snprintf(line, ARC_CHAT_LINE_MAX, "{\"t\":\"%s\",\"q\":\"%s\",\"a\":\"%s\"}\n", ts, eq, ea);
    if (n <= 0 || (size_t)n >= ARC_CHAT_LINE_MAX) {
        heap_caps_free(eq);
        heap_caps_free(ea);
        heap_caps_free(line);
        return;
    }
    arc_lock();
    FILE *fp = fopen(path, "ab");
    if (fp != NULL) {
        fwrite(line, 1, (size_t)n, fp);
        fclose(fp);
    } else {
        set_err("대화 로그를 열지 못했습니다 (%s)", path);
    }
    arc_unlock();
    heap_caps_free(eq);
    heap_caps_free(ea);
    heap_caps_free(line);
}

static uint32_t hash_str(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint32_t)(unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

bool archive_prices_save(const char *json, size_t len)
{
    if (json == NULL || len < 2) {
        return false;
    }
    if (!archive_init() || !archive_ready()) {
        return false;
    }
    char date[ARCHIVE_DATE_LEN + 1];
    today_kst(date);
    const uint32_t h = hash_str(json, len);
    if (s_price_hash == h && strcmp(s_price_hash_date, date) == 0) {
        return true; /* 같은 내용은 다시 쓰지 않는다 */
    }
    char path[96];
    char tmp[104];
    if (!archive_path_of(ARCHIVE_PRICES_DIR, date, "json", path, sizeof(path))) {
        return false;
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (fp == NULL) {
        set_err("시세 스냅샷을 열지 못했습니다 (%s)", tmp);
        return false;
    }
    const size_t w = fwrite(json, 1, len, fp);
    const int ce = fclose(fp);
    if (w != len || ce != 0) {
        remove(tmp);
        set_err("시세 스냅샷 쓰기 실패");
        return false;
    }
    remove(path);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        set_err("시세 스냅샷 교체 실패 (errno %d)", errno);
        return false;
    }
    s_price_hash = h;
    snprintf(s_price_hash_date, sizeof(s_price_hash_date), "%s", date);
    ESP_LOGI(TAG, "시세 스냅샷 저장: %s (%u바이트)", path, (unsigned)len);
    sd_log("ARC", "시세 스냅샷 %s (%u바이트)", date, (unsigned)len);
    return true;
}

/* 날짜 파일 이름("YYYY-MM-DD.ext")에서 날짜만 뽑는다 */
static bool date_from_file(const char *name, const char *ext, char out[ARCHIVE_DATE_LEN + 1])
{
    if (name == NULL || ext == NULL) {
        return false;
    }
    char want[16];
    snprintf(want, sizeof(want), ".%s", ext);
    const size_t n = strlen(name);
    const size_t el = strlen(want);
    if (n < ARCHIVE_DATE_LEN + el) {
        return false;
    }
    /* 하루 파일이 커지면 YYYY-MM-DD_2.jsonl 로 넘어가므로 날짜 앞 10자만 본다 */
    const size_t base = (strcmp(name + n - el, want) == 0) ? n - el : 0;
    if (base < ARCHIVE_DATE_LEN) {
        return false;
    }
    char d[ARCHIVE_DATE_LEN + 1];
    memcpy(d, name, ARCHIVE_DATE_LEN);
    d[ARCHIVE_DATE_LEN] = '\0';
    if (!archive_valid_date(d)) {
        return false;
    }
    /* 날짜 뒤에는 확장자 또는 "_<숫자>" 만 허용 */
    for (size_t i = ARCHIVE_DATE_LEN; i < base; i++) {
        if (name[i] != '_' && !isdigit((unsigned char)name[i])) {
            return false;
        }
    }
    memcpy(out, d, ARCHIVE_DATE_LEN + 1);
    return true;
}

static void add_date(char (*out)[ARCHIVE_DATE_LEN + 1], int max, int *n, const char *d)
{
    for (int i = 0; i < *n; i++) {
        if (strcmp(out[i], d) == 0) {
            return;
        }
    }
    if (*n < max) {
        snprintf(out[*n], ARCHIVE_DATE_LEN + 1, "%s", d);
    }
    (*n)++;
}

static void collect_dates(const char *dir, const char *ext, char (*out)[ARCHIVE_DATE_LEN + 1], int max, int *n)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        char date[ARCHIVE_DATE_LEN + 1];
        if (!date_from_file(de->d_name, ext, date)) {
            continue;
        }
        add_date(out, max, n, date);
    }
    closedir(d);
}

static int cmp_date_desc(const void *a, const void *b)
{
    return -strcmp((const char *)a, (const char *)b);
}

int archive_dates(char (*out)[ARCHIVE_DATE_LEN + 1], int max, int *total_out)
{
    if (total_out != NULL) {
        *total_out = 0;
    }
    if (out == NULL || max <= 0 || !archive_init() || !archive_ready()) {
        return 0;
    }
    int n = 0;
    collect_dates(ARCHIVE_CHAT_DIR, "jsonl", out, max, &n);
    collect_dates(ARCHIVE_PRICES_DIR, "json", out, max, &n);
    const int kept = (n < max) ? n : max;
    if (total_out != NULL) {
        *total_out = n;
    }
    qsort(out, (size_t)kept, ARCHIVE_DATE_LEN + 1, cmp_date_desc);
    return kept;
}

/* 파일 뒷부분 max_bytes 를 PSRAM 힙으로 읽는다 (없으면 NULL) */
static char *read_tail(const char *path, size_t max_bytes, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    const long sz = ftell(fp);
    if (sz <= 0) {
        fclose(fp);
        return NULL;
    }
    size_t want = (size_t)sz;
    if (want > max_bytes) {
        want = max_bytes;
    }
    if (fseek(fp, (long)((size_t)sz - want), SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    char *buf = (char *)heap_caps_malloc(want + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = (char *)heap_caps_malloc(want + 1, MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    const size_t r = fread(buf, 1, want, fp);
    fclose(fp);
    buf[r] = '\0';
    if (out_len != NULL) {
        *out_len = r;
    }
    return buf;
}

/* 날짜의 채팅 파일(YYYY-MM-DD.jsonl + _2 등)을 이어 붙여 마지막 max_bytes 를 읽는다 */
char *archive_read_chat(const char *date, size_t max_bytes, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (!archive_valid_date(date) || !archive_init() || !archive_ready()) {
        return NULL;
    }
    char path[96];
    if (!archive_path_of(ARCHIVE_CHAT_DIR, date, "jsonl", path, sizeof(path))) {
        return NULL;
    }
    size_t rl = 0;
    char *first = read_tail(path, max_bytes, &rl);
    if (first != NULL) {
        if (out_len != NULL) {
            *out_len = rl;
        }
        return first;
    }
    /* 조각 파일(날짜_2.jsonl)만 있으면 가장 큰 번호를 찾아 돌려준다 */
    for (int n = 2; n < 100; n++) {
        snprintf(path, sizeof(path), "%s/%s_%d.jsonl", ARCHIVE_CHAT_DIR, date, n);
        char *b = read_tail(path, max_bytes, &rl);
        if (b != NULL) {
            if (out_len != NULL) {
                *out_len = rl;
            }
            return b;
        }
    }
    return NULL;
}

char *archive_read_prices(const char *date, size_t max_bytes, size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (!archive_valid_date(date) || !archive_init() || !archive_ready()) {
        return NULL;
    }
    char path[96];
    if (!archive_path_of(ARCHIVE_PRICES_DIR, date, "json", path, sizeof(path))) {
        return NULL;
    }
    return read_tail(path, max_bytes, out_len);
}

size_t archive_prompt_append(char *buf, size_t cap, const char *question)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    const size_t start = strlen(buf);
    if (start + 8 >= cap) {
        return 0;
    }
    if (!archive_init() || !archive_ready()) {
        return 0;
    }
    char dates[6][ARCHIVE_DATE_LEN + 1];
    int total = 0;
    const int n = archive_dates(dates, 6, &total);
    if (total <= 0) {
        return 0;
    }
    size_t o = start;
    const int w = snprintf(buf + o, cap - o,
                           "v0.9.3 블랙박스 아카이브: SD카드에 날짜별 대화와 시세(단가) 스냅샷이 저장돼 있다. 저장된 날짜(최신): ");
    if (w <= 0 || (size_t)w >= cap - o) {
        buf[start] = '\0';
        return 0;
    }
    o += (size_t)w;
    for (int i = 0; i < n; i++) {
        const int k = snprintf(buf + o, cap - o, "%s%s", i ? ", " : "", dates[i]);
        if (k <= 0 || (size_t)k >= cap - o) {
            break;
        }
        o += (size_t)k;
    }
    const int k2 = snprintf(buf + o, cap - o,
                            " (총 %d일). 사용자가 '어제', '지난주', '○월 ○일' 단가·대화를 물으면 아래 과거 기록을 참고하고, "
                            "기록에 없는 내용은 지어내지 않는다. ",
                            total);
    if (k2 > 0 && (size_t)k2 < cap - o) {
        o += (size_t)k2;
    }

    char date[ARCHIVE_DATE_LEN + 1];
    if (!archive_date_from_question(question, time(NULL), date)) {
        return o - start;
    }
    if (!archive_valid_date(date)) {
        return o - start;
    }
    /* 질문이 가리키는 날짜 파일만, 짧게 읽어 넣는다 (전체 덤프 금지) */
    arc_lock();
    char path[96];
    size_t rl = 0;
    if (archive_path_of(ARCHIVE_CHAT_DIR, date, "jsonl", path, sizeof(path))) {
        char *txt = read_tail(path, ARCHIVE_PROMPT_MAX / 2, &rl);
        if (txt != NULL) {
            const int k = snprintf(buf + o, cap - o, "[%s 대화 기록]\n%s\n", date, txt);
            if (k > 0 && (size_t)k < cap - o) {
                o += (size_t)k;
            }
            heap_caps_free(txt);
        }
    }
    if (archive_path_of(ARCHIVE_PRICES_DIR, date, "json", path, sizeof(path))) {
        char *txt = read_tail(path, ARCHIVE_PROMPT_MAX / 3, &rl);
        if (txt != NULL) {
            const int k = snprintf(buf + o, cap - o, "[%s 시세 스냅샷]\n%s\n", date, txt);
            if (k > 0 && (size_t)k < cap - o) {
                o += (size_t)k;
            }
            heap_caps_free(txt);
        }
    }
    arc_unlock();
    if (o > cap - 1) {
        o = cap - 1;
        buf[o] = '\0';
    }
    return o - start;
}
