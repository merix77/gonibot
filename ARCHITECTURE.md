# 고니봇 (GoniBot) 아키텍처 & 모듈 지도

> **하드웨어**: Waveshare `ESP32-S3-Touch-AMOLED-2.16` (480×480 CO5300 QSPI AMOLED · CST9220 터치 · QMI8658 IMU · ES8311 스피커 · ES7210 듀얼 마이크 · AXP2101 PMU)
> **목적**: 수정·보완할 부분이 생겼을 때 코드 전체를 훑지 않고 **해당 모듈 1~2개만 바로 열어 수정**하기 위한 지도입니다.

---

## 1. 어디를 고쳐야 할까? (빠른 색인)

| 바꾸고 싶은 것 | 바로 열 파일 | 비고 |
|---|---|---|
| **버전 번호 · 주기 · 감도 상수** | `main/app_config.h`, `VERSION` | `AUTOROT_*`, `VOICE_*`, `AUDIO_MIC_GAIN_DB` 등 |
| **자동 회전 방향·각도 매핑** | `main/autorot.c`, `main/qmi8658.c` | 정방향 `ay ≈ +1.0g → 0°` (v0.4.7 실측 보정) |
| **화면 회전·DMA 전송·캐시 동기화** | `main/screen_rot.c` | 부팅 시 48KB 내부 DMA 버퍼 영구 확보, `auto_rot2` NVS |
| **눈 표정 · 애니메이션 · 터치 전환** | `main/eye.c`, `main/ui.c` | 큰 눈(터치·"아리야") — v0.4.12부터 시계 화면에는 눈이 없다 |
| **탁상시계 · 날짜 · 날씨 · 하단 IP 줄 · KITT 스캐너** | `main/deskclock.c` | 좌표 `Y_CLOCK=58`, `Y_DATE=290`, `Y_WEATHER=361`, 시계 폰트 `clock184`, v0.4.14 KITT 빨간 LED 막대(`KITT_Y=80`, v0.6.0 `KITT_X=33`·414×10, 14칸, 40ms 타이머), v0.6.3 `esp_timer_get_time()` 경과 시간(1~120ms) 기반 일정 속도 2750 Q8/s |
| **마감·납품 배지 (Gist 연동)** | `main/alerts.c`, `main/status_client.c` | Gist JSON 파싱(`ntfy_topic` 포함) + 배지 알약(터치 영역 44px·`LV_EVENT_CLICKED`, user_data 0/1/2) + 터치 시 직행(v0.6.0: 0 미입력→`UI_MODE_CHECK`, 1 납품·2 OK→`UI_MODE_ALERT`) |
| **물리 버튼 볼륨 · 소리 크기 바 (v0.6.2)** | `main/voice.c`(`key_task`, `button_volume_step`), `main/audio.c`(`audio_volume_set`), `main/ui.c`(`ui_show_volume_osd`, `osd_timer_cb`) | `+/KEY`=GPIO18(짧게 +10 · 1초 이상 길게 녹음) · `BOOT/-`=GPIO0(짧게 -10) · `PWR`=GPIO16(v0.6.3: 짧게 시계 복귀, active high). 버튼 태스크 `btn`은 NVS를 쓰므로 내부 RAM 4KB. OSD는 `scr`의 마지막 자식·중앙 320×104·2초(`VOLUME_OSD_MS`) 후 숨김 |
| **PWR 버튼 짧은 누름 → 시계 복귀 (v0.6.3)** | `main/voice.c`(`pwr_back_to_clock`, `key_task`), `main/ui.c`(`ui_return_to_clock`), `main/power.c`(`power_pwr_short_press_take`), `main/app_config.h`(`BTN_PWR_GPIO`, `BTN_PWR_SHORT_MAX_MS`) | Key1 `PWR` = **GPIO16(SYS_OUT, active high)** · AXP2101 `INTSTS2(0x49)` bit3 PKEY Short Press IRQ(RW1C) — 큰 눈·알림 상세·마감 체크에서 즉시 `UI_MODE_CLOCK`. 음성 처리 중(`voice_is_active()`)은 건너뜀. 4s/6s 전원 꺼짐 설정(0x27/0x22)은 안 건드림 |
| **퇴근 전 마감 체크 화면 (v0.5.0, v0.6.0 배지 직행)** | `main/closing.c/.h`, `main/ui.c` | 시계 상단 왼쪽 `마감 미입력` 배지(→ `UI_MODE_CHECK`, v0.5.0의 [마감 체크] 버튼은 제거). Gist `sales_missing` 날짜 범위로 제일/곤이네 오늘 미입력 판정, `deliveries` 오늘 합계, 터치 체크 3개(NVS `chk_date`/`chk_bits`, 날짜 바뀌면 초기화). 스냅샷은 PSRAM 힙 1개만 보관 |
| **SD카드 우선 저장소 (v0.5.0)** | `main/memo_store.c/.h`, `sdkconfig.defaults` | `bsp_sdcard_mount()`(SDMMC 1bit: CLK GPIO2·CMD GPIO1·D0 GPIO3) → `/sdcard`(FAT32, 최대 20건). 실패/없음이면 SPIFFS `/storage`(3건) 폴백. `wake_reply.wav`도 `memo_store_cache_path()`로 SD 우선. `CONFIG_FATFS_LFN_HEAP=y` 필요 |
| **v0.8.0 대화 끊김 개선 통합 (VAD 2.8초 · 미완성 문장 이어 듣기 · 첫 문장 먼저 · 바지-인)** | `main/voice.c`(`capture_pcm`, `is_incomplete_utterance`, `relisten_append`, `speak_answer`, `voice_tts_abort`), `main/voice.h`, `main/ui.c`(`screen_pressed_cb`) | VAD 침묵 2800ms+30ms `max_sub_rms` · 미완성 문장 "계속 말씀하세요" 최대 2회 이어 듣기 · 첫 문장 끝에서 TTS 분할 선재생 · 재생 중 터치·PWR·+/KEY 길게으로 `s_tts_abort` → `audio_play_abort_set()` 즉시 중단 후 다음 질문 청취 |
| **v0.7.1 말 끝나기 전 끊김 방지 (VAD 침묵 2.8초 · 30ms 피크)** | `main/voice.c`(`capture_pcm`, `VOICE_END_SILENCE_MS`) | 발화 후 침묵 종료 1500 → `VOICE_END_SILENCE_MS` 2800ms · 30ms 서브프레임 `max_sub_rms`가 `VOICE_SPEECH_RMS`(250) 위면 발화 중으로 보고 `silence_ms = 0` · 발화 시작은 기존처럼 100ms 평균 `rms`만 |
| **v0.7.0 매입가·납품단가·마진·매출 음성 응답 연동 (gonibot-prices.json)** | `main/status_client.c/.h`, `main/audio.c`, `main/voice.c/.h`, `main/web_server.c`, `main/web/index.html`, `main/app_config.h` | Gist API(`GIST_API_URL`) → `files["gonibot-prices.json"]["content"]` 1차 + raw URL(`PRICES_URL_DEFAULT`) 폴백 · **v0.9.0: 시트 4곳 전체 JSON(64KB 이내) 수용** — `PRICES_BODY_MAX` 64KB ×2(PSRAM), `PRICES_API_BODY_MAX` 128KB, `CHAT_SYS_MAX` 64KB, `CHAT_BODY_MAX` 96KB · SD `/sdcard/gonibot_prices.json` 백업 · `audio.c` `chat_sys_append_data()`가 상태 요약 + 스키마 설명 + 원문을 주입 · 웹 상태 카드 `매입 25개 · 납품 13개 · 12-19 10:55` |
| **즉석 음성 비서 (v0.5.0) · 피클 전달 (v0.6.0)** | `main/audio.c`(`audio_chat_answer`, `audio_ntfy_send`, `audio_chat_is_pickle`), `main/voice.c`, `main/ui.c`(`ui_voice_qa`) | "아리야" 호출 뒤 STT 글 → `gpt-4o-mini`(정육 원가·마진 시스템 프롬프트: 1근=600g, 판매가 기준 마진율) → `audio_tts_speak()`(tts-1/alloy). v0.6.0: 피클 실행 명령이면 모델이 `[PICKLE]`로 답하고 ntfy로 원문 JSON 전송 → "피클에 전달했어요!". 요청/응답 버퍼 각 4KB는 PSRAM 힙(`s_chat_body`/`s_chat_resp`). 화면: 위 `s_heard_lbl`(hint16, y 48) · 아래 `s_listen_lbl`(alert22, 폭 456, 최대 3줄·60자, bottom -12) |
| **충전 표시 (v0.5.0) · 충전 전류 상향 (v0.6.0)** | `main/ui.c`(`ui_set_battery`), `main/power.c`, `main/main.c` | AXP2101 `charging`/`vbus` → 배터리 라벨(`lv_font_montserrat_16`에 LV_SYMBOL_CHARGE 0xF0E7·LV_SYMBOL_USB 0xF287 포함 확인). 충전 중 초록 번개+%, vbus만 하늘색 USB표+%, 방전 중에는 잔량별 색. v0.6.0 `power_init()`에서 REG 0x16=011b(1000mA) · REG 0x62[4:0]=01110b(800mA) · REG 0x18 bit1 chg_en=1 |
| **USB 웹 플래셔 manifest (v0.5.0)** | `tools/make_manifest.py`, `docs/index.html` | 파티션별 4 parts(0x0/0x8000/0xF000/0x20000)로 nvs(0x9000) 보존. `new_install_prompt_erase: true` 유지(Erase 미체크 시 parts만 쓰기). `build/`에서 개별 bin을 manifest 옆 `firmware/`로 복사 — 워크플로 수정 불필요 |
| **"아리야/아리아" 호출어 · 음성메모 · 딩동** | `main/voice.c`, `main/audio.c`, `main/memo_store.c` | 호출어 판정 조각은 `contains_wake_word()`(v0.4.16: 아리야/아리아/알이야/알리아/알리야/하리야/하리아 + ariya/aria/arya, 두 음절 "아리"·"리야"와 일상어 "아니야"·"아이야"·"아기야" 제외), VAD 감도(`noise×3+40`·최소 200 — 집/가게 적응), Whisper STT(`prompt` 힌트는 본 명령만·호출어는 NULL, 환각·메아리 필터), 33dB 게인, SPIFFS 3건(`/storage/memo_NNNN.wav`, v0.4.13: 4→3·여유 256KB·ENOSPC 시 오래된 메모 정리 후 재시도) |
| **브리핑 재생 · 스피커 게인 (v0.4.13, v0.6.2 상향)** | `main/audio.c`, `main/app_config.h` | `audio_tts_speak()`·`audio_play_wav_url()`은 WAV 전체를 PSRAM(`AUDIO_WAV_BUF_MAX` 2.5MB)에 받은 뒤 `audio_play_wav_memory()`로 재생(끊김 제거). `wav_stream_play()`·`play_tone()`에 Q8 소프트 게인(볼륨 100% **×3.5**, `AUDIO_SOFT_GAIN_MAX_Q8` **896**; 기본 70% ×2.75). 문턱 87.5%(28672) 위 소프트 새터레이터(32767에 점근) + `[-32768, 32767]` 클램프. 게인은 PCM 조각마다 다시 읽어 재생 중 버튼으로 바꿔도 바로 반영 |
| **Gist 즉시 새로고침 (v0.4.13)** | `main/status_client.c`, `main/web_server.c`, `main/web/index.html` | `status_client_refresh_now()` → 폴링 태스크 즉시 깨움. 요청 시에만 `?t=<epoch>`(매번 증가) + `Cache-Control: no-cache`/`Pragma: no-cache`. 웹 `소리 · 아침 브리핑` 카드 [상태 새로고침]. `briefing_text` 1024바이트. **v0.4.15**: 요청 버퍼(`status_fetch_buf_t` — 스냅샷+본문 3KB)는 PSRAM 힙, `status` 태스크 스택 12KB, `status_to_json()`도 힙 — **`status_snapshot_t`를 절대 지역변수로 두지 않는다** |
| **호출 응답 음성 캐시("네, 주인님! 말씀하세요.")** | `main/voice.c`, `main/audio.c`, `main/app_config.h` | `wake_cache_task` → TTS 1회 → `WAKE_REPLY_NAME`(`wake_reply_master2.wav`, v0.6.3 — `wake_reply.wav`·`wake_reply_master.wav` 재사용 안 함) + PSRAM |
| **음성 상태 표시(큰 눈 · 결과 문구 · 시계 복귀) · 소리 크기 바** | `main/ui.c`, `main/eye.c` | `ui_voice_listen()`, `ui_voice_listen_done()`, `ui_show_volume_osd()`(v0.6.2), `ui_return_to_clock()`(v0.6.3) |
| **v0.6.4 음성 브리핑 명령 · 연속 대화** | `main/voice.c`, `main/audio.c/.h`, `main/app_config.h` | `is_briefing_request()`(“브리핑” → `do_briefing()`, `BRIEF_AUTOPLAY=0` 유지) · `conversation_followup_loop()`(TTS 뒤 `ui_voice_listen(true, "더 말씀하세요")` → 후속 청취, 최대 `CONV_MAX_TURNS` 8턴) · `is_end_intent()`("그만/됐어/고마워/수고했어/종료") · `audio_chat_answer()` 히스토리(PSRAM `s_chat_hist` 최대 6개, `CHAT_BODY_MAX` 8,192B) · `CONV_HIST_TIMEOUT_MS` 3분 · 후속 청취 PWR 취소(`s_conv_listening`/`s_conv_cancel`) |
| **v0.6.5 보드 자체 알람·타이머** | `main/alarm.c/.h`(신규), `main/audio.c/.h`, `main/voice.c`, `main/ui.c/.h`, `main/deskclock.c`, `main/web_server.c`, `main/web/index.html` | NVS `alarms` blob(최대 8슬롯, `time_t` 목표) · gpt-4o-mini 태그 `[ALARM_SET] YYYY-MM-DD HH:MM` / `[ALARM_TIMER] 초` / `[ALARM_LIST]` / `[ALARM_CANCEL] all\|timer\|HH:MM\|nearest`(+ 현재 한국 시각 주입 `s_chat_sys`) · `do_alarm_command()` → `alarm_handle_tag()` · `do_alarm_ring()`(UI_MODE_ALARM + 딩동 + PSRAM 캐시 TTS 반복, 7초 간격·2분 타임아웃) · 끄기: PWR/`+/KEY`/`BOOT/-`/화면 터치 → `alarm_ring_stop()` + `audio_play_abort_set()` · 웹 `alarms` 배열·`POST /api/alarm/delete` |
| **v0.6.6 128GB SD카드 4종 활용 (SD 활용 폴더/로그/알람음/TTS 캐시/배경) + SD 진단** | `main/sd_store.c/.h`(신규), `main/memo_store.c/.h`, `main/audio.c`, `main/ui.c/.h`, `main/voice.c`, `main/web_server.c`, `main/web/index.html` | SD 진단 `memo_store_sd_error_*` → `/api/info`의 `sd` · 로그 `/sdcard/logs/gonibot.log`(1MB 로테이션) · 알람음 `/sdcard/sounds/alarm.wav` · TTS 캐시 `/sdcard/tts/tts_<hash>_<len>.wav` · 배경 `/sdcard/bg/wallpaper.bin`(480×480 RGB565, NVS `bg_on`) · SD 표시(파랑/빨강) `ui.c` `s_lbl_sd` · 알람 테두리 깜빡임 `s_alarm_bar[4]` · 부팅 비프 `voice.c` `boot_beep_once` |
| **v0.6.7 부팅 비프 상향 · 마이크 레벨 게이지** | `main/audio.c/.h`(`audio_play_boot_beep`), `main/voice.c/.h`(`voice_get_mic_level`), `main/mic_gauge.c/.h`(신규), `main/deskclock.c`, `main/ui.c` | 부팅 비프 1회 `spk_open` + 160ms 워밍업 + 1568Hz 160ms → 2093Hz 240ms(amp 0.72, 1~74%는 75% 임시 상향) · 마이크 RMS→0~100 atomic을 100ms LVGL 타이머로 (v0.6.7 5칸 세로 → **v0.6.8 가운데 확장 수평 바**: 시계 y 335~345 · 큰 눈 y 370~380, 폭 240·높이 10; **v0.6.9 `capture_pcm`도 30ms 서브프레임으로 발행**) |
| **공릉동 날씨 · 시간 동기화** | `main/weather.c`, `main/timesync.c` | Open-Meteo HTTPS + `Date` 헤더 백업 + SNTP |
| **와이파이 멀티 슬롯(1~3) · AP 모드 · mDNS** | `main/wifi_mgr.c`, `main/idf_component.yml`, `main/CMakeLists.txt` | 끊김 시 저장 슬롯 자동 스캔·전환, v0.6.3 연결 뒤 `mdns_start_once()` → `http://gonibot.local` (`espressif/mdns` 컴포넌트, REQUIRES `mdns`) |
| **v0.9.2 아리 장기 기억 (말로 저장·삭제 · 웹 카드)** | `main/memory_store.c/.h`(신규), `main/audio.c`, `main/web_server.c`, `main/web/index.html`, `main/main.c`, `main/app_config.h` | `/sdcard/ari_memory.json`(SD 없으면 `/storage/ari_memory.json`) · 100건 × 200B UTF-8 · `.tmp`→rename · `mem_store_format_prompt()` 최신순 · `chat_sys_append_data()` 맨 앞 주입 · `[MEM_SAVE: ...]`/`[MEM_DEL: ...]` → `mem_store_apply_tags()` · `/api/memories`(GET·POST) · `/api/memories/del` · 웹 「🧠 아리 장기 기억」 카드 |
| **웹 제어판 UI · REST API** | `main/web/index.html`, `main/web_server.c` | `/api/info`, `/api/autorot`, `/api/voice/*` 등 |
| **GitHub OTA 업데이트** | `main/ota_github.c`, `docs/manifest.json` | 302 리다이렉트 4KB 버퍼, `gonibot-app.bin` |
| **한글 폰트** | `main/fonts/`, `tools/gen_fonts.sh` | v0.6.1: 한글 4종(`date24`, `weather22`, `alert22`, `hint16`) 모두 KS X 1001 2,350자 전체 + ASCII + `·°—℃±→↔∞` (2,453자). `clock184`는 시계 숫자·콜론 13자만 |
| **메모리·Wi-Fi·PSRAM 설정** | `sdkconfig.defaults`, `partitions.csv` | `RESERVE_INTERNAL=64KB`, `ALWAYSINTERNAL=2048` |

