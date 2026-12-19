/* v0.9.3 — 커스텀 알람 벨소리·효과음 팩 (main/sound_pack.c)
 *
 *  /sdcard/sounds 에 WAV를 올려 두고 알람(기본 딩-동 2연속)·딩동 테스트·호출 응답 자리에 고른다.
 *  - 선택 값은 NVS("snd_alarm"/"snd_chime"/"snd_wake")에 저장 — 재부팅 뒤에도 유지.
 *  - 선택한 파일이 없거나 재생에 실패하면 false 를 돌려주고, 부르는 쪽(voice.c·web_server.c)이
 *    v0.9.1의 기본음(audio_play_alarm_chime / audio_play_dingdong)으로 100% 폴백한다.
 *  - 알람 자리를 고르지 않았을 때는 v0.6.6의 /sdcard/sounds/alarm.wav 가 있으면 그 파일을 쓴다(기존 동작 유지).
 *  - 업로드는 /sdcard/sounds/upload.tmp 에 받고 WAV 머리말을 검사한 뒤 rename — 반쪽 파일이 남지 않는다.
 *  - 파일 이름은 글자·숫자·'_'·'-' + ".wav" 만 허용(경로 이동·상위 폴더 차단).
 */
#include "sound_pack.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* ==== SND_PURE_BEGIN ==== */

bool snd_safe_name(const char *name)
{
    if (name == NULL) {
        return false;
    }
    const size_t n = strlen(name);
    if (n < 5 || n >= SND_NAME_MAX) {
        return false;
    }
    if (n < 4 || strcasecmp(name + n - 4, ".wav") != 0) {
        return false;
    }
    for (size_t i = 0; i + 4 < n; i++) {
        const unsigned char c = (unsigned char)name[i];
        if (isalnum(c) || c == '_' || c == '-') {
            continue;
        }
        return false;
    }
    return true;
}

bool snd_path_of(const char *dir, const char *name, char *out, size_t cap)
{
    if (out != NULL && cap > 0) {
        out[0] = '\0';
    }
    if (dir == NULL || dir[0] == '\0' || out == NULL || cap == 0 || !snd_safe_name(name)) {
        return false;
    }
    const int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

const char *snd_slot_key(snd_slot_t slot)
{
    switch (slot) {
    case SND_SLOT_ALARM:
        return "snd_alarm";
    case SND_SLOT_CHIME:
        return "snd_chime";
    case SND_SLOT_WAKE:
        return "snd_wake";
    default:
        return "";
    }
}

const char *snd_slot_label(snd_slot_t slot)
{
    switch (slot) {
    case SND_SLOT_ALARM:
        return "알람";
    case SND_SLOT_CHIME:
        return "딩동";
    case SND_SLOT_WAKE:
        return "호출";
    default:
        return "?";
    }
}

bool snd_slot_from_text(const char *text, snd_slot_t *out)
{
    if (text == NULL || out == NULL) {
        return false;
    }
    if (strcasecmp(text, "alarm") == 0) {
        *out = SND_SLOT_ALARM;
        return true;
    }
    if (strcasecmp(text, "chime") == 0 || strcasecmp(text, "dingdong") == 0) {
        *out = SND_SLOT_CHIME;
        return true;
    }
    if (strcasecmp(text, "wake") == 0) {
        *out = SND_SLOT_WAKE;
        return true;
    }
    return false;
}

/* ==== SND_PURE_END ==== */

/* ==== SND_DEVICE_BEGIN ==== */

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include "app_config.h"
#include "audio.h"
#include "sd_store.h"

static const char *TAG = "sound";

static bool s_inited = false;
static bool s_ready = false;
static char s_last_err[96] = "";
static char s_sel[SND_SLOT_COUNT][SND_NAME_MAX];
static bool s_sel_loaded = false;
static SemaphoreHandle_t s_mtx = NULL;

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_err, sizeof(s_last_err), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_last_err);
}

const char *snd_last_error(void)
{
    return s_last_err;
}

bool snd_ready(void)
{
    return s_ready && sd_store_ready();
}

const char *snd_tmp_path(void)
{
    return SND_TMP_FILE;
}

bool snd_default_name(char *out, size_t cap, uint32_t seq)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    const int n = snprintf(out, cap, "sound_%06u.wav", (unsigned)seq);
    return n > 0 && (size_t)n < cap;
}

static void load_selection(void)
{
    if (s_sel_loaded) {
        return;
    }
    s_sel_loaded = true;
    memset(s_sel, 0, sizeof(s_sel));
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    for (int i = 0; i < SND_SLOT_COUNT; i++) {
        char buf[SND_NAME_MAX];
        size_t len = sizeof(buf);
        if (nvs_get_str(h, snd_slot_key((snd_slot_t)i), buf, &len) == ESP_OK) {
            snprintf(s_sel[i], sizeof(s_sel[i]), "%s", buf);
        }
    }
    nvs_close(h);
}

