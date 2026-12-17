## 고니봇 v0.4.8 — 메모 저장 실패(SPIFFS 폴더) 수정, "고니야" 큰 눈 + "네, 말씀하세요!" 대답, Whisper 힌트·환각 필터

실물 캡처(`attachments/2026-12-17/1000019523-...jpg`)에서 잡힌 세 가지를 고쳤습니다.
`발화 감지 32회 · 호출어 인정 2회`, `들은 말: "영상편집 배혜지"`, `최근 변환 글: 업로드 동의 감사드립니다.`,
빨간 글씨 **`메모 저장 실패`**.

### 1. `메모 저장 실패` — 진짜 원인은 SPIFFS에 폴더가 없다는 것 (`main/memo_store.c`, `main/app_config.h`)

- v0.4.0부터 메모는 `/storage/memos/` **하위 폴더**에 저장하려 했고, `memo_store_init()`이 `mkdir("/storage/memos")`로
  폴더를 만들었습니다. 그런데 ESP-IDF SPIFFS의 `mkdir`는 **항상 실패**합니다 —
  `components/spiffs/esp_spiffs.c`의 `vfs_spiffs_mkdir()`가 `errno = ENOTSUP; return -1;` (SPIFFS는 평면 구조라 폴더 개념이 없음).
- 그래서 부팅 때 폴더 만들기가 실패 → `memo_store_init()`이 `false` → `s_mounted = false` →
  **`memo_store_save()`가 매번 `-1`** → 화면·웹에 `메모 저장 실패`. 파티션 크기(1.875MB)·용량 부족 문제가 아니었습니다.
  (같은 이유로 메모 개수도 늘 0건이었습니다.)
- **수정**: 폴더를 만들지 않고 마운트 뿌리에 바로 저장합니다 — `/storage/memo_NNNN.wav`, `/storage/memo_NNNN.txt`.
  파티션 테이블은 손대지 않았으므로 **USB 플래시 없이 OTA만으로 해결**됩니다.
- 함께 넣은 안전장치:
  - 저장 전 `esp_spiffs_info()`로 남은 공간을 확인해 부족하면 오래된 메모를 더 지워 자리를 만듭니다(여유 8KB 확보).
  - 마운트가 한 번 실패해도 다음 저장 때 `memo_store_init()`을 다시 시도합니다.
  - 실패 사유를 `memo_store_last_error()`에 남겨 화면(`last_error`)·웹에 그대로 표시합니다
    (예: `메모 파일 쓰기 실패 (0/256044바이트, errno 28)`, `저장 공간 부족`). `/api/info`, `/api/voice/status`의
    `voice` 객체에 `memo_count`, `memo_free_kb`, `memo_error` 추가, `/api/memos`에 `free_kb`, `last_error` 추가.

### 2. "고니야" 부르면 큰 눈으로 깨어나고 말로 대답 — "네, 말씀하세요!" (`main/ui.c`, `main/voice.c`, `main/audio.c`)

- **큰 눈**: 호출어가 인정되면 `ui_voice_listen(true, "네, 듣고 있어요")`로 즉시 큰 눈 얼굴 모드로 전환합니다.
  이때 LVGL 락을 500ms 안에 못 잡으면 예전에는 아무 일도 일어나지 않았는데, 이제는 `lv_async_call`로 예약해
  **화면이 반드시 바뀝니다**(무반응 방지). 처리 중에는 "생각 중", 끝나면 "메모 저장했어요"/"못 들었어요"를
  2초쯤 보여 주고 **탁상시계 화면으로 스스로 돌아갑니다**(`ui_voice_listen_done()`).
- **말로 대답(캐시)**: 부팅 뒤 OpenAI 키가 있고 Wi-Fi가 붙으면 `"네, 말씀하세요!"`를 TTS로 **딱 한 번** 받아
  `/storage/wake_reply.wav`에 저장하고 PSRAM에도 올려 둡니다(`main/voice.c` `wake_cache_task`).
  호출될 때는 TTS API를 부르지 않고 **캐시된 WAV를 바로 재생**합니다(0.05초 안에 소리 시작).
  캐시가 아직 없으면 예전처럼 딩동만 울립니다. 다음 부팅부터는 파일이 있어 TTS 호출 없이 바로 준비됩니다.
- **자기 목소리 재녹음 방지**: `audio_play_wav_memory()`는 동기 블로킹 재생이므로 재생이 끝난 뒤 120ms 쉬고
  마이크를 엽니다(`WAKE_ACK_GAP_MS`). 명령을 기다리는 시간도 2초 → **4초**로 늘려, 인사말을 듣고 말을 시작해도 끊기지 않습니다.
- 새 API: `audio_tts_wav_buffer()`(TTS WAV를 재생하지 않고 메모리로 받기). 브리핑 낭독과 요청 생성 코드를 `tts_http_open()`으로 공유.

### 3. Whisper 인식률 — 한국어 힌트(`prompt`) + 무음 환각 필터 (`main/audio.c`, `main/voice.c`, `main/app_config.h`)

- **`prompt` 필드 추가**: `multipart/form-data`에 `prompt=고니야, 고니봇, 알람, 계산서, 납품, 마감, 삼겹살, 목살, 갈비, 정육.`를
  함께 보냅니다(`STT_PROMPT_KO`). 한국어 고유명사 힌트가 없어 짧은 호출음·배경 소음에 유튜브 자막 문장을 뱉던 문제를 줄입니다.
  `prompt`가 들어가면서 multipart 머리말이 492바이트가 되어 `STT_PREFIX_MAX`를 384 → **640**으로 늘렸습니다
  (예전 크기로는 잘려서 요청 자체가 깨집니다. 넘치면 `STT 요청 준비 실패`로 명확히 실패).
- **무음 환각 필터**: `업로드 동의 감사드립니다`, `시청해 주셔서`, `구독과 좋아요`, `MBC 뉴스`, `다음 영상`, `자막`,
  `Thanks for watching` 등 대표적 환각 문장이면 메모 텍스트로 저장하지 않고 `최근 변환 글`도 비웁니다(`stt_is_hallucination()`).