---

## 2. 반드시 지킬 하드웨어·메모리 불변 규칙

1. **화면 전송 DMA 메모리 (`screen_rot.c`)**:
   - CO5300 panel io는 `psram_dma_direct=0`이므로 PSRAM 버퍼를 그대로 넘기면 `spi_master`가 32KB 내부 DMA 버퍼를 매번 할당하다 `ESP_ERR_NO_MEM(257)`로 화면 갱신이 멈춥니다.
   - 반드시 부팅 직후 확보한 **내부 DMA 전용 버퍼(`48,000B`)**를 거쳐 `esp_lcd_panel_draw_bitmap()`으로 넘깁니다.
2. **PSRAM 캐시 동기화 (`screen_rot.c`)**:
   - PSRAM 드로우 버퍼를 폴백으로 쓸 때는 반드시 `esp_cache_msync(..., ESP_CACHE_MSYNC_FLAG_DIR_C2M)`를 호출해 가로 줄무늬 잔상을 막습니다.
3. **내부 SRAM 보호**:
   - 큰 버퍼(`audio.c`, `voice.c`)와 플래시/NVS를 쓰지 않는 태스크 스택(`weather`, `status`, `autorot`, `dns`)은 **PSRAM**에 둡니다.
   - NVS/SPIFFS를 직접 쓰는 태스크(`main`, `lvgl`, `voice`, `httpd`, `ota`, `wifi_mgr`, v0.6.2 물리 버튼 `btn`) 스택은 내부 RAM에 유지합니다.
4. **QMI8658 실측 좌표 (`autorot.c`)**:
   - 버튼 3개가 위쪽인 정방향에서 **`imu_ay ≈ +1.01g`**입니다.
   - `ay > +0.6g → 0°`, `ay < -0.6g → 180°`, `ax < -0.6g → 90°`, `ax > +0.6g → 270°`.
5. **로컬 문법 검증**:
   - 푸시 전 반드시 `scratch/gonibot-check/check.sh`를 실행해 호스트 컴파일 오류를 먼저 잡습니다.
6. **SPIFFS에는 폴더가 없다 (v0.4.8)**:
   - `esp_spiffs`의 `vfs_spiffs_mkdir()`는 `ENOTSUP`를 돌려주므로 `mkdir()`은 항상 실패합니다. 파일은 마운트 뿌리에 바로 둡니다(`/storage/memo_NNNN.wav`).
   - 하위 경로(`/storage/memos/...`)를 쓰면 폴더 생성 실패로 마운트가 풀려 저장이 매번 실패합니다.
