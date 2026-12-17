# 고니봇 (GoniBot) 펌웨어

공릉동 정육점 「제일축산」 카운터에서 쓰는 ESP32-S3 데스크 로봇 **고니봇**의 펌웨어입니다.
**v0.4.5**는 ① v0.4.4 실물 사진에서 `--:--` 바로 아래(날짜 자리)에 남은 흰 줄(이전 날짜 글씨의 아랫줄 잔상)의
원인인 0° flush 경로의 PSRAM 캐시 동기화 누락을 고치고, ② 외부 인터넷이 늦게 열리는 망에서
날씨·알림·시계가 빨리 돌아오도록 재시도 간격과 진단 필드를 보강한 버전입니다.

- **화면**: 모든 무효화 영역을 **가로 전체 폭 밴드(480px)** 로 펼쳐 갱신합니다(`LV_EVENT_INVALIDATE_AREA`).
  flush 창은 항상 `x=0, w=480`, LVGL 이 50행 이하 밴드(480×50×2 = 48,000B = 드로우 버퍼 크기)로 나눕니다.
  **모든 방향(0° 포함)에서 어댑터 draw_bitmap 훅을 유지**하며, 0°는 `color_map`(PSRAM 드로우 버퍼)을
  `esp_cache_msync(C2M)` 로 PSRAM에 내려보낸 뒤 그대로 전송합니다(어댑터 0.8.0 기본 flush는 이 동기화를 하지 않음).
  90/180/270°는 조각 회전 훅(`esp_lv_adapter_set_draw_bitmap_callbacks`)으로 회전 슬롯에 옮겨 담고 캐시 writeback 후 전송합니다.
- **시각**: `weather.c`(open-meteo)·`status_client.c`(GitHub Gist)의 HTTPS 응답 `Date` 헤더를 파싱해
  아직 시각이 없으면 즉시 `settimeofday()`로 맞춥니다(SNTP가 막힌 망에서도 날씨가 뜨면 시계가 뜸).
  SNTP 재요청 최소 간격은 30초입니다. 시각 출처는 `/api/status`·`/api/info`의 `time_src`(none/nvs/sntp/http)로 보입니다.
- **재시도·진단 (v0.4.5)**: 날씨는 실패하면 15초 뒤 재시도(연결 직후 3회) 뒤 30초 간격, 알림 폴링은 연결 직후 15초 간격
  3회 빠른 재시도 뒤 1분 간격. `/api/status`·`/api/info`에 `weather_err`, `time_src`, `time_valid`, `rot_csync_err` 추가.
- v0.4.3의 연분홍 화면 수정(조각 회전), v0.4.2의 시계 보강·날씨 줄 겹침 방지, v0.4.1의 축 보정·날씨 수신 수정,
  v0.4.0의 QMI8658 자동 회전·ES8311/ES7210 스피커/마이크·아침 브리핑 낭독·음성메모(Whisper STT)·"고니야" 호출어·
  원클릭 OTA 리다이렉트 수정을 그대로 담았습니다.

| 항목 | 내용 |
| --- | --- |
| 보드 | Waveshare **ESP32-S3-Touch-AMOLED-2.16** (16MB Flash / 8MB PSRAM) |
| 화면 | 480×480 QSPI AMOLED (CO5300) |
| 터치 | CST9217 |
| 전원 관리 | AXP2101 (배터리 %, 전압) |
| IMU | QMI8658 (6축, I2C `0x6B`, 공유 버스 GPIO14/15) |
| 오디오 | ES8311 스피커(PA_CTRL GPIO46) + ES7210 듀얼 마이크 (I2S, 공유 버스) |
| 사용자 버튼 | KEY3 (GPIO18, 누르면 LOW) |
| 프레임워크 | ESP-IDF **v5.5.5** + LVGL **9.6.1** |
| 보드 패키지 | `waveshare/esp32_s3_touch_amoled_2_16` **2.0.2** (공식 BSP) |

## 기능 (v0.4.5)

- **탁상시계 모드(기본)**: 작은 루나 눈 2개(깜빡임·시선 이동) + **140px 큰 디지털 시계(KST)** + `12월 17일 목요일` + `공릉동 5°C · 비` + 하단 안내 + **[녹음] 버튼**.
- **마감·납품 알림 배지**: 상태줄 아래·작은 눈 위에 알약 배지(`마감 미입력 N`, `내일 납품 N건`, `오늘 일정 OK`). 배지를 누르면 상세 화면.
  데이터: 비공개 Gist `gonibot-status.json` RAW를 **Wi-Fi 연결 직후 1회 + 5분마다** HTTPS로 폴링(실패 시 v0.4.5부터 연결 직후 15초 간격 3회 빠른 재시도 뒤 1분 간격).
  추가 선택 필드 `briefing_text`(아침 브리핑 글) / `briefing_audio_url`(WAV 주소)을 지원합니다.