- **호출어 판정 완화**: `고니`·`곤이`·`코니`에 **`고미`·`구니`**(+ `goni`, `gonni`, `gonie`)를 더했습니다.
- **API 절약**: 부스럭거림으로 판정된 발화 후보(클립 피크 < 150)는 Whisper에 보내지 않고 다시 듣습니다.
  녹음 전체 피크가 150 미만이면 변환·저장도 건너뛰고 "무음 — 무시함"으로 표시합니다(실측 유휴 소음 RMS 48).

### 확인 방법 (업데이트 후)

1. 웹 음성 카드의 **[메모 저장소]** 줄 → `N건 · 남은 ○○KB · 응답음 준비됨`. 예전처럼 `메모 저장 실패`가 뜨면
   그 옆에 실패 사유(`memo_error`)가 함께 나옵니다.
2. 녹음 버튼(또는 KEY3)으로 10초 녹음 → `memo_0001.wav`가 목록에 뜨고 재생·다운로드가 되는지.
3. "고니야" → 큰 눈으로 바뀌고 **"네, 말씀하세요!"** 뒤에 8초 동안 명령을 녹음. 말이 없으면 4초 뒤 "못 들었어요" 후 시계로 복귀.
4. `/api/voice/status`의 `voice.wake_reply_cached`가 `true`인지, `last_heard`에 무엇으로 들렸는지 확인.

### 업데이트 방법

- v0.4.0~v0.4.7 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다. (Wi-Fi·방향·볼륨·키 설정 유지)
- 파티션 테이블은 바꾸지 않았습니다. 첫 부팅 때 SPIFFS는 그대로 마운트됩니다.

## 고니봇 v0.4.7 — 자동 회전 기본 ON + 실측 기반 축 보정(90° 어긋남 수정), "고니야" 호출어 반응·원거리 수음 개선

### 1. 자동 회전을 기본으로 켜 둠 (`main/screen_rot.c`, `main/app_config.h`)

사용자 요청: "자동회전은 웹에서 컨트롤 안하고 그냥 알아서 자동 했으면 좋겠어".

- NVS 키를 `auto_rot` → **`auto_rot2`** 로 올렸습니다. v0.4.6까지 방향을 직접 고르면 `auto_rot=0`이 저장되어
  업데이트 후에도 자동 회전이 꺼진 채였는데, 새 키는 v0.4.6의 값을 읽지 않습니다 → **v0.4.7 첫 부팅은 항상 자동 회전 ON**.
  사용자가 웹에서 자동 회전을 끄거나 방향 버튼을 누르면 `auto_rot2=0`으로 저장되어 그 뒤로는 꺼진 채 유지됩니다.
- 기기를 평평하게 눕히면(기울기 0.35g 미만) 지금 방향을 그대로 유지하는 동작은 그대로입니다.

### 2. 축 매핑을 실측값으로 다시 맞춤 — 정확히 90° 어긋나 있었음 (`main/autorot.c`)

실측 근거(사용자 사진 `attachments/2026-12-17/1000019515-...jpg` = v0.4.5 `/api/status` 화면):
버튼 3개를 위로 세운 **정방향**, 화면은 `rotate: 0`으로 정상 표시 상태에서
`imu_ax = -0.055g`, **`imu_ay = +1.012g`**, `imu_az = -0.059g`.

- 즉 정방향에서 중력은 **센서 +Y(패널 아래)** 에 실립니다. v0.4.1~v0.4.6은 정방향을 `ax ≈ -1g`로 가정해 판단했기 때문에,
  v0.4.6 실물에서는 정방향인데 화면이 90°, 180° 거꾸로인데 270°가 나왔습니다(사진 `1000019521`, `1000019520`에서
  두 자세의 화면이 똑같이 시계방향으로 누워 보인 이유).
- 새 매핑(패널 기준 `+X` 오른쪽, `+Y` 아래, `+Z` 화면 앞 / `screen_rot` D° = 내용을 시계방향으로 D° 회전):

  | 중력 | 본체 자세 | 화면 방향 |
  | --- | --- | --- |
  | `ay > +0.6g` | 정방향 (버튼 3개 위) | **0°** |
  | `ay < -0.6g` | 거꾸로 (버튼 3개 아래) | **180°** |
  | `ax < -0.6g` | 반시계 90° (화면 윗변이 오른쪽으로 감) | **90°** |
  | `ax > +0.6g` | 시계 90° (화면 윗변이 왼쪽으로 감) | **270°** |

- 기기별 IMU 장착 방향 차이로 90°/270°가 반대로 보이면 웹 **[90°↔270° 바꾸기]**
  (`POST /api/autorot?swap=1`, NVS `rot_swap`) 한 번으로 뒤집을 수 있습니다(펌웨어 재배포 불필요).

### 3. "고니야" 반응 속도 (`main/voice.c`)

- **호출어 뒤 대기 1400ms → 최대 900ms + 무음 조기 종료**: 앞 400ms(링 버퍼)는 그대로 쓰고, 400ms는 반드시 채운 뒤
  **450ms 연속 무음이면 즉시** Whisper로 보냅니다. "고니야" 한 마디면 약 1.3초짜리 클립이라 업로드·변환도 함께 짧아집니다.
- **쿨다운 단위 버그 수정**: `cooldown_until = xTaskGetTickCount() + 1500`(1500틱) → `pdMS_TO_TICKS(800)`. 재청취 대기 700ms → 300ms.
- **VAD 임계값**: `noise_rms × 3` → **`noise_rms × 2.5`**, `VOICE_VAD_MIN_RMS` 700 → **400**, `VOICE_SPEECH_RMS`
  (명령 녹음 중 발화 판정) 900 → **500** — 2~3m 거리 말소리를 침묵으로 오판해 녹음을 취소하던 문제를 줄였습니다.
- **호출어 텍스트 완화**: 공백·문장부호를 모두 지우고 소문자로 맞춘 뒤 `고니`·`곤이`·`코니`·`goni`·`gonni` 중 하나라도 있으면 인정.
  (`고니야.` `Goniya` `고니` `곤이야` 등 Whisper 오인식 흡수, 1음절·일반 단어는 걸리지 않게 2음절 이상만)