7. **호출 응답 음성은 캐시만 재생**:
   - 부팅 뒤 `wake_cache_task`가 TTS(`audio_tts_wav_buffer`)로 한 번만 받아 SPIFFS + PSRAM에 둡니다. 호출 때마다 TTS를 부르면 1~2초가 더 걸립니다.
   - `audio_play_wav_memory()`는 동기 블로킹이므로 재생이 끝나고 `WAKE_ACK_GAP_MS`(120ms) 뒤에 마이크를 열어야 자기 목소리를 녹음하지 않습니다.
8. **Whisper 요청 multipart 머리말 크기 (v0.4.9)**:
   - `audio_stt_wav(wav, len, out, len, err, errlen, prompt)` — **`prompt`는 본 명령 녹음에만** 넘깁니다(`STT_PROMPT_KO`).
     호출어 감시는 `NULL` — 힌트에 호출어가 있으면 소음에도 Whisper가 힌트를 메아리로 반환해 저절로 녹음됩니다(v0.4.8 실물 증상).
   - 머리말은 prompt 있을 때 455바이트(힌트 97바이트), 없을 때 321바이트입니다. `STT_PREFIX_MAX`(640)를 줄이면 multipart가 잘려 요청이 깨집니다.
9. **호출어를 바꿀 때 (v0.4.16 "아리야/아리아", 이전 v0.4.10~v0.4.15 "자비스", v0.4.11 유사 발음 추가)**:
   - 판정 문구는 `voice.c`의 `contains_wake_word()` `pats[]`만 고치면 됩니다. 공백·문장부호를 지운 뒤 부분 일치로 보므로 `아리야!`·`아리 야`·`아리야.`·`아리야가`가 모두 잡힙니다.
   - 지금 조각: `아리야`·`아리아`·`알이야`·`알리아`·`알리야`·`하리야`·`하리아` + `ariya`·`aria`·`arya`.
   - **두 음절(예: `아리`, `리야`)은 넣지 마세요** — "아리 3천원" 같은 보통 말에 걸립니다. 세 음절 이상만 인정합니다. `아니야`(부정)·`아이야`·`아기야`도 일상어라 뺐습니다.
   - 받침 ㄹ 이동(`알이야`·`알리아`)·ㅇ→ㅎ 혼동(`하리야`·`하리아`)처럼 Whisper가 바꿔 적기 쉬운 표기를 함께 넣어 두면 같은 일이 줄어듭니다.
   - 안내 문구는 `main/web/index.html`(카드 제목·버튼·설명·켤 때 안내), 로그는 `voice.c`(`상시 호출어(아리야)`), 본 명령 힌트는 `app_config.h`의 `STT_PROMPT_KO`.
   - 호출 응답 캐시(`네, 주인님!`)는 호출어와 무관하므로 호출어를 바꿔도 그대로 쓰면 됩니다. v0.6.0에서 문구를 바꾸며 파일 이름을 `wake_reply_master.wav`로 새로 받았습니다.
10. **오디오 버퍼 재생·소프트 게인 (v0.4.13, v0.6.2 상향)**:
    - `audio_tts_speak()`·`audio_play_wav_url()`는 **WAV 전체를 PSRAM(`AUDIO_WAV_BUF_MAX` 2.5MB)에 받은 뒤** `audio_play_wav_memory()`로 재생합니다. 스트리밍 재생으로 되돌리면 Wi-Fi가 출렁일 때 브리핑이 다시 끊깁니다.
    - 소프트 게인은 `wav_stream_play()`·`play_tone()` 두 경로에 있습니다 — 새 PCM 재생 경로를 추가하면 `audio_apply_gain()`을 거쳐야 볼륨이 일관됩니다.
    - 게인은 `audio_volume_get()`에 비례합니다(0% ×1.0 ~ 100% ×3.5, `AUDIO_SOFT_GAIN_MAX_Q8 896`; v0.4.13~0.6.1은 614=×2.4). `audio_soft_limit()`는 87.5%(28672)까지 그대로 통과시키고 그 위는 `knee + head*d/(d+head)`(head=4095)로 32767에 부드럽게 점근시킨 뒤 `[-32768, 32767]`로 클램프합니다(기울기 연속 — 딱딱하게 잘리는 구간 없음). 볼륨 0은 코덱 자체가 무음.
    - 게인은 `wav_stream_play()`의 조각마다 `audio_gain_q8()`를 다시 읽습니다(v0.6.2) — 재생 중 물리 버튼으로 볼륨을 바꿔도 다음 조각부터 반영. `audio_volume_set()`은 열려 있으면(`s_spk_is_open`) `esp_codec_dev_set_out_vol()`로 코덱에도 즉시 반영합니다.
11. **SPIFFS 메모 저장 재시도 (v0.4.13)**:
    - 보관 `MEMO_MAX_FILES` 3건, 저장 전 여유 `MEMO_SPACE_HEADROOM` 256KB. SPIFFS는 남은 바이트가 있어도 ENOSPC(28)를 낼 수 있으므로 실패 시 반쪽 파일 삭제 → 오래된 메모 1~2건 정리 → 최대 2회 재시도(총 3번)를 유지합니다.
    - `wake_reply.wav`는 `memo_NNNN.wav` 패턴이 아니라 정리 대상에 안 들어갑니다.
12. **Gist 캐시 우회 (v0.4.13)**:
    - `status_client.c` 요청 시에만 `?t=<epoch>`(매번 증가하는 값)을 붙이고 `Cache-Control: no-cache`·`Pragma: no-cache` 헤더를 보냅니다. `status_client_default_url()` 값 자체에는 쿼리를 넣지 않습니다.
    - 웹 [상태 새로고침] → `POST /api/status/refresh` → `status_client_refresh_now()`.
13. **VAD 감도 (v0.4.11 — 집/가게 적응)**:
   - 문턱은 `noise_rms × VOICE_VAD_NOISE_MULT(3) + VOICE_VAD_NOISE_ADD(40)`, 최소 `VOICE_VAD_MIN_RMS(200)`입니다. 별도 설정 없이 장소가 바뀌면 몇 초 안에 따라갑니다.
   - 집 실측 유휴 `mic_rms 17`(peak 31) → 문턱 200, 가게 바탕 소음 200 → 문턱 640. `noise_rms`는 발화가 아닌 프레임에서만 `(n×63 + rms) >> 6`으로 갱신합니다.
   - 조용한 방에선 후보가 늘어 Whisper 호출이 늘 수 있으니, `VOICE_STT_MIN_PEAK`(220)·`WAKE_COOLDOWN_MS`(800)로 과금을 막습니다. 값을 더 낮추면 API 사용료와 오탐이 함께 늘어납니다.
14. **KITT 스캐너 불빛 (v0.4.14, v0.6.0 확장)**:
    - `deskclock.c`의 막대는 시계 화면 레이어(`s_clock`)에 만들고, `y=80..89`(그대로) · `x=33..447`(414×10) · LED 14칸(24×8, 간격 6)입니다(v0.6.0). 배지(`y 38~74`, 터치 영역은 78까지)와 초대형 시계 잉크(`y 103~244`) 사이의 빈 띠라 겹치지 않습니다. 좌표를 옮길 때는 배지 아래 최소 6px·시계 잉크 위 최소 14px 여백을 유지하세요.
    - 40ms `lv_timer`(25fps)로 Q8 위치를 굴리고, 바뀐 칸의 `bg_color`만 바꿔 막대 영역만 `lv_obj_invalidate()`합니다. `screen_rot.c`의 전체 폭 밴드 규칙으로 매 프레임 **480×12×2 ≈ 11.5KB**만 SPI로 나갑니다 — 막대 높이(`KITT_H=10`)를 키우면 전송량이 그대로 비례해 늘어납니다.
    - 숨은 화면(큰 눈·알림 상세)에서는 `lv_obj_is_hidden` 부모 체인 확인으로 그리기를 건너뜁니다. 활발 모드는 `voice_is_active()`(녹음·변환·재생/브리핑) → `deskclock_set_lively()`로 밝기(88%/100%)·꼬리 길이(2.6/3.2칸)를 조절합니다(v0.6.3부터 속도는 항상 일정 — 2750 Q8/s ≈ 2.4초 1왕복, `dt_ms` 1~120ms로 클램프).
15. **`status_snapshot_t`는 스택에 올리지 않는다 (v0.4.15 — 무한 재부팅 원인)**:
    - 이 구조체는 `briefing_text` 1024 + `briefing_audio_url` 200 + 미입력/납품 배열까지 **1,832바이트**입니다. v0.4.13에서 512→1024로 늘린 뒤 `fetch_once()` 지역변수로 두었더니 `status` 태스크(8KB) 프레임이 **5,672바이트**가 되어, Wi-Fi 연결 1.5초 뒤 Gist HTTPS 요청의 TLS 핸드셰이크가 스택을 넘어 부팅 직후 패닉 재부팅을 반복했습니다.
    - 지금은 `status_client.c`의 **PSRAM 힙 버퍼**(`status_fetch_buf_t`, 첫 요청 때 `heap_caps_calloc`, PSRAM 실패 시 내부 RAM 폴백)를 폴링 태스크가 혼자 씬다. `status_task` 프레임은 **792바이트**.
    - `web_server.c`의 `status_to_json()`처럼 httpd 태스크에서 스냅샷이 필요하면 **힙에 잡고 바로 해제**합니다. `main.c`·`voice.c`처럼 반복 호출되는 곳은 `static`(태스크 하나에서만 호출되는지 확인 후).
    - 새 코드에서 `status_snapshot_t`·`weather` 버퍼 같은 큰 구조체를 선언할 때는 `-fstack-usage`로 프레임 크기를 확인하세요(`scratch/gonibot-check/check.sh`가 문법을 먼저 본다). 실물에서 "부팅 직후 재부팅 반복"이 나오면 맨 먼저 이 클래스를 의심합니다.

