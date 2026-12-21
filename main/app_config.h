#pragma once

/* 빌드 시 CMake가 VERSION 파일에서 주입한다. (fallback) */
#ifndef FW_VERSION
#define FW_VERSION "0.9.14"
#endif

/* v0.4.15: 새 아침 브리핑이 도착해도 스스로 읽지 않는다(사용자: "자동으로읽지마 잠깨니까").
 *  웹 [브리핑 듣기]·음성 명령으로만 들린다. 다시 자동 낭독을 쓰려면 1로 바꾼다. */
#define BRIEF_AUTOPLAY 0

#define FW_NAME "고니봇"

/* Wi-Fi 설정용 SoftAP */
#define AP_SSID     "GoniBot-Setup"
#define AP_IP       "192.168.4.1"
#define AP_PASSWORD "gonibot1234"

/* GitHub 저장소 (원클릭 OTA용, 공개 저장소) */
#define GH_OWNER      "merix77"
#define GH_REPO       "gonibot"
#define GH_LATEST_API "https://api.github.com/repos/merix77/gonibot/releases/latest"
#define GH_OTA_URL    "https://github.com/merix77/gonibot/releases/latest/download/gonibot-app.bin"

/* 마감·납품 알림 상태 (비공개 Gist RAW, 5분마다 폴링)
 *  - 저장소가 공개라 최소 요약(매장명·날짜·거래처·건수·중량)만 담는다. 금액·원가 없음.
 *  - 선택 필드: "briefing_text" (아침 브리핑 글), "briefing_audio_url" (브리핑 WAV 주소)
 *  - 웹 페이지에서 다른 주소로 바꾸면 NVS "st_url"에 저장되고 그 주소를 쓴다. */
#define STATUS_URL_DEFAULT \
    "https://gist.githubusercontent.com/merix77/d2eea9080c5b8b17ae58efa64f22921d/raw/gonibot-status.json"

/* v0.7.0 — 비공개 Gist 시세·매출 요약 (gonibot-prices.json)
 *  ── v0.7.0 구 스키마(약 1.5KB): {"u":"12-19 10:55", "p":[[품명,원/kg,입고일]..], "d":[[거래처,품목,납품단가,원가,마진율]..],
 *              "s":{"j":[제일 소매 누적,일수,일평균,목표,달성률%,{일:매출}], "g":[가맥집 누적,일수,일평균,{일:매출}], "dm":납품 별도 합계}}
 *  ── v0.9.0 시트 4곳 전체 스키마(64KB 이내, 15~60KB): "u" 기준 시각, "p" 매입원장 품목별 요약
 *              (n,v,o,st,lp,pp,ld,cnt,w,avg_w,box_kg), "d" 활성 거래처별 납품단가·원가·마진율·작업내용/비고,
 *              "dl" 11~12월 납품장부 전체 [날짜,거래처,품목,kg,단가,금액,계산서상태,발행일,입금상태,비고],
 *              "s":{"j":{tot,days,avg,goal,pct,nov,rows}, "g":{tot,days,avg,nov,rows}, "dm", "dm_nov"}
 *              두 스키마 모두 그대로 받아 gpt-4o-mini가 직접 읽는다(하위 호환 100%).
 *  - 1차: GitHub Gist API(인증 불필요, 5분 주기 12회/시간 — 60회/시간 제한 대비 여유) 한 번으로
 *         files["gonibot-prices.json"]["content"]를 바로 꺼낸다 (raw CDN 404·캐시 지연 방지).
 *  - 2차 폴백: API가 실패하면 raw Gist URL을 직접 받는다.
 *  - 본문은 PSRAM 64KB 버퍼(현재/수신)에 두고 gpt-4o-mini 시스템 프롬프트에 원문 그대로 주입한다(audio.c).
 *  - SD카드(/sdcard)가 마운트돼 있으면 gonibot_prices.json으로 백업 저장하고, 없으면 PSRAM 캐시만 유지한다. */
#define GIST_API_URL \
    "https://api.github.com/gists/d2eea9080c5b8b17ae58efa64f22921d"
#define PRICES_URL_DEFAULT \
    "https://gist.githubusercontent.com/merix77/d2eea9080c5b8b17ae58efa64f22921d/raw/gonibot-prices.json"
/* v0.9.0: 시트 4곳 전체 JSON(15~60KB) 수용 — 8KB → 64KB ×2(현재/수신, 둘 다 PSRAM 8MB). */
#define PRICES_BODY_MAX     65536            /* gonibot-prices.json 본문 상한 (64KB, 시트 4곳 전체 JSON) */
/* v0.9.0: Gist API 응답은 본문 JSON이 문자열로 이스케이프돼 들어가고 개정 history 메타가 붙는다 — 48KB → 128KB. */
#define PRICES_API_BODY_MAX (128 * 1024)     /* Gist API 응답 전체 (메타·history·이스케이프 본문 포함) */
#define SD_PRICES_FILE     "/sdcard/gonibot_prices.json"
#define SD_PRICES_TMP      "/sdcard/gonibot_prices.tmp"