- **진단**: `/api/info`·`/api/voice/status`의 `voice` 객체에 `mic_rms`(최근 30ms RMS), `mic_rms_peak`(최근 약 1초 최대),
  `noise_rms`, `vad_thresh`, `mic_gain_db`, `vad_hits`, `wake_hits`, `last_heard`(호출어 판별용으로 변환된 글)를 추가.
  웹 음성 카드에도 [마이크] 줄과 "들은 말 · 발화 감지 N회 · 호출어 인정 N회"가 표시됩니다.

### 4. 원거리(2~3m) 수음 (`main/audio.c`)

- ES7210 입력 게인 30dB → **33dB**(`AUDIO_MIC_GAIN_DB`, ES7210 PGA는 0~37.5dB·3dB 단계). 바로 앞에서 말해도
  클리핑이 생기지 않는 선에서 가장 큰 단계로 잡았습니다. 게인 설정 실패는 `audio_last_error()`에 남습니다.

### 확인 방법 (업데이트 후)

1. `/api/info` → `rotate`가 서 있는 자세에서 0, 뒤집으면 180, 옆으로 누이면 90/270(반대로 보이면 웹 [90°↔270° 바꾸기]).
2. `auto_rot: true` (웹에서 방향을 고른 적이 없으면 자동으로 켜짐).
3. 침대에서 "고니야" → `/api/info`의 `voice.mic_rms`·`mic_rms_peak`가 `vad_thresh`를 넘는지, `vad_hits`·`wake_hits`가
   늘어나는지, `last_heard`에 무엇으로 들렸는지 확인.

### 업데이트 방법

- v0.4.0~v0.4.6 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다. (Wi-Fi·방향·볼륨·키 설정 유지)

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

---

## 고니봇 v0.4.6 — 시계·배지 화면 갱신 실패(`ESP_ERR_NO_MEM` 257) 해결: 내부 DMA RAM 전송 버퍼

v0.4.5 실물에서 Wi-Fi·시각·날씨·알림 데이터는 모두 정상(`time_src: sntp`, `time_valid: true`, `weather_ok: true`,
`status.valid: true`)인데도 시계가 `--:--`에 머물고 배지·날짜가 갱신되지 않았습니다. `/api/info`에는
`rot_errors: 476`, `rot_last_err: 257`(`ESP_ERR_NO_MEM`)이 찍혀 있었습니다. 이번 버전은 그 원인을 없앱니다.

### 1. 무엇이었나 — 화면 조각 전송이 내부 DMA RAM 부족으로 476번 실패

- `esp_lcd_panel_draw_bitmap()`(CO5300 QSPI)에 v0.4.5부터 LVGL 드로우 버퍼(color_map, PSRAM 48,000B)를 그대로
  넘겼습니다. BSP의 panel io 설정은 `psram_dma_direct = 0`이라, IDF SPI 마스터는 PSRAM 버퍼를 보낼 때마다
  청크(최대 32,768B)를 내부 DMA RAM에 `heap_caps_aligned_alloc`으로 임시 복사합니다.
  `trans_queue_depth = 3`이라 최대 3개(96KB)가 동시에 잡힐 수 있습니다.
- 실물은 `hotword: true`(마이크 I2S 상시 열림) + Wi-Fi/TLS + 앱 태스크 스택(voice 10KB, OTA 10KB,
  status/weather 8KB×2, Wi-Fi mgr 등)으로 내부 SRAM이 빠듯한 상태였고, 화면을 갱신할 때 32KB짜리 내부 DMA
  블록이 남지 않아 할당이 실패했습니다. `esp_lcd_panel_draw_bitmap()`이 `ESP_ERR_NO_MEM(257)`을 돌려주면서
  그 조각을 버렸고, 1초마다 바뀌는 시계·배지 조각이 476번 유실됐습니다.
  (시각·날씨·알림 자체는 정상이었는데 화면만 갱신이 씹힌 이유입니다.)

### 2. 고친 방법

- **내부 DMA 전송 버퍼를 부팅 때 미리 확보 (`main/screen_rot.c`)**
  - `screen_rot_init()`에서 Wi-Fi·음성 시작 전에 내부 DMA RAM에 64B 정렬 `480×50×2 = 48,000B` 버퍼 하나를
    `heap_caps_aligned_alloc(64, 48000, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)`로 잡아 둡니다.
  - `draw_bitmap` 훅에서 0°는 그 버퍼로 `memcpy`, 90/180/270°는 그 버퍼로 바로 회전합니다.
    TX 버퍼가 내부 DMA 가능 주소이면 SPI 마스터는 임시 DMA 버퍼를 할당하지 않으므로 `ESP_ERR_NO_MEM`이
    날 여지가 없습니다. LVGL은 `flush_ready` 전까지 다음 flush를 부르지 않으므로 버퍼 하나로 충분합니다
    (전송 완료 ISR → `flush_ready` → 그제야 다음 조각).
  - 내부 버퍼가 없거나 조각이 48,000B보다 클 때만 v0.4.5의 PSRAM 경로로 폴백합니다.
- **내부 SRAM을 비워 내부 DMA RAM 여유를 넓힘**
  - `audio.c`: 내부 BSS에 있던 큰 정적 버퍼 6개(`s_in` 4KB, `s_mono` 4KB, `s_tone_buf` 4KB, TTS JSON 1.8KB,
    STT 머리말 384B, STT 응답 2KB → 약 16.5KB)를 처음 쓸 때 PSRAM에 잡습니다(실패 시 내부 RAM 폴백).
  - 태스크 스택을 PSRAM으로 이동(합계 약 27KB): `weather` 8KB, `status` 8KB, `autorot` 4KB,
    캡티브 `dns` 4KB, `KEY3` 2.5KB (`xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_SPIRAM)`).
    NVS·SPIFFS 같은 플래시 작업을 하는 태스크(LVGL, voice, httpd, OTA, Wi-Fi mgr, main)는 내부 RAM 스택 그대로입니다.
  - `sdkconfig.defaults`: `CONFIG_SPIRAM_USE_MALLOC=y`, `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=2048`
    (2KB 넘는 일반 malloc은 PSRAM으로), `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=65536`
    (DMA·내부 전용 풀 64KB — 화면 DMA 버퍼 48,000B가 여기서 나옴), `CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y`,
    Wi-Fi 버퍼 수 `STATIC_RX 10→6`, `DYNAMIC_RX 32→16`, `DYNAMIC_TX 32→16`, `MGMT_SBUF 32→16`
    (`RX_BA_WIN`은 기본 6 유지 — `STATIC_RX_BUFFER_NUM ≥ RX_BA_WIN` 권장 그대로).
