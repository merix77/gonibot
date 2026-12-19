/* v0.9.3 — SD 이사 프로필 (main/profile_store.c)
 *
 *  새 보드에 SD카드만 옮겨 꽂아도 되게 민감하지 않은 설정만 한 파일로 미러링한다.
 *   - /sdcard/gonibot_profile.json  (평평한 JSON — cJSON 없이 이 파일 안에서만 읽고 쓴다)
 *   - 담지 않는다: OpenAI API 키 · Wi-Fi SSID/비밀번호 · ntfy 토픽 (SD 평문 노출 위험)
 *   - 기억·음성메모·블랙박스·효과음·TTS 캐시는 SD에 이미 그대로 있어 SD를 옮기면 자동 복원된다.
 *   - 부팅: 프로필이 없으면 지금 설정으로 생성, 있으면 이 보드에 아직 적용 안 됨(NVS "prof_ok" 없음)일 때만 적용.
 */
#include "profile_store.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* ==== PROF_PURE_BEGIN ==== */

bool prof_path_of(const char *root, char *out, size_t cap)
{
    if (out != NULL && cap > 0) {
        out[0] = '\0';
    }
    if (root == NULL || root[0] == '\0' || out == NULL || cap == 0) {
        return false;
    }
    const int n = snprintf(out, cap, "%s/%s", root, PROF_FILE);
    return n > 0 && (size_t)n < cap;
}

size_t prof_json_escape(char *dst, size_t cap, const char *src)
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