/* NVS — Wi-Fi는 최대 3슬롯(s0_ssid/s0_pass … s2_ssid/s2_pass) */
#define NVS_NAMESPACE     "gonibot"
#define NVS_KEY_SSID      "ssid"   /* v0.1.0 단일 슬롯: 슬롯 0으로 자동 이전 */
#define NVS_KEY_PASS      "pass"
#define NVS_KEY_TIME      "epoch"  /* 마지막 시각 (전원 재투입 시 복원) */
#define NVS_KEY_STATUS_URL "st_url" /* v0.3.0: 알림 JSON 주소 (없으면 STATUS_URL_DEFAULT) */
#define NVS_KEY_ROT       "rot"    /* v0.3.0: 화면 방향 0/90/180/270 (없으면 0) */
#define NVS_KEY_ROT_SWAP  "rot_swap" /* v0.4.1: 자동 회전 90°↔270° 반전 (없으면 OFF) */
#define NVS_KEY_AUTO_ROT  "auto_rot" /* v0.4.0: 자동 회전 (v0.4.7부터 읽지 않음 — 아래 AUTO_ROT2로 이전) */
#define NVS_KEY_AUTO_ROT2 "auto_rot2" /* v0.4.7: 자동 회전 설정 (없으면 ON — v0.4.6까지 auto_rot=0이었어도 1회 ON으로 시작) */
#define NVS_KEY_VOL       "vol"    /* v0.4.0: 스피커 볼륨 0~100 (없으면 70) */
#define NVS_KEY_OAI_KEY   "oai_key" /* v0.4.0: OpenAI API 키 (없으면 비활성) */
#define NVS_KEY_HOTWORD   "hotword" /* v0.4.0: 상시 호출어 (v0.4.16부터 호출어는 "아리야"/"아리아", 없으면 OFF) */
#define NVS_KEY_BRIEF_HASH "brief_hash" /* v0.4.0: 마지막으로 읽어 준 브리핑 해시 */
#define NVS_KEY_ALARMS    "alarms" /* v0.6.5: 보드 자체 알람·타이머 슬롯 blob (최대 8개, 재부팅 후 유지) */
#define NVS_KEY_BG_ON     "bg_on"  /* v0.6.6: 탁상시계 배경 이미지(/sdcard/bg/wallpaper.bin) 적용 ON/OFF */
#define NVS_KEY_EYE_THEME "eye_theme" /* v0.9.7: 눈 테마 0=EMO(기본) 1=미니 2=오렌지(클래식) — 없으면 EMO */
#define NVS_KEY_NIGHT_MODE "night_mode" /* v0.9.7: 자동 야간 밝기 낮춤 23:00~07:00 ON/OFF (없으면 ON) */
#define NVS_KEY_SPK_EQ    "spk_eq"   /* v0.9.8: 스피커 저음 컷 EQ(250Hz HPF + 프레즌스 + 소프트 리미터) u8 1=ON(기본) 0=OFF */
#define NVS_KEY_TTS_MODEL "tts_model" /* v0.9.8: OpenAI TTS 모델 "tts-1"(기본) | "tts-1-hd" */
#define NVS_KEY_TTS_VOICE "tts_voice" /* v0.9.8: OpenAI TTS 성우 (기본 alloy, tts-1/tts-1-hd 공식 9종만) */

/* v0.4.0 — 자동 회전 (QMI8658 6축 IMU, 주소 0x6B, 공유 I2C GPIO14/15)
 * v0.4.7: 기본값 ON. 화면 방향을 직접 고르면(auto off) NVS "auto_rot2"=0 으로 저장된다. */
#define IMU_I2C_ADDR      0x6B
#define IMU_WHO_AM_I      0x05
#define AUTOROT_PERIOD_MS 200   /* 가속도 읽기 주기 */
#define AUTOROT_HOLD_MS   600   /* 새 방향이 이만큼 유지되면 전환 */
#define AUTOROT_ENTER_G   0.60f /* 전환 판단 임계값 (중력 성분, g) */
#define AUTOROT_RELEASE_G 0.35f /* 이 아래(거의 평평)면 현재 방향 유지 */

/* v0.4.0 — ES8311 스피커 + ES7210 마이크 */
#define AUDIO_VOL_DEFAULT 70
/* v0.4.13: 체감 음량을 키우는 소프트웨어 디지털 게인. 볼륨 100%에서 ×2.4 (Q8: 256 = ×1.0)
 *  - ESP-IDF esp_codec_dev 기본 볼륨 곡선은 0~100% = -50~0dB(하드웨어 게인 보정 후 DAC +3.6dB)라
 *    최대여도 작다. 재생 PCM에 int32 곱 + 소프트 니/클램프로 게인을 더한다.
 * v0.6.2: "네, 주인님!"·AI 답변·음성메모 WAV가 브리핑보다 작다는 피드백 → 상한을 ×2.4(614)에서 ×3.5(896)로
 *  약 1.46배 올렸다(볼륨 70%에서 ×2.75, 기존 ×1.98). 소프트 니 문턱도 75% → 87.5%로 올리고 문턱 위는 32767에 점근하는 소프트 새터레이터로 눌러(기울기 연속) 찢어짐은 줄였다. */