- **진단 (`/api/info`)**: `heap_int`(내부 여유), `heap_int_max`(내부 최대 블록), `heap_dma`(DMA 최대 블록),
  `heap_psram`, `rot_dma_ok`, `rot_dma_bytes`, `rot_dma_tiles`(내부 DMA 버퍼로 보낸 조각 수) 추가.
  부팅 로그에도 `rot: 내부 DMA 전송 버퍼 확보: 48000 bytes @... (내부 여유 ..., DMA 최대 블록 ...)`가 찍힙니다.
  확인: 업데이트 후 `/api/info`에서 `rot_errors`가 0에서 늘지 않고, 시계가 현재 시각으로 바뀌고 배지가 갱신되면 정상입니다.

### 업데이트 방법

- v0.4.0~v0.4.5 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·키 설정 유지)

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

---

## 고니봇 v0.4.5 — `--:--` 아래 날짜 잔상(흰 줄) 원인 해결 + 0° 캐시 동기화 + 외부 연결 빠른 재시도·진단

v0.4.4 실물 사진에서 `[녹음]` 버튼·하단 안내줄 깨짐은 100% 사라졌고, `--:--` 바로 아래 날짜 자리(y≈316)에
짧은 흰 줄 하나만 남아 있었습니다. 이번 버전은 그 줄의 원인을 잡고, 외부 인터넷이 늦게 열리는 망에서
날씨·시계가 빨리 돌아오게 했습니다.

### 1. `--:--` 아래 흰 줄 — 무엇이었나

- **실물 사진 분석**: 그 흰 줄은 점선이 아니라 **이전에 그려졌던 날짜 글씨 `12월 17일 목요일`의 아랫줄 일부
  (논리 y≈334~341, 가로 156~323)** 였습니다. 호스트 LVGL로 같은 글꼴·좌표를 렌더링해 줄무늬를 대조한 결과
  (열 위치 상관 0.95) 일치했습니다.
- **호스트 LVGL 9.6.1 시뮬레이션**: `Y_CLOCK=155` + `--:--` + 날짜 `" "` + `공릉동 --` + `터치하면…` 조합을
  BSP 라운더 → 전체 폭 라운더 → 480×50 더블 버퍼 → 어댑터의 행 압축·RGB565 바이트 스왑까지 그대로 재현해
  렌더링하면 **날짜 자리에 픽셀이 하나도 그려지지 않았습니다.** 날짜 글씨 → `" "`로 바뀌는 경우도 깨끗했습니다.
  → 폰트(`gonibot_font_clock140`/`gonibot_font_date24`)나 `area_rounder_cb`의 y 계산 문제가 아닙니다.
- **원인: 0° flush 경로의 PSRAM 캐시 동기화 누락**
  - v0.4.4는 0°에서 `draw_bitmap` 훅을 떼고 `esp_lv_adapter` 0.8.0 기본 flush를 탔습니다. 그 경로
    (`lvgl_bridge_v9.c` `display_bridge_v9_flush_default`)는 LVGL 드로우 버퍼(color_map, PSRAM)를
    `compact_stride_to_packed()`·`lv_draw_sw_rgb565_swap()`로 **제자리 수정한 뒤 `esp_cache_msync` 없이**
    `esp_lcd_panel_draw_bitmap()`에 넘깁니다. (같은 어댑터의 v8 브리지 partial 경로는
    `display_cache_msync_range(color_map, …)`로 캐시를 내려보냅니다.)
  - 사진의 흰 줄 위치는 날짜 `" "`로 바뀔 때의 밴드 **(0,308)-(479,351) = 480×44 = 42,240 B** 에서
    첫 SPI 청크(32,768 B = 34.13행, 화면 y 308~341)의 **마지막 줄들**과 정확히 겹칩니다.
    LVGL 드로우 버퍼(48,000 B)가 ESP32-S3 데이터 캐시(64KB)에 통째로 남아 있는 동안 그 꼬리 줄이 PSRAM으로
    내려가지 않아, DMA가 이전 내용(날짜 글씨 아랫줄)을 읽은 것입니다. v0.4.3까지는 날짜 갱신이 작은 부분 창
    (16×44 = 1,408 B)이라 같은 밴드가 32KB 청크 경계를 넘지 않아 드러나지 않았습니다.
- **수정 (`main/screen_rot.c`)**
  - `draw_bitmap` 훅을 **0°를 포함한 모든 방향에서 유지**합니다.
  - 0° 분기에서 `esp_lcd_panel_draw_bitmap()` 전에 `slot_cache_writeback(color_map, w*h*2)`
    (`esp_cache_msync(C2M)`, 64B 캐시 줄 정렬, 내부 SRAM이면 no-op)를 반드시 호출합니다.
  - 회전 슬롯 경로(90/180/270°)는 그대로입니다(이미 캐시 writeback 포함).
  - 진단: `/api/info`·`/api/status`에 `rot_csync_err`(캐시 동기화 실패 횟수) 추가.

### 2. 외부 연결이 늦게 열리는 망에서 날씨·시계가 빨리 돌아오게

- 사진에서 `OK`(Wi-Fi 연결됨)인데 `공릉동 --`·배지 0개·`--:--`가 함께 있었습니다. 가게 공유기가 인터넷을 늦게
  열어 주거나 첫 요청(DNS/TLS)이 실패한 경우입니다.
- `weather.c`: 실패하면 15초 뒤 재시도(연결 직후 빠른 재시도 3회) → 그 뒤 30초 간격으로 성공할 때까지 계속
  시도합니다. 마지막 실패 사유를 기록합니다(`weather_last_error()`).
