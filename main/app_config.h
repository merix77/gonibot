#pragma once

/*
 * 고니봇 v2.0.15 — 통합 빌드 (마감 분석 듣기 전용 버튼 · 외출 빈 방 침입 알림 · 아침 움직임 브리핑 폴백)
 *  - v2.0.15: ① [마감 분석 듣기] 전용 버튼 + 즉시 Gist 재조회 — status_client closing_date·closing_text·closing_audio_url
 *              선택 필드(BODY_MAX 8192 → 16384 · status_client_refresh_now(timeout_ms)), brief_player_play_closing()
 *              (팝업 "오늘 마감 분석" + closing_audio_url WAV 1회 — 귀가 환영 welcome_* 와 완전 분리), POST /api/closing/play.
 *              ② 출근 후 빈 방 침입 알림(away_alert.c) — 30분 무움직임 빈 방 확정 뒤 확실한 움직임(score >= 45 또는 active 연속 3틱)
 *              → 전용 태스크가 ntfy JSON publish 로 폰 푸시(명령 수신 토픽과 분리된 알림 전용 토픽 — ntfy_topic 에서 자동 파생
 *              gonibot-alert-<suffix> 또는 NVS alert_topic) · away_mode(auto 08:30~19:59 · on · off) · 쿨다운 600초 · POST /api/alert/test.
 *              ③ 수면 판정 없이도 아침(06:00~11:59 KST) 확실한 움직임이면 오늘 브리핑 1회 자동 재생(폴백, BRIEF_FALLBACK_* · brief_player_wake_briefing).
 *              ④ csi_motion.c s_empty 조기 해제 버그는 v2.0.13 csi_welcome_step 에서 이미 수정됨을 확인(추가 수정 없음).
 *              나머지 기능은 v2.0.14 그대로.
 *  - v2.0.14: 수면 진입 1틱 리셋 버그 수정(순수 함수 csi_quiet_step — 0.2초짜리 튐은 유예 10초, 큰 움직임 70+ 3초는 즉시 리셋) ·
 *             24시간 타임라인 5분 슬롯을 단순 평균 대신 1초(5틱) 창 평균의 최댓값으로 저장(csi_timeline_step) ·
 *             .log 다운로드 Content-Disposition 스택 댕글링 포인터 수정(send_file_stream hdr 함수 스코프) ·
 *             충전·USB 연결 배터리 색상 샴페인 골드 통일(초록색 제거, 번개 유지 — clock_hud_draw_battery_state).
 *             나머지 기능은 v2.0.13 그대로.
 *  - v2.0.13: 귀가 환영 s_empty 조기 해제 버그 수정 — 빈 방에서 20~44 점수가 먼저 오면 후보 창(60초)을 열어 s_empty 를
 *             유지하고, 창 안에 45점 또는 15초 연속 active 면 발동, 아니면 해제(csi_welcome_step 순수 함수).
 *             나머지 기능은 v2.0.12 그대로.
 *  - v2.0.12: 잠꼬대 클립 재생 %2F 오류 수정(서버 디코딩 + 클라이언트 응답 검사) · 이어 녹음 마감 2초 → 6초 ·
 *             문턱 이상 1초(50조각) 미만 단발 잡음 버림(sleep_rec_keep_clip) · 전체 연속 듣기 버튼.
 *             나머지 기능은 v2.0.11 그대로.
 *  - v2.0.11: 잠꼬대 녹음 오감지 차단(마이크 열기 직후 25조각 폐기 · 0.2초 연속 감지) · 수면 해제(기상) 버튼 ·
 *             귀가 환영 20:00~23:59 · 자동 수면 진입 00:00~05:59 · 아침 기상 30초 멈춤 허용 ·
 *             수면 밝기 1~100% · 수면 중 터치/버튼 10초 밝기 부스트 · 충전선 연결 표시 · 무드등 제거 ·
 *             status BODY_MAX 8192. 나머지 기능은 v2.0.10 그대로.
 *  - v2.0.10: 우상단 SD카드 아이콘 → 배터리 아이콘(가로 윤곽선 + 양극 돌기 + 잔량 막대 + % 라벨,
 *             평소 샴페인 골드 #D4AE5F · 20% 이하 빨강 #FF453A · 수치 없음 --% 회색 #666666),
 *             SD 표시는 배터리 아래 작은 5각 별(★ · 정상 골드 / 미인식 회색). 나머지 기능은 v2.0.9 그대로.
 *  - 집(내 방)에서만 쓰는 탁상시계 + Wi-Fi CSI 모션·수면·기상 감지 + 아침 브리핑 1회 낭독 + ntfy 알림
 *  - v2.0.9: 실물 36mm(377px) 아날로그 스윕 시계 모드(clk_mode=1) — 25fps 소수초 연속 보간 바늘,
 *            3시 사이클로프스 실시간 날짜(342,237 · clk_dx/clk_dy ±30px), SD /sdcard/clock/dial.rgb565
 *            (466×466 RGB565 LE · 434,312 B) 웹 업로드 다이얼, 없으면 코드로 그린 무로고 기본 다이얼.
 *  - 아리(음성비서·LLM·STT·TTS·알람·타이머)와 부가 모듈은 모두 제거됐다.
 *
 * NVS 단일 네임스페이스("gonibot") 규칙
 *  - 절대 nvs_erase_all() 을 부르지 않는다. (집 Wi-Fi 슬롯이 함께 지워진다)
 *  - 보존 키: ssid, pass, s0~s2_ssid/pass, epoch, st_url, rot, rot_swap, auto_rot2,
 *            vol, spk_eq, brief_hash, night_mode, ntfy_topic
 *  - v2 새 키: csi_en, csi_sens, v2opt, br_day, br_sleep, brief_play, rec_en, rec_thr
 *  - v2.0.9 시계 키 (아리 정리 대상 아님): clk_mode(0 디지털 / 1 아날로그 36mm), clk_dx, clk_dy(날짜 위치 ±30px)
 *  - 아리 구데이터 정리(/api/ari/cleanup)가 개별 nvs_erase_key()로 지우는 키 15개:
 *      oai_key, hotword, alarms, bg_on, eye_theme, tts_model, tts_voice, llm_prov, gem_key,
 *      groq_key, tavily_key, llm_model, chk_date, chk_bits, prof_ok
 */