#define AUDIO_SOFT_GAIN_MAX_Q8 896

/* v0.6.2 — 옆면 물리 버튼 2개로 스피커 볼륨 조절 (Waveshare 보드 스키매틱 KEYS 블록 기준)
 *  - Key3 "+/KEY"  = GPIO18 (active low, 외부 10K 풀업 R18): 짧게 → 볼륨 +10 · 1초 이상 길게 → 녹음 시작/중지(기존 KEY3 기능)
 *  - Key2 "BOOT/-" = GPIO0  (active low, 외부 10K 풀업 R9) : 짧게 → 볼륨 -10
 *    (GPIO0는 리셋 때만 부트 모드용 스트래핑 핀 — 평소에는 입력으로 읽기만 한다)
 * v0.6.3 — 가운데 물리 버튼 Key1 "PWR" = GPIO16(SYS_OUT, active high): 짧게 누르면 시계 모드로 복귀
 *    회로(스키매틱 KEYS 블록): Key1을 누르면 PWRON(AXP2101 30번 핀, 내부 100k 풀업 to VINT)이 GND로 당겨지고
 *    RP6 510R → T1(BSS138 N-MOSFET) 게이트(R11 1K)가 LOW가 된다. T1 소스 GND · 드레인 SYS_OUT은
 *    R8 10K로 VCC3V3에 풀업 → GPIO16. 안 누르면 게이트 HIGH → T1 ON → GPIO16 LOW,
 *    누르면 게이트 LOW → T1 OFF → GPIO16 HIGH (active high, NuttX 보드 문서와 동일).
 *    AXP2101은 PWRON 짧은 누름(IRQLEVEL 기본 1.5s 미만)에 INTSTS2(0x49) bit3 PKEY Short Press IRQ(RW1C)만 세우고
 *    전원은 유지한다. 길게 누르기(OFFLEVEL 기본 6s) 전원 꺼짐은 AXP2101 하드웨어 기능을 그대로 둔다(설정 레지스터 0x27/0x22 미변경). */
#define BTN_VOL_PLUS_GPIO  18 /* Key3 "+/KEY"  */
#define BTN_VOL_MINUS_GPIO 0  /* Key2 "BOOT/-" */
#define BTN_PWR_GPIO       16 /* Key1 "PWR" (SYS_OUT → 게이트 T1 경유, active high) */
#define BTN_VOL_STEP       10 /* 한 번 누를 때 볼륨 ±10 (0~100 범위) */
#define BTN_LONG_PRESS_MS  1000 /* "+/KEY"를 이만큼 누르고 있으면 녹음 시작/중지 */
#define BTN_PWR_SHORT_MAX_MS 1500 /* PWR를 이 안에 떼면 짧은 누름(시계 복귀) — AXP2101 IRQLEVEL 기본 1.5s와 동일 */
#define VOLUME_OSD_MS      2000 /* 소리 크기 바를 띄워 두는 시간 */
/* v0.4.13: TTS·URL WAV를 통째로 PSRAM에 받은 뒤 재생할 때의 버퍼 상한 (약 52초 @24kHz 16bit) */
#define AUDIO_WAV_BUF_MAX (2500 * 1024)
#define AUDIO_MIC_GAIN_DB 33.0f /* v0.4.7: 30→33dB (2~3m 원거리 수음. ES7210 PGA는 0~37.5dB, 3dB 단계) */
#define AUDIO_REC_RATE    16000 /* 16kHz 16bit mono WAV */
#define AUDIO_REC_MAX_SEC 10    /* 최대 녹음 길이 (약 10초, PSRAM 320KB) */
#define VOICE_WAKE_REC_SEC 8    /* "아리야" 호출 후 명령 녹음 최대 길이 */

/* v0.4.0 — OpenAI (키는 웹에서 입력해 NVS "oai_key"에만 저장. 저장소·코드에 절대 넣지 않는다)
 * v0.9.4: 듣기 모델 whisper-1(2027-02-26 종료 예정) → gpt-transcribe. 응답은 기본 json({"text":...})이라
 *         기존 파서 그대로 쓴다. gpt-transcribe는 language 대신 languages를 받으므로 language는 보내지 않고
 *         prompt(한국어 힌트)로 언어를 잡는다. 말하기(TTS)는 tts-1 그대로 — v0.9.3 SD 캐시도 그대로 활용한다. */