bool snd_init(void)
{
    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    load_selection();
    if (s_inited) {
        return s_ready;
    }
    s_inited = true;
    if (!sd_store_ready()) {
        s_ready = false;
        return false;
    }
    (void)mkdir(SND_DIR, 0777);
    struct stat st;
    if (stat(SND_DIR, &st) != 0 || !S_ISDIR(st.st_mode)) {
        set_err("효과음 폴더를 만들지 못했습니다");
        s_ready = false;
        return false;
    }
    s_ready = true;
    return true;
}

/* /api/info 가 자주 부르므로 3초 캐시 (업로드·삭제·선택 때 무효화) */
static int64_t s_count_ms = 0;
static int s_count_val = 0;

int snd_count(void)
{
    const int64_t now = esp_timer_get_time() / 1000;
    if (s_count_ms != 0 && (now - s_count_ms) < 3000 && now >= s_count_ms) {
        return s_count_val;
    }
    int n = 0;
    snd_list(NULL, 0, &n);
    s_count_val = n;
    s_count_ms = now;
    return n;
}

int snd_list(snd_item_t *out, int max, int *total_out)
{
    if (total_out != NULL) {
        *total_out = 0;
    }
    if (!snd_init() || !snd_ready()) {
        return 0;
    }
    const snd_slot_t slots[SND_SLOT_COUNT] = {SND_SLOT_ALARM, SND_SLOT_CHIME, SND_SLOT_WAKE};
    DIR *d = opendir(SND_DIR);
    if (d == NULL) {
        return 0;
    }
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!snd_safe_name(de->d_name)) {
            continue; /* upload.tmp 등은 목록에서 뺀다 */
        }
        if (out != NULL && n >= max) {
            n++;
            continue;
        }
        char path[SND_NAME_MAX + 24];
        if (!snd_path_of(SND_DIR, de->d_name, path, sizeof(path))) {
            continue;
        }
        struct stat st;
        if (out != NULL) {
            memset(&out[n], 0, sizeof(out[n]));
            snprintf(out[n].name, sizeof(out[n].name), "%s", de->d_name);
            out[n].size = (stat(path, &st) == 0 && st.st_size > 0) ? (uint32_t)st.st_size : 0;
            out[n].used_alarm = (strcmp(s_sel[slots[0]], de->d_name) == 0);
            out[n].used_chime = (strcmp(s_sel[slots[1]], de->d_name) == 0);
            out[n].used_wake = (strcmp(s_sel[slots[2]], de->d_name) == 0);
        }
        n++;
    }
    closedir(d);
    if (total_out != NULL) {
        *total_out = n;
    }
    return (out == NULL) ? 0 : (n < max ? n : max);
}

bool snd_select(snd_slot_t slot, const char *name)
{
    if (slot < 0 || slot >= SND_SLOT_COUNT) {
        return false;
    }
    if (!snd_init()) {
        return false;
    }
    const bool clear = (name == NULL || name[0] == '\0' || strcasecmp(name, "default") == 0);
    if (!clear) {
        if (!snd_safe_name(name)) {
            set_err("허용되지 않는 파일 이름입니다");
            return false;
        }
        char path[SND_NAME_MAX + 24];
        struct stat st;
        if (!snd_path_of(SND_DIR, name, path, sizeof(path)) || stat(path, &st) != 0 || st.st_size <= 44) {
            set_err("파일을 찾지 못했습니다: %s", name);
            return false;
        }
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        set_err("NVS를 열지 못했습니다");
        return false;
    }
    esp_err_t e;
    if (clear) {
        e = nvs_erase_key(h, snd_slot_key(slot));
        if (e == ESP_ERR_NVS_NOT_FOUND) {
            e = ESP_OK;
        }
    } else {
        e = nvs_set_str(h, snd_slot_key(slot), name);
    }
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    if (e != ESP_OK) {
        set_err("선택을 저장하지 못했습니다 (%s)", esp_err_to_name(e));
        return false;
    }
    snprintf(s_sel[slot], sizeof(s_sel[slot]), "%s", clear ? "" : name);
    ESP_LOGI(TAG, "%s 효과음 선택: %s", snd_slot_label(slot), clear ? "기본음" : name);
    return true;
}

const char *snd_selected(snd_slot_t slot)
{
    if (slot < 0 || slot >= SND_SLOT_COUNT) {
        return "";
    }
    load_selection();
    return s_sel[slot];
}