- **화면 방향 + 자동 회전 (v0.4.0)**:
  - 수동: 웹에서 `0° / 90° / 180° / 270°`. CO5300에 하드웨어 회전이 없어 LVGL flush 픽셀 회전 + 터치 좌표 역변환(서로 정확한 역함수)입니다.
  - 자동: **QMI8658** 가속도를 200ms마다 읽어 중력 방향으로 방향을 정하고, **0.6초 이상 유지**될 때만 전환(히스테리시스 0.6g / 평평할 때 0.35g 미만이면 유지).
    BSP의 `bsp_i2c_get_handle()` 공유 버스 핸들에 `i2c_master_bus_add_device()`로 장치만 추가하므로 핸들 충돌이 없습니다.
  - 웹 [자동 회전 ON/OFF](기본 ON, NVS `auto_rot`). 웹의 수동 방향 버튼을 누르면 자동 회전은 OFF로 저장됩니다.
  - **v0.4.1 축 보정**: 스피커 위 정방향에서 `ax ≈ -1.0g`, 눕히면 `az ≈ +1.0g` 실측에 맞춰
    `ax<-0.6g → 0°`, `ax>+0.6g → 180°`, `ay>+0.6g → 90°`, `ay<-0.6g → 270°`로 매핑했습니다.
    90°/270°가 반대로 보이는 기기는 웹 **[90°↔270° 바꾸기]**(`/api/autorot?swap=1`, NVS `rot_swap`)로 뒤집습니다.
  - **v0.4.3 조각 회전 (draw_bitmap 훅)**: `esp_lv_adapter`가 행 압축·RGB565 바이트 스왑을 **마친 뒤**
    넘겨주는 `color_map`(stride = `w*2`)만 씁니다. `0°`는 `esp_cache_msync(C2M)` 로 캐시를 내려보낸 뒤 그대로 전송하고(v0.4.5),
    `90/180/270°`는 조각을 순환 슬롯 3개(PSRAM 480×80×2 = 76,800 bytes)에 패널 좌표로 돌려 넣어
    `esp_cache_msync(C2M)` 후 **회전된 창 하나**로 전송합니다. 조각 하나는 LVGL 드로우 버퍼
    (480×50×2 = 48,000 bytes)를 넘지 않아 `max_transfer_sz`(460,800)에 걸리지 않고,
    전송 1회 : `trans_done` ISR 1회 : `flush_ready` 1회라는 어댑터 규약과도 정확히 맞습니다.
    진단: `/api/status`·`/api/info`의 `rot_frames`(내보낸 조각 수)·`rot_skips`·`rot_errors`·`rot_last_err`·`rot_tile_max`·`rot_csync_err`.
- **스피커(ES8311) · 마이크(ES7210) (v0.4.0)**:
  - `bsp_audio_codec_speaker_init()` / `bsp_audio_codec_microphone_init()`로 초기화(PA GPIO46은 BSP가 제어).
  - 볼륨 0~100%(NVS `vol`, 기본 70), [스피커 테스트 딩동], 16kHz/8bit~48kHz PCM WAV 스트리밍 재생(스테레오는 mono 다운믹스).
  - **아침 브리핑 낭독**: `briefing_audio_url` WAV를 재생하거나, `briefing_text`를 OpenAI TTS(`tts-1`, WAV)로 읽습니다.
    새 브리핑이 도착하면(해시 변경) 한 번만 자동으로 읽고, 웹 [브리핑 듣기]로 다시 들을 수 있습니다.
- **음성메모 (v0.4.0)**: KEY3(GPIO18) / 시계 화면 [녹음] / 웹 [음성 녹음]으로 **16kHz 16bit mono WAV** 최대 10초 녹음(PSRAM 약 320KB) →
  SPIFFS `/storage/memos/memo_NNNN.wav` 최근 4개 저장 → 웹에서 목록·재생·다운로드·기기 스피커 재생.
  OpenAI API 키가 저장돼 있으면 Whisper(`/v1/audio/transcriptions`, `whisper-1`)로 글자로 바꿔 메모에 표시합니다.