#define OAI_STT_URL   "https://api.openai.com/v1/audio/transcriptions"
#define OAI_TTS_URL   "https://api.openai.com/v1/audio/speech"
#define OAI_STT_MODEL "gpt-transcribe"
#define OAI_TTS_MODEL "tts-1"
#define OAI_TTS_VOICE "alloy"
#define OAI_KEY_MAX   200

/* v0.9.8 — 스피커 음질 소프트웨어 업그레이드 + TTS 모델·성우 선택 (NVS "spk_eq" · "tts_model" · "tts_voice")
 *  - 초소형 1W 내장 스피커가 재생 못 하는 250Hz 이하 저음을 2차 버터워스 하이패스(미분음)로 깎아
 *    콘 떨림·웅웅거림·찌그러짐을 줄이고, 약 3kHz +2dB 프레즌스로 목소리를 또렷하게, 소프트 리미터로 부드럽게 잡는다.
 *  - 짧은 차임·알람·부팅 비프(play_tone 등)는 저음 비프가 사라지지 않도록 EQ 대상에서 뺀다(WAV 음성·재생 경로만).
 *  - TTS 모델은 tts-1(기본·빠름·저렴) / tts-1-hd(고음질·약간 더 부드러움).
 *  - 성우는 tts-1·tts-1-hd가 공식 지원하는 9종만: alloy(기본) ash coral echo fable onyx nova sage shimmer
 *    (ballad·verse·marin·cedar는 tts-1/tts-1-hd에서 지원하지 않아 넣지 않는다 — OpenAI 공식 문서 2026-12 기준). */
#define TTS_MODEL_DEF      OAI_TTS_MODEL
#define TTS_VOICE_DEF      OAI_TTS_VOICE
#define TTS_MODEL_MAX      16
#define TTS_VOICE_MAX      16
#define TTS_VARIANT_MAX    40  /* "tts-1-hd/shimmer" — tts_cache 키 변이(model+voice) 문자열 */
#define SPK_HPF_CUTOFF_HZ  250.0f  /* 초소형 스피커 저음 컷 (2차 버터워스, Q=0.7071) */
#define SPK_HPF_Q          0.7071f
#define SPK_PRESENCE_HZ    3000.0f /* 또렷함 미세 보정 (신중하게 +2dB만) */
#define SPK_PRESENCE_Q     0.9f
#define SPK_PRESENCE_DB    2.0f
/* 웹 [테스트 멘트 재생] — 두 문구 모두 240B 이하라 TTS SD 캐시 대상이 된다(같은 문구 재생은 API 호출 0) */
#define AUDIO_TEST_PHRASE_1 "안녕하세요, 주인님. 스피커 소리 테스트입니다. 오늘도 좋은 하루 보내세요."
#define AUDIO_TEST_PHRASE_2 "지금은 스피커 음질 비교입니다. 낮은 웅웅거림은 줄이고, 목소리는 또렷하고 부드럽게 들려드립니다."

/* v0.5.0 — 보드 내 즉석 음성 비서: "아리야" 호출 뒤 말한 내용을 두뇌(LLM)로 답하고 TTS로 읽어 준다.
 *  (정육 원가·마진 계산은 1근=600g, 판매가 기준 마진율 포함 — 시스템 프롬프트는 audio.c)
 * v0.9.4: gpt-4o-mini(2027-01-14 종료 예정) → gpt-5.4-mini. 추론 모델이라
 *  - temperature는 보내지 않고(미지원 위험), thinking은 reasoning_effort "none"으로 끈다.
 *  - 상한은 max_tokens가 아니라 max_completion_tokens(추론 토큰 포함)를 쓴다. */
#define OAI_CHAT_URL   "https://api.openai.com/v1/chat/completions"
#define OAI_CHAT_MODEL "gpt-5.4-mini"
#define AI_CHAT_TOKENS_OAI 400    /* gpt-5.4-mini max_completion_tokens (2~3문장 답변 + 여유) */

/* v0.9.4 — AI 두뇌·듣기 엔진 선택 (main/ai_engine.c/.h)
 *  - 두뇌: OpenAI gpt-5.4-mini(기본) 또는 Gemini 무료(gemini-helium, OpenAI 호환 엔드포인트).
 *    Gemini는 2026-12-18 GA. 무료 티어 포함·reasoning_effort "minimal"(거의 끄기)까지 지원하고,
 *    Gemini 3·4 모델은 thinking을 완전히 끌 수 없어 "minimal"로 둔다(입력은 무료 정책상 학습에 쓰일 수 있음).
 *  - 듣기: OpenAI gpt-transcribe(기본) 또는 Groq whisper-large-v3-turbo(무료·초고속, groq_key 넣으면 자동).
 *  - 말하기: OpenAI tts-1 그대로(oai_key 필요).
 *  - Gemini 호출이 429·네트워크·키 오류로 실패하고 oai_key가 있으면 조용히 gpt-5.4-mini로 1회 폴백한다.
 *  - 키는 전부 NVS에만 저장하고 웹에는 "설정됨 (끝 4자리)"만 보여 준다. */