bool snd_play(snd_slot_t slot)
{
    if (slot < 0 || slot >= SND_SLOT_COUNT) {
        return false;
    }
    load_selection();
    if (!snd_init() || !snd_ready()) {
        return false;
    }
    char name[SND_NAME_MAX];
    snprintf(name, sizeof(name), "%s", s_sel[slot]);
    /* 슬롯을 고르지 않았으면 고정 파일 이름을 찾는다 — 알람은 v0.6.6의 legacy alarm.wav,
     * v0.9.6은 호출도 /sdcard/sounds/wake.wav 가 있으면 그것을 쓴다(snd_seed_defaults가 만드는 파일). */
    if (name[0] == '\0' && (slot == SND_SLOT_ALARM || slot == SND_SLOT_WAKE)) {
        const char *legacy_name = (slot == SND_SLOT_ALARM) ? "alarm.wav" : "wake.wav";
        char legacy[SND_NAME_MAX + 24];
        struct stat st;
        if (snd_path_of(SND_DIR, legacy_name, legacy, sizeof(legacy)) && stat(legacy, &st) == 0 &&
            st.st_size > 44) {
            snprintf(name, sizeof(name), "%s", legacy_name);
        }
    }
    if (name[0] == '\0') {
        return false;
    }
    char path[SND_NAME_MAX + 24];
    if (!snd_path_of(SND_DIR, name, path, sizeof(path))) {
        return false;
    }
    if (audio_play_wav_file(path)) {
        return true;
    }
    ESP_LOGW(TAG, "효과음 재생 실패(%s): %s → 기본음 폴백", name, audio_last_error());
    return false;
}

bool snd_delete(const char *name)
{
    if (!snd_init() || !snd_ready() || !snd_safe_name(name)) {
        return false;
    }
    char path[SND_NAME_MAX + 24];
    if (!snd_path_of(SND_DIR, name, path, sizeof(path))) {
        return false;
    }
    const bool ok = (remove(path) == 0);
    if (ok) {
        /* 그 파일을 쓰던 슬롯은 기본음으로 되돌린다 */
        for (int i = 0; i < SND_SLOT_COUNT; i++) {
            if (strcmp(s_sel[i], name) == 0) {
                snd_select((snd_slot_t)i, NULL);
            }
        }
        s_count_ms = 0;
        ESP_LOGI(TAG, "효과음 삭제: %s", name);
    } else if (errno != ENOENT) {
        set_err("삭제 실패: %s (errno %d)", name, errno);
    }
    return ok;
}

bool snd_install_tmp(const char *name)
{
    if (!snd_init() || !snd_ready() || !snd_safe_name(name)) {
        return false;
    }
    char path[SND_NAME_MAX + 24];
    if (!snd_path_of(SND_DIR, name, path, sizeof(path))) {
        return false;
    }
    remove(path);
    if (rename(SND_TMP_FILE, path) != 0) {
        remove(SND_TMP_FILE);
        set_err("업로드 파일을 옮기지 못했습니다 (errno %d)", errno);
        return false;
    }
    s_count_ms = 0;
    ESP_LOGI(TAG, "효과음 저장: %s", name);
    return true;
}

/* v0.9.6: 부팅 때 1회 — SD /sdcard/sounds 에 내장 전환 차임 3종을 WAV 파일로 만들어 둔다.
 *  파일이 이미 있으면 건드리지 않는다(사용자가 PC·웹에서 바꿔 끼운 파일 보존).
 *  이렇게 파일이 있으면 audio.c의 cue_play_sd_file()·snd_play()가 SD 파일을 먼저 재생하고,
 *  파일을 지우거나 재생에 실패하면 내장 차임 합성으로 폴백한다. */
void snd_seed_defaults(void)
{
    if (!snd_init() || !snd_ready()) {
        return;
    }
    static const char *const names[] = {"wake.wav", "think.wav", "reply.wav"};
    bool made = false;
    for (int i = 0; i < 3; i++) {
        char path[SND_NAME_MAX + 24];
        if (!snd_path_of(SND_DIR, names[i], path, sizeof(path))) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) == 0 && st.st_size > 44) {
            continue; /* 이미 있으면 그대로 (사용자 파일 보존) */
        }
        if (audio_write_cue_wav(i, path)) {
            made = true;
            ESP_LOGI(TAG, "기본 전환 차임 생성: %s", names[i]);
        } else {
            ESP_LOGW(TAG, "기본 전환 차임 생성 실패: %s (%s)", names[i], audio_last_error());
        }
    }
    if (made) {
        s_count_ms = 0; /* 다음 목록 조회에서 바로 보이게 */
    }
}
