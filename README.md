# 고니봇 (GoniBot) 펌웨어

**v2.0.0**은 **내 방 전용 클린 리빌드**입니다 — 공릉동 정육점 매장용 아리(음성비서·LLM·STT·TTS)·알람·타이머·부가기능 17개 모듈을 모두 덜어 내고, **탁상시계(184px·날씨·자동 회전·집 Wi-Fi NVS 보존·OTA)** 위에 **Wi-Fi CSI 모션·수면·기상 감지(`csi_motion`)**, **수면 점수(0~100)·7일 추이·24h 타임라인**, **기상 시 오늘 날짜 아침 브리핑 1회 자동 낭독(`brief_player`)**, **ntfy 알림 수신(딩동→WAV 3회→터치/버튼 중단, `ntfy_rx`)**, **128GB SD 5종**(ambient 백색소음 자동 페이드아웃·sleep CSV·briefing 캐시·config 백업·일별 진단 로그 30일), **고속 2탭 다크 웹(gzip 10.4KB·ETag 304·`/api/state` 1회·핸들러 26개)**을 올린 버전입니다. 시계 화면의 KITT/음성 게이지 자리는 14칸 모션 반응 바로 바뀌었습니다.

공릉동 정육점 「제일축산」 카운터에서 쓰는 ESP32-S3 데스크 로봇 **고니봇**의 펌웨어입니다.

**v0.9.14**는 "내일 아침 7시 50분 알람"이라고 말했는데 "녹음 저장"만 되고 알람이 잡히지 않던 문제를 고쳐, **호출어("아리야")·버튼 `+/KEY` 길게·화면·웹 [녹음] 녹음 모두에서** 아리가 **`"네, 알겠습니다."` → 실제 저장(NVS 커밋·슬롯 확인) 성공일 때만 `"○○시 ○○분 알람 설정해 뒀습니다."`**까지 말하게 한 버전입니다. `do_record_cmd()`의 `from_wake == false` 경로는 종전에 메모 저장만 했고, AI `[ALARM_SET]` 경로도 NVS 실패를 확인하지 않았습니다. 이제 STT 문장을 `alarm_voice_parse_set()`(`ALARM_VOICE_PURE`)으로 보수적으로 판정해 `"내일 아침 7시 50분 알람"`·`"7시 반 알람 맞춰줘"`·`"오전 8시 알람 맞춰줘"`·`"오후 3시 20분 깨워줘"`·`"10분 뒤 타이머"` 같은 명확한 명령만 처리하고, `"내일 삼겹살 발주"`·취소·질문·과거 회상은 건드리지 않습니다. 저장 실패(`timesync_valid()` false·슬롯 8개 꽉 참·NVS 쓰기 실패·확인 실패)면 **`"알람 저장에 실패했습니다. 웹에서 확인해 주세요."`**를 그대로 말하고, 화면에는 **`알람 설정 완료: 07:50`** / `알람 저장 실패: 사유`, SD 로그 `[ALARM]`에 성공·실패와 시각을 남깁니다. 호출어 감시용 STT 상한(v0.9.13)은 이 본 명령 경로를 막지 않습니다.

**v0.9.13**은 웹 제어판을 4탭(`홈`/`화면·소리`/`기억·SD`/`설정`)으로 정리하고 실기 `PANIC(4)` 대비를 보강하며 호출어 확인 STT 과금 폭주를 막은 버전입니다 — ① **웹 4탭**: `main/web/index.html` 헤더 아래 sticky 탭 바(`localStorage['gonibot_tab']` 기억), 20개 카드·DOM ID 177개·JS 핸들러·`/api/*` 100% 유지, 홈 맨 위 `상태` → `음성메모 · "아리야" 호출어`(호출어 ON/OFF 옆 `로그 다운로드` `/api/sd/log?dl=1`·상한 한 줄 `#hotGate`), 긴 개발 설명 10곳은 `<details class="help"><summary>자세히 보기</summary>…</details>`로 접음. ② **PANIC(4) 대비**: 2026-12-21 20:04 두 건(`STT OK` 직후·`GOT_IP` 9초 뒤, SD 로그뿐이라 백트레이스 없음) 점검에서 확인된 결함 — `wakecache` 태스크가 6,144B 스택에서 호출 응답 TTS(TLS 핸드셰이크)를 받던 것 → **10,240B**, `voice` 10,240 → **12,288B**, `stt_http_once()`가 타임아웃(`write=-1`)·상대 끊김(`write=-80`)일 때 `esp_http_client_fetch_headers()`로 죽은 연결을 다시 붙잡지 않게 함. ③ **호출어 확인 STT 게이트** (`HOTWORD_GATE_PURE`, `HOTWORD_STT_*`): 실기 1시간 214회(인정 0회) 폭주를 막기 위해 호출어 모니터 STT에만 간격 8초→45초(+4초×연속), 실패 15초, OpenAI 유료 직행(Groq 키 없음·쿨다운)이면 30초→180초, **1시간 창 상한 총 20회·유료 4회**를 적용(상한 시 창 끝까지 휴식) — 하루 10시간 매장 기준 최대 **200회·유료 최대 40회**. VAD `noise×3+40 → noise×4+60`·`VOICE_WAKE_LOUD_FRAMES 2→3`(집 하한 170·`contains_wake_word()` 유지). 본 명령·버튼·웹 녹음은 그대로입니다. v0.9.12 이하 기능은 모두 유지됩니다.