#define NVS_KEY_LLM_PROV  "llm_prov"   /* "openai" | "gemini" (없으면 gem_key 유무로 자동) */
#define NVS_KEY_GEM_KEY   "gem_key"    /* Gemini API 키 (Google AI Studio) */
#define NVS_KEY_GROQ_KEY  "groq_key"   /* Groq API 키 (선택 — 있으면 듣기를 Groq로) */
#define NVS_KEY_TAVILY_KEY "tavily_key" /* v0.9.6: Tavily 검색 API 키 (무료 월 1,000건, 선택) */
#define NVS_KEY_LLM_MODEL "llm_model"  /* 모델 ID 직접 지정 (비어 있으면 provider 기본값) */
#define AI_KEY_MAX   200
#define AI_MODEL_MAX 64
#define GEM_CHAT_URL   "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions"
/* v0.9.5: Gemini 네이티브 generateContent — Google 검색 그라운딩(google_search)을 쓸 수 있는 경로.
 *  OpenAI 호환 엔드포인트는 google_search 그라운딩을 지원하지 않는다(2026-12 공식 문서·포럼).
 *  무료 티어 등에서 그라운딩이 거부(400/403/429)되면 audio.c가 바로 일반 Gemini(OpenAI 호환)로 폴백한다. */
#define GEM_NATIVE_URL_FMT "https://generativelanguage.googleapis.com/v1beta/models/%s:generateContent"
#define GEM_CHAT_MODEL "gemini-helium"
#define AI_CHAT_TOKENS_GEM 2048   /* thinking 몫까지 넉넉히 — 작으면 빈 문자열이 올 수 있다 */
/* 듣기(Groq) — OpenAI 호환 /audio/transcriptions. 무료 티어에서도 whisper-large-v3-turbo를 쓸 수 있고 한국어가 좋다. */
#define GROQ_STT_URL   "https://api.groq.com/openai/v1/audio/transcriptions"
#define GROQ_STT_MODEL "whisper-large-v3-turbo"
/* v0.9.6: Tavily 무료 실시간 검색 (월 1,000건, 카드 불필요) — POST /search.
 *  무료 Gemini(gemini-helium)는 google_search 그라운딩이 막혀 있어, 실시간 질문만 Tavily로 찾아
 *  요약·스니펫 3줄을 시스템 프롬프트에 붙인 뒤 평소 두뇌(Gemini/OpenAI)로 답한다.
 *  키가 없거나 실패·타임아웃이면 기존 대화 경로를 그대로 탄다(대화를 막지 않는다). */
#define TAVILY_URL     "https://api.tavily.com/search"
#define TAVILY_TIMEOUT_MS 9000

/* v0.4.0 — 음성메모 저장 (SPIFFS 파티션 "storage")
 * v0.4.8: SPIFFS에는 폴더(mkdir)가 없다(esp_spiffs의 mkdir는 ENOTSUP). 그래서 메모를
 *         하위 폴더가 아닌 마운트 뿌리(/storage/memo_NNNN.wav)에 바로 둔다.
 *         (v0.4.0~0.4.7은 /storage/memos 폴더를 만들려다 실패해 메모 저장이 늘 실패했다)
 * v0.5.0: FAT32 SD카드가 꽂혀 있으면 BSP의 SDMMC 1bit(GPIO2 CLK/1 CMD/3 D0)로 /sdcard에
 *         먼저 마운트하고 메모·호출 응답 캐시를 SD카드에 저장한다. SD카드가 없을 때만 SPIFFS로 폴백. */
#define MEMO_PARTITION   "storage"
#define MEMO_MOUNT_POINT "/storage"
#define MEMO_DIR         MEMO_MOUNT_POINT
#define MEMO_MAX_FILES   3 /* v0.4.13: 4 → 3 (SPIFFS 여유 확보 — ENOSPC 방지) */
#define MEMO_MAX_FILES_SD 1000 /* v0.5.0: SD카드는 최근 20건 → v0.6.6: 1000건까지 보관(사실상 무제한, 여유 50MB 밑이면 오래된 것 정리) */
#define MEMO_SD_MIN_FREE (50 * 1024 * 1024) /* v0.6.6: SD카드 메모 저장 뒤 이만큼은 남겨 둔다 (부족하면 오래된 메모부터 정리) */
#define MEMO_WEB_LIST_MAX 30 /* v0.6.6: 웹 제어판 메모 목록에 보여 줄 최신 건수 */
#define MEMO_TEXT_MAX    512
#define MEMO_SPACE_HEADROOM (256 * 1024) /* v0.4.13: 8KB → 256KB (저장 전 여유 바이트, SPIFFS GC 고려) */