/* 빌드 시 CMake가 VERSION 파일에서 주입한다. (fallback) */
#ifndef FW_VERSION
#define FW_VERSION "2.0.24"
#endif

#define FW_NAME "고니봇"

/* 기상 감지 때 오늘 날짜(briefing_date) 브리핑이면 1회 자동 낭독한다. 0이면 아침 자동 낭독 없음. */
#define BRIEF_AUTOPLAY 1

/* Wi-Fi 설정용 SoftAP */
#define AP_SSID     "GoniBot-Setup"
#define AP_IP       "192.168.4.1"
#define AP_PASSWORD "gonibot1234"

/* GitHub 저장소 (원클릭 OTA용, 공개 저장소) */
#define GH_OWNER      "merix77"
#define GH_REPO       "gonibot"
#define GH_LATEST_API "https://api.github.com/repos/merix77/gonibot/releases/latest"
#define GH_OTA_URL    "https://github.com/merix77/gonibot/releases/latest/download/gonibot-app.bin"

/* 마감·납품 알림 + 아침 브리핑 + ntfy 토픽 (비공개 Gist RAW, 5분마다 폴링)
 *  선택 필드: briefing_text, briefing_audio_url, briefing_date("YYYY-MM-DD"), ntfy_topic,
 *            welcome_date("YYYY-MM-DD"), welcome_text, welcome_audio_url (v2.0.6 귀가 환영) */
#define STATUS_URL_DEFAULT \
    "https://gist.githubusercontent.com/merix77/d2eea9080c5b8b17ae58efa64f22921d/raw/gonibot-status.json"

/* ---------- NVS ---------- */
#define NVS_NAMESPACE       "gonibot"
#define NVS_KEY_SSID        "ssid"
#define NVS_KEY_PASS        "pass"
#define NVS_KEY_TIME        "epoch"
#define NVS_KEY_STATUS_URL  "st_url"
#define NVS_KEY_ROT         "rot"
#define NVS_KEY_ROT_SWAP    "rot_swap"
#define NVS_KEY_AUTO_ROT2   "auto_rot2"
#define NVS_KEY_VOL         "vol"
#define NVS_KEY_SPK_EQ      "spk_eq"
#define NVS_KEY_BRIEF_HASH  "brief_hash"
#define NVS_KEY_NIGHT_MODE  "night_mode"
#define NVS_KEY_NTFY_TOPIC  "ntfy_topic"