- `status_client.c`: 실패하면 연결 직후 **15초 간격으로 최대 3회** 빠른 재시도 → 그 뒤 1분 간격
  (전에는 연결 직후 실패하면 곧바로 1분을 기다렸습니다).
- **진단 필드**: `/api/status`·`/api/info`에 `weather_err`(마지막 날씨 실패 사유), `time_src`
  (`none`/`nvs`/`sntp`/`http`), `time_valid`를 추가했습니다.

### 업데이트 방법

- v0.4.0~v0.4.4 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·키 설정 유지)

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

---

## 고니봇 v0.4.4 — 0° 화면 깨짐 원인 규명·수정 + HTTP Date 시계 동기화

v0.4.3 실물 사진에서 확인된 두 문제를 고쳤습니다. ① 0°에서도 `녹음` 버튼·하단 안내줄 좌우가 점선으로 깨지던 문제,
② 날씨는 뜨는데 시계가 계속 `--:--`로 남던 문제입니다.

### 1. 0° 깨짐 — v0.3.0과 무엇이 달랐나

`git diff v0.3.0..v0.4.3`로 확인한 사실:

- **0°의 flush 경로는 v0.3.0과 같았습니다.** v0.4.0/v0.4.1의 flush 래퍼는 `rot == 0`이면 어댑터 원래 flush를
  그대로 불렀고, v0.4.3의 draw_bitmap 훅도 0°에서는 `esp_lcd_panel_draw_bitmap(panel, x1,y1,x2,y2, color_map)`을
  어댑터 기본 경로와 똑같이 불렀습니다. 즉 회전 코드가 0°를 망가뜨린 것이 아닙니다.
- **깨진 영역은 전부 "작은 부분 창"으로만 다시 그려지는 위젯**이었습니다.
  - `녹음` 버튼: 64×40 (x 398~462) — v0.4.0에서 새로 생김
  - 하단 안내줄: 내용 폭에 맞춘 라벨(약 190~200px)이 9초마다 IP 표시와 번갈아 바뀜
  - v0.4.0 사진의 날씨 줄: 당시에는 내용 폭 라벨(약 227px)로 바뀔 때마다 통째로 깨졌고, v0.4.2에서 폭을 370px로
    고정한 뒤로는 멀쩡했습니다.
  - 반면 부팅 첫 화면의 **가로 전체 폭 밴드(480×50)** 로 그려지는 시계·배지·상태줄은 한 번도 깨지지 않았습니다.
- v0.4.0에서 새로 생긴 것이 하나 더 있습니다: `status_timer_cb`(LVGL 타이머 태스크, 스택 8KB)가 1.4KB짜리
  `status_snapshot_t`를 스택에 올렸습니다(브리핑 필드 712B 추가). 스택 여유를 갉아먹는 요소라 함께 정리했습니다.

### 이번 버전이 바꾼 것

- **모든 무효화 영역을 가로 전체 폭 밴드로 펼침 (`main/screen_rot.c` `area_rounder_cb`)**
  - `LV_EVENT_INVALIDATE_AREA`에서 `x1=0, x2=479`로 펼치고 세로만 2픽셀 정렬(짝수 시작·홀수 끝)합니다.
  - 이제 flush 창은 **항상 x=0, w=480** 이고 LVGL이 드로우 버퍼(480×50×2 = 48,000B)에 맞춰 50행 이하 밴드로
    나눕니다(480×50×2 = 48,000 = 버퍼 크기 그대로). 좁은 창(`w < 480`)이 생길 여지 자체가 없어집니다.
  - 작은 위젯이 바뀌어도 그 위젯이 들어 있는 밴드(최대 50행)만 다시 그리므로 비용 차이는 몇 밀리초입니다.
- **0°에서는 어댑터 draw_bitmap 훅을 걸지 않음**
  - `screen_rot_init`은 0°면 훅을 등록하지 않고, 90/180/270°로 전환할 때만 등록합니다.
    0°의 flush는 v0.3.0에서 픽셀 하나도 깨지지 않았던 어댑터 기본 경로 그대로입니다.
  - 회전 상태에서 0°로 돌아오면 훅을 뗍니다(어댑터 `set_draw_bitmap_callbacks`에 0으로 채운 구조체 전달).
  - 회전 경로(v0.4.3 조각 회전·순환 슬롯 3개·270° 전치)는 그대로 유지하며, 밴드가 가로 전체 폭이므로
    회전된 창은 세로 480 × 가로(밴드 높이, 짝수)가 되어 2픽셀 정렬과 슬롯 크기(76,800B) 안에 들어옵니다.
- **LVGL 타이머 스택 절약**: `status_timer_cb`의 스냅샷을 `static`으로 옮겼습니다.
- **시계 `--:--` — HTTP `Date` 헤더 백업 동기화 (`main/weather.c`, `main/status_client.c`, `main/timesync.c`)**
  - `esp_http_client`의 `HTTP_EVENT_ON_HEADER`로 응답의 `Date` 헤더(`Thu, 17 Dec 2026 05:36:21 GMT`)를 잡습니다.
  - 날씨(open-meteo)·상태(GitHub Gist) 요청이 200 OK를 받았는데 아직 시각이 없으면(2024년 이전)
    `timesync_set_from_http_date()`가 즉시 `settimeofday()`로 시각을 맞춥니다. 두 요청 중 먼저 오는 쪽으로 맞습니다.
  - SNTP는 그대로 병행하며, `timesync_kick()`의 최소 재요청 간격을 **5초 → 30초**로 늘려 DNS 조회·NTP 응답을
    기다리는 도중 `sntp_restart()`로 요청을 끊고 다시 시작하는 일을 막았습니다(시각이 맞으면 1시간 간격으로 복귀).

### 업데이트 방법

- v0.4.0~v0.4.3 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·키 설정 유지)

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

---

## 고니봇 v0.4.3 — 연분홍 화면 긴급 수정 (조각 회전 방식으로 복귀)