16. **SD카드 우선 저장소 (v0.5.0)**:
    - `memo_store_init()`은 `bsp_sdcard_mount()`(SDMMC 1bit, CLK GPIO2·CMD GPIO1·D0 GPIO3, BSP 2.0.2 기본 Kconfig라 자동 포맷 안 함)를 먼저 시도해 성공하면 `/sdcard`, 실패하면 SPIFFS `/storage`로 폴백합니다. `s_dir` 하나만 바꿔 경로(`memo_NNNN.wav`, `wake_reply.wav`)를 만들므로 하위 경로를 쓰지 마세요.
    - FAT32는 `sdkconfig.defaults`의 `CONFIG_FATFS_LFN_HEAP=y`가 필요합니다(choice `FATFS_LONG_FILENAMES`의 기본 `FATFS_LFN_NONE`이면 `memo_0001.wav`·`wake_reply.wav`가 8.3으로 저장되지 않음). 용량 조회는 `esp_vfs_fat_info()`(3초 캐시), SPIFFS는 `esp_spiffs_info()` 그대로입니다.
    - SD카드는 최대 20건(`MEMO_MAX_FILES_SD`), SPIFFS는 3건(`MEMO_MAX_FILES`)과 256KB 여유·ENOSPC 재시도(v0.4.13)를 유지합니다.

17. **즉석 음성 비서 (v0.5.0)**:
    - `voice.c` `do_record_cmd()`에서 `from_wake && text[0] && oai_key_is_set()`일 때만 `audio_chat_answer()`(`gpt-4o-mini`, `OAI_CHAT_URL`) → `audio_tts_speak(answer)` 경로를 탑니다. 녹음은 지금처럼 메모로도 저장됩니다.
    - chat 요청/응답 버퍼(`CHAT_BODY_MAX`/`CHAT_RESP_MAX` 각 4096B)는 `audio.c`의 PSRAM 힙 할당(`audio_bufs_ensure`)입니다 — voice 태스크(10KB) 스택에 두지 마세요.
    - 시스템 프롬프트(`CHAT_SYSTEM_KO`)의 정육 규칙(1근=600g, 판매가 기준 마진율, `"즉, ○○ 팔면 △△원 남고, 판매가 기준 마진율은 약 □%"`)을 바꿀 때는 사용자 지침(원가→판매가→단위당 남는 금액→마진율→원가 대비 수익률)을 그대로 유지하세요.
    - `stt_is_prompt_echo()`는 v0.5.0에서 완화했습니다 — 정육 용어 2개 이상이 겹친다고 지우면 "삼겹살 목살 마진 계산해줘" 같은 진짜 질문이 막히므로, 힌트 문장의 절반 이상(5개) 또는 `알람→계산서→납품` 순서일 때만 메아리로 봅니다.
    - 화면 표시는 `ui_voice_qa(heard, answer, hold_ms)` — 큰 눈 위 `s_heard_lbl`(hint16, y 48, `들은 말: …`), 아래 `s_listen_lbl`(alert22, 폭 456, 최대 3줄·60자). 말하는 동안 `hold_ms=120000`으로 띄워 두고, TTS가 끝나면 `ui_voice_qa(..., 6000)`으로 다시 불러 복귀를 예약합니다.

18. **충전 표시 (v0.5.0) · 충전 설정 (v0.6.0)**:
    - `power_read()`의 `charging`(AXP2101 STATUS2 [6:5] == 01)·`vbus`를 `ui_set_battery(percent, charging, vbus)`로 넘깁니다. 배터리 라벨은 LVGL 기본 `lv_font_montserrat_16`이라 `LV_SYMBOL_CHARGE`(0xF0E7)·`LV_SYMBOL_USB`(0xF287) 글리프가 있습니다. 충전 중 초록 번개+%, vbus만 하늘색 USB표+%, 방전 중에는 잔량별 색(v0.4 이전과 같음).
    - 한글 폰트(`gonibot_font_*`)에는 FontAwesome 기호가 없으니 한글 라벨에 `LV_SYMBOL_*`를 넣지 마세요.
    - v0.6.0 `power_init()`: REG 0x16[2:0]=`011b`(입력 1000mA, POR 기본 001b 500mA) · REG 0x62[4:0]=`01110b`(정전류 800mA — N>8 은 200+100×(N−8)mA, 1000mAh 배터리 0.8C) · REG 0x18 bit1 `chg_en`=1 확인. 비트 정의는 AXP2101 데이터시트 8.2절 기준.

19. **v0.6.0 배지 직행 · 시계 터치 · 피클 ntfy**:
    - 시계 화면 자체 터치(`scr` `LV_EVENT_CLICKED`)는 이제 아무 동작도 하지 않습니다 — 큰 눈은 "아리야" 호출(`ui_voice_listen`)과 웹 [큰 눈 모드]로만 깨어납니다. 알림 상세·마감 체크에서 항목 바깥을 누르면 시계로 복귀합니다.
    - 배지 알약(`alerts.c`)은 `LV_EVENT_CLICKED`에 `user_data` 0(미입력)→`UI_MODE_CHECK`, 1(납품)·2(OK)→`UI_MODE_ALERT`. 터치 영역은 `lv_obj_set_ext_click_area(4)`로 36+8=44px 높이.
    - ntfy 토픽 우선순위: NVS `ntfy_topic`(웹 `POST /api/ntfy_topic`) > Gist `ntfy_topic` > 없음. 토픽 문자열은 공개 저장소에 넣지 않습니다. `audio_ntfy_send()`는 `https://ntfy.sh/<topic>`에 `Content-Type: text/plain`으로 `{"source":"gonibot","text":"<원문>","ts":<epoch>}`를 POST합니다(ntfy 메시지 `message` 안에 이 JSON이 그대로 실림).

20. **v0.6.2 물리 버튼 볼륨 · 소리 크기 바(OSD)**:
    - 버튼 핀은 보드 회로도 KEYS 블록 기준입니다: **Key3 `+/KEY` = GPIO18**, **Key2 `BOOT/-` = GPIO0**(리셋 때만 부트 스트래핑, 평소엔 입력으로 읽기만 함), **Key1 `PWR` = GPIO16(SYS_OUT 모스펫 T1 경유) · AXP2101 PWRON**. `+/KEY`·`BOOT/-`는 active low + 외부 10K 풀업(R18·R9).
    - `voice.c`의 `key_task`(태스크 이름 `btn`, **내부 RAM 4KB** — NVS를 쓰므로 PSRAM 스택 금지)가 15ms마다 폴링·40ms 디바운스합니다. 짧게(떼는 순간) `+/KEY` → 볼륨 +10, `BOOT/-` → 볼륨 -10(0~100). `+/KEY`를 1초(`BTN_LONG_PRESS_MS`) 이상 누르고 있으면 `CMD_KEY_PRESS`를 큐에 넣어 녹음 시작/중지를 토글합니다(길게 누른 뒤 떼도 볼륨은 바뀌지 않음).
    - 볼륨 변경은 `audio_volume_set()`(즉시 반영 + NVS `vol`) → `ui_show_volume_osd(vol)`. 피드백 비프음은 넣지 않습니다 — 음성 태스크가 스피커를 쓰는 중이라 다른 태스크에서 `play_tone`을 부르면 I2S가 겹칩니다.
    - OSD(`ui.c`): `scr`의 마지막 자식(모든 모드 위, 터치 통과 `clickable=false`) 중앙 320×104 · 라벨 `볼륨 N%`(alert22, y 16) · `lv_bar` 256×18(y 62, 트랙 `#2A2F36`·채움 `#FF9C33`). `s_osd_until = lv_tick_get() + VOLUME_OSD_MS(2000)`이고 100ms `osd_timer_cb`가 숨깁니다. 다른 태스크에서는 `ui_lock(200)`로 바로 그리고, 못 잡으면 `lv_async_call`로 넘깁니다. 웹 `POST /api/volume`도 같은 함수를 부릅니다.

21. **v0.6.3 PWR 버튼 시계 복귀 · KITT 일정 속도 · mDNS**:
    - **PWR 회로(스키매틱 KEYS · NuttX 보드 문서 · AXP2101 데이터시트 V1.4)**: Key1을 누르면 `PWRON`(AXP2101 30번 핀, 내부 100k 풀업 to VINT)이 GND로 당겨지고 RP6 510R → T1(BSS138 N-MOSFET) 게이트(R11 1K)가 LOW가 됩니다. T1 소스 GND · 드레인 `SYS_OUT`은 R8 10K로 VCC3V3 풀업 → ESP32-S3 **GPIO16** (MCU 핀 24). 그래서 안 누르면 T1 ON → GPIO16 **LOW**, 누르면 T1 OFF → GPIO16 **HIGH (active high)**. 내부 풀업/풀다운 없이 입력으로만 읽습니다.
    - AXP2101 쪽은 `REG 0x27[5:4] IRQLEVEL`(기본 1.5s) 미만으로 떼면 `INTSTS2(0x49)` bit3 `POWERON Short PRESS IRQ`(RW1C, INTEN2 0x41 bit3 기본 1b)만 세웁니다. `power_pwr_short_press_take()`가 이 비트를 읽어 `0x08`을 써서 그 비트만 지우고 true를 돌려줍니다. `REG 0x27[3:2] OFFLEVEL`(기본 6s) 전원 꺼짐과 `REG 0x22` 등은 손대지 않습니다. AXP_IRQ 핀은 MCU에 연결돼 있지 않아(RP5 10K 풀업만) 폴링합니다.
    - `voice.c` `key_task`가 15ms마다 GPIO16을 디바운스(40ms·active high)하고, 150ms마다 AXP2101 비트도 확인합니다. 1.5초(`BTN_PWR_SHORT_MAX_MS`) 안에 떼면 `pwr_back_to_clock()` → `voice_is_active()`면 건너뛰고, 아니면 `ui_return_to_clock()`이 `s_listening`/문구/`s_listen_seq`를 정리하고 `ui_set_mode(UI_MODE_CLOCK)`을 부릅니다(이미 시계면 false). 두 경로가 같은 누름을 두 번 알려도 `PWR_DEDUPE_MS`(500ms) 안에는 한 번만 처리합니다. 부팅 때는 `power_pwr_short_press_clear()`로 남은 비트를 비웁니다.
    - **KITT**: `kitt_timer_cb()`는 `esp_timer_get_time()`으로 `dt_ms`를 구해 1~120ms로 클램프하고 `KITT_SPEED_Q8_S = 110 × 25 = 2750 Q8/s`(소수 나머지는 `s_kitt_frac`에 누적)로 이동합니다. `s_kitt_lively`는 속도에 쓰지 않습니다(밝기·꼬리 길이만). 숨은 동안은 시각만 갱신해 다시 보일 때 공백이 반영되지 않게 합니다.
    - **mDNS**: `idf_component.yml`에 `espressif/mdns: "^1.3.0"`, `CMakeLists.txt` REQUIRES `mdns`. `wifi_mgr.c` `mdns_start_once()`가 Wi-Fi 연결 직후 한 번만 `mdns_init()` → `mdns_hostname_set("gonibot")` → `mdns_instance_name_set("Gonibot")` → `mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0)`를 부릅니다. 접속 주소는 `http://gonibot.local`입니다.
    - **호출 응답 캐시**: `WAKE_REPLY_TEXT "네, 주인님! 말씀하세요."` · `WAKE_REPLY_NAME "wake_reply_master2.wav"`. 큰 눈 아래 문구도 `WAKE_REPLY_TEXT`를 그대로 씁니다.

