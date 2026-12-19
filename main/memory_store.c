/* v0.9.2 — 아리 장기 기억 저장소 (main/memory_store.c)
 *
 *  사장님이 말로 가르쳐 준 사실·선호·말투([MEM_SAVE: ...])를 JSON 한 파일에 모아 둔다.
 *  - 경로: memo_store.c가 마운트한 저장소 뿌리(memo_store_root())를 그대로 쓴다.
 *      SD카드(FAT32)가 있으면 /sdcard/ari_memory.json, 없으면 SPIFFS 폴백 /storage/ari_memory.json.
 *      (SPIFFS에는 폴더가 없으므로 마운트 뿌리에 바로 둔다 — memo_store.c와 같은 규칙)
 *  - 형식: [{"id":1,"t":"목전지 1박스는 약 18.7kg","ts":"12-19 14:00"}]  (최대 ARI_MEM_MAX 100건)
 *  - 쓰기: 같은 폴더의 .tmp에 전부 쓴 뒤 rename으로 바꿔 끼운다(원자적 교체).
 *  - JSON 입출력은 이 파일 안에서만 처리한다(cJSON 의존 없음 → 호스트 단위 시험 쉬움, 조각화 적음).
 *  - 뮤텍스: httpd 태스크(웹 API)와 voice 태스크(음성 대화)가 함께 부른다.
 *  - 데이터는 PSRAM 힙에 올려 둔다(100건 × 224B ≈ 22KB — 내부 SRAM을 아끼기 위해).
 */
#include "memory_store.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "memo_store.h"
#include "sd_store.h"
#include "timesync.h"

static const char *TAG = "arimem";

static ari_mem_item_t *s_items = NULL; /* ARI_MEM_MAX개 (PSRAM 힙) */
static int s_n = 0;                    /* 저장된 건수 (오래된 것 → 최신 순) */
static int s_next_id = 1;              /* 다음에 붙일 id */
static bool s_inited = false;
static SemaphoreHandle_t s_mtx = NULL;
static char s_last_err[96] = "";

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_err, sizeof(s_last_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_last_err);
}

const char *mem_store_last_error(void)
{
    return s_last_err;
}

static void ensure_mtx(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
}

static void lock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
    }
}

static void unlock(void)
{
    if (s_mtx != NULL) {
        xSemaphoreGive(s_mtx);
    }
}

static void mem_file_path(char *out, size_t len)
{
    snprintf(out, len, "%s/%s", memo_store_root(), ARI_MEM_FILE);
}

const char *mem_store_backend_name(void)
{
    return memo_store_on_sd() ? "SD" : "SPIFFS";
}

/* ---------- 문자열 도우미 ---------- */

/* 앞뒤 공백 제거 + 줄바꿈·탭·제어문자는 공백 하나로 합친다. cap(버퍼 크기)을 넘으면 UTF-8 글자 경계에서 자른다. */
static size_t clean_text(const char *in, char *out, size_t cap)
{
    if (in == NULL || out == NULL || cap == 0) {
        return 0;
    }
    size_t o = 0;
    bool prev_space = true; /* 앞 공백 건너뛰기 */
    bool cut = false;
    for (const unsigned char *p = (const unsigned char *)in; *p != '\0'; p++) {
        const unsigned char c = *p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!prev_space && o + 1 < cap) {
                out[o++] = ' ';
                prev_space = true;
            } else if (!prev_space) {
                cut = true;
                break;
            }
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            continue; /* 제어문자 제거 */
        }
        if (o + 1 >= cap) {
            cut = true;
            break;
        }
        out[o++] = (char)c;
        prev_space = false;
    }
    while (o > 0 && out[o - 1] == ' ') {
        o--;
    }
    if (cut) {
        /* 마지막 글자가 UTF-8 중간에서 잘렸으면 그 글자를 버린다 */
        size_t i = o;
        while (i > 0 && ((unsigned char)out[i - 1] & 0xC0) == 0x80) {
            i--;
        }
        if (i > 0) {
            const unsigned char lead = (unsigned char)out[i - 1];
            size_t need = 1;
            if ((lead & 0x80) == 0) {
                need = 1;
            } else if ((lead & 0xE0) == 0xC0) {
                need = 2;
            } else if ((lead & 0xF0) == 0xE0) {
                need = 3;
            } else if ((lead & 0xF8) == 0xF0) {
                need = 4;
            }
            const size_t have = o - (i - 1);
            if (have < need) {
                o = i - 1;
            }
        } else {
            o = 0;
        }
    }
    out[o] = '\0';
    return o;
}

