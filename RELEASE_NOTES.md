## 고니봇 v0.4.0 — 자동 회전 + 스피커·마이크 + 아침 브리핑 낭독 + "고니야" 호출어 + OTA 수정

Waveshare **ESP32-S3-Touch-AMOLED-2.16** (480×480 AMOLED)용 네 번째 펌웨어입니다.
v0.3.0의 탁상시계·알림 배지·화면 방향·멀티 Wi-Fi는 그대로 두고, 보드에 붙어 있는 6축 IMU(QMI8658)와
스피커(ES8311)/마이크(ES7210)를 살려 쓰는 기능과 원클릭 OTA 버그 수정을 넣었습니다.

### 이번 버전에 들어간 것

- **원클릭 OTA 리다이렉트 버그 수정 (최우선)**
  - v0.2.0 → v0.3.0 OTA 때 `esp_https_ota_begin`에서 `ota begin failed`가 나던 문제를 고쳤습니다.
  - 원인: GitHub Release 자산이 `302 Found`로 `objects.githubusercontent.com`의 긴 서명 URL로 넘어갈 때
    `esp_http_client_config_t` 기본 버퍼가 작아 헤더/URL을 담지 못했습니다.
  - 최신 릴리스 확인(`fetch_latest_release`)과 OTA `esp_http_client_config_t` 모두
    `.buffer_size = 4096, .buffer_size_tx = 4096, .max_redirection_count = 5`로 키웠습니다.
  - 실패 메시지에 `esp_err_to_name(err)` / HTTP 코드를 남겨 웹 화면에서 원인을 볼 수 있습니다
    (예: `ota begin failed: ESP_ERR_HTTP_...`).
- **QMI8658 6축 센서 기반 자동 화면 회전**
  - 웹 [화면 방향 · 자동 회전] 카드에 **자동 회전 ON/OFF** 버튼 추가(기본 ON, NVS `auto_rot`).
  - QMI8658을 BSP가 쓰는 **공유 I2C 버스 핸들**(`bsp_i2c_get_handle()`, GPIO14=SCL / GPIO15=SDA)에
    장치로 붙여(주소 `0x6B`) 200ms마다 가속도를 읽습니다.
  - 중력 방향으로 `0° / 90° / 180° / 270°`를 판단하되, 새 방향이 **0.6초 이상 유지**될 때만 전환하고
    기기가 거의 평평하면(|x|,|y| < 0.35g) 현재 방향을 유지합니다(히스테리시스).
  - 방향 매핑은 Waveshare 공식 `05_LVGL_Widgets`(QMI8658) 예제를 이 펌웨어의 소프트웨어 회전 번호로 옮겼습니다:
    +Y → 0°, −Y → 180°, +X → 90°, −X → 270°.
  - 기존 `screen_rot.c`의 소프트웨어 회전 + 터치 역변환을 그대로 씁니다(자동 전환은 NVS에 방향을 쓰지 않음).
  - 웹의 수동 방향 버튼을 누르면 자동 회전은 OFF로 저장됩니다.
- **오디오 시스템 (ES8311 스피커 + ES7210 마이크)**
  - BSP 공식 API(`bsp_audio_codec_speaker_init()`, `bsp_audio_codec_microphone_init()`)를 사용하고,
    PA_CTRL(GPIO46)은 BSP가 관리합니다. 공유 I2C 핸들 충돌이 없습니다.
  - **스피커**: 볼륨 0~100%(NVS `vol`, 기본 70), [스피커 테스트 딩동], [브리핑 듣기], 음성메모 재생.
  - **아침 브리핑 낭독**: `gonibot-status.json`(비공개 Gist)의 선택 필드
    `briefing_audio_url`(WAV 주소) 또는 `briefing_text`(글)를 지원합니다.
    - `briefing_audio_url`이 있으면 그 WAV를 스트리밍 재생합니다.
    - 글이 있으면 OpenAI TTS(`/v1/audio/speech`, `response_format=wav`)로 읽어 줍니다(키 필요).
    - 새 브리핑이 도착하면(해시가 바뀌면) 한 번만 자동으로 읽어 주고, 해시는 NVS `brief_hash`에 저장합니다.
    - 웹의 [브리핑 듣기] 버튼으로 언제든 다시 들을 수 있습니다.