22. **v0.6.4 음성 브리핑 명령 · 연속 대화(맥락 + 후속 청취)**:
    - **음성 브리핑**: `voice.c` `do_record_cmd()`에서 `from_wake && text[0]`이면 채팅보다 먼저 `is_briefing_request(text)`를 본다. 공백·문장부호를 지운 정규화 문자열에 `브리핑`(또는 `briefing`)이 있고 `설정·변경·바꿔·수정·등록·예약·알람·알림·리마인더·타이머·스케줄·취소·삭제·보내·전달·만들·작성·꺼·켜`가 없으면 `do_briefing()`(Gist `briefing_audio_url` → 없으면 `briefing_text` TTS)을 바로 실행한다. `BRIEF_AUTOPLAY`는 **0 그대로** — 자동 낭독을 되살리지 말 것.
    - **대화 히스토리**: `audio.c`의 `s_chat_hist`(PSRAM 힙, `CHAT_HIST_MAX` 6 메시지 × `CHAT_HIST_TEXT` 320B)에 `audio_chat_answer()` 성공 시 user/assistant 쌍을 쌓고 `[PICKLE]` 표시답은 넣지 않는다. 요청 JSON은 `CHAT_BODY_MAX` 8,192B(PSRAM)에 시스템 프롬프트 → 히스토리 → 현재 질문 순서로 만든다(남는 공간이 없으면 거기서 끊음). `audio_chat_history_clear()`는 `voice.c` `conv_history_prepare()`(마지막 대화 뒤 `CONV_HIST_TIMEOUT_MS` 3분 경과 또는 명시적 종료)와 `conv_history_reset()`(종료 의사)에서 부른다.
    - **연속 대화 루프**: 첫 답변 TTS 뒤 `conversation_followup_loop(2)` — `CONV_FOLLOWUP_GAP_MS` 250ms 뒤 `ui_voice_listen(true, "더 말씀하세요")` → `capture_pcm(VOICE_WAKE_REC_SEC, true, CONV_LISTEN_WAIT_MS 5000, …)` → Whisper(STT_PROMPT_KO) → 히스토리를 이어 `audio_chat_answer()` → TTS. 최대 `CONV_MAX_TURNS` 8턴(첫 질문 포함). 후속 질문은 메모로 저장하지 않는다(첫 명령만 기존처럼 저장).
    - **종료·취소**: `samples <= 0`·피크 < `VOICE_STT_MIN_PEAK`·무음 환각/메아리 → `ui_voice_listen_done(NULL, 800)`. `is_end_intent()`(정규화 24바이트 이하 + `그만·됐·고마·고맙·감사·수고·종료·끝·잘가·잘있어·빠이`)이면 히스토리 초기화 후 `ui_voice_listen_done("네, 또 불러주세요", 1500)`. 후속 답이 `[PICKLE]`이면 `do_pickle_dispatch()` 후 루프 종료.
    - **PWR 취소**: 후속 청취 중에는 `s_conv_listening=true`이고 캡처 때문에 `s_recording=true`라 `voice_is_active()`가 참이다. 그래서 `pwr_back_to_clock()`은 `voice_is_active()`보다 **먼저** `s_conv_listening`을 보고 `s_conv_cancel=true` + `ui_return_to_clock()`을 한다. `capture_pcm()`은 100ms 조각마다 `s_conv_cancel`을 확인해 즉시 빠져나오고, 루프는 시계 화면을 다시 건드리지 않고 return한다. 스피커 재생·변환 중에는 기존처럼 PWR 복귀를 건너뛴다.

23. **v0.6.5 보드 자체 알람·타이머**:
    - **저장**: `alarm.c`의 `s_store`(약 392B BSS)를 NVS `gonibot` 키 **`alarms`** blob 하나로 저장한다. 슬롯 8개(`ALARM_MAX_SLOTS`), 모든 시각은 UTC epoch(`int64_t target`)이며 KST 표시는 `+9h` 후 `gmtime_r`. 뮤텍스(`s_mtx`)는 `alarm_init()`(app_main, `timesync_restore()` 뒤)에서 만든다 — voice·btn·LVGL·httpd 네 태스크가 같이 부른다.
    - **도래 감지**: `voice_task` 맨 위에서 `timesync_valid()`일 때만 `alarm_take_due()`를 부른다. `ALARM_GRACE_SEC`(300초) 넘게 지난 알람은 버린다. 상시 호출어 감시 중에는 `hotword_monitor_loop()`가 30ms마다 `alarm_has_due()`를 보고 마이크를 닫고 빠져나온다.
    - **울림**: `do_alarm_ring()`은 음성 태스크에서만 실행한다(오디오 호출을 한 태스크로 묶는 기존 규칙). `ui_show_alarm()` → `UI_MODE_ALARM` 레이어(scr 자식, 알람 중에는 다른 모드 전환을 `ui_set_mode()`가 무시). 딩동 + TTS 문장을 첫 회 한 번만 PSRAM(`s_alarm_wav`, `ALARM_TTS_BUF_MAX` 512KB)에 받아 캐시하고 `ALARM_RING_WAIT_MS`(5초) 간격으로 반복, `ALARM_RING_TIMEOUT_MS`(120초)에 스스로 멈춘다. 끝나면 `alarm_ring_finish()`로 슬롯을 비활성화·저장한다(일회성).
    - **끄기**: `key_task`(PWR은 `pwr_back_to_clock()` 맨 앞, `+/KEY`·`BOOT/-`는 짧게/길게 누름)과 알람 레이어 `LV_EVENT_CLICKED`가 `alarm_ring_stop()` + `ui_return_to_clock()`을 부른다. `do_alarm_ring()`은 `audio_play_abort_set(alarm_ring_stop_ptr())`으로 중단 플래그를 넘겨 `play_tone()`·`wav_stream_play()`가 조각(64~128ms)마다 확인한다(평소에는 NULL이라 기존 재생과 똑같다).
    - **볼륨**: `audio_volume_temp_set(60)`은 `s_vol_temp`만 바꾸고 `audio_vol_effective()`(spk_open의 코덱 볼륨, `audio_gain_q8`)가 쓰는 임시값이다. NVS `vol`과 `audio_volume_get()`은 건드리지 않는다. 0%(음소거)는 상향하지 않는다.
    - **AI 태그**: `audio_chat_answer()`가 `s_chat_sys`(PSRAM 4096B)에 현재 KST 시각을 채운 `CHAT_SYSTEM_KO`를 넣는다. `[ALARM_...]`이 `[PICKLE]`보다 먼저다(`audio_chat_is_alarm()`), 그 답은 히스토리에 넣지 않는다. 알람·타이머는 `[PICKLE]` 목록에서 빠졌다 — `[PICKLE]`은 세금계산서·납품·매입·매출·메일·시트·일정·전화·문자만.
    - **표시**: 시계 하단 줄(`deskclock.c` `update_hint()`)은 알람이 있으면 9초 주기 4s “아리야” → 3s 알람 → 2s IP. 알람 레이어 레이아웃은 `clock184` y 58 · `alert22` y 282 · `hint16` bottom -30 (탁상시계 좌표와 같은 값).
    - **웹**: `GET /api/info`의 `alarms` 배열(`slot·kind·target·time·desc`)·`alarm_ringing`, `POST /api/alarm/delete`(`{"slot":N}` | `{"all":true}`).