v0.4.2를 실기기에 올리자 화면이 **상태줄(맨 위 약 30px)만 보이고 그 아래가 전부 연분홍 단색**으로 덮였습니다.
이번 버전은 그 원인이 된 "화면 전체를 한 번에 보내는" 방식을 없애고, 어댑터가 원래 쓰는 모양
(**조각 하나 = 전송 한 번**)으로 되돌린 핫픽스입니다. 기능은 v0.4.2와 같고 화면 경로만 바뀌었습니다.

### 이번 버전에 들어간 것

- **연분홍 화면 수정 (`main/screen_rot.c` 다시 씀)**
  - v0.4.2가 하던 일: LVGL이 그린 조각을 PSRAM의 480×480 전체 프레임(`s_frame`, 460,800 bytes)에 모아 두고,
    프레임의 마지막 조각에서 `esp_lcd_panel_draw_bitmap(panel, 0, 0, 480, 480, s_frame)`으로
    **460,800 bytes를 한 flush에 몰아서** 내려보냈습니다.
  - 확인한 사실(소스)
    - 보드 BSP 2.0.2: `max_transfer_sz = 480×480×2 = 460,800`, `trans_queue_depth = 3`,
      LVGL 드로우 버퍼는 `480×50×2 = 48,000 bytes`(PSRAM·더블 버퍼)입니다. 즉 **어댑터의 정상 경로는
      48,000 bytes짜리 전송**이고, 460,800 bytes 한 번짜리는 어댑터·BSP가 실제로 쓰지 않는 모양입니다.
    - `esp_lv_adapter` 0.8.0은 `TEAR_AVOID_MODE_NONE`에서만 이 콜백을 부르고, 완료는 패널 IO의
      `on_color_trans_done` ISR → `flush_ready`입니다. `esp_lcd_panel_io_spi`는 색 데이터를
      `spi_trans_max_bytes` 단위로 쪼개며 **마지막 조각에서만** 완료 콜백을 부릅니다.
  - 사진과 맞춰 본 결론
    - 패널에 실제로 들어간 것은 **상태줄 약 30~34행**까지이고, 그 아래는 패널 GRAM에 아무것도 쓰이지 않아
      연분홍으로 남았습니다. 즉 460,800 bytes짜리 전송이 **첫 SPI 조각에서 끊겼습니다.**
    - 숫자가 맞아떨어집니다. ESP-IDF 5.5.5의 `spi_bus_get_max_transaction_len()`은
      `min(max_transfer_sz 460,800, SPI_LL_DMA_MAX_BIT_LEN/8 = 262,144/8 = 32,768)` = **32,768 bytes**를 돌려주고,
      `esp_lcd_panel_io_spi`는 색 데이터를 이 크기로 쪼개 **15개 SPI 트랜잭션**으로 큐에 넣습니다(CS는 마지막까지 유지,
      완료 콜백은 마지막 조각에서만). 32,768 bytes = 480×34행 남짓 → 사진에서 보이는 띠와 거의 같습니다.
    - 이때 BSP는 `psram_dma_direct`를 켜지 않으므로 조각마다 내부 RAM에 32,768 bytes 복사본을 잡아 DMA합니다.
      `trans_queue_depth = 3`이라 15조각을 밀어 넣는 동안 내부 RAM 복사본 3개(약 96KB)를 계속 붙들고 있어야 하고,
      한 번이라도 그 할당/큐가 실패하면 `esp_lcd_panel_draw_bitmap()`이 오류를 돌려주며 **패널은 창만 열린 채**
      남습니다(그래서 그 아래가 연분홍).
    - 확인과 추정을 구분하면: 청크 크기·필요 메모리·끊긴 위치(약 34행)는 소스 산수로 맞습니다.
      정확한 실패 코드(`ESP_ERR_NO_MEM` 등)는 그 순간의 시리얼 로그가 없어 단정하지 않습니다.
  - 그래서 v0.4.3은 **한 flush에 조각 하나**만 보냅니다. 48,000 bytes짜리 flush도 SPI 조각으로는 2개
    (32,768 + 15,232)뿐이고, 이는 v0.3.0이 실기기에서 정상 동작하던 크기 그대로입니다.
  - v0.4.3이 바꾼 것
    1. **전체 프레임 버퍼(`s_frame`·`s_out` 920KB)를 없앴습니다.** 이제 어댑터가 넘겨주는 조각 하나를
       그대로 한 번에 보냅니다. 전송 크기는 LVGL 드로우 버퍼(48,000 bytes)를 넘지 않습니다.
    2. **0°는 그대로 통과(pass-through)**: `esp_lcd_panel_draw_bitmap(panel, x1, y1, x2, y2, color_map)`.
       v0.3.0에서 한 픽셀도 깨지지 않고 동작했던 바로 그 경로입니다.
    3. **90/180/270°는 조각만 회전**: 어댑터가 행 압축 + RGB565 바이트 스왑을 **마친 뒤**의 `color_map`
       (stride = `w*2` packed)을 순환 슬롯 3개(PSRAM 480×80×2 = 76,800 bytes) 중 하나에 패널 좌표로
       돌려 넣고, `esp_cache_msync(C2M)`로 캐시를 넘긴 뒤 **회전된 창 하나**로 전송합니다.
       조각 하나의 전송 : `trans_done` ISR 1회 : `flush_ready` 1회 — 어댑터 규약과 정확히 1:1입니다.
    4. **270° 회전식 수정**: v0.4.2의 270°는 `memcpy`로 상하반전만 하고 **전치(transpose)가 빠져** 있었습니다.
       이제 270°는 `X = v, Y = N-1-u` 그대로(출력 `dst[w-1-i][j] = src[j][i]`) 구현했습니다.
  - 어댑터의 stride·드로우 버퍼·파이프라인 상태는 **하나도 건드리지 않습니다**(접점은
    `esp_lv_adapter_set_draw_bitmap_callbacks()` 하나).
  - 회전 정의와 터치 좌표 역변환식은 v0.4.1에서 실기기로 검증된 그대로입니다.