**v0.9.12**은 실물 v0.9.11 SD 로그에서 드러난 두 네트워크/전송 버그를 고친 최소 수정 판입니다 — ① **TTS 응답 읽기**: `main/audio.c` `audio_tts_wav_buffer()`가 2.5MB 버퍼를 통째로 `esp_http_client_read()`에 넘기던 것을 순수 함수 `http_read_body()`(`HTTP_READ_PURE`)로 분리해 **`HTTP_RX_CHUNK 4096`** 상한 조각으로만 읽고, ESP-IDF가 TLS 레코드 조각 도착 때 돌려주는 **`-ESP_ERR_HTTP_EAGAIN`(-0x7007)**은 같은 연결로 최대 2회 다시 읽습니다. 수신 실패(r<0)면 150ms 뒤 **1회만** 자동 재시도(`TTS_RX_ATTEMPTS 2`)하고 `[TTS] 수신 FAIL — … (r=%d errno=%d complete=%d, %uB, %dms)`로 r·errno·`complete_data_received`를 남깁니다. ② **HTTPS 전송**: `HTTP_TX_CHUNK` 4096 → **1024**(lwIP `TCP_SND_BUF_DEFAULT` 5,760B에 4,096B TLS 레코드+머리말이 거의 차던 `4096/N` write=-1/-80 패턴), `esp_http_client_write()` 직후 **`errno`를 캡처**해 STT·TTS 실패 사유에 `errno=%d`를 덧붙입니다. ③ **헤더·다른 응답**: `esp_http_client_fetch_headers()`의 `-ESP_ERR_HTTP_EAGAIN` 재시도(`http_fetch_headers_retry`, 실패 시 `헤더 수신 실패 r=… errno=…`)와 `tts_pair_task`·`audio_play_wav_url`·`chat_http_call_to`·`stt_http_once`의 `esp_http_client_read`를 모두 `http_read_body()`로 통일했습니다. v0.9.11 이하 기능(`[TTS]` SD 로그·테스트 멘트 즉시 재생·Groq 429 60분 쿨다운·`WIFI_PS_NONE`·keep-alive·4KB 청크·스피커 EQ·TTS 조각 미리받기 등)은 그대로입니다.
**v0.9.11**은 실물 v0.9.10 로그에서 Wi-Fi 절전 해제(`WIFI_PS_NONE`)로 STT가 대부분 `HTTP 200`(1.6~2.5초)으로 회복된 것을 확인한 뒤 남은 두 증상 — ① `테스트 멘트 재생`이 대부분 무음(어쩌다 한 번만 소리)이고 SD 로그에 `[TTS]`가 한 줄도 없음 ② Groq 무료 티어 `HTTP 429`가 매 호출 1.4~4초를 버린 뒤 OpenAI로 폴백 — 을 고친 최소 수정 판입니다 — ① **`[TTS]` SD 로그 완비**: `main/audio.c`의 `tts_speak_impl()`·`tts_http_open_buf()`·`audio_tts_wav_buffer()`·`wav_stream_play()`가 결과를 빠짐없이 `sd_log("TTS", …)`로 남깁니다 — 캐시 히트 `캐시 OK <key> (<KB>KB, <ms>ms)`, 성공 `OK <model>/<voice> prep=<ms>ms <KB>KB`, 실패 `FAIL <model>/<voice> <ms>ms — <사유>`(HTTP 코드·버퍼 부족·`played_frames=0`·연결 실패), 중단 `ABORT <stage> <ms>ms`, `voice.c` `CMD_TTS_TEST`는 `테스트 시작 phrase=N 대기=<ms>ms`·`테스트 OK/FAIL/ABORT`. ② **`테스트 멘트 재생` 즉시·확실한 재생**: `capture_pcm()`이 녹음(호출어 접수 4초 대기·후속 청취 5초 대기) 중 큐에 들어온 다른 명령을 버리던 것(“그 밖의 명령은 녹음 중에는 버린다”)을 고쳐 모아 두었다가 녹음이 끝나면 큐에 돌려놓고(말이 없을 때 테스트 요청이 오면 듣기를 바로 접음), `hotword_monitor_loop()`의 호출어 후보 캡처 루프·캡처 직후·`reopen` 300ms 전마다 큐를 확인해 명령이 있으면 호출어 STT를 건너뛰고 즉시 처리합니다. `CMD_TTS_TEST` 진입 때 `play_abort`를 NULL로 되돌리고 명령 큐를 8→16칸으로 늘렸습니다. `index.html`의 테스트 버튼 응답(`ok:false`·`error`)은 기존 `postJson()`이 `#audioCfgMsg`에 그대로 표시합니다. ③ **Groq `HTTP 429` 60분 쿨다운**: Groq STT 3회 연속 실패의 스트릭에 `HTTP 429`(무료 한도 초과)가 있으면 **60분**(3,600,000ms) Groq를 건너뛰고 OpenAI `gpt-transcribe`로 직행, 일시 오류(`HTTP <= 0`·`5xx`·`408`)는 기존 5분 유지 — `stt_groq_cooldown_ms()` 순수 함수로 분리하고 로그에 실제 분(`60분`/`5분`)을 표기. 실기 `write=-80`은 `MBEDTLS_ERR_NET_CONN_RESET`(-0x0050, 상대가 연결을 끊음)이라 재시도하지 않고 오류 이름 분류(`HTTP_WRITE_ERR_PURE`)만 로그에 덧붙입니다. v0.9.10 이하 기능(Wi-Fi `WIFI_PS_NONE`·keep-alive·폴링 가드·4KB 청크·스피커 EQ·TTS 모델/성우·눈 테마·자동 야간모드 등)은 그대로입니다.
**v0.9.10**은 `gonibot.local` → `ERR_CONNECTION_ABORTED`, IP 직접 접속 흰 화면 멈춤, `/api/info`가 전부 `-`로 멈추고 `.bin` OTA 업로드가 끊기던 문제를 고친 최소 수정 판입니다 — ① **Wi-Fi 모뎀 절전 해제**: `main/wifi_mgr.c`가 `esp_wifi_start()` 직후·`WIFI_MODE_APSTA` 전환 직후·`IP_EVENT_STA_GOT_IP` 때마다 `esp_wifi_set_ps(WIFI_PS_NONE)`을 부르고 결과를 ESP_LOG와 SD 로그 `[WIFI]`에 남깁니다(ESP-IDF 기본 `WIFI_PS_MIN_MODEM`이 DTIM 주기마다 모뎀을 재워 mDNS 응답·안드로이드 크롬 TCP·OTA 업로드 패킷을 놓치던 것이 1차 원인). ② **웹서버 keep-alive·타임아웃**: `httpd_config_t` `keep_alive_enable`(idle 10초·interval 5초·count 2)·`recv_wait_timeout 8`·`send_wait_timeout 10`·`lru_purge_enable`·`max_open_sockets 7`(lwIP 16개 안에서 유지)을 `web_httpd_tune()` 한 곳에 모으고, `/api/ota` 수신 루프(`ota_recv_and_write`)는 `HTTPD_SOCK_ERR_TIMEOUT`을 연속 60회까지 계속 읽으며 실패 시 원인·받은 바이트를 SD 로그 `[OTA]`와 응답 JSON `detail`에 남깁니다. ③ **웹 폴링 가드**: `main/web/index.html` `/api/info` 폴링에 `infoInFlight` 중복 방지 + `AbortController` 6초 타임아웃을 넣고, `.bin` 업로드 중(`uploading`)에는 모든 자동 폴링·자동 조회를 멈춥니다. v0.9.9 이하 기능(HTTPS 본문 4KB 청크·STT 폴백·스피커 EQ·TTS 모델/성우·눈 테마·자동 야간모드 등)은 그대로입니다.
**v0.9.9**는 실물 v0.9.8 SD 로그에서 호출어·명령 STT의 WAV 업로드가 OpenAI·Groq 양쪽 모두 `음성 전송 실패 (0/96044바이트, write=-1)`로 16초 만에 실패하던 문제를 근본 수정한 핫픽스입니다 — 원인은 공용 HTTPS 본문 전송 `http_write_all_ex()`가 19,244~96,044B WAV를 `esp_http_client_write()` 한 번에 통째로 넘겨 ESP-IDF TLS(`MBEDTLS_SSL_OUT_CONTENT_LEN` 4,096B 레코드 반복)·lwIP `TCP_SND_BUF`(5,760B)를 넘긴 것이었습니다. 이제 `HTTP_TX_CHUNK 4096` 상한으로 최대 4,096B씩 나눠 보냅니다(스택 배열 없이 포인터 산술만 — voice 태스크 10KB 그대로). TTS·채팅·ntfy·STT가 모두 쓰는 공용 함수라 전 HTTPS 경로가 함께 안정화되고, 진단 문구의 `n/N바이트`도 이제 어느 조각까지 나갔는지 보여 줍니다. 덤으로 STT 실패 상태 `HTTP -1`도 OpenAI 폴백 사유(`status <= 0`)에 포함해 Groq WAV 쓰기 실패 시 OpenAI로 넘어가게 했습니다. v0.9.8의 스피커 EQ·TTS 모델/성우·호출어 변형·Groq→OpenAI 폴백, v0.9.7 기능은 그대로입니다.
**v0.9.8**은 내장 스피커 소리가 웅웅거리고 거칠게 찢어진다는 제보에 **소프트웨어 음질 업그레이드**와 **TTS 모델·성우 선택**, 그리고 실기 캐처에서 발견된 **호출어 오인식 변형 보완**을 넣은 버전입니다 — ① **250Hz 2차 버터워스 하이패스 EQ**(WAV 음성 재생 경로: TTS·브리핑·음성메모·답변 조각)로 초소형 1W 스피커가 재생 못 하는 250Hz 이하 저음을 깎아 콘 떨림·웅웅거림·찌그러짐을 줄이고(80Hz ≈ -20dB, 1kHz 그대로) 3kHz +2dB 프레즌스로 또렷하게, 문턱 26624의 부드러운 소프트 니 리미터로 고게인에서도 하드 클리핑 없이 부드럽게, 재생 시작마다 필터 상태 초기화, 짧은 차임·알람·부팅 비프는 제외. NVS `spk_eq`(기본 ON) · ② **TTS 모델·성우 선택** (`tts-1`/`tts-1-hd`, 공식 9성우 alloy·ash·coral·echo·fable·onyx·nova·sage·shimmer) · NVS `tts_model`·`tts_voice` · **tts_cache 키에 모델·성우 변이 포함**(성우를 바꿔도 예전 성우 캐시가 나오지 않음) · 웹 `gonibot.local` **「🔊 스피커 음질 · 성우」** 카드(EQ ON/OFF 스위치·테스트 멘트 재생·모델/성우 드롭다운·저장) · `POST /api/audio_cfg`·`POST /api/audio/test` · `/api/info`의 `spk_eq`·`ai.tts_model`·`ai.tts_voice` · ③ **호출어 오인식 변형** — " 아래야."처럼 적혀도 잡도록 아래야·아래아·아레야·아레아·아려야·아리여·아라야·알레야·알래야·하래야·하레야·아디야·야리야·아리애·아리에·area 추가(2음절 아리·리야는 제외) · ④ **Groq STT HTTP 0 → OpenAI 자동 폴백** — 실기 SD 로그 `STT FAIL groq 1101ms HTTP 0` 7연속은 Groq 스트림 본문 전송(`esp_http_client_write`)이 0 이하를 돌려받았는데 OpenAI로 폴백하지 않아 호출어가 전부 실패한 것이 원인이었습니다. 이제 Groq가 HTTP 0·408·429·5xx·401/403로 실패하면 OpenAI `gpt-transcribe`로 즉시 1회 폴백하고, 3회 연속 실패 시 5분 동안 Groq를 건너뛰고 OpenAI로 직행합니다. 실패 사유(`음성인식 연결 실패 (ESP_ERR_…)`·`음성 전송 실패 (n/m바이트, write=0, 서버 HTTP …)`·`STT 폴백 OK — groq 실패(…) → openai gpt-transcribe`)를 SD 로그 `AI`·`WAKE`에 남깁니다. PIN 백업 포맷(GBSEC1 ver 1)은 그대로, v0.9.7 기능(TTS 조각 미리받기·눈 테마 3종·자동 야간모드·`sd_log`)은 손대지 않았습니다.
**v0.9.7**은 v0.9.6 실기에서 제보된 **뒷문장 누락 버그를 근본 수정**하고 눈 테마 3종·자동 야간모드·프롬프트 보완을 한 판에 묶은 버전입니다 — ① **뒷문장 누락 수정**: v0.9.6의 2초 타임아웃 미리받기가 긴 두 번째 문장(135자 ≈ WAV 1.2~1.5MB)을 버리고 새 요청을 또 보내다 실패하던 것을, 답 전체를 UTF-8 210바이트(한글 ~70자) 조각으로 나눠 조각 i를 읽는 동안 조각 i+1을 미리 받고(끊지 않고 최대 30초 대기), 미리받기 실패·타임아웃·버퍼 초과·할당 실패면 2.5MB 버퍼 순차 재생(1회 재시도)으로 **어떤 경우에도 뒷조각을 누락하지 않도록** 고쳤습니다. 실패 사유는 SD 로그 `AI`에 남고, SD 로그의 분류(`[AI]` 등)가 실제로 찍히도록 `sd_log(cat, fmt, ...)`도 고쳤습니다. ② **눈 테마 3종** (`gonibot.local` · NVS `eye_theme`): 기본 **🔹 EMO**(시안 LED 둥근 사각 50×46, #5eead4 — 미리보기 `drawEmoTheme` 비율 그대로) · **💚 미니**(민트 LED 세로형 34×56, #4ade80) · **🟠 오렌지(클래식)**(기존 발광 스프라이트) — LVGL 네이티브 도형 16ms(약 60fps), 생각 중에는 흔들림·회전 없이 천천히 시선 이동 + 은은한 숨쉬기 발광만. ③ **자동 야간모드** (기본 ON · NVS `night_mode` · 웹 스위치): 밤 23:00~아침 07:00에는 백라이트를 **18%**(0% 금지)로 낮추고 7시에 100%로 자동 복귀 — 시각 동기화(SNTP/HTTP)가 된 뒤에만 동작. ④ **프롬프트 보완**: 금액은 `59만 5천9백 원`·`111만 7천6백 원`처럼 한글 단위로 풀어 말하고, 오늘 기준 진짜 어제가 아닌 기록은 “어제인 …” 대신 “가장 최근 기록인 12월 18일 기준으로는…”이라고 말합니다. v0.9.6 이하 기능(SD 용량 119.1GB·Tavily 검색·효과음 3종·AI 엔진·시트 64KB·SD 6종·장기 기억·알람 등)은 그대로입니다.
**v0.9.6**는 실물 v0.9.5 제보를 한 판에 묶은 통합 개선입니다 — ① **SD카드 용량 표시 수정**: `memo_store_free_bytes()/total_bytes()`가 32bit `size_t`로 잘려 128GB 카드가 `3.1GB`로 보이던 것을 `uint64_t`로 통일해 **119.1GB**로 정확히 표시(웹 상태·음성메모·`/api/info`), ② **문장 사이 텀 제거**: 첫 문장을 재생하는 동안 두 번째 문장 TTS를 별도 태스크 `ttspair`(내부 RAM 6KB)로 PSRAM 전용 버퍼(1.5MB)에 미리 받아 이어 재생(실패 시 순차 재생 폴백), ③ **시간·날짜 자연스러운 한국어**: “오전 다섯 시 십구 분”·“이천이십육년 십이월 이십일 일요일”처럼 읽기(알람 태그 숫자 형식은 유지), ④ **정육 부위명 동의어**: 앞다리살→미전지/전지, 뒷다리살→후지, 목살→목심/목전지, 삼겹살→미삼겹/삼겹살 중 최신 입고 우선, ⑤ **Tavily 무료 실시간 검색(월 1,000건)**: 뉴스·속보·환율·달러·주가·시세·금리·오늘 경기/일정 같은 실시간 질문에만 `api.tavily.com/search` 요약·스니펫 3줄을 시스템 프롬프트에 주입(공릉동 날씨·시간·가게 매입/납품/매출·장기 기억·알람은 제외), `tavily_key` NVS·PIN 백업(구 백업 호환)·웹 「🧠 AI 엔진 설정」 입력칸, Gemini 그라운딩은 Tavily 성공 시 건너뜀, ⑥ **웹 상태 카드 라벨 줄범김 수정**(`white-space:nowrap; flex-shrink:0`), ⑦ **호출어 원거리 감도**: 집 고정 하한 `VOICE_VAD_MIN_RMS` 200→170 · 후보 피크 `VOICE_STT_MIN_PEAK` 220→180(게인 33dB 그대로), ⑧ **효과음 3종 세트**: 깨울 때 상승 2음 차임(D5 587→A5 880Hz, 232ms) · 생각 중 전환(A4 440→G4 392Hz, 118ms, 낮게) · 답변 시작 직전(E5 659Hz, 100ms + 50ms 무음) — 모두 2배음 12%의 부드러운 합성이며 SD `/sdcard/sounds/{wake,think,reply}.wav` 우선·부팅 때 없으면 1회 자동 생성(사용자 파일 보존). v0.9.5 이하 기능은 그대로입니다.
**v0.9.5**는 실물 v0.9.4에서 제보된 **답변 직후 재부팅을 근본 수정**한 버전입니다 — `archive_chat_append()`의 4.2KB 지역 배열을 voice 태스크(10KB) 스택에서 PSRAM 힙으로 옮겨(4.5KB → 0.4KB 프레임) 답변 TTS 직후 스택 오버플로(패닉 재부팅)를 없앴습니다. 함께 **부팅 `esp_reset_reason()`·`voice.stack_free` 진단**, **마지막 STT/LLM/TTS 엔진·소요시간(ms)·폴백·재시도 기록·웹 카드 표시**(`reasoning_effort` 400 거부 모델 기억·STT 타임아웃 20초), **공릉동 현재 날씨 1줄 시스템 프롬프트 주입**(`weather_get`), **Gemini 네이티브 `google_search` 그라운딩 시도 + 무료 티어 등 미지원 시 일반 Gemini(→OpenAI) 자동 폴백 + 인용 마크다운/URL 제거**가 들어갔습니다. v0.9.4 이하 기능은 그대로입니다.
**v0.9.4**는 AI 두뇌·귀를 최신 모델로 올린 버전입니다 — **`🧠 두뇌`** OpenAI `gpt-4o-mini` → **`gpt-5.4-mini`**(`max_completion_tokens` + `reasoning_effort:"none"`, temperature 미전송), **`Gemini 무료` `gemini-helium`** 선택(Google AI Studio 키만 넣으면 OpenAI 호환 엔드포인트 `/v1beta/openai/chat/completions`로 [PICKLE]/[MEM_SAVE]/[ALARM_…] 태그·64KB 시트 프롬프트 그대로, Gemini 실패 시 OpenAI로 1회 조용히 폴백), **`귀`** `whisper-1` → **`gpt-transcribe`**(+ Groq 키를 넣으면 무료 `whisper-large-v3-turbo`)**, 웹 「🧠 AI 엔진 설정」 카드**(두뇌 선택·Gemini/Groq 키·모델 ID 직접 지정, 키는 끝 4자리만), PIN 암호화 백업에 새 키 4종 추가(구 백업 하위 호환). 말하기는 `tts-1`·SD 캐시 그대로입니다. v0.9.3의 SD 6종·v0.9.2 장기 기억·v0.9.1 알람·v0.9.0 시트 JSON·v0.8.0 대화 개선은 그대로입니다.
**v0.9.3**은 SD카드를 녹음기·타임머신·효과음 저장소·이사 디스크로 쓰는 버전입니다 — **`🎙️ 음성 녹음 메모`**(“아리야, 음성 메모” → 최대 120초 → `/sdcard/voice_memos/*.wav`, 웹 재생/다운로드/삭제), **`⚡ TTS 오프라인 캐시`**(같은 멘트는 API 없이 SD에서 재생, 240B 이하만·2000건/500MB 상한·통계/비우기), **`🕰️ 블랙박스 아카이브`**(날짜별 대화 `archive/chat/*.jsonl`·시세 `archive/prices/*.json`, “어제/지난주/12월 18일” 질문에 그날 기록 참고), **`🔔 커스텀 효과음·알람음`**(`/sdcard/sounds` WAV 업로드·슬롯 선택, 실패 시 v0.9.1 딩-동 2연속 폴백), **`🚚 SD 이사 프로필`**(`gonibot_profile.json` — 비민감 설정만, SD만 새 보드에 꽂으면 기억·음성메모·블랙박스·효과음·캐시는 그대로), **`🔐 PIN 암호화 백업`**(Wi-Fi·API 키를 PIN으로 PBKDF2-SHA256 20,000회 + AES-256-GCM → `gonibot_secrets.enc`, PIN 미저장). v0.9.2 장기 기억·v0.9.1 알람·v0.9.0 시트 JSON·v0.8.0 대화 개선은 그대로입니다.
**v0.6.5**는 **보드 자체 알람·타이머**("아리야" → "9시 50분에 알람 맞춰줘" → 아리가 직접 저장하고 정각에 화면·소리로 울림)를 더한 버전입니다. v0.6.4의 **음성으로 오늘 브리핑 듣기(“아리야” → “브리핑”) · “아리야” 연속 대화**, v0.6.3의 **가운데 `PWR` 버튼 시계 복귀 · 호출 응답 “네, 주인님! 말씀하세요.” · KITT 스캐너 속도 고정 · mDNS `http://gonibot.local`**, v0.6.2의 **옆면 물리 버튼(`+/KEY`·`BOOT/-`) 볼륨 조절 + 화면 소리 크기 바(OSD) + AI 답변 소리 상향(×3.5)**, v0.6.1의 한글 폰트 2,350자 전체, v0.6.0의 **배지 직행([마감 체크] 버튼 제거) · 시계 터치로 눈 안 넘어감 · AXP2101 충전 전류 상향 · KITT 스캐너 좌우 끝까지 · 고니봇→피클 직접 명령(ntfy)**은 그대로입니다.

- **보드 자체 알람·타이머 (v0.6.5, `alarm.c/.h` 신규, `audio.c`, `voice.c`, `ui.c`, `deskclock.c`, `web_server.c`)**: gpt-4o-mini 시스템 프롬프트에 현재 한국 시각을 주입하고 알람·타이머는 `[ALARM_SET] YYYY-MM-DD HH:MM` · `[ALARM_TIMER] 초` · `[ALARM_LIST]` · `[ALARM_CANCEL] all|timer|HH:MM|nearest` 태그로 답하게 합니다. `audio_chat_is_alarm()`이면 피클(ntfy)로 보내지 않고 `alarm_handle_tag()`가 실행해 “네, 오전 9시 50분에 알람 맞출게요.”처럼 TTS로 답합니다. 최대 8개 슬롯을 NVS `alarms`에 저장(재부팅 유지), 정각이 되면 약 7초 간격으로 `UI_MODE_ALARM` 화면(184px 시각 + 설명 + “버튼이나 화면을 누르면 꺼져요”) + 딩동 + TTS(“고니 님, 오전 9시 50분 알람입니다!”)를 반복합니다. PWR·+/KEY·BOOT/- 버튼이나 화면 터치로 즉시 끄고(재생 소리도 즉시 중단), 2분이면 스스로 멈춥니다. 1~59% 볼륨은 울림 동안만 60%로 임시 상향(0% 존중, NVS `vol` 미변경). 시계 하단 줄에 알람을 번갈아 표시하고, 웹 **알람 · 타이머** 카드에서 목록·삭제(`/api/alarm/delete`).

- **음성 브리핑 (v0.6.4, `voice.c`)**: “아리야”로 깨어난 뒤 말한 내용에 `브리핑`이 들어 있고 설정·변경·알람·예약 같은 다른 작업이 아니면(`is_briefing_request()`) gpt-4o-mini·피클로 보내지 않고 바로 `do_briefing()`으로 오늘 브리핑(`briefing_audio_url` WAV, 없으면 `briefing_text` TTS)을 재생합니다. `BRIEF_AUTOPLAY`는 0 그대로입니다.
- **연속 대화 (v0.6.4, `audio.c/.h`, `voice.c`, `app_config.h`)**: `audio_chat_answer()`가 최근 user/assistant 메시지 최대 6개(3번 주고받음, PSRAM 히스토리, 요청 버퍼 8KB)를 `messages`에 이어 넣습니다. 답변 TTS 뒤 `ui_voice_listen(true, "더 말씀하세요")`로 마이크를 자동으로 다시 열어 최대 5초 후속 말을 듣고(최대 8턴), 말이 없거나 “그만·됐어·고마워·수고했어·종료” 같은 종료 의사면 시계로 돌아갑니다. 마지막 대화에서 3분(`CONV_HIST_TIMEOUT_MS`)이 지났거나 명시적으로 끝냈으면 히스토리를 비웁니다. 후속 청취 중 PWR 버튼은 취소로 동작하고, 후속 대답이 `[PICKLE]`이면 ntfy로 전달하고 대화를 마칩니다.
- **PWR 버튼 → 시계 복귀 (v0.6.3, `voice.c`, `ui.c`, `power.c`, `app_config.h`)**:보드 가운데 물리 버튼 `PWR`(Key1, **GPIO16/SYS_OUT**, active high — 회로: Key1 → AXP2101 `PWRON`(30번, 내부 100k 풀업) + RP6 510R → T1 BSS138 게이트(R11 1K), T1 드레인 `SYS_OUT`은 R8 10K로 VCC3V3 풀업 → GPIO16)을 **1.5초 안에 짧게 누르면** 큰 눈·알림 상세·퇴근 전 마감 체크 화면에서 **탁상시계로 즉시 복귀**합니다. 음성 녹음·변환·재생 중(`voice_is_active()`)에는 방해하지 않고 그대로 둡니다. AXP2101 `INTSTS2(0x49)` bit3 `POWERON Short PRESS IRQ`(RW1C, 짧은 누름 기준 `IRQLEVEL` 기본 1.5s)도 약 150ms마다 함께 확인해 같은 누름을 한 번만 처리합니다. 길게 누르기(`OFFLEVEL` 기본 6s) 전원 꺼짐은 AXP2101 하드웨어 기능 그대로이며 설정 레지스터(0x27·0x22)는 건드리지 않습니다.
- **호출 응답 “네, 주인님! 말씀하세요.” (v0.6.3, `app_config.h`)**: `WAKE_REPLY_TEXT`를 `"네, 주인님! 말씀하세요."`로 바꾸고 캐시 파일 이름을 `wake_reply_master2.wav`로 새로 받아, 보드에 이미 남아 있던 `wake_reply_master.wav` 캐시를 쓰지 않습니다.
- **KITT 스캐너 속도 고정 (v0.6.3, `deskclock.c`)**: `kitt_timer_cb()`가 고정 틱당 step을 더하지 않고 `esp_timer_get_time()` 실제 경과 시간 `dt_ms`(1~120ms로 제한)로 이동합니다. 속도는 `s_kitt_lively`와 무관하게 항상 일정(2750 Q8/s, 약 2.4초 1왕복)이며, 활발 모드는 밝기(88%/100%)와 꼬리 길이(2.6/3.2칸)에만 반영합니다.
- **mDNS `http://gonibot.local` (v0.6.3, `wifi_mgr.c`, `idf_component.yml`, `CMakeLists.txt`)**: `espressif/mdns` 컴포넌트를 추가해 Wi-Fi 연결 뒤 `mdns_init()` · `mdns_hostname_set("gonibot")` · `mdns_instance_name_set("Gonibot")` · `mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0)`을 한 번 초기화합니다. 같은 Wi-Fi의 PC·휴대폰에서 IP 또는 `http://gonibot.local`로 접속할 수 있습니다.
- **물리 버튼 볼륨 (v0.6.2, `voice.c`, `audio.c`, `app_config.h`)**: 보드 스키매틱 KEYS 블록에서 확인한 핀으로 — `+/KEY`(Key3, **GPIO18**)를 짧게 누르면 볼륨 **+10**, `BOOT/-`(Key2, **GPIO0**)를 짧게 누르면 볼륨 **-10**(0~100, 즉시 적용+코덱 반영+NVS `vol` 저장). `+/KEY`를 **1초 이상 길게** 누르면 기존처럼 녹음 시작/중지. `PWR`(Key1, GPIO16/AXP PWRON)는 v0.6.3부터 짧게 누르면 시계 복귀입니다.
- **소리 크기 바 (v0.6.2, `ui.c`)**: `ui_show_volume_osd(vol)` — 화면 가운데 320×104 패널에 `볼륨 80%`(alert22) + 진행 바(256×18)가 뜨고 2초(`VOLUME_OSD_MS`) 뒤 스스로 숨습니다. 시계·큰 눈·알림·마감 체크 어느 화면에서도 맨 위에 뜨고, 화면 회전에서도 같은 프레임 경로로 회전됩니다. 웹 `POST /api/volume`에서도 뜡니다.
- **소프트 게인 상향 (v0.6.2, `audio.c`)**: 100% 기준 ×2.4(614) → **×3.5(896, 약 1.46배)**, 기본 70%에서 ×1.98 → ×2.75. 소프트 니 문턱 75% → 87.5%(28672), 문턱 위는 32767에 부드럽게 점근하는 소프트 새터레이터(기울기 연속), `[-32768, 32767]` 클램프. “네, 주인님!”·AI 답변 TTS·음성메모·브리핑 모두 적용되며, 재생 중 버튼으로 볼륨을 바꿔도 PCM 조각마다 다시 읽어 바로 반영됩니다.
- **한글 폰트 2,350자 전체 (v0.6.1, `tools/gen_fonts.sh`, `main/fonts/`)**: v0.6.0에서 한글 `□`로 깨지던 문제를 고쳤습니다. `gonibot_font_hint16`(16px 안내줄·마감 체크 보조줄·큰 눈 “들은 말”)이 151자 subset이었고 `date24`·`weather22`도 21자·52자 subset이라, gpt-4o-mini 답변이나 Whisper 받아쓰기·Gist 매장명에 없는 한글이 오면 네모로 표시됐습니다. 이제 한글이 들어가는 4종(`hint16`, `alert22`, `date24`, `weather22`)을 모두 **ASCII 0x20-0x7E + KS X 1001 한글 2,350자 + 기호(`·°—℃±→↔∞`)** = 2,453자로 생성합니다. 전체 `AC00-D7A3` 11,172자는 4종 비트맵만 약 8.68MB로 `ota` 파티션 한도(0x700000 = 7.34MB)를 넘어서 2,350자를 택했습니다.
- **배지 직행 (v0.6.0)**: 시계 화면 오른쪽 아래 [마감 체크] 버튼을 없앴습니다. 상단 알약 배지 중 왼쪽 **매출 마감 미입력**을 누르면 `UI_MODE_CHECK`(퇴근 전 마감 체크), 오른쪽 **오늘/내일 납품** 배지를 누르면 `UI_MODE_ALERT`(알림 상세)로 바로 갑니다. 배지 터치 영역은 바깥 4px까지 늘려 높이 44px, 이벤트는 화면과 같은 `LV_EVENT_CLICKED`로 통일.
- **시계 터치로 눈 화면 전환 없음 (v0.6.0)**: 시계 화면을 만져도 큰 눈으로 넘어가지 않습니다. “아리야/아리아” 호출(또는 웹 [큰 눈 모드])로만 깨어납니다. 알림 상세·마감 체크에서 바깥을 누르면 시계로 복귀합니다.
- **호출 응답 “네, 주인님!” (v0.6.0)**: 호출 응답 TTS 문구를 `"네, 말씀하세요!"` → **`"네, 주인님!"`**으로 바꾸고 캐시 파일을 `wake_reply_master.wav`로 새로 받습니다(기존 `wake_reply.wav` 캐시 재사용 안 함). 큰 눈 아래 문구도 `네, 주인님! 말씀하세요`.
- **AXP2101 충전 상향 (v0.6.0, `power.c`)**: `REG 0x16` 입력 한도 `001b(500mA)` → `011b(1000mA)`, `REG 0x62` 정전류 충전 `01110b(800mA)` (3.7V 1000mAh 배터리 = 0.8C), `REG 0x18` bit1 `chg_en` 켜짐 확인. 부팅 로그에 전/후 값을 남깁니다.
- **KITT 스캐너 확장 (v0.6.0, `deskclock.c`)**: y 80~89 그대로, 폭 250px(8칸) → **414px(14칸, x 33~447)**로 넓혀 좌우 끝까지 쓸고 지나갑니다(평소 왕복 약 2.4초 · 활발 1.2초).
- **고니봇 → 피클 직접 명령 (`audio.c`, `voice.c`, `status_client.c`, `web_server.c`)**: “아리야” 호출 뒤 말한 내용이 알람·세금계산서·납품·매출 기록·메일/시트 작업처럼 피클이 실행해야 할 명령이면 gpt-4o-mini가 답 대신 `[PICKLE]`을 돌려주고, 보드는 `https://ntfy.sh/<ntfy_topic>`으로 `{"source":"gonibot","text":"<원문>","ts":<epoch>}`를 HTTPS POST한 뒤 **“피클에 전달했어요!”**라고 TTS로 답합니다. 토픽 문자열은 공개 저장소에 없고 비공개 Gist `gonibot-status.json`의 `"ntfy_topic"` 필드(또는 웹에서 저장하는 NVS `ntfy_topic` 오버라이드)에서 읽습니다. 토픽이 비어 있으면 “피클 연결이 아직 설정되지 않았어요”라고 안내합니다.

v0.5.0의 **SD카드 저장 · 즉석 음성 비서(gpt-4o-mini + TTS) · USB 설치 NVS 보존 · 충전 표시**는 그대로입니다.
- **SD카드 저장소 (`memo_store.c`)**: FAT32 microSD를 BSP `bsp_sdcard_mount()`(SDMMC 1bit, CLK GPIO2·CMD GPIO1·D0 GPIO3)로 `/sdcard`에 먼저 마운트하고 음성메모 `memo_NNNN.wav`·호출 응답 캐시 `wake_reply_master2.wav`(v0.6.3)를 SD카드에 저장(최대 20건). SD카드가 없을 때만 기존 SPIFFS(`/storage`, 3건)로 폴백. 웹 상태창에 SD 인식 여부·여유/전체 용량 표시. (`sdkconfig.defaults`에 `CONFIG_FATFS_LFN_HEAP=y` 필요)
- **즉석 음성 비서 (`audio.c`, `voice.c`, `ui.c`)**: `"아리야"` 호출 뒤 말한 질문을 Whisper STT → OpenAI Chat `gpt-4o-mini`(정육 원가·마진 규칙: 1근=600g, 판매가 기준 마진율·원가 대비 수익률, `"즉, ○○ 팔면 △△원 남고, 판매가 기준 마진율은 약 □%"` 요약) → `audio_tts_speak()`(tts-1/alloy)로 스피커에 바로 읽어 줌. 큰 눈 위에는 들은 말, 아래에는 답 요약(최대 3줄·60자)을 표시. v0.6.0부터 피클 실행 명령은 `[PICKLE]`로 구분해 ntfy로 넘깁니다. **v0.6.4부터 답변 뒤 후속 말을 자동으로 들어 최근 맥락(최대 6개 user/assistant 메시지)을 이어 답하며(최대 8턴), 말이 없거나 종료 의사를 보이면 시계로 돌아갑니다.**
- **퇴근 전 마감 체크 화면 (`closing.c`)**: 시계 화면 왼쪽 **마감 미입력** 배지(또는 웹 `POST /api/mode?m=check`) → 제일축산·곤이네 마감 미입력 여부(Gist `sales_missing` 날짜 범위), 오늘 납품 건수·중량, 터치 체크 3개(NVS `chk_date`·`chk_bits`, 날짜 바뀌면 초기화).
- **USB 웹 플래셔 NVS 보존 (`tools/make_manifest.py`)**: `gonibot-merged.bin` 한 덩어리 대신 파티션별 4개 parts(bootloader 0x0 · partition-table 0x8000 · otadata 0xF000 · app 0x20000)로 쓰고 nvs(0x9000~0xEFFF)는 건드리지 않음. `new_install_prompt_erase: true`의 "Erase device" 체크박스(기본 꺼짐)를 체크하지 않고 Next를 누르면 Wi-Fi·OpenAI 키가 유지됨.
- **충전 표시 (`ui.c`, `main.c`)**: AXP2101의 `charging`/`vbus`로 배터리 라벨을 `LV_SYMBOL_CHARGE`(번개, 0xF0E7, `lv_font_montserrat_16` 포함 확인) + 초록색 %(예: ⚡ 8%), 케이블만 꽂혔으면 `LV_SYMBOL_USB` + 하늘색 %로 표시.

v0.4.16의 호출어 `"아리야"` / `"아리아"`, v0.4.15의 **Wi-Fi 연결 직후 무한 재부팅(스택 오버플로) 긴급 수정**과 브리핑 자동 낭독 끄기(`BRIEF_AUTOPLAY 0`),
v0.4.14의 **전격 Z작전 키트(KITT) 빨간 스캐너 불빛**, v0.4.13의 브리핑 끊김 제거·소프트 게인(v0.6.2부터 ×3.5)·초대형 시계(184px)·자동 회전은 그대로입니다.

- **KITT 스캐너 (`deskclock.c`, `deskclock.h`)**: 가운데 `x 33~447`(폭 414px, v0.6.0) · `y 80~89`(배지 아래·시계 잉크 위, v0.4.14 그대로)에
  어두운 붉은 막대(`#220404`, 414×10)와 둥근 LED **14칸(24×8px, 간격 6px)**. 밝은 머리(`#FF6666` 코어 → `#FF1E1E`)가
  Q8 고정소수점으로 **약 2.4초에 1왕복**(40ms 타이머 = 25fps)하며 진행 반대쪽 2.6칸에 빨간 꼬리(`(1−x)²`)를 남깁니다.
  바뀐 칸 색만 바꾸고 막대만 무효화하며, 480px 전체 폭 밴드 규칙으로 프레임당 **480×12×2 ≈ 11.5KB**만 전송합니다.
  시계 화면 레이어(`s_clock`) 안에만 있어 큰 눈·알림 상세 화면에서는 숨겨지고, 숨어 있는 동안은 그리기를 건너뜁니다.
- **활발 모드 (`voice.c`, `voice.h`, `main.c`)**: `voice_is_active()`(녹음·변환·재생/브리핑 낭독 중)를 1초 상태 타이머에서
  `deskclock_set_lively()`로 넘겨 **100% 밝기 · 꼬리 3.2칸**으로 살립니다(v0.6.3부터 속도는 항상 일정, 평소에는 88% 밝기·꼬리 2.6칸).

v0.4.13의 브리핑 끊김 제거(PSRAM 통짜 버퍼 재생)·소프트 게인(v0.6.2부터 ×3.5)·메모 ENOSPC 재시도·Gist 상태 즉시 새로고침,
v0.4.12의 시계 화면 작은 눈 제거 + 초대형 시계(184px), v0.4.11의 집·가게 적응형 VAD,
v0.4.8의 큰 눈·"네, 말씀하세요!" 대답, v0.4.9의 오탐 방지(감시 STT 힌트 분리),
v0.4.8의 메모 저장(SPIFFS 폴더) 수정, v0.4.7의 자동 회전 기본 ON·축 보정, v0.4.6의 화면 전송 `ESP_ERR_NO_MEM`(257) 해결은 그대로입니다.

- **화면**: 모든 무효화 영역을 **가로 전체 폭 밴드(480px)** 로 펼쳐 갱신합니다(`LV_EVENT_INVALIDATE_AREA`).
  flush 창은 항상 `x=0, w=480`, LVGL 이 50행 이하 밴드(480×50×2 = 48,000B = 드로우 버퍼 크기)로 나눕니다.
  **모든 방향(0° 포함)에서 어댑터 draw_bitmap 훅을 유지**하며, v0.4.6부터는 부팅 직후 내부 DMA RAM에 확보한
  64B 정렬 48,000B 버퍼로 복사(0°는 `memcpy`, 90/180/270°는 그 버퍼로 바로 회전)해 전송합니다.
  TX 버퍼가 내부 DMA 가능 주소이면 SPI 마스터가 PSRAM→내부 DMA 임시 버퍼(청크 최대 32,768B)를
  `heap_caps_aligned_alloc`으로 잡지 않으므로 `ESP_ERR_NO_MEM`(257)이 나지 않습니다.
  LVGL은 `flush_ready` 전까지 다음 flush를 부르지 않으므로 버퍼 하나로 충분하며, 내부 버퍼가 없거나 조각이
  48,000B를 넘을 때만 v0.4.5의 PSRAM 경로(0° `esp_cache_msync(C2M)` 후 그대로 전송 / 회전 슬롯 3개)로 폴백합니다.
- **시각**: `weather.c`(open-meteo)·`status_client.c`(GitHub Gist)의 HTTPS 응답 `Date` 헤더를 파싱해
  아직 시각이 없으면 즉시 `settimeofday()`로 맞춥니다(SNTP가 막힌 망에서도 날씨가 뜨면 시계가 뜸).
  SNTP 재요청 최소 간격은 30초입니다. 시각 출처는 `/api/status`·`/api/info`의 `time_src`(none/nvs/sntp/http)로 보입니다.
- **재시도·진단 (v0.4.5)**: 날씨는 실패하면 15초 뒤 재시도(연결 직후 3회) 뒤 30초 간격, 알림 폴링은 연결 직후 15초 간격
  3회 빠른 재시도 뒤 1분 간격. `/api/status`·`/api/info`에 `weather_err`, `time_src`, `time_valid`, `rot_csync_err` 추가.
- **메모리·진단 (v0.4.6)**: 내부 SRAM 절약 — `audio.c` 정적 버퍼 6개(약 16.5KB)를 PSRAM에, `weather`·`status`·
  `autorot`·`dns` 태스크 스택(약 24KB)을 PSRAM에 배치(플래시 작업을 하는 태스크는 내부 RAM 유지 — v0.6.2부터 물리 버튼 `btn` 태스크는
  NVS를 쓰므로 내부 RAM 4KB).
  `sdkconfig.defaults`: `SPIRAM_MALLOC_ALWAYSINTERNAL=2048`, `SPIRAM_MALLOC_RESERVE_INTERNAL=65536`(DMA·내부 전용 풀),
  `FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y`, Wi-Fi 버퍼 수 축소(`STATIC_RX 6`·`DYNAMIC_RX/TX 16`·`MGMT_SBUF 16`). `/api/info`에 `heap_int`, `heap_int_max`,
  `heap_dma`, `heap_psram`, `rot_dma_ok`, `rot_dma_bytes`, `rot_dma_tiles` 추가.
- v0.4.3의 연분홍 화면 수정(조각 회전), v0.4.2의 시계 보강·날씨 줄 겹침 방지, v0.4.1의 축 보정·날씨 수신 수정,
  v0.4.0의 QMI8658 자동 회전·ES8311/ES7210 스피커/마이크·아침 브리핑 낭독·음성메모(Whisper STT)·호출어·
  원클릭 OTA 리다이렉트 수정을 그대로 담았습니다.

| 항목 | 내용 |
| --- | --- |
| 보드 | Waveshare **ESP32-S3-Touch-AMOLED-2.16** (16MB Flash / 8MB PSRAM) |
| 화면 | 480×480 QSPI AMOLED (CO5300) |
| 터치 | CST9217 |
| 전원 관리 | AXP2101 (배터리 %, 전압) |
| IMU | QMI8658 (6축, I2C `0x6B`, 공유 버스 GPIO14/15) |
| 오디오 | ES8311 스피커(PA_CTRL GPIO46) + ES7210 듀얼 마이크 (I2S, 공유 버스) |
| 사용자 버튼 | `+/KEY` = KEY3 **GPIO18** (짧게 볼륨+10 · 1초 길게 녹음) · `BOOT/-` = **GPIO0** (짧게 볼륨-10) · `PWR` = **GPIO16**/SYS_OUT (v0.6.3: 짧게 시계 복귀 — active high) — v0.6.3 |
| 프레임워크 | ESP-IDF **v5.5.5** + LVGL **9.6.1** |
| 보드 패키지 | `waveshare/esp32_s3_touch_amoled_2_16` **2.0.2** (공식 BSP) |

## 기능 (v0.6.5)

- **탁상시계 모드(기본)**: **184px 초대형 디지털 시계(KST, `23:59` 폭 458px)** + `12월 18일 금요일` + `공릉동 3°C · 흐림` + 하단 안내 + **[녹음] 버튼**.
  v0.4.12부터 시계 화면에 **눈은 없습니다**. **v0.6.0부터 시계 화면을 터치해도 큰 눈으로 넘어가지 않습니다** — **"아리야"**로 부르거나 웹 [큰 눈 모드]로만 깨어나고, 10초 무터치면 시계로 돌아옵니다.
  - **v0.6.0 KITT 빨간 스캐너 불빛**: 배지 아래·시계 위 `y 80~89`(v0.4.14 그대로)에 어두운 붉은 막대(`#220404`, 414×10)와 둥근 LED **14칸(24×8px, 간격 6px)** — x 33~447, 좌우 여백 33px만 남기고 끝까지 쓸어갑니다.
    밝은 머리(`#FF6666` 코어 → `#FF1E1E`)가 좌↔우로 약 **2.4초 1왕복**(25fps, 40ms 타이머)하며 진행 반대쪽 2.6칸에 빨간 꼬리를 남깁니다.
    v0.6.3부터는 `esp_timer_get_time()` 실제 경과 시간(1~120ms 제한)으로 이동해 LVGL 타이머가 밀려도 속도가 출렁이지 않고 항상 일정합니다. 브리핑 낭독·음성 처리 중(활발 모드)에도 속도는 그대로이고 **100% 밝기·꼬리 3.2칸**만 달라집니다. 시계 화면 레이어에만 있어 큰 눈·알림 상세에서는 보이지 않습니다.
    갱신은 480px 전체 폭 밴드 규칙으로 가로 480×12px(약 11.5KB/프레임)만 전송합니다.
- **마감·납품 알림 배지**: 상태줄 아래(y 38~74) 알약 배지(`마감 미입력 N`, `내일 납품 N건`, `오늘 일정 OK`).
  **v0.6.0**: 왼쪽 `마감 미입력` 배지를 누르면 마감 체크 화면, 오른쪽 `오늘/내일 납품` 배지(또는 `오늘 일정 OK`)를 누르면 알림 상세 화면으로 바로 갑니다. 배지 터치 영역은 높이 44px(위아래 4px 여유), 이벤트는 화면과 같은 `LV_EVENT_CLICKED`.
  데이터: 비공개 Gist `gonibot-status.json` RAW를 **Wi-Fi 연결 직후 1회 + 5분마다** HTTPS로 폴링(실패 시 v0.4.5부터 연결 직후 15초 간격 3회 빠른 재시도 뒤 1분 간격).
  추가 선택 필드 `briefing_text`(아침 브리핑 글) / `briefing_audio_url`(WAV 주소) / **`ntfy_topic`(v0.6.0, 피클 명령 전달 토픽)**을 지원합니다.
  **v0.4.15**: 요청 버퍼(`status_fetch_buf_t` — 스냅샷 1.8KB + 본문 3KB)는 PSRAM 힙에 있고, `status` 태스크는 스택 12KB로 TLS 핸드셰이크 여유를 둡니다. 웹 API(`status_to_json`)도 스냅샷을 힙에 잡습니다.
- **화면 방향 + 자동 회전 (v0.4.0)**:
  - 수동: 웹에서 `0° / 90° / 180° / 270°`. CO5300에 하드웨어 회전이 없어 LVGL flush 픽셀 회전 + 터치 좌표 역변환(서로 정확한 역함수)입니다.
  - 자동: **QMI8658** 가속도를 200ms마다 읽어 중력 방향으로 방향을 정하고, **0.6초 이상 유지**될 때만 전환(히스테리시스 0.6g / 평평할 때 0.35g 미만이면 유지).
    BSP의 `bsp_i2c_get_handle()` 공유 버스 핸들에 `i2c_master_bus_add_device()`로 장치만 추가하므로 핸들 충돌이 없습니다.
  - 웹 [자동 회전 ON/OFF](**v0.4.7부터 기본 ON**, NVS `auto_rot2` — v0.4.6까지의 `auto_rot=0`은 무시해 업데이트 후 한 번은 무조건 켜집니다).
    웹의 수동 방향 버튼을 누르면 자동 회전은 OFF로 저장됩니다.
  - **v0.4.7 축 보정(실측)**: 정방향(버튼 3개 위) `/api/status` 실측이 `ax=-0.055g`, `ay=+1.012g`, `az=-0.059g`였습니다.
    중력이 센서 +Y(= 패널 아래)에 실리므로 `ay>+0.6g → 0°`, `ay<-0.6g → 180°`,
    `ax<-0.6g → 90°`(본체를 반시계 90°), `ax>+0.6g → 270°`(본체를 시계 90°)로 매핑했습니다.
    v0.4.1~v0.4.6의 `ax` 기준 매핑은 90° 어긋나 정방향에서 90°, 거꾸로에서 270°가 나왔습니다.
    90°/270°가 반대로 보이는 기기는 웹 **[90°↔270° 바꾸기]**(`/api/autorot?swap=1`, NVS `rot_swap`)로 뒤집습니다.
  - **v0.4.3 조각 회전 (draw_bitmap 훅)**: `esp_lv_adapter`가 행 압축·RGB565 바이트 스왑을 **마친 뒤**
    넘겨주는 `color_map`(stride = `w*2`)만 씁니다. `0°`는 `esp_cache_msync(C2M)` 로 캐시를 내려보낸 뒤 그대로 전송하고(v0.4.5),
    `90/180/270°`는 조각을 순환 슬롯 3개(PSRAM 480×80×2 = 76,800 bytes)에 패널 좌표로 돌려 넣어
    `esp_cache_msync(C2M)` 후 **회전된 창 하나**로 전송합니다. 조각 하나는 LVGL 드로우 버퍼
    (480×50×2 = 48,000 bytes)를 넘지 않아 `max_transfer_sz`(460,800)에 걸리지 않고,
    전송 1회 : `trans_done` ISR 1회 : `flush_ready` 1회라는 어댑터 규약과도 정확히 맞습니다.
    진단: `/api/status`·`/api/info`의 `rot_frames`(내보낸 조각 수)·`rot_skips`·`rot_errors`·`rot_last_err`·`rot_tile_max`·`rot_csync_err`·
    `rot_dma_ok`·`rot_dma_bytes`·`rot_dma_tiles`, 그리고 `heap_int`·`heap_int_max`·`heap_dma`·`heap_psram`.
- **스피커(ES8311) · 마이크(ES7210) (v0.4.0)**:
  - `bsp_audio_codec_speaker_init()` / `bsp_audio_codec_microphone_init()`로 초기화(PA GPIO46은 BSP가 제어).
  - 볼륨 0~100%(NVS `vol`, 기본 70), [스피커 테스트 딩동], 16kHz/8bit~48kHz PCM WAV 재생(스테레오는 mono 다운믹스).
  - **소프트 게인**: v0.4.13 볼륨 100%에서 ×2.4 → **v0.6.2 ×3.5**(기본 70% ×2.75, 약 1.46배 상향) — int32 곱 + 87.5%(28672) 위 소프트 새터레이터(32767에 점근) + `[-32768, 32767]` 클램프. 딩동·호출 응답(“네, 주인님!”)·AI 답변·메모·브리핑 모두 적용. 게인은 PCM 조각마다 다시 읽으므로 재생 중 물리 버튼으로 볼륨을 바꿔도 바로 반영됩니다.
  - **v0.6.2 물리 버튼 + 소리 크기 바**: `+/KEY`(GPIO18) 짧게 → 볼륨 +10, `BOOT/-`(GPIO0) 짧게 → 볼륨 -10(0~100, `audio_volume_set()` 즉시 반영·NVS `vol` 저장), `+/KEY` 1초 이상 길게 → 녹음 시작/중지. 바뀔 때마다 `ui_show_volume_osd()`가 화면 가운데에 `볼륨 N%` + 진행 바를 띄우고 2초 뒤 숨깁니다.
  - **v0.4.13 버퍼 재생**: TTS(`Audio TTS` 2.5MB 상한)와 `briefing_audio_url` WAV를 **PSRAM에 통째로 받은 뒤 `audio_play_wav_memory()`로** 재생해 Wi-Fi가 출렁여도 끊기지 않습니다.
  - **아침 브리핑 낭독**: `briefing_audio_url` WAV를 재생하거나, `briefing_text`를 OpenAI TTS(`tts-1`, WAV)로 읽습니다.
    새 브리핑이 도착하면(해시 변경) 한 번만 자동으로 읽고, 웹 [브리핑 듣기]로 다시 들을 수 있습니다.
    Gist 업데이트 직후에는 웹 `소리 · 아침 브리핑` 카드의 **[상태 새로고침]**으로 5분을 기다리지 않고 바로 받아옵니다.
- **음성메모 (v0.4.0, v0.4.13 ENOSPC 수정)**: `+/KEY`(GPIO18) **1초 이상 길게 누르기(v0.6.2)** / 시계 화면 [녹음] / 웹 [음성 녹음]으로 **16kHz 16bit mono WAV** 최대 10초 녹음(PSRAM 약 320KB) →
  SPIFFS `/storage/memo_NNNN.wav` **최근 3개** 저장(v0.4.13: 4→3, 저장 전 여유 256KB, 쓰기 실패 시 반쪽 파일 삭제 + 오래된 메모 1~2건 정리 후 최대 2회 재시도) → 웹에서 목록·재생·다운로드·기기 스피커 재생.
  OpenAI API 키가 저장돼 있으면 Whisper(`/v1/audio/transcriptions`, `whisper-1`)로 글자로 바꿔 메모에 표시합니다.
- **"아리야/아리아" 상시 호출어 (v0.4.0 "고니야", v0.4.7 반응·원거리, v0.4.8 대답, v0.4.9 오탐 방지, v0.4.10~v0.4.15 "자비스", v0.4.16 "아리야/아리아"로 변경, v0.4.11 적응형 VAD, OpenAI 키 필요)**: 마이크 30ms 프레임 에너지(VAD, 적응형 노이즈 바닥 **×3 + 40**·최소 **200**)가 **2프레임(60ms) 연속**으로 넘어야 발화 후보로 잡고,
  직전 400ms + 다음 최대 900ms(단 **400ms는 반드시**, 그 뒤 **450ms 연속 무음이면 즉시**)를 Whisper로 확인 →
  `아리야`·`아리아`·`알이야`·`알리아`·`알리야`·`하리야`·`하리아`·`ariya`·`aria`·`arya`가 있으면 **큰 눈("네, 주인님! 말씀하세요") + 딩동 + "네, 주인님!"(v0.6.0)**로 깨어나
  (두 음절 `아리`·`리야`와 일상어 `아니야`·`아이야`·`아기야`는 넣지 않아 오탐을 막습니다)
  8초 명령 녹음(말이 없으면 4초 뒤 종료, 발화 후 1.5초 침묵이면 종료) → 변환 → 메모 저장 → 결과를 2초 보여 주고 시계 화면 복귀.
  VAD 문턱은 바탕 소음에 따라 자동으로 오르내립니다(집 유휴 RMS 17 → **200**, 가게 바탕 소음 200 → **640**).
  응답 음성은 부팅 뒤 한 번만 TTS로 받아 `/storage/wake_reply_master2.wav`(v0.6.3, SD카드 우선) + PSRAM에 캐시합니다(호출마다 API 요청 없음). 예전 문구가 든 `wake_reply.wav`·`wake_reply_master.wav`는 쓰지 않습니다.
  **v0.6.0 피클 직접 명령**: 호출 뒤 말한 내용이 피클 실행 명령이면 gpt-4o-mini가 `[PICKLE]`로 답하고, 보드는 ntfy 토픽으로 원문 JSON을 보낸 뒤 "피클에 전달했어요!"로 답합니다.
  **호출어 감시 STT에는 `prompt`를 보내지 않습니다**(v0.4.9 — 힌트에 호출어가 들어 있으면 소음에 메아리로 돌아와 저절로 녹음되는 오탐 차단).
  `prompt`(한국어 힌트: 고니봇·알람·세금계산서·납품·마감·삼겹살·목살…·아리야)는 **본 명령 녹음에만** 넣고,
  클립 피크가 **220 미만**(v0.4.11)이면 Whisper 호출 자체를 생략합니다. 무음 환각 문장(`업로드 동의`, `구독과 좋아요`, `MBC 뉴스` 등)은
  호출어 판정·메모 텍스트에서 뺍니다.
  마이크 게인 33dB(ES7210 PGA 0~37.5dB), 호출어 아님 판정 후 재청취는 300ms 대기 + 0.8초 쿨다운.
  키가 없으면 호출어는 켜지지 않고 녹음·재생만 동작합니다.
- **보안 — OpenAI API Key**: 키는 **로컬 웹에서 사용자가 직접 입력**해 기기 NVS(`oai_key`)에만 저장합니다.
  코드·저장소(공개)에 절대 하드코딩하지 않으며, 웹/로그에도 키 값을 다시 보여 주지 않습니다(저장 여부만 표시).
- **원클릭 OTA 수정 (v0.4.0)**: GitHub Release 자산의 302 리다이렉트(긴 서명 URL)를 처리하도록 HTTP 버퍼를 4096/4096,
  리다이렉트 5회로 키웠고, 실패 메시지에 `esp_err_to_name`을 남깁니다.
- **큰 눈 모드**: 시계/눈 영역을 누르면 전체 화면 큰 눈. 터치마다 기쁨·놀람·윙크·졸림, 10초 무터치 시 시계 복귀.
- **한글 폰트 내장**: Noto Sans CJK KR에서 뽑은 LVGL C 폰트 5종(`main/fonts`, `tools/gen_fonts.sh`로 생성).
  v0.6.1부터 한글이 들어가는 4종(`gonibot_font_alert22`, `gonibot_font_hint16`, `gonibot_font_date24`, `gonibot_font_weather22`) 모두 KS X 1001 한글 2,350자 전체 + ASCII + 기호(`·°—℃±→↔∞`)를 담습니다. `gonibot_font_clock184`는 시계 숫자·콜론만 있습니다.
- **시각**: SNTP(KST) + 시스템 타이머, 마지막 시각 NVS 저장. **날씨**: Open-Meteo 부팅 후 1회 + 20분마다.
  **v0.4.1**: HTTP 버퍼 2048, 실패 시 15초 뒤 재시도, `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`(PSRAM)로
  내부 RAM 부족에 의한 TLS 실패를 막습니다.
- **Wi-Fi 3슬롯**: 집·가게·핫스팟 저장, 부팅 때 스캔해 신호 센 슬롯부터 자동 연결. 6회 실패 시 `GoniBot-Setup` SoftAP + 캡티브 포털(`192.168.4.1`).
- **로컬 웹** (`http://<IP>/` 또는 `http://gonibot.local/`): 슬롯 관리, 시계/큰 눈 모드, 표정/색상 테스트, 마감·납품 알림 상태·새로고침·주소·**피클 ntfy 토픽 오버라이드(v0.6.0)**,
  **화면 방향·자동 회전, 소리(볼륨·브리핑·상태 새로고침·딩동), 음성메모 녹음·목록·재생·다운로드, OpenAI 키, 상시 호출어**,
  `.bin` 업로드 OTA, GitHub 원클릭 OTA, 재부팅.
- **OTA 2슬롯**: `ota_0` / `ota_1` 각 7MB.

## NVS 키 (`gonibot` 네임스페이스)

| 키 | 내용 |
| --- | --- |
| `s0_ssid`/`s0_pass` … `s2_*` | Wi-Fi 3슬롯 |
| `rot` | 수동 화면 방향 (`0`이면 삭제) |
| `auto_rot2` | 자동 회전 ON/OFF (**v0.4.7**, 없으면 ON — v0.4.6까지의 `auto_rot`은 읽지 않아 업데이트 후 한 번은 무조건 켜짐) |
| `rot_swap` | 자동 회전 90°↔270° 반전 (v0.4.1, 없으면 OFF) |
| `vol` | 스피커 볼륨 0~100 (v0.4.0, 없으면 70) |
| `oai_key` | OpenAI API 키 (v0.4.0, 웹에서만 입력) |
| `hotword` | 상시 호출어 ON/OFF (v0.4.0, 없으면 OFF) |
| `brief_hash` | 마지막으로 읽어 준 브리핑 해시 (v0.4.0) |
| `st_url` | 알림 JSON 주소 (없으면 기본 Gist) |
| `epoch` | 마지막 시각 |
| `chk_date` | 마감 체크 날짜 YYYYMMDD (v0.5.0, 날짜가 바뀌면 체크 초기화) |
| `chk_bits` | 마감 체크 비트 (v0.5.0: bit0 제일축산 · bit1 곤이네 · bit2 오늘 납품) |
| `ntfy_topic` | v0.6.0: 피클 명령 전달 ntfy 토픽 오버라이드 (웹에서 저장, 없으면 Gist `ntfy_topic`) |

## USB 1회 설치 (웹 플래셔)

https://merix77.github.io/gonibot/ → 크롬/엣지에서 **고니봇 펌웨어 설치** 버튼 → 포트 선택 → Install.

**v0.5.0부터 USB 설치 때 NVS(Wi-Fi·OpenAI 키·설정)가 보존됩니다.** manifest가 `gonibot-merged.bin` 한 덩어리 대신 파티션별 4개 parts(bootloader 0x0 · partition-table 0x8000 · otadata 0xF000 · app 0x20000)를 각자 오프셋에 써서 nvs(0x9000~0xEFFF)를 건드리지 않기 때문입니다. 설치 창의 **Erase device 체크박스는 체크하지 말고(기본 꺼짐) Next**를 누르세요 — 체크하면 전체 칩이 지워집니다.
`tools/make_manifest.py`가 `build/`의 bootloader·partition-table·ota_data_initial·gonibot.bin을 manifest 옆 `firmware/`로 복사하므로 워크플로 `.github/workflows/build.yml`은 그대로입니다.

`gonibot-merged.bin`(0x0부터 전체)은 Release에 계속 올라가며, CLI로 전체를 새로 구울 때만 쓰면 됩니다(nvs도 0xFF로 덮임).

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
| storage | data/spiffs | 0xE20000 | 1.875MB (음성메모 `/storage/memo_NNNN.wav`, 최근 3개 + `wake_reply_master2.wav`) |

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
  deskclock.c/.h 탁상시계 화면(시계·날짜·날씨·하단 안내) + KITT 스캐너(v0.6.3 실제 경과 시간 기반 일정 속도)
  ui.c/.h        모드 전환, 상태줄, [녹음] 버튼, 배지 직행(미입력→마감 체크 · 납품→알림 상세), 음성 상태 표시("네, 주인님! 말씀하세요." → 결과 → 시계 복귀), 10초 무터치 복귀, v0.6.2 소리 크기 바(OSD), v0.6.3 PWR 시계 복귀(ui_return_to_clock)
  timesync.c/.h  SNTP(KST) + NVS 마지막 시각
  weather.c/.h   Open-Meteo 공릉동 날씨 + WMO 한국어
  status_client.c/.h 비공개 Gist 알림 JSON 폴링 (5분, NVS "st_url", briefing_text/audio_url · v0.6.0 ntfy_topic 포함)
  alerts.c/.h    시계 화면 알약 배지(터치 영역 44px, LV_EVENT_CLICKED) + 알림 상세 화면
  screen_rot.c/.h 화면 방향 0/90/180/270 (flush 픽셀 회전 + 터치 역변환) + 자동 회전 설정
  qmi8658.c/.h   QMI8658 가속도 최소 드라이버 (공유 I2C 버스, 0x6B)
  autorot.c/.h   가속도 기반 자동 회전 태스크 (200ms, 0.6초 유지)
  audio.c/.h     ES8311 스피커/ES7210 마이크, WAV 버퍼 재생 + 소프트 게인(v0.6.2 ×3.5), 딩동, TTS(tts-1)/STT(gpt-transcribe·Groq), 두뇌별 요청·응답·폴백(v0.9.4, Gemini gemini-helium·gpt-5.4-mini), v0.6.0 ntfy 전송, v0.6.2 재생 중 볼륨 즉시 반영
  memo_store.c/.h SPIFFS /storage/memo_NNNN.wav 음성메모 저장·목록·읽기
  oai_key.c/.h   OpenAI API 키 NVS 보관 (코드/저장소에 넣지 않음)
  ai_engine.c/.h v0.9.4 AI 두뇌·듣기 엔진 선택 — llm_prov/gem_key/groq_key/llm_model(NVS), 요청 JSON·STT multipart 머리말(순수 구간 = 호스트 시험), Gemini↔OpenAI 폴백
  voice.c/.h     녹음·STT·메모·브리핑·"아리야" 호출어 상태 머신, v0.6.2 물리 버튼 태스크(+/KEY GPIO18 · BOOT/- GPIO0 → 볼륨·길게 녹음), v0.6.3 PWR(GPIO16) 짧게 시계 복귀
  power.c/.h     AXP2101 배터리 + v0.6.0 충전 설정(입력 1000mA · 충전 800mA · chg_en) + v0.6.3 PWR short press 감지/클리어(INTSTS2 0x49 bit3)
  wifi_mgr.c/.h  Wi-Fi 3슬롯 + 스캔 자동 연결 / SoftAP 설정 모드 / v0.6.3 mDNS(gonibot.local)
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