/* v0.9.3 — SD카드 음성 녹음 메모 보관함 (main/voice_memo.c/.h)
 *  "음성 메모"·"녹음해"·"녹음 시작"·"메모 녹음"이라고 말하면 최대 120초를
 *  /sdcard/voice_memos/YYYYMMDD_HHMMSS.wav (표준 PCM WAV 16kHz·16bit·mono)로 녹음한다.
 *  말이 끝나고 VOICE_MEMO_END_SILENCE_MS(3.5초) 조용하면 자동 저장, 말이 없으면 4초 뒤 취소.
 *  SD카드가 없으면(SPIFFS 폴백) 장문 WAV를 쓰지 않고 "SD카드가 연결되어 있지 않아요"로 거절한다. */
#define VOICE_MEMO_MAX_SEC        120  /* 최대 녹음 길이 (안전 상한) */
#define VOICE_MEMO_END_SILENCE_MS 3500 /* 발화 뒤 이만큼 조용하면 자동 종료·저장 */
#define VOICE_MEMO_NO_SPEECH_MS   4000 /* 아무 말도 없으면 이만큼 뒤 취소 */

/* v0.9.2 — 아리 장기 기억 (main/memory_store.c/.h)
 *  - 사장님이 말로 가르쳐 준 사실·선호·말투를 JSON 한 파일로 저장한다.
 *    SD카드가 마운트돼 있으면 /sdcard/ari_memory.json, 아니면 SPIFFS 폴백(/storage/ari_memory.json).
 *  - 파일 형식: [{"id":1,"t":"목전지 1박스는 약 18.7kg","ts":"12-19 14:00"}] (최대 100건, 항목당 200바이트 UTF-8)
 *  - 다음 질문마다 gpt-4o-mini 시스템 프롬프트에 최신순으로 주입한다(audio.c).
 *  - 말로 저장/삭제: 응답의 [MEM_SAVE: ...] / [MEM_DEL: ...] 태그를 실행하고 지운 뒤 본문만 TTS로 읽는다.
 *  - 웹 제어판 「🧠 아리 장기 기억」 카드: GET /api/memories · POST /api/memories · POST /api/memories/del */
#define ARI_MEM_MAX      100 /* 최대 보관 건수 (넘으면 가장 오래된 것부터 정리) */
#define ARI_MEM_TEXT_MAX 200 /* 항목당 최대 UTF-8 바이트 */
#define ARI_MEM_TS_MAX   16  /* "12-19 14:00" */
#define ARI_MEM_FILE     "ari_memory.json"

/* v0.4.8 — "아리야" 호출에 말로 대답("네, 주인님! 말씀하세요.").
 *  부팅 뒤 한 번만 TTS로 받아 저장소(SD카드 /sdcard/wake_reply_master2.wav, 없으면 /storage/wake_reply_master2.wav)에
 *  캐시하고, 호출될 때는 캐시를 바로 재생한다.
 *  v0.4.16: 호출어가 "아리야/아리아"로 바뀌어도 응답 문구와 캐시는 그대로다.
 *  v0.5.0: 경로를 고정 매크로 대신 memo_store_cache_path(WAKE_REPLY_NAME)로 만든다(SD 우선).
 *  v0.6.0: 응답 문구를 "네, 말씀하세요!" → "네, 주인님!"으로 바꾸고, SD카드/SPIFFS에 남아 있던
 *          예전 문구 캐시(wake_reply.wav)를 다시 쓰지 않도록 파일 이름도 wake_reply_master.wav로 바꿨다.
 *  v0.6.3: 응답 문구를 "네, 주인님! 말씀하세요."로 바꾸고, 보드에 이미 캐시된 wake_reply_master.wav를
 *          다시 쓰지 않도록 파일 이름을 wake_reply_master2.wav로 바꿨다(처음 부팅 때 새 문구를 TTS로 받아 저장). */
#define WAKE_REPLY_TEXT  "네, 주인님! 말씀하세요."
#define WAKE_REPLY_NAME  "wake_reply_master2.wav"
#define WAKE_REPLY_MAX   (192 * 1024) /* 캐시 최대 크기 (약 1초 WAV는 30~60KB) */

/* v0.6.0 — 고니봇 → 피클 직접 명령 (ntfy.sh 경유).
 *  - 토픽 문자열은 공개 저장소에 넣지 않는다. 비공개 Gist(gonibot-status.json)의 "ntfy_topic" 필드에서 읽고,
 *    웹에서 넣은 NVS "ntfy_topic" 값이 있으면 그 값을 우선 쓴다.
 *  - ntfy 토픽 규칙: 영문·숫자·-·_ 만, 1~64자.
 *  - 보내는 본문(JSON): {"source":"gonibot","text":"<원문>","ts":<epoch>} */