/* ASCII 대소문자 무시 부분 문자열 검색 */
static bool contains_ci(const char *hay, const char *needle)
{
    if (hay == NULL || needle == NULL || needle[0] == '\0') {
        return false;
    }
    const size_t nl = strlen(needle);
    for (const char *p = hay; *p != '\0'; p++) {
        size_t i = 0;
        while (i < nl && p[i] != '\0') {
            unsigned char a = (unsigned char)p[i];
            unsigned char b = (unsigned char)needle[i];
            if (a >= 'A' && a <= 'Z') {
                a = (unsigned char)(a - 'A' + 'a');
            }
            if (b >= 'A' && b <= 'Z') {
                b = (unsigned char)(b - 'A' + 'a');
            }
            if (a != b) {
                break;
            }
            i++;
        }
        if (i == nl) {
            return true;
        }
    }
    return false;
}

/* ---------- JSON 직렬화 (우리 형식 전용) ---------- */

static size_t json_escape_into(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0'; p++) {
        const unsigned char c = *p;
        char esc[8];
        size_t el = 0;
        if (c == '"' || c == '\\') {
            esc[0] = '\\';
            esc[1] = (char)c;
            el = 2;
        } else if (c == '\n') {
            esc[0] = '\\';
            esc[1] = 'n';
            el = 2;
        } else if (c == '\r') {
            esc[0] = '\\';
            esc[1] = 'r';
            el = 2;
        } else if (c == '\t') {
            esc[0] = '\\';
            esc[1] = 't';
            el = 2;
        } else if (c < 0x20) {
            snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
            el = 6;
        } else {
            esc[0] = (char)c;
            el = 1;
        }
        if (o + el >= cap) {
            break;
        }
        memcpy(dst + o, esc, el);
        o += el;
    }
    if (cap > 0) {
        dst[o] = '\0';
    }
    return o;
}

/* 지금 메모리의 기억을 JSON 문자열로 만든다(heap_caps_malloc). 호출자는 heap_caps_free()로 해제한다. */
static char *serialize_locked(size_t *out_len)
{
    const size_t cap = 32 + (size_t)s_n * (ARI_MEM_TEXT_MAX * 2 + 80);
    char *buf = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = (char *)heap_caps_malloc(cap, MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        return NULL;
    }
    size_t o = 0;
    buf[o++] = '[';
    for (int i = 0; i < s_n; i++) {
        const ari_mem_item_t *it = &s_items[i];
        if (i > 0) {
            buf[o++] = ',';
        }
        const int w = snprintf(buf + o, cap - o, "{\"id\":%d,\"t\":\"", it->id);
        if (w <= 0 || o + (size_t)w >= cap - 8) {
            break;
        }
        o += (size_t)w;
        o += json_escape_into(buf + o, cap - o, it->t);
        const int w2 = snprintf(buf + o, cap - o, "\",\"ts\":\"");
        if (w2 <= 0 || o + (size_t)w2 >= cap - 4) {
            break;
        }
        o += (size_t)w2;
        o += json_escape_into(buf + o, cap - o, it->ts);
        if (o + 2 < cap) {
            buf[o++] = '"';
            buf[o++] = '}';
        }
    }
    if (o + 1 < cap) {
        buf[o++] = ']';
    }
    buf[o] = '\0';
    if (out_len != NULL) {
        *out_len = o;
    }
    return buf;
}