/* v2 새 키 (아리 정리 대상 아님 — 계속 보존) */
#define NVS_KEY_CSI_EN      "csi_en"
#define NVS_KEY_CSI_SENS    "csi_sens"
#define NVS_KEY_V2OPT       "v2opt"      /* u32 비트마스크: bit0 mood(무드등) bit1 home(귀가 환영) bit2 wake_boost bit3 show_summary bit4 brief_wake */
#define NVS_KEY_BR_DAY      "br_day"     /* 평소 백라이트 % (10~100, 기본 100) */
#define NVS_KEY_BR_SLEEP    "br_sleep"   /* 수면 중 백라이트 % (v2.0.11: 1~100 확장 · 기본 5) */
#define NVS_KEY_BRIEF_PLAY  "brief_play" /* 마지막으로 기상 브리핑을 읽은 날짜 "YYYY-MM-DD" */
#define NVS_KEY_REC_EN      "rec_en"     /* v2.0.7: 잠꼬대 녹음 ON/OFF (u8, 기본 1) — 아리 정리 대상 아님 */
#define NVS_KEY_REC_THR     "rec_thr"    /* v2.0.7: 잠꼬대 녹음 소리 감지 민감도 10~100 (u8, 기본 70) */
#define NVS_KEY_CLK_MODE    "clk_mode"   /* v2.0.9: 시계 모드 u8 — 0 디지털(기본) · 1 아날로그 36mm 스윕 */
#define NVS_KEY_CLK_DX      "clk_dx"     /* v2.0.9: 날짜창 위치 미세조정 X (i8, -30~+30 px, 기본 0) */
#define NVS_KEY_CLK_DY      "clk_dy"     /* v2.0.9: 날짜창 위치 미세조정 Y (i8, -30~+30 px, 기본 0) */
/* v2.0.15: 외출(출근 후 빈 방) 침입 알림 — 키가 없으면 기본값(AUTO 08:30~19:59 · 쿨다운 600초 · 토픽 자동 파생)으로 안전하게 동작 */
#define NVS_KEY_AWAY_MODE   "away_mode"   /* u8: 0 auto(기본) · 1 on · 2 off */
#define NVS_KEY_AWAY_START  "away_start"  /* u32: 자동 감시 시작 (KST 분, 기본 510 = 08:30) */
#define NVS_KEY_AWAY_END    "away_end"    /* u32: 자동 감시 끝 (KST 분 포함, 기본 1199 = 19:59) */
#define NVS_KEY_AWAY_COOL   "away_cool"   /* u32: 쿨다운 초 (60~3600, 기본 600) */
#define NVS_KEY_ALERT_TOPIC "alert_topic" /* str: 알림 전용 ntfy 토픽 (비면 ntfy_topic 에서 자동 파생) */
/* v2.0.21: 수면 세션 스냅샷은 SD 파일(SD_SLEEP_SNAP_FILE) — PSRAM 스택 csi_task 에서 NVS 호출 금지(패닉 원인).
 * 자동 기상 시각(u32 KST 분, 기본 480=08:00)만 NVS. (v2.0.20 의 slp_snap NVS blob 은 더 이상 쓰지 않는다) */
#define NVS_KEY_WAKE_MIN    "wake_min"

/* v2opt 비트 */
#define V2OPT_MOOD          (1u << 0) /* #2 야간 화장실 케어 주황빛 무드등 10% */
#define V2OPT_HOME          (1u << 1) /* #7 귀가 환영 모드 */
#define V2OPT_WAKE_BOOST    (1u << 2) /* #8 큰 움직임 피크 시 화면 5초 30% */
#define V2OPT_SHOW_SUMMARY  (1u << 3) /* 기상 후 시계에 수면 점수 요약 표시 */
#define V2OPT_BRIEF_WAKE    (1u << 4) /* 기상 시 오늘 브리핑 1회 자동 낭독 */
/* v2.0.11: 야간 화장실 케어 무드등(V2OPT_MOOD) 제거 — 기본값에서 빼고 csi_motion.c 에서는 기존 NVS bit0 가 켜져 있어도 무시 */
#define V2OPT_DEFAULT       (V2OPT_HOME | V2OPT_WAKE_BOOST | V2OPT_SHOW_SUMMARY | V2OPT_BRIEF_WAKE)