- **진단 강화 (`/api/status`)** — 화면이 또 이상할 때 바로 원인을 가릴 수 있게 했습니다.
  - `rot_frames`: 패널로 성공적으로 내보낸 **조각(타일) 수** (v0.4.2의 "프레임 수"에서 의미가 바뀌었습니다)
  - `rot_skips`: 슬롯보다 커서 건너뛴 조각 수 · `rot_errors`: `draw_bitmap` 실패 횟수 ·
    `rot_last_err`: 마지막 실패 `esp_err_t` 값 · `rot_tile_max`: 지금까지 본 가장 큰 조각(bytes)
  - `rot_frames`가 계속 올라가는데 화면이 그대로면 "그리기·전송은 되는데 패널이 못 받는" 쪽이고,
    `rot_errors`가 올라가면 전송 단계에서 막힌 것입니다.

### 업데이트 방법

- v0.4.0 / v0.4.1 / v0.4.2 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·키 설정 유지)
- v0.4.2 화면이 연분홍이라 웹 화면을 못 쓰는 보드는 **USB 설치(웹 플래셔)** 로 한 번 올려 주세요.

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

---

## 고니봇 v0.4.2 — 화면 깨짐 근본 수정(전체 프레임 방식) + 시계 `--:--` 보강

v0.4.1에서 남아 있던 **화면 깨짐·잔상**(회전할 때뿐 아니라 0°에서도 부분 갱신 때 생김)을 뿌리부터 고쳤습니다.
v0.4.0/v0.4.1은 "바뀐 조각만 회전해서 내보내는" 방식이었고, 그 방식이 `esp_lv_adapter`(QSPI 패널용
flush 파이프라인)의 규칙과 정면으로 부딪혀서 **조각 경계마다 점선 띠·이전 화면 잔상**이 남았습니다.
v0.4.2는 **조각을 돌리지 않고, 화면 전체를 한 장으로 만들어 한 번에 내보냅니다.**

### 이번 버전에 들어간 것

- **근본 수정: 조각 회전 폐기 → 전체 프레임 1회 전송 (`main/screen_rot.c` 재작성)**
  - v0.4.0/v0.4.1이 깨진 이유(코드로 확인한 사실)
    1. `esp_lv_adapter`는 flush 안에서 **LVGL 드로우 버퍼를 직접 고친다**.
       행 압축(`compact_stride_to_packed`)과 RGB565 바이트 뒤집기(`lv_draw_sw_rgb565_swap`)가
       모두 `color_map`(LVGL 버퍼)에 **제자리(in-place)** 로 적용됩니다.
       회전용으로 만든 다른 버퍼를 넘기면 이 두 단계가 엉뚱한 메모리에 적용됩니다.
    2. 어댑터는 행 간격을 **`disp->buf_act->header.stride`** 에서 읽습니다.
       v0.4.1은 호출 동안만 이 값을 바꿔 끼웠는데, 실제 전송은 `esp_lcd_panel_draw_bitmap()`의
       **비동기 DMA**라서 값이 되돌아간 뒤에도 전송이 진행 중일 수 있습니다.
    3. 조각마다 **서로 다른 창(부분 갱신 영역)** 을 열어 그렸습니다. 조각이 작을수록 전송도 잘게
       쪼개지는데, 한 조각의 전송이 조금이라도 어긋나면 그 창의 가장자리는 **이전 화면이 그대로 남습니다**
       (사진에서 본 증상: `공릉동` 왼쪽·`녹음` 버튼 옆의 점선 띠, 작은 눈이 납작한 줄무늬로 보임,
       부팅 첫 화면의 일부가 다시 그려지지 않고 남음).
  - v0.4.2 방식
    1. LVGL이 그린 조각을 **논리 좌표 그대로** 전체 프레임 버퍼(PSRAM 480×480×2 = 450KB)에 모읍니다.
       (`s_frame`, 시작은 검정)
    2. 그 프레임의 **마지막 조각**이 끝나는 순간 한 번만 회전합니다(`s_out`, 회전 정의는 v0.4.1과 동일).
       픽셀은 16비트 단위로 그대로 옮기므로 바이트 순서 문제가 없습니다.
    3. **항상 화면 전체(0,0)-(479,479) 한 창**으로 내려보냅니다. 부분 창을 열지 않으므로
       경계 잔상이 생길 수 없고, 회전을 바꿔도 프레임이 항상 완전한 한 장이라 잔상이 남지 않습니다.
  - 어댑터와의 접점은 **공식 확장 지점 하나**뿐입니다: `esp_lv_adapter_set_draw_bitmap_callbacks()`
    (`TEAR_AVOID_MODE_NONE`에서 `esp_lcd_panel_draw_bitmap()`을 대체하는 콜백).
    - 중간 조각: `ESP_ERR_NOT_ALLOWED`를 돌려 "이번 조각은 전송하지 않음"을 알립니다
      (어댑터가 그 자리에서 flush 완료를 처리하는 정식 경로).
    - 마지막 조각: 전체 프레임을 그린 뒤 `ESP_OK`. 전송 완료(ISR → `flush_ready`)도 어댑터 것을 그대로 씁니다.
    - 어댑터의 stride·드로우 버퍼·파이프라인 상태는 **하나도 건드리지 않습니다.**
  - 회전 방향과 터치 좌표 변환식은 v0.4.1에서 검증된 그대로입니다(터치 read 콜백의 역변환).
  - `rot` 프레임 버퍼를 못 잡으면(PSRAM 부족 등) 회전을 끄고 0°로 안전하게 동작하며 로그를 남깁니다.
- **시계가 부팅 후 1~2분 동안 `--:--`로 남던 문제 (`main/timesync.c`, `main/main.c`)**
  - 원인: 앱이 Wi-Fi가 붙기 **전에** SNTP를 켭니다. 그 첫 요청은 DNS/소켓이 없어 실패하는데,
    lwIP SNTP의 다음 시도는 기본 간격(`CONFIG_LWIP_SNTP_UPDATE_DELAY`, 기본 **1시간**)까지 기다립니다.
  - 수정: `timesync_kick()`을 추가해
    (1) 아직 시각을 못 맞췄으면 재시도 간격을 **15초**로 줄이고 `sntp_restart()`로 **즉시 재요청**,
    (2) Wi-Fi가 연결되는 순간과, 아직 못 맞춘 동안 **5초에 한 번** main이 kick을 부릅니다.
    (3) 시각이 한 번 맞으면 간격을 1시간으로 되돌려 트래픽을 아낍니다.
    (4) 동기화 모드를 `SNTP_SYNC_MODE_IMMED`로 두어 받는 즉시 시각을 바꿉니다.
  - 이제 Wi-Fi가 붙으면 **수 초 안에** 시계가 실제 시각으로 바뀝니다.