#define NVS_KEY_NTFY_TOPIC  "ntfy_topic" /* v0.6.0: ntfy 토픽 오버라이드 (없으면 Gist 필드 사용) */
#define NTFY_TOPIC_LEN      64           /* ntfy 토픽 최대 길이 */
#define NTFY_TOPIC_BUF      (NTFY_TOPIC_LEN + 8)
#define NTFY_SOURCE_NAME    "gonibot"
#define PICKLE_TAG          "[PICKLE]"    /* gpt-4o-mini가 피클 실행 명령일 때 답 앞에 붙이는 접두 태그 */
#define PICKLE_REPLY_OK     "피클에 전달했어요!"
#define PICKLE_REPLY_NO_TOPIC "피클 연결이 아직 설정되지 않았어요"
#define PICKLE_REPLY_FAILED "피클 전달에 실패했어요"

/* v0.6.4 — "아리야" 뒤 말한 내용이 오늘 브리핑 요청이면 gpt-4o-mini·피클로 보내지 않고
 *  바로 보드 안의 오늘 브리핑(briefing_text / briefing_audio_url)을 재생한다.
 *  BRIEF_AUTOPLAY는 0 그대로다 — 새 브리핑이 와도 혼자 낭독하지 않는다.
 *  최근 대화 맥락(최대 6개 user/assistant 메시지)은 audio.c의 PSRAM 히스토리에 쌓고,
 *  마지막 대화에서 3분이 지났거나 명시적으로 끝냈으면 비운다. */
#define CONV_HIST_TIMEOUT_MS (3 * 60 * 1000) /* 마지막 대화 뒤 이 시간이 지나면 새 대화로 히스토리 초기화 */
#define CONV_MAX_TURNS       8               /* 한 호출에 주고받는 최대 턴(첫 질문 포함, 안전 상한) */
#define CONV_LISTEN_WAIT_MS  5000            /* 후속 말을 기다리는 시간(말 없으면 대화 종료) */
#define CONV_FOLLOWUP_GAP_MS 250             /* 답변 재생 뒤 후속 청취로 넘어가기 전 여유 */

/* v0.6.5 — 고니봇(아리) 자체 알람·타이머 (main/alarm.c/.h)
 *  - "아리야" → "9시 50분에 알람 맞춰줘" 같은 말을 gpt-4o-mini가 [ALARM_SET] YYYY-MM-DD HH:MM /
 *    [ALARM_TIMER] 초 / [ALARM_LIST] / [ALARM_CANCEL] ... 태그로 답하면 피클(ntfy)로 넘기지 않고
 *    보드 안 알람 모듈이 저장·조회·취소하고 TTS로 답한다.
 *  - 울림: 1초 안에 도래한 알람을 음성 태스크가 꺼내 화면(UI_MODE_ALARM) + 딩동 + TTS를 반복한다.
 *    버튼(PWR·+/KEY·BOOT/-)이나 화면 터치로 끄고, 2분이 지나면 안전하게 스스로 멈춘다. */
#define ALARM_TTS_BUF_MAX      (512 * 1024) /* 울림 TTS WAV 캐시 상한 (PSRAM, 첫 회 한 번만 받아 반복 재생) */
#define ALARM_RING_WAIT_MS     5000         /* 한 번 울린 뒤 다음 반복까지 쉬는 시간 (반복 주기 약 7초) */
#define ALARM_RING_TIMEOUT_MS  120000       /* 아무도 끄지 않을 때 스스로 멈추는 최대 시간 */
#define ALARM_TEMP_MIN_VOL     60           /* 볼륨 1~59%일 때만 울림 동안 60%로 임시 상향 (0%는 존중, NVS vol 미변경) */
/* v0.9.1: 알람 울림 중 음성 끄기 — 스피커가 닫힌 반이중 상태에서 마이크로 "알겠어"/"알람 멈춰"를 듣는다 */
#define ALARM_VOICE_LISTEN_MS   3000        /* 알람 사이 대기 중 마이크를 열어 말소리를 듣는 시간 (30ms 프레임) */
#define ALARM_VOICE_MAX_REC_MS  2500        /* 유효 발화(끄기 명령)로 보고 녹음하는 최대 길이 */
#define ALARM_VOICE_MIN_SPEECH_MS 250       /* 이만큼(30ms 프레임 누적) 말소리가 있어야 STT로 보낸다 */
#define ALARM_VOICE_END_SILENCE_MS 600      /* 발화가 시작된 뒤 이만큼 조용하면 녹음을 끝낸다 */

/* v0.5.0 — 퇴근 전 마감 체크 화면: 오늘 체크 상태를 NVS에 날짜와 함께 저장한다 */
#define NVS_KEY_CHK_DATE "chk_date" /* u32 YYYYMMDD */
#define NVS_KEY_CHK_BITS "chk_bits" /* u8  bit0 제일축산 · bit1 곤이네 · bit2 오늘 납품 */