/* ---------- 자동 회전 (QMI8658 6축 IMU, 주소 0x6B, 공유 I2C GPIO14/15) ---------- */
#define IMU_I2C_ADDR       0x6B
#define IMU_WHO_AM_I       0x05
#define AUTOROT_PERIOD_MS   200
#define AUTOROT_HOLD_MS     600
#define AUTOROT_ENTER_G     0.60f
#define AUTOROT_RELEASE_G   0.35f

/* ---------- 스피커 (ES8311, brief_player.c) ---------- */
#define AUDIO_VOL_DEFAULT   70
#define AUDIO_SOFT_GAIN_MAX_Q8 896 /* 볼륨 100%에서 ×3.5 (볼륨 비례 소프트 게인) */
#define AUDIO_TONE_RATE     16000  /* 내장 효과음(딩동·비프) 샘플레이트 16kHz 16bit mono */
#define AUDIO_WAV_BUF_MAX   (2500 * 1024) /* PSRAM WAV 다운로드 상한 (약 52초 @24kHz 16bit) */
#define AUDIO_PCM_CHUNK     4096          /* 재생 조각 버퍼 (PSRAM) */

/* 스피커 저음 컷 EQ (NVS "spk_eq", 기본 ON) */
#define SPK_HPF_CUTOFF_HZ   250.0f
#define SPK_HPF_Q           0.7071f
#define SPK_PRESENCE_HZ     3000.0f
#define SPK_PRESENCE_Q      0.9f
#define SPK_PRESENCE_DB     2.0f

/* ---------- 옆면 물리 버튼 (Waveshare 보드 스키매틱 KEYS) ---------- */
#define BTN_VOL_PLUS_GPIO   18 /* Key3 "+/KEY" (active low) — 짧게 볼륨 +10 */
#define BTN_VOL_MINUS_GPIO  0  /* Key2 "BOOT/-" (active low) — 짧게 볼륨 -10 */
#define BTN_PWR_GPIO        16 /* Key1 "PWR" (active high) — 짧게 재생 중단·시계 복귀 */
#define BTN_VOL_STEP        10
#define BTN_PWR_SHORT_MAX_MS 1500
#define BTN_POLL_MS         20
#define BTN_DEBOUNCE_MS     40
#define PWR_DEDUPE_MS       800
#define VOLUME_OSD_MS       2000

/* ---------- 화면 밝기 ---------- */
#define BRIGHT_DAY_DEFAULT   100
#define BRIGHT_SLEEP_DEFAULT 5
#define BRIGHT_NIGHT_PCT     18  /* 자동 야간모드 23:00~07:00 (0% 금지) */
#define BRIGHT_WAKE_BOOST    30  /* #8 큰 움직임 피크 부스트 30% */
#define BRIGHT_MOOD_PCT      10  /* #2 화장실 케어 주황빛 10% (v2.0.11 무드등 제거 — csi_motion 에서 더 이상 켜지 않음) */
#define BRIGHT_TOUCH_BOOST_MIN 70 /* v2.0.11: 수면 중·아침 조작 밝기 부스트 최소 70% (기본 밝기가 더 밝으면 기본 밝기) */
#define TOUCH_BOOST_MS       10000 /* v2.0.11: 수면 중 화면 터치·옆 버튼 입력 → 10초 동안 기본 밝기(최소 70%) 부스트 */
#define CHARGING_POPUP_MS    3000  /* v2.0.11: 충전선 새 연결 순간 '충전 연결' 짧은 팝업 (수면 중에는 무음) */

/* ---------- Wi-Fi CSI 모션·수면 (csi_motion.c) ---------- */
#define CSI_BOOT_DELAY_MS     15000   /* v2.0.1: 부팅 후 이만큼 지나야 CSI 하드웨어를 켠다 — 웹 UI·OTA·AP 설정 통로 확보 */
#define CSI_PING_PERIOD_MS    50      /* 게이트웨이에 UDP 1바이트를 보내 ICMP 응답 패킷을 만든다 (약 20pps) */
#define CSI_SENS_DEFAULT      60      /* 민감도 10~100 */
#define CSI_TICK_MS           200     /* 모션 점수 계산 주기 */
#define CSI_ACTIVE_ON         35      /* 이 점수 이상이면 움직임 있음 */
#define CSI_ACTIVE_OFF        24      /* 이 아래로 내려가야 움직임 없음 (히스테리시스) */
#define CSI_PEAK_BOOST_SCORE  70      /* #8 큰 움직임 피크 */