/* "\"key\"" 다음의 ':' 위치를 찾는다. 없으면 NULL */
static const char *find_key(const char *json, const char *key)
{
    if (json == NULL || key == NULL || key[0] == '\0') {
        return NULL;
    }
    char pat[48];
    const int n = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pat)) {
        return NULL;
    }
    const char *p = strstr(json, pat);
    if (p == NULL) {
        return NULL;
    }
    p += (size_t)n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    if (*p != ':') {
        return NULL;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

bool prof_json_int(const char *json, const char *key, int *out)
{
    const char *p = find_key(json, key);
    if (p == NULL) {
        return false;
    }
    char *end = NULL;
    const long v = strtol(p, &end, 10);
    if (end == p) {
        return false;
    }
    if (out != NULL) {
        *out = (int)v;
    }
    return true;
}

static void put_utf8(char *dst, size_t cap, size_t *o, unsigned int cp)
{
    if (*o + 5 >= cap) {
        return;
    }
    if (cp < 0x80) {
        dst[(*o)++] = (char)cp;
    } else if (cp < 0x800) {
        dst[(*o)++] = (char)(0xC0 | (cp >> 6));
        dst[(*o)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        dst[(*o)++] = (char)(0xE0 | (cp >> 12));
        dst[(*o)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[(*o)++] = (char)(0x80 | (cp & 0x3F));
    }
}

bool prof_json_str(const char *json, const char *key, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    const char *p = find_key(json, key);
    if (p == NULL || *p != '"') {
        return false;
    }
    p++;
    size_t o = 0;
    while (*p != '\0' && *p != '"') {
        if (*p == '\\') {
            p++;
            switch (*p) {
            case 'n':
                if (o + 2 < cap) {
                    out[o++] = '\n';
                }
                p++;
                break;
            case 'r':
                if (o + 2 < cap) {
                    out[o++] = '\r';
                }
                p++;
                break;
            case 't':
                if (o + 2 < cap) {
                    out[o++] = '\t';
                }
                p++;
                break;
            case 'u': {
                unsigned int cp = 0;
                for (int i = 1; i <= 4; i++) {
                    const char c = p[i];
                    cp <<= 4;
                    if (c >= '0' && c <= '9') {
                        cp |= (unsigned int)(c - '0');
                    } else if (c >= 'a' && c <= 'f') {
                        cp |= (unsigned int)(c - 'a' + 10);
                    } else if (c >= 'A' && c <= 'F') {
                        cp |= (unsigned int)(c - 'A' + 10);
                    } else {
                        cp = 0xFFFD;
                        break;
                    }
                }
                put_utf8(out, cap, &o, cp);
                p += 5;
                break;
            }
            default:
                if (o + 2 < cap) {
                    out[o++] = *p;
                }
                p++;
                break;
            }
            continue;
        }
        if (o + 2 >= cap) {
            break;
        }
        out[o++] = *p++;
    }
    out[o] = '\0';
    return true;
}

/* ==== PROF_PURE_END ==== */

/* ==== PROF_DEVICE_BEGIN ==== */

#include "esp_log.h"
#include "nvs.h"

#include "app_config.h"
#include "audio.h"
#include "memo_store.h"
#include "screen_rot.h"
#include "sd_store.h"
#include "sound_pack.h"
#include "timesync.h"
#include "voice.h"

static const char *TAG = "profile";

#define NVS_KEY_PROF_OK "prof_ok"

static bool s_inited = false;
static char s_last_err[96] = "";

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_err, sizeof(s_last_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_last_err);
}

const char *profile_last_error(void)
{
    return s_last_err;
}

static void prof_path(char *out, size_t cap)
{
    prof_path_of(memo_store_root(), out, cap);
}

bool profile_init(void)
{
    s_inited = true;
    return memo_store_on_sd();
}

bool profile_exists(void)
{
    char path[96];
    prof_path(path, sizeof(path));
    struct stat st;
    return (stat(path, &st) == 0) && st.st_size > 2;
}

static bool marker_get(void)
{
    uint8_t v = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    const bool ok = (nvs_get_u8(h, NVS_KEY_PROF_OK, &v) == ESP_OK) && v != 0;
    nvs_close(h);
    return ok;
}

static void marker_set(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_u8(h, NVS_KEY_PROF_OK, 1) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

static void stamp(char *out, size_t cap)
{
    time_t now = time(NULL);
    if (now <= 0) {
        now = timesync_epoch();
    }
    struct tm t;
    if (now > 0) {
        const time_t kst = now + 9 * 3600;
        gmtime_r(&kst, &t);
        snprintf(out, cap, "%04d-%02d-%02d %02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour,
                 t.tm_min);
    } else {
        snprintf(out, cap, "시각 미동기");
    }
}

static void gather(prof_settings_t *s)
{
    memset(s, 0, sizeof(*s));
    s->vol = audio_volume_get();
    s->auto_rot = screen_rot_auto_get() ? 1 : 0;
    s->rot = screen_rot_get();
    s->rot_swap = screen_rot_swap_get() ? 1 : 0;
    s->hotword = voice_hotword_get() ? 1 : 0;
    s->bg_on = sd_bg_on_get() ? 1 : 0;
    snprintf(s->snd_alarm, sizeof(s->snd_alarm), "%s", snd_selected(SND_SLOT_ALARM));
    snprintf(s->snd_chime, sizeof(s->snd_chime), "%s", snd_selected(SND_SLOT_CHIME));
    snprintf(s->snd_wake, sizeof(s->snd_wake), "%s", snd_selected(SND_SLOT_WAKE));
}

bool profile_save(void)
{
    if (!profile_init() || !memo_store_on_sd()) {
        set_err("SD카드가 없어 프로필을 저장할 수 없습니다");
        return false;
    }
    prof_settings_t s;
    gather(&s);
    char when[32];
    stamp(when, sizeof(when));
    char ea[96], ec[96], ew[96];
    prof_json_escape(ea, sizeof(ea), s.snd_alarm);
    prof_json_escape(ec, sizeof(ec), s.snd_chime);
    prof_json_escape(ew, sizeof(ew), s.snd_wake);
    char body[768];
    const int n = snprintf(body, sizeof(body),
                           "{\n"
                           "  \"ver\": %d,\n"
                           "  \"saved\": \"%s\",\n"
                           "  \"vol\": %d,\n"
                           "  \"auto_rot\": %d,\n"
                           "  \"rot\": %d,\n"
                           "  \"rot_swap\": %d,\n"
                           "  \"hotword\": %d,\n"
                           "  \"bg_on\": %d,\n"
                           "  \"snd_alarm\": \"%s\",\n"
                           "  \"snd_chime\": \"%s\",\n"
                           "  \"snd_wake\": \"%s\"\n"
                           "}\n",
                           PROF_VER, when, s.vol, s.auto_rot, s.rot, s.rot_swap, s.hotword, s.bg_on, ea, ec, ew);
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        set_err("프로필 JSON이 너무 큽니다");
        return false;
    }
    char path[96];
    char tmp[104];
    prof_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (fp == NULL) {
        set_err("프로필 파일을 열지 못했습니다 (errno %d)", errno);
        return false;
    }
    const size_t w = fwrite(body, 1, (size_t)n, fp);
    const int ce = fclose(fp);
    if (w != (size_t)n || ce != 0) {
        remove(tmp);
        set_err("프로필 쓰기 실패");
        return false;
    }
    remove(path);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        set_err("프로필 교체 실패 (errno %d)", errno);
        return false;
    }
    marker_set();
    ESP_LOGI(TAG, "SD 프로필 저장: %s (볼륨 %d%%, 자동회전 %d, 회전 %d)", path, s.vol, s.auto_rot, s.rot);
    sd_log("PROF", "SD 프로필 저장 (vol %d, auto_rot %d, rot %d)", s.vol, s.auto_rot, s.rot);
    s_last_err[0] = '\0';
    return true;
}

static char *read_file(const char *path, size_t *out_len)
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
    if (sz <= 2 || sz > 8192) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    const size_t r = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[r] = '\0';
    if (out_len != NULL) {
        *out_len = r;
    }
    return buf;
}