24. **v0.6.6 128GB SD카드 활용 4종 + SD 진단 + 알람 테두리**:
    - **SD 진단**: `memo_store.c` `mount_sd()`가 `bsp_sdcard_mount()` 실패 시 `s_sd_err`(esp_err_t)·`s_sd_errno`를 저장한다. `memo_store_sd_error_name/code/errno/hint()`를 `/api/info`의 `sd` 객체와 웹 상태 화면에 그대로 표시한다. 자동 포맷은 하지 않는다(`CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL=n` 유지). ESP_FAIL=exFAT/포맷 불일치 의심, ESP_ERR_TIMEOUT=카드 없음/접촉 불량.
    - **SD 활용 폴더 (`sd_store.c/.h`)**: `memo_store_init()`이 SD 마운트에 성공하면 `sd_store_init()`이 `/sdcard/{sounds,tts,bg,logs}`를 만들고 `s_ready=true`. `sd_store_ready() = s_ready && memo_store_on_sd()` — SD가 없거나 SPIFFS 폴백이면 로그·알람음·TTS 캐시·배경은 조용히 비활성(기존 동작 그대로).
    - **메모 대용량**: SD 보관 `MEMO_MAX_FILES_SD 1000`, 저장 뒤 여유 `MEMO_SD_MIN_FREE`(50MB) 밑일 때만 오래된 것 정리. 디렉터리 스캔은 `count_minmax()`(개수·min·max id)와 `memo_store_get()`의 상위 k 선택(배열 30개)으로, `ids[32]` 고정 배열을 없앴다. `memo_store_count()`는 3초 캐시(저장 시 `s_count_ms=0`). 웹 목록은 최신 `MEMO_WEB_LIST_MAX`(30)건 + `total`.
    - **알람음**: `voice.c` `alarm_sound_play()` — `memo_store_on_sd() && sd_alarm_sound_exists()`면 `audio_play_wav_file("/sdcard/sounds/alarm.wav")`, 실패·없음이면 `audio_play_dingdong()`. 업로드는 `POST /api/sd/alarm-sound`(본문 WAV, 2MB 상한, `sd_wav_validate_file()`로 PCM format 1·1/2ch·8/16bit·8~48kHz·data 확인 → `alarm.tmp`→`alarm.wav`), 삭제 `/api/sd/alarm-sound/delete`, 테스트 `/api/sd/alarm-sound/test`(voice 큐 `CMD_ALARM_SOUND_TEST`).
    - **TTS 캐시**: `audio_tts_speak()`가 SD 준비 시 `sd_tts_hash(text,len)` FNV-1a로 `/sdcard/tts/tts_<hash>_<len>.wav`를 찾아 있으면 API 없이 재생. 처음 받은 WAV는 **재생을 마친 뒤** 저장(지연 없음), `SD_TTS_MAX_BYTES`(2.4MB) 이하만, `sd_tts_cache_saved()`가 120개 초과 시 가장 오래된 것 삭제. `audio_tts_wav_buffer()`(호출 응답·알람 TTS)는 그대로다.
    - **배경**: `/sdcard/bg/wallpaper.bin` = 480×480 RGB565 리틀엔디언 460,800B. 웹 `imageToRgb565()`(canvas cover-fit → RGB565 LE) → `POST /api/sd/bg/upload` → `wallpaper.tmp`→`wallpaper.bin`, NVS `bg_on=1`. `ui_wallpaper_refresh()`가 파일을 LVGL 락 밖에서 PSRAM(460KB)으로 읽고, 락 안에서 `s_wall`(lv_image, `lv_image_dsc_t` RGB565)을 `s_clock` 맨 뒤(index 0)에, 검정 60% 막 `s_wall_dim`을 index 1에 만든다. 꺼짐/없음이면 두 객체를 삭제만 해 기존 검은 화면과 1px도 다르지 않게 유지. 적용/해제는 `POST /api/sd/bg?on=0|1`, 삭제 `/api/sd/bg/delete`. 부팅 때는 `app_main()`이 `voice_init()`(SD 마운트) 뒤에 `ui_wallpaper_refresh()`를 부른다.
    - **오프라인 로그**: `sd_log(tag_fmt...)`가 `YYYY-MM-DD HH:MM:SS ...`(시각 미동기화면 `[+Ns]`)로 `/sdcard/logs/gonibot.log`에 이어 쓰고 1MB 초과 시 `gonibot.log.1`로 rename. 뮤텍스 보호, SD 준비 전이면 no-op. 호출 위치: `voice.c`(BOOT/WAKE/ALARM/MEMO/CHAT/BRIEF/ERR), `main.c`(`status_timer` Wi-Fi 연결 전환 때만 WIFI, 부팅 BOOT). 조회 `GET /api/sd/log?max=&dl=1`, 비움 `POST /api/sd/log/clear`.
    - **SD 표시**: `ui.c` `s_lbl_sd` — 상단 상태 줄 (72,12) montserrat_14 "SD". `ui_set_link()`가 매초 `memo_store_on_sd()`를 보고 색을 바꾼다: 인식 = `#4A9EFF`(파랑), 미인식 = `#FF4D4F`(빨강). 항상 표시. 배지·시계·KITT·버전·배터리와 겹치지 않는 빈 자리.
    - **알람 울림 표시(v0.6.6 변경)**: `UI_MODE_ALARM`에서도 `s_clock`을 숨기지 않는다(`apply_mode`). `s_alarm`은 배경 투명·테두리 0의 클릭 영역(480×480)이고, 그 안에 두께 `ALARM_BORDER_W`(14px) 막대 4개(`s_alarm_bar[4]`)만 #FF3B30으로 둔다. `alarm_blink_timer_cb`가 `ALARM_BLINK_MS`(900ms)마다 `s_alarm_blink_cols` 6색(빨강→주황→노랑→초록→파랑→보라)을 `alarm_strips_color()`로 순환(띠 영역만 갱신). 터치(`alarm_layer_cb`)·물리 버튼은 기존처럼 `alarm_ring_stop()` + `ui_return_to_clock()`.
    - **부팅 비프(v0.6.6 → v0.6.7 상향)**: `voice.c` `boot_beep_once()`가 `audio_play_boot_beep()` 한 곳만 부른다 — 스피커를 한 번만 열고 160ms 무음 워밍업 뒤 1568Hz 160ms → 70ms 무음 → 2093Hz 240ms → 60ms 무음(amp 0.72, 8ms 페이드). 음소거(0%)는 즉시 return, 1~74%면 `audio_volume_temp_set(75)` → 끝난 뒤 `-1`(NVS `vol` 불변).
    - **웹 API 추가 8개**: `/api/sd/log`(GET), `/api/sd/log/clear`, `/api/sd/alarm-sound`, `/api/sd/alarm-sound/delete`, `/api/sd/alarm-sound/test`, `/api/sd/bg/upload`, `/api/sd/bg`, `/api/sd/bg/delete` — `cfg.max_uri_handlers` 40 → 48.

25. **v0.6.7 부팅 비프음 상향 · 실시간 마이크 레벨 게이지** (게이지 모양·감도는 v0.6.8에서 변경 — 아래 26):
    - **부팅 비프 (`audio.c` `audio_play_boot_beep()`)**: `spk_open(AUDIO_REC_RATE)` 한 번 → 160ms 무음 워밍업 → 1568Hz 160ms(amp 0.72, 8ms 페이드) → 70ms 무음 → 2093Hz 240ms → 60ms 무음 → `spk_close()`. 볼륨 0%면 즉시 false. 1~74%면 spk_open 전에 `audio_volume_temp_set(75)`를 걸고 닫은 뒤 `-1`로 원복한다(코덱 볼륨·`audio_gain_q8()` 모두 유효 볼륨을 읽으므로 열기 전에 걸어야 한다). 기존 `play_tone`·`audio_play_beep`·`audio_play_dingdong`은 그대로.
    - **마이크 레벨 (`voice.c`)**: `mic_level_publish(rms)`가 `rms × 100 / MIC_LEVEL_FULL_RMS(2000)`을 0~100으로 자르고 어택 `(t-cur+1)>>1`·릴리즈 `(cur-t+3)>>2`로 스무딩해 `atomic_int s_mic_level`·`atomic_llong s_mic_level_us`에 쓴다. 호출 위치는 `hotword_monitor_loop`(30ms 프레임)·호출어 후보 캡처 루프·`capture_pcm`(100ms 조각)뿐 — **새 마이크 스트림을 열지 않는다**. `voice_get_mic_level()`은 400ms 넘게 갱신이 없으면 0(마이크 닫힘·스피커 재생 중).
    - **게이지 (`mic_gauge.c/.h`)**: `mic_gauge_create(parent, x, y, w, h)`가 5칸 세로 바(비율 55/80/100/82/60%)를 만들고 100ms `lv_timer`가 `voice_get_mic_level()`을 다시 어택/릴리즈 스무딩해 높이·색을 바꾼다(값이 바뀐 칸만). 색은 어두운 시안(0) → 초록(35) → 노랑(70) → 주황(100). 부모 레이어가 숨겨져 있으면 그리지 않고 `s_disp=0`. v0.6.7 배치(v0.6.8에서 26번으로 대체): 탁상시계 `(199, 250)` 82×34 · 큰 눈 `s_face`에 `(199, 94)` 82×34. `main/CMakeLists.txt` SRCS에 `mic_gauge.c` 추가.

26. **v0.6.8 게이지 가운데 확장 수평 바 · 감도 상향**:
    - **모양 (`mic_gauge.c/.h` `mic_gauge_create_center(parent, x, y, w, h)`)**: 어두운 트랙(`G_COL_TRACK #15242A`, 반지름=h/2) 위에 가운데 정렬된 채움 바가 레벨에 비례해 좌우 같은 길이로 커진다. 채움 폭은 짝수로 맞춰(`fw & ~1`) 좌우 확장이 1px까지 대칭이고, 레벨>0이면 최소 6px(가운데 점), 0이면 숨김. 색은 기존 `gauge_color()` 그대로(어두운 시안 `#1E4E58` → 초록 `#34C759` → 노랑 `#FFD60A` → 주황 `#FF9C33`), 같은 `s_disp` 스무딩·100ms 타이머·`gauge_shown()` 숨김 건너뛰기를 공유한다(`kind=1`). 시계용 `mic_gauge_create()`(5칸 세로)는 그대로 남아 있다.
    - **큰 눈 (`ui.c`)**: `s_face`에 `mic_gauge_create_center(s_face, 120, 370, 240, 10)`. 눈 스프라이트 `G_BIG` top_y 142 + h 216 = 358, 시선 ±5 → 최대 363. `s_listen_lbl`(alert22 line_height 27 × 최대 3줄 = 81, bottom −12) 위 끝 y 387. 그 사이 각 7px 여유 — 눈·문구와 겹침 0px.
    - **탁상시계 (`deskclock.c`)**: `mic_gauge_create_center(parent, 120, 335, 240, 10)` — 날짜 라벨(date24 line_height 29, y 290~319) 아래·날씨 라벨(weather22 27, y 361~388) 위, 각 16px 여유. `[녹음]` 버튼(x 398~462, y 348~388)·시계 숫자(y 58~279)·하단 안내 줄(y 436~456)과 겹침 0px. 좌표를 옮길 때는 이 여유(≥7px)를 유지하세요.
    - **감도 (`voice.c` `mic_level_publish`)**: `MIC_LEVEL_FLOOR_RMS 50`·`MIC_LEVEL_HALF_RMS 250`, `t = (rms − 50)×100 ÷ (rms − 50 + 250)` (rms ≤ 50 → 0). 집 유휴 20~60 → 0~4%, 말소리 250 → 44% · 600 → 69%, 1500 → 85% · 4000 → 94%. 예전 선형 `MIC_LEVEL_FULL_RMS 2000`은 말소리에서 12~25%밖에 안 올라 안 움직이는 것처럼 보였다. 어택 `(t−cur+1)>>1`·릴리즈 `(cur−t+3)>>2` 스무딩과 400ms 타임아웃(`voice_get_mic_level`)은 유지.

27. **v0.6.9 큰 눈 화면 게이지 30ms 서브프레임 일치 (`voice.c` `capture_pcm`)**:
    - **원인**: `hotword_monitor_loop`는 30ms 프레임 RMS를 초당 33회 `mic_level_publish`, `capture_pcm`은 100ms 조각 평균 RMS를 초당 10회만 발행 → 100ms 평균은 피크가 뭉개져 낮고 어택 스무딩(`>>1`)도 3.3배 느림.
    - **수정**: `capture_pcm`에서 100ms 조각 `dst + total`(길이 `n`)을 `HOTWORD_FRAME_SAMPLES`(480샘플 = `AUDIO_REC_RATE*30/1000`) 단위로 나눠 각 서브프레임 RMS로 `mic_level_publish()` 호출(마지막 자투리는 남은 길이). 녹음/VAD용 100ms `rms`·`peak`·`VOICE_SPEECH_RMS` 판정은 그대로.