#define SLEEP_QUIET_SCORE     12      /* 이 점수 아래 = 조용함 */
#define SLEEP_QUIET_MIN       15      /* 밤에 이만큼 연속 조용하면 잠든 것으로 판정 (분) */
#define SLEEP_QUIET_GRACE_S   10      /* v2.0.14: 문턱 이상(>=12)이 이만큼 '연속' 이어져야 조용 타이머 리셋 — 짧은 전파 튐·뒤척임 유예 (초) */
#define SLEEP_QUIET_BIG_RESET_S 3     /* v2.0.14: 큰 움직임(>= CSI_PEAK_BOOST_SCORE 70)이 이만큼 연속이면 즉시 리셋 (초) */
#define CSI_TL_WIN_TICKS      5       /* v2.0.14: 타임라인 1초 창 = 200ms × 5틱 — 5분 슬롯에는 창 평균의 최댓값을 저장 */
#define SLEEP_START_HOUR      0       /* v2.0.11: 취침 판정 시작 시각 00:00 (밤새 20~23시에도 수면 모드로 빠지지 않는다) */
#define SLEEP_START_END_HOUR  6       /* 취침 판정 끝 시각 06:00 (00:00~05:59) — 반드시 (h >= START && h < END) 로 검사 */
#define WAKE_START_HOUR       6       /* v2.0.20: 아침 기상 창 시작 06:00 */
#define WAKE_END_HOUR         12      /* v2.0.20: 아침 기상 창 끝 12:00 (이후는 60초 규칙) */
#define WAKE_MOTION_SEC       180     /* v2.0.24: 아침 창 누적 활성 움직임 기상 기준 45초→180초(3분) 복원 (v2.0.20 완화 되돌림) */
#define WAKE_AUTO_DEFAULT_MIN 480     /* v2.0.20: 자동 기상 지정 시각 기본 08:00 (KST 분, 웹 설정 가능) */
#define WAKE_AUTO_MIN_MIN     360     /* 자동 기상 시각 하한 06:00 */
#define WAKE_AUTO_MAX_MIN     660     /* 자동 기상 시각 상한 11:00 */
#define SLEEP_SNAP_MAX_H      16      /* v2.0.20: 스냅샷 세션이 이보다 오래되면 무시 (시간) */
#define SLEEP_SNAP_PERIOD_S   60      /* v2.0.20: 수면 중 스냅샷 주기 저장 간격 (초) */
#define CSI_FAILSAFE_PANIC_MAX 3      /* v2.0.21: 연속 패닉이 이 횟수에 닿을 때만 CSI 페일세이프 OFF (1~2회는 자동 복구) */
#define CSI_FAILSAFE_STABLE_S 600     /* v2.0.21: CSI 켜진 채 이만큼 안정 구동하면 연속 패닉 카운터 리셋 (초) */
#define CSI_FAILSAFE_RETRY_S  1800    /* v2.0.21: 페일세이프 OFF 후 이만큼 지나면 CSI 1회 자동 재시도 (초) */
#define CSI_HW_WARMUP_S       60      /* v2.0.21: CSI 하드웨어 시작 직후 빈 방 확정·귀가 환영·외출 알림 보류 (초) */
#define WAKE_PAUSE_MAX_S      30      /* v2.0.11: 기상 판정 중 30초 이하 짧은 멈춤은 리셋하지 않고 허용 (초과 시 리셋) */
#define TOSS_SCORE            25      /* 뒤척임 점수 문턱 */
#define TOSS_GAP_MIN          5       /* 뒤척임 간 최소 간격 (분) */
#define AWAKEN_MOTION_MIN     2       /* 수면 중 이만큼 연속 움직임 = 중간 각성 (분) */
#define AWAKEN_GAP_MIN        10      /* 중간 각성 간 최소 간격 (분) */
#define MOOD_LAMP_HOLD_S      60      /* 무드등이 마지막 움직임 뒤 켜져 있는 시간 (초) */
#define HOME_EMPTY_MIN        30      /* 이만큼 무움직임이면 빈 방 (분) */
#define HOME_WELCOME_SCORE    45      /* 빈 방 첫 큰 움직임 문턱 */
#define HOME_WELCOME_START_HOUR 20    /* v2.0.11: 귀가 환영 20:00~23:59 KST (h >= 20 && h < 24) */
#define HOME_WELCOME_END_HOUR   24
#define HOME_COOLDOWN_MIN     10      /* 귀가 환영 재발동 최소 간격 (분) */
/* v2.0.13: 빈 방에서 20~44 점수가 먼저 와도 s_empty 를 바로 끄지 않는 후보 창 (csi_welcome_step) */
#define HOME_WELCOME_WINDOW_S 60      /* 후보 창 유지 시간 (초) — 이 안에 45점이면 발동, 넘기면 해제 */
#define HOME_WELCOME_ACTIVE_S 15      /* 후보 창 안에서 active 가 이만큼 연속이면 살살 들어와도 귀가로 본다 (초) */
#define HOME_WELCOME_CANCEL_S 5       /* 후보 중 이만큼 조용하면 후보 취소 — 빈 방·마지막 움직임 유지 (초) */
/* v2.0.6 귀가 환영 팝업 유지 시간 (ms) — 팝업 본문에 마감 안내·매출 분석·내일 날씨 표시 */
#define WELCOME_POPUP_MS      30000
#define WAKE_BOOST_MS         5000    /* #8 부스트 유지 5초 */
#define TOSS_MAX              99