- **"고니야" 상시 호출어 (v0.4.0, OpenAI 키 필요)**: 마이크 30ms 프레임 에너지(VAD, 적응형 노이즈 바닥)로 발화를 잡아
  직전 400ms + 다음 1400ms를 Whisper로 확인 → `고니`/`고니야`/`goni`가 있으면 **딩동 + 큰 눈("듣고 있어요")**으로 깨어나
  8초 명령 녹음(발화 후 1.5초 침묵이면 종료) → 변환 → 메모 저장. 키가 없으면 호출어는 켜지지 않고 녹음·재생만 동작합니다.
- **보안 — OpenAI API Key**: 키는 **로컬 웹에서 사용자가 직접 입력**해 기기 NVS(`oai_key`)에만 저장합니다.
  코드·저장소(공개)에 절대 하드코딩하지 않으며, 웹/로그에도 키 값을 다시 보여 주지 않습니다(저장 여부만 표시).
- **원클릭 OTA 수정 (v0.4.0)**: GitHub Release 자산의 302 리다이렉트(긴 서명 URL)를 처리하도록 HTTP 버퍼를 4096/4096,
  리다이렉트 5회로 키웠고, 실패 메시지에 `esp_err_to_name`을 남깁니다.
- **큰 눈 모드**: 시계/눈 영역을 누르면 전체 화면 큰 눈. 터치마다 기쁨·놀람·윙크·졸림, 10초 무터치 시 시계 복귀.
- **한글 폰트 내장**: Noto Sans CJK KR에서 필요한 글자만 뽑은 LVGL C 폰트 5종(`main/fonts`).
  `gonibot_font_alert22`는 KS X 1001 한글 2,350자 전체, `gonibot_font_hint16`은 안내줄·[녹음] 버튼 글자 포함.
- **시각**: SNTP(KST) + 시스템 타이머, 마지막 시각 NVS 저장. **날씨**: Open-Meteo 부팅 후 1회 + 20분마다.
  **v0.4.1**: HTTP 버퍼 2048, 실패 시 15초 뒤 재시도, `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`(PSRAM)로
  내부 RAM 부족에 의한 TLS 실패를 막습니다.
- **Wi-Fi 3슬롯**: 집·가게·핫스팟 저장, 부팅 때 스캔해 신호 센 슬롯부터 자동 연결. 6회 실패 시 `GoniBot-Setup` SoftAP + 캡티브 포털(`192.168.4.1`).
- **로컬 웹** (`http://<IP>/`): 슬롯 관리, 시계/큰 눈 모드, 표정/색상 테스트, 마감·납품 알림 상태·새로고침·주소,
  **화면 방향·자동 회전, 소리(볼륨·브리핑·딩동), 음성메모 녹음·목록·재생·다운로드, OpenAI 키, 상시 호출어**,
  `.bin` 업로드 OTA, GitHub 원클릭 OTA, 재부팅.
- **OTA 2슬롯**: `ota_0` / `ota_1` 각 7MB.

## NVS 키 (`gonibot` 네임스페이스)

| 키 | 내용 |
| --- | --- |
| `s0_ssid`/`s0_pass` … `s2_*` | Wi-Fi 3슬롯 |
| `rot` | 수동 화면 방향 (`0`이면 삭제) |
| `auto_rot` | 자동 회전 ON/OFF (v0.4.0, 없으면 ON) |
| `rot_swap` | 자동 회전 90°↔270° 반전 (v0.4.1, 없으면 OFF) |
| `vol` | 스피커 볼륨 0~100 (v0.4.0, 없으면 70) |
| `oai_key` | OpenAI API 키 (v0.4.0, 웹에서만 입력) |
| `hotword` | 상시 호출어 ON/OFF (v0.4.0, 없으면 OFF) |
| `brief_hash` | 마지막으로 읽어 준 브리핑 해시 (v0.4.0) |
| `st_url` | 알림 JSON 주소 (없으면 기본 Gist) |
| `epoch` | 마지막 시각 |

## USB 1회 설치 (웹 플래셔)

https://merix77.github.io/gonibot/ → 크롬/엣지에서 **고니봇 펌웨어 설치** 버튼 → 포트 선택 → Install.

CLI로 굽는 경우:

```bash
esptool.py --chip esp32s3 -p COM5 write_flash 0x0 gonibot-merged.bin
```

## 직접 빌드