bool profile_load(bool force)
{
    if (!profile_init() || !memo_store_on_sd()) {
        set_err("SD카드가 없어 프로필을 읽을 수 없습니다");
        return false;
    }
    if (!profile_exists()) {
        set_err("SD카드에 프로필이 없습니다");
        return false;
    }
    if (!force && marker_get()) {
        set_err("이 보드에는 이미 설정이 있어 자동 적용하지 않았습니다");
        return false;
    }
    char path[96];
    prof_path(path, sizeof(path));
    size_t len = 0;
    char *json = read_file(path, &len);
    if (json == NULL) {
        set_err("프로필 파일을 읽지 못했습니다");
        return false;
    }
    prof_settings_t s;
    memset(&s, 0, sizeof(s));
    int v = 0;
    if (prof_json_int(json, "vol", &v) && v >= 0 && v <= 100) {
        s.vol = v;
    } else {
        s.vol = -1;
    }
    s.auto_rot = (prof_json_int(json, "auto_rot", &v) ? (v != 0) : true) ? 1 : 0;
    s.rot = prof_json_int(json, "rot", &v) ? v : 0;
    s.rot_swap = (prof_json_int(json, "rot_swap", &v) && v != 0) ? 1 : 0;
    s.hotword = (prof_json_int(json, "hotword", &v) && v != 0) ? 1 : 0;
    s.bg_on = (prof_json_int(json, "bg_on", &v) && v != 0) ? 1 : 0;
    prof_json_str(json, "snd_alarm", s.snd_alarm, sizeof(s.snd_alarm));
    prof_json_str(json, "snd_chime", s.snd_chime, sizeof(s.snd_chime));
    prof_json_str(json, "snd_wake", s.snd_wake, sizeof(s.snd_wake));
    free(json);

    if (s.vol >= 0) {
        audio_volume_set(s.vol);
    }
    if (s.rot == 0 || s.rot == 90 || s.rot == 180 || s.rot == 270) {
        screen_rot_set(s.rot); /* 방향을 직접 고르면 자동 회전은 꺼진다 — 아래에서 다시 설정 */
    }
    screen_rot_swap_set(s.rot_swap != 0);
    screen_rot_auto_set(s.auto_rot != 0);
    sd_bg_on_set(s.bg_on != 0);
    /* 호출어는 OpenAI 키가 있어야 켜진다 — 키는 SD에 담지 않으므로 새 보드에서는 키 입력 뒤 수동 */
    if (s.hotword) {
        voice_hotword_set(true);
    }
    if (s.snd_alarm[0] != '\0' && !snd_select(SND_SLOT_ALARM, s.snd_alarm)) {
        ESP_LOGW(TAG, "프로필 알람음 없음: %s", s.snd_alarm);
    }
    if (s.snd_chime[0] != '\0' && !snd_select(SND_SLOT_CHIME, s.snd_chime)) {
        ESP_LOGW(TAG, "프로필 딩동음 없음: %s", s.snd_chime);
    }
    if (s.snd_wake[0] != '\0' && !snd_select(SND_SLOT_WAKE, s.snd_wake)) {
        ESP_LOGW(TAG, "프로필 호출음 없음: %s", s.snd_wake);
    }
    marker_set();
    ESP_LOGI(TAG, "SD 프로필 적용: 볼륨 %d%%, 자동회전 %d, 회전 %d, 반전 %d, 배경 %d", s.vol, s.auto_rot, s.rot,
             s.rot_swap, s.bg_on);
    sd_log("PROF", "SD 프로필 적용 (vol %d, auto_rot %d, rot %d, swap %d)", s.vol, s.auto_rot, s.rot,
           s.rot_swap);
    s_last_err[0] = '\0';
    return true;
}

void profile_boot_sync(void)
{
    if (!profile_init() || !memo_store_on_sd()) {
        return;
    }
    if (!profile_exists()) {
        /* 처음 SD를 쓸 때 지금 설정으로 한 번 만들어 둔다. 이후에는 웹 [SD에 설정 저장]으로 갱신 */
        if (profile_save()) {
            ESP_LOGI(TAG, "SD 프로필 생성 (현재 보드 설정)");
        }
        return;
    }
    if (!marker_get()) {
        ESP_LOGI(TAG, "새 보드로 판단 — SD 프로필을 자동 적용합니다");
        profile_load(true);
    }
}