/* ---------- v2.0.15 마감 분석 듣기 (웹 버튼 전용 · 즉시 Gist 재조회) ---------- */
#define CLOSING_POPUP_MS              30000 /* 팝업 제목 "오늘 마감 분석" 유지 시간 (ms) */
#define STATUS_CLOSING_REFRESH_WAIT_MS 9000 /* [마감 분석 듣기] 즉시 Gist 재조회 최대 대기 (ms) */

/* ---------- v2.0.15 아침 움직임 브리핑 폴백 (수면 판정 없이도 06:00~11:59 KST 확실한 움직임이면 오늘 브리핑 1회) ---------- */
#define BRIEF_FALLBACK_START_HOUR  6   /* 06:00 */
#define BRIEF_FALLBACK_END_HOUR    12  /* 11:59 까지 (h >= 6 && h < 12) — 00:00~05:59 수면 시간대에는 절대 재생 안 함 */
#define BRIEF_FALLBACK_SCORE       22  /* v2.0.20: 이 점수 이상이 연속 BRIEF_FALLBACK_SCORE_TICKS 틱 (45에서 완화) */
#define BRIEF_FALLBACK_SCORE_TICKS 5  /* 200ms x 5 = 1초 유지 */
#define BRIEF_FALLBACK_ACTIVE_TICKS 3  /* 또는 active 연속 3틱 (200ms × 3 ≈ 0.6초) */

/* ---------- ntfy 알림 수신 (ntfy_rx.c) ---------- */
#define NTFY_HOST           "https://ntfy.sh"
#define NTFY_TOPIC_LEN      64
#define NTFY_TOPIC_BUF      (NTFY_TOPIC_LEN + 8)
#define NTFY_SOURCE_NAME    "gonibot"
#define NTFY_ALERT_REPEATS  3         /* 딩동 → WAV 기본 3회 반복 (본문 JSON repeats 정수 1~5 로 덮어쓸 수 있음, 그 밖은 기본값 유지) */
#define NTFY_ALERT_REPEATS_MAX 5      /* v2.0.22: 본문 JSON repeats 허용 상한 */
#define NTFY_POPUP_MS       30000     /* 알림 팝업 30초 뒤 시계 자동 복귀 */
#define NTFY_RX_STACK       10240     /* v2.0.2: PSRAM 스택 우선(TLS·SD 로그만, NVS/플래시 쓰기 없음) · 실패 시 내부 SRAM 폴백 */

