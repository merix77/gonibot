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
| **탁상시계 · 날짜 · 날씨 · 하단 IP 줄 · KITT 스캐너** | `main/deskclock.c` | 좌표 `Y_CLOCK=58`, `Y_DATE=290`, `Y_WEATHER=361`, 시계 폰트 `clock184`, v0.4.14 KITT 빨간 LED 막대(`KITT_Y=80`, 250×10, 8칸, 40ms 타이머) |
| **마감·납품 배지 (Gist 연동)** | `main/alerts.c`, `main/status_client.c` | Gist JSON 파싱 + 배지 알약 + 터치 상세 팝업 |
| **"아리야/아리아" 호출어 · 음성메모 · 딩동** | `main/voice.c`, `main/audio.c`, `main/memo_store.c` | 호출어 판정 조각은 `contains_wake_word()`(v0.4.16: 아리야/아리아/알이야/알리아/알리야/하리야/하리아 + ariya/aria/arya, 두 음절 "아리"·"리야"와 일상어 "아니야"·"아이야"·"아기야" 제외), VAD 감도(`noise×3+40`·최소 200 — 집/가게 적응), Whisper STT(`prompt` 힌트는 본 명령만·호출어는 NULL, 환각·메아리 필터), 33dB 게인, SPIFFS 3건(`/storage/memo_NNNN.wav`, v0.4.13: 4→3·여유 256KB·ENOSPC 시 오래된 메모 정리 후 재시도) |
| **브리핑 재생 · 스피커 게인 (v0.4.13)** | `main/audio.c`, `main/app_config.h` | `audio_tts_speak()`·`audio_play_wav_url()`은 WAV 전체를 PSRAM(`AUDIO_WAV_BUF_MAX` 2.5MB)에 받은 뒤 `audio_play_wav_memory()`로 재생(끊김 제거). `wav_stream_play()`·`play_tone()`에 Q8 소프트 게인(볼륨 100% ×2.4, `AUDIO_SOFT_GAIN_MAX_Q8 614`, 75% 위 소프트 니 + ±32767 클램프) |
| **Gist 즉시 새로고침 (v0.4.13)** | `main/status_client.c`, `main/web_server.c`, `main/web/index.html` | `status_client_refresh_now()` → 폴링 태스크 즉시 깨움. 요청 시에만 `?t=<epoch>`(매번 증가) + `Cache-Control: no-cache`/`Pragma: no-cache`. 웹 `소리 · 아침 브리핑` 카드 [상태 새로고침]. `briefing_text` 1024바이트. **v0.4.15**: 요청 버퍼(`status_fetch_buf_t` — 스냅샷+본문 3KB)는 PSRAM 힙, `status` 태스크 스택 12KB, `status_to_json()`도 힙 — **`status_snapshot_t`를 절대 지역변수로 두지 않는다** |
| **호출 응답 음성 캐시("네, 말씀하세요!")** | `main/voice.c`, `main/audio.c` | `wake_cache_task` → TTS 1회 → `/storage/wake_reply.wav` + PSRAM |
| **음성 상태 표시(큰 눈 · 결과 문구 · 시계 복귀)** | `main/ui.c`, `main/eye.c` | `ui_voice_listen()`, `ui_voice_listen_done()` |
| **공릉동 날씨 · 시간 동기화** | `main/weather.c`, `main/timesync.c` | Open-Meteo HTTPS + `Date` 헤더 백업 + SNTP |
| **와이파이 멀티 슬롯(1~3) · AP 모드** | `main/wifi_mgr.c` | 끊김 시 저장 슬롯 자동 스캔·전환 |
| **웹 제어판 UI · REST API** | `main/web/index.html`, `main/web_server.c` | `/api/info`, `/api/autorot`, `/api/voice/*` 등 |
| **GitHub OTA 업데이트** | `main/ota_github.c`, `docs/manifest.json` | 302 리다이렉트 4KB 버퍼, `gonibot-app.bin` |
| **한글 폰트** | `main/fonts/` | KS X 1001 2,350자 (`clock184`, `date24`, `weather22`, `alert22`, `hint16`) |
| **메모리·Wi-Fi·PSRAM 설정** | `sdkconfig.defaults`, `partitions.csv` | `RESERVE_INTERNAL=64KB`, `ALWAYSINTERNAL=2048` |

---

## 2. 반드시 지킬 하드웨어·메모리 불변 규칙

1. **화면 전송 DMA 메모리 (`screen_rot.c`)**:
   - CO5300 panel io는 `psram_dma_direct=0`이므로 PSRAM 버퍼를 그대로 넘기면 `spi_master`가 32KB 내부 DMA 버퍼를 매번 할당하다 `ESP_ERR_NO_MEM(257)`로 화면 갱신이 멈춥니다.
   - 반드시 부팅 직후 확보한 **내부 DMA 전용 버퍼(`48,000B`)**를 거쳐 `esp_lcd_panel_draw_bitmap()`으로 넘깁니다.