- **핸드즈프리 음성메모 (16kHz 16bit mono WAV) + "고니야" 호출어**
  - 보드 상단 **KEY3(GPIO18)** 버튼, 시계 화면 오른쪽 아래 **[녹음]** 버튼, 웹 [음성 녹음]으로 최대 10초 녹음.
  - 녹음은 PSRAM 버퍼(약 320KB)에 담고 WAV 헤더를 붙여 SPIFFS `/storage/memos/memo_NNNN.wav`에 최근 4개까지 저장합니다.
  - 웹에서 목록 조회·브라우저 재생·다운로드·기기 스피커로 듣기가 됩니다.
  - 웹에 **OpenAI API Key**를 입력하면 기기 NVS(`oai_key`)에만 저장되고(코드·저장소에 절대 넣지 않음),
    녹음된 WAV를 Whisper(`/v1/audio/transcriptions`, `whisper-1`, language=ko)로 보내 텍스트로 바꿔 메모에 표시합니다.
  - **상시 호출어 "고니야" 모드**(웹에서 ON/OFF, OpenAI 키 필요):
    - 마이크를 열어 30ms 프레임 에너지(VAD, 적응형 노이즈 바닥)로 발화를 감지하면 직전 400ms + 다음 1400ms를
      잘라 Whisper로 호출어(`고니`/`고니야`/`goni`) 여부를 판별합니다.
    - 호출어면 **딩동 소리 + 큰 눈("듣고 있어요")**으로 깨어나 8초 동안 명령을 녹음(발화 후 1.5초 침묵이면 일찍 종료)
      → 텍스트 변환 → 음성메모로 저장합니다.
    - OpenAI 키가 없으면 상시 호출어는 켜지지 않고, KEY3/화면/웹의 녹음·재생만 동작합니다.
- **로컬 웹 페이지 추가 카드**
  - 화면 방향 · 자동 회전, 소리 · 아침 브리핑(볼륨/브리핑 글 표시), 음성메모 · "고니야" 호출어(상태·변환 글·목록·키 설정).
  - 새 API: `/api/autorot`, `/api/volume`, `/api/oai_key`, `/api/voice/status|record|stop|cancel|hotword|dingdong|briefing|play`,
    `/api/memos`, `/api/memo`(WAV 재생/다운로드).
- **한글 폰트**: `gonibot_font_hint16`에 [녹음] 버튼·음성 안내줄 글자를 추가했습니다(150자).
  `gonibot_font_alert22`는 KS X 1001 한글 2,350자를 이미 다 담고 있어 큰 눈 아래 "듣고 있어요 / 생각 중"이 깨지지 않습니다.
- **안정성**: `CONFIG_LWIP_MAX_SOCKETS`를 10 → 16으로 늘려 웹·알림/날씨 폴링·STT/TTS HTTPS·OTA가 겹쳐도 소켓이 모자라지 않게 했습니다.
  웹의 임시 안내 문구는 8초 뒤 기본 안내(터치 안내 ↔ IP)로 돌아갑니다.

### 화면 구성 (v0.4.0)

```
OK                 v0.4.0                 95%
        [ 마감 미입력 2 ] [ 내일 납품 4건 ]     ← 알림 배지 (누르면 상세)
              ●   ●        ← 작은 눈
           11:08           ← 140px 큰 시계 (KST)
        12월 17일 목요일
  공릉동 5°C · 비  [녹음]   ← 시계 화면 [녹음] 버튼 (v0.4.0)
   터치하면 눈이 크게 깨어나요 ↔ http://<IP>
```

큰 눈 모드에서 음성 듣기 중:

```
          ◉     ◉          ← 놀란 큰 눈 (EYE_EXPR_SURPRISED)
         듣고 있어요          ← 음성 상태 문구 (v0.4.0)
```

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

### 업데이트 방법

- 이미 v0.1.0~v0.3.0이 들어간 보드는 **웹페이지 → GitHub 최신 버전으로 업데이트** 한 번이면 됩니다. (Wi-Fi·방향·볼륨 설정 유지)
  - v0.2.0 → v0.3.0 OTA가 `ota begin failed`로 실패했던 보드는 이번 v0.4.0에서 수정한 리다이렉트 버퍼 설정이
    v0.3.0에는 없으므로, v0.3.0에서 원클릭 OTA가 계속 실패하면 `.bin` 업로드(gonibot-app.bin) 또는 USB 웹 플래셔로 한 번 올려 주세요.
    그 뒤 v0.4.0 → 다음 버전부터는 원클릭 OTA가 정상 동작합니다.
- 새 보드이거나 깨끗이 지우고 싶으면 [웹 플래셔](https://merix77.github.io/gonibot/)에서 USB로 설치하세요.

### 이전 버전

- v0.3.0 — 마감·납품 알림 배지·상세 화면, 140px 큰 시계, 화면 방향(0/90/180/270)
- v0.2.0 — 탁상시계(3안) + 멀티 Wi-Fi 3슬롯, 한글 폰트, 웹 표정 버튼 락 버그 수정
- v0.1.0 — 루나 스타일 큰 눈, Wi-Fi 설정, 로컬 웹 OTA