/* ---------- JSON 파싱 (우리 형식 전용, 관대한 읽기) ---------- */

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }
    return p;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* UTF-8 한 글자를 dst에 넣는다(자리 없으면 버림) */
static void put_utf8(char *dst, size_t cap, size_t *o, unsigned int cp)
{
    char u[4];
    size_t ul = 0;
    if (cp < 0x80) {
        u[ul++] = (char)cp;
    } else if (cp < 0x800) {
        u[ul++] = (char)(0xC0 | (cp >> 6));
        u[ul++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        u[ul++] = (char)(0xE0 | (cp >> 12));
        u[ul++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[ul++] = (char)(0x80 | (cp & 0x3F));
    } else {
        u[ul++] = (char)(0xF0 | (cp >> 18));
        u[ul++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        u[ul++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[ul++] = (char)(0x80 | (cp & 0x3F));
    }
    if (*o + ul < cap) {
        memcpy(dst + *o, u, ul);
        *o += ul;
    }
}

/* *pp가 여는 따옴표를 가리킨다. 닫는 따옴표 뒤로 이동. 성공하면 true */
static bool parse_string(const char **pp, char *out, size_t cap)
{
    const char *p = *pp;
    if (*p != '"') {
        return false;
    }
    p++;
    size_t o = 0;
    if (cap > 0) {
        out[0] = '\0';
    }
    while (*p != '\0') {
        const unsigned char c = (unsigned char)*p;
        if (c == '"') {
            p++;
            if (cap > 0) {
                out[o < cap ? o : cap - 1] = '\0';
            }
            *pp = p;
            return true;
        }
        if (c == '\\') {
            p++;
            const char e = *p;
            if (e == '\0') {
                break;
            }
            p++;
            unsigned int cp = 0;
            bool have_cp = false;
            char lit = 0;
            switch (e) {
            case '"':
                lit = '"';
                break;
            case '\\':
                lit = '\\';
                break;
            case '/':
                lit = '/';
                break;
            case 'b':
                lit = '\b';
                break;
            case 'f':
                lit = '\f';
                break;
            case 'n':
                lit = '\n';
                break;
            case 'r':
                lit = '\r';
                break;
            case 't':
                lit = '\t';
                break;
            case 'u': {
                unsigned int v = 0;
                for (int k = 0; k < 4; k++) {
                    const int h = hex_val(p[k]);
                    if (h < 0) {
                        v = 0;
                        break;
                    }
                    v = (v << 4) | (unsigned int)h;
                }
                if (v != 0) {
                    p += 4;
                    if (v >= 0xD800 && v <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                        unsigned int lo = 0;
                        for (int k = 0; k < 4; k++) {
                            const int h = hex_val(p[2 + k]);
                            if (h < 0) {
                                lo = 0;
                                break;
                            }
                            lo = (lo << 4) | (unsigned int)h;
                        }
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    cp = v;
                    have_cp = true;
                }
                break;
            }
            default:
                lit = e;
                break;
            }
            if (have_cp) {
                put_utf8(out, cap, &o, cp);
            } else if (lit != 0 && o + 1 < cap) {
                out[o++] = lit;
            }
            continue;
        }
        if (o + 1 < cap) {
            out[o++] = (char)c;
        }
        p++;
    }
    *pp = p;
    return false;
}

/* 값 하나를 건너뛴다(모르는 필드용). 문자열·숫자·true/false/null·중첩 배열/객체 */
static void skip_value(const char **pp)
{
    const char *p = skip_ws(*pp);
    if (*p == '"') {
        char dummy[4];
        if (!parse_string(&p, dummy, sizeof(dummy))) {
            /* 실패해도 p는 진행된 위치 */
        }
        *pp = p;
        return;
    }
    if (*p == '{' || *p == '[') {
        const char open = *p;
        const char close = (open == '{') ? '}' : ']';
        int depth = 0;
        while (*p != '\0') {
            if (*p == '"') {
                char dummy[4];
                parse_string(&p, dummy, sizeof(dummy));
                continue;
            }
            if (*p == open) {
                depth++;
            } else if (*p == close) {
                depth--;
                if (depth <= 0) {
                    p++;
                    break;
                }
            }
            p++;
        }
        *pp = p;
        return;
    }
    while (*p != '\0' && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\n' &&
           *p != '\r') {
        p++;
    }
    *pp = p;
}

static void push_loaded(const ari_mem_item_t *it)
{
    if (it->t[0] == '\0') {
        return;
    }
    if (s_n >= ARI_MEM_MAX) {
        /* 오래된 것부터 버리고 최신 100건만 남긴다 */
        memmove(&s_items[0], &s_items[1], sizeof(ari_mem_item_t) * (size_t)(ARI_MEM_MAX - 1));
        s_n = ARI_MEM_MAX - 1;
    }
    s_items[s_n] = *it;
    s_n++;
    if (it->id >= s_next_id) {
        s_next_id = it->id + 1;
    }
}

/* buf의 JSON 배열을 읽어 s_items를 채운다 */
static void parse_items(const char *buf)
{
    const char *p = skip_ws(buf);
    if (*p != '[') {
        return;
    }
    p++;
    while (*p != '\0') {
        p = skip_ws(p);
        if (*p == ']') {
            break;
        }
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p != '{') {
            break;
        }
        p++;
        ari_mem_item_t it;
        memset(&it, 0, sizeof(it));
        while (*p != '\0') {
            p = skip_ws(p);
            if (*p == '}') {
                p++;
                break;
            }
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p != '"') {
                break;
            }
            char key[12];
            if (!parse_string(&p, key, sizeof(key))) {
                break;
            }
            p = skip_ws(p);
            if (*p == ':') {
                p++;
            }
            p = skip_ws(p);
            if (strcmp(key, "id") == 0) {
                char *endp = NULL;
                const long v = strtol(p, &endp, 10);
                if (endp != NULL && endp != p) {
                    it.id = (int)v;
                    p = endp;
                } else {
                    skip_value(&p);
                }
            } else if (strcmp(key, "t") == 0) {
                if (*p == '"') {
                    parse_string(&p, it.t, sizeof(it.t));
                } else {
                    skip_value(&p);
                }
            } else if (strcmp(key, "ts") == 0) {
                if (*p == '"') {
                    parse_string(&p, it.ts, sizeof(it.ts));
                } else {
                    skip_value(&p);
                }
            } else {
                skip_value(&p);
            }
        }
        if (it.id <= 0) {
            it.id = s_next_id;
        }
        push_loaded(&it);
    }
}

static void load_locked(void)
{
    s_n = 0;
    s_next_id = 1;
    char path[96];
    mem_file_path(path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return; /* 첫 부팅이면 파일이 아직 없다 */
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return;
    }
    const long sz = ftell(fp);
    if (sz <= 0 || sz > 256 * 1024) {
        fclose(fp);
        return;
    }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(fp);
        return;
    }
    const size_t r = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[r] = '\0';
    parse_items(buf);
    free(buf);
}

/* ---------- 저장 (임시 파일 → rename) ---------- */

static bool save_locked(void)
{
    char path[96];
    char tmp[112];
    mem_file_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    size_t len = 0;
    char *json = serialize_locked(&len);
    if (json == NULL) {
        set_err("메모리 부족으로 저장 실패");
        return false;
    }

    errno = 0;
    FILE *fp = fopen(tmp, "wb");
    if (fp == NULL) {
        set_err("파일 열기 실패: %s (errno %d)", tmp, errno);
        heap_caps_free(json);
        return false;
    }
    errno = 0;
    const size_t w = fwrite(json, 1, len, fp);
    int e = (w != len) ? errno : 0;
    errno = 0;
    const int cerr = fclose(fp);
    if (cerr != 0 && e == 0) {
        e = errno;
    }
    heap_caps_free(json);
    if (w != len || cerr != 0) {
        remove(tmp);
        set_err("기억 파일 쓰기 실패 (%u/%u바이트, errno %d)", (unsigned)w, (unsigned)len, e);
        return false;
    }

    /* 예전 파일을 치우고 임시 파일을 제자리로 옮긴다 */
    remove(path);
    if (rename(tmp, path) != 0) {
        /* rename이 막히는 파일시스템이면 직접 복사로 마무리 */
        const int re = errno;
        FILE *in = fopen(tmp, "rb");
        FILE *out = fopen(path, "wb");
        bool ok = (in != NULL && out != NULL);
        if (ok) {
            char cbuf[512];
            size_t rr;
            while ((rr = fread(cbuf, 1, sizeof(cbuf), in)) > 0) {
                if (fwrite(cbuf, 1, rr, out) != rr) {
                    ok = false;
                    break;
                }
            }
            if (fclose(out) != 0) {
                ok = false;
            }
        }
        if (in != NULL) {
            fclose(in);
        }
        remove(tmp);
        if (!ok) {
            set_err("기억 파일 교체 실패 (rename errno %d)", re);
            return false;
        }
    }
    s_last_err[0] = '\0';
    return true;
}

/* ---------- 초기화 ---------- */

void mem_store_init(void)
{
    ensure_mtx();
    lock();
    if (!s_inited) {
        memo_store_init(); /* SD카드 우선 마운트 + SPIFFS 폴백 (이미 돼 있으면 그대로) */
        if (s_items == NULL) {
            s_items = (ari_mem_item_t *)heap_caps_calloc(ARI_MEM_MAX, sizeof(ari_mem_item_t),
                                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (s_items == NULL) {
                s_items = (ari_mem_item_t *)heap_caps_calloc(ARI_MEM_MAX, sizeof(ari_mem_item_t),
                                                            MALLOC_CAP_8BIT);
            }
        }
        if (s_items != NULL) {
            load_locked();
            s_inited = true;
            char path[96];
            mem_file_path(path, sizeof(path));
            ESP_LOGI(TAG, "장기 기억 %d건 불러옴 (%s: %s)", s_n, mem_store_backend_name(), path);
            if (s_n > 0) {
                sd_log("MEM", "장기 기억 불러옴 %d건 (%s)", s_n, mem_store_backend_name());
            }
        } else {
            set_err("장기 기억 메모리 할당 실패");
        }
    }
    unlock();
}

/* ---------- 추가·삭제 ---------- */

static void now_ts(char *out, size_t len)
{
    struct tm kt;
    memset(&kt, 0, sizeof(kt));
    timesync_kst_tm(&kt);
    snprintf(out, len, "%02d-%02d %02d:%02d", kt.tm_mon + 1, kt.tm_mday, kt.tm_hour, kt.tm_min);
}

bool mem_store_add(const char *text, int *out_id)
{
    if (out_id != NULL) {
        *out_id = 0;
    }
    if (text == NULL) {
        return false;
    }
    char clean[ARI_MEM_TEXT_MAX + 1];
    const size_t n = clean_text(text, clean, sizeof(clean));
    if (n == 0) {
        set_err("기억할 내용이 비어 있습니다");
        return false;
    }

    if (!s_inited) {
        mem_store_init();
    }
    ensure_mtx();
    lock();
    if (!s_inited) {
        unlock();
        return false;
    }

    /* 완전히 같은 기억은 새로 넣지 않고 기존 id를 돌려준다 */
    for (int i = 0; i < s_n; i++) {
        if (strcmp(s_items[i].t, clean) == 0) {
            if (out_id != NULL) {
                *out_id = s_items[i].id;
            }
            unlock();
            return true;
        }
    }

    bool dropped = false;
    if (s_n >= ARI_MEM_MAX) {
        memmove(&s_items[0], &s_items[1], sizeof(ari_mem_item_t) * (size_t)(ARI_MEM_MAX - 1));
        s_n = ARI_MEM_MAX - 1;
        dropped = true;
    }

    const int id = s_next_id;
    ari_mem_item_t *it = &s_items[s_n];
    memset(it, 0, sizeof(*it));
    it->id = id;
    snprintf(it->t, sizeof(it->t), "%s", clean);
    now_ts(it->ts, sizeof(it->ts));
    s_n++;
    s_next_id = id + 1;

    if (!save_locked()) {
        /* 저장 실패 → 메모리에도 넣지 않는다 */
        s_n--;
        s_next_id = id;
        unlock();
        return false;
    }
    if (out_id != NULL) {
        *out_id = id;
    }
    unlock();
    sd_log("MEM", "장기 기억 저장 id=%d%s \"%.80s\"", id, dropped ? " (꽉 차서 가장 오래된 것 삭제)" : "",
           clean);
    ESP_LOGI(TAG, "장기 기억 저장 id=%d \"%.80s\" (총 %d건, %s)", id, clean, s_n, mem_store_backend_name());
    return true;
}

bool mem_store_del_id(int id)
{
    if (id <= 0) {
        return false;
    }
    if (!s_inited) {
        mem_store_init();
    }
    ensure_mtx();
    lock();
    if (!s_inited) {
        unlock();
        return false;
    }
    int idx = -1;
    for (int i = 0; i < s_n; i++) {
        if (s_items[i].id == id) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        unlock();
        return false;
    }
    const ari_mem_item_t removed = s_items[idx];
    memmove(&s_items[idx], &s_items[idx + 1], sizeof(ari_mem_item_t) * (size_t)(s_n - 1 - idx));
    s_n--;
    if (!save_locked()) {
        /* 저장 실패 → 되돌린다 */
        memmove(&s_items[idx + 1], &s_items[idx], sizeof(ari_mem_item_t) * (size_t)(s_n - idx));
        s_items[idx] = removed;
        s_n++;
        unlock();
        return false;
    }
    unlock();
    sd_log("MEM", "장기 기억 삭제 id=%d \"%.80s\"", id, removed.t);
    ESP_LOGI(TAG, "장기 기억 삭제 id=%d (총 %d건)", id, s_n);
    return true;
}

int mem_store_del_match(const char *keyword)
{
    char kw[ARI_MEM_TEXT_MAX + 1];
    const size_t kn = clean_text(keyword, kw, sizeof(kw));
    if (kn == 0) {
        return 0;
    }
    if (!s_inited) {
        mem_store_init();
    }
    ensure_mtx();
    lock();
    if (!s_inited) {
        unlock();
        return 0;
    }
    int removed = 0;
    for (int i = 0; i < s_n;) {
        if (contains_ci(s_items[i].t, kw)) {
            memmove(&s_items[i], &s_items[i + 1], sizeof(ari_mem_item_t) * (size_t)(s_n - 1 - i));
            s_n--;
            removed++;
        } else {
            i++;
        }
    }
    if (removed > 0) {
        if (!save_locked()) {
            ESP_LOGW(TAG, "장기 기억 삭제 저장 실패: %s", s_last_err);
        } else {
            sd_log("MEM", "장기 기억 삭제 \"%.60s\" → %d건", kw, removed);
            ESP_LOGI(TAG, "장기 기억 삭제 \"%.60s\" → %d건 (총 %d건)", kw, removed, s_n);
        }
    }
    unlock();
    return removed;
}

void mem_store_clear(void)
{
    if (!s_inited) {
        mem_store_init();
    }
    ensure_mtx();
    lock();
    if (!s_inited) {
        unlock();
        return;
    }
    const int before = s_n;
    s_n = 0;
    if (!save_locked()) {
        ESP_LOGW(TAG, "장기 기억 전체 삭제 저장 실패: %s", s_last_err);
    } else if (before > 0) {
        sd_log("MEM", "장기 기억 전체 삭제 %d건", before);
        ESP_LOGI(TAG, "장기 기억 전체 삭제 %d건", before);
    }
    unlock();
}

int mem_store_count(void)
{
    if (!s_inited) {
        mem_store_init();
    }
    lock();
    const int n = s_inited ? s_n : 0;
    unlock();
    return n;
}

int mem_store_list(ari_mem_item_t *out, int max)
{
    if (out == NULL || max <= 0) {
        return 0;
    }
    if (!s_inited) {
        mem_store_init();
    }
    lock();
    int k = 0;
    if (s_inited) {
        for (int i = s_n - 1; i >= 0 && k < max; i--) {
            out[k++] = s_items[i];
        }
    }
    unlock();
    return k;
}

size_t mem_store_format_prompt(char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return 0;
    }
    if (!s_inited) {
        mem_store_init();
    }
    ensure_mtx();
    lock();
    size_t o = 0;
    if (!s_inited || s_n == 0) {
        snprintf(buf, len, "v0.9.2 장기 기억 목록: 아직 저장된 장기 기억이 없다. ");
    } else {
        int r = snprintf(buf, len, "v0.9.2 장기 기억 목록(최신순, 총 %d건): ", s_n);
        o = (r < 0) ? 0 : ((size_t)r >= len ? len - 1 : (size_t)r);
        for (int k = 0; k < s_n && o + 8 < len; k++) {
            const ari_mem_item_t *it = &s_items[s_n - 1 - k];
            r = snprintf(buf + o, len - o, "%s[%s] %s", k ? " / " : "", it->ts, it->t);
            if (r < 0) {
                break;
            }
            if ((size_t)r >= len - o) {
                o = len - 1; /* 잘림 — NUL은 snprintf가 넣어 둔다 */
                break;
            }
            o += (size_t)r;
        }
        if (o + 4 < len) {
            r = snprintf(buf + o, len - o, ". ");
            if (r > 0 && (size_t)r < len - o) {
                o += (size_t)r;
            }
        }
    }
    buf[len - 1] = '\0';
    unlock();
    return strlen(buf);
}

/* ---------- AI 두뇌 응답 태그 처리 (v0.9.4) ---------- */

/* p가 "MEM_SAVE" 또는 "MEM_DEL"로 시작하는지(대소문자 무시). 맞으면 kind(0=SAVE,1=DEL)와 끝 포인터 */
static bool tag_name_at(const char *p, const char **after, int *kind)
{
    static const char *const names[2] = {"MEM_SAVE", "MEM_DEL"};
    for (int k = 0; k < 2; k++) {
        size_t i = 0;
        while (names[k][i] != '\0') {
            char c = p[i];
            if (c >= 'a' && c <= 'z') {
                c = (char)(c - 'a' + 'A');
            }
            if (c != names[k][i]) {
                break;
            }
            i++;
        }
        if (names[k][i] == '\0') {
            *after = p + i;
            *kind = k;
            return true;
        }
    }
    return false;
}

/* i 위치의 '['가 여는 장기 기억 태그인지 확인한다. 맞으면 닫는 ']' 위치와 안쪽 시작·내용 범위를 돌려준다. */
static bool match_tag(const char *text, size_t i, size_t n, int *kind, size_t *val_s, size_t *val_e,
                      size_t *close_pos)
{
    if (text[i] != '[') {
        return false;
    }
    size_t p = i + 1;
    while (p < n && (text[p] == ' ' || text[p] == '\t')) {
        p++;
    }
    const char *after = NULL;
    int k = 0;
    if (!tag_name_at(text + p, &after, &k)) {
        return false;
    }
    p = (size_t)(after - text);
    while (p < n && (text[p] == ' ' || text[p] == '\t')) {
        p++;
    }
    /* 반각 ':' 또는 전각 '：'(EF BC 9A) */
    if (p < n && text[p] == ':') {
        p++;
    } else if (p + 2 < n && (unsigned char)text[p] == 0xEF && (unsigned char)text[p + 1] == 0xBC &&
               (unsigned char)text[p + 2] == 0x9A) {
        p += 3;
    } else {
        return false;
    }
    const size_t vs = p;
    size_t ce = vs;
    while (ce < n && text[ce] != ']') {
        ce++;
    }
    if (ce >= n) {
        return false; /* 닫는 대괄호가 없다 — 태그로 보지 않는다 */
    }
    *kind = k;
    *val_s = vs;
    *val_e = ce;
    *close_pos = ce;
    return true;
}

int mem_store_apply_tags(char *text)
{
    if (text == NULL || text[0] == '\0') {
        return 0;
    }
    int handled = 0;
    int saved = 0;
    int deleted = 0;
    int matched_total = 0;

    size_t i = 0;
    while (text[i] != '\0') {
        const size_t n = strlen(text);
        int kind = -1;
        size_t vs = 0, ve = 0, close_pos = 0;
        if (!match_tag(text, i, n, &kind, &vs, &ve, &close_pos)) {
            i++;
            continue;
        }
        char val[ARI_MEM_TEXT_MAX + 8];
        size_t vl = ve - vs;
        if (vl >= sizeof(val)) {
            vl = sizeof(val) - 1;
            /* UTF-8 경계 — clean_text가 다시 다듬으므로 대략만 맞춘다 */
        }
        memcpy(val, text + vs, vl);
        val[vl] = '\0';
        char clean[ARI_MEM_TEXT_MAX + 1];
        const size_t cn = clean_text(val, clean, sizeof(clean));

        if (kind == 0) { /* MEM_SAVE */
            int id = 0;
            if (cn > 0 && mem_store_add(clean, &id)) {
                saved++;
            }
        } else { /* MEM_DEL */
            if (cn > 0) {
                const int d = mem_store_del_match(clean);
                if (d > 0) {
                    deleted++;
                    matched_total += d;
                } else {
                    /* 지울 기억을 못 찾았어도 태그 자체는 응답에서 지운다 */
                    sd_log("MEM", "장기 기억 삭제 검색어 \"%.60s\" → 일치 없음", clean);
                }
            }
        }
        handled++; /* 태그를 찾았으면 응답에서는 지운다 */

        /* 태그를 문자열에서 지운다(뒤를 앞으로 당김) */
        const size_t tail = n - (close_pos + 1);
        memmove(text + i, text + close_pos + 1, tail + 1);
    }

    if (handled > 0) {
        /* 태그를 지우고 남은 문장 앞뒤 공백 정리 + 두 칸 이상 공백은 한 칸으로 */
        char *src = text;
        char *dst = text;
        while (*src == ' ' || *src == '\t') {
            src++;
        }
        bool prev_sp = false;
        while (*src != '\0') {
            if (*src == ' ' || *src == '\t') {
                if (!prev_sp) {
                    *dst++ = ' ';
                }
                prev_sp = true;
            } else {
                *dst++ = *src;
                prev_sp = false;
            }
            src++;
        }
        while (dst > text && dst[-1] == ' ') {
            dst--;
        }
        *dst = '\0';

        /* 모델이 태그만 쓰고 본문을 빠뜨렸으면 짧게 안내한다 */
        if (text[0] == '\0') {
            if (saved > 0 && deleted > 0) {
                snprintf(text, ARI_MEM_TEXT_MAX, "네, 기억 정리했어요.");
            } else if (saved > 0) {
                snprintf(text, ARI_MEM_TEXT_MAX, "네, 기억했어요.");
            } else if (deleted > 0) {
                snprintf(text, ARI_MEM_TEXT_MAX, "네, 잊어버렸어요.");
            } else {
                snprintf(text, ARI_MEM_TEXT_MAX, "지울 기억을 찾지 못했어요.");
            }
        }
    }
    (void)matched_total;
    return handled;
}