2. **PSRAM 캐시 동기화 (`screen_rot.c`)**:
   - PSRAM 드로우 버퍼를 폴백으로 쓸 때는 반드시 `esp_cache_msync(..., ESP_CACHE_MSYNC_FLAG_DIR_C2M)`를 호출해 가로 줄무늬 잔상을 막습니다.
3. **내부 SRAM 보호**:
   - 큰 버퍼(`audio.c`, `voice.c`)와 플래시/NVS를 쓰지 않는 태스크 스택(`weather`, `status`, `autorot`, `dns`, `KEY3`)은 **PSRAM**에 둡니다.
   - NVS/SPIFFS를 직접 쓰는 태스크(`main`, `lvgl`, `voice`, `httpd`, `ota`, `wifi_mgr`) 스택은 내부 RAM에 유지합니다.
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
   - 호출 응답 캐시(`네, 말씀하세요!`)는 호출어와 무관하므로 호출어를 바꿔도 그대로 쓰면 됩니다.
10. **오디오 버퍼 재생·소프트 게인 (v0.4.13)**:
    - `audio_tts_speak()`·`audio_play_wav_url()`는 **WAV 전체를 PSRAM(`AUDIO_WAV_BUF_MAX` 2.5MB)에 받은 뒤** `audio_play_wav_memory()`로 재생합니다. 스트리밍 재생으로 되돌리면 Wi-Fi가 출렁일 때 브리핑이 다시 끊깁니다.
    - 소프트 게인은 `wav_stream_play()`·`play_tone()` 두 경로에만 있습니다 — 새 PCM 재생 경로를 추가하면 `audio_apply_gain()`을 거쳐야 볼륨이 일관됩니다.
    - 게인은 `audio_volume_get()`에 비례합니다(0% ×1.0 ~ 100% ×2.4, `AUDIO_SOFT_GAIN_MAX_Q8 614`). 볼륨 0은 코덱 자체가 무음.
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
14. **KITT 스캐너 불빛 (v0.4.14)**:
    - `deskclock.c`의 막대는 시계 화면 레이어(`s_clock`)에 만들고, `y=80..89` · `x=115..364`(250×10) · LED 8칸(26×8, 간격 6)입니다. 배지(`y 38~74`)와 초대형 시계 잉크(`y 103~244`) 사이의 빈 띠라 겹치지 않습니다. 좌표를 옮길 때는 배지 아래 최소 6px·시계 잉크 위 최소 14px 여백을 유지하세요.
    - 40ms `lv_timer`(25fps)로 Q8 위치를 굴리고, 바뀐 칸의 `bg_color`만 바꿔 막대 영역만 `lv_obj_invalidate()`합니다. `screen_rot.c`의 전체 폭 밴드 규칙으로 매 프레임 **480×12×2 ≈ 11.5KB**만 SPI로 나갑니다 — 막대 높이(`KITT_H=10`)를 키우면 전송량이 그대로 비례해 늘어납니다.
    - 숨은 화면(큰 눈·알림 상세)에서는 `lv_obj_is_hidden` 부모 체인 확인으로 그리기를 건너뜁니다. 활발 모드는 `voice_is_active()`(녹음·변환·재생/브리핑) → `deskclock_set_lively()`로 조절합니다(평소 1.6초 1왕복·88%, 활발 0.8초 1왕복·100%).
15. **`status_snapshot_t`는 스택에 올리지 않는다 (v0.4.15 — 무한 재부팅 원인)**:
    - 이 구조체는 `briefing_text` 1024 + `briefing_audio_url` 200 + 미입력/납품 배열까지 **1,832바이트**입니다. v0.4.13에서 512→1024로 늘린 뒤 `fetch_once()` 지역변수로 두었더니 `status` 태스크(8KB) 프레임이 **5,672바이트**가 되어, Wi-Fi 연결 1.5초 뒤 Gist HTTPS 요청의 TLS 핸드셰이크가 스택을 넘어 부팅 직후 패닉 재부팅을 반복했습니다.
    - 지금은 `status_client.c`의 **PSRAM 힙 버퍼**(`status_fetch_buf_t`, 첫 요청 때 `heap_caps_calloc`, PSRAM 실패 시 내부 RAM 폴백)를 폴링 태스크가 혼자 씬다. `status_task` 프레임은 **792바이트**.
    - `web_server.c`의 `status_to_json()`처럼 httpd 태스크에서 스냅샷이 필요하면 **힙에 잡고 바로 해제**합니다. `main.c`·`voice.c`처럼 반복 호출되는 곳은 `static`(태스크 하나에서만 호출되는지 확인 후).
    - 새 코드에서 `status_snapshot_t`·`weather` 버퍼 같은 큰 구조체를 선언할 때는 `-fstack-usage`로 프레임 크기를 확인하세요(`scratch/gonibot-check/check.sh`가 문법을 먼저 본다). 실물에서 "부팅 직후 재부팅 반복"이 나오면 맨 먼저 이 클래스를 의심합니다.