- **날씨 줄과 `녹음` 버튼이 겹치지 않게 (`main/deskclock.c`)**
  - 날씨 라벨 폭을 370px로 제한하고 왼쪽으로 55px 옮겨 `녹음` 버튼(x 398~462, y 348~388)과 28px 여유를 뒀습니다.
    긴 문구(예: `공릉동 -12°C · 대체로 맑음`)는 말줄임(...)으로 잘립니다.
- **진단**: `/api/status`에 `rot_frames`(지금까지 패널로 내보낸 전체 프레임 수)를 추가했습니다.
  화면이 멈춘 것 같을 때 이 값이 올라가는지로 "그리기는 도는데 화면이 안 바뀌는지"를 구분할 수 있습니다.

### 업데이트 방법

- v0.4.0/v0.4.1 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·키 설정 유지)

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

---

## 고니봇 v0.4.1 — 자동 회전 화면 깨짐·축 보정 핫픽스 (+ 날씨 수신 실패 수정)

v0.4.0에서 실기기에 올린 뒤 드러난 **자동 회전 두 가지 문제**를 고친 핫픽스입니다.
기능은 그대로이고, 화면이 깨지거나 방향이 어긋나던 부분만 손봤습니다.

### 이번 버전에 들어간 것

- **회전할 때 화면이 찢어지고 겹쳐 보이던 문제 (`main/screen_rot.c`)**
  - 원인: 회전 결과를 임시 버퍼에 쓸 때의 행 간격(stride)이 `esp_lv_adapter`가 기대하는 값과 달랐습니다.
    어댑터는 `disp->buf_act->header.stride`를 "원본 행 간격"으로 보고 flush 영역 **폭 기준으로 행을 압축**하는데,
    회전 후 폭(`dst_w`)이 원래 폭(`w`)과 다르면(세로로 긴 영역, `w < h`) 우리가 넓은 간격으로 쓴 버퍼를
    어댑터는 빽빽한 줄로 읽어 **엉뚱한 메모리(줄무늬·겹친 잔상)**가 화면에 나갔습니다.
  - 수정: 회전 결과는 **항상 `dst_w*2` 간격(packed)**으로 채우고, `s_orig_flush` 호출 동안만
    `buf->header.stride`를 `dst_w*2`로 맞춘 뒤 호출 직후 원래 값으로 되돌립니다.
    (압축은 어댑터 진입부에서 동기로 끝나므로 되돌려도 안전)
  - CO5300(QSPI)이 요구하는 **2픽셀 정렬**(x1·y1 짝수, x2·y2 홀수)을 `LV_EVENT_INVALIDATE_AREA`
    콜백으로 한 번 더 보장하고, 정렬이 어긋나면 로그로 남깁니다.
  - 방향이 바뀔 때는 화면 루트를 전부 무효화(`ui_redraw_all()` → `lv_obj_invalidate(lv_screen_active())`)해
    480×480 전체를 새로 덮어씁니다(이전 방향 잔상 제거).
- **자동 회전 축이 90° 어긋나던 문제 (`main/autorot.c`)**
  - 실기기 실측: 스피커를 위로 세운 정방향에서 **ax ≈ -1.0g**, 평평하게 눕히면 **az ≈ +1.0g**.
    즉 센서 +X가 본체 아래쪽, +Z가 화면 바깥, +Y가 본체 오른쪽입니다.
  - v0.4.0은 Waveshare Arduino 예제(`05_LVGL_Widgets`)의 매핑을 그대로 옮겼는데, 그 예제는 MADCTL(0xA0)로
    패널 스캔 방향을 90° 돌려 쓰기 때문에 이 펌웨어(패널 0° = 스피커 위)와 기준이 90° 달랐습니다.
  - 새 매핑: **ax < -0.6g → 0°**, **ax > +0.6g → 180°**, **ay > +0.6g → 90°**(본체 반시계), **ay < -0.6g → 270°**(본체 시계).
  - 기기별로 90°/270°가 반대로 보이면 웹 **[90°↔270° 바꾸기]** 버튼(`/api/autorot?swap=1`)으로 뒤집을 수 있습니다(NVS `rot_swap`).
  - `/api/status`에 `imu_ax` · `imu_ay` · `imu_az` · `imu_ok`를 추가해 실기기에서 축을 바로 확인할 수 있습니다.
- **날씨가 계속 `공릉동 --`로 남던 문제 (`main/weather.c`, `sdkconfig.defaults`)**
  - `esp_http_client_config_t.buffer_size`를 512 → **2048**로 키웠습니다.
  - 실패 시 재시도 간격을 60초 → **15초**로 줄여, 부팅 직후 한 번 실패해도 곧 다시 받아옵니다.
  - 연결 실패 로그에 `esp_err_to_name()`을 남겨 원인을 볼 수 있게 했습니다.
  - `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`로 mbedTLS 버퍼를 PSRAM에서 잡게 해,
    LVGL + 스피커/마이크 + Wi-Fi + 상태·날씨 HTTPS가 동시에 뜰 때 내부 RAM 부족으로 TLS 핸드셰이크가 실패하는 것을 막습니다.
  - `/api/status`에 `weather_ok`(값을 받았는지)를 추가했습니다.

### 업데이트 방법

- v0.4.0이 들어간 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·키 설정 유지)

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

---

## (이전) 고니봇 v0.4.0 — 자동 회전 + 스피커·마이크 + 아침 브리핑 낭독 + "고니야" 호출어 + OTA 수정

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
  - 녹음은 PSRAM 버퍼(약 320KB)에 담고 WAV 헤더를 붙여 SPIFFS `/storage/memo_NNNN.wav`에 최근 4개까지 저장합니다. (v0.4.8에서 하위 폴더 제거)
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