```bash
git clone https://github.com/merix77/gonibot.git
cd gonibot
idf.py set-target esp32s3
idf.py build
python tools/merge_bin.py     # gonibot-merged.bin + gonibot-app.bin
idf.py -p COM5 flash monitor
```

ESP-IDF 5.5.5 기준입니다. 첫 빌드 때 컴포넌트 매니저가 BSP·LVGL을 자동으로 받습니다.

## 파티션 (16MB)

| 이름 | 타입 | 오프셋 | 크기 |
| --- | --- | --- | --- |
| nvs | data/nvs | 0x9000 | 24KB |
| otadata | data/ota | 0xF000 | 8KB |
| phy_init | data/phy | 0x11000 | 4KB |
| ota_0 | app/ota_0 | 0x20000 | 7MB |
| ota_1 | app/ota_1 | 0x720000 | 7MB |
| storage | data/spiffs | 0xE20000 | 1.875MB (음성메모 `/storage/memos`, 최근 4개) |

## 자동 빌드 / 배포

`.github/workflows/build.yml`

1. `espressif/idf:v5.5.5` 컨테이너에서 빌드
2. `tools/merge_bin.py`로 단일 이미지 생성
3. GitHub Release(`vX.Y.Z`)에 `gonibot-merged.bin`, `gonibot-app.bin` 업로드
4. GitHub Pages에 웹 플래셔(esp-web-tools) 배포

버전은 저장소 루트 `VERSION` 파일 하나로 관리합니다.

## 구조

```
main/
  main.c         부팅, 상태 타이머, 새 브리핑 감지(해시) → 낭독 요청
  eye.c/.h       눈 스프라이트 렌더링 (큰 눈 232x216, 작은 눈 64x64) + 표정/깜빡임/시선
  deskclock.c/.h 탁상시계 화면(시계·날짜·날씨·하단 안내)
  ui.c/.h        모드 전환, 상태줄, [녹음] 버튼, 음성 상태 표시("듣고 있어요"), 10초 무터치 복귀
  timesync.c/.h  SNTP(KST) + NVS 마지막 시각
  weather.c/.h   Open-Meteo 공릉동 날씨 + WMO 한국어
  status_client.c/.h 비공개 Gist 알림 JSON 폴링 (5분, NVS "st_url", briefing_text/audio_url 포함)
  alerts.c/.h    시계 화면 알약 배지 + 알림 상세 화면
  screen_rot.c/.h 화면 방향 0/90/180/270 (flush 픽셀 회전 + 터치 역변환) + 자동 회전 설정
  qmi8658.c/.h   QMI8658 가속도 최소 드라이버 (공유 I2C 버스, 0x6B)
  autorot.c/.h   가속도 기반 자동 회전 태스크 (200ms, 0.6초 유지)
  audio.c/.h     ES8311 스피커/ES7210 마이크, WAV 스트리밍, 딩동, OpenAI TTS/Whisper STT
  memo_store.c/.h SPIFFS /storage/memos 음성메모 저장·목록·읽기
  oai_key.c/.h   OpenAI API 키 NVS 보관 (코드/저장소에 넣지 않음)
  voice.c/.h     녹음·STT·메모·브리핑·"고니야" 호출어 상태 머신, KEY3(GPIO18) 태스크
  power.c/.h     AXP2101 배터리
  wifi_mgr.c/.h  Wi-Fi 3슬롯 + 스캔 자동 연결 / SoftAP 설정 모드
  web_server.c/.h 로컬 웹 + 캡티브 DNS + OTA 업로드
  ota_github.c/.h GitHub Releases 원클릭 OTA (리다이렉트 버퍼 4096 수정)
  fonts/         한글 LVGL 폰트 (gen_fonts.sh로 생성)
  web/index.html  로컬 웹페이지 (빌드 시 임베드)
docs/           웹 플래셔 페이지 (GitHub Pages)
tools/          merge_bin.py / make_manifest.py / gen_font.py / gen_fonts.sh
```

## 라이선스

사용한 공개 자원: Waveshare BSP(Apache-2.0 계열), LVGL(MIT), ESP-IDF(Apache-2.0),
Noto Sans CJK KR(SIL Open Font License 1.1 — 필요한 글자만 폰트로 추출해 내장).
`github.com/Arya-Aghaei/arixware`(MIT)와 루나 로봇 눈 스타일은 **디자인 참고**만 했고 코드는 포함하지 않았습니다.