/* v0.4.9 — Whisper에 함께 보내는 한국어 힌트(고유명사·매장 용어). 본 명령 녹음에만 쓴다.
 *  호출어 감시(hotword) STT에는 힌트를 보내지 않는다(audio_stt_wav(..., NULL)) —
 *  v0.4.8에서 힌트 첫 단어가 호출어라 Whisper가 소음에 메아리로 뱉어 저절로 녹음되던 원인.
 *  v0.4.10: 호출어가 "자비스"로 바뀌었고, 이 힌트 맨 뒤에 호출어를 덧붙였다(본 명령만).
 *  v0.4.16: 호출어가 "아리야/아리아"로 바뀌었다 — 대표 표기 "아리야"를 맨 뒤에 둔다. */
#define STT_PROMPT_KO \
    "고니봇, 알람, 세금계산서, 납품, 마감, 삼겹살, 목살, 갈비, 정육, 아리야."

/* v0.9.13 — 호출어 확인 STT 과금·폭주 안전장치 (main/voice.c hotword_monitor_loop · hw_gate_*)
 *  실기 로그(2026-12-21 19:17~20:00)에서 매장 소음에 반응해 호출어 인정 0회인 채로 OpenAI 유료 STT를
 *  1시간에 180여 회 호출했다. 이 게이트는 호출어 모니터의 "호출어 확인 STT"에만 적용하고,
 *  본 명령(호출 성공 뒤 질문·버튼·웹 녹음·알람 음성 끄기)은 막지 않는다.
 *  - 연속 호출어 미인정: 간격 8초 + 4초×연속(최대 45초), 호출어 인정 시 연속 0으로.
 *  - Groq 쿨다운 등으로 OpenAI 유료 직행일 때: 간격 30초 + 15초×연속(최대 180초).
 *  - STT 실패(HTTP -1·write=-1 등): 15초(유료는 45초) 이상 쉬었다가 다시.
 *  - 1시간 창 상한: 호출어 확인 총 20회, 그중 OpenAI 유료(폴백 포함) 4회 — 닿으면 그 창이 끝날 때까지 휴식. */
#define HOTWORD_STT_MIN_GAP_MS        8000     /* 호출어 미인정 뒤 최소 간격 (v0.9.12까지는 재오픈 300ms+쿨다운 800ms) */
#define HOTWORD_STT_BACKOFF_STEP_MS   4000     /* 연속 미인정마다 +4초 */
#define HOTWORD_STT_MAX_GAP_MS        45000    /* 무료(또는 예측 불가) 백오프 상한 45초 */
#define HOTWORD_STT_ERR_GAP_MS        15000    /* STT 실패 직후 최소 대기 15초 */
#define HOTWORD_STT_PAID_MIN_GAP_MS   30000    /* OpenAI 유료 직행 시 최소 간격 30초 */
#define HOTWORD_STT_PAID_STEP_MS      15000    /* 유료일 때 연속 미인정마다 +15초 */
#define HOTWORD_STT_PAID_MAX_GAP_MS   180000   /* 유료 백오프 상한 180초 */
#define HOTWORD_STT_PAID_ERR_GAP_MS   45000    /* 유료 STT 실패 직후 최소 대기 45초 */
#define HOTWORD_STT_WINDOW_MS         (60 * 60 * 1000) /* 1시간 창 */
#define HOTWORD_STT_MAX_PER_HOUR      20       /* 호출어 확인 STT 총 상한 / 1시간 창 */
#define HOTWORD_STT_PAID_MAX_PER_HOUR 4        /* 그중 OpenAI 유료 상한 / 1시간 창 */

/* v0.9.14 — 음성 알람 설정 응답 (호출어("아리야") + 버튼/[녹음] 일반 녹음 공통)
 *  - 사용자가 시간을 말해 알람을 부탁하면 먼저 ALARM_ACK_TEXT("네, 알겠습니다.")를 짧게 말하고,
 *    alarm_add_abs/alarm_add_timer(NVS 커밋 포함) + alarm_confirm_slot() 확인이 성공했을 때만
 *    "○○시 ○○분 알람 설정해 뒀습니다."(ALARM_DONE_SUFFIX 포함)를 말한다.
 *  - 실패(시각 파싱 실패·timesync_valid false·슬롯 꿉참·NVS 저장 실패)면 ALARM_FAIL_TEXT를 그대로 말한다.
 *    (거짓 완료 멘트 금지. 상수는 main/alarm.c alarm_voice_commit·voice.c try_voice_alarm_set에서 쓴다.) */
#define ALARM_ACK_TEXT          "네, 알겠습니다."
#define ALARM_DONE_SUFFIX       "알람 설정해 뒀습니다."
#define ALARM_TIMER_DONE_SUFFIX "타이머 설정해 뒀습니다."
#define ALARM_FAIL_TEXT         "알람 저장에 실패했습니다. 웹에서 확인해 주세요."

/* 표시 문자열 */
#define TEXT_WIFI_OK    "Wi-Fi"
#define TEXT_WIFI_SETUP "SETUP"