/* ---------- v2.0.15 외출(출근 후 빈 방) 침입 알림 (away_alert.c) ----------
 *  - 빈 방(AWAY_ALERT_EMPTY_MIN 30분 무움직임) 확정 뒤 확실한 움직임(score >= AWAY_ALERT_SCORE 45 또는 active 연속 3틱 ≈ 0.6초)이면
 *    전용 태스크가 ntfy.sh JSON publish 로 폰 푸시(제목 "고니봇 방 움직임 감지", 본문 "HH:MM 빈 방에서 움직임이 감지됐습니다 (점수 N)").
 *  - 알림 전용 토픽은 ntfy_topic 에서 자동 파생(gonibot-<suffix> → gonibot-alert-<suffix>) 또는 NVS alert_topic 으로 직접 지정.
 *    명령 수신 토픽(ntfy_topic)과 절대 같지 않다(자기 알림 루프 방지).
 *  - 모드: auto(기본, AWAY_ALERT_START_MIN_DEFAULT 08:30 ~ AWAY_ALERT_END_MIN_DEFAULT 19:59 KST) / on(항상) / off(끄기).
 *  - 쿨다운 AWAY_ALERT_COOLDOWN_SEC_DEFAULT 600초(10분) — 같은 침입으로 연달아 울리지 않는다. */
#define AWAY_ALERT_MODE_AUTO     0
#define AWAY_ALERT_MODE_ON       1
#define AWAY_ALERT_MODE_OFF      2
#define AWAY_ALERT_MODE_DEFAULT  AWAY_ALERT_MODE_AUTO
#define AWAY_ALERT_START_MIN_DEFAULT 510   /* 08:30 */
#define AWAY_ALERT_END_MIN_DEFAULT   1199  /* 19:59 (포함) */
#define AWAY_ALERT_COOLDOWN_SEC_DEFAULT 600
#define AWAY_ALERT_COOLDOWN_SEC_MIN 60
#define AWAY_ALERT_COOLDOWN_SEC_MAX 3600
#define AWAY_ALERT_EMPTY_MIN      30    /* 이만큼 무움직임이면 빈 방 (분) */
#define AWAY_ALERT_MOTION_MIN_SCORE 20  /* 빈 방 움직임 후보 최소 점수 (csi_welcome_step 과 동일) */
#define AWAY_ALERT_SCORE          45    /* 확실한 움직임 — 이 이상이면 1틱이라도 발송 후보 */
#define AWAY_ALERT_STREAK_TICKS   3     /* active 연속 3틱(200ms × 3 ≈ 0.6초)도 확실한 움직임 */
#define AWAY_ALERT_CANDIDATE_TIMEOUT_S 15 /* 약한 움직임만 이만큼 지속되면 사람 있음으로 보고 빈 방 해제 (초) */
#define AWAY_ALERT_QUIET_RESET_S  5     /* 후보 중 이만큼 조용하면 후보 취소 (초) */
#define AWAY_ALERT_QUEUE_LEN      4
#define AWAY_ALERT_TASK_STACK     10240 /* PSRAM 스택 우선(HTTPS·SD 로그만, NVS 쓰기 없음) · 실패 시 내부 SRAM 폴백 */

/* ---------- v2.0.7 잠꼬대 자동 녹음 (sleep_rec.c · /sdcard/sleep_rec/YYYY-MM-DD/HHMMSS.wav) ----------
 *  - 잠듬 감지(enter_sleep) 때부터 기상 판정(finalize_report_at_wake)까지, 소리가 문턱 이상이면 클립을 저장한다.
 *  - 16kHz 16-bit mono PCM WAV · 앞 2초 프리롤(PSRAM 링) · 뒤 6초 조용하면 마감 · 최대 60초 · 문턱 이상 1초 미만 잡음 버림.
 *  - 보관은 하루치(오늘 날짜 폴더)만 — 새 잠듬 시작/부팅 후 날짜 유효 시 오래된 날짜 폴더 삭제. */