28. **v0.7.0 매입가·납품단가·마진·매출 음성 응답 연동 (gonibot-prices.json)**:
    - **수신 (`status_client.c`)**: `status_task`가 5분 주기(부팅 직후·웹 [지금 새로고침])마다 `fetch_once()`(기존 상태 raw URL)에 이어 `fetch_prices_once()`를 부른다. 1차는 `GIST_API_URL`(`https://api.github.com/gists/d2eea9080c5b8b17ae58efa64f22921d`, `Accept: application/vnd.github+json`, `User-Agent: gonibot/<ver>` — 필수)을 받아 `prices_extract_from_api()`로 `files["gonibot-prices.json"]["content"]`를 꺼낸다. 실패 시 2차로 `PRICES_URL_DEFAULT` raw URL을 직접 받는다. `status_client_get_prices_info()`/`status_client_prices_json()`으로 다른 태스크에 공개.
    - **압축 스키마 (실제 Gist)**: `{"u":"12-19 10:55","p":[[품명,원/kg,입고일]..] (25개),"d":[[거래처,품목,납품단가,대외비 원가,마진율]..] (13개),"s":{"j":[제일 소매 누적,일수,일평균,목표,달성률%,{일:매출}],"g":[곤이네 가맥집 누적,일수,일평균,{일:매출}],"dm":납품 별도 합계}}` — 1,564바이트. `prices_parse_meta()`는 `u`/`p`/`d`를 읽고 예전 긴 스키마(`updated`/`purchase`/`delivery`)도 받아 준다. `d`의 원가·마진율이 `null`인 품목(국거리·사골)은 대외비에 없음, 사골 15000은 건당.
    - **버퍼·백업**: 본문 PSRAM 8KB ×2(현재/수신, 번갈아 스왑) `PRICES_BODY_MAX`, Gist API 응답 PSRAM 48KB `PRICES_API_BODY_MAX`(현재 약 15.7KB — `history` 배열이 개정마다 늘어남). SD 준비 시 `/sdcard/gonibot_prices.tmp` → `/sdcard/gonibot_prices.json` 백업, 부팅 뒤 데이터가 없으면 SD 백업을 한 번 불러온다(`s_prices_sd_tried`). SD가 없으면 PSRAM 캐시만 유지.
    - **프롬프트 (`audio.c`)**: `chat_sys_append_data()`가 `CHAT_SYSTEM_KO`(현재 시각·알람 규칙·`[PICKLE]` 규칙) 뒤에 ① 마감·납품 상태(`sales_missing`·`deliveries`·`updated`) ② 압축 스키마 설명과 JSON 원문 ③ 매입가·납품단가·마진·매출·미입력·납품 질문은 `[PICKLE]`로 넘기지 말고 직접 답하라는 v0.7.0 규칙(원가→판매가→단위당 남는 금액→판매가 기준 마진율→원가 대비 수익률, 1근=600g, 소매/납품 분리, 없는 품목은 "시트 기준 목록에 없어요"/"업데이트 시각 기준이에요")을 붙인다. `CHAT_SYS_MAX` 4,096 → 20,480B, `CHAT_BODY_MAX` 10,240 → 32,768B(모두 PSRAM 힙 `s_chat_sys`/`s_chat_body`). 상태 스냅샷은 `s_chat_st`(PSRAM, `audio_bufs_ensure()`에서 할당) — **스택에 두지 않는다**. 답변 버퍼는 `voice.c` 2곳·`voice_status_t.last_answer` 320 → 512B.
    - **웹**: `GET /api/info`의 `status.prices`(`valid·last_ok·on_sd·updated·purchase·delivery·fetched·error`), `main/web/index.html` 상태 카드 `#stPrices` 줄(`매입 25개 · 납품 13개 · 12-19 10:55`).

29. **v0.7.1 말 끝나기 전 끊김 방지 (`voice.c` `capture_pcm`)**:
    - **원인**: 발화 후 `silence_ms >= 1500`(1.5초)만으로 녹음을 끊고 "생각 중"으로 넘어갔고, 발화 판정이 100ms 평균 `rms > VOICE_SPEECH_RMS`(250)만 봐서 조용한 말이나 흐려지는 어미에서 평균이 250 아래로 떨어지면 말하는 도중에도 `silence_ms`가 쌓였다.
    - **수정**: `#define VOICE_END_SILENCE_MS 2800`을 추가하고 종료 조건을 `silence_ms >= VOICE_END_SILENCE_MS`로 변경. 30ms 서브프레임 루프(`HOTWORD_FRAME_SAMPLES`)에서 `sub_rms`의 최대값 `max_sub_rms`를 계산한다. 발화 시작(`!speech`)은 기존처럼 `rms > VOICE_SPEECH_RMS`만 본다(소음 오발화 방지). 이미 `speech == true`인 뒤에는 `rms > VOICE_SPEECH_RMS || max_sub_rms > VOICE_SPEECH_RMS`이면 `silence_ms = 0`으로 리셋한다. 무음 취소(`no_speech_cancel_ms`·`peak >= VOICE_VAD_MIN_RMS`)와 호출어 감시(`hotword_monitor_loop`)·게이지 발행은 그대로. 다른 모듈은 무수정.

30. **v0.8.0 대화 개선 통합 (`voice.c` 중심, `ui.c` 터치 한 줄, `voice.h`)** — v0.7.1 VAD 개선 포함:
    - **VAD (v0.7.1 포함)**: `VOICE_END_SILENCE_MS` 2800ms + `capture_pcm()`의 30ms 서브프레임 `max_sub_rms`가 `VOICE_SPEECH_RMS`(250) 위면 발화 중으로 보고 `silence_ms = 0`. 발화 시작은 100ms 평균 `rms`만.
    - **미완성 문장 재청취**: `is_incomplete_utterance()` — 말끝이 `...`/`…`/`,`/`—`이거나(UTF-8 `\xE2\x80\xA6`·`\xE2\x80\x94`), 끝 문장부호를 뗀 마지막 낱말이 추임새·연결어(잠깐만·그러니까·있잖아·그런데·그니까·말이야·잠깐·저기·근데·그리고·음·어·그·아니)이고 앞이 공백/시작일 때 true. `relisten_if_incomplete()`가 `relisten_append()`로 `ui_voice_listen(true, "계속 말씀하세요")` → `capture_pcm(VOICE_WAKE_REC_SEC, true, CONV_LISTEN_WAIT_MS)` → `audio_stt_wav(STT_PROMPT_KO)` → 앞 텍스트에 공백으로 붙임. 최대 2회, PWR(`s_conv_listening`)로 취소 가능. `do_record_cmd()`(메모 저장 뒤)와 `conversation_followup_loop()`에서 호출.
    - **첫 문장 먼저 말하기**: `sentence_split_pos()` — 전체 16바이트 이상일 때 첫 `.`/`!`/`?`(+공백·줄바꿈) 또는 줄바꿈 위치를 찾는다. 첫 문장 8바이트·나머지 6바이트 미만이면 나누지 않는다. `speak_answer(char *text, &aborted)`가 `text[split]`을 잠시 `'\0'`으로 끊어 첫 문장을 `audio_tts_speak()`로 먼저 재생하고 복원 뒤 나머지를 이어 재생한다(호출자 `answer[512]`는 수정 가능 버퍼).
    - **말하는 중 즉시 끊기(바지-인)**: `s_tts_playing`/`s_tts_abort` + `voice_tts_abort()`(voice.h 공개). `speak_answer()`가 재생 전후로 `audio_play_abort_set(&s_tts_abort)`/`NULL`. 호출 곳: `ui.c` `screen_pressed_cb()`의 `s_listening` 분기(큰 눈 터치), `pwr_back_to_clock()`(알람 다음, `s_conv_listening` 앞), `key_task()`의 `+/KEY` 길게 누름(알람 분기 다음, `CMD_KEY_PRESS` 대신). 끊으면 실패 처리 없이 `true`+`aborted=true`로 돌리고 바로 다음 질문 청취(`conversation_followup_loop` 계속)로 복귀. 알람 끄기는 기존 `alarm_ring_stop_ptr()` 플래그 그대로.
    - **변경 파일**: `VERSION`, `main/app_config.h`(FW_VERSION 0.8.0), `main/voice.c`, `main/voice.h`, `main/ui.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

31. **v0.9.0 구글 시트 4곳 전체 데이터(64KB) 수신·응답 확장 (`app_config.h`, `status_client.c/.h`, `audio.c`)** — v0.8.0 기능 무수정:
    - **스키마 (실제 Gist `gonibot-prices.json`, 64KB 이내)**: `u`=기준 시각 · `p`=매입원장 품목별 요약 배열(객체: `n` 품명, `v` 거래처, `o` 원산지, `st` 보관상태(null 가능), `lp` 최신단가 원/kg, `pp` 직전단가, `ld` 최근입고일, `cnt` 입고건수, `w` 최근 입고중량 kg 배열, `avg_w` 평균중량, `box_kg` 추정 1박스 평균 kg(null이면 추정 불가)) · `d`=활성 거래처별 `[거래처, 품목, 납품단가, 대외비 원가, 마진율(%숫자), 작업내용/비고]` · `dl`=11~12월 납품장부 전체 `[날짜, 거래처, 품목, kg, 단가, 금액, 계산서상태, 발행일, 입금상태, 비고]` · `s.j`=`{tot,days,avg,goal,pct,nov,rows}`(`rows` 11~12월 일별 `[날짜, 카드, 현금, 온누리, 상품권, 서울페이, 제로페이, 계좌입금, 합계]`, 합계에 '기타' 카드·QR이 합산에만 들어갈 수 있음) · `s.g`=`{tot,days,avg,nov,rows}`(`rows` `[날짜, 카드, 현금, 합계]`) · `s.dm`/`s.dm_nov`=납품 별도 합계. **구 1.5KB 스키마와 하위 호환 100%** (`p` `[품명,원/kg,입고일]`, `d` 5칸, `s.j`·`s.g` 배열, `dl` 없음).
    - **버퍼 (모두 PSRAM 힙, 스택 금지)**: `PRICES_BODY_MAX` 65,536(현재/수신 2개), `PRICES_API_BODY_MAX` 131,072(Gist API 응답), `CHAT_SYS_MAX` 65,536(`s_chat_sys`), `CHAT_BODY_MAX` 98,304(`s_chat_body`). `PRICES_BODY_MAX`가 64KB 상한이므로 시트 JSON이 64KB를 넘으면 "raw 응답이 너무 큼"으로 거부된다. `s_chat_sys`가 64KB에서 잘리면 `시스템 프롬프트 잘림` 경고 — JSON이 대략 50KB를 넘으면 잘릴 수 있다(현재 실데이터 17,949B → 프롬프트 약 24KB).
    - **`prices_parse_meta()`**: `u`(없으면 `updated`), `p`(없으면 `purchase`), `d`(없으면 `delivery`) 배열 개수에 더해 **`dl` 배열 개수를 `delivery_log_count`**로 센다(없으면 0). cJSON으로 DOM을 만들므로 45KB급 JSON에서는 노드 할당이 내부 RAM을 넘으면 PSRAM으로 흘러간다(`SPIRAM_USE_MALLOC`, 실패 시 "JSON 해석 실패" 후 이전 데이터 유지).
    - **프롬프트 (`audio.c` `chat_sys_append_data`)**: 새 스키마 설명 + 답변 규칙 — 매입가·이전 단가·입고 중량·박스당 평균 kg·거래처별 납품단가·원가·마진(1근=600g)·지난 납품 이력·계산서/입금 상태·일별 매출·결제수단은 `[PICKLE]` 대신 JSON에서 직접 계산, JSON에 정말 없을 때만 "시트 데이터에 없어요", 소매(`s.j`·`s.g`)와 납품(`s.dm`) 절대 혼합 금지, 2~3문장 구어체. `CHAT_SYSTEM_KO`의 기존 규칙·알람 태그 규칙은 그대로 둔다.
    - **변경 파일**: `VERSION`, `main/app_config.h`, `main/status_client.c`, `main/status_client.h`, `main/audio.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