#define SLEEP_REC_RATE         16000            /* 샘플레이트 Hz (16kHz 16-bit mono = 32,000 B/s) */
#define SLEEP_REC_PREROLL_SEC  2                /* 앞 2초 프리롤 (PSRAM 링 버퍼) */
#define SLEEP_REC_POST_SEC     6                /* v2.0.12: 소리가 잦아든 뒤 6초 조용하면 클립 마감 (잠깐 끊긴 잠꼬대 병합) */
#define SLEEP_REC_MAX_SEC      60               /* 클립 1개 최대 60초 */
#define SLEEP_REC_MIN_SEC      1                /* 1초 미만 클립은 버림 */
#define SLEEP_REC_MAX_FILES    200              /* 날짜 폴더당 클립 안전 상한 */
#define SLEEP_REC_SENS_DEFAULT 70               /* 소리 감지 민감도 기본 (10~100, 높을수록 작은 소리도 잡음) */
#define SLEEP_REC_SENS_MIN     10
#define SLEEP_REC_SENS_MAX     100
#define SLEEP_REC_CHUNK_FRAMES 320              /* 20ms @16kHz 조각 (640B) */
#define SLEEP_REC_DISCARD_CHUNKS 25             /* v2.0.11: ES7210 마이크 열기 직후 0.5초(25조각) 팝 노이즈 폐기 */
#define SLEEP_REC_LOUD_CHUNKS  10               /* v2.0.11: 문턱 이상이 0.2초(10조각) 연속일 때만 녹음 START */
#define SLEEP_REC_MIN_LOUD_CHUNKS 25            /* v2.0.20: 클립 저장 최소 문턱 이상 0.5초(25조각, 기존 1.0초에서 완화) — 단발 잡음 자동 폐기 */
#define SLEEP_REC_KEEP_DAYS   3                 /* v2.0.20: 잠꼬대 클립 보관 일수 (오늘·어제·그제) */
#define SLEEP_REC_GAIN_DB      33.0f            /* ES7210 입력 게인 (v0.4.7 검증값) */
#define SLEEP_REC_STACK        8192             /* 녹음 태스크 스택 — PSRAM 우선, 실패 시 내부 SRAM 폴백 */

/* ---------- SD카드 경로 (128GB FAT32, /sdcard) ---------- */
#define SD_ROOT             "/sdcard"
#define SD_SLEEP_REC_DIR    "/sdcard/sleep_rec"
#define SD_SLEEP_DIR        "/sdcard/sleep"
#define SD_SLEEP_SNAP_FILE  "/sdcard/sleep/session.bin" /* v2.0.21: 수면 세션 스냅샷 (SD — PSRAM 스택에서 NVS 금지) */
#define SD_SLEEP_SNAP_TMP   "/sdcard/sleep/session.tmp"
#define SD_WELCOME_DAY_FILE "/sdcard/sleep/welcome_day.txt" /* v2.0.23: 귀가 환영 자동 재생 날짜 (SD — csi_task PSRAM 스택에서 NVS 금지) */
#define SD_BRIEF_PLAYED_FILE "/sdcard/briefing/played.date" /* v2.0.21: 브리핑 재생 날짜 (SD — audio_task PSRAM 스택) */
#define SD_BRIEF_DIR        "/sdcard/briefing"
#define SD_BRIEF_FILE       "/sdcard/briefing/today.wav"
#define SD_BRIEF_META       "/sdcard/briefing/today.date"
#define SD_CONFIG_DIR       "/sdcard/config"
#define SD_SETTINGS_FILE    "/sdcard/config/settings.json"
#define SD_LOGS_DIR         "/sdcard/logs"
#define SD_LOG_KEEP_DAYS    30
#define SD_LOG_MAX_BYTES    (2 * 1024 * 1024) /* 하루 로그 2MB 넘으면 .1로 로테이션 */

/* ---------- v2.0.9 아날로그 시계 다이얼 (SD 업로드) ----------
 *  /sdcard/clock/dial.rgb565 — 466×466 RGB565 LE · 정확히 434,312 B (실물 36mm 다이얼 377px 을 466 캔버스 정중앙에).
 *  웹 업로드(POST /api/clock/dial)는 dial.tmp 로 받은 뒤 rename 으로 교체한다. */
#define SD_CLOCK_DIR        "/sdcard/clock"
#define SD_CLOCK_DIAL       "/sdcard/clock/dial.rgb565"
#define SD_CLOCK_DIAL_TMP   "/sdcard/clock/dial.tmp"
#define CLOCK_DIAL_SIZE     (466 * 466 * 2) /* 434,312 B — 466×466×2 (RGB565 LE) */

/* 표시 문자열 */
#define TEXT_WIFI_OK    "Wi-Fi"
#define TEXT_WIFI_SETUP "SETUP"