32. **v0.9.1 알람 딩-동 2연속 · 알람 울림 중 음성 끄기 (`audio.c/.h`, `voice.c`, `app_config.h`)** — v0.9.0 기능 무수정:
    - **딩-동 2연속 (`audio.c` `audio_play_alarm_chime()`)**: 스피커를 한 번만 열고(`spk_open` 1회) 160ms 무음 워밍업 → 딩(1318Hz 160ms) → 무음 50ms → 동(1046Hz 220ms) → 무음 180ms → 딩 → 무음 50ms → 동 → 무음 60ms(진폭 0.60, 8ms 페이드). 조각(`TONE_BUF_SAMPLES` 2048)마다 `play_abort()`(=`s_play_abort`) 확인. 기존 `audio_play_dingdong()`(play_tone 2회)·`audio_play_boot_beep()`·`boot_beep_write()`는 그대로. `voice.c` `alarm_sound_play()`가 커스텀 SD `alarm.wav`가 없을 때만 이 함수를 부른다(알림음 테스트 `CMD_DINGDONG`은 기존 `audio_play_dingdong()` 유지).
    - **음성 끄기 대기 (`voice.c` `alarm_wait_voice_or_stop()`)**: `do_alarm_ring()`의 `alarm_wait_ms(ALARM_RING_WAIT_MS)`를 대체. `oai_key_is_set()` 꺼짐·`s_rec_buf==NULL`이면 기존 `alarm_wait_ms()` 폴백. 120ms 여운 뒤 `alarm_voice_capture()` — `ALARM_VOICE_LISTEN_MS`(3000ms) 동안 마이크를 열고 30ms(`HOTWORD_FRAME_SAMPLES`) 프레임 RMS > `VOICE_VAD_MIN_RMS`(200)로 말소리 시작(앞 3프레임 90ms 여유), 누적 `ALARM_VOICE_MIN_SPEECH_MS`(250ms) 이상 & 피크 ≥ `VOICE_STT_MIN_PEAK`(220)이면 유효, 최대 `ALARM_VOICE_MAX_REC_MS`(2500ms), 발화 뒤 `ALARM_VOICE_END_SILENCE_MS`(600ms) 침묵이면 종료. `s_rec_buf+44`(10초 용량, 최대 5.5초 사용)에 녹음하고 발화 시작 지점을 `memmove`로 앞으로 당긴다. 프레임마다 `alarm_ring_stop_requested()` 확인 → 버튼·터치 끄기 즉시 반응. 스피커가 닫힌 반이중 상태에서만 마이크를 열어 자기 소리 오탐 없음.
    - **키워드 판정 (`voice.c` `alarm_voice_stop_match()`)**: 공백·문장부호 무시한 compact에서 다글자 키워드(`알겠어` `알았어` `알람멈` `알람꺼` `알람정지` `알람끝` `알람그만` `멈춰` `멈추` `그만` `꺼줘` `됐어` `오케이` `확인` `일어났` `중지` `정지` `시끄` `조용`) 부분 문자열, 짧은 `꺼`·`ok`는 낱말 경계 토큰(` 꺼 ` ` 꺼요 ` ` 꺼라 ` ` 꺼버려 ` ` 꺼버려줘 ` ` ok ` ` okay `)만 인정. 인식 결과는 `stt_is_hallucination()`·`stt_is_prompt_echo()` 통과 후 판정. 일치하면 `alarm_ring_stop()` + `sd_log("ALARM", "음성으로 끔: …")` + 확인 비프(`audio_play_beep(1568, 90)`, 끄기 플래그 때문에 `audio_play_abort_set(NULL)` 뒤 재생) → 기존 종료 경로(알람 비활성·시계 복귀). 불일치·무음이면 `ALARM_RING_WAIT_MS`에서 경과 시간을 뺀 만큼 쉬고 다음 반복.
    - **상수 (`app_config.h`)**: `ALARM_VOICE_LISTEN_MS` 3000 · `ALARM_VOICE_MAX_REC_MS` 2500 · `ALARM_VOICE_MIN_SPEECH_MS` 250 · `ALARM_VOICE_END_SILENCE_MS` 600. `FW_VERSION` 0.9.1.
    - **테스트**: `scratch/gonibot-check/check.sh` 통과 · `scratch/gonibot-check/alarm_voice_stop_test.py`(voice.c 본문 추출 컴파일, 끄기 40 + 계속 20 + NULL) 통과.
    - **변경 파일**: `VERSION`, `main/app_config.h`, `main/audio.c`, `main/audio.h`, `main/voice.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

33. **v0.9.2 아리 장기 기억 (`memory_store.c/.h` 신규, `audio.c`, `web_server.c`, `web/index.html`, `main.c`, `app_config.h`)** — v0.9.1 기능 무수정:
    - **저장소 (`memory_store.c`)**: `memo_store_init()`/`memo_store_root()`를 재활용한다 — SD카드가 있으면 `/sdcard/ari_memory.json`, 없으면 SPIFFS 폴백 `/storage/ari_memory.json`(SPIFFS는 폴더가 없어 루트 바로). 형식 `[{"id":1,"t":"...","ts":"12-19 14:00"}]`, 최대 `ARI_MEM_MAX`(100)건 · 항목당 `ARI_MEM_TEXT_MAX`(200바이트 UTF-8, 글자 경계에서 자름). 100건을 넘으면 가장 오래된 것부터 정리. 데이터는 PSRAM 힙(`s_items`, 100×224B≒22KB)에 두고 `s_mtx` 뮤텍스로 httpd·voice 태스크를 보호한다. 쓰기는 `ari_memory.json.tmp`에 전부 쓴 뒤 `remove(path)`→`rename(tmp,path)`(rename 실패 시 직접 복사). JSON 입출력은 이 파일 안에서만 처리한다(cJSON 미사용 — 호스트 시험이 쉽고 조각화 적음).
    - **API**: `mem_store_init()` · `mem_store_add(text,&id)`(공백 정리, 완전 일치 중복은 기존 id 반환) · `mem_store_del_id(id)` · `mem_store_del_match(keyword)`(부분 일치, ASCII 대소문자 무시, 삭제 건수) · `mem_store_clear()` · `mem_store_count()` · `mem_store_backend_name()`("SD"/"SPIFFS") · `mem_store_format_prompt(buf,len)`(최신순 `[ts] 문장 / ...`, 버퍼 초과 안전) · `mem_store_list(out,max)` · `mem_store_apply_tags(text)` · `mem_store_last_error()`. 변경은 `sd_log("MEM", ...)`에도 남는다.
    - **프롬프트 (`audio.c` `chat_sys_append_memories()`)**: `chat_sys_append_data()` 맨 앞에서 `mem_store_format_prompt()` 목록 + 규칙 주입 — "기억해·외워·잊지 마·앞으로는 ~"이면 응답 맨 앞에 `[MEM_SAVE: 짧은 핵심 문장]`, "~ 잊어·기억 지워"면 `[MEM_DEL: 검색어]`, 일반 질문·시트 조회·계산·알람·타이머·피클 명령에는 절대 붙이지 말 것. 목록을 큰 시트 JSON보다 앞에 두어 JSON이 커도 기억이 잘리지 않는다(`CHAT_SYS_MAX` 64KB 그대로).
    - **태그 처리 (`memory_store.c` `mem_store_apply_tags()`)**: `audio_chat_answer()`가 `chat_clean_text()` 직후에 부른다(알람·피클 판정보다 앞). `[MEM_SAVE: ...]` → `mem_store_add()`, `[MEM_DEL: ...]` → `mem_store_del_match()` 후 태그를 문자열에서 지운다(여러 개 루프). 대소문자·공백·전각 콜론을 봐주고, 닫는 `]`나 `:`가 없으면 태그로 보지 않는다. 남은 본문만 화면·TTS·히스토리로 가고, 태그만 있고 본문이 없으면 "네, 기억했어요."/"네, 잊어버렸어요." 등으로 채운다.
    - **초기화**: `main.c` `app_main()`이 `voice_init()`(SD 마운트) 뒤 `mem_store_init()` 호출. `main/CMakeLists.txt` SRCS에 `memory_store.c`. 웹 핸들러는 처음 요청 때도 `mem_store_init()`을 스스로 부른다(여러 번 불러도 안전).
    - **웹 (`web_server.c` · `web/index.html`)**: `GET /api/memories` → `{"ok":true,"backend":"SD|SPIFFS","count":N,"items":[{"id","t","ts"}]}` · `POST /api/memories` `{"text":"..."}` → `{"ok":true,"id":N,"count":N,"backend":...}` · `POST /api/memories/del` `{"id":N}`|`{"all":true}` → `{"ok":true,"deleted":N,"count":N}`. 목록 버퍼는 PSRAM 힙(httpd 스택 8KB 보호). `cfg.max_uri_handlers` 48 → 52. 웹 「🧠 아리 장기 기억」 카드: 저장소 배지·건수·입력창+[기억 추가]·항목별 [삭제]·[전체 삭제], 5초 폴링(시그니처 같으면 다시 안 그림).
    - **테스트**: `scratch/gonibot-check/check.sh` 통과 · `scratch/gonibot-check/memory_store_test.py`(실제 `memory_store.c` 호스트 컴파일·링크, 165개 검사 + 새 프로세스 재시작 복원) 통과.
    - **변경 파일**: `VERSION`, `main/app_config.h`, `main/memory_store.c`(신규), `main/memory_store.h`(신규), `main/CMakeLists.txt`, `main/main.c`, `main/audio.c`, `main/web_server.c`, `main/web/index.html`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.
