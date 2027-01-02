# 고니봇 펌웨어 v2.0.25

## CSI 모션 감지 복구 — 패킷 평균 진폭(AGC) 정규화 · 패킷 일관성 필터

- **증상**: v2.0.24는 패닉·페일세이프 꺼짐 없이 `19 pps`로 정상 수신됐지만, CSI 콜백이 패킷별 평균 진폭 정규화 없이 날것 진폭(`|I|+|Q|`)을 비교해 기준선(`base`)이 **`4.3~4.8`**로 높게 떴고, 점수가 하루 종일 `1~2`에 눌려 시계 왼쪽 모션 게이지·뒤척임·각성·귀가 환영이 반응하지 않았습니다.
- **패킷 평균 진폭(AGC) 정규화**: `csi_rx_cb()`가 패킷마다 평균 진폭 `mean_amp`를 구해 `norm = (amp << 10) / mean_amp`(평균 ≈ 1024 = 1.0배의 4배 스케일)로 정규화한 뒤 기준선(`s_base_sc`)과 비교합니다. 공유기 TX 파워·AGC 게인이 튀어도 서브캐리어 차이가 상대 변화량으로만 남습니다. 콜백 안은 순수 `int32_t` 정수 연산만 쓰고(float·로그·malloc 금지) 그대로입니다.
- **패킷 일관성 필터 + 자동 재기준화**: 첫 유효 패킷의 길이(`data->len`)·시작 서브캐리어(`first_word_invalid`)와 다른 패킷(비콘·관리 프레임·다른 대역폭 등)은 버립니다. 잠근 스트림과 다른 패킷만 3초 넘게 우세하게 계속 들어오면 새 스트림으로 자동 재잠금해 기준선을 다시 잡습니다.
- **기준선 재설정 정리**: 패킷 스트림이 (재)잠금되면 `process_tick()`이 이전 기준선(`s_floor`·`s_sm`)을 버리고 새로 잡으며, 기준선을 잡은 첫 틱은 점수 0으로 두어 오탐을 막습니다.
- **진단 로그 1줄**: 기준선을 재설정할 때만 SD 로그에 `기준선 설정 sc=64 len=128 base=.. thr=.. sens=.. score=0` 한 줄을 남깁니다(주기 스팸 없음).
- **PC 단위 시뮬레이션**(같은 스트림을 v2.0.24·v2.0.25 계산식에 각각 입력, 정지 방 = AGC 게인 ±30% 변동 + 서브캐리어 4% 잡음 + 15% 다른 길이 패킷 혼입): sens 56에서 정지 방은 `base 0.17`·score 최대 `7`, 이동(서브캐리어 패턴 15% / 22.5% / 30% 변화)은 score 최대 `46 / 72 / 98`이었습니다. 같은 스트림의 v2.0.24는 정지 `base 9.10`·이동 최대 `15~24`로 눌렸습니다.
- 기존 기능(v2.0.21~v2.0.24 수정 사항, 시계·수면·기상·아침 브리핑·마감 분석·잠꼬대·SD·Wi-Fi·OTA)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.24

## 기상 브리핑 오발동 수정 (대기 만료 단축 · 기상 움직임 기준 복원)

- **기상 브리핑 대기 만료 6시간 → 15분**: 아침 창에 이른 뒤척임으로 기상이 감지되면 브리핑이 올라올 때까지 최대 6시간을 대기하던 것을 15분으로 줄였습니다. 그래서 이른 아침에 걸린 대기가 몇 시간 뒤 오늘 브리핑이 도착했을 때 가만히 누워 있어도 바로 낭독되던 문제를 막습니다. 만료 로그도 `기상 브리핑 대기 만료(15분)`으로 바뀝니다.
- **아침 기상 판정 기준 45초 → 3분(180초) 복원**: `WAKE_MOTION_SEC`를 v2.0.20에서 완화했던 45초에서 180초로 되돌렸습니다. 아침 창(06:00~12:00)에 누적 활성 움직임이 3분에 닿아야 기상으로 판정하므로, 뒤척임 몇 번으로는 기상·브리핑이 발동하지 않습니다.
- 기존 기능(귀가 환영 1일 1회 제한, ntfy `repeats`·`play_closing`, v2.0.21 수정 4건, 시계·수면·기상 브리핑·마감 분석·잠꼬대·SD·Wi-Fi·OTA)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.23

## 귀가 환영 자동 재생 하루 1회 제한

- **귀가 환영(`HOME_WELCOME`) 자동 발동은 KST 날짜당 1회만**: 20:00~23:59 사이 30분 조용했다가 다시 움직이면 하루에 몇 번이고 반복 재생되던 문제를 고쳤습니다. 그날 처음 자동 재생한 뒤에는 다시 빈 방이 돼도 귀가 환영을 스킵하고 쿨다운만 갱신합니다.
- **재부팅 후에도 유지**: 자동 재생한 날짜(KST `YYYY-MM-DD`)를 SD 파일(`/sdcard/sleep/welcome_day.txt`)에 저장합니다. `csi_task`는 PSRAM 스택이라 NVS는 쓰지 않습니다.
- **수동 테스트는 그대로**: 웹 `[귀가 안내 듣기]`(`csi_motion_welcome_test`)는 하루 1회 제한 없이 지금 바로 재생합니다.
- **스킵 로그**: 오늘 이미 자동 재생된 날이면 SD 로그에 `오늘 귀가 환영 이미 재생됨 — 스킵`을 남깁니다.
- 기존 기능(ntfy `repeats`·`play_closing`, v2.0.21 수정 4건, 시계·수면·기상·브리핑·마감 분석·잠꼬대·SD·Wi-Fi·OTA)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.22

## ntfy 알림 repeats 지정 · play_closing 명령으로 마감 분석 재생

- **ntfy 본문 JSON `repeats` 지원**: `{"title":"...","text":"...","audio_url":"https://.../alert.wav","repeats":1}` 처럼 본문 JSON에 `repeats`를 넣으면 딩동 뒤 WAV를 그 횟수만큼만 재생합니다(정수 1~5). 미지정·비정수(`1.5`, `"1"` 등)·범위 밖(`0`, `6` 이상)이면 기존 기본값 3회를 유지합니다. `audio_url` + `repeats:1`이면 1회만 재생됩니다.
- **ntfy `play_closing` 명령**: 본문이 `{"cmd":"play_closing"}` 또는 `{"type":"play_closing"}`이면, 5분 폴링을 기다리지 않고 즉시 Gist를 다시 조회(최대 9초)한 뒤 가장 최근 마감 분석 음성을 1회 재생합니다. 본문이 비어 있어도 명령으로 처리하며, 수신 횟수와 SD 로그에 남습니다.
- **웹 버튼과 같은 규칙**: 팝업 제목은 오늘이면 "오늘 마감 분석", 다른 날짜면 "M월 D일 마감 분석"이고, 음성이 없으면 기존 안내 팝업을 띄웁니다. 웹 [마감 분석 듣기] 버튼과 ntfy 명령이 같은 공용 경로(`brief_player_play_closing_latest`)를 씁니다.
- 기존 동작(딩동·팝업 30초·기본 3회 반복, 같은 메시지 재수신·지난 알림 무시)과 그 밖의 기능(시계·자동회전·SD·잠꼬대·배터리·수면·Wi-Fi·OTA·NVS 설정 호환)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.21

## 자정 패닉 수정 · 페일세이프 개선 · 빈 방 오탐 방지 · SRAM 확보

- **자정 패닉 수정**: v2.0.20 수면 세션 스냅샷이 PSRAM 스택 태스크에서 NVS를 호출해 캐시 정지 패닉을 냈습니다(2027-01-01 00:13 실기, 아침 브리핑 미재생). 스냅샷 저장·복원·삭제를 SD 파일(`/sdcard/sleep/session.bin`, tmp→rename 원자적 교체)로 옮겼습니다.
- **페일세이프 개선**: 패닉 1회로 CSI가 하루 종일 꺼지던 것을, 연속 3회 패닉일 때만 OFF로 바꿨습니다. 1~2회는 CSI를 켜 자동 복구하고, 10분 안정 구동하면 카운터를 리셋합니다. 페일세이프 OFF 중에는 화면 팝업으로 알리고 30분 뒤 1회 자동 재시도합니다(웹에서 바로 켜면 카운터도 리셋).
- **빈 방 오탐 방지**: CSI 하드웨어가 실제로 시작되는 순간 빈 방 타이머를 리셋하고 60초 워밍업 동안 빈 방 확정·귀가 환영·외출 알림을 보류합니다. (수동 ON 1초 만에 "빈 방 확정"이 뜨던 문제)
- **내부 SRAM 확보**: 브리핑 재생 날짜를 NVS에서 SD 파일로 옮겨 오디오 태스크(16KB)를 PSRAM 스택으로 이전했습니다(실패 시 내부 SRAM 폴백). 기존 NVS 재생 날짜는 첫 부팅에 읽어 마이그레이션합니다.
- 기존 기능(시계·자동회전·SD·잠꼬대·배터리·수면·Wi-Fi·OTA·NVS 설정 호환)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.20

## 수면 세션 재부팅 보존 · 잠꼬대 3일 보관 · 자동 기상/아침 브리핑

- **수면 세션 재부팅 보존**: 잠들 때·뒤척임·각성·1분 주기로 활성 수면 세션을 NVS에 저장합니다. 재부팅 후 시간동기화가 되면 야간~아침에는 수면 상태로 복원(잠꼬대 녹음 재무장 포함)하고, 오후 이후면 재부팅 시각으로 마감 저장해 어젯밤 기록이 사라지지 않습니다. 정상 마감(수동 해제 포함) 시 스냅샷을 지우고, 16시간 넘었거나 손상된 스냅샷은 무시합니다.
- **잠꼬대 녹음 3일 보관**: 오늘·어제·그제 클립을 보관하고 그 이전 폴더만 정리합니다. 웹 목록에 날짜가 표시되고, 전체 삭제는 보관 중인 모든 날짜가 대상입니다. 클립 저장 최소 소리 길이를 1.0초에서 0.5초로 완화했습니다.
- **자동 기상·아침 브리핑**: 아침 기상 창을 06:00~12:00으로 정리하고, 지정 시각(기본 08:00, 웹에서 06:00~11:00 설정 가능)이 되면 움직임이 적어도 수면을 마감하고 기상 처리합니다. 아침 움직임 기상 기준은 누적 3분에서 45초로, 브리핑 폴백은 점수 22점 1초 유지로 완화했고, 지정 시각 이후에는 오늘 브리핑이 준비되면 재생합니다. 재생/스킵 사유를 SD 로그에 남깁니다.
- 기존 기능(시계·자동회전·SD·배터리·Wi-Fi·OTA·NVS 설정 호환)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.19

## 수면 중 스윕 시계 25fps 유지

- 취침(수면) 중 1fps 절전으로 시계 바늘이 끊겨 보이던 것을 고쳐, 수면 중에도 25fps 오토매틱 스윕을 유지합니다. (`main/analog_clock.c`)
- 알림 팝업 중에는 기존대로 1fps 절전을 유지합니다.
- 기존 기능(수면 판정·기상·브리핑·SD·잠꼬대·배터리·Wi-Fi·OTA·NVS)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.18

## 수면 진입 자정 이월 버그 수정

- 낮에 시작된 조용 타이머가 자정까지 넘어가 자정에 바로 수면으로 들어가던 문제(수면 23시간 30분으로 찍히고 아침 브리핑이 안 울리던 현상)를 고쳤습니다. 밤이 아니면 조용 타이머를 리셋해, 자정 이후 15분 조용해야 수면으로 들어갑니다.
- 마감 분석 팝업 날짜 표시에서 월·일 범위를 검증해, 형식이 깨진 날짜면 "마감 분석"으로 표시합니다.
- 기존 기능(시계·자동회전·SD·잠꼬대·배터리·Wi-Fi·OTA·NVS)은 건드리지 않았습니다.

# 고니봇 펌웨어 v2.0.17

## 아침 브리핑 즉시 재조회

- 아침 움직임 폴백 조건을 채웠는데 오늘 브리핑이 아직 없으면, 5분 폴링을 기다리지 않고 즉시 재조회를 요청합니다(60초 간격, 대기 없이 요청만).
- 어제 브리핑을 오늘 것처럼 읽지는 않습니다. 오늘 브리핑이 도착하면 다음 움직임에서 자동 낭독합니다.
- 기존 기능(시계·자동회전·SD·잠꼬대·배터리·수면·Wi-Fi·OTA·NVS)은 건드리지 않았습니다.

## 고니봇 v2.0.16 — 자정 넘김 마감 분석 재생

- **[마감 분석 듣기] 자정 넘김 허용 (`main/web_server.c` · `main/brief_player.h/.c`)**: 기존에는 `closing_date == 오늘(KST)`일 때만 재생해 자정(00:00)이 넘으면 전날 밤 마감 분석을 막았습니다. 이제 날짜와 무관하게 가장 최근 `closing_audio_url` WAV를 재생합니다.
  - 팝업 제목: 오늘이면 "오늘 마감 분석", 다른 날짜면 "M월 D일 마감 분석"으로 해당 날짜를 표시합니다.
  - 음성이 아예 없을 때만 "마감 분석 음성이 아직 없어요." 안내를 띄웁니다.
  - 귀가 환영(`welcome_*`)과 마감 분석(`closing_*`) 분리는 그대로 유지합니다. 매출 금액·분석은 버튼 전용 경로에만 있습니다.
- **그대로 유지**: 시계·자동 회전·SD·잠꼬대 녹음·배터리 %·수면 감지·Wi-Fi·OTA·NVS 설정 호환 등 기존 기능은 건드리지 않았습니다.

## 고니봇 v2.0.15 — [마감 분석 듣기] 전용 버튼·즉시 Gist 재조회 · 출근 후 빈 방 침입 ntfy 알림 · 아침 움직임 브리핑 폴백 · s_empty 수정 확인

- **① `[마감 분석 듣기]` 전용 버튼 + 즉시 Gist 재조회 (귀가 환영과 보안 분리) (`main/status_client.h/.c` · `main/brief_player.h/.c` · `main/web_server.c` · `main/web/index.html`)**
  - `status_client`: `closing_date`("YYYY-MM-DD") · `closing_text`(UTF-8, 최대 1,280B, `STATUS_CLOSING_TEXT_MAX`) · `closing_audio_url`(http/https) 선택 필드 추가 — 없으면 빈 문자열로 안전 처리. `BODY_MAX` 8192 → **16384** 로 확장해 `briefing_text` + `welcome_text` + `closing_text` 동시 수용(PSRAM 요청 버퍼 `s_fbuf`).
  - `status_client_refresh_now(timeout_ms)` (v2.0.15, 반환 `bool`): 5분 폴링을 기다리지 않고 즉시 Gist 재조회. 요청 번호(`s_refresh_req`)를 올려 status 태스크를 깨우고, fetch 시작 시 번호를 `s_fetch_req` 에 담아 성공/실패로 끝나면 `s_refresh_done` 을 올린다. 이미 fetch 중이던 동작은 요청 전 번호라 완료 조건을 못 채우고, 대기 중인 notify 때문에 끝난 직후 한 번 더 새로 받는다(항상 요청 시점 이후 데이터). 호출자(httpd)는 큰 버퍼·뮤텍스 없이 50ms 씩 최대 `timeout_ms` 만 대기.
  - `brief_player_play_closing(url, text)`: 팝업 제목 **`"오늘 마감 분석"`** + `closing_audio_url` WAV 1회 재생(딩동 없음 · PSRAM 2.5MB 버퍼 재생 후 `heap_caps_free`). 오늘자 `closing_audio_url` 이 비면 팝업 **`"오늘 마감 분석 음성이 아직 없어요."`** 안내 후 `false`. 오디오 태스크 우선순위 딩동 > 알림 > 귀가 환영 > **마감 분석** > 아침 브리핑 · 귀가 환영(`welcome_*`)과 완전히 분리된 경로(`CLOSING` SD 로그).
  - `POST /api/closing/play`: `status_client_refresh_now(STATUS_CLOSING_REFRESH_WAIT_MS 9000)` 으로 즉시 갱신한 뒤 오늘(KST) `closing_date == today && closing_audio_url` 이면 `brief_player_play_closing()` 재생 시작, 아니면 팝업 안내. JSON `{ok, ready, date, refreshed, today}` 반환(스냅샷은 PSRAM 할당 — httpd 스택 8192 보호).
  - 웹 UI: 아침 브리핑 카드의 `[지금 브리핑 듣기] [귀가 안내 듣기] [재생 중지]` 아래에 **`[마감 분석 듣기]`** 버튼(`#btnClosing`)을 별도 줄로 추가 — 설명 `"누르면 Gist 즉시 갱신 후 오늘 마감 분석 음성을 재생합니다. (귀가 안내와 분리 · 금액 포함)"`. 누르는 동안 `Gist 확인 중…` 으로 비활성화 후 결과 토스트.
- **② 출근 후 빈 방 침입 알림 — `ntfy` 폰 푸시 (`main/away_alert.h/.c` 신규 · `main/csi_motion.c` · `main/web_server.c` · `main/web/index.html` · `main/app_config.h` · `main/main.c`)**
  - **알림 전용 토픽 분리**: 명령 수신 토픽(`ntfy_topic`, 현재 `gonibot-hp49c8dsxmdw`)으로는 절대 보내지 않는다. `ntfy_topic` 에서 자동 파생(`gonibot-<suffix>` → **`gonibot-alert-<suffix>`**, 그 밖의 이름은 `<base>-alert`) — 현재 기준 **`gonibot-alert-hp49c8dsxmdw`**. 결과가 `ntfy_topic` 과 같으면 발송하지 않는다(자기 알림 루프 방지). 웹에서 직접 지정·저장 가능(NVS `alert_topic`, 비우면 자동 파생 · 명령 토픽과 같은 값은 거부).
  - **감시 조건**: NVS `away_mode`(u8, 기본 `AUTO`) — `auto`(08:30~19:59 KST, `away_start` 510 · `away_end` 1199 분, 자정 넘김 지원) / `on`(항상) / `off`(끄기). `away_cool` 쿨다운 초 기본 **600**(10분, 60~3600). 키가 없으면 기본값 사용(NVS 마이그레이션 안전 · `nvs_erase_all` 없음).
  - **오탐 방어**: 깨어 있을 때 200ms 틱마다 `away_alert_tick()` — 30분(`AWAY_ALERT_EMPTY_MIN`) 무움직임이면 빈 방 확정 → 빈 방에서 **확실한 움직임** `score >= 45`(`AWAY_ALERT_SCORE`) 또는 `active` 연속 3틱(`AWAY_ALERT_STREAK_TICKS` ≈ 0.6초)일 때만 발송 후보. 약한 움직임(20~44)만 15초(`AWAY_ALERT_CANDIDATE_TIMEOUT_S`) 이어지면 발송 없이 빈 방 해제, 후보 중 5초 조용하면 후보만 취소. 순수 함수 `away_alert_step` · `away_alert_minute_in_window` · `away_alert_eligible_pure` · `away_alert_derive_topic` (`/* ==== AWAY_ALERT_PURE_BEGIN ==== */` ~ `END`).
  - **발송**: 전용 FreeRTOS 태스크 `away`(PSRAM 스택 10240, 실패 시 내부 SRAM · HTTPS·SD 로그만, NVS 쓰기 없음 — csi/httpd/타이머 스택에서 HTTPS 호출 없음)가 **`POST https://ntfy.sh/` JSON publish** — 본문 UTF-8: `{"topic":"gonibot-alert-…","title":"고니봇 방 움직임 감지","message":"HH:MM 빈 방에서 움직임이 감지됐습니다 (점수 N)","priority":4,"tags":["rotating_light"]}`. `sd_log("ALERT", …)` 에 성공/실패·HTTP 코드 기록. 테스트 메시지(`POST /api/alert/test`)는 시간대·쿨다운 무시.
  - 웹 UI `외출 침입 알림` 카드: 모드 `자동` / `항상 ON` / `OFF` 버튼 · 자동 감시 시간대 입력(`type=time`) · 알림 전용 ntfy 토픽 표시/복사/직접 저장/자동 파생 복귀 · `테스트 알림 보내기` · 실시간 상태(감시 중/시간 외/빈 방/OFF · 마지막 발송 결과). `/api/state` 에 `away` 객체, `/api/cfg` 에 `away_mode` · `away_start_min` · `away_end_min` · `away_cooldown_sec` · `alert_topic`.
- **③ 수면 판정 없이도 아침 움직임에 브리핑 1회 자동 재생 (폴백) (`main/csi_motion.c` · `main/app_config.h`)**
  - 기존 `수면 → 기상` 판정 브리핑(`finalize_report_at_wake → brief_player_wake_briefing`)은 그대로 두고, KST **06:00~11:59**(`BRIEF_FALLBACK_START_HOUR 6` ~ `BRIEF_FALLBACK_END_HOUR 12`, `h >= 6 && h < 12`)에서 그날 아침 브리핑이 아직 재생되지 않았고(`brief_player_brief_played_today()` false + `briefing_date == today` && `briefing_audio_url` 존재) 움직임이 **`score >= 45` 2틱 연속** 또는 **`active` 3틱 연속**이면 `brief_player_wake_briefing()` 을 1회 호출(`s_bf_day` 로 당일 중복 방지). **00:00~05:59 수면 시간대에는 절대 재생하지 않는다.** 수면 진입·기상·수동 기상·부팅 초기화에서 카운터·빈 방 상태(`away_alert_reset`) 초기화.
- **④ `csi_motion.c` `s_empty` 조기 해제 버그 확인**: v2.0.13 `csi_welcome_step()` 이 빈 방 해제와 20~44 후보 창(60초)을 분리해 이미 수정되어 있고 v2.0.14 에 그대로 들어 있음을 확인 — **추가 수정 없음**(임의로 민감도 저장값 건드리지 않음 · 웹 슬라이더 `55` 권장 안내).
- **검증**: `check.sh` 22소스(away_alert.c 추가) 경고 0 · `v215_test.py` 신규 — `AWAY_ALERT_PURE` C 단위 시뮬레이션(빈 방 30분 확정 · score 45 단발/active 3틱 발송 · 약한 움직임 15초 무발송 해제 · 5초 조용 후보 취소 · 10분 쿨다운 재발송 금지 · 모드 auto/on/off 시간 경계 08:29/08:30/19:59/20:00 · 자정 넘김 · 토픽 파생/자기 토픽 금지) · `status_client` closing_* 파싱·BODY_MAX 16384·refresh_now 계약 · `POST /api/closing/play`·`/api/alert/test` 라우팅 · 핸들러 33개(≤ `max_uri_handlers` 40) · `brief_player_play_closing` 경로 · 아침 폴백 윈도우/중복 방지 정적 계약 · gzip `-9 -n` 바이트 일치 · esprima · v2.0.14 회귀 경로(csi_quiet_step·csi_timeline_step·send_file_stream hdr·clock_hud 샴페인 골드) 유지 확인 — 구버전 시험(v211~v214)은 의도적으로 바뀐 VERSION·BODY_MAX(16384)·핸들러 수(33/40) 단언만 차이 · 상표 이미지 0 · 비밀값 0.
- **그대로 유지**: v2.0.2~v2.0.14 기능(아날로그 36mm 스윕 시계 · 배터리 샴페인 골드·번개 · SD 별 · 수면 진입 1틱 리셋 수정 · 타임라인 1초 창 최댓값 · `csi_welcome_step` 귀가 환영 · 자동 수면 00:00~05:59 · 아침 기상 30초 멈춤 · 잠꼬대 녹음·파형 플레이어·전체 연속 듣기 · 수면 해제 버튼 · 무드등 제거 · `.log` Content-Disposition · 핸들러 33개 ≤ 40 · `nvs_erase_all` 없음 · Wi-Fi 비밀값·상표 이미지 커밋 없음).

## 고니봇 v2.0.14 — 수면 진입 1틱 리셋 버그 수정 · 24시간 타임라인 1초 창 최댓값 · .log 다운로드 Content-Disposition 수정

- **수면 진입 1틱 리셋 버그 수정 (`main/csi_motion.c` · `main/app_config.h`)**: `2026-12-28 00:00~05:32` 실기 로그에서 `70점+` 피크가 0회였는데도 `[SLEEP] sleep_at` 이 0회였습니다. `if (score < SLEEP_QUIET_SCORE /* 12 */)` 가 0.2초짜리 단 1틱만 `score >= 12` 로 튀어도 `s_quiet_since = 0` 으로 15분 타이머를 통째로 리셋해 실환경(특히 `sens=82`)에서 수면 진입이 영구 실패하던 문제입니다. 판정을 순수 함수 **`csi_quiet_step()`**(`/* ==== SLEEP_QUIET_PURE_BEGIN ==== */` ~ `END`)으로 분리했습니다.
  - 조용함(`score < 12`)이면 `quiet_since` 를 시작/유지하고, 문턱 이상이 들어와도 바로 리셋하지 않고 `spike_since` 를 기록해 **연속 `SLEEP_QUIET_GRACE_S`(10초) 이상** 이어질 때만 리셋합니다. 단, 진짜 큰 움직임 `score >= CSI_PEAK_BOOST_SCORE(70)` 이 **`SLEEP_QUIET_BIG_RESET_S`(3초) 이상 연속**이면 즉시 리셋합니다.
  - 10초 이내의 0.2초~수 초짜리 전파 튐/뒤척임은 무시하고 `quiet_since` 를 유지해 `00:00~05:59 KST` 동안 `quiet_since` 로부터 `SLEEP_QUIET_MIN`(15분)이 지나면 `enter_sleep(now, quiet_since)` 가 정상 발동합니다. 깨어서 연속으로 움직이면(10초 이상 `>= 12` 또는 3초 이상 `>= 70`) 확실히 리셋되어 오탐 수면 진입을 막습니다.
  - 상태를 **`csi_quiet_state_t`**(quiet_since · spike_since · big_since)로 묶어 `s_quiet_since` 낱개 변수를 대체했고, 수면 진입(`enter_sleep`) · 기상 · 수동 기상(`csi_motion_wake_manual`) · 부팅(`csi_motion_init`)의 초기화를 모두 **`csi_quiet_reset()`** 으로 통일했습니다. 빈 방 감지 `csi_welcome_step`(v2.0.13)은 기존 기준 유지입니다.
- **24시간 움직임 타임라인 평균 뭉개짐 수정 (`main/csi_motion.c` · `main/app_config.h`)**: 5분(1,500틱) 단순 평균 `slot_sum / slot_cnt` 을 저장해 짧은 `75점` 피크가 `0.25 → 0` 으로 뭉개져 밤새 `00:00~05:38` 그래프가 `2px` 바닥선으로 완전히 평평했습니다. 5분 슬롯마다 **1초(5틱, `CSI_TL_WIN_TICKS`) 창 평균의 최댓값**을 저장하도록 바꿨습니다(`csi_timeline_step` · `csi_timeline_reset` · `csi_timeline_live` · `csi_timeline_t` · `/* ==== TIMELINE_PURE_BEGIN ==== */`). 0.2초짜리 단발 전파 튐 1개는 5틱 평균으로 완화(`75 → 15`)되지만, 실제 1초 이상 움직임은 `75` 로 제 높이를 유지합니다. `csi_motion_timeline()` 도 진행 중인 현재 슬롯의 최댓값과 현재 1초 창 평균을 반영해 반환합니다.
- **`.log` 다운로드 `Content-Disposition` 스택 댕글링 포인터 수정 (`main/web_server.c`)**: `send_file_stream()` 의 `if` 블록 안 `char hdr[128]` 지역 버퍼를 `httpd_resp_set_hdr(req, "Content-Disposition", hdr)` 에 넘겼는데, ESP-IDF `httpd_resp_set_hdr()` 는 문자열을 복사하지 않고 포인터만 보관하므로 블록이 끝난 뒤 `char buf[1024]` 가 같은 스택을 덮어써 크롬이 `attachment` 헤더를 받지 못하고 로그 텍스트를 화면에 그대로 열었습니다. `char hdr[128] = {0};` 을 `send_file_stream()` 함수 최상단 스코프로 올려 `while` 루프와 최종 `httpd_resp_send_chunk(req, NULL, 0)` 까지 유효하게 유지했습니다. 같은 파일 `httpd_resp_set_hdr()` 호출 13곳을 전수 검사해 나머지 12곳은 문자열 리터럴 또는 함수 스코프 `etag` 뿐임을 확인했습니다(추가 수정 없음).
- **배터리 아이콘 충전·USB 연결 색상 샴페인 골드 통일 (`main/clock_hud.c/.h`)**: `v2.0.11` 에서 `charging` / `vbus` 일 때 배터리 테두리·번개가 초록색(`#30D158`, `CLOCK_HUD_BAT_CHG_*`)으로 바뀌어 나머지 샴페인 골드(`#D4AE5F`) 다이얼·아이콘 사이에서 배터리만 튀어 보이던 것을 고쳤습니다. `clock_hud_draw_battery_state()` 는 충전 중(`charging`)에도, USB 전원 연결(`vbus && !charging`)에도 초록색 대신 잔량 색(평소 샴페인 골드 `#D4AE5F` / 20% 이하 빨강 `#FF453A` / 값 없음 회색 `#666666`)을 그대로 유지합니다. `charging == true` 일 때는 작은 번개(⚡)만 같은 색(`cr, cg, cb`)으로 표시하고 잔량 막대는 옅게(`fl_a = 0.42f`) 그리는 처리는 그대로입니다. `vbus && !charging` 은 녹색 테두리 없이 잔량 색 테두리 그대로이며, `analog_clock.c` 의 배터리 `%` 라벨 색(골드/빨강/회색)도 그대로입니다. `CLOCK_HUD_BAT_CHG_*` 상수는 호환용으로 정의만 남깁니다.
- **검증**: `check.sh` 21소스 경고 0 · 신규 **`v214_test.py`**(C 단위 시뮬레이션 — 실환경 `sens=82` 5분마다 1~2초 `score=18`/1틱 `75` 튐에도 15분 경과 시 수면 발동 · 15초 연속 `score=20` 리셋 · 3초 이상 `score=75` 즉시 리셋 · 시간 외 23:00~23:59 미진입 · 경계 `12점`/`9초`/`10초` · 타임라인 5분 중 1초 `75` → `75` 저장 · 1틱 `75`+4틱 `0` → `15` 저장 · 진행 중 슬롯 반영 · `hdr` 함수 스코프 정적 계약 · `httpd_resp_set_hdr` 댕글링 0건 · `clock_hud_draw_battery_state` 충전(`charging=true, vbus=true`)·USB 연결(`charging=false, vbus=true`) 초록색 `#30D158` 픽셀 0개 + 샴페인 골드 `#D4AE5F`·번개 렌더) · `v202`~`v213` 회귀 통과 · 핸들러 31개(≤32) 유지.
- **그대로 유지**: v2.0.2~v2.0.13 기능(아날로그 36mm 스윕 시계 · 배터리 ⚡(색상은 v2.0.14 샴페인 골드 통일) · SD 별 · 귀가 환영 후보 창 60초·연속 active 15초·1틱 노이즈 방어 · 자동 수면 00:00~05:59 · 아침 기상 30초 멈춤 · 잠꼬대 녹음·파형 플레이어·전체 연속 듣기 · 수면 해제 버튼 · 무드등 제거 · 핸들러 31개 ≤ 32 · `nvs_erase_all` 없음 · Wi-Fi 비밀값·상표 이미지 커밋 없음).

## 고니봇 v2.0.13 — 귀가 환영 s_empty 조기 해제 버그 수정 · 빈 방 후보 창(60초) · 연속 active 15초 · 1틱 노이즈 방어

- **귀가 환영 조기 해제 버그 수정 (`main/csi_motion.c` · `main/app_config.h`)**: 빈 방(`s_empty = true`)에서 현관문을 열고 들어올 때 모션 점수가 **`20~44`** 구간을 먼저 지나가면 `score >= HOME_WELCOME_SCORE(45)` 조건을 못 채운 채 다음 줄 `s_empty = false` 가 먼저 실행돼 **빈 방 상태가 풀리고 귀가 환영이 영영 울리지 않던** 문제를 고쳤습니다. 빈 방 해제와 `s_last_motion` 갱신을 분리한 순수 함수 **`csi_welcome_step()`**(`/* ==== WELCOME_EMPTY_PURE_BEGIN ==== */` ~ `END`)으로 판정합니다.
  - 빈 방 + 환영 가능(`V2OPT_HOME` ON · 20:00~23:59 KST · 쿨다운 아님) 상태에서 점수가 **20~44 후보**로 먼저 오면 `s_empty` 를 유지한 채 **후보 창 `HOME_WELCOME_WINDOW_S` 60초**를 엽니다. 창 안에 **`score >= 45`(`HOME_WELCOME_SCORE`)** 가 오면 그 순간 발동, 20~44 라도 **`active` 가 `HOME_WELCOME_ACTIVE_S` 15초 이상 연속**이면 살살 들어와도 귀가로 보고 발동합니다. 창이 60초를 넘기면 환영 없이 해제합니다.
  - **1틱 노이즈 방어**: 빈 방에서 `score = 22` 가 한 틱 스치고 가라앉으면 `HOME_WELCOME_CANCEL_S` 5초 조용한 뒤 후보만 취소 — `s_empty` 와 `s_last_motion` 은 그대로 두어 몇 분 뒤 진짜 귀가(`score = 60`)에도 정상 발동합니다.
  - 옵션 OFF · 환영 시간 외 · 쿨다운 중에는 기존처럼 **발동 없이 즉시 해제**(19:55 에 움직임이 있어도 20:00 에 갑자기 울리지 않음). 기상 · 수면 해제 · 부팅 초기화는 **`csi_welcome_reset()`** 으로 빈 방·후보를 정리합니다.
  - 상태를 `csi_home_state_t`(empty · last_motion · candidate_since · last_seen · active_since · cooldown_until)로 묶어 `s_empty` · `s_last_motion` · `s_welcome_cooldown_until` 낱개 변수를 대체했습니다. 상수는 `HOME_WELCOME_WINDOW_S 60` · `HOME_WELCOME_ACTIVE_S 15` · `HOME_WELCOME_CANCEL_S 5`.
- **검증**: `check.sh` 21소스 경고 0 · 신규 **`v213_test.py`**(`csi_welcome_step` C 단위 시뮬레이션 — 시나리오 A 점진적 귀가 5→22→31→42→55 · B 살살 들어온 귀가(연속 active 15초 발동 / 45 미달 지속 시 60초 만료 해제) · C 귀가 시간 외 19:55 · D 옵션 OFF·쿨다운 중·창 만료 · E 1틱 노이즈 후 정상 귀가 · F 발동 후 10분 쿨다운 재발동 금지 · 시나리오 G 자동 수면 `&&` 검사·아침 기상 30초 멈춤·잠꼬대 `%2F` 디코딩·6초 마감·1.0초 필터 회귀 · 정적 계약 · esprima · gzip 일치) · `v202`~`v212` 회귀 통과 · 핸들러 31개(≤32) 유지.
- **그대로 유지**: v2.0.2~v2.0.12 기능(아날로그 36mm 스윕 시계 · 배터리 충전 초록+⚡ · SD 별 · 귀가 환영 20~23:59 · 자동 수면 00~05:59 · 아침 기상 30초 멈춤 · 잠꼬대 녹음·파형 플레이어·전체 연속 듣기 · 수면 해제 버튼 · 무드등 제거 · 핸들러 31개 ≤ 32 · `nvs_erase_all` 없음 · Wi-Fi 비밀값·상표 이미지 커밋 없음).

## 고니봇 v2.0.12 — 잠꼬대 재생 %2F 수정 · 이어 녹음 6초 마감 · 단발 잡음 폐기 · 전체 연속 듣기

- **잠꼬대 클립 재생 `%2F` 버그 수정 (`main/sleep_rec.c/.h` · `main/web_server.c` · `main/web/index.html`)**: `fetch('/api/sleep_rec/file?f=' + encodeURIComponent(c.path))` 가 `/` 를 `%2F` 로 보내는데 서버 `query_str()`(`httpd_query_key_value`)가 이를 `/` 로 디코딩하지 않아 `sleep_rec_rel_path_ok()` 가 실패하고 `send_err(req, "bad path")` 가 **HTTP 200 OK JSON** 으로 돌아오던 문제를 고쳤습니다.
  - 서버: 순수 함수 **`sleep_rec_decode_rel()`** 이 쿼리 `f` 값의 **`%2F`/`%2f` 만 `/` 로 제자리 디코딩**하고 그 밖의 `%XX`(`%2e`·`%25`·`%5c` 등)는 거부합니다. 그 뒤 기존 `sleep_rec_rel_path_ok()`(21자 엄격 검사)로 `..`·이중 슬래시·경로 탈출을 계속 차단합니다. `api_sleep_rec_file_get()` 실패 응답은 본문 JSON 계약(`{"ok":false,"error":"..."}`)을 유지하면서 HTTP **`400 Bad Request`**(bad path) · **`404 Not Found`**(file not found) · **`503 Service Unavailable`**(sd not ready) 상태 코드를 함께 보냅니다. 핸들러 **31개** 유지.
  - 웹: `recClipUrl()` 이 경로의 `/` 는 그대로 두고 조각만 `encodeURIComponent` 합니다. 응답의 `Content-Type` 이 `audio/wav` 가 아니거나(JSON 포함) 첫 12바이트의 **`RIFF....WAVE`** 헤더가 아니면 파형·`<audio>` 로 넘기지 않고 **`recRespError()`** 가 JSON `error` 필드를 파싱한 실제 오류 문구를 **제목(`시각 · 오류: ...`)과 토스트**에 표시합니다.
- **이어 녹음 대기시간 연장 2초 → 6초 (`main/app_config.h`)**: `SLEEP_REC_POST_SEC` 를 `2` → **`6`** 으로 바꿔 `07:55:10~18` 처럼 잠깐 끊긴 연속 잠꼬대를 한 클립으로 병합합니다. `SLEEP_REC_MAX_SEC` 60초 · `SLEEP_REC_PREROLL_SEC` 2초는 그대로입니다.
- **단발 잡음 자동 폐기 — 최소 말소리 필터 강화 (`main/sleep_rec.c/.h` · `main/app_config.h`)**: **`SLEEP_REC_MIN_LOUD_CHUNKS 50`**(20ms × 50 = **1.0초**) 추가. 클립이 시작된 뒤 문턱 이상(`loud`) 조각 누적 카운터 **`s_clip_loud_chunks`** 가 50조각 이상이고 전체 길이가 `MIN_FRAMES` 이상일 때만 저장하고, 미만이면 `finish_clip()` 이 파일을 `remove()` 하고 로그에 **`짧은 잡음 버림`** 을 남깁니다(경계값 **49조각 버림 / 50조각 저장**). 판단은 순수 함수 **`sleep_rec_keep_clip(frames, min_frames, loud_chunks, min_loud_chunks)`** 로 분리했습니다. 기존 시작 조건(마이크 연 직후 0.5초 = 25조각 폐기 + 0.2초 = 10조각 연속 감지)은 그대로입니다.
- **`전체 연속 듣기` 버튼 추가 (`main/web/index.html`)**: 잠꼬대 녹음 카드 버튼 줄에 **`전체 연속 듣기`** 버튼(`#recPlayAll`)을 추가했고 재생 중엔 **`연속 재생 중지`** 로 바뀝니다. 클립이 없으면 토스트 안내, 현재 선택된 클립부터(선택 없으면 0번) 시간순으로 재생하고 한 클립이 끝나면 `<audio>` **`ended` 이벤트와 Web Audio 폴백 `onended` 둘 다**에서 `recAllNext()` 로 다음 클립을 자동 로드·재생합니다. 마지막 클립이 끝나면 연속 모드를 종료하고 버튼·아이콘(`▶`)을 원래대로 복구합니다. 수동 **`연속 재생 중지`**, `recStopSel()`, 개별 삭제, 전체 삭제, 일시정지 버튼을 누르면 `recAllExit()`/`recAllStop()` 으로 깔끔하게 중지됩니다.
- **검증**: `check.sh` 21소스 경고 0 · 신규 **`v212_test.py`**(C 단위 시험 — `%2F`/`%2f` 디코딩과 경로 탈출 차단, `SLEEP_REC_POST_SEC == 6`, `SLEEP_REC_MIN_LOUD_CHUNKS == 50` 경계 49 버림/50 저장, RIFF 헤더·JSON 오류 판별 · 연속 듣기 JS 상태/esprima · `gzip -9 -n` 일치 · 상표/비밀값 0 · 핸들러 31개) · `v202`~`v211` 회귀 통과.
- **그대로 유지**: v2.0.2~v2.0.11 기능(아날로그 36mm 스윕 시계 · 배터리 충전 초록+⚡ · SD 별 · 귀가 환영 20~23:59 · 자동 수면 00~05:59 · 아침 기상 30초 멈춤 허용 · 수면 중 터치 10초 부스트 · `수면 해제` 버튼 · 무드등 제거 · 핸들러 31개 ≤ 32 · `nvs_erase_all` 없음 · Wi-Fi 비밀값·상표 이미지 커밋 없음).

## 고니봇 v2.0.11 — 잠꼬대 오감지 차단 · 수면 해제 버튼 · 귀가 환영 20~23시 · 자동 수면 00~05시 · 수면 중 밝기 부스트 · 충전 표시 · 무드등 제거

- **잠꼬대 녹음 오감지 차단 (`main/sleep_rec.c` · `main/app_config.h`)**: `ES7210` 마이크를 연 직후 **0.5초(25조각, `SLEEP_REC_DISCARD_CHUNKS 25`)** 팝 노이즈 프레임은 링버퍼에도 넣지 않고 폐기하고, 문턱 이상이 **0.2초(10조각, `SLEEP_REC_LOUD_CHUNKS 10`)** 연속으로 들어왔을 때만 `START`(`sleep_rec_loud_sustained`·`sleep_rec_discard_chunk`). 최대 60초·앞 2초 프리롤·뒤 2초 마감·1초 미만 삭제·하루치 보관·반이중 오디오 버스 게이트는 그대로.
- **잠꼬대 파형 스파이크 보정 (`main/web/index.html`)**: `recComputePeaks()`가 순간 최댓값 1개에 맞춰 납작해지지 않도록 **상위 97% 퍼센타일**(바닥값 `0.004`) 기준으로 정규화하고 결과를 `1.0`으로 clamp.
- **잠꼬대 클립 재생 오류 개선 (`main/web/index.html`)**: `recAudio.play()` 실패 시 실제 오류(`e.name`/`e.message`)를 토스트로 표시. 이미 받아 둔 `ArrayBuffer`가 있으면 **Web Audio API(`AudioContext.decodeAudioData`)** 폴백 재생 — 일시정지·5초 전후 이동·파형 시크·타임코드 호환, `recWaReset()`으로 클립 전환 충돌 방지.
- **수동 수면 해제(기상 처리) (`main/csi_motion.c/.h` · `main/web_server.c` · `main/web/index.html`)**: `모션 · 수면` 탭 수면 카드에 **`수면 해제 (기상 처리)`** 버튼. 기존 `POST /api/cfg` 에 `{"action":"wake"}` 로 통합(핸들러 **31개** 유지) → `csi_motion_wake_manual()`이 수면 중(`s_state == 1`)이면 즉시 `finalize_report_at_wake()`(CSV 저장·밝기 복귀·잠꼬대 녹음 정지), 아니면 안전하게 무시(응답 `woke`·`sleeping`).
- **수면 CSV 빈 상태 안내 (`main/web/index.html`)**: 기상 저장 전 `/api/sleep/csv` 가 `{"ok":false,"error":"no sleep csv"}` 일 때 raw JSON 대신 **`아직 기상 저장 전`** 안내 토스트.
- **귀가 환영 20:00~23:59 · 자동 수면 진입 00:00~05:59 (`main/app_config.h` · `main/csi_motion.c`)**: 귀가 환영은 `HOME_WELCOME_START_HOUR 20` ~ `HOME_WELCOME_END_HOUR 24`, 자동 수면은 `SLEEP_START_HOUR 0` · `SLEEP_START_END_HOUR 6` + **`csi_is_night_hour()`가 `(h >= SLEEP_START_HOUR && h < SLEEP_START_END_HOUR)` 로 정확히 검사**(`||` 24시간 버그 금지 — 0~23시 전 시간 단위 시험). 20~23시 저녁 외출 중에는 수면 모드로 빠지지 않는다.
- **귀가 환영 미마감 폴백 개선 (`main/csi_motion.c`)**: 오늘자 `welcome_date` 가 없으면 매출 마감 문구 대신 **`다녀오셨어요! 오늘도 고생 많으셨습니다.`** + 캐시된 현재 날씨/온도(`weather_get` — 네트워크 요청 없음, `지금 공릉동 N도 · 맑음`) + 딩동.
- **아침 기상 판정 짧은 멈춤 허용 (`main/csi_motion.c`)**: `csi_wake_run_step()` — `active == false` 여도 **30초 이하(`WAKE_PAUSE_MAX_S 30`)** 짧은 멈춤은 리셋하지 않고 누적 활성 움직임을 이어 세어 `WAKE_MOTION_MIN`(3분=180초) 도달 시 기상 처리, 30초 넘게 조용하면 리셋(그 전 누적 2분 이상은 중간 각성).
- **아침 조작 밝기 연동 · 자다 깨서 볼 때 밝기 부스트 (`main/ui.c/.h` · `main/csi_motion.c` · `main/main.c`)**: 수면 중이거나 아침(`04:00~13:00`, `csi_motion_morning_hours()`)에 **화면 터치 또는 옆 버튼(`+`/`-`/`PWR`)** 입력이 들어오면 `ui_touch_boost()`가 **10초(`TOUCH_BOOST_MS 10000`)** 동안 **기본 밝기(최소 `70%`, `BRIGHT_TOUCH_BOOST_MIN 70`)**로 즉시 부스트 후 수면 밝기로 복귀. 재생 중이면 기존 중단 동작과 공존. **`수면 중 밝기 (최저)` 슬라이더·`ui.c` clamp `1~20%` → `1~100%`**(기본값 `5%` 유지).
- **`status_client` `BODY_MAX` 확장 (`main/status_client.c`)**: `4096` → **`8192`** (`s_fbuf` PSRAM 할당, 실패 시 내부 폴백).
- **충전선 연결 표시 (`main/ui.c/.h` · `main/analog_clock.c` · `main/clock_hud.c/.h`)**: `ui_battery_charging()`·`ui_battery_vbus()` 캐시 getter(추가 I2C 없음) → 아날로그 HUD 우상단 배터리가 `charging` → **초록 `#30D158` + 작은 번개(⚡)**, `vbus && !charging` → **초록 테두리**(잔량 막대는 잔량 색), `clock_hud_draw_battery_state()`. 충전선이 새로 연결되는 순간(`!prev_vbus && vbus`) **`충전 연결`** 짧은 팝업(`CHARGING_POPUP_MS 3000`) — 수면 중에는 소리 없이 조용히.
- **`야간 화장실 케어 무드등` 제거 (`main/app_config.h` · `main/csi_motion.c` · `main/web/index.html`)**: `V2OPT_DEFAULT` 에서 `V2OPT_MOOD` 제외, `csi_motion.c` 는 기존 NVS bit0 가 켜져 있어도 무드등을 켜지 않고(`get_opts().mood=false`, `set_opt` 무시) 웹에서 스위치 행을 제거(API JSON `mood` 필드는 호환용으로 유지).
- **검증**: `check.sh` 21소스 경고 0 · 신규 `v211_test.py`(C 단위 시험 — 0~23시 night/welcome 경계 · 연속 0.2초 감지 & 초기 25조각 폐기 · 30초 멈춤 허용 기상 누적 · `BODY_MAX == 8192` · `sleep_bright` 1~100% clamp · 충전 HUD 렌더) · v202~v210 회귀 · 핸들러 31개(≤32) · esprima · gzip 일치 · 상표 이미지 0.

## 고니봇 v2.0.10 — 우상단 배터리 아이콘(+%) · SD 표시는 아래 작은 별(★)

- **사용자 확정 (2026-12-26 10:49)**: 시안 `bat_top_sd_star_v2.png`("sd는 그냥 별표시로 바꾸고 배터리랑 위아래 바꿔")를 확인하고 **"빌드해"**로 승인. v2.0.9의 우상단 `SD` 카드 아이콘 자리를 **배터리 아이콘 + `%`**로 바꾸고, SD 표시는 그 아래 **작은 5각 별(★)**로 내렸습니다. 나머지 기능(36mm 스윕 시계·날짜창 `(330, 226)`·양옆 18K 금색 움직임 선·좌상 Wi-Fi·좌하 온도·우하 날씨 그림·자동 회전·잠꼬대 녹음·파형 플레이어·부팅 딩동·귀가 환영·Wi-Fi 안정화)은 **v2.0.9 그대로**입니다.
- **배터리 아이콘 (`clock_hud.c` 순수 C · `clock_hud_draw_battery`)**: 가로형 둥근 사각 윤곽선(2px 획 · `397..421 × 39.5..53.5`, 반지름 2.5) + 오른쪽 양극 돌기(`422.5..426.5 × 43..50`) + 잔량 비율 막대(안쪽 `399.5..419.5 × 41.5..51.5` 가로 20px · `fill_w = inner_w×percent/100` 반올림, 1% 이상은 최소 1px). Wi-Fi 아이콘(`cy=60`)과 같은 위쪽 줄에 수평 정렬.
- **배터리 `%` 숫자 (`analog_clock.c` · 신규 폰트 `gonibot_font_bat12`)**: **FreeSansBold 12px** 숫자 `0~9`·`%`·`-` 13글리프를 아이콘 바로 아래 가운데(`411, 62`)에 LVGL 라벨로 그립니다. 예: `91%` · `18%` · `--%` · `100%`.
- **색 규칙 (`clock_hud_battery_level`)**: 평소 **21~100% → 샴페인 골드 `#D4AE5F`**(윤곽선·막대·숫자) · 저전력 **0~20% → 빨강 `#FF453A`** · 수치를 아직 못 읽은 상태(`-1` 등 0~100 밖) → **회색 `#666666` 빈 막대 + `--%`**.
- **배터리 값 출처**: 새로 I2C를 읽지 않고 기존 1초 상태 타이머가 `power_read()`(AXP2101) 결과로 `ui_set_battery()`에 넘기는 값을 `ui_battery_percent()`로 그대로 읽습니다(모르면 `-1`). 잔량 숫자가 바뀔 때만 배터리 아이콘 영역(`394..430 × 36..57`)만 `base`에서 복원 후 다시 그리고, `%` 라벨은 글자·색이 바뀔 때만 갱신합니다.
- **SD 별 (★ · `clock_hud_draw_sd_star`)**: 중심 `(431.5, 92.5)` · 바깥 반지름 6.4 · 안쪽 2.7 · 5각 채움 별(4×4 슈퍼샘플). 배터리 아래 **순수 검정 여백**(실제 다이얼 기준 베젤 가장자리 x≈385~390보다 오른쪽, 오른쪽 18K 움직임 선 `x=455..457`과는 15px 이상 떨어짐, 시계 베젤·용두와 겹치지 않음). **SD 정상 마운트 → 골드 `#D4AE5F`**, 미인식/오류 → **회색 `#666666`**. SD 상태는 v2.0.9처럼 바뀔 때만 다시 그립니다.
- **HUD 영역**: `clock_hud_draw_icons()` 반환 3 → **4영역**(Wi-Fi `34..82×36..85` · 배터리 `394..430×36..57` · SD 별 `423..441×84..101` · 날씨 `388..434×388..435`). 기존 우상 `SD` 카드 아이콘(`CLOCK_HUD_SD_*`·`clock_hud_draw_sd`·`SD` 글리프)은 제거했습니다.
- **변경 파일**: `VERSION`, `main/app_config.h`(fallback·주석), `main/clock_hud.c/.h`, `main/analog_clock.c`, `main/ui.c/.h`(`ui_battery_percent`), `main/fonts/gonibot_font_bat12.c`(신규 · FreeSansBold 12px 숫자·%·-), `main/fonts/gonibot_fonts.h`, `main/CMakeLists.txt`, `tools/gen_fonts.sh`, `main/web/index.html`(+`index.html.gz`, 버전 표기·다이얼 안내 문구만), `RELEASE_NOTES.md`, `docs/index.html`.
- **검증**: `scratch/gonibot-check/check.sh`(21소스 경고 0) + 신규 `v210_test.py`(C 단위 시험 — 배터리 20% 색 분기 경계 0/20/21/100/-1/101 · 잔량 막대 폭 · 골드/빨강/회색 픽셀 · SD 별 정상 골드/미인식 회색 · 4영역 비충돌(베젤·오른쪽 선과 겹침 없음) · 아이콘 base 복원 · Wi-Fi/날씨 회귀 · 정적 계약 — `ui_battery_percent` 배선 · `gonibot_font_bat12` · 핸들러 31개 · gzip 일치 · 버전·문서·상표 이미지 0) + `v202`~`v209` 회귀(v2.0.10이 의도적으로 바꾼 SD 아이콘 단언만 새 사양으로 정리).
- **그대로 유지**: v2.0.9 아날로그 36mm 스윕 시계 모드(25fps 소수초 스윕·날짜창 `(330, 226)` FreeSans 29px·양옆 18K 금색 CSI 움직임 선·다이얼 업로드/초기화 API·핸들러 31개), v2.0.8 파형 플레이어, v2.0.7 잠꼬대 자동 녹음, v2.0.6 부팅 딩동·귀가 환영, v2.0.5 자동 회전 `90°↔270°`, v2.0.4 QMI8658·CSI, v2.0.2 안정화, Wi-Fi 인라인 폼, `.bin` OTA 업로드. `nvs_erase_all()` 없음 · Wi-Fi SSID/비밀번호·상표 이미지 커밋 없음.

## 고니봇 v2.0.9 — 아날로그 36mm 스윕 시계 모드 · 4코너 HUD · 18K 금색 그라데이션 CSI 움직임 선 · 웹 다이얼 업로드(.rgb565)

- **최종 확정 (2026-12-26 08:40, 사용자 `"빌드해"`)**: 고니봇 실물은 하얀 둥근사각 큐브 → **466×466 모서리 둥근 정사각형 전체**를 원형 마스크로 자르지 않고 그대로 그립니다. SD 다이얼은 실물 36mm(=377px) 다이얼이 466×466 정중앙에 맞춰진 `dial.rgb565`(`434,312 B` · RGB565 LE).
- **최종 좌표·바늘**:
  - 바늘 회전 중심 **`CX = 233, CY = 233`** · 3시 사이클로프스 날짜창 중심 **`wx = 330, wy = 226`** (`NVS clk_dx/clk_dy ±30px` 미세조정 유지).
  - **시침** `length 94 · tail 17 · width 8.5` (`#F8EAC6` / `#AA8C56` / `#48361C`) · **분침** `133 · 20 · 6.5` (`#FCEFCE` / `#A58652` / `#44321A`) · **초침** `148 · 37 · 2.4` (`#FFF3D4` / `#B6985F` / `#543E1E`) — 샴페인 골드 3면 베벨 바톤, 40ms(25fps) 타이머가 `gettimeofday()` 소수초(`s + usec/1e6`)로 끊김 없이 연속 스윕.
  - **중앙 캡**: `#CAAC70` · 안쪽 돔 `#F2E2BC` · 핀 `#A88A56`.
- **3시 날짜창 폰트**: `FreeSans` `29px` 레귤러 **숫자 `0~9` 전용 내장 폰트** `gonibot_font_date29` (`/usr/share/fonts/truetype/freefont/FreeSans.ttf` — 오픈소스 폰트, 공개 저장소 안전) · 검정 `#16161A` · 매일 자정 실제 날짜 자동 갱신 · 잉크 중심을 `(330, 226)` 에 맞춤(라벨 줄 상자 기준 +2px 보정).
- **양옆 18K 금색 그라데이션 움직임 감지 선 (`CSI Motion Side Lines`)**:
  - 왼쪽 `x = 9..11` · 오른쪽 `x = 455..457` (3px 코어 — 베젤·용두 비침범). 세로 중앙 `y = 233` 에서 위·아래 대칭 확장.
  - `0%` → `half = 6px` 은은한 점(알파 55%) · `1..100%` → `half = 6 + 132 × score / 100` (25fps 루프 안에서 0.35 보간으로 부드럽게 따라감).
  - `t = |y − 233| / half`: `0.0` → `#FFF0B8` · `0.45` → `#D4A84E` · `0.82` → `#5C4118` · `1.0` → `#000000`(알파 0 페이드아웃).
  - 줄이 줄어들 때는 SD 원본(`base`)에서 지워진 구간을 복원해 잔상이 남지 않습니다.
- **4코너 샴페인 골드(`#E8C67A`) 미니멀 아이콘 (`clock_hud.c` · LVGL 비의존 순수 C)**:
  - **좌상**: Wi-Fi 연결 아이콘(호 3개 + 점) — 연결 시 골드(92%) / 미연결 시 은은하게(32%).
  - **우상**: SD카드 아이콘 — 모따기 윤곽선 + `SD` 글자 + 삽입 시 옅은 채움(11%)·골드, 미삽입 시 은은하게(30%).
  - **좌하**: 현재 온도 (`예: -14°`, `FreeSans` 26px `gonibot_font_temp26` LVGL 라벨 · 골드 · 값 없으면 `--°`).
  - **우하**: 날씨 그림 아이콘 — WMO 코드로 맑음 해 / 흐림 구름 / 비 / 눈 자동 전환(`clock_hud_weather_kind`).
  - 아날로그 모드에서는 상단 상태줄(OK·SD·버전·배터리)을 숨겨 4코너 HUD만 보입니다(`ui_status_bar_visible`). 디지털 모드는 그대로.
- **아날로그 모드 (`NVS clk_mode`, 기본 0 = 디지털)**: 웹 `화면 · 설정 → 시계 화면` 카드의 `디지털 시계` / `아날로그 36mm` 버튼으로 즉시 전환. 아날로그 모드에서는 디지털 시계 글자·날짜·날씨·안내줄·모션 바를 숨기고(`deskclock_set_visible(false)`) 아날로그 레이어만 표시. 수면 중·알림 팝업 중에는 1fps 절전. 알림 팝업·무드등·볼륨 OSD·부팅 딩동·자동 화면 회전(`screen_rot`)은 그대로.
- **다이얼 업로드·API (`web_server.c` · `sd_store.c/.h`)**: `POST /api/clock/dial` (raw 바디가 정확히 `434,312 B` 일 때만 `/sdcard/clock/dial.tmp` → rename 교체 · 즉시 리로드) · `POST /api/clock/dial_clear` (다이얼 삭제 → 기본 무로고 다이얼 복귀). `/api/cfg`·`/api/state`(display·`?mv=1`)에 `clk_mode`·`clk_dx`·`clk_dy`·`has_dial`. **핸들러 29 → 31개** (`max_uri_handlers 32` 이내).
- **기본 다이얼 폴백**: SD에 다이얼이 없으면 코드로 그린 **무로고 36mm 블랙·골드 다이얼**(플루티드 베젤 · 10포인트 바 마커 · 3시 흰 날짜창 `(330, 226)` 52×44). **상표/로고 이미지 파일은 공개 저장소(`merix77/gonibot`)에 커밋하지 않습니다.**
- **웹 UI (`main/web/index.html` → `index.html.gz` · `gzip -9 -n`)**: `시계 화면` 카드 — 상태 배지(`디지털` / `아날로그 36mm`) · 전환 버튼 · `.rgb565` 파일 선택(434,312 B 검사 + 진행률 XHR 업로드) · `기본 다이얼로 복귀` · 날짜 위치 X/Y 슬라이더(-30~+30px · 기본 330, 226).
- **변경 파일**: `VERSION`, `RELEASE_NOTES.md`, `docs/index.html`, `main/app_config.h`, `main/CMakeLists.txt`, `main/clock_render.c/.h`, `main/clock_hud.c/.h`(신규), `main/analog_clock.c/.h`, `main/fonts/gonibot_font_date29.c`(신규 · FreeSans 29px 숫자 0~9), `main/fonts/gonibot_font_temp26.c`(신규 · FreeSans 26px 숫자·-·°), `main/fonts/gonibot_fonts.h`, `main/deskclock.c/.h`, `main/ui.c/.h`, `main/web_server.c`, `main/sd_store.c/.h`, `main/web/index.html`, `main/web/index.html.gz`, `tools/gen_fonts.sh`, `tools/make_clock_dial.py`(신규).
- **검증**: `scratch/gonibot-check/check.sh`(21소스 경고 0) + 신규 `v209_test.py`(C 단위 시험 — 각도 연속 보간·기본 다이얼 434,312B·바늘 치수/색·캡 색·그라데이션 색 정지점·half 공식 6/72/138·양옆 선 그리기/복원·4코너 아이콘·날씨 종류 4종·좌표 233/330,226 · 정적 계약 — 핸들러 31개 ≤ 32 · FreeSans 폰트 · esprima · gzip 일치 · 상표 이미지 없음 · 버전·문서) + `v202`~`v208` 회귀 통과.
- **그대로 유지**: v2.0.8 잠꼬대 녹음 카드 파형 플레이어, v2.0.7 잠꼬대 자동 녹음·백색소음 제거, v2.0.6 부팅 딩동 1회·귀가 환영, v2.0.5 자동 회전 `90°↔270°`, v2.0.4 QMI8658·CSI, v2.0.2 안정화, Wi-Fi 인라인 폼, `.bin` OTA 업로드.

## 고니봇 v2.0.8 — 잠꼬대 녹음 카드에 삼성 녹음기 스타일 파형 플레이어 (웹 UI 전용)

- **사용자 지시 (2026-12-26 07:43)**: 삼성 음성 녹음기 재생 화면 캡처(중앙 타임코드 `00:12.3` / `01:20.3` · 세로 막대 파형 · 중앙 재생 기준선 · 좌우 드래그 스크럽 · 하단 `5초 뒤로` / 원형 `재생·일시정지` / `5초 앞으로`)를 보여 주며 `"이런식으로 해서 들을수는 없어?"` → `"응 잠꼬대 녹음 칸에 만들어줘"`.
- **웹 UI 전용 수정 — C 펌웨어 로직 무수정**: `main/web/index.html`(+`index.html.gz`)만 바꿨습니다. `sleep_rec.c`·`brief_player.c`·`csi_motion.c`·`autorot.c`·`web_server.c`·`wifi_mgr.c`·`main.c`는 **단 1줄도 바꾸지 않았고**, C 쪽은 `VERSION`과 `main/app_config.h`의 fallback `FW_VERSION`만 `"2.0.8"`로 올렸습니다. 기존 API(`GET /api/sleep_rec/list` · `GET /api/sleep_rec/file?f=` · `POST /api/sleep_rec/delete`)를 그대로 사용하며 핸들러는 29개 그대로입니다.
- **파형 플레이어 (`#recPlayer`, `모션 · 수면` 탭 `잠꼬대 녹음` 카드)**:
  - **상단**: 선택된 클립 제목(`02:14:08 · 9.4초`) + 현재/전체 타임코드 `00:00.0 / 00:09.4` (소수 1자리, 현재 시간 36px 크게).
  - **파형 `<canvas id="rpCanvas">`**: `/api/sleep_rec/file?f=...`를 `ArrayBuffer`로 받아 `recParseWav()`가 RIFF/WAVE 청크를 직접 읽어 **16-bit PCM 샘플**에서 `recComputePeaks()`로 막대 진폭 배열(120~180개, 화면 폭에 맞춤)을 계산해 그립니다(`AudioContext.decodeAudioData` 없이 바로 파싱). 재생된 영역은 민트(`#2dd4bf`), 미재생 영역은 연한 회색, 현재 위치에는 글로우 있는 **세로 기준선**(`#7df3e1`).
  - **터치·마우스 시크**: Pointer Events(`pointerdown`/`pointermove`/`pointerup`/`pointercancel` + `setPointerCapture`, `touch-action:none`)로 파형을 누르거나 끌면 바로 그 초로 이동하고 타임코드·기준선이 즉시 움직입니다. `requestAnimationFrame`으로 재생 중 기준선·타임코드를 부드럽게 갱신합니다.
  - **하단 컨트롤**: 원형 **`↺ 5`**(5초 뒤로, 최소 0초) · 큰 민트 원형 **`▶ / ⏸`**(재생/일시정지) · 원형 **`↻ 5`**(5초 앞으로, 최대 전체 길이).
  - **클립 목록**: 각 행의 투박한 `<audio controls>`를 없애고 **`▶ 듣기`** + **`삭제`** 버튼으로 바꿨습니다. 행이나 `▶ 듣기`를 누르면 위 파형 플레이어에 로드해 재생하고, 페이지를 열거나 목록을 새로 불러올 때는 **첫 클립을 자동 선택**해 파형만 보여 줍니다(자동 재생 없음). 재생은 숨긴 `<audio id="recAudio">` 한 개를 공유(Blob URL)해 모바일 브라우저 호환성과 삭제 충돌을 막았고, 선택한 클립을 지우면 플레이어를 멈추고 남은 첫 클립으로 넘어갑니다.
  - **그대로 유지**: 켜기/끄기 스위치(`#opRecEn`), 민감도 슬라이더(`#recSens`), 상태 배지(`#recBadge`), 정보 한 줄(`#recInfo`), `목록 새로고침`, `오늘 클립 전체 삭제`, 1초 `sleep_rec_live` 상태 갱신.
- **gzip**: `main/web/index.html` raw 48,168B → **59,588B**, `index.html.gz` 14,681B → **18,293B** (`gzip -9 -n`).
- **그대로 유지**: v2.0.7 잠꼬대 자동 녹음(`sleep_rec.c`)·백색소음 제거, v2.0.6 부팅 딩동 1회·귀가 환영, v2.0.5 자동 회전 `90°↔270°`, v2.0.4 QMI8658·CSI DNS 유도, v2.0.2 안정화, Wi-Fi 인라인 폼, `.bin` 직접 업로더. `nvs_erase_all()` 금지 · Wi-Fi SSID/비밀번호 커밋 없음.
- **변경 파일**: `VERSION`, `main/app_config.h`(fallback만), `main/web/index.html`, `main/web/index.html.gz`, `RELEASE_NOTES.md`, `docs/index.html`.
- **검증**: `scratch/gonibot-check/check.sh`(18소스 경고 0) + 신규 `v208_test.py`(파형 `<canvas>`·RIFF WAV 파싱·`recComputePeaks`·Pointer Events 시크·±5초 버튼·타임코드 `00:00.0`·esprima·gzip 일치·C 파일 로직 무변경 sha256) + `v202`~`v207` 회귀.

## 고니봇 v2.0.7 — 잠꼬대 자동 녹음(SD 하루치 보관) · 백색소음 제거

- **사용자 지시 (2026-12-26 05:36)**: `"녹음파일은 sd에 넣고 백색소음 빼버려 잠듬이 감지되면 녹음시작 녹음파일은 하루만 저장"` · `"내가 언제 잠꼬대를 하고 무슨말을 하는지 알고싶어"`.
- **백색소음 기능 완전 제거**: `main/brief_player.c/.h`에서 백색소음(ambient) 반복 재생·30초 페이드아웃·`BP_AMBIENT` 상태 코드·`brief_player_ambient_*` API를 걷어 냈습니다(우선순위는 **딩동 > 알림 > 귀가 환영 > 아침 브리핑**). `main/web_server.c`의 `/api/ambient/toggle`·`/api/ambient/upload`·`/api/ambient/delete` 핸들러와 `/api/state`의 `ambient`·`ambient_live` 객체를 삭제했습니다(핸들러 29 → 26 → 잠꼬대 3개 추가로 **29개**, `max_uri_handlers 32` 이내). `main/sd_store.c/.h`의 `sd_ambient_*` 헬퍼와 `app_config.h`의 `SD_AMBIENT_DIR`도 제거했습니다. `main/web/index.html`·`index.html.gz`(raw 48,168B · gzip 14,681B)에서 백색소음 재생·WAV 업로드 UI를 빼고 잠꼬대 녹음 카드로 바꿨습니다.
- **잠꼬대 자동 녹음 신규 모듈 (`main/sleep_rec.c/.h`)**:
  - **하드웨어**: 보드 내장 ES7210 듀얼 마이크를 `bsp_audio_codec_microphone_init()`으로 초기화하고, v0.4.x 아리 시절 실기 검증값 그대로 **16kHz · 16-bit · mono · 입력 게인 33dB**로 엽니다. 스피커(ES8311)와 같은 I2S를 반이중으로 쓰므로 `brief_player.c`에 **오디오 버스 게이트**(`brief_player_bus_lock/unlock/wanted` + `sleep_rec_mic_open()`)를 추가해, 스피커 재생(딩동·알림·귀가·브리핑)이 대기하면 녹음 태스크가 진행 중 클립을 정상 마감하고 마이크를 닫은 뒤 양보합니다(에코 오감지 방지).
  - **동작 조건**: `csi_motion.c` `enter_sleep()`(잠듬 감지) → `sleep_rec_on_sleep()`, `finalize_report_at_wake()`(기상 판정, 아침 브리핑 재생보다 먼저) → `sleep_rec_on_wake()`. 녹음 태스크(`sleeprec`, 8192B)는 **PSRAM 스택 우선**(`xTaskCreatePinnedToCoreWithCaps`, 실패 시 내부 SRAM 폴백)이고 NVS를 만지지 않습니다. `main.c` 지연 시작(brief_player_init·부팅 딩동 직후)과 폴백 경로 양쪽에서 `sleep_rec_init()`을 부릅니다.
  - **소리 감지 클립 WAV**: 20ms 조각을 읽어 **앞 2초 프리롤**(PSRAM 링 64,000B + 조각 640B)을 유지하고, 절대값 평균이 문턱 이상이면 클립 시작 → **2초 연속 조용하면 마감** → **최대 60초** 상한 → **1초 미만 클립은 삭제**합니다. 먼저 44B 헤더 자리를 쓰고 마감 때 RIFF/data 크기를 실제 길이로 다시 씁니다.
  - **저장 경로**: `/sdcard/sleep_rec/YYYY-MM-DD/HHMMSS.wav` (KST · 같은 초에 파일이 있으면 다음 초 이름). 날짜 폴더당 클립 **최대 200개** 상한.
  - **하루치 보관**: 부팅 후 시각이 유효해지면 1회, 그리고 새 잠듬 시작(`enter_sleep`) 때 `/sdcard/sleep_rec/` 아래 **오늘(KST)이 아닌 날짜 폴더를 모두 삭제**(`sd_sleep_rec_cleanup_old`, `sleep_rec_old_date_folder`). 날짜 형식이 아닌 항목은 건드리지 않습니다.
  - **설정**: NVS `rec_en`(켜기/끄기, 기본 ON), `rec_thr`(소리 감지 민감도 10~100, 기본 70 ≈ 문턱 진폭 430 · `sleep_rec_thr_for_sens()`). 둘 다 `POST /api/cfg`·`GET /api/state`·`/api/sleep_rec/list`에 포함됩니다.
- **잠꼬대 API (`main/web_server.c`)**: `GET /api/sleep_rec/list`(오늘 날짜·상태·`clips[{name, path, time, ms, size}]`), `GET /api/sleep_rec/file?f=YYYY-MM-DD/HHMMSS.wav`(21자 정규식 수준 검증 `sleep_rec_rel_path_ok()` — 숫자·하이픈·한 개의 `/`·`.wav` 외 문자, `..`·추가 경로·백슬래시 전부 차단 후 `audio/wav` 스트리밍), `POST /api/sleep_rec/delete`(`{"f":"..."}` 또는 `{"all":true}`). `/api/state` 전체 응답에 `sleep_rec` 객체, `?mv=1`에 `sleep_rec_live`를 넣습니다.
- **웹 UI (`모션 · 수면` 탭)**: 백색소음 자리에 **`잠꼬대 녹음`** 카드를 추가했습니다 — 켜기/끄기 스위치(`#opRecEn`), 소리 감지 민감도 슬라이더(`#recSens`, 낮음/중간/높음), 상태 배지(`대기` / `녹음 중 · 클립 N개` / `꺼짐` / `마이크 오류`), 저장된 클립 목록(시각 `HH:MM:SS` · 길이 초 · 크기 · `<audio controls>` 바로 재생 · 삭제 버튼), `목록 새로고침`, `오늘 클립 전체 삭제` 버튼.
- **그대로 유지**: v2.0.6 부팅/재부팅 완료 딩동 1회·귀가 환영 개편(30초 팝업·여성 음성·`귀가 안내 듣기` 버튼), v2.0.5 자동 회전 `90°↔270°`, v2.0.4 부팅 시 자동 회전 항상 ON·QMI8658 상태 한 줄·CSI DNS 유도, v2.0.2 안정화(`wifi_ps_off("GOT_IP", false)`+`wifi_ps_log_flush()`, `CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`, status/ntfy/csi PSRAM 스택, 자동 롤백), Wi-Fi 슬롯 인라인 폼(`prompt()` 0), `.bin` 직접 업로드. **`nvs_erase_all()` 금지 · Wi-Fi SSID/비밀번호 커밋 없음**.
- **변경 파일**: `VERSION`, `main/app_config.h`, `main/CMakeLists.txt`, `main/sleep_rec.c`(신규), `main/sleep_rec.h`(신규), `main/brief_player.c`, `main/brief_player.h`, `main/csi_motion.c`, `main/sd_store.c`, `main/sd_store.h`, `main/main.c`, `main/ui.c`, `main/web_server.c`, `main/web/index.html`(+`.gz`), `RELEASE_NOTES.md`, `docs/index.html`, `ARCHITECTURE.md`.
- **검증**: `scratch/gonibot-check/check.sh`(18소스 경고 0) + 신규 `v207_test.py`(경로 검증·날짜 폴더 정리·WAV 헤더·프리롤/마감 상태머신·에너지 문턱 C 단위 시험, `sleep_rec` 배선·버스 게이트·API·웹 UI·핸들러 29개·gzip 일치·버전/문서) + `v202`~`v206` 회귀(백색소음 제거로 바뀐 항목만 정리).

## 고니봇 v2.0.6 — 부팅/재부팅 완료 딩동 1회 · 귀가 환영 개편 (마감 안내·매출 분석·내일 예상 날씨, 여성 음성 재생)

- **부팅/재부팅 완료 `딩동` 1회 (`main/main.c`·`main/brief_player.h/.c`)**: 사용자 요청 `"재부팅할때 왜 소리 안네?"`. `brief_player_play_boot_ding()`을 추가해 **부팅당 1회**만 기존 딩동(140ms 워밍업 → 1318Hz 딩 → 1046Hz 동)을 울립니다. `deferred_start_task`의 `brief_player_init()` 직후(그리고 지연 시작 태스크 생성 실패 폴백 경로의 `brief_player_init()` 직후)에 호출하며, 기존처럼 Wi-Fi 연결 + 5초 뒤(미연결 시 최대 20초 + 5초)에 오디오가 준비된 다음에 울려 **부팅 15초 안전창·자동 롤백·Wi-Fi 안정성·16KB 내부 SRAM 오디오 태스크·스택 구조는 그대로**입니다. 음량 0%면 기존 딩동처럼 울리지 않습니다.
- **귀가 환영 모드 개편 (`main/csi_motion.c/.h`, `main/status_client.h/.c`, `main/brief_player.c`, `main/ui.c`)**: 사용자 지시 `"오늘 매출 마감 안되어있으면 해달라고 하고 매출분석 하고 내일 예상날씨 말해야지"`.
  - `status_client`: Gist `gonibot-status.json`에서 선택 필드 **`welcome_date`**(`"YYYY-MM-DD"` 형식일 때만), **`welcome_text`**(최대 1,280B — 한글 약 426자, UTF-8 안전 절단), **`welcome_audio_url`**(`https://`/`http://` 일 때만)을 추가로 파싱합니다. 없으면 기존처럼 빈 문자열로 안전하게 둡니다. JSON 본문 상한 `BODY_MAX` 3072 → **4096**(브리핑+귀가 필드 합산 대응, PSRAM). 상태 갱신 로그에 `귀가 date=… text=… url=…`을 남깁니다.
  - `csi_motion.c` `trigger_welcome()`: 기존 `오늘 날씨` 출력 로직을 걷어 내고, `welcome_date == 오늘(KST)`이고 `welcome_text`가 있으면 그 문구를 팝업 본문으로 **30초**(`WELCOME_POPUP_MS 30000`) 표시하고, `welcome_audio_url`이 있으면 `brief_player_play_welcome()`으로 **딩동 1회 → 여성 음성 WAV 1회** 재생합니다. 아직 Gist에 오늘 귀가 안내가 없으면 `"다녀오셨어요! 오늘 매출 마감 확인해 주세요."` 폴백 팝업 + 딩동 1회만 울립니다. 기존 조건(`07:00~23:59`·`HOME_EMPTY_MIN 30`·`HOME_WELCOME_SCORE 45`·`HOME_COOLDOWN_MIN 10`·`V2OPT_HOME`)은 그대로입니다. 스냅샷(약 3.5KB)은 PSRAM에 잠시 잡고 CSI 태스크(PSRAM 스택 8KB) 스택에 두지 않습니다.
  - `brief_player.c/.h`: 우선순위 **딩동 > 알림 > 귀가 환영 > 아침 브리핑 > 백색소음**. `brief_player_play_welcome(url)`은 작업을 큐에 넣고 오디오 태스크가 딩동 1회 → HTTPS로 WAV를 PSRAM(2.5MB)에 1회 받아 재생(기존 `play_wav_memory`)한 뒤 해제합니다. 다운로드 실패·주소 없음이어도 딩동은 울립니다. 재생 중에는 기존 브리핑과 같은 `BP_BRIEF` 상태를 써서 터치·PWR 버튼·[재생 중지]로 바로 중단할 수 있고, 백색소음은 귀가 안내 중 잠시 멈춥니다. SD 로그 `[WELCOME]`.
  - `ui.c`: 팝업 본문 버퍼 `160 → 1280B`(유지 시간은 기존 `ui_show_popup(title, body, ms)`의 ms 인자). 본문이 700B를 넘으면(긴 매출 분석) 팝업 본문 폰트를 16px(`gonibot_font_hint16`)로 바꿔 480×480 화면 안에 들어오게 하고, 카드 최대 높이 456px로 화면 밖 넘침을 막았습니다. 짧은 알림 팝업은 기존 22px 그대로입니다. 정적 BSS 증가는 약 2.6KB(`status_snapshot_t` 1,916 → 3,408B, `popup_req_t` 212 → 1,332B)입니다.
  - **웹 UI (`main/web/index.html`, `index.html.gz` 재생성 — raw 49,773B, gzip 14,897B)**: `모션 · 수면` 탭 **귀가 환영 모드** 보조 문구를 `빈방 첫 움직임 → 마감 안내·매출 분석·내일 날씨`로 수정하고, 「아침 브리핑 · 수면 사운드」 카드 버튼 줄에 **`귀가 안내 듣기`**(`#btnWelcome`, `POST /api/welcome/test`) 테스트 버튼을 추가했습니다. 테스트는 실제 귀가 안내와 같은 팝업·딩동·음성을 지금 바로 재생하며 10분 쿨다운은 건드리지 않습니다(응답 `{ok, ready}`). 핸들러 **28 → 29개**(`max_uri_handlers 32` 이내).
- **그대로 유지**: v2.0.2 안정화(`wifi_ps_off("GOT_IP", false)`+`wifi_ps_log_flush()`, `CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`, status/ntfy/csi PSRAM 스택, 자동 롤백·15초 유효 처리, RTC 페일세이프, `csi_rx_cb()` Q8 정수 전용, `CSI_BOOT_DELAY_MS 15000`), v2.0.3(SD ambient WAV 업로드·삭제, Wi-Fi 인라인 폼), v2.0.4(부팅 시 자동 회전 항상 ON, QMI8658 상태 한 줄, CSI DNS 응답 유도·진단 배지), **v2.0.5(`autorot.c` `classify()` `90°↔270°` 맞교환)**. Wi-Fi SSID·비밀번호 커밋 없음.
- **변경 파일**: `VERSION`, `main/app_config.h`, `main/main.c`, `main/brief_player.c`, `main/brief_player.h`, `main/status_client.c`, `main/status_client.h`, `main/csi_motion.c`, `main/csi_motion.h`, `main/ui.c`, `main/web_server.c`, `main/web/index.html`(+`.gz`), `RELEASE_NOTES.md`, `docs/index.html`.
- **검증**: `scratch/gonibot-check/check.sh`(17소스 경고 0) + 신규 `v206_test.py`(부팅 딩동 1회·호출 위치, 귀가 선택 필드 파싱 C 단위 시험, 귀가 환영 팝업/음성/폴백 분기, `brief_player` 환영 작업, 웹 버튼·핸들러 29개, gzip 무결성, 버전·문서) + `v202`~`v205` 회귀(이전 버전 테스트의 `핸들러 28개` 고정 단언만 `28~32` 범위로 완화).

## 고니봇 v2.0.5 — 자동 회전 90°↔270° 반전 수정 (v2.0.4 실측 정방향 기준)

- **증상**: 2026-12-25 23:24 실기기 v2.0.4 — 고니봇을 **스피커 구멍 위 · USB 오른쪽**으로 똑바로 세워 둔 정방향에서 웹 표시 `QMI8658: OK (rot 270° · ax +0.93 · ay +0.00 · az -0.10g)` 인데, 실물 시계(`23:21`)가 **180° 거꾸로** 표시됨.
- **원인**: `main/autorot.c` `classify()` 의 `ax` 분기가 v2.0.4까지 반대였음 — `ax < -AUTOROT_ENTER_G → 90`, `ax > AUTOROT_ENTER_G → 270`. 실측으로 `ax = +0.93g` 일 때 정방향은 `270°`가 아니라 **`90°`**.
- **수정 (1곳, 2줄 맞교환)**: `main/autorot.c` `classify()` 에서 `ax < -AUTOROT_ENTER_G` → **`270`**, `ax > AUTOROT_ENTER_G` → **`90`**. 주석에 `2026-12-25 v2.0.4 실측: 스피커 위·USB 오른쪽 ax=+0.93g → 90° 정방향` 근거를 기록. `ay` 분기(정방향 0°·거꾸로 180°)와 `screen_rot_swap`(NVS `rot_swap`, 웹 90°↔270° 바꾸기) 로직은 그대로.
- **그대로 유지**: v2.0.2 안정화(`wifi_ps_off("GOT_IP", false)`+`wifi_ps_log_flush()`, `CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`, status/ntfy/csi PSRAM 스택, `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, RTC 페일세이프), v2.0.3(WAV 업로더·Wi-Fi 인라인 폼), v2.0.4(부팅 시 자동 회전 항상 ON, QMI8658 상태 한 줄, CSI DNS 응답 유도·진단 배지). Wi-Fi SSID·비밀번호 커밋 없음.
- **변경 파일**: `VERSION`, `main/app_config.h`, `main/autorot.c`, `main/web/index.html`(+`.gz`), `RELEASE_NOTES.md`, `docs/index.html`.
- **검증**: `scratch/gonibot-check/check.sh`(17소스 경고 0) + `v205_test.py` 신규 — `classify()` ax 분기 맞교환(양수 → 90, 음수 → 270, 음수·양수 실측값 `+0.93`/`-0.93` 호스트 단위 시험), `ay` 분기 유지, v2.0.4 항목(`imuLine`·`renderImu`·`auto_rot_load_nvs` true·CSI 진단) 보존 + `v202_test.py`·`v203_test.py`·`v204_test.py` 회귀(버전 고정 단언만 현재 `VERSION` 참조로 완화).

## 고니봇 v2.0.4 — 부팅 시 자동 화면 회전 항상 ON · QMI8658 실시간 상태 한 줄 · CSI 0 pps 진단·DNS 보강

- **부팅 시 무조건 자동 회전 ON (`main/screen_rot.c`)**: 사용자 지시 `"수동회전 안해"`·`"무조건 자동으로 회전시켜"`에 따라 `auto_rot_load_nvs()`가 NVS `auto_rot2` 값(예전에 저장된 0 포함)을 읽지 않고 항상 `true`를 돌려줍니다. `screen_rot_init()`이 시작 직후 이를 불러오므로 업데이트 후 첫 부팅은 물론 매 부팅마다 자동 회전 ON으로 시작합니다(`autorot.c`의 `screen_rot_auto_get()` 게이트에서 멈추지 않음). 기존 **[자동 화면 회전] 스위치는 그대로** 두고 보조 문구를 `QMI8658 센서 기반 · 부팅 시 항상 ON`으로 바꿨습니다(웹에서 끄면 이번 부팅 동안만 꺼지고 다음 부팅에는 다시 ON). 수동 `0°/90°/180°/270°` 버튼과 `POST /api/cfg`의 `rot` 변경 처리는 **넣지 않았습니다**.
- **QMI8658 실시간 상태 노출 (`main/web_server.c`)**: `GET /api/state` 전체 응답과 1초 폴링 `GET /api/state?mv=1` 응답의 `display` 객체에 `imu_ok`(bool — `autorot_available()`), `imu_ax`·`imu_ay`·`imu_az`(g 단위, 소수 둘째 자리 반올림 — 아직 한 번도 못 읽었으면 `null`), `rot_swap`(bool — `screen_rot_swap_get()`)을 추가했습니다. 기존 `rot`·`auto_rot`는 그대로이고, `?mv=1`에도 `rot`·`auto_rot`·IMU 값을 넣어 웹 한 줄이 1초마다 갱신됩니다(`add_imu_json()` 헬퍼).
- **웹 UI (`main/web/index.html`, `index.html.gz` 재생성 — raw 47,580B → 49,451B, gzip 14,189B → 14,788B)**: `화면 · 설정` 탭 「화면 · 소리」 카드의 **자동 화면 회전** 스위치 바로 아래에 상태 한 줄(`#imuLine`, `renderImu()`)을 추가했습니다 — `QMI8658: OK (rot 180° · ax 0.00 · ay -1.00 · az 0.00g)` 또는 `QMI8658: 응답 없음`(IMU 초기화 실패 시 빨간색). `renderFull()`과 1초 `poll()` 모두에서 갱신되며, `$()`가 참조하는 DOM id·API 경로는 그대로입니다(핸들러 **28개**, `max_uri_handlers 32` 유지).
- **CSI `0 pps` 진단·보강 (`main/csi_motion.c/.h`, `main/web_server.c`, `main/web/index.html`)**: v2.0.2 실기기 `모션 · 수면` 탭에서 `대기 · 0 pps`(패킷 0)가 보여 원인을 가릴 수 있게 고쳤습니다.
  - `csi_motion_info_t`에 `hw_on`(`esp_wifi_set_csi(true)` 성공 후 켜져 있는지)·`failsafe`(RTC 페일세이프로 이번 부팅 CSI OFF)를 추가. `GET /api/state`(및 `?mv=1`)에 `csi` 객체(`en`·`hw_on`·`failsafe`·`pps`·`pkts`·`active`)를 추가하고 `motion` 객체에도 `hw_on`·`failsafe`를 넣었습니다.
  - 웹 배지(`#mvBadge`)는 이제 `대기` 대신 · `!en && failsafe` → **`페일세이프 꺼짐`**, `en && !hw_on` → `CSI 시작 대기`, `hw_on && pps==0` → **`패킷 0 (공유기 무응답)`**, 패킷 있으면 `수신 중 · N pps` / `감지 중 · N pps`를 보입니다. 카드 아래 `#csiDiag` 한 줄에 `CSI HW: ON · 누적 N패킷 · 기준선·임계값` 또는 페일세이프 안내를 표시합니다(1초 `poll()`마다 갱신).
  - **DNS 응답 유도(안전 보강)**: 게이트웨이 UDP 55055 목적 응답(ICMP Port Unreachable)을 LG U+ 공유기가 버리면 패킷이 0이 되므로, 하드웨어는 켜졌는데 **3초 넘게 `pps==0`** 이면 `esp_wifi_set_csi(true)` 방식은 그대로 둔 채 DHCP 메인 DNS 서버(:53, 없으면 게이트웨이:53)로 표준 A 쿼리(`example.com`)를 보내 **응답 패킷이 STA로 들어오게** 전환합니다(하드웨어 세션 동안 유지, `[CSI] CSI 패킷 0 지속 — … DNS 응답 유도로 전환` 로그). `esp_wifi_set_promiscuous(true)`는 쓰지 않고, `csi_rx_cb()`(Q8 정수 전용)도 건드리지 않았습니다.
- **그대로 유지**: v2.0.3의 SD `/sdcard/ambient/` WAV 직접 업로드·삭제(4KB 청크 · RIFF/WAVE · 16MB · `.tmp`→`rename`), Wi-Fi 슬롯 인라인 편집 폼(`prompt()` 0), `.bin` 직접 업로더, v2.0.2 안정화(`wifi_ps_off("GOT_IP", false)` + `wifi_ps_log_flush()`, `CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`, `status`/`ntfy`/`csi` PSRAM 스택, `csi_rx_cb()` Q8 정수화, `CSI_BOOT_DELAY_MS 15000`, `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, RTC 페일세이프, 상단 `SETUP`/`SD` 여백 `(40,24)`/`(104,26)`). Wi-Fi SSID·비밀번호 커밋 없음.
- **검증**: `scratch/gonibot-check/check.sh`(zig cc + LVGL 9.6.1 + IDF 스텁, 17소스 경고 0) + `v202_test.py`·`v203_test.py` 회귀(버전 고정 단언만 현재 `VERSION`/현재 태그 참조로 완화) + 신규 `v204_test.py` — `auto_rot_load_nvs` 항상 true(부팅 시 ON), `add_imu_json`의 `imu_ok`/`imu_ax`/`imu_ay`/`imu_az`/`rot_swap` 노출(전체·`mv=1` 모두), `apply_cfg_json`에 `rot` 처리 없음·`screen_rot_set` 호출 없음, `imuLine`/`renderImu`/1초 `poll` 갱신, 수동 회전 버튼 없음, CSI `hw_on`/`failsafe`/`pps` 노출과 배지 문구(`페일세이프 꺼짐`·`패킷 0 (공유기 무응답)`·`수신 중`), DNS 유도 전환(3초·`pps==0`·promiscuous 미사용·`csi_rx_cb` 무변경), esprima 문법, DOM id, gzip 무결성, 핸들러 28개, 버전·문서.
- **변경 파일**: `VERSION`, `main/app_config.h`, `main/screen_rot.c`, `main/screen_rot.h`, `main/csi_motion.c`, `main/csi_motion.h`, `main/web_server.c`, `main/web/index.html`(+`.gz`), `RELEASE_NOTES.md`, `docs/index.html`.

## 고니봇 v2.0.3 — SD 백색소음 WAV 직접 업로드·삭제 · Wi-Fi 슬롯 인라인 편집 폼

- **웹에서 SD카드 `/sdcard/ambient/`로 WAV 직접 업로드 (SD카드 뺄 필요 없음)** — `main/web_server.c`·`main/sd_store.c`·`main/web/index.html`:
  - `POST /api/ambient/upload?name=<filename.wav>` (raw binary body, 웹은 `XMLHttpRequest` POST, Content-Type `audio/wav`). 응답 `{"ok":true,"file":"<name>","size":<bytes>}` / 실패 `{"ok":false,"error":"..."}`. SD 로그 `[SD] 백색소음 업로드 <name> (<N>KB)`.
  - **파일명 안전성** (`sd_ambient_upload_name_ok`): 영문/숫자/밑줄(`_`)/하이픈(`-`)/점(`.`)만 허용, 반드시 `.wav` 확장자(대소문자 무시), 5~40자, 앞 dot·`..`·`/`·`\`·공백·한글 차단.
  - **스트리밍 저장**: `/sdcard/ambient` 없으면 `mkdir`, 내부 SRAM 큰 버퍼 없이 `malloc(4096)` 4KB 청크로 `/sdcard/ambient/<name>.tmp`에 쓰면서 첫 12바이트가 `RIFF`…`WAVE`인지 확인, 최대 **16MB**(Content-Length 필수), `fclose` 성공 후 `rename()`으로 원자적 저장(같은 이름 재업로드 시 FatFs `f_rename`이 `EEXIST`를 내면 기존 파일을 지우고 다시 `rename` — 덮어쓰기 지원). 중도 실패·헤더 불량·크기 초과 시 `.tmp` 삭제. `s_ambient_uploading` 가드로 중복 업로드 차단.
  - **삭제**: `POST /api/ambient/delete` `{"file":"<name>"}` — 같은 이름 검사 후 `remove()`, 그 파일이 재생 중이면 `brief_player_ambient_stop()`, `[SD] 백색소음 삭제 <name>` 로그. 핸들러 26 → **28개**(`max_uri_handlers 32` 유지).
  - **웹 UI**: `모션 · 수면` 탭 「아침 브리핑 · 수면 사운드」 카드의 백색소음 영역 아래에 **WAV 파일 올리기 (.wav)** 파일 선택(`accept=".wav,audio/wav"`) + **SD에 올리기** 버튼 + 진행률 바(`#ambBar`) + 상태 문구(`#ambName`, `#ambMsg`) + **선택 파일 SD에서 삭제** 버튼. 고른 직후 `.wav` 확장자·파일명 문자·크기(45B~16MB)·`RIFF/WAVE` 헤더를 검사하고, 업로드 중에는 `uploading` 가드로 `/api/state` 폴링을 멈춘다. 완료 즉시 `refresh()`로 드롭다운(`#ambSel`)을 갱신하고 업로드한 파일을 선택한다. `index.html.gz` 12,199B → **14,189B** (raw 38,532B → 47,580B).
- **Wi-Fi 슬롯 편집 `prompt()` 팝업 → 인라인 입력 폼 (`main/web/index.html`)**: 안드로이드 캡티브 포털·일부 모바일 웹뷰에서 연쇄 `prompt()`가 막혀 "아무반응 없어"가 나던 문제를 고쳤다. `편집`/`등록` 클릭 시 Wi-Fi 카드 안(`#wifiSlots` 밖)에 인라인 폼(`#wifiForm` — 슬롯 번호 `#wfSlot` · SSID `#wfSsid` · 비밀번호 `#wfPass` · `저장` `#btnWfSave` · `취소`)이 열리고, `prompt(` 호출은 0개다. 저장·연결·삭제 모두 `try/catch`로 서버 `r.error` 또는 네트워크 오류를 인라인 문구(`#wfMsg`)와 토스트에 표시한다.
- **그대로 유지 (v2.0.2)**: `wifi_ps_off("GOT_IP", false)` + `wifi_ps_log_flush()`, `CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`, `status`/`ntfy`/`csi` PSRAM 스택, `csi_rx_cb()` Q8 정수화, `CSI_BOOT_DELAY_MS 15000`, `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, `.bin` 직접 업로드 UI, 상단 `SETUP`/`SD` 여백 `(40,24)`/`(104,26)`.
- **검증**: `scratch/gonibot-check/check.sh`(zig cc + LVGL 9.6.1 + IDF 스텁, 17소스 경고 0) + `v202_test.py` 회귀(버전 검사만 현재 `VERSION` 대응) + 신규 `v203_test.py` — `sd_ambient_upload_name_ok` 실제 소스 컴파일 단위 시험 23케이스(허용 6·거부 17), 업로드 스트리밍 계약(4KB·`.tmp`→`rename`·RIFF/WAVE·16MB·실패 시 `.tmp` 삭제·SD 로그·`uploading` 가드), 삭제 API, HTML 업로드 UI·XHR·완료 후 `refresh()`, Wi-Fi 인라인 폼(`prompt(` 0)·`try/catch` 토스트, gzip 무결성, 핸들러 28개, 버전/문서, v2.0.2 보존 항목.
- **변경 파일**: `VERSION`, `main/app_config.h`, `main/sd_store.c`, `main/sd_store.h`, `main/web_server.c`, `main/web/index.html`(+`.gz`), `RELEASE_NOTES.md`, `docs/index.html`.

## 고니봇 v2.0.2 — 안정화 빌드 (내부 SRAM 확보 · .bin 직접 업로드 복원 · 상단 라벨 여백)

- **내부 SRAM 부족 위험 해소**: v2.0.0 실기기에서 `내부RAM 33KB`가 관측됐고 v2.0.1은 `status` 태스크를 내부 SRAM(12,288B)으로 되돌려 지연 시작 후 여유가 ~21KB까지 줄 것으로 추정됐다(HTTPS/TLS `no memory` 위험). v2.0.2는 SPI 플래시 쓰기(NVS·OTA·SPIFFS)를 전혀 하지 않는 세 태스크의 스택을 PSRAM으로 옮겨 내부 SRAM 약 30KB를 확보한다 — PSRAM 할당 실패 시 기존 내부 SRAM 스택으로 폴백한다.
  - `status`(12,288B, Gist HTTPS GET + cJSON 파싱만, 요청 버퍼도 PSRAM): v2.0.1에서 내부 SRAM으로 바꾼 것을 되돌려 PSRAM 스택(`xTaskCreatePinnedToCoreWithCaps MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT`).
  - `ntfy`(10,240B, ntfy.sh HTTPS 구독·WAV 다운로드·SD 로그): PSRAM 스택. NVS·플래시 쓰기 없음(SD FATFS·SDMMC 쓰기는 SPI 플래시 캐시를 건드리지 않는다).
  - `csi`(8,192B, CSI 모션·수면 판정·SD 로그/CSV): PSRAM 스택. NVS 저장(`csi_en`·`csi_sens`·`v2opt`)은 웹 핸들러(httpd)가 부르는 setter 에서만 일어난다.
  - 내부 SRAM 유지: `brief` audio_task 16,384B(NVS `brief_play` 저장·브리핑 캐시 SD 쓰기), `key_task` 4,096B(볼륨 NVS), `wifi_mgr` 6,144B(슬롯 NVS), `httpd` 8,192B/`reboot` 2,048B(NVS·`/api/ota` 플래시 쓰기), `gh_ota` 10,240B(`esp_https_ota` 플래시 쓰기), `deferred` 4,096B(시작 후 삭제), `main` 8,192B(init 후 삭제). `weather` 8,192B·`autorot` 4,096B는 기존처럼 PSRAM.
  - `sdkconfig.defaults` 확인: `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`(SPIRAM_USE_MALLOC 의존 충족, INTERNAL/DEFAULT/CUSTOM 선택 없음 → sdkconfig 충돌 없음) → mbedTLS calloc 이 `heap_caps_calloc(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)` 를 쓴다. `CONFIG_SPIRAM_USE_MALLOC=y`·`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=2048`·`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=65536`·`CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y` 그대로.
  - 로그: 부팅·15초 유효 처리·지연 시작(전/후)에 `free_int`·`int_max`(내부 SRAM 최대 연속 블록)·`psram` 을 남긴다. `/api/state` `heap.int_max_kb` 추가(웹 기기 상태에 `(최대 …KB)` 표시).
- **웹 `.bin` 직접 업로드 복원 (`main/web/index.html`)**: `화면 · 설정` 탭 「GitHub OTA 업데이트」 아래에 **`.bin 파일 골라서 직접 올리기 (gonibot-app.bin)`** 파일 선택 + **선택한 .bin 업로드** 버튼을 복원했다. 고른 파일은 업로드 전에 이름(`merged` 금지)·크기(100KB~7MB)·앱 서명(오프셋 0x20 `0xABCD5432`)을 검사해 `gonibot-merged.bin` 이나 다른 파일을 막고, `XMLHttpRequest POST /api/ota`(Content-Type: application/octet-stream)로 진행률 %·오류·완료 문구를 표시한다. 업로드 중에는 `/api/state` 폴링을 멈춘다(`uploading`). 외부 CDN 없음, 다크 OLED 2탭 디자인 유지. `index.html.gz` 재생성(raw 33,296B → 38,532B, gzip 10,400B → **12,199B**).
- **상단 왼쪽 `SETUP`/`SD` 여백 보정 (`main/ui.c`)**: 480×480 둥근 AMOLED 모서리(반지름 ~80px)에 `SETUP` 첫 글자가 베젤에 잘리고 `SD` 와 바짝 붙던 것을 `s_lbl_link` (16,10)→**(40,24)**, `s_lbl_sd` (72,12)→**(104,26)** 으로 이동. `SETUP`(약 54px) 잉크 끝 ~94px → `SD` 시작 105px(간격 ~10px), 모서리 안 여유 ~13px. `OK`·`Wi-Fi ..` 모두 같은 자리라 안 겹친다.
- **집 Wi-Fi 연결 순간 재부팅(PANIC) 수정 (`main/wifi_mgr.c`·`sdkconfig.defaults`)**: v2.0.1이 가게에서는 멀쩡했지만 집 Wi-Fi에 붙는 순간(`IP_EVENT_STA_GOT_IP`) 또 재부팅하는 원인을 찾았다. 이벤트 루프 `sys_evt` 태스크(기본 스택 2304B)가 도는 `event_handler` 에서 `wifi_ps_off("GOT_IP")` → `sd_log()`(스택 ~750B + `vsnprintf`/`stat`/`fopen`/`fwrite`/`fclose` → VFS·FATFS·SDMMC)를 불러 `sys_evt` 스택이 넘쳤다. 이제 `wifi_ps_off(when, log_sd)` 에서 event_handler 호출(`log_sd=false`)은 `ESP_LOGI`/`ESP_LOGW` 만 남기고 결과를 플래그에 둬서, `wifi_mgr_task`(6144B)가 깨어나면 `wifi_ps_log_flush()` 가 `[WIFI]` SD 로그를 대신 남긴다. `event_handler` 안에는 다른 `sd_log`·NVS·블로킹 호출이 없음을 확인했다. 안전장치로 `CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`(기본 2304B) 추가.
- **그대로 유지 (v2.0.1)**: 184px 시계, 자동 회전, NVS 3슬롯 보존, `csi_rx_cb()` 완전 Q8 정수화, `CSI_BOOT_DELAY_MS 15000`, `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` + 15초 안정 후 유효 처리, RTC 페일세이프, `CONNECTING` 문구, `nvs_erase_all()` 금지, 5분 Gist 폴링·기상 브리핑 1회·ntfy 알림·SD 5종.
- **검증**: `scratch/gonibot-check/check.sh`(zig cc + LVGL 9.6.1 + IDF 스텁, 17소스 경고 0) + `v202_test.py` — PSRAM 스택 3태스크·폴백·내부 유지 태스크 계약, sdkconfig 확인, `event_handler` sd_log 금지·`wifi_mgr_task` flush·event task 스택 4096, `/api/ota` 업로드 UI·merged 차단·gzip 무결성·핸들러/API 경로·NVS 키·상단 라벨 좌표·버전/문서.
- **변경 파일**: `VERSION`, `sdkconfig.defaults`, `main/app_config.h`, `main/main.c`, `main/status_client.c`, `main/ntfy_rx.c`, `main/csi_motion.c`, `main/wifi_mgr.c`, `main/ui.c`, `main/web_server.c`, `main/web/index.html`(+`.gz`), `RELEASE_NOTES.md`, `docs/index.html`.

## 고니봇 v2.0.1 — 부트루프 긴급 핫픽스 (정수 CSI 콜백 · 자동 롤백 · 부팅 15초 안전창 · 태스크 스택 정리)

- **원인**: v2.0.0(`251a89b`)은 Wi-Fi CSI 콜백 `csi_rx_cb()` 안에서 `float`·`fabsf()`·`0.004f`를 썼습니다. Wi-Fi가 붙고 첫 CSI 패킷이 들어오는 순간 Wi-Fi 드라이버 컨텍스트에서 FPU 패닉으로 즉시 재부팅(부트루프)하는 것이 최우선 원인입니다. 게다가 자동 롤백(`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`)이 꺼져 있어 이전 정상 버전으로 되돌아가지 못했습니다.
- **정수 CSI 콜백 (`csi_motion.c`)**: `s_base_sc[]`를 `int32_t` 고정소수점 Q8(×256, `CSI_FP_SHIFT 8`)로, `s_acc_diff`/`s_acc_cnt`/`s_acc_max`도 `uint32_t`로 바꿔 `csi_rx_cb()` 안에는 순수 정수 연산만 남겼습니다 — `float`/`double`/`fabsf`/`malloc`/로그 **0개**. 기준선 EMA는 `base + (amp - base) / 256`(≈0.004). float 변환은 CSI 태스크 `process_tick()`에서만(`/ 256.0f`). `IRAM_ATTR`는 ESP-IDF CSI 콜백이 ISR이 아니라 Wi-Fi 태스크 컨텍스트라 필요 없음을 확인(IRAM 절약). `csi_hw_start()` 순서도 ESP-IDF 예제대로 `esp_wifi_set_csi_config → esp_wifi_set_csi_rx_cb → esp_wifi_set_csi(true)`로 맞추고 기준선·누적값을 정수로 초기화합니다.
- **부팅 15초 안전창**: `CSI_BOOT_DELAY_MS 15000` — `csi_hw_start()`를 부팅 15초 뒤에만 허용합니다. 설령 CSI가 다시 문제를 일으켜도 부팅 직후 15초 동안은 웹 UI(`/api/state`·OTA·CSI 끄기)와 `GoniBot-Setup` AP(`192.168.4.1`, httpd는 `app_main`에서 즉시 시작)가 무조건 살아 있습니다.
- **자동 롤백 (`sdkconfig.defaults`·`main.c`)**: `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` 추가. `main.c` `status_timer_cb`가 15초 안정 구동(화면·타이머·웹·태스크) 후 `esp_ota_mark_app_valid_cancel_rollback()`을 1회 호출하고 결과·내부 SRAM 여유를 `[BOOT]` 로그로 남깁니다. 앞으로 어떤 펌웨어가 부트루프에 빠져도 부트로더가 이전 정상 버전으로 자동 복구합니다.
- **내부 SRAM 스택 점검**: `status_client.c`의 PSRAM 스택 태스크(`xTaskCreatePinnedToCoreWithCaps … MALLOC_CAP_SPIRAM`, 12288)를 내부 SRAM `xTaskCreate`로 전환 — ESP-IDF에서 PSRAM 스택 태스크의 플래시 쓰기(NVS 등)는 캐시 정지로 즉시 assert 패닉이라 경로를 없앴습니다. `brief_player`(16,384B)·`ntfy_rx`(10,240B)는 부팅 직후가 아니라 **Wi-Fi 연결 후 5초 뒤**(연결이 없으면 최대 20초 + 5초) 지연 시작하는 `deferred_start_task`(4KB, 시작 후 삭제)로 옮겨 부팅 피크 메모리 경합을 줄이고 내부 SRAM/PSRAM 여유를 로그로 남깁니다. `CONFIG_ESP_MAIN_TASK_STACK_SIZE` 6144 → **8192**(`sd_store_init()`의 BSP SD 마운트 + `mkdir` + `sd_log()` 스택 624B+ 여유). `ui_init()`의 `lv_obj_set_layout(s_popup_card, LV_LAYOUT_FLEX)`는 LVGL 9.6.1(`lv_menu.c` 등에서 같은 호출)에서 유효함을 확인했고, `deskclock_set_motion()`·`s_mot_seg[]` 초기화·렌더링도 그대로입니다.
- **RTC 페일세이프 (2차 방어)**: `csi_motion.c`가 CSI 하드웨어를 켠 표시를 `RTC_NOINIT_ATTR` 메모리(`CSI_RTC_MAGIC`+`s_rtc_csi_active`)에 남기고, 다음 부팅의 리셋 원인이 `PANIC`/`TASK_WDT`/`INT_WDT`/`WDT`면 이번 부팅은 CSI 를 자동 OFF(`s_en=false`, `[CSI] 페일세이프` 로그)한다. 정수 CSI 로 고쳤어도 만약 또 패닉이 나면 부트루프 대신 웹 UI(OTA·CSI 켜기)로 무선 복구할 수 있게 한다. 웹에서 CSI ON 하면 이번 부팅은 다시 켜진다. (전원 재투입 시 RTC 메모리가 초기화되면 magic 이 맞지 않아 평소대로 CSI 를 켠다.)
- **화면 문구 정정**: v2.0.0 은 `CONNECTING`(상단 `Wi-Fi ..`) 중에도 하단에 `Wi-Fi SETUP · 192.168.4.1` 을 띄워 설정 모드로 오인하게 했다. v2.0.1 은 `WIFI_MGR_SETUP(0)` 일 때만 SETUP 문구를, 연결 중에는 `Wi-Fi 연결 중...` 을 보여 준다. (부트루프 영상의 상단이 `..` = 연결 중이었고, 검은 화면은 Wi-Fi 연결→CSI 시작 순간과 맞물린다)
- **검증**: `scratch/gonibot-check/check.sh` (zig cc + LVGL 9.6.1 + IDF 스텁, 17소스 경고 0) + 신규 `v201_test.py` — `csi_rx_cb` 본문에 `float`/`double`/`fabsf`/`malloc`/`ESP_LOG`/`sd_log` 0개, Q8 정수 EMA·절댓값·평균 호스트 단위 시험, 부팅 15초 지연·자동 롤백·스택 설정 계약, v2.0.0 기능(수면 점수·gzip·API 경로·NVS 키·삭제 모듈 잔재) 유지.
- **변경 파일**: `VERSION`, `main/csi_motion.c`, `main/main.c`, `main/status_client.c`, `main/app_config.h`, `sdkconfig.defaults`, `RELEASE_NOTES.md`, `docs/index.html`.

## 고니봇 v2.0.0 — 내 방 전용 클린 리빌드 (Wi-Fi CSI 모션·수면·기상 · 아침 브리핑 1회 · ntfy 알림 · 고속 2탭 웹)

- **내 방 전용으로 다시 짰습니다**: 사용자 확정 `"집에서 내방에서만 쓸꺼야"`. 아리(음성비서·LLM·STT·TTS)·알람·타이머·부가기능 모듈 **17개**(`ai_engine`, `alarm`, `alerts`, `archive_store`, `audio`, `closing`, `eye`, `memo_store`, `memory_store`, `mic_gauge`, `oai_key`, `profile_store`, `secrets_store`, `sound_pack`, `tts_cache`, `voice`, `voice_memo`)를 `CMakeLists.txt`와 참조에서 모두 덜어 냈습니다. 184px 시계·날짜·공릉동 날씨(`deskclock.c`·폰트 5종), 자동 회전(`qmi8658`·`autorot`·`screen_rot` 48KB DMA), `wifi_mgr`(`WIFI_PS_NONE`·NVS 3슬롯), `ota_github`·`timesync`·`weather`·`power`, `partitions.csv`(nvs 0x9000·ota 7MB)는 그대로입니다.
- **Wi-Fi CSI 모션·수면·기상 감지 (`csi_motion.c/.h` 신규)**: `CONFIG_ESP_WIFI_CSI_ENABLED=y` + ESP-IDF 기본 CSI API(`esp_wifi_set_csi_rx_cb`·`set_csi_config`·`set_csi`). CSI 콜백은 정수/float 누적만 하고(로그·malloc 금지) 200ms 틱에서 0~100 모션 점수·기준선·임계값(민감도 10~100)을 계산하며, 같은 200ms마다 게이트웨이로 UDP 1바이트를 보내 ICMP 응답 패킷(~20pps)을 유도합니다. 시계 화면의 KITT 스캐너 자리(음성 게이지 제거)는 **14칸 모션 반응 바**로 바뀌었습니다.
- **수면·기상 자동 판정**: 5분×288칸(24시간) 타임라인. 밤(20~06시) 15분 연속 조용(점수<12) → `sleep_at`, 아침(04~13시) 3분 연속 움직임 → `wake_at`. 수면 점수(0~100) = 시간 40 + 뒤척임 30 + 중간 각성 20 + 규칙성 10. 확정 옵션 `1·2·3·4·7·8`: ① 수면 리포트+7일 비교(`/sdcard/sleep/YYYY-MM.csv`, 웹 CSV 다운로드) ② 야간 화장실 케어(수면 중 움직임 → 주황빛 10%, 마지막 움직임 뒤 60초) ③ 새벽 타임라인(웹 24h 그래프) ④ 기상 시 오늘 날짜(`briefing_date`) 브리핑 1회 자동 낭독(없으면 올라올 때까지 대기, `BRIEF_AUTOPLAY` 연결) ⑦ 귀가 환영(30분 무움직임 빈 방 → 첫 큰 움직임에 딩동+날씨 팝업) ⑧ 큰 움직임 피크(70+) → 5초 30% 밝기. 수면 중 밝기 5%(설정 1~20%)로 낮추고 기상 시 복귀 + 시계 하단에 `수면 82점 · 6시간 40분` 요약 표시.
- **초경량 스피커·재생기 (`brief_player.c/.h` 신규, `audio.c` 175KB 대체)**: ES8311 초기화·볼륨(`vol`)·저음 컷 EQ(`spk_eq`)·소프트 게인·딩동·HTTPS로 PSRAM에 1회 받은 WAV 메모리 재생·SD 파일 스트리밍만 남겼습니다. 단일 오디오 태스크(내부 SRAM 스택 16KB)가 스피커를 독점하며 우선순위 **딩동 > 알림(ntfy) > 아침 브리핑 > 백색소음**. 알림/브리핑 동안 백색소음은 멈췄다 끝나면 재개, 수면 판정 시 30초 페이드아웃.
- **ntfy 알림 수신 (`ntfy_rx.c/.h` 신규)**: 기존 `ntfy_topic`을 수신 전용 구독(`https://ntfy.sh/<topic>/json?since=latest`, 별도 태스크·내부 SRAM 스택 10KB, JSON/WAV는 PSRAM). 재연결 시 `since=latest`+마지막 `msg_id`+연결 시각으로 지난 알림 재울림 차단. `audio_url`(최상위 또는 `message` JSON 안)이 있으면 PSRAM에 1번만 받아 **딩동 → WAV 기본 3회 반복** 후 자동 종료·해제, 팝업(기존 `gonibot_font_alert22`)은 LVGL 타이머가 띄우고 30초 뒤 시계 복귀. 화면 터치·물리 버튼 → `brief_player_abort()` 즉시 중단.
- **128GB SD 5종 (`sd_store.c/.h`)**: `main.c`가 부팅 때 `sd_store_init()`으로 직접 마운트(`bsp_sdcard_mount`, 자동 포맷 금지·LFN 유지). `/sdcard/ambient/*.wav`(백색소음, 잠들면 자동 페이드아웃), `/sdcard/sleep/YYYY-MM.csv`, `/sdcard/briefing/today.wav`(아침 브리핑 로컬 캐시), `/sdcard/config/settings.json`(설정 백업), `/sdcard/logs/YYYY-MM-DD.log`(30일 자동 정리·태그 `[BOOT]`/`[WIFI]`/`[CSI]`/`[SLEEP]`/`[BRIEF]`/`[SD]`/`[NTFY]`, 웹 최근 100줄 뷰어 + `.log` 다운로드).
- **고속 2탭 웹 (`main/web/index.html` + `.gz`, `web_server.c` 전면 개편)**: 다크 OLED 2탭(`모션 · 수면` / `화면 · 설정`), 외부 CDN 없음. **gzip 33,296B → 10,400B**, `ETag: "v2.0.0"` + `Cache-Control: no-cache` → `If-None-Match` 일치 시 `304`, `GET /api/state` 1회로 첫 화면 전체(실시간은 `/api/state?mv=1`), 핸들러 86→**26개**(`max_uri_handlers 32`), keep-alive·lru_purge 유지. API: `/api/state` `/api/cfg` `/api/briefing/play` `/api/ambient/toggle` `/api/alert/stop` `/api/sleep/csv` `/api/sleep/clear` `/api/logs` `/api/settings/backup` `/api/ari/cleanup` `/api/wifi/slot`(+delete·connect) `/api/scan` `/api/ota` `/api/ota/github` `/api/reboot` `/api/status/refresh`.
- **아리 구데이터 정리 (`POST /api/ari/cleanup`)**: `nvs_erase_all()` 금지 — 단일 네임스페이스 `"gonibot"`에서 아리 키 15개(`oai_key` `hotword` `alarms` `bg_on` `eye_theme` `tts_model` `tts_voice` `llm_prov` `gem_key` `groq_key` `tavily_key` `llm_model` `chk_date` `chk_bits` `prof_ok`)만 개별 `nvs_erase_key()`로 삭제하고 SD 아리 폴더(`archive` `sounds` `tts` `voice_memos` `bg`, `gonibot_prices.json`, `gonibot_secrets.enc`, 프로필·기억·호출 캐시 파일)만 재귀 삭제합니다. 집 Wi-Fi 슬롯·회전·시각·수면 기록·v2 설정은 보존.
- **status_client (`briefing_date` 추가)**: Gist `gonibot-status.json`의 `briefing_text`·`briefing_audio_url`·`briefing_date`·`ntfy_topic`을 받습니다. 오늘(KST) 날짜 브리핑일 때만 기상 낭독. `archive_store`·시세 폴링 의존 제거.
- **물리 버튼**: `+/KEY`(GPIO18)·`BOOT/-`(GPIO0) 짧게 볼륨 ±10(OSD), `PWR`(GPIO16)·AXP2101 PKEY 짧은 누름 = 알림/브리핑 재생 중단·팝업 닫기. 알림·브리핑이 없을 때는 아무것도 하지 않음(백색소음 유지).
- **검증**: `scratch/gonibot-check/check.sh` (zig cc + LVGL 9.6.1 + IDF 스텁, 새 17소스 경고 0) + `v200_test.py` (수면 점수 순수 함수 단위 시험, gzip 무결성, HTML↔서버 API 경로 일치, 핸들러 26개, NVS 삭제/보존 키, 삭제 모듈 잔재 0, 태스크 스택 내부 SRAM).
- **변경 파일**: 삭제 17모듈(34파일), 신규 `csi_motion`·`brief_player`·`ntfy_rx`(.c/.h), 재작성 `main.c`·`ui.c/.h`·`deskclock.c/.h`·`sd_store.c/.h`·`status_client.c/.h`·`web_server.c`·`web/index.html`(+.gz), 수정 `app_config.h`·`CMakeLists.txt`·`sdkconfig.defaults`·`VERSION`, 문서 `README.md`·`ARCHITECTURE.md`·`RELEASE_NOTES.md`·`docs/index.html`.

## 고니봇 v0.9.14 — 음성 알람 설정·확인 응답 (`네, 알겠습니다.` → 저장 확인 → `알람 설정해 뒀습니다.`) · 호출어·버튼/[녹음] 녹음 공통

- **원인**: 2026-12-21 저녁 "내일 아침 7시 50분 알람"이라고 말했는데 "녹음 저장" 안내만 나오고 `홈 → 알람 · 타이머`에 알람이 없었습니다. `do_record_cmd()`의 `from_wake == false` 경로(KEY3 `+/KEY` 길게·화면·웹 [녹음] 버튼)는 STT 결과를 메모로만 저장하고 알람 처리를 하지 않았고, 호출어("아리야") 경로도 AI가 `[ALARM_SET]` 태그를 돌려줘야만 `alarm_handle_tag()`로 이어졌습니다. 또 `add_common()`은 NVS 저장 실패를 무시하고 슬롯 번호를 돌려줘 "맞출게요"(미래형) 문구만 말했습니다.
- **알람 설정 공통 경로 (`voice.c` `try_voice_alarm_set`)**: STT 문장을 `alarm_voice_parse_set()`으로 보수적으로 판정해 명확한 알람·타이머 설정이면 AI 채팅을 거치지 않고 ① **`"네, 알겠습니다."`** 먼저 재생(SD TTS 캐시 문구) → ② `alarm_add_abs`/`alarm_add_timer`(NVS 커밋 포함) + `alarm_confirm_slot()` 슬롯 확인 → ③ **성공이 확인됐을 때만** **`"○○시 ○○분 알람 설정해 뒀습니다."`**(타이머 `"10분 타이머 설정해 뒀습니다."`) → ④ 실패(시각 파싱 실패·`timesync_valid()` false·슬롯 8개 꽉 참·NVS 저장 실패·확인 실패)면 **`"알람 저장에 실패했습니다. 웹에서 확인해 주세요."`** 그대로. 호출어 감시용 STT 게이트(v0.9.13)는 이 본 명령 경로를 막지 않습니다.
- **화면·로그·파서 (`alarm.c/.h`, `app_config.h`)**: 화면 `ui_voice_qa`에 **`알람 설정 완료: 07:50`**(타이머 `타이머 설정 완료: 10분`) / `알람 저장 실패: 사유`, SD 로그 `[ALARM] 음성 설정 OK 07:50 — …`·`음성 설정 FAIL 사유`. `ALARM_VOICE_PURE` 파서가 `"내일 아침 7시 50분 알람"`→다음 날 **07:50**, `"7시 반 알람 맞춰줘"`→07:30, `"오전 8시 알람 맞춰줘"`, `"오후 3시 20분 깨워줘"`→15:20, `"19시 30분"`(24시간제), `"10분 뒤 타이머"`→600초를 해석하고 단순 메모 **`"내일 삼겹살 발주"`**·취소·질문·과거 회상은 비매칭(`ALARM_VOICE_NONE`)입니다. AI `[ALARM_SET]/[ALARM_TIMER]` 태그 경로도 같은 완료/실패 문구와 "네, 알겠습니다." 선응답·`알람 설정 완료: HH:MM` 화면으로 통일했습니다.
- **검증**: `check.sh` 통과 + 신규 `scratch/gonibot-check/v0914_test.py` — `ALARM_VOICE_PURE` 실제 소스로 22개 파싱 시나리오(내일 아침 7시 50분·7시 반·오전 8시·오후 3시 20분·19시 30분·타이머·비명령 21개), `ALARM_VOICE_COMMIT` 실제 소스로 저장 성공/NVS 실패/슬롯 꽉 참/확인 실패/해석 실패 5종 분기, 호출어·버튼 공통 호출 위치와 응답 순서·SD 로그·화면 문구 계약, 버전·문서 검사. v0.9.13 이하 기능은 그대로입니다.
- **변경 파일**: `VERSION`, `main/app_config.h`, `main/alarm.c`, `main/alarm.h`, `main/voice.c`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

## 고니봇 v0.9.13 — 웹 4탭 정리 · PANIC(4) 스택 여유·에러 경로 방어 · 호출어 확인 STT 시간당 상한(총 20회·유료 4회)

- **웹 4탭 정리**: `main/web/index.html` 헤더 아래에 sticky 탭 바(`홈` / `화면·소리` / `기억·SD` / `설정`, 선택은 `localStorage['gonibot_tab']`)를 두고 20개 카드를 `data-tab`으로 묶었습니다. 홈 맨 위는 `상태` → `음성메모 · "아리야" 호출어`(호출어 ON/OFF 옆 **로그 다운로드** `/api/sd/log?dl=1` · 상한 상태 한 줄 `#hotGate`), 그 아래 `소리 · 아침 브리핑`·`알람 · 타이머`·`마감·납품 알림`. 기존 카드 20개·DOM ID 177개·JS 핸들러·`/api/*` 호출은 100% 그대로이고, 길게 늘어선 개발 설명 10곳은 `<details class="help"><summary>자세히 보기</summary>…</details>`로 접었습니다(내용은 삭제하지 않음).
- **PANIC(4) 조사·방어**: 실기 2026-12-21 20:04 `v0.9.12`에서 `PANIC(4)`가 두 번 연속(`STT OK` 직후·`GOT_IP` 9초 뒤) 났습니다. SD 로그에는 리셋 원인만 남아 백트레이스가 없어 근본 원인은 단정하지 않고, 점검에서 확인된 결함을 고쳤습니다 — ① `wakecache` 태스크가 6,144B 스택에서 호출 응답 TTS(TLS 핸드셰이크)를 직접 받던 것 → **10,240B**, ② `voice` 태스크 10,240B → **12,288B**(status와 같은 TLS 여유), ③ `stt_http_once()`가 WAV 쓰기 실패가 타임아웃(`-1`)·상대 끊김(`-80`)일 때 `esp_http_client_fetch_headers()`로 죽은 연결을 다시 붙잡지 않음.
- **호출어 확인 STT 과금·폭주 상한**: 실기 로그에서 매장 소음에 반응해 **호출어 인정 0회**인 채로 1시간에 OpenAI 유료 STT를 180여 회(전체 214회) 호출하던 것을, 호출어 모니터의 STT에만 게이트(`HOTWORD_GATE_PURE`, `HOTWORD_STT_*`)를 걸어 막았습니다 — 연속 미인정 시 간격 **8초→45초**(+4초씩), STT 실패 뒤 15초, **OpenAI 유료 직행(Groq 키 없음·60분 쿨다운)이면 30초→180초**, **1시간 창 상한 총 20회·유료 4회**(닿으면 창이 끝날 때까지 휴식, 호출어 인정 시 연속 0). VAD도 가게 소음 문턱 `noise×3+40 → noise×4+60`(346→468, 집 하한 170 그대로)·`VOICE_WAKE_LOUD_FRAMES 2→3`으로 조정했습니다. 본 명령(호출 성공 뒤 질문·버튼·웹 녹음·알람 음성 끄기)은 그대로입니다. → 하루 10시간 매장에 켜 둬도 호출어 확인 STT 최대 **200회**(20×10시간), 그중 OpenAI 유료 최대 **40회**(4×10시간).

### 실기 로그 증거 (v0.9.12, 2026-12-21 19:17~20:04, 가게 `KT_GiGA_8D24`)
```
2026-12-21 19:17:00 [AI] Groq STT 3회 연속 실패(HTTP 429) — 60분 동안 건너뛰고 OpenAI로 직행
2026-12-21 19:24:02~20:00:55 [AI] STT OK openai 1.6~2.2s HTTP 200 … (거의 5~15초 간격, 호출어 인정 0회)
2026-12-21 20:04:08 [AI] STT FAIL openai 16063ms HTTP -1 — 음성 전송 실패 (1024/30124바이트, write=-1) errno=0 [TIMEOUT/ESP_FAIL]
2026-12-21 20:04:08 [WAKE] 호출어 확인 STT 실패 (0.9s): 음성 전송 실패 (1024/30124바이트, write=-1) errno=0 [TIMEOUT/ESP_FAIL]
2026-12-21 20:04:17 [AI] STT OK openai 1654ms HTTP 200
2026-12-21 20:01:30 [BOOT] 준비 완료 v0.9.12 · 리셋 원인 PANIC(4)
2026-12-21 20:01:36 [WIFI] 연결됨 SSID=KT_GiGA_8D24 IP=172.30.1.58 RSSI=-55
2026-12-21 20:01:45 [BOOT] 준비 완료 v0.9.12 · 리셋 원인 PANIC(4)   ← GOT_IP 9초 뒤 또
```
(20:01:30~20:01:57 시각은 SNTP 동기화 전 NVS 복원 시계라 실제보다 약 3분 느립니다.)

### 1. PANIC(4) 점검 범위와 결론 (확인된 결함 vs 방어 조치)
- **점검한 곳**: `audio.c` `stt_http_once()`·`audio_stt_wav()`·`http_write_all_ex2()`(1,024B 조각)·`http_read_body()`·`http_fetch_headers_retry()`·`esp_http_client_cleanup()` 오류 반환 경로(ESP-IDF 5.5.5 `esp_http_client.c`·`esp_transport_ssl.c`·`etls` 소스 대조), `voice.c` `hotword_monitor_loop()`·`voice_task` 스택(호스트 -O2 컴파일 근사 `voice_task` 프레임 2,088→2,120B, `do_record_cmd` 1,336·`stt_http_once` 856·`audio_stt_wav` 376B 그대로), `main.c`·`status_client.c`·`weather.c`·`wifi_mgr.c` GOT_IP 직후 경로.
- **확인된 결함(수정)**: ① `wake_cache_task`("wakecache")는 캐시 파일이 없을 때 `wake_reply_fetch()`→`audio_tts_wav_buffer()`로 **TTS TLS 핸드셰이크를 6,144B 스택에서** 했다 — v0.9.7 `ttspair`가 같은 경로에 8,192B("TLS·HTTP 핸드셰이크 여유")를 준 것과 맞지 않는 스택 오버플로 위험 → `10240`. ② `voice` 10,240→12,288B. ③ `stt_http_once()`의 WAV 전송 실패 사유 확인용 `esp_http_client_fetch_headers()`가 타임아웃(`write=-1`)·상대 끊김(`write=-80`)일 때도 불려 이미 죽은 소켓을 다시 기다릴 수 있었다 → 그 두 경우는 생략.
- **방어로 남긴 것**: `voice` 스택 +2KB는 PANIC 두 건이 모두 호출어 STT(전송/핸드셰이크) 시간대에 났기 때문이며, **백트레이스가 없어 직접 원인으로 단정하지 않습니다**. 그 밖에 `esp_http_client_cleanup()`은 연결 실패(state INIT)에서도 안전함(`base_close`·`esp_tls_conn_destroy(NULL)`은 -1 반환)을 IDF 소스로 확인해 코드 변경 없음. v0.9.10 `WIFI_PS_NONE`·v0.9.11 큐 확인·v0.9.12 청크 읽기/쓰기에서는 새 결함을 찾지 못했습니다.
- **다음에 같은 일이 나면**: 시리얼 로그(`idf.py monitor` 또는 USB 연결)로 "A stack overflow in task …" / Guru Meditation 백트레이스를 받으면 원인 태스크를 특정할 수 있습니다. `/api/info.voice.stack_free`로 voice 태스크 잔여 스택(바이트)을 계속 볼 수 있습니다.

### 2. 호출어 확인 STT 게이트 (main/voice.c `HOTWORD_GATE_PURE`, main/app_config.h `HOTWORD_STT_*`)
- **게이트 규칙**: `hw_gate_check()`가 매 호출어 후보 직전에 ① 1시간 창 상한(`calls ≥ 20` 또는 `paid ≥ 4` → `HW_GATE_LIMIT`, 창 끝까지 휴식) ② `next_ok_us` 전(`HW_GATE_WAIT`) ③ 허용(`HW_GATE_OK`)을 판정. 막히면 후보 캡처·STT를 아예 하지 않고 프레임 읽기(마이크 게이지)만 계속합니다.
- **간격·백오프 (`hw_gate_gap_ms`)**: 무료/일반 = `8초 + 4초×(연속−1)` 상한 45초, 실패 시 최소 15초. OpenAI 유료 직행 = `30초 + 15초×(연속−1)` 상한 180초, 실패 시 최소 45초. `ok && woke`(호출어 인정)면 `streak=0`, 미인정·실패는 `streak++`.
- **유료 판정**: `audio_stt_hotword_paid_now()`(OpenAI 키 있음 && (Groq 키 없음 || `stt_groq_skip_now()` 쿨다운 중))으로 호출 전 예약 카운트, 호출 뒤 `audio_stt_last_paid()`(Groq 실패→OpenAI 폴백에서 `true`)로 예상과 다르면 `paid++` 보정 → **유료는 1시간 창에 최대 4회**를 넘지 않습니다.
- **VAD**: `VOICE_VAD_NOISE_MULT 3→4`, `VOICE_VAD_NOISE_ADD 40→60` (실기 가게 바탕 소음 ~102 → 문턱 448~468, 집 유휴 17 → 최소값 170 그대로), `VOICE_WAKE_LOUD_FRAMES 2→3`(90ms 연속). `VOICE_VAD_MIN_RMS 170`·`VOICE_STT_MIN_PEAK 180`·`contains_wake_word()` 목록·`WAKE_COOLDOWN_MS 800`은 그대로(집 원거리 호출 유지).
- **상한 계산(하루 10시간 매장)**: 1시간 창 = 20회(그중 유료 4회) → **총 최대 200회(유료 최대 40회)**. 첫 창은 첫 호출에서 1시간을 세므로 실제로는 더 적습니다. Groq(무료)가 정상이면 유료는 0회이며, Groq 429로 3연속 실패 뒤 60분 쿨다운에 들어가면 그 시간은 유료 직행 강한 백오프 + 유료 상한 4회가 적용됩니다.

### 3. 웹 4탭 정리 (main/web/index.html)
- 탭 바: `홈`(상태 / 음성메모·"아리야" 호출어 / 소리·아침 브리핑 / 알람·타이머 / 마감·납품 알림) · `화면·소리`(화면 모드 / 눈 표정 테스트 / 화면 방향·자동 회전 / 스피커 음질·성우 / 커스텀 효과음·알람음) · `기억·SD`(아리 장기 기억 / 음성 메모(SD카드) / SD카드 활용(128GB) / TTS 오프라인 캐시 / 블랙박스 아카이브 / SD 이사) · `설정`(AI 엔진 설정 / Wi-Fi / 펌웨어 업데이트(OTA) / 기기).
- 홈 호출어 카드: `상시 호출어 "아리야": ON/OFF` 버튼 옆 **로그 다운로드** 링크, 그 아래 `#hotGate` 한 줄 — 예: `최근 1시간 호출어 확인 3/20회 · 유료 0/4 · 다음 확인 8초 후 (부팅 후 12회)`, 상한 휴식 중이면 `⏸ 상한 휴식, 약 32분 뒤 재개`.
- 검증: DOM ID 177개 전부 유지(새로 `tabBar`·`linkHotLogDl`·`hotGate` 3개 추가), `/api/*` 호출 유지, `<script>` esprima 문법 검사 통과, HTML 태그 짝 검사 통과, 원문 텍스트 손실 0(버전 표기 v0.9.3→v0.9.13만 변경).

### 검증
- `scratch/gonibot-check/check.sh` 통과(31개 C 파일 + CMake 소스 목록).
- 호스트 단위 시험 19종 전부 통과 — 기존 18종 + 신규 **`v0913_test.py`**: `HOTWORD_GATE_PURE` 실제 소스를 컴파일해 미인정 백오프(8→12→…→45초)·호출어 인정 시 연속 0·STT 실패 15초·유료 직행(30→45→…→180초)·Groq 폴백 보정(유료 +1)·시간당 상한 20회/유료 4회·1시간 창 롤·`paid` 상한 시 추가 호출 거절을 실행 검증하고, `HOTWORD_STT_*` 상수·VAD 상수·`voice`/`wakecache` 스택·`/api/info` 필드·index.html 4탭(카드 20개·`data-tab`·`localStorage`·`details.help` 10곳·`#hotGate`·`linkHotLogDl`)·문서·이전 버전 보존을 검사. 기존 v0912 시험의 버전 고정(`VERSION == 0.9.12`, docs 태그 v0.9.12)만 이후 버전에서도 통과하도록 완화.
- 실기 확인 체크리스트: ① 상단 4탭 전환·새로고침 후 선택 탭 유지 ② 홈 호출어 카드 `#hotGate` 한 줄과 `로그 다운로드` ③ 배경음 많은 가게에서 호출어 확인 간격이 점점 벌어지고 `[WAKE] 호출어 아님 — 다음 확인 N초 뒤 …`가 남는지 ④ "아리야" 호출·명령은 그대로 되는지.

## 고니봇 v0.9.12 — TTS 응답 `HTTP_RX_CHUNK 4096` 조각 읽기·`-ESP_ERR_HTTP_EAGAIN` 재시도 · STT 전송 `HTTP_TX_CHUNK` 1024·`errno=%d` 로그

실물 v0.9.11 SD 로그(2026-12-20 10:33~10:58, 집 `U+NetDA33`·가게 `KT_GiGA_8D24` 공통)에서 두 가지 네트워크/전송 버그가 드러났습니다 — ① TTS 응답이 `3,327B`·`12,927B`·`38,972B`·`54,187B`처럼 중간에서 `TTS 응답 수신 실패`로 끊기고(`10:57:23~10:58:05` `[TTS] 수신 FAIL` 5회 중 성공은 `76KB` 1회뿐) ② STT 전송이 `4096/N바이트, write=-1`로 약 16초 만에 실패(10:27~10:56 수십 차례, `write=-80` 포함)한 것입니다. 둘 다 **응답/요청을 한 번에 통째로 읽고 쓰던 것**이 뿌리였습니다.

- **TTS 응답 읽기 — `HTTP_RX_CHUNK 4096` · EAGAIN 일시 상태 재시도 · 1회 재시도**: `main/audio.c`의 `audio_tts_wav_buffer()`가 2.5MB 버퍼를 통째로 `esp_http_client_read(cli, dst+got, cap-got)`에 넘기던 것을, **순수 함수 `http_read_body()`(`HTTP_READ_PURE`)**로 분리해 `HTTP_RX_CHUNK(4,096B)` 상한 조각으로만 읽습니다. ESP-IDF 5.5.5 `esp_http_client_read()`는 요청 길이가 찰 때까지 안에서 `esp_transport_read`를 반복하는데, **TLS 레코드가 TCP 조각 여러 개로 나뉘어 도착하면 `mbedtls_net_recv()` EAGAIN → `MBEDTLS_ERR_SSL_WANT_READ` → `ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT(0)`으로 바뀌어 `-ESP_ERR_HTTP_EAGAIN`(-0x7007)을 돌려줍니다.** v0.9.11은 `r<0`을 전부 치명 오류로 보고 중단했지만, 이제 EAGAIN은 같은 연결로 최대 `HTTP_RX_EAGAIN_RETRY_MAX`(2)회 다시 읽고, 그래도 실패하면 `[TTS] 수신 FAIL — … (r=%d errno=%d complete=%d, %uB, %dms)`로 **정확한 r·errno·`esp_http_client_is_complete_data_received()`**를 남깁니다. 수신 실패(r<0)면 150ms 뒤 **1회만** 자동 재시도(`TTS_RX_ATTEMPTS 2`, 무한 루프 금지)하고, 2회 모두 실패하면 `수신 FAIL`을 남깁니다.
- **HTTPS 전송 — `HTTP_TX_CHUNK` 4096 → 1024 · `errno=%d` 로그**: `http_write_all_ex2()`가 조각을 **1,024B**(lwIP MSS 1,460B·mbedTLS 레코드보다 작게)로 보내고, `esp_http_client_write()` **직후의 `errno`를 캡처**해 STT 실패 사유(`음성 전송 실패 (n/N바이트, write=-1) errno=11 [TIMEOUT/ESP_FAIL]`)와 TTS 요청 전송 실패(`OpenAI TTS 요청 전송 실패 (write=%d errno=%d)`)에 남깁니다. ESP-IDF 기본 lwIP `TCP_SND_BUF_DEFAULT` 5,760B에 요청 머리말(~500B)+4,096B TLS 레코드(`MBEDTLS_SSL_OUT_CONTENT_LEN` 4,096)가 거의 차 두 번째 레코드부터 막히던 것이 `4096/N` 패턴의 원인이었습니다.
- **헤더·다른 응답 읽기 같은 뿌리 수정**: `esp_http_client_fetch_headers()`가 `-ESP_ERR_HTTP_EAGAIN`을 돌려주면 상태 코드가 `-1`로 남아 `10:57:56 [TTS] HTTP FAIL -1`로 실패하던 것을 `http_fetch_headers_retry()`(최대 2회 재시도, 실패 시 `헤더 수신 실패 r=… errno=…`)로 고쳤고, `tts_pair_task`(1.5MB 미리받기)·`audio_play_wav_url`(2.5MB WAV URL)·`chat_http_call_to`(32KB 채팅 응답)·`stt_http_once`(STT 응답)의 `esp_http_client_read`도 모두 `http_read_body()`를 쓰도록 바꿨습니다(미리받기 취소는 `tts_pair_read_cancelled` 콜백으로 유지).

### 실기 로그 증거 (v0.9.11, 2026-12-20 10:57~10:58)
```
2026-12-20 10:57:23 [TTS] 수신 FAIL — TTS 응답 수신 실패 (3327B, 3728ms)
2026-12-20 10:57:30 [TTS] 수신 FAIL — TTS 응답 수신 실패 (54187B, 5839ms)
2026-12-20 10:57:31 [TTS] 수신 FAIL — TTS 응답 수신 실패 (38972B, 2707ms)
2026-12-20 10:57:39 [TTS] 수신 FAIL — TTS 응답 수신 실패 (54187B, 3061ms)
2026-12-20 10:57:48 [TTS] 수신 FAIL — TTS 응답 수신 실패 (12927B, 4203ms)
2026-12-20 10:57:56 [TTS] HTTP FAIL -1 — 2827ms
2026-12-20 10:58:05 [TTS] 수신 OK 76KB 3751ms
2026-12-20 10:57:46 [AI] STT FAIL groq 16264ms HTTP -1 — 음성 전송 실패 (0/19244바이트, write=-1) [TIMEOUT/ESP_FAIL]
2026-12-20 10:58:04 [AI] STT FAIL openai 17812ms HTTP -1 — 음성 전송 실패 (8192/19244바이트, write=-80) [NET_CONN_RESET]
… 10:27~10:56 STT FAIL 수십 차례: 4096/27244·4096/41644·4096/30124바이트, write=-1, 전부 ~16.07초
```

### 1. 원인 (ESP-IDF 5.5.5 소스 확인)
- **수신 실패(54187B 등)** — `esp_http_client_read(client, buffer, len)`은 `len`이 찰 때까지 `esp_transport_read(…, buffer_size_rx=4,096)`를 **안에서 반복**합니다. `transport_ssl.c`의 `ssl_read()`는 `poll_read`가 readable로 본 뒤 `esp_tls_conn_read()` → `mbedtls_ssl_read()`가 `MBEDTLS_ERR_SSL_WANT_READ`를 돌려주면(비블로킹 `mbedtls_net_recv()`가 TLS 레코드 나머지를 `EAGAIN`으로 기다릴 때) 이를 `ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT(0)`으로 바꿉니다. 그러면 `esp_http_client_read()`는 ① 이번 호출에서 이미 읽은 `ridx>0`이면 **그만큼만 양수로 반환**(부분 읽기) ② `ridx==0`이면 **`-ESP_ERR_HTTP_EAGAIN`(-0x7007)**을 반환합니다. v0.9.11은 `r<0`이면 무조건 실패로 보고 `got`을 버렸습니다. 5회의 실패 지점(3,327·12,927·38,972·54,187B)이 `76KB` 응답 안의 임의 위치인 것, 경과 시간이 2.7~5.8초로 짧은 것(45초 `timeout_ms` 타임아웃이 아님)이 이 경로와 맞습니다. `54,187B`가 두 번 나온 것은 서로 다른 문구(테스트 멘트 1 vs 호출 응답 `네, 주인님! 말씀하세요.`)의 요청이었으므로 문구 길이 경계는 아니고, 서버가 첫 데이터를 보내는 지점(또는 TCP 조각 경계)이 같았던 것으로 **추정**합니다(v0.9.11은 `r`·`errno`를 남기지 않아 로그만으로는 확정 불가 — v0.9.12부터 `r`·`errno`·`complete`를 남깁니다).
- **`HTTP FAIL -1`** — `esp_http_client_fetch_headers()`가 헤더를 다 받기 전에 같은 일시 상태(`ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT` → `-ESP_ERR_HTTP_EAGAIN`)로 돌아오면 `status_code`가 `-1`로 남습니다. `tts_http_open_buf()`는 반환값을 버리고 상태 코드만 보아 `HTTP -1` 실패로 처리했습니다.
- **전송 실패(4096/N, ~16.07초)** — `esp_mbedtls_write()`는 `MBEDTLS_SSL_OUT_CONTENT_LEN`(ESP-IDF 기본 4,096B) 단위로 TLS 레코드를 만들고, `ssl_write()`는 보내기 전 `poll_write`(`select`, `timeout_ms=20000`)로 소켓이 쓰기 가능하기를 기다립니다. lwIP 기본 `TCP_SND_BUF_DEFAULT`는 **5,760B**라 요청 머리말(~500B)+첫 4,096B 레코드(~4,125B)가 버퍼를 거의 채우고, 두 번째 4,096B 레코드부터 송신 버퍼가 빌 때까지(또는 연결 오류 `write=-1`/`-80`까지) 막힙니다. `1,024B` 조각은 TLS 레코드(~1,053B)·MSS(1,460B)보다 작아 버퍼에 여유가 있습니다.

### 2. 수정 (`main/audio.c`만 — 최소 수정)
- **`HTTP_READ_PURE` 신규**: `#define HTTP_RX_CHUNK 4096`, `#define HTTP_RX_EAGAIN_RETRY_MAX 2`, `http_read_body(cli, dst, cap, &got, &info, cancel_fn, ctx)`. 요청 크기는 `min(HTTP_RX_CHUNK, cap-got)` — **`cap`이 2.5MB여도 `esp_http_client_read()`에는 4,096B만** 넘깁니다. `-ESP_ERR_HTTP_EAGAIN`은 연속 2회까지 재시도(진행하면 횟수 초기화), 그 밖의 `r<0`은 실패로 `info.r`·`info.err`·`info.complete = esp_http_client_is_complete_data_received(cli)` 기록, `r==0`은 끝, `got==cap`은 `capped`. 취소 콜백은 조각마다 확인합니다(미리받기 `tts_pair_read_cancelled` → `s_pair_cancel || play_abort()`, v0.9.7 취소 동작 유지).
- **`audio_tts_wav_buffer()`**: `TTS_RX_ATTEMPTS 2` 루프 — `http_read_body()`로 읽고, `r<0` 실패면 150ms 뒤 **1회만** 다시 시도. 첫 실패는 `[TTS] 수신 재시도 — … (r=%d errno=%d complete=%d, %uB, %dms)`, 2회 모두 실패면 `[TTS] 수신 FAIL — TTS 응답 수신 실패 (2회 시도) (r=%d errno=%d complete=%d, %uB, %dms)`. WAV가 아닌 응답도 같은 형식으로 `수신 FAIL`을 남깁니다.
- **`http_write_all_ex2()` + `HTTP_TX_CHUNK 1024`**: `errno=0` → `esp_http_client_write(cli, data + sent, chunk)` → **직후 `errno` 캡처** → 실패 시 `sent_out`·`last_w_out`·`errno_out`. 기존 5인자 `http_write_all_ex()`는 그대로 감싸므로 `http_write_all()` 호출부(TTS·채팅·ntfy)는 무변경. `stt_http_once()`의 머리·WAV·마무리 전송에서 `errno=%d`를 사유에 덧붙이고(v0.9.11 `[오류 이름]` 유지), `tts_http_open_buf()`의 전송 실패 사유에도 `write=%d errno=%d`를 남깁니다. 스택 배열 없음(포인터 산술만 — voice 태스크 10KB 스택 무변경).
- **`http_fetch_headers_retry()`**: `-ESP_ERR_HTTP_EAGAIN`이면 최대 `HTTP_HDR_EAGAIN_RETRY_MAX`(2)회 다시 읽고, 헤더 실패(`status<=0`)면 `[TTS] HTTP FAIL -1 — …ms 헤더 수신 실패 r=… errno=…`로 남깁니다. `tts_http_open_buf()`·`stt_http_once()`·`chat_http_call_to()`·`http_get_open()`에 적용.
- **다른 `esp_http_client_read` 호출처**: `tts_pair_task()`(미리받기 1.5MB)·`audio_play_wav_url()`(2.5MB)·`chat_http_call_to()`(최대 32KB 응답)·`stt_http_once()`(STT 응답) 모두 `http_read_body()`로 통일. `src_read()`의 HTTP 경로는 쓰이지 않는 스트리밍 경로라 그대로 두었고, `tts_http_open_buf()`의 오류 본문 읽기(255B)·`audio_ntfy_send()`(128B)는 한 조각 이하라 그대로입니다.
- **확인만 하고 그대로 둔 설정**: `tts_http_open_buf()` — `is_async`는 `memset`으로 false(비동기 아님), `keep_alive_enable=false`(요청마다 새 연결), `disable_auto_redirect=false`·`max_redirection_count=5`(open 경로에선 200이 아니면 실패로 처리 — api.openai.com은 리다이렉트 없음), `timeout_ms=45000`, `buffer_size=buffer_size_tx=HTTP_BUF(4096)`. `stt_http_once()` — `timeout_ms=20000`, `buffer_size=buffer_size_tx=HTTP_BUF(4096)`, `HTTP_BUF=4096`. `buffer_size_tx`는 요청 머리말 버퍼라 TLS 레코드 크기와 무관하며 4KB로 충분합니다.

### 검증
- `scratch/gonibot-check/check.sh` 통과(CMake 소스 목록 포함).
- 호스트 단위 시험 18종 전부 통과 — 기존 17종 + 신규 **`v0912_test.py`**: `HTTP_READ_PURE` 실제 소스를 호스트에서 컴파일·실행해 부분 읽기 누적·매 호출 `≤ 4,096B`·`got==cap` 상한·`r=-1/errno=104` 즉시 실패·`-ESP_ERR_HTTP_EAGAIN` 재시도 성공/소진 시 상한·취소 콜백·2.5MB 버퍼(76KB 응답 부분 조각 + 2.5MB 채움 시뮬레이션)를 확인하고, `HTTP_WRITE_PURE`를 `HTTP_TX_CHUNK 1024`로 실행해 1,024B 초과 호출 0회·`errno_out` 캡처·부분 쓰기·중간 실패를 확인. 소스 계약(`[TTS] 수신 FAIL` r·errno·complete, 1회 재시도 `TTS_RX_ATTEMPTS 2`, `errno=%d` 로그, `http_fetch_headers_retry`, 다른 호출처 통일, cfg 값, 문서) 검사.
- 실기 확인 체크리스트: ① `테스트 멘트 재생` 두 문구가 소리 나는지 ② 실패 시 `[TTS] 수신 FAIL … (r=… errno=… complete=…)`와 `수신 재시도`가 남는지 ③ "아리야"호출·명령 STT가 `STT OK`로 이어지고 실패 시 `음성 전송 실패 (n/N바이트, write=… errno=…)`로 남는지.

## 고니봇 v0.9.11 — `[TTS]` SD 로그 완비 · `테스트 멘트 재생` 즉시 실행 · Groq `HTTP 429` 60분 쿨다운

실물 v0.9.10 로그에서 Wi-Fi 절전 해제(`WIFI_PS_NONE`)로 STT가 대부분 `HTTP 200`으로 회복된 것을 확인했고, 남은 두 증상 — ① `테스트 멘트 재생`이 대부분 무음(어쩌다 한 번만 소리)이고 SD 로그에 `[TTS]`가 한 줄도 없음 ② Groq 무료 티어 `HTTP 429`가 매 호출 1.4~4초를 버린 뒤 OpenAI로 폴백 — 을 고친 최소 수정 판입니다.

- **`[TTS]` SD 로그 완비**: `main/audio.c`의 `tts_speak_impl()` · `tts_http_open_buf()` · `audio_tts_wav_buffer()` · `wav_stream_play()`가 결과를 빠짐없이 `sd_log("TTS", …)`로 남깁니다 — 캐시 히트 `캐시 OK <key> (<KB>KB, <ms>ms)`, 성공 `OK <model>/<voice> prep=<ms>ms <KB>KB`, 실패 `FAIL <model>/<voice> <ms>ms — <사유>`(HTTP 코드·버퍼 부족·`played_frames=0`·연결 실패 포함), 중단 `ABORT <stage> <ms>ms`. `voice.c` `CMD_TTS_TEST`는 `테스트 시작 phrase=N 대기=<ms>ms` / `테스트 OK·FAIL·ABORT`를 남깁니다.
- **`테스트 멘트 재생` 즉시·확실한 재생**: 원인은 ① `capture_pcm()`이 녹음(호출어 접수 4초 대기·후속 청취 5초 대기) 중 큐에 들어온 다른 명령을 버리던 것(“그 밖의 명령은 녹음 중에는 버린다”) ② `voice` 태스크가 한 줄이라 `hotword_monitor_loop()`의 호출어 후보 캡처(최대 1.3초)와 호출어 STT(정상 1.6~2.5초, 실패 시 최대 20초 — 실기 로그에서 16~20초 실패가 반복) 동안 `CMD_TTS_TEST`가 묻히던 것 ③ Groq 429 폴백 1.4~4초 추가. 이제 `capture_pcm()`은 다른 명령을 버리지 않고 녹음이 끝난 뒤 큐에 돌려놓고(말이 없을 때 테스트 요청이 오면 듣기를 바로 접음), 호출어 후보 캡처 루프·캡처 직후·`reopen` 300ms 전마다 큐를 확인해 명령이 있으면 STT를 건너뛰고 즉시 처리합니다. `CMD_TTS_TEST` 진입 때 `play_abort`를 NULL로 되돌리고, 명령 큐를 8→16칸으로 늘렸습니다. `web/index.html`의 `#btnAudioTest1`·`#btnAudioTest2` 응답(`ok:false`·`error`)은 기존 `postJson()`이 `#audioCfgMsg`에 그대로 표시합니다(확인).
- **Groq `HTTP 429` 60분 쿨다운 확대 + `write=-80` 점검**: Groq STT 3회 연속 실패의 스트릭에 `HTTP 429`(무료 한도 초과)가 있으면 **60분**(3,600,000ms) Groq를 건너뛰고 OpenAI `gpt-transcribe`로 직행합니다 — 일시 오류(`HTTP <= 0`, `5xx`, `408` 등)는 기존 5분(300,000ms). 쿨다운 로그의 분 표기도 실제 값(`60분`/`5분`)을 씁니다. 계산은 `STT_RETRY_PURE`의 `stt_groq_cooldown_ms()` 순수 함수로 분리했습니다. 실기 `write=-80`은 **`MBEDTLS_ERR_NET_CONN_RESET`(-0x0050)** — `mbedtls_net_send()`가 `write()`에서 `EPIPE/ECONNRESET`을 만난 값(상대가 연결을 끊음)이었고, 일시 상태 `MBEDTLS_ERR_SSL_WANT_WRITE`(-0x6880)와는 다릅니다. 같은 TLS 연결로 다시 써도 실패하므로 재시도하지 않았고, STT 실패 사유에 오류 이름(`[NET_CONN_RESET]`·`[TIMEOUT/ESP_FAIL]`·`[WANT_WRITE]`)을 덧붙이는 분류(`HTTP_WRITE_ERR_PURE`)만 넣었습니다.

v0.9.10 Wi-Fi 절전 해제·웹서버 keep-alive·`/api/info` 폴링 가드, v0.9.9 HTTPS 본문 4KB 청크, v0.9.8 스피커 EQ·TTS 모델/성우, v0.9.7 TTS 조각 미리받기·눈 테마 3종·자동 야간모드는 손대지 않았습니다.

## 고니봇 v0.9.10 — Wi-Fi 모뎀 절전 해제(`WIFI_PS_NONE`) · 웹서버 keep-alive·타임아웃 · `/api/info` 폴링 가드

실물 v0.9.8에서 `gonibot.local` → `ERR_CONNECTION_ABORTED`, IP 직접 접속 흰 화면 멈춤, `/api/info`가 전부 `-`로 멈추고 `.bin` OTA 업로드가 끊기던 문제를 고친 최소 수정 판입니다(신호 -43dB·배터리 65%로 양호).

- **Wi-Fi 절전 해제**: `main/wifi_mgr.c`가 `esp_wifi_start()` 직후 · `WIFI_MODE_APSTA` 전환 직후 · `IP_EVENT_STA_GOT_IP` 때마다 `esp_wifi_set_ps(WIFI_PS_NONE)`을 부르고 반환값을 ESP_LOG와 SD 로그 `[WIFI]`에 남깁니다 — ESP-IDF 기본 `WIFI_PS_MIN_MODEM`(DTIM 슬립)이 mDNS 응답·안드로이드 크롬 TCP·`.bin` 업로드 패킷을 놓치던 것이 1차 원인.
- **웹서버 keep-alive·타임아웃**: `httpd_config_t`에 `keep_alive_enable`(idle 10초·interval 5초·count 2) · `recv_wait_timeout 8` · `send_wait_timeout 10` · `lru_purge_enable` · `max_open_sockets 7`(유지, `CONFIG_LWIP_MAX_SOCKETS=16`)을 `web_httpd_tune()` 한 곳에 모았습니다. `/api/ota` 수신 루프는 `HTTPD_SOCK_ERR_TIMEOUT`을 연속 60회까지 계속 읽고, 실패 시 원인·받은 바이트를 SD 로그 `[OTA]`와 응답 JSON `detail`에 남깁니다.
- **웹 폴링 가드**: `web/index.html` `/api/info` 폴링에 `infoInFlight` 중복 방지 + `AbortController` 6초 타임아웃을 넣고, `.bin` 업로드 중(`uploading`)에는 모든 자동 폴링·자동 조회를 멈춥니다.

v0.9.9의 HTTPS 본문 4KB 청크·STT 폴백, v0.9.8 스피커 EQ·TTS 모델/성우·호출어 변형, v0.9.7 TTS 조각 미리받기·눈 테마 3종·자동 야간모드는 손대지 않았습니다.

## 고니봇 v0.9.9 — STT 대용량 WAV `write=-1`(16초 타임아웃) 근본 수정 · HTTPS 본문 4KB 청크 분할

실물 v0.9.8 SD 로그에서 호출어 확인·명령 STT의 WAV 업로드가 OpenAI·Groq 양쪽 모두 `write=-1 (0/96044바이트)`로 실패해 "아리야" 호출이 전부 끝나지 않았습니다.
원인은 **ESP-IDF HTTPS 클라이언트에 19,244~96,044B 본문을 한 번에 넘기던 것**이고, 공용 전송 함수 `http_write_all_ex()`가 본문을 **최대 4KB 조각으로 나눠 보내도록** 고친 핫픽스입니다.
v0.9.8의 스피커 EQ·TTS 모델/성우·호출어 변형·Groq→OpenAI 폴백, v0.9.7의 TTS 조각 미리받기·눈 테마 3종·자동 야간모드·`sd_log`는 손대지 않았습니다.

### 실기 로그 증거 (v0.9.8)
```
2026-12-20 07:00:26 [AI] STT FAIL groq 1398ms HTTP 429 — Rate limit reached for model `whisper-large-v3-turbo`
2026-12-20 07:00:28 [AI] STT OK openai 2235ms HTTP 200
2026-12-20 07:00:28 [AI] STT 폴백 OK — groq 실패(STT HTTP 429) → openai gpt-transcribe
2026-12-20 07:00:28 [WAKE] 호출어 감지: "아리야."
2026-12-20 07:00:52 [AI] STT FAIL openai 16495ms HTTP -1 — 음성 전송 실패 (0/96044바이트, write=-1)
2026-12-20 07:01:09 [AI] STT FAIL groq 16352ms HTTP -1 — 음성 전송 실패 (0/19244바이트, write=-1)
… (07:09:13까지 9회, 크기 19,244~96,044B, 16,080~16,946ms, 전부 write=-1)
```

### 1. 원인 (ESP-IDF 5.5.5 소스 확인)
- `main/audio.c` `http_write_all_ex()`가 남은 본문 전체를 `esp_http_client_write(cli, data + sent, len - sent)` **한 번에** 넘겼습니다. STT multipart는 머리말(약 600B)은 통과하고 WAV(19,244~96,044B)에서 항상 실패했습니다.
- ESP-IDF `esp_http_client_write()`는 `esp_transport_write()`로 넘긴 길이를 다 쓸 때까지 **안에서 루프**를 돌고, `ssl_write()` → `esp_tls_conn_write()` → `esp_mbedtls_write()`가 그 길이를 한 호출에 몰아 보냅니다. `esp_mbedtls_write()`는 `MBEDTLS_SSL_OUT_CONTENT_LEN`(ESP-IDF 기본 **4,096B**) 단위 TLS 레코드를 연달아 만들고, 한 번의 write가 lwIP 기본 `TCP_SND_BUF`(5,760B)를 훨씬 넘는 양을 밀어 넣습니다.
- 실패 반환값 `write=-1`은 ESP-IDF에서 **소켓 전송 실패**(`poll_write` select가 연결 오류 — 예: `Connection reset by peer` — 를 본 경우)입니다. 설정한 `timeout_ms = 20000`의 순수 select 타임아웃이면 `0`을 돌려주어 `write=0`으로 찍힙니다. ESP-IDF 이슈 #17675(큰 POST에서 `poll_write select error 104, errno = Connection reset by peer`)·Arduino-ESP32 PR #11865(TLS 본문을 4KB 조각으로 나눠 보내 `MBEDTLS_ERR_NET_CONN_RESET` 감소)와 같은 증상입니다.
- 9회 모두 **WAV 크기(19,244~96,044B)와 무관하게 16,080~16,946ms**로 일정했고 **OpenAI·Groq(서로 다른 서버) 양쪽**이 같았습니다 — 서버 응답이 아니라 클라이언트 쪽 TCP/TLS 연결이 그 사이 리셋·중단됐다는 뜻입니다(정확한 내부 타이머 상수는 실기 로그 레벨을 올려야 확정됩니다).
- 진단 문구의 `0/N바이트`는 `esp_http_client_write()`가 첫 호출에서 실패 반환만 돌려줘 내부 진행분을 알 수 없어 0으로 찍힌 값입니다(일부 구간은 실제로 나갔을 수 있음). 이제 4KB 조각마다 성공을 세므로 `12,288/19,244바이트`처럼 진행 상황이 그대로 보입니다.
- 덤으로 고친 것: `음성 전송 실패` 뒤 `esp_http_client_fetch_headers()`가 응답을 못 받으면 HTTP 상태가 `-1`로 남는데, v0.9.8 `stt_should_fallback()`은 `0`만 폴백 사유로 봐서 **Groq가 WAV 쓰기에서 실패하면 OpenAI로 넘어가지 않았습니다**. 이제 `status <= 0`(HTTP -1 포함)이면 폴백합니다.

### 2. 수정 (`main/audio.c`만 — 최소 수정)
- **`http_write_all_ex()` 4KB 청크**: `#define HTTP_TX_CHUNK 4096` · `const int chunk = (remain > HTTP_TX_CHUNK) ? HTTP_TX_CHUNK : remain;` · `esp_http_client_write(cli, data + sent, chunk)`. 한 번도 4,096B를 넘겨 호출하지 않습니다. 부분 쓰기(`w < chunk`)도 누적해 끝까지 보냅니다. **스택 배열 없음**(포인터 산술만 — voice 태스크 10KB 스택 무변경, 대형 지역 배열 금지).
- **공용 함수**: TTS·채팅·ntfy·STT multipart 모든 HTTPS POST가 `http_write_all()` → `http_write_all_ex()`를 함께 쓰므로 전 경로가 같이 안정화됩니다.
- **확인만 하고 그대로 둔 것**: `prefix`는 원래 정상이었고 실패는 항상 WAV에서만 났습니다. `Content-Length`는 `total = prefix_len + len + suffix_len`로 정확합니다. `timeout_ms = 20000`(호출어 확인·명령 공통, 정상 응답 1~3초), `buffer_size = buffer_size_tx = HTTP_BUF(4096)`로 청크 크기와 맞습니다. WAV 버퍼(`s_rec_buf`·`s_wake_buf`)는 PSRAM이지만 mbedtls가 레코드 버퍼로 `memcpy`해 읽으므로 별도 내부 RAM 복사 버퍼를 두지 않았습니다(내부 RAM 절약).
- **재시도 없음**: 같은 엔진으로 한 번 더 시도하면 실패 시 16초를 한 번 더 버리게 되므로 넣지 않았습니다. Groq 전송 실패(`status <= 0`)면 v0.9.8의 OpenAI 1회 폴백이 이제 동작합니다.
- **`stt_should_fallback()`**: `status <= 0 || 401 || 403 || 408 || 429 || >= 500` — 400 요청 오류는 여전히 폴백하지 않습니다.
- **검증·진단 문구 그대로**: `음성 전송 실패 (n/N바이트, write=…)`, `요청 머리 전송 실패`, `요청 마무리 전송 실패`, SD 로그 `AI`·`WAKE` 사유 기록.

### 검증
- `scratch/gonibot-check/check.sh` 통과(CMake 소스 목록 포함).
- 호스트 단위 시험 15종 전부 통과 — 기존 14종 + 신규 **`v099_test.py`**: `audio.c` `HTTP_WRITE_PURE` 구간(실제 `http_write_all_ex` 소스)을 호스트에서 컴파일·실행해 96,044B·38,764B·19,244B·100B·4,096B·4,097B·8,192B 입력 시 **esp_http_client_write()를 한 번도 4,096B 초과 호출하지 않음** 확인, 16,384B 초과 단일 호출에 -1을 돌려주는 가짜 write에서 **v0.9.8 패턴은 실패(write=-1, sent=0)하고 4KB 청크는 100% 성공**함을 증명, 부분 쓰기 누적·중간 실패 진단값·w=0·len=0 경계, `stt_should_fallback(-1)` 확장, 소스 계약(v0.9.8/v0.9.7 기능 보존 포함) 검사.
- v0.9.9 실기 확인 체크리스트: ① 반복해서 "아리야" → 명령을 말했을 때 SD 로그 `[AI] STT OK`(수백 ms~2초)와 웹 `들은 말`·답변이 나오는지 ② 실패가 나면 사유가 `음성 전송 실패 (n/N바이트, write=…)`로 **어느 조각에서 멈췄는지** 남는지 ③ Groq 429 뒤 `STT 폴백 OK … openai gpt-transcribe`가 이어지는지 ④ 긴 문장 답변(TTS)·시세 질문(채팅 본문 >16KB)·브리핑이 그대로 정상인지.

## 고니봇 v0.9.8 — 스피커 음질 소프트웨어 업그레이드(250Hz 저음 컷 EQ · 소프트 리미터) · TTS 모델·성우 선택

실물 v0.9.7에서 사용자가 "아리가 기본적인 스피커가 성능이 안 좋아서 그러는 건가? 소리가 별로 마음에 안 들어. 이거 소프트웨어적으로 어떻게 해결 안 돼?"라고 해서,
**초소형 1W 내장 스피커에서 웅웅거림·탁함·거친 찌그러짐을 줄이고 목소리를 또렷하고 부드럽게** 만드는 소프트웨어 음질 튜닝과 TTS 모델·성우 선택을 한 판에 넣었습니다.
v0.9.7의 TTS 조각 미리받기·순차 폴백, 눈 테마 3종, 자동 야간모드, `sd_log` 수정 등 기존 기능은 건드리지 않았습니다.

### 1. 스피커 저음 컷 EQ + 가벼운 프레즌스 + 소프트 리미터 — 기본 ON (`main/audio.c`, `main/audio.h`, `main/app_config.h`)
- **원인**: 초소형 1W 스피커는 250Hz 이하 저음을 제대로 재생하지 못해 콘이 필요 이상 떨리고, 그 성분이 웅웅거림·탁함·찌그러짐으로 들립니다. v0.6.2의 ×3.5 소프트 게인이 그 저음까지 함께 키워 더 거칠어졌습니다.
- **250Hz 2차 버터워스 하이패스(HPF)**: WAV 음성 재생 경로(`wav_stream_play`, `audio_play_wav_memory` — TTS·브리핑·음성메모·답변 조각 모두 이 경로)에 적용. 컷오프 **250Hz · Q 0.7071**을 재생 샘플레이트(24kHz/16kHz 등)에 맞춰 계수 계산(RBJ biquad, Direct Form II transposed, float). 80Hz 저음은 약 **-20dB** 감쇠, 1kHz 목소리 대역은 ±0.1dB로 거의 그대로입니다.
- **가벼운 프레즌스 피킹**: 3kHz · Q 0.9 · **+2dB만** — 목소리를 살짝 또렷하게(치찰음이 생기지 않게 신중하게).
- **소프트 니 리미터 튜닝**: 문턱을 28672(87.5%) → **26624(약 81.25%)**로 낮춰 고게인(×3.5)에서도 파형 꼭대기가 날카롭지 않게 부드럽게 포화(32767에 점근, 하드 클리핑 없음). 필터 → 프레즌스 → 게인 → 리미터를 한 프레임씩 float/int32로 이어 계산해 중간에서 잘리지 않습니다.
- **재생 시작마다 필터 상태(z1,z2) 초기화** — 앞 재생의 상태가 넘어가 팝·클릭이 생기지 않습니다.
- **짧은 차임·알람·부팅 비프(`play_tone`·`cue_render_sample`·`boot_beep_write`)는 EQ 대상에서 제외** — 낮은 비프음이 사라지지 않고 기존 그대로입니다.
- **물리 볼륨 버튼 실시간 반영 유지**: 조각마다 `audio_gain_q8()`를 다시 읽습니다.
- **NVS `spk_eq`**(u8, 없으면 **1=ON**) — 웹에서 바로 ON/OFF 비교 청취 가능. `/api/info`에 `spk_eq`노출.

### 2. TTS 모델·성우 선택 + 캐시 분리 (`main/audio.c`, `main/tts_cache.c/.h`, `main/web_server.c`, `main/web/index.html`, `main/app_config.h`)
- **모델**: `tts-1`(기본·빠름·저렴) / `tts-1-hd`(고음질·약간 더 부드러움) — NVS `tts_model`.
- **성우**: `tts-1`·`tts-1-hd`가 공식 지원하는 **9종만** — `alloy`(기본) `ash` `coral` `echo` `fable` `onyx` `nova` `sage` `shimmer` — NVS `tts_voice`. (공식 문서 2026-12 기준: tts-1/tts-1-hd는 9종만 지원, ballad·verse·marin·cedar는 미지원이라 넣지 않음. 목록 밖 값은 서버가 거부.)
- **TTS 요청 본문**이 하드코딩 `OAI_TTS_MODEL/OAI_TTS_VOICE` 대신 `audio_tts_model_get()/audio_tts_voice_get()`을 씁니다.
- **SD 캐시 키 분리**: `tts_cache_name_for_variant()`가 문구 해시 뒤에 0x1F 구분자 + `"모델/성우"` 변이를 이어 해시합니다. 성우나 모델을 바꾸면 같은 문구라도 다른 파일 이름이 되어 **예전 성우 캐시가 나오지 않습니다**. 변이가 비어 있으면 v0.9.7과 같은 이름(하위 호환). 호출 응답 캐시("네, 주인님!") 파일도 성우/모델을 바꾸면 지워 다음 부팅 때 새 성우로 다시 받습니다(지금 메모리의 캐시는 재부팅 전까지 그대로).
- **웹 `gonibot.local` 「🔊 스피커 음질 · 성우」 카드**: 지금 설정 표시 · `저음 컷 EQ (250Hz HPF + 리미터): ON/OFF` 스위치 · `테스트 멘트 재생` / `다른 멘트` 버튼(같은 문구는 SD 캐시에서 재생해 API 호출 0) · TTS 모델 드롭다운 · TTS 성우 드롭다운 · `[저장]`.
- **API**: `POST /api/audio_cfg` `{spk_eq?, tts_model?, tts_voice?}`(없는 필드는 그대로, 잘못된 값은 400 + error) · `POST /api/audio/test?phrase=0|1` · `/api/info`에 `spk_eq`(최상위) · `ai.tts_model` · `ai.tts_voice`.
- 비밀값이 아니므로 PIN 암호화 백업(`GBSEC1` ver 1)은 **기존 그대로 두었습니다** — 백업/복원 호환 100% 유지, 새 설정은 NVS 기본값(ON · tts-1 · alloy)으로 동작.
- 테스트 멘트 2종은 `app_config.h` `AUDIO_TEST_PHRASE_1/2`(240B 이하라 SD 캐시 대상). `voice.c` `CMD_TTS_TEST`가 voice 태스크 큐를 통해 재생합니다(스피커 공유 규칙 유지).

### 3. 호출어("아리야") 오인식 변형 대폭 추가 + `음성 전송 실패` 진단 보강 (`main/voice.c`, `main/audio.c`)
- **실기 캡처**: 마이크 수음 정상(최근 최대 5994 · 기준 170 · 게인 33dB)인데 Whisper가 **" 아래야."**로 적어 호출어 인정 0회.
- **호출어 변형 추가** (`contains_wake_word()` 패턴): 기존 아리야·아리아·알이야·알리아·알리야·하리야·하리아·ariya·aria·arya에 더해
  **아래야 · 아래아 · 아래여 · 아레야 · 아레아 · 아레여 · 아려야 · 아려아 · 아리여 · 아라야 · 알레야 · 알래야 · 하래야 · 하레야 · 아디야 · 야리야 · 아리애 · 아리에 · area**를 추가.
  앞뒤 공백·마침표·쉼표 등은 원래처럼 모두 지우고 비교하므로 `" 아래야."`(선행 공백 + 마침표)도 잡힌다. 너무 짧은 2음절 `"아리"`·`"리야"`는 일상어와 겹쳐 여전히 넣지 않는다.
- **`음성 전송 실패` 발생 지점**: `main/audio.c` `audio_stt_wav()`에서 STT 요청 multipart 본문의 **WAV 바이트를 HTTPS로 보내는 중**(`http_write_all(cli, wav, len)`) `esp_http_client_write()`가 0 이하를 돌려받았을 때입니다.
  이제 실패 사유를 `음성 전송 실패 (12345/60000바이트, write=0)`처럼 **몇 바이트까지 보냈는지·write 반환값(0=타임아웃/연결 끊김, 음수=TLS/소켓 오류)**까지 표시하고,
  모든 STT 실패 사유를 SD 로그 `AI`(`STT FAIL 사유: …`)에, 호출어 확인 실패는 SD 로그 `WAKE`(`호출어 확인 STT 실패 (1.5s): …`)에 남깁니다.
  (호출어 확인은 prompt 없이 짧은 클립을 보내며 20초 타임아웃, Wi-Fi가 잠간 끊기거나 서버가 먼저 연결을 닫을 때 0 반환이 날 수 있습니다 — 다음 실기에서 로그로 원인을 가릴 수 있습니다.)

### 검증
- `scratch/gonibot-check/check.sh` 통과(CMake 소스 목록 포함).
- 호스트 단위 시험 14종 전부 통과 — 기존 13종 + 신규 **`v098_test.py`**(실제 C 소스 컴파일 실행): 24kHz·16kHz에서 80Hz 저음 감쇠(≤ -15dB, 실측 약 -20dB) · 1kHz 목소리 대역 ±1dB 이내 · 3kHz 프레즌스 약 +2dB · 필터 상태 초기화(리셋 후 새 필터와 동일) · 소프트 리미터 단조 증가·범위(-32768..32767)·하드 클리핑 없음·문턱 기울기 연속 · `tts_cache` 키가 모델/성우 변경 시 달라지고 같은 조합은 같음 · 웹 API/NVS/웹 카드 계약 검사.
- v0.9.8 실기 테스트 체크리스트: ① 웹 카드에서 **EQ ON/OFF를 바꿔 [테스트 멘트 재생]**으로 웅웅거림·찌그러짐 비교 청취 ② `tts-1` ↔ `tts-1-hd`, 성우(예: alloy → nova) 전환 후 **재생 시 예전 성우 캐시가 나오지 않고 새 성우로 읽는지** 확인 ③ 짧은 차임(딩동·wake)과 부팅 비프음이 EQ ON에서도 그대로 들리는지 확인 ④ "아리야"를 불러 `들은 말`에 "아래야." 등으로 적혀도 호출어가 인정되는지, STT 실패 시 웹 `음성 전송 실패 (n/m바이트, write=…)`와 SD 로그 `[WAKE]`·`[AI]` 사유가 남는지 확인.

## 고니봇 v0.9.7 — 뒷문장 누락 근본 수정 · 눈 테마 3종(EMO 기본·미니·오렌지) · 자동 야간모드 · 금액·날짜 말하기 보완

실물 v0.9.6에서 사용자가 캡처로 확인해 준 **"뉴스 읽어달라 했더니 '검색된 뉴스 헤드라인을 전해드릴게요.' 첫 문장만 말하고 끝남"** 치명 버그를 한 판에 묶어 근본 수정하고,
미리보기에서 확정한 **눈 테마(🔹 EMO 구버전 기본 + 💚 미니 + 🟠 오렌지 클래식)**, **자동 야간모드**, 그리고 **금액 한글 읽기·날짜 정확성** 프롬프트 보완을 함께 넣었습니다. v0.9.6 이하 기능은 손대지 않았습니다.

### 1. [최우선] 뒷문장 누락 버그 — 원인과 근본 수정 (`main/audio.c`, `voice.c`은 호출 그대로)

**실기 증상**: `최근 답변`(156자, UTF-8 396B) = "검색된 뉴스 헤드라인을 전해드릴게요. 고려대학교 학생총회에서 조희대 탄핵소추 규탄안이 가결되었고, … 올라와 있습니다."인데, 스피커로는 첫 문장만 읽고 끝났습니다.

**원인** (v0.9.6 `audio_tts_speak_pair()` 구조 결함 3가지):
1. **2초 타임아웃 + 취소 후 즉시 재요청**: 첫 문장(재생 ~3초)이 끝난 뒤 `tts_pair_wait(…, 2000)`이 **2초**만 기다리고, 아직 받고 있던 미리받기(135자 ≈ WAV 1.2~1.5MB, TLS 핸드셰이크+생성+전송으로 3~8초)를 `s_pair_cancel=true`로 버린 채 곧바로 `audio_tts_speak(second)`를 새로 호출했습니다. 그 순간 취소된 `ttspair` 태스크가 1.5MB `s_pair_buf` + TLS 연결을 **아직 쥐고 있어**(정리될 때까지 최대 read 타임아웃), 새로 잡는 2.5MB 버퍼 + 두 번째 TLS 핸드셰이크가 PSRAM에서 실패하면 `speak_answer()`가 **재시도 없이 false로 끝나** 문장 2를 통째로 잃었습니다(사용자에게는 첫 문장만 말하고 끝난 것으로 보임).
2. **버퍼가 꽉 차도 성공으로 처리**: `while (got < TTS_PAIR_BUF_MAX)`가 상한(1.5MB)에 닿아도 `ok=true`로 상태 OK가 되어 **잘린 WAV를 정상으로** 넘겼습니다(135자 문장 WAV가 1.5MB에 맞먹음).
3. **분할이 첫 문장 1회뿐**: 나머지 문장 전체를 한 번의 TTS 요청으로 보내 길이 상한이 없었고, 실패 사유도 SD 로그에 남지 않았습니다(`ESP_LOGW`만).

**v0.9.7 수정** (`audio.c` `TTS_PAIR_BEGIN`~`TTS_PAIR_END` 구간 재작성):
- **조각 나누기(순수 함수 `tts_chunk_next`)**: 답 전체를 UTF-8 **210바이트(한글 ~70자) 이하** 조각으로 나눕니다 — 문장 끝(`. ! ?` 뒤 공백·닫는 기호, 12B 이상) → 단어 경계(공백, 창의 절반 이상) → 쉼표·세미콜론·콜론 뒤 → UTF-8 글자 경계(강제 컷). 소수점(`3.5만 원`)은 문장 끝으로 보지 않습니다. 조각 하나 WAV ≈ 1MB 이하 → 1.5MB 미리받기 버퍼에 넉넉히 들어가고, 240B 이하라 **TTS SD 캐시 대상**도 됩니다. 뉴스 답변(156자)은 **3조각**으로 나뉩니다(첫 문장 52B + 뒷문장 204B + 138B).
- **파이프라인 미리받기**: 조각 i를 재생하기 전에 조각 i+1 미리받기를 시작(`ttspair` 태스크, 내부 RAM **8KB** 스택)하고 재생이 끝나면 결과를 이어 읽습니다. 첫 조각만 2.5MB 버퍼로 직접 받고(기존과 동일, 답변 준비 차임 포함), 이후 조각은 1.5MB 버퍼끼리 이어 씁니다(피크 메모리 v0.9.6과 동일하거나 낮음).
- **끊지 않고 기다린다**: `tts_pair_wait(…, TTS_PAIR_WAIT_MAX_MS=30000)` — 100ms 조각으로 최대 **30초**까지 기다리며 바지인(`play_abort`)만 확인합니다. 이미 받고 있는 요청을 버리고 처음부터 다시 보내지 않습니다.
- **어떤 경우에도 반드시 순차 폴백**: 미리받기가 **HTTP 실패·시간 초과·버퍼 초과(1.5MB)·할당/태스크 생성 실패**면 그 조각을 voice 태스크가 **2.5MB 버퍼로 순차 재생**하고, 실패하면 `TTS_SEQ_ATTEMPTS=2`(1회 재시도, 300ms 간격)로 다시 받습니다. 시간 초과 취소 뒤에는 `tts_pair_join(1500)`으로 태스크가 1.5MB를 놓기를 먼저 기다립니다.
- **버퍼 초과 = 실패**: `got >= TTS_PAIR_BUF_MAX`이면 상태 FAIL(사유 `버퍼 초과(1536KB)`)로 넘겨 순차 재생(2.5MB)으로 폴백합니다 — 잘린 WAV를 정상으로 재생하지 않습니다.
- **SD 로그 `AI`**: `TTS 조각 n/N 미리받기 실패(사유) → 순차 재생 폴백`, `TTS 조각 n/N 순차 재생 OK/실패(시도 a/2): 사유`, `TTS 조각 n/N 재생 중 사용자 끊김`, `TTS 답변 OK/FAIL — N조각 (미리받기 a OK, 폴백 b)`. 사유는 HTTP 열기/수신 오류·버퍼 초과·시간 초과·취소·WAV 아님·버퍼 할당 실패·태스크 생성 실패.
- **SD 로그 분류 버그 수정** (`sd_store.c/.h`, `voice.c`): 기존 호출 규약 `sd_log("AI", "형식", …)`과 달리 구현이 `sd_log(fmt, …)`여서 분류만 찍고 본문을 잃던 것을 `sd_log(cat, fmt, …)`로 고쳐 `2026-12-20 06:00:00 [AI] TTS 답변 OK — 3조각 …`처럼 남습니다(전체 53개 호출부 중 규약 밖 1곳 `voice.c`도 정리).
- `audio_tts_speak()`(브리핑·알람·호출 응답)과 `speak_answer()`의 분할 호출부는 그대로입니다. `audio_tts_speak_answer()`(한 문장 답)도 같은 조각 재생을 타므로 아주 긴 한 문장도 안전합니다(한 조각이면 기존 `tts_speak_impl` 그대로).

### 2. 눈 테마 3종 — 🔹 EMO(기본) · 💚 미니 · 🟠 오렌지(클래식) (`main/eye.c/.h`, `ui.c/.h`, `web_server.c`, `web/index.html`, `app_config.h`)
- 미리보기 `gonibot-wave/index.html`의 `drawEmoTheme()`·`drawMiniTheme()` 비율·색·표정을 **LVGL 네이티브 도형**(`lv_obj` 둥근 사각 + shadow 번짐, 웃음 `lv_arc` 아치, 반짝이 점 4개)으로 옮겼습니다. 이미지 버퍼·디코딩 0, 16ms(약 60fps) 타이머.
  - **EMO (기본)**: 시안/아쿠아 LED 둥근 사각 눈 **50×46 r16** · 중심 x 240±42 · y 200 · 색 `#5eead4` · 번짐 `#2dd4bf` · 3.8초마다 두 번 깜빡임(0.12초 닫힘×2) · 통통 4px.
  - **미니**: 민트/그린 LED 아담한 세로 눈 **34×56 r16** · 중심 x 240±38 · y 200 · 색 `#4ade80` · 3.2초 더블 깜빡임 · 통통 5px.
  - **오렌지 (클래식)**: 기존 발광 오렌지 스프라이트 눈(팔레트 orange/amber/red/ice 포함) 그대로 — 언제든 복귀 가능.
- 표정: 평소(깜빡임·통통·천천히 두리번·은은한 번짐 호흡) / **생각 중·듣는 중(SURPRISED)은 흔들림·회전 없이** 아주 천천히 움직이는 시선 + 은은한 숨쉬기 발광(1.08배 크기)만 / 웃음(HAPPY)은 ∩ 아치 + 통통 점프 + 반짝이 4개 / 윙크는 왼쪽 아치 + 오른쪽 가는 막대 / 졸림은 41% 눌러 납작하게.
- 선택: NVS `eye_theme`(0=EMO 기본, 1=미니, 2=오렌지) — 부팅 때 복원, 웹 `POST /api/eye_theme?theme=emo|mini|orange`, `/api/info`의 `eye_theme`. 웹 「눈 표정 테스트」 카드에 **🔹 EMO (기본) · 💚 미니 · 🟠 오렌지 (클래식)** 버튼 3개(누르면 큰 눈 화면으로 바로 보여 줌). 시계 화면·배지·마이크 게이지·KITT 바·PWR 전환은 그대로입니다.

### 3. 자동 야간 밝기 낮춤 — 23:00~07:00 백라이트 18% (`main/ui.c/.h`, `main.c`, `web_server.c`, `web/index.html`, `app_config.h`)
- 요청: "자동 야간모드 없어 새벽에 깜깜하니까 눈부셔". **기본 ON**, NVS `night_mode`(없으면 ON).
- KST 23:00~07:00(`night_hour_is_night`: hour ≥ 23 또는 < 7)에는 BSP `bsp_display_brightness_set()`(CO5300 0x51 명령, 기존 API 재사용)으로 백라이트를 **18%**(15~20% 범위, **0% 금지**)로 낮추고, 07:00이 되면 100%로 자동 복귀합니다.
- **시각 동기화(`timesync_synced`)가 된 뒤에만** 동작합니다 — 미동기화·OFF면 낮 밝기(100%) 유지. `main.c` 1초 `status_timer_cb`에서 `ui_night_mode_tick()` 호출, 바뀔 때만 명령을 보내고 바뀐 순간 SD 로그 `UI`에 남깁니다.
- 웹 「화면 방향 · 자동 회전」 카드 아래 **`🌙 자동 야간모드 (23:00~07:00): ON/OFF`** 스위치(`POST /api/night_mode?on=1|0`), `/api/info`에 `night_mode`·`night_active`·`brightness`.

### 4. 프롬프트 보완 — 금액 한글 읽기 · 날짜 정확성 (`main/audio.c` `CHAT_SYSTEM_KO`, 규칙 2줄만 추가)
- **금액**: `595,900원`·`755,200원`·`1,117,600원`·`350,000원` 같은 쉼표 숫자를 그대로 쓰지 말고 **`59만 5천9백 원`·`75만 5천2백 원`·`111만 7천6백 원`·`35만 원`**처럼 만·천·백 한글 단위로 풀어 말합니다(기존 "금액은 숫자와 원으로 쓴다" 문장은 "계산 과정의 숫자와 퍼센트는 숫자로 쓴다"로 맞춤).
- **날짜**: 오늘 날짜와 기록의 최신 날짜가 다르면(예: 오늘 12월 20일, 기록 12월 18일) 절대 `"어제인 12월 18일"`이라고 하지 말고 **`"가장 최근 기록인 12월 18일 기준으로는…"`**이라고 말합니다. 오늘 기준 진짜 어제일 때만 '어제'라고 말합니다.

### 검증
- `scratch/gonibot-check/check.sh` 통과(CMake 소스 목록 포함).
- 호스트 단위 시험 13종 전부 통과 — 기존 12종 + 신규 **`v097_test.py`**: `audio.c` TTS_PAIR 구간을 **pthread 가짜 FreeRTOS + 가짜 HTTPS 클라이언트**로 실제 실행해 조각 나누기(뉴스 156자→3조각·긴 문장·공백 없는 글·소수점 3.5), 긴 2문장 미리받기 순서 재생(누락 0), 느린 미리받기 끝까지 대기, 미리받기 HTTP 500 → 순차 폴백, 타임아웃 → 취소·정리 후 순차 폴백, 버퍼 초과 → 순차 폴백, 미리받기 버퍼 할당 실패 → 순차 재생, 순차 1회 실패 → 재시도 성공, 재생 중 바지인 즉시 중단, 한 조각(짧은 답) 기존 경로를 확인. 눈 테마 enum/키/색/비율·차분 모션, 야간모드 NIGHT_PURE(23·0·3·6시 밤, 7·12·22시 낮, 18%·100%, 미동기화 100%, OFF 100%), 프롬프트 2줄, sd_log 분류 수정 검사 포함.
- 스택: 새 조각 처리 코드는 `voice_task`(10KB) 안에서 작은 지역 변수만 쓰고 문자열 큐(1.7KB)·전체 글(1KB)은 정적 BSS, 큰 WAV 버퍼(2.5MB·1.5MB)는 전부 PSRAM 힙. `ttspair` 태스크 스택 6KB → 8KB(내부 RAM, TLS 핸드셰이크 여유).

## 고니봇 v0.9.6 — SD 용량 119.1GB 표시 · 문장 사이 텀 제거 · 시간·부위명 말하기 · Tavily 실시간 검색 · 효과음 3종 · 호출어 감도

실물 v0.9.5 사용자 제보(``SD카드 여유 3.0GB / 3.1GB``, ``지금 공릉동 날씨는 하고 좀 있다가 다음얘기하는데``, ``지금 몇시야 물어보니까 날짜 시간을 그냥 숫자로 읽어버리네``, ``돼지 앞다리살`` 오매칭, ``가까이서 불러야 하네``, ``아리야 부르면 삡소리나고 눈으로 넘어가는데 소리가 좀 촌스러워``, ``생각중 전환될때 답변전에도``, ``메모리를 적극 활용해``)를 **한 판(v0.9.6)**에 모아 최소·정밀 수정으로 반영했습니다. v0.9.5 이하의 재부팅 수정·날씨 주입·AI 엔진 선택·SD 6종·장기 기억·알람 등은 손대지 않았습니다.

### 1. SD카드 용량 표시 오버플로 수정 — 3.1GB → 119.1GB (`main/memo_store.c/.h`, `voice.c/.h`, `voice_memo.c`, `web_server.c`)
- **원인**: `esp_vfs_fat_info()`는 `uint64_t`로 실제 119.1GB(127,865,454,592B)를 돌려주지만 `memo_store_free_bytes()/total_bytes()`가 32bit `size_t`로 캐스팅해 `119.1GB mod 4GiB = 3.1GB`로 잘렸습니다.
- **수정**: 두 함수의 반환형을 `uint64_t`로 통일하고 호출부를 정리했습니다 — `memo_kb_of()/memo_kb_u32()` 순수 변환(128GB=124,868,608KB), `voice_status_t`의 `memo_free_kb/total_kb`를 `uint32_t`로, `voice_memo.c` 정리 루프의 `size_t` 절단 제거, 웹 `total_kb/free_kb`는 uint64 KB 그대로 `double`로 전달. 웹 `kb()`가 `119.1GB`로 표시합니다.

### 2. 문장 사이 쉬는 텀 제거 (`main/audio.c/.h`, `voice.c`)
- 첫 문장을 재생하는 동안 두 번째 문장 TTS WAV를 **별도 태스크 `ttspair`**(내부 RAM 6KB 스택, `wakecache`와 같은 크기)로 **PSRAM 전용 버퍼(1.5MB)**에 미리 받습니다. 두 번째 요청은 전용 본문 버퍼(`s_pair_body`)를 써서 voice 태스크의 `s_tts_body`와 겹치지 않습니다.
- 첫 문장 재생이 끝나면 바로 이어 재생. 메모리 부족·태스크 생성 실패·다운로드 실패·타임아웃(2초)이면 예전처럼 순차 재생으로 폴백하고, 말하는 중 끊기(바지-인)면 미리받기를 취소하고 버퍼를 정리합니다. `audio_tts_speak()`(브리핑·알람·호출 응답)는 그대로입니다.

### 3. 시간·날짜 자연스러운 한국어 읽기 (`main/audio.c` 시스템 프롬프트)
- `지금 몇 시야?`에 `2026-12-20 05:19` 같은 숫자를 그대로 읽지 말고 “이천이십육년 십이월 이십일 일요일, 오전 다섯 시 십구 분”처럼 말하도록 규칙을 추가했습니다. 알람 설정 태그 `[ALARM_SET] YYYY-MM-DD HH:MM`은 계산용이라 숫자 형식을 그대로 유지합니다.

### 4. 정육 현장 부위명 동의어 (`main/audio.c` 시스템 프롬프트)
- `앞다리살`→`돼지 미전지`·`돼지 전지` 둘 다 보고 최근 입고일(`ld`)이 더 최신인 쪽, `뒷다리살`→`후지`, `목살`→`목심`/`목전지` 구분, `삼겹살`→`미삼겹`/`삼겹살` 중 최신 입고 우선. 이름이 비슷한 옛 입고만 보고 다른 부위를 답하지 않게 했습니다(11/2 전지 9,000원 → 12/18 미전지 8,000원 오매칭 방지).

### 5. Tavily 무료 실시간 검색 — 월 1,000건 0원 (`main/ai_engine.c/.h`, `secrets_store.c`, `audio.c`, `web_server.c`, `web/index.html`, `app_config.h`)
- 무료 Gemini(`gemini-helium`)는 `google_search` 그라운딩이 막혀 있어(2026-12 공식 가격표 Not available) **Tavily 무료 키**를 선택했습니다. NVS `tavily_key` + PIN 암호화 백업(`gonibot_secrets.enc`, `tavily_key` 추가·ver 1 유지·v0.9.3/v0.9.4 백업 하위 호환) + 웹 「🧠 AI 엔진 설정」 카드의 `Tavily 검색 API 키 (무료 월 1,000건, 선택)` 입력칸(끝 4자리만 표시).
- **트리거**(`ai_tavily_wants_search`): 뉴스·속보·최신·실시간·검색·환율·달러·엔화·주가·코스피·비트코인·시세·금리·유가·금값·경기·중계·오늘/내일 일정·요즘·최근·출시·발표 등. **제외**: 공릉동 날씨·시간/날짜·가게 매입/납품/매출/마감/마진/원가/단가·정육 품목(돼지·삼겹·목살·앞다리 등)·장기 기억·알람/타이머·피클 명령.
- **요청**(`ai_tavily_body_build`): `POST https://api.tavily.com/search` `{"api_key":"...","query":"...","search_depth":"basic","max_results":3,"include_answer":true}` (+ `Authorization: Bearer`), 타임아웃 **9초**. 응답은 `s_chat_resp`(PSRAM)로 받아 `ai_tavily_parse()`가 요약 + 결과 3줄(`제목: 스니펫`)을 `s_search_ctx`(PSRAM 4KB)에 뽑아 시스템 프롬프트에 붙입니다.
- **안전 폴백**: 키 없음·실패·타임아웃이면 아무것도 붙이지 않고 기존 두뇌 경로 그대로(대화를 막지 않음). Tavily가 성공하면 Gemini `google_search` 그라운딩은 건너뛰고 바로 일반 Gemini(→OpenAI)로 답합니다. `last_chat_stage`에 `tavily→gemini`처럼, SD 로그 `AI` 태그에 `Tavily OK 3줄 812ms HTTP 200`·`tavily검색`으로 사용 여부·소요 ms를 남기고 `/api/info.ai.last_tavily_*`·웹 「최근 호출」 줄에 표시합니다. TTS 인용 정리(`ai_clean_citations`)는 그대로입니다.

### 6. 웹 상태 카드 라벨 줄범김 (`main/web/index.html`)
- `.row span:first-child{white-space:nowrap;flex-shrink:0}`, `.row b{min-width:0;text-align:right;overflow-wrap:anywhere}` — `배터 / 리`, `매입·납품 데이 / 터`처럼 라벨 끝 글자가 꺾이던 문제를 고쳤습니다. (`docs/index.html`은 설치 설명 페이지로 상태 행이 없어 버전·릴리스 카드만 갱신)

### 7. 호출어 원거리 감도 (`main/voice.c`)
- 점검 결과: 마이크 입력 게인 `AUDIO_MIC_GAIN_DB 33.0dB`(ES7210 PGA 0~37.5dB), 호출어 VAD `VOICE_VAD_MIN_RMS 200`·`noise×3+40`·`VOICE_WAKE_LOUD_FRAMES 2`(60ms)·`VOICE_STT_MIN_PEAK 220`. 웹에서는 감도를 조절하는 메뉴가 없고 「음성」 카드의 `마이크` 줄(RMS/기준/게인)과 `상시 호출어 아리야 ON/OFF`만 있습니다.
- 집의 고정 하한만 `VOICE_VAD_MIN_RMS 200 → 170`, `VOICE_STT_MIN_PEAK 220 → 180`으로 15~18% 낮췄습니다. 가게는 `noise×3+40`(소음 200 → 문턱 640)이 지배해 그대로입니다. 실기 `/api/info.voice.{mic_rms,noise_rms,vad_thresh}`로 조정 여부를 확인할 수 있습니다.

### 8. 효과음 3종 세트 + SD `/sdcard/sounds` 연동 (`main/audio.c/.h`, `voice.c`, `sound_pack.c/.h`, `web/index.html`)
- ① **깨울 때 `wake`**: 상승 2음 차임 D5 587Hz → A5 880Hz (95 + 12 + 125ms = 232ms, 160ms 무음 워밍업) — 기존 “삡” 단음·층스러운 딩동 대신.
- ② **생각 중 전환 `think`**: A4 440Hz → G4 392Hz (55 + 8 + 55ms = 118ms), 낮은 음량 0.20 — 질문 종료·인식 시작·답변 대기(`생각 중`) 5곳에서 재생.
- ③ **답변 시작 직전 `reply`**: E5 659Hz 1음 100ms(0.26) + 뒤 50ms 무음 — TTS WAV 준비가 끝나고 재생 바로 전에 울려 말 시작과 겹치지 않습니다.
- 모두 같은 합성(스피커 1회 열기 + cosine 어택/릴리스 + 2배음 12% ≤15%)을 쓰고, 새 버퍼·스택 없이 기존 `s_tone_buf` 조각만 씁니다.
- **SD 우선**: 부팅 때 `/sdcard/sounds`에 `wake.wav`·`think.wav`·`reply.wav`가 없으면 `snd_seed_defaults()`가 같은 소리의 WAV(16kHz 16bit mono)를 1회 자동 생성합니다(이미 있는 파일은 덮지 않음 → PC·웹에서 바로 교체 가능). 슬롯 선택(`호출`) 파일이 있으면 그 파일을, 없으면 `wake.wav`를, 그것도 없으면 내장 차임으로 폴백합니다. 파일을 지우면 내장 차임으로 돌아갑니다.

### 검증
- `scratch/gonibot-check/check.sh` 통과(CMake 소스 목록 포함).
- 호스트 단위 시험 12종 전부 통과 — 기존 11종 + 신규 `v096_test.py`(128GB `uint64_t` 변환·119.1GB 표시, Tavily 트리거 31건·요청 JSON `json.loads`·응답 파싱 이스케이프/유니코드, secrets v0.9.3/v0.9.4 백업 하위 호환·tavily_key 왕복, 효과음 3종 세트 소스 검사).
- 스택: `-O2 -Wframe-larger-than` 측정에서 `voice_task 2152B`·`do_record_cmd 1384B`·`conversation_followup_loop 1368B`는 v0.9.5와 동일, `audio_chat_answer` 1128B → 1160B(+32B). 새 `ttspair` 태스크는 별도 6KB 내부 RAM 스택(프레임 104B). 큰 버퍼(1.5MB 문장 버퍼·4KB×2 Tavily 버퍼)는 전부 PSRAM 힙입니다.

## 고니봇 v0.9.5 — 답변 직후 재부팅 근본 수정 · 호출어/답변 지연 진단·개선 · 공릉동 날씨 주입 · Gemini 실시간 검색(안전 폴백)

실물 v0.9.4에서 "아리가 내 물음에 대답하고 재부팅돼"(답변 TTS 직후 재부팅)와 "키 넣었는데 호출어 응답·답변이 느려"라는 제보,
"공릉동 날씨뿐 아니라 다른 것도 AI가 실시간 정보를 답해 줘야"라는 요청을 한 번에 반영했습니다. v0.9.4 이하의 기존 기능은 손대지 않았습니다.

### 1. 답변 직후 재부팅 — 원인과 수정 (`main/archive_store.c`)
- **원인**: 답변 TTS가 끝난 직후 `voice.c`가 부르는 블랙박스 아카이브 `archive_chat_append()`가 지역 배열 `eq[512]·ea[1536]·line[2200]`(약 4.2KB)을 **voice 태스크(10KB) 스택**에 두었습니다. 호출어 감시 루프(`hotword_monitor_loop`)와 `do_record_cmd` 프레임이 살아 있는 상태라 이 함수 프레임과 newlib `snprintf`/`fopen`이 스택을 넘었습니다(x86 32비트 -O2 근사: voice_task 2,124 + do_record_cmd 1,372 + archive_chat_append 4,492 = 7,988바이트 + libc). v0.9.3에서 추가된 이 경로를 실물에서 처음 타는 순간이 v0.9.4 첫 음성 질문이었습니다.
- **수정**: `eq`·`ea`·`line`을 **PSRAM 힙(실패 시 내부 RAM) 한 번 할당**으로 옮기고 끝나면 해제합니다. `archive_chat_append` 스택 프레임은 4.5KB → **0.4KB**로 줄었습니다. 기록 형식·파일 이름·64KB 분할·조회 API는 그대로입니다.

### 2. 재부팅 원인 추적 (`main/main.c`, `main/web_server.c`, `main/voice.c`)
- 부팅 직후 `esp_reset_reason()`을 시리얼 로그와 SD 로그(`BOOT`), `/api/info`의 `reset_reason`·`reset_reason_code`에 남깁니다(POWERON·PANIC·TASK_WDT·INT_WDT·BROWNOUT 등).
- `/api/info`의 `voice.stack_free`에 voice 태스크 남은 스택(하이워터마크, 바이트)을 노출합니다. 재발 시 바로 확인할 수 있습니다.

### 3. 호출어/답변 지연 — 원인 점검과 최소 개선 (`main/audio.c`, `main/ai_engine.c/.h`)
- **점검 결과**: 현재 STT·LLM·TTS는 호출마다 새 `esp_http_client`를 열어 **매번 DNS+TCP+TLS 핸드셰이크**를 합니다(호출어 확인 STT → 질문 STT → 두뇌 LLM → TTS 순으로 한 번 대화에 최대 4번). 타임아웃은 STT 60초 · LLM 30초 · TTS 45초였고, Gemini가 400을 반환하면 매 질문마다 같은 큰 본문을 다시 빌드·전송했으며, 상태를 보여 주는 지표가 없어 어디서 지연되는지 확인할 수 없었습니다.
- **진단 추가**: 마지막 호출의 엔진·소요시간·HTTP 상태를 기록합니다 — STT(`last_stt_prov/model/ok/ms/status`), LLM(`last_chat_prov/model/ok/fallback/retry/status/ms/stage`), TTS 준비(`last_tts_ms`·`last_tts_cache`, 재생 시간 제외), Gemini 검색 상태(`ground_state`: try/ok/off/cool). SD 로그(`AI`)에 `STT OK groq 1432ms HTTP 200`·`LLM OK gemini gemini-helium 2451ms HTTP 200`처럼 남고, `/api/info`의 `ai` 객체와 웹 「🧠 AI 엔진 설정」 카드 「최근 호출」 줄에 바로 보입니다.
- **개선**: ① `reasoning_effort`를 HTTP 400으로 거부한 모델은 **이번 부팅 동안 그 파라미터를 빼고 바로 전송**(질문마다 400 왕복 + 20KB대 본문 재전송 생략). ② STT 타임아웃 60초 → **20초**(호출어 확인이 1분 멈추지 않게). ③ STT multipart 머리말을 임시 배열 없이 바로 작성(voice 스택 절약, 출력 바이트 동일).
- 이후 실물에서 `/api/info`의 `ai.last_stt_ms`·`ai.last_chat_ms`·`ai.last_tts_ms`·`ai.last_chat_stage`를 보면 병목(예: Groq STT ms, Gemini 폴백 여부, TTS API ms)이 바로 드러납니다.

### 4. 공릉동 현재 날씨 1줄 주입 (`main/audio.c`)
- `weather_get(&temp, &code)`가 유효하면 시스템 프롬프트에 `현재 공릉동 날씨: %d°C, %s` 한 줄(`weather_code_kr`)을 넣습니다. “날씨 어때?” 같은 질문에 추가 요청 없이(0ms) 바로 답합니다. 날씨 값은 기존 `weather.c`(Open-Meteo, 20분 갱신) 그대로입니다.

### 5. Gemini 실시간 Google 검색(그라운딩) + 안전 폴백 (`main/ai_engine.c`, `main/audio.c`, `main/app_config.h`)
- 2026-12 공식 문서 기준: **OpenAI 호환 엔드포인트(`/v1beta/openai/...`)는 `google_search` 그라운딩 미지원**, Gemini 네이티브 `POST /v1beta/models/{model}:generateContent`에 `tools:[{"google_search":{}}]`(헤더 `x-goog-api-key`)로 지원합니다. Gemini Helium은 `thinkingConfig.thinkingLevel: "minimal"`을 지원합니다.
- Gemini 두뇌일 때 **네이티브 + `google_search`를 먼저 시도**합니다(히스토리는 단일 user 턴 텍스트로 병합 — MINIMAL 멀티턴 thoughtSignature 제약 회피, `systemInstruction`에 기존 64KB 시트·날씨·기억 프롬프트 그대로). 응답은 `candidates[0].content.parts[]` 중 `thought`가 아닌 `text`만 이어 붙입니다.
- **안전 폴백**: 무료 티어의 `gemini-helium`은 공식 가격표상 그라운딩이 **Not available**이라 400/403/429가 올 수 있습니다. 그 경우 ① 그 질문은 **바로 일반 Gemini(OpenAI 호환) → 필요 시 OpenAI** 순으로 답하고, ② 400/401/403/404는 이번 부팅 동안 검색 시도를 끔(`off`), 429/5xx/네트워크는 30분(네트워크 10분) 뒤 다시 시도(`cool`)로 지연이 반복되지 않게 합니다. 대화 자체는 막히지 않습니다.
- **TTS 인용 정리**: 응답에 끼어든 `[제목](URL)` 마크다운 링크·맨 `http(s)://` URL·`[1]`/`[2,3]` 각주·빈 괄호를 `chat_clean_text()`에서 제거합니다. `[PICKLE]`·`[MEM_SAVE: ...]`·`[ALARM_...]` 태그는 보존합니다. 응답 버퍼는 그라운딩 메타데이터를 담도록 4KB → 32KB(PSRAM)로 늘렸습니다.

### 검증
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(CMake 소스 목록 확인 포함).
- 호스트 단위 시험 11종 전부 통과 — 기존 10종 + 신규 `gemini_native_test.py`(네이티브 요청 JSON 실제 `json.loads` 검증·그라운딩 도구 유무·히스토리 병합·인용 정리 30항목).
- 실기 확인: v0.9.5 설치 후 “아리야” → 질문 → 답변 뒤 재부팅 없이 유지되는지, `/api/info`의 `reset_reason`(직전 v0.9.4에서 재부팅이었다면 PANIC/TASK_WDT 등)·`voice.stack_free`, `ai.last_*_ms`·`ground_state`·`last_chat_stage` 확인.

## 고니봇 v0.9.4 — AI 두뇌·귀 최신 모델 (gpt-5.4-mini · Gemini 무료 gemini-helium · gpt-transcribe · Groq)

“대화 수준이 좀 낮다 / 돈 안 드는 모델 없나 / Gemini가 좋을 것 같다 / 최적의 성능으로 올려 달라”는 요청에 맞춰 **AI 두뇌(LLM)와 듣기(STT)만** 최신·최적 모델로 올린 버전입니다. v0.9.3의 SD 6종(음성 메모·TTS 캐시·블랙박스·효과음·SD 이사·PIN 백업)과 v0.9.2·v0.9.1·v0.9.0·v0.8.0 기능은 손대지 않았습니다.

### 1. 두뇌 — OpenAI `gpt-4o-mini` → `gpt-5.4-mini` (기본)
- gpt-4o-mini(2027-01-14 종료 예정) 대신 `gpt-5.4-mini`를 기본으로 씁니다. 추론 모델이라
  - 출력 상한은 `max_tokens`가 아니라 **`max_completion_tokens`(400)**,
  - thinking은 **`reasoning_effort:"none"`**으로 꺼서 예전처럼 2~3문장으로 바로 답합니다(느려짐·토큰 낭비 방지),
  - **temperature는 보내지 않습니다**(추론 모델에서 미지원이면 400이 나므로).
- `v1/chat/completions` 응답 모양(`choices[0].message.content`)이 그대로라 `[PICKLE]`·`[MEM_SAVE:]`·`[MEM_DEL:]`·`[ALARM_…]` 태그, 64KB 시트 프롬프트, 대화 히스토리, 블랙박스 아카이브가 모두 그대로 동작합니다.

### 2. 두뇌 — Gemini 무료 `gemini-helium` 선택 (`main/ai_engine.c/.h` 신규)
- Google AI Studio 키를 웹에 넣고 두뇌를 Gemini로 고르면 **무료 티어 `gemini-helium`**(2026-12-18 GA)으로 답합니다. Google의 **OpenAI 호환 엔드포인트**(`https://generativelanguage.googleapis.com/v1beta/openai/chat/completions`)를 써서 요청·응답 모양이 같습니다.
- Gemini 3·4는 thinking을 완전히 끌 수 없어 **`reasoning_effort:"minimal"`(거의 끄기)**을 보내고, 출력 상한을 **2048토큰**으로 넉넉히 잡아 thinking 때문에 빈 문자열이 오는 경우를 막았습니다.
- **자동 선택**: `llm_prov`가 비어 있고 Gemini 키만 저장돼 있으면 자동으로 Gemini를 씁니다(OpenAI 키가 없어도 대화 가능).
- **안전망**: Gemini가 429(한도)·네트워크·키 오류로 실패하고 OpenAI 키가 있으면 **조용히 `gpt-5.4-mini`로 1회 폴백**합니다. 모델 ID를 직접 넣어 `reasoning_effort`를 거부당하면(HTTP 400) 그 파라미터 없이 한 번 더 시도합니다.

### 3. 듣기 — `whisper-1` → `gpt-transcribe`, Groq `whisper-large-v3-turbo`(선택)
- OpenAI STT는 `gpt-transcribe`(권장 모델, 2027-02-26 종료 예정인 whisper-1 대체)로 바꿨습니다. 응답은 같은 `{"text":…}`라 기존 파서·태그·메모·호출어 처리가 그대로입니다.
- `gpt-transcribe`는 `language` 대신 `languages`를 받으므로 `language` 필드를 보내지 않고, 본 명령에는 기존 한국어 힌트(`prompt`)를 그대로 넣어 언어를 잡습니다.
- Groq 키를 넣으면 `https://api.groq.com/openai/v1/audio/transcriptions`의 **`whisper-large-v3-turbo`**(무료 티어·초고속·한국어 우수)로 바뀌고, 그때는 `language=ko`를 보냅니다.
- 말하기(TTS)는 **OpenAI `tts-1`과 v0.9.3 SD TTS 캐시 그대로**입니다. OpenAI 키 없이 Gemini·Groq만 쓰면 아리가 답을 **화면에만** 보여 줍니다(6초 유지).

### 4. 웹 제어판 「🧠 AI 엔진 설정」 카드 (`POST /api/ai`)
- 두뇌 선택(자동 · OpenAI gpt-5.4-mini · Gemini gemini-helium), Gemini API 키, Groq API 키(선택), 모델 ID 직접 지정.
- 지금 조합 배지: `두뇌: Gemini 무료 (gemini-helium) · 듣기: Groq 무료 (whisper-large-v3-turbo) · 말하기: OpenAI TTS (tts-1)`, 최근 호출 성공/실패/폴백 횟수.
- 키는 응답·화면에 다시 나오지 않고 **`저장됨 (끝 4자리)`**로만 표시합니다. NVS 키는 `llm_prov`·`gem_key`·`groq_key`·`llm_model`(15자 이하)이고 기존 `oai_key`·`s0_ssid` 등은 그대로입니다.

### 5. PIN 암호화 백업 확장 (`secrets_store.c/.h`)
- 평문 JSON에 `gem_key`·`groq_key`·`llm_prov`·`llm_model`을 더했습니다. 파일 형식(`GBSEC1`·`ver 1`)은 그대로라 **예전 v0.9.3 백업도 에러 없이** 기존 키만 복원합니다(새 필드는 있을 때만 적용). 평문 상한 4KB → 6KB.
- JSON 직렬화·해석을 **순수 구간**으로 옮겨 호스트 단위 시험에서 build→parse 왕복과 구 백업 하위 호환을 직접 확인합니다.

### 6. 음성 게이트 정리
- STT가 필요한 곳(상시 호출어 켜기/복원, 알람 음성 끄기, 이어 듣기, 녹음 변환, 대화)은 `oai_key` 대신 **`ai_engine_stt_ready()`/`ai_engine_chat_ready()`**를 봅니다. 말하기(TTS)·브리핑·호출 응답 캐시는 지금처럼 OpenAI 키가 필요합니다.

### 검증
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(CMake 소스 목록 확인 포함).
- 호스트 단위 시험 10종 전부 통과 — 기존 9종 + 신규 `ai_engine_test.py`(두뇌 선택·모델 기본값·요청 JSON이 실제 올바른 JSON인지·STT multipart 머리말 45항목), `secrets_test.py`에 v0.9.4 백업 왕복·v0.9.3 백업 하위 호환 16항목 추가.
- 실기 확인: 웹 🧠 카드에서 두뇌·키 저장, "아리야" → 질문 → TTS 답변, Gemini 선택 시 응답 품질/속도, Groq 키 사용 시 호출어 오인식 변화.

## 고니봇 v0.9.3 — SD카드 음성 메모 · TTS 오프라인 캐시 · 블랙박스 아카이브 · 효과음 팩 · SD 이사(PIN 암호화)

SD카드를 “녹음기·타임머신·효과음 저장소·이사 디스크”로 쓰는 버전입니다. **v0.9.2의 아리 장기 기억(ari_memory.json)·v0.9.1의 알람 딩-동 2연속과 음성 끄기·v0.9.0의 시트 4곳 전체 JSON·v0.8.0의 VAD 2.8초·이어 듣기·바지-인**은 손대지 않았습니다.

### 1. 음성 녹음 메모 — `main/voice_memo.c/.h` (신규)
- “아리야, 음성 메모”, “녹음해”, “녹음 시작” 처럼 짧게 말하면 최대 **120초**를 SD카드에 녹음합니다. `[PICKLE]`·`[MEM_SAVE]` 같은 기존 태그와 겹치지 않게 보드 안에서 문구를 먼저 판정하지 않고, STT 글을 받은 뒤 짧은 명령일 때만 녹음으로 넘어갑니다.
- 저장: `/sdcard/voice_memos/YYYYMMDD_HHMMSS.wav` (시각 미동기면 `rec_000123.wav`) — **표준 PCM WAV 16kHz·16bit·mono**라 PC·휴대폰·브라우저 `<audio>`에서 바로 재생됩니다.
- 녹음은 별도 태스크(`vm`)가 마이크를 잡고 **250ms 조각(8KB)씩 파일에 바로 흘려** 씁니다. 120초(약 3.8MB)도 PSRAM에 통째로 잡지 않고, 끝나면 RIFF/data 크기를 실제 길이로 고쳐 씁니다.
- 끝내기: 말이 끝나고 **3.5초 조용**하면 자동 저장, 아무 말이 없으면 4초 뒤 취소. **PWR·+/KEY 길게·BOOT/- 짧게·화면 터치** = 저장하고 멈춤, 웹 [취소] = 저장 없이 버림.
- 저장 후 “저장했어요, N초” 안내 + 확인 비프(키가 있으면 짧은 TTS). SD카드가 없으면 저장하지 않고 “SD카드가 연결되어 있지 않아요”로 거절합니다(SPIFFS 용량 보호).
- 웹 `🎙️ 음성 메모` 카드: 목록(이름·시각·길이·크기), `<audio>` 재생, 다운로드, 삭제, 웹에서 녹음 시작/저장/취소. API: `GET /api/vmemos`, `GET /api/vmemos/file?name=`, `POST /api/vmemos/del`, `POST /api/vmemos/rec|rec/stop|rec/cancel`.
- 안전: 파일 이름은 글자·숫자·`_`·`-` + `.wav` 만 허용하고 `..`·경로 구분자를 원천 차단. 보관 2000건·SD 여유 500MB를 넘기 직전에 오래된 것부터 정리합니다.

### 2. TTS 오프라인 캐시 — `main/tts_cache.c/.h` (신규, v0.6.6의 sd_store 캐시를 분리·확장)
- 같은 멘트를 다시 읽을 때 OpenAI TTS를 부르지 않고 `/sdcard/tts/tts_<64bit해시>_<바이트>.wav`를 바로 재생합니다 (크레딧 0 + 지연 단축).
- 문구는 먼저 **정규화**(앞뒤 공백 제거, 줄바꿈·연속 공백 → 한 칸)해서 줄바꿈만 다른 같은 말이 한 캐시로 모입니다. **240바이트 이하의 짧고 반복되는 멘트만** 캐시하고 장문 브리핑·일회성 답변은 캐시하지 않습니다.
- 저장은 `.tmp` → `rename`(원자적). 실패·SD 없음은 조용히 건너뛰고 그대로 온라인 TTS로 재생합니다.
- 상한 2000건 / 500MB, 넘으면 수정 시각이 가장 오래된 것부터 삭제. 웹 `⚡ TTS 오프라인 캐시` 카드에서 파일 수·용량·재사용/새로 받음 횟수 확인과 [캐시 비우기]. API: `GET /api/tts_cache/stats`, `POST /api/tts_cache/clear`.

### 3. 연단위 블랙박스 아카이브 — `main/archive_store.c/.h` (신규)
- 대화: `/sdcard/archive/chat/YYYY-MM-DD.jsonl` — 한 줄 `{"t":"14:23:05","q":"들은 말","a":"아리 답"}` (하루 64KB를 넘으면 `_2.jsonl`로 이어 씀).
- 단가: `/sdcard/archive/prices/YYYY-MM-DD.json` — `gonibot-prices.json` 원문을 그날 처음/내용이 바뀔 때만 저장(같은 내용은 다시 쓰지 않음).
- 날짜는 KST(UTC+9) 기준이고 파일 이름은 **`YYYY-MM-DD` 숫자만** 허용해 path traversal을 막습니다.
- 시스템 프롬프트: 저장된 최신 날짜 몇 개와 “과거 기록이 있다”는 안내만 넣고, **질문에 날짜가 있을 때만**(`2026-12-18`, `12월 18일`, `어제`, `그제`, `지난주`, `지난달`, `작년 3월 5일`) 그날 대화·시세 파일을 짧게 읽어 주입합니다. 전체 덤프는 하지 않습니다.
- 웹 `🕰️ 블랙박스 아카이브` 카드: 날짜 목록, 대화/단가 조회, 다운로드. API: `GET /api/archive/dates`, `/api/archive/chat?date=`, `/api/archive/prices?date=`.

### 4. 커스텀 알람 벨소리·효과음 팩 — `main/sound_pack.c/.h` (신규)
- `/sdcard/sounds/*.wav`를 웹에서 올리고 **알람·딩동·호출** 자리에 고릅니다(NVS `snd_alarm`/`snd_chime`/`snd_wake`, 재부팅 뒤에도 유지). 펌웨어 재업로드 없이 교체됩니다.
- 고른 파일이 없거나 PCM WAV가 아니거나 재생에 실패하면 **v0.9.1 기본 “딩-동, 딩-동” 2연속**으로 100% 자동 폴백합니다. v0.6.6의 `/sdcard/sounds/alarm.wav`도 알람 자리를 비워 두면 그대로 씁니다(기존 동작 유지).
- 업로드는 `/sdcard/sounds/upload.tmp`로 받아 WAV 머리말(PCM·1~2ch·8/16bit·8~48kHz·data)을 검사한 뒤 rename. 최대 2MB, 파일 이름은 글자·숫자·`_`·`-` + `.wav`만.
- 웹 `🔔 커스텀 효과음·알람음` 카드: 목록·미리 듣기·슬롯 선택·기본음 되돌리기·삭제. API: `GET /api/sounds`, `/api/sounds/file`, `POST /api/sounds/upload|select|del`.

### 5. SD 이사 프로필 — `main/profile_store.c/.h` (신규)
- `/sdcard/gonibot_profile.json` 한 파일에 **비민감 설정만** 미러링: 볼륨·자동 회전·화면 방향·좌우 반전·상시 호출어·배경 적용·고른 효과음 이름.
- 부팅 때: 프로필이 없으면 지금 설정으로 한 번 만들고, 있으면 **이 보드에 아직 적용 표시(NVS `prof_ok`)가 없을 때만**(= 새 보드) 자동 적용합니다.
- 웹 `🚚 SD 이사` 카드: [SD에 설정 저장]·[SD에서 설정 불러오기].
- 기억·음성메모·블랙박스·효과음·TTS 캐시는 파일이라 **SD만 새 보드에 꽂으면 그대로 복원**됩니다.

### 6. PIN 암호화 비밀 백업 — `main/secrets_store.c/.h` (신규)
- 기존 프로필이 담지 않는 **민감 정보**(Wi-Fi SSID·비밀번호 3슬롯, OpenAI API 키, 상태 URL, ntfy 토픽)를 4~6자리 PIN으로 암호화해 `/sdcard/gonibot_secrets.enc`에 저장합니다.
- **PBKDF2-HMAC-SHA256**(salt 16B 랜덤, 20,000회) → 32B 키, **AES-256-GCM**(IV 12B 랜덤, tag 16B). 파일 = `"GBSEC1\0\0"`(8) + iter(4B BE) + salt(16) + iv(12) + tag(16) + ciphertext.
- **PIN은 펌웨어·NVS·SD 어디에도 저장하지 않습니다.** 평문 JSON은 메모리에서만 만들고 사용 즉시 0으로 지우며 SD·로그에 남기지 않습니다.
- PIN이 틀리거나 파일이 1비트라도 변조되면 GCM 태그 검증에서 거부되고 **NVS 기존 값은 그대로** 둡니다("PIN이 맞지 않아요"). 5회 연속 실패하면 30초 잠급니다.
- 복원 뒤 네트워크 설정이 바뀌므로 재부팅을 안내합니다(응답이 끊기지 않게 자동 전환하지 않음). API: `GET /api/secrets/status`, `POST /api/secrets/backup`, `POST /api/secrets/restore`.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/voice_memo.c/.h`(신규), `main/tts_cache.c/.h`(신규), `main/archive_store.c/.h`(신규), `main/sound_pack.c/.h`(신규), `main/profile_store.c/.h`(신규), `main/secrets_store.c/.h`(신규), `main/sd_store.c/.h`(TTS 캐시 분리), `main/audio.c`, `main/voice.c/.h`, `main/ui.c`, `main/main.c`, `main/status_client.c`, `main/web_server.c`, `main/web/index.html`, `main/CMakeLists.txt`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(전체 C 파일 + CMake 소스 목록 — 새 파일 6개 포함).
- 호스트 단위 시험 통과: `voice_memo_test.py`(WAV 헤더·이름·path traversal·길이·헤더 패치), `tts_cache_test.py`(정규화·64bit 키·안전 이름), `archive_test.py`(날짜 검증·경로·JSON 이스케이프·‘어제/지난주/12월 18일/작년’ 해석), `sound_pack_test.py`(이름 sanitizing·슬롯), `profile_store_test.py`(JSON 읽기·민감 키 없음), `secrets_test.py`(암호화 사양: 정상 PIN 일치·오답 PIN 거부·1비트 변조 거부·평문 미노출 + Python이 만든 파일을 C 파서가 읽는 포맷 일치).
- 기존 시험 `wake_word_test.py`, `alarm_voice_stop_test.py`, `memory_store_test.py` 그대로 통과(v0.8.0·v0.9.1·v0.9.2 무변경 확인).
- **실물 확인 필요**: ① “아리야, 음성 메모” → 10초 말하기 → 자동 저장·웹 재생, ② 버튼/터치로 저장 중지, ③ 자주 쓰는 멘트 2회차 캐시 히트(`/api/tts_cache/stats` hits 증가), ④ 효과음 업로드·선택 후 알람 울림, ⑤ 날짜를 말해 어제 단가를 묻는 대화, ⑥ PIN 백업 후 재부팅/새 보드에서 복원, ⑦ 녹음 120초 동안 소리 끊김 여부(250ms SD 쓰기).

---

## 고니봇 v0.9.2 — 아리 장기 기억 (말로 저장·삭제 · 웹 제어판 관리)

아리(고니봇)가 사장님이 말로 가르쳐 준 사실·선호·말투를 **재부팅 뒤에도·다음 날에도 기억하는 장기 기억** 기능을 넣은 버전입니다. 3분이 지나면 잊던 대화 맥락과 달리, 장기 기억은 SD카드(없으면 SPIFFS)의 `ari_memory.json` 파일 하나에 남습니다. v0.9.1의 알람 딩-동 2연속·음성 끄기와 v0.9.0 시트 4곳 전체 데이터 응답, 그 이전 기능은 그대로입니다.

### 1. 장기 기억 저장소 (`main/memory_store.c/.h` 신규 · `main/app_config.h`)

- 저장 경로는 기존 음성메모 저장소(`memo_store.c`)의 SD 우선 마운트와 `memo_store_root()`를 그대로 씁니다. **SD카드가 있으면 `/sdcard/ari_memory.json`, 없으면 SPIFFS 폴백 `/storage/ari_memory.json`** (SPIFFS는 폴더가 없어 마운트 뿌리에 바로 둡니다).
- 파일 형식: `[{"id":1,"t":"목전지 1박스는 약 18.7kg","ts":"12-19 14:00"}]` — 최대 **`ARI_MEM_MAX` 100건**, 항목당 **`ARI_MEM_TEXT_MAX` 200바이트(UTF-8)**. 넘치면 가장 오래된 것부터 정리하고, 200바이트를 넘는 문장은 UTF-8 글자 경계에서 자릅니다.
- **원자적 쓰기**: 같은 폴더의 `ari_memory.json.tmp`에 전부 쓴 뒤 `rename`으로 바꿔 끼웁니다(rename이 막히면 직접 복사로 마무리). 쓰다 끊겨도 이전 파일은 남습니다. 뮤텍스로 httpd·voice 태스크가 함께 써도 안전합니다.
- 함수: `mem_store_init()` · `mem_store_add()`(완전 일치 중복은 기존 id 반환) · `mem_store_del_id()` · `mem_store_del_match()`(부분 일치, 대소문자 무시) · `mem_store_clear()` · `mem_store_count()` · `mem_store_backend_name()`(`"SD"`/`"SPIFFS"`) · `mem_store_format_prompt()`(최신순 목록, 버퍼 초과 방지) · `mem_store_list()` · `mem_store_apply_tags()`.
- 데이터는 PSRAM 힙에 올려 둡니다(100건 × 224B ≒ 22KB — 내부 SRAM 보호). 변경은 `sd_log("MEM", ...)`로 오프라인 로그(`/sdcard/logs/gonibot.log`)에도 남습니다.
- `main/main.c` `app_main()`이 `voice_init()`(SD 마운트) 뒤에 `mem_store_init()`을 부릅니다. `main/CMakeLists.txt` SRCS에 `memory_store.c` 추가.

### 2. gpt-4o-mini 시스템 프롬프트 주입 + 말로 저장·삭제 (`main/audio.c` · `main/memory_store.c`)

- `chat_sys_append_data()` 맨 앞에서 `mem_store_format_prompt()`로 **장기 기억 목록(최신순, 저장 시각 포함)**을 시스템 프롬프트(`CHAT_SYS_MAX` 64KB 안)에 붙이고 규칙을 넣습니다. 큰 시트 JSON보다 앞에 두어 JSON이 커도 기억이 잘리지 않게 했습니다.
  - 사용자가 `"기억해"`, `"외워"`, `"잊지 마"`, `"앞으로는 ~"`처럼 장기 기억할 사실·선호·말투를 알려 주면 응답 **맨 앞**에 `[MEM_SAVE: 짧은 핵심 문장]` 한 줄을 붙이고 뒤에 자연스럽게 대답.
  - `"~ 잊어"`, `"~ 기억 지워"`라고 하면 응답 맨 앞에 `[MEM_DEL: 검색어]` 한 줄을 붙이고 뒤에 자연스럽게 대답.
  - **일반 질문·시트 조회·계산·알람·타이머·피클 명령에는 절대 `[MEM_SAVE]`·`[MEM_DEL]`을 붙이지 않는다**. 기존 `[ALARM_...]`·`[PICKLE]` 규칙은 그대로.
- 응답을 받으면 `audio_chat_answer()`가 정리 직후 `mem_store_apply_tags()`를 불러 `[MEM_SAVE: ...]` → `mem_store_add()`, `[MEM_DEL: ...]` → `mem_store_del_match()`를 실행하고 **태그를 응답에서 지웁니다**. 태그가 여러 개여도 루프로 모두 처리하고, 남은 순수 본문만 화면·TTS·대화 히스토리로 갑니다. 태그만 있고 본문이 없으면 “네, 기억했어요.” 같은 짧은 안내로 채웁니다.
- 패턴은 대소문자·공백·전각 콜론(`：`)을 봐주고, 대괄호가 닫히지 않았거나 콜론이 없으면(`[MEM_SAVE]`) 태그로 보지 않습니다.

### 3. 웹 제어판 「🧠 아리 장기 기억」 카드 (`main/web_server.c` · `main/web/index.html`)

- `GET /api/memories` → `{"ok":true,"backend":"SD|SPIFFS","count":N,"items":[{"id":1,"t":"...","ts":"..."}]}` (최신순)
- `POST /api/memories` `{"text":"..."}` → 추가 후 `{"ok":true,"id":N,"count":N,"backend":"SD|SPIFFS"}`
- `POST /api/memories/del` `{"id":N}` 또는 `{"all":true}` → `{"ok":true,"deleted":N,"count":N}`
- 웹 카드: **저장소 배지(SD/SPIFFS) · 기억 건수 · 입력창+[기억 추가] · 각 항목 [삭제] 버튼 · [전체 삭제]**. 5초마다 목록을 다시 읽어 기기에서 말로 저장한 기억도 바로 보입니다. 기존 카드 레이아웃·기능은 그대로이고, 핸들러 등록 상한만 48 → 52로 늘렸습니다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/memory_store.c`(신규), `main/memory_store.h`(신규), `main/CMakeLists.txt`, `main/main.c`, `main/audio.c`, `main/web_server.c`, `main/web/index.html`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(전체 C 파일 + CMake 소스 목록 — `memory_store.c` 추가).
- 호스트 단위 시험 `scratch/gonibot-check/memory_store_test.py`(실제 `memory_store.c`를 호스트에서 컴파일·링크): 저장·JSON 형식·원자적 쓰기(.tmp 없음)·중복·최신순 목록·검색 삭제·id 삭제·1근 600g 태그 저장·여러 태그·대소문자/전각 콜론·태그만 있을 때 안내·다른 태그 무변화·200바이트 UTF-8 경계 잘림·100건 상한(가장 오래된 5건 정리)·새 프로세스 재시작 복원·SPIFFS 폴백 이름 — 전부 통과.
- 기존 단위 시험 `alarm_voice_stop_test.py`(끄기 40 + 계속 20 + NULL), `wake_word_test.py`(인정 25 + 비인정 25 + NULL) 통과 — `voice.c`는 손대지 않았습니다.
- **실물 확인 필요**: “아리야, 목전지 한 박스는 18킬로야, 기억해” → “네, 기억했어요” → 재부팅 뒤 “목전지 한 박스 무거워?” 질문에 기억을 참고해 답하는지, “그거 잊어”로 지워지는지, 웹 제어판 `🧠 아리 장기 기억` 카드에 SD 배지·목록·추가/삭제가 되는지.

---

## 고니봇 v0.9.1 — 알람 딩-동 2연속 · 알람 울림 중 음성으로 끄기

알람 소리가 “삡” 한 번만 들리던 문제를 고치고, 알람이 울리는 중에 **“알겠어”, “알람 멈춰”, “꺼줘” 같은 말로 알람을 끌 수 있는** 버전입니다. v0.9.0의 시트 4곳 전체 데이터(64KB) 응답과 그 이전 기능은 그대로입니다.

### 1. 알람음 `딩-동` 2연속 워밍업 (`main/audio.c/.h` · `main/voice.c`)

- **원인**: 기존 `audio_play_dingdong()`은 `play_tone(1318, 170)` → `spk_close()` → `spk_open()` → `play_tone(1046, 260)`으로 스피커를 두 번 열고 닫았습니다. ES8311/PA 앰프가 깨어나는 동안 첫 음(`딩`)이 잘려 둘째 음만 `"삡"`처럼 한 번 들렸습니다.
- **추가**: `audio_play_alarm_chime()` — 스피커를 **한 번만** 열고 부팅 비프음(`boot_beep_write()`) 패턴 그대로 이어 낸다:
  `160ms 무음 워밍업` → `딩(1318Hz, 160ms)` → `무음 50ms` → `동(1046Hz, 220ms)` → `무음 180ms` → `딩(1318Hz, 160ms)` → `무음 50ms` → `동(1046Hz, 220ms)` → `무음 60ms` (진폭 `0.60f`, 8ms 페이드, 조각마다 `s_play_abort` 확인 → 버튼/터치 끄기 즉시 반응).
- `voice.c` `alarm_sound_play()`가 커스텀 SD `alarm.wav`가 없을 때 `audio_play_alarm_chime()`을 부른다(커스텀 WAV·실패 시 폴백 그대로). 기존 `play_tone()`·`audio_play_dingdong()`·`audio_play_boot_beep()`는 건드리지 않았고, 알림음 테스트(`CMD_DINGDONG`)는 기존 `audio_play_dingdong()` 그대로다.

### 2. 알람 울림 중 음성으로 끄기 (`main/voice.c` · `main/app_config.h`)

- `do_alarm_ring()`의 반복 사이 대기(`alarm_wait_ms(ALARM_RING_WAIT_MS)` 5초)를 `alarm_wait_voice_or_stop()`로 확장했다. **스피커가 닫힌 반이중 상태**(알람음·TTS 재생이 끝난 뒤)라 자기 소리 오탐이 없다.
  - 120ms 여운 뒤 약 **3초**(`ALARM_VOICE_LISTEN_MS 3000`) 마이크를 열어 **30ms 서브프레임 RMS**(`> VOICE_VAD_MIN_RMS 200`)로 말소리를 감지한다. 중간에 `alarm_ring_stop_requested()`(버튼·터치 끄기)면 즉시 탈출.
  - 유효 발화가 잡히면(누적 **250ms 이상** `ALARM_VOICE_MIN_SPEECH_MS` & 피크 **≥ `VOICE_STT_MIN_PEAK` 220**, 첫 음절 앞 90ms 여유, 최대 **2.5초** `ALARM_VOICE_MAX_REC_MS`, 발화 뒤 600ms 침묵이면 종료) Whisper STT(`audio_stt_wav`, `STT_PROMPT_KO`)로 변환한다.
  - 인식 문장에 끄기 키워드가 있으면 **`alarm_ring_stop()`** + `sd_log("ALARM", "음성으로 끔: …")` + 짧은 확인 비프(`audio_play_beep(1568, 90)`) → 화면 복귀·알람 종료(기존 종료 경로 그대로).
  - 키워드(`alarm_voice_stop_match()`): `알겠어` `알았어` `알람 멈` `알람 꺼` `알람 정지` `알람 끝` `알람 그만` `멈춰` `멈추` `그만` `꺼줘` `됐어` `오케이` `확인` `일어났` `중지` `정지` `시끄` `조용`. 공백·문장부호는 무시하고 이어 붙인 문자열에서 찾되, 오탐 방지를 위해 한 글자 `꺼`와 `ok`는 **낱말 경계**(`꺼`·`꺼요`·`꺼라`·`꺼버려` / `ok`·`okay`)로만 인정한다(`꺼내 줘`, `꺼져`, `book` 등은 통과).
  - 말소리가 없거나 키워드가 아니면 남은 시간만큼 쉬고 다음 반복(`딩-동 딩-동` + TTS)을 계속한다.
  - `oai_key_is_set()`이 꺼져 있거나 녹음 버퍼가 없으면 기존 `alarm_wait_ms(ALARM_RING_WAIT_MS)`로 안전 폴백한다.
  - 기존 버튼/터치 끄기(`PWR`, `+/KEY`, `BOOT/-`, 화면 터치)와 2분 타임아웃(`ALARM_RING_TIMEOUT_MS`)은 100% 그대로다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/audio.c`, `main/audio.h`, `main/voice.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(전체 C 파일 + CMake 소스 목록).
- 호스트 단위 테스트 `scratch/gonibot-check/alarm_voice_stop_test.py`(voice.c의 `alarm_voice_stop_match()` 본문을 그대로 떼어 컴파일): 끄기 40건(`알겠어`·`알람 멈춰`·`꺼`·`OK`·`조용히 해줘` 등) + 계속 20건(`꺼내 줘`·`꺼져`·`book`·`알람 맞춰줘` 등) + NULL 통과.
- **실물 확인 필요**: 알람 울릴 때 “딩-동”이 두 번 또렷하게 들리는지,“알겠어”/“알람 멈춰”/“꺼줘”로 알람이 꺼지고 확인 비프 뒤 시계로 돌아오는지, 버튼·터치 끄기와 기존 기능이 그대로인지.

---

## 고니봇 v0.9.0 — 구글 시트 4곳 전체 데이터(64KB) 수신·응답 확장

아리가 구글 시트 4곳(매입원장·통합 납품/계산서·제일축산 일일매출·곤이네 가맥집 일일매출)의 **전체 데이터**를 알고 답하도록, `gonibot-prices.json`(구 스키마 약 1.5KB)을 받는 버퍼를 64KB로 키우고 gpt-4o-mini 시스템 프롬프트 안내를 확장한 버전입니다. 구 1.5KB 스키마와 새 전체 스키마를 모두 그대로 받습니다(하위 호환 100%). v0.8.0의 대화 끊김 개선(VAD 2.8초·미완성 문장 이어 듣기·첫 문장 먼저 말하기·바지-인)과 그 이전 기능은 그대로입니다.

### 1. PSRAM 버퍼 확장 (`main/app_config.h` · `main/status_client.c/.h`)

- `PRICES_BODY_MAX` **8,192 → 65,536**(64KB ×2, 현재/수신 버퍼 모두 PSRAM) — 시트 4곳 전체 JSON 수신.
- `PRICES_API_BODY_MAX` **49,152 → 131,072**(128KB) — Gist API 응답(이스케이프된 본문 + 개정 history 메타)을 받기. API 응답이 넘치거나 실패하면 기존처럼 raw Gist URL 폴백(둘 다 64KB 상한).
- `prices_info_t`에 `delivery_log_count`(dl=납품장부 건수) 추가 — `prices_parse_meta()`가 `p`·`d` 개수뿐 아니라 `dl` 개수도 센다. 구 1.5KB 스키마에는 `dl`이 없으므로 0으로 안전하게 처리.
- SD 백업(`/sdcard/gonibot_prices.json`)도 64KB까지 저장·복구 그대로.
- 로그: `시세 갱신: 매입 N개 · 납품 N개 · 납품장부 N건 (시각, N바이트) · SD 백업`.

### 2. gpt-4o-mini 시스템 프롬프트 확장 (`main/audio.c` `chat_sys_append_data`)

- `CHAT_SYS_MAX` **20,480 → 65,536**(64KB, PSRAM), `CHAT_BODY_MAX` **32,768 → 98,304**(96KB, PSRAM).
- 새 스키마 설명: `u` 기준 시각 / `p` 매입원장 품목별 요약(`n` 품명, `v` 거래처, `o` 원산지, `st` 보관상태, `lp` 최신단가, `pp` 직전단가, `ld` 최근입고일, `cnt` 입고건수, `w` 최근 입고중량 kg 배열, `avg_w` 평균중량, `box_kg` 추정 1박스 평균 kg — null이면 추정 불가) / `d` 활성 거래처별 납품단가·원가·마진율·작업내용/비고 / `dl` 11~12월 납품장부 전체 `[날짜, 거래처, 품목, kg, 단가, 금액, 계산서상태, 발행일, 입금상태, 비고]` / `s.j` 제일축산 소매 매출(`tot`·`days`·`avg`·`goal`·`pct`·`nov`·`rows` 11~12월 일별 결제수단 전체) / `s.g` 곤이네 가맥집 매출(`tot`·`days`·`avg`·`nov`·`rows`) / `s.dm`·`s.dm_nov` 납품 별도 합계.
- 답변 규칙: 매입가·이전 단가·입고 중량·박스당 평균 kg·거래처별 납품단가·원가·마진(1근=600g)·지난 납품 이력·계산서/입금 상태·일별 매출·결제수단 질문은 **[PICKLE]로 넘기지 말고 JSON에서 직접 계산해 답한다**. 정말 JSON 안에 해당 품목/날짜가 없을 때만 "시트 데이터에 없어요"라고 한다. 짧고 또박또박 2~3문장 구어체. 소매(`s.j`·`s.g`)와 납품(`s.dm`) 매출 절대 혼합 금지.
- `s.j`·`s.g` rows의 합계 칸에는 드물게 '기타'(카드·QR) 금액이 합계에만 포함될 수 있어, 합계 숫자를 우선 신뢰하라고 명시.
- 시스템 프롬프트가 64KB에서 잘리면 로그에 경고(`시스템 프롬프트 잘림`).
- 구 1.5KB 스키마(`p`=[품명, 원/kg, 입고일], `d` 5칸, `s.j`·`s.g` 배열)일 때도 모양에 맞춰 읽도록 안내.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/status_client.c`, `main/status_client.h`, `main/audio.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(전체 C 파일 + CMake 소스 목록).
- 호스트 단위 테스트: 실제 `gonibot_full.json`(17,949바이트) `p`=51·`d`=13·`dl`=51·`u`=12-19 12:18 파싱, 구 1.5KB Gist `p`=25·`d`=13·`dl`=0(하위 호환), `dl` 없는 JSON·깨진 JSON 처리, Gist API 응답에서 본문 꺼내기(20,470바이트 → 17,949바이트 일치) 통과.
- 프롬프트 크기 추정: 실데이터로 시스템 프롬프트 약 24.2KB(64KB 상한, 여유 41KB), 이스케이프된 요청 본문 약 26.8KB(96KB 상한, 여유 71KB).
- **실물 확인 필요**: Gist가 시트 4곳 전체 JSON으로 교체된 뒤 "아리야"로 깨워 매입 단가·입고 중량·박스당 kg·거래처 납품마진·지난 납품 이력·계산서/입금 상태·일별 매출·결제수단을 물어 답하는지, 웹 상태 카드 표시, 기존 기능이 그대로인지.

---

## 고니봇 v0.8.0 — 대화 끊김 개선 통합 (VAD 2.8초·30ms 피크 · 미완성 문장 이어 듣기 · 첫 문장 먼저 말하기 · 말하는 중 끊기)

"아리야"와 대화할 때 말이 끝나기 전에 끊겨 "생각 중"으로 넘어가던 문제를 한 번에 묶어 고친 버전입니다. v0.7.1의 VAD 개선(침묵 2.8초 · 30ms 음절 피크) 위에 ① 미완성 문장 자동 재청취 ② 답변 첫 문장 먼저 말하기 ③ 말하는 중 즉시 끊기(바지-인)를 얹었습니다. v0.7.0의 매입가·납품단가·마진·매출 음성 응답, v0.6.9의 30ms 게이지, 자체 알람·타이머, SD카드 4종, 물리 버튼 볼륨, PWR 시계 복귀, KITT, mDNS, 한글 폰트 2,350자, 브리핑, 연속 대화, ntfy는 그대로입니다.

### 1. VAD 침묵 감지 — v0.7.1 포함 (`main/voice.c` `capture_pcm`)

- **원인**: 발화 후 `silence_ms >= 1500`(1.5초)만 되어도 녹음을 끊고 "생각 중"으로 넘어갔고, 발화 판정은 100ms 평균 `rms > VOICE_SPEECH_RMS(250)`만 봐서 조용하게 말하거나 어미가 흐려지면 말하는 도중에도 `silence_ms`가 쌓였습니다.
- **수정**: `#define VOICE_END_SILENCE_MS 2800` 추가 — 발화 뒤 연속 침묵이 2.8초 이어질 때만 녹음을 종료합니다. 30ms 서브프레임 루프에서 `max_sub_rms`(그 100ms 조각의 가장 큰 30ms RMS)를 계산해, 이미 발화가 시작된 뒤(`speech == true`)에는 `rms > VOICE_SPEECH_RMS || max_sub_rms > VOICE_SPEECH_RMS`이면 `silence_ms = 0`으로 리셋합니다. 발화 시작 판정과 무음 취소(`no_speech_cancel_ms`·`VOICE_VAD_MIN_RMS`)는 기존 그대로입니다.

### 2. 미완성 문장 자동 재청취 (`is_incomplete_utterance`, `relisten_if_incomplete`)

- Whisper STT 결과가 연결어·추임새("음", "어", "그", "저기", "잠깐", "잠깐만", "그러니까", "그니까", "근데", "그런데", "그리고", "있잖아", "아니", "말이야")로 끝나거나, 말끝이 `...` / `…` / `,` / `—`로 끝난 미완성 문장이면 "생각 중"으로 보내지 않고 `ui_voice_listen(true, "계속 말씀하세요")`로 짧게 이어 듣습니다(녹음 끝 판정은 VAD 2.8초 규칙, 무음 대기는 `CONV_LISTEN_WAIT_MS`).
- 이어 들은 STT 결과는 앞 텍스트 뒤에 공백으로 붙여 한 문장으로 `gpt-4o-mini`에 보냅니다. 재청취는 **최대 2회**까지만합니다. 이어 듣기 도중 PWR을 누르면 바로 취소하고 시계로 돌아갑니다.
- 낱말 경계를 확인해 "밥 먹었어"의 "어"처럼 일반 단어 끝 글자는 재청취하지 않습니다. 첫 질문(`do_record_cmd`)과 연속 대화 후속 질문(`conversation_followup_loop`) 모두에 적용됩니다.

### 3. 첫 문장 먼저 말하기 (`sentence_split_pos`, `speak_answer`)

- `gpt-4o-mini` 답변(2~3문장)을 통째로 `audio_tts_speak()`에 넣고 기다리지 않고, 첫 문장 끝(`. `, `! `, `? `, `.\n`, 줄바꿈)에서 1차 분할해 **첫 문장을 먼저 재생**한 뒤 남은 문장을 이어 재생합니다. 화면의 `ui_voice_qa(text, answer, 120000)`에는 처음부터 전체 답변을 표시합니다.
- 첫 문장이 너무 짧거나(8바이트 미만, 예 "네. ") 나머지가 너무 짧으면(6바이트 미만) 나누지 않고 기존처럼 한 번에 재생합니다. TTS 문장별로 SD 캐시(`/sdcard/tts`)를 그대로 씁니다.

### 4. 말하는 중 즉시 끊기 · 바지-인 (`voice_tts_abort`, `speak_answer`)

- 답변 TTS 재생 중 `s_tts_playing`을 세우고 중단 플래그 `s_tts_abort`를 `audio_play_abort_set()`으로 `audio.c`에 넘깁니다. **큰 눈 화면(`UI_MODE_FACE`) 터치(`ui.c` `screen_pressed_cb`) · PWR 버튼 짧은 누름(`pwr_back_to_clock`) · "+/KEY" 녹음 버튼 길게 누름(`key_task`)**이 `voice_tts_abort()`를 부르면 현재/남은 문장 재생을 조각(약 64ms) 단위로 바로 멈춥니다.
- 끊은 뒤에는 실패 문구 없이 바로 다음 질문 청취(연속 대화 후속 청취 "더 말씀하세요")로 복귀합니다. 재생 중이 아니면 `voice_tts_abort()`는 아무 일도 하지 않고 기존 동작(표정 바꾸기·시계 복귀·볼륨·녹음) 그대로입니다.
- 알람 울림 중지는 기존 `alarm_ring_stop_ptr()` 플래그를 그대로 씁니다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/voice.c`, `main/voice.h`, `main/ui.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(`voice.c`, `ui.c`, CMake 소스 목록).
- `is_incomplete_utterance`·`sentence_split_pos` 호스트 단위 테스트 통과(연결어/추임새 14종·끝 문장부호, "밥 먹었어" 같은 일반 단어 제외, 첫 문장 분할).
- **실물 확인 필요**: "아리야"로 깨워 중간에 쉬거나 "음 그러니까…"처럼 말끝을 흘려도 끊기지 않고 이어 듣는지, 답변 첫 문장이 빨리 들리는지, 말하는 중 화면 터치·PWR·녹음 버튼으로 바로 끊고 다음 질문을 받는지, 기존 기능이 그대로인지.

---

## 고니봇 v0.7.1 — 말 끝나기 전에 끊기던 VAD 개선 (침묵 2.8초 · 30ms 음절 피크)

"아리야"로 대화할 때 말이 끝나기 전에 녹음이 끊겨 "생각 중"으로 넘어가던 문제를 고쳤습니다. 발화 뒤 침묵 종료 시간을 1.5초 → 2.8초로 늘리고, 말하는 중에는 100ms 평균 소리 크기가 잠깐 내려가도 30ms 음절 피크가 살아 있으면 침묵으로 세지 않습니다. 수정은 `main/voice.c`의 `capture_pcm()` 한 곳뿐이며, v0.7.0의 매입가·납품단가·마진·매출 음성 응답, v0.6.9의 30ms 게이지 등 기존 기능은 그대로입니다.

### 1. VAD 침묵 감지 (`main/voice.c`)

- **원인**: `capture_pcm()`이 발화 후 `silence_ms >= 1500`(1.5초)만 되어도 즉시 녹음을 멈추고 "생각 중"으로 넘어갔고, 발화 여부는 100ms 평균 `rms > VOICE_SPEECH_RMS(250)`만 봤기 때문에 조용하게 말하거나 어미가 흐려지는 순간 평균이 250 아래로 떨어지면 말하는 도중에도 `silence_ms`가 누적됐습니다.
- **수정**:
  - `#define VOICE_END_SILENCE_MS 2800` 추가 — 발화 뒤 연속 침묵이 2.8초 이어질 때만 녹음을 종료합니다.
  - 100ms 조각을 30ms 서브프레임(`HOTWORD_FRAME_SAMPLES` 480샘플)으로 나누는 루프에서 `max_sub_rms`(그 조각의 가장 큰 30ms RMS)를 계산합니다.
  - 발화 시작 판정은 기존처럼 100ms 평균 `rms > VOICE_SPEECH_RMS`만 유지(소음 오발화 방지). 이미 발화가 시작된 뒤(`speech == true`)에는 `rms > VOICE_SPEECH_RMS || max_sub_rms > VOICE_SPEECH_RMS`이면 `silence_ms = 0`으로 리셋해 30ms 음절 피크가 살아 있는 동안에는 중간에 끊기지 않습니다.
  - 무음 취소(`no_speech_cancel_ms` → `peak >= VOICE_VAD_MIN_RMS`이면 발화 인정) 판정과 호출어 감시(`hotword_monitor_loop`)·호출어 판정은 그대로입니다.
  - 다른 모듈(`status_client.c`, `audio.c`, `ui.c`, `deskclock.c`, `alarm.c`, `web_server.c` 등)은 수정하지 않았습니다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/voice.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(`voice.c`, CMake 소스 목록).
- **실물 확인 필요**: "아리야"로 깨워 중간에 잠깐 쉬거나 조용하게 이어 말할 때 "생각 중"으로 먼저 끊기지 않고 2.8초 침묵까지 듣는지, 말을 마친 뒤에는 기존처럼 답변으로 넘어가는지, 기존 기능이 그대로인지.

---

## 고니봇 v0.7.0 — 매입가·납품단가·마진·매출 음성 응답 연동 (gonibot-prices.json)

"아리야"로 물어보면 최신 매입단가·납품단가·마진·매출 요약을 보드가 직접 답합니다. 비공개 Gist의 `gonibot-prices.json`(초경량 압축 스키마, 약 1.5KB)을 상태 폴링과 같은 5분 주기로 함께 받아 `gpt-4o-mini` 시스템 프롬프트에 원문 그대로 넣습니다. v0.6.9의 30ms 게이지, 부팅 비프음, SD카드 4종 활용·SD 파랑/빨강, 알람 테두리 6색, 자체 알람·타이머, 브리핑, 연속 대화(`BRIEF_AUTOPLAY=0`), PWR 시계 복귀, KITT, mDNS, 물리 버튼 볼륨, 한글 폰트, "네, 주인님! 말씀하세요.", ntfy, 충전 상향, 배지 직행은 그대로입니다.

### 1. gonibot-prices.json 수신 (`main/status_client.c/.h`, `main/app_config.h`)

- `status` 폴링 태스크가 5분마다(부팅 직후 + 웹 [지금 새로고침]) 상태 JSON과 함께 시세 JSON도 받습니다.
- 1차는 **GitHub Gist API** `GET https://api.github.com/gists/d2eea9080c5b8b17ae58efa64f22921d`(인증 불필요, User-Agent `gonibot/0.7.0`) 한 번으로 응답의 `files["gonibot-prices.json"]["content"]`를 바로 꺼냅니다 — raw Gist CDN의 404·캐시 지연을 피합니다. API가 실패하면 2차로 raw URL(`.../raw/gonibot-prices.json`)을 직접 받습니다.
- 응답 전체 버퍼는 PSRAM 48KB(`PRICES_API_BODY_MAX`, 현재 약 15.7KB — 메타·history 포함), 압축 JSON 본문은 PSRAM 8KB 버퍼 2개(`PRICES_BODY_MAX`, 현재/수신)를 번갈아 씁니다. 스택에는 두지 않습니다.
- 압축 스키마: `u` 기준 시각(예 `12-19 10:55`), `p` 매입 `[품명, 원/kg, 최근입고일]` 25개, `d` 납품 `[거래처, 품목, 납품단가, 대외비 원가, 판매가 기준 마진율]` 13개, `s.j` 제일축산 12월 소매 `[누적, 일수, 일평균, 월목표, 달성률%, {일:매출}]`, `s.g` 곤이네 가맥집 `[누적, 일수, 일평균, {일:매출}]`, `s.dm` 12월 납품 별도 매출 합계.
- SD카드(/sdcard)가 마운트돼 있으면 `/sdcard/gonibot_prices.json`으로 백업 저장(`.tmp` → rename)하고, 부팅 뒤 시세 데이터가 아직 없으면 SD 백업을 먼저 불러옵니다. SD가 없으면 PSRAM 캐시만 유지합니다.
- 웹 제어판 **상태** 카드에 `매입 25개 · 납품 13개 · 12-19 10:55` 한 줄 추가(`GET /api/info` → `status.prices`).

### 2. gpt-4o-mini 시스템 프롬프트 (`main/audio.c`, `main/voice.c/.h`)

- `audio_chat_answer()`가 시스템 프롬프트(`s_chat_sys`, 4KB → 20KB PSRAM)에 ① 지금 마감·납품 상태(`sales_missing`·`deliveries`·`updated`) ② 최신 `gonibot-prices.json` 원문과 스키마 설명 ③ 정육 마진 규칙을 붙입니다.
- 매입가·납품단가·마진·매출·미입력·납품 질문은 `[PICKLE]`로 넘기지 않고 아리가 직접 답합니다. 원가 → 판매가 → 단위당 남는 금액 → 판매가 기준 마진율 → 원가 대비 수익률 순서로 짧고 또박또박 2~3문장, 1근=600g, 소매 매출과 납품 매출은 절대 섞지 않고 따로, 데이터에 없는 품목은 "시트 기준 목록에 없어요"/"업데이트 시각 기준이에요"라고 답하게 했습니다.
- 요청 본문 버퍼 `CHAT_BODY_MAX` 10,240 → 32,768B(PSRAM). 답변 버퍼는 320 → 512B(`voice.c` 2곳, `voice_status_t.last_answer`) — 2~3문장 답이 잘리지 않게.
- 기존 알람·타이머 프롬프트, 브리핑(`do_briefing()`), 연속 대화(최대 8턴/3분), ntfy `[PICKLE]` 흐름은 그대로입니다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/status_client.c/.h`, `main/audio.c`, `main/voice.c/.h`, `main/web_server.c`, `main/web/index.html`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(전체 C 파일 + CMake 소스 목록).
- **실물 확인 필요**: "아리야" 뒤 "미전지 매입가 얼마야?" / "미라쥬 돈갈비 마진 얼마야?" / "이번 달 제일축산 매출 얼마야?" 질문에 아리가 실제 데이터로 직접 답하는지, 웹 상태 카드의 `매입 25개 · 납품 13개 · 12-19 10:55` 표시, 기존 기능이 그대로인지.

---

## 고니봇 v0.6.9 — 큰 눈 화면 마이크 게이지를 탁상시계 화면과 똑같이 (30ms 서브프레임 일치)

큰 눈 화면의 마이크 게이지가 탁상시계 화면보다 낮고 둔하게 움직이던 것을 고쳤습니다. v0.6.8의 시계·눈 게이지 위치와 모양, 부팅 비프음, SD 4종/파랑·빨강 `SD`, 알람 다색 테두리, 자체 알람·타이머, 브리핑, 연속 대화, `BRIEF_AUTOPLAY=0`, PWR 시계 복귀, KITT, mDNS, 물리 버튼 볼륨, 한글 폰트, ntfy, 충전 상향, 배지 직행은 그대로입니다.

### 1. 큰 눈 화면 게이지 (`main/voice.c` `capture_pcm()`)

- **원인**: 탁상시계 화면(`hotword_monitor_loop`)은 30ms 프레임마다 RMS를 재어 `mic_level_publish(rms)`를 초당 33회 부릅니다. 큰 눈 화면에서 음성을 녹음하는 `capture_pcm()`은 100ms 조각 전체의 평균 RMS를 초당 10회만 넘겼습니다. 100ms 평균은 음절 순간 피크가 뭉개져 30ms 값보다 낮고, 어택 스무딩(`>> 1`)도 3.3배 덜 돌아 게이지가 늦게 올라왔습니다.
- **수정**: `capture_pcm()`이 읽어 온 100ms 조각(`n` 샘플, 보통 1600)을 **30ms 서브프레임(480샘플 = `AUDIO_REC_RATE * 30 / 1000`, `HOTWORD_FRAME_SAMPLES`)** 으로 나누어 각 서브프레임의 RMS를 구하고, 서브프레임마다 `mic_level_publish(sub_rms)`를 부릅니다. 입력 크기와 스무딩 횟수가 `hotword_monitor_loop`와 완전히 같아져 눈 화면과 시계 화면의 게이지 체감이 같아집니다.
- 녹음·VAD用 100ms `rms`·`peak`·`VOICE_SPEECH_RMS` 판정은 한 글자도 바꾸지 않았습니다.
- 게이지 감도 곡선(`MIC_LEVEL_FLOOR_RMS 50`, `MIC_LEVEL_HALF_RMS 250`)과 400ms 타임아웃은 v0.6.8 그대로입니다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/voice.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(`voice.c`, CMake 소스 목록).
- **실물 확인 필요**: 큰 눈 화면에서 말할 때 게이지가 탁상시계 화면과 같은 세기·속도로 움직이는지, 기존 기능이 그대로인지.

---

## 고니봇 v0.6.8 — 큰 눈·탁상시계 마이크 게이지 개선 (눈 아래·날짜 아래 가운데 확장 바) · 감도 상향

v0.6.7의 마이크 레벨 게이지를 보기 좋게 다듬고 감도를 올린 버전입니다. 부팅 비프음(v0.6.7), SD 4종/파랑·빨강 `SD`, 알람 테두리, 자체 알람·타이머, 브리핑, 연속 대화, `BRIEF_AUTOPLAY=0`, PWR 시계 복귀, KITT, mDNS, 물리 버튼 볼륨, 한글 폰트, ntfy, 충전 상향, 배지 직행은 그대로입니다.

### 1. 큰 눈 화면 게이지 (`main/ui.c`, `main/mic_gauge.c/.h`)

- 눈 위(y 94~128)의 5칸 세로 이퀄라이저를 없앴습니다.
- **눈 이미지 아래 빈 띠**(y 370~380, 높이 10px · 폭 240px, 가운데 X=240)에 **가운데에서 양쪽(좌·우)으로 같은 길이만큼 퍼지는 슬림 둥근 수평 게이지**를 넣었습니다. 눈 스프라이트 아래 끝 y 358(시선 이동 ±5 → 363)·답변 문구 3줄 위 끝 y 387과 각 7px 여유라 겹침 0px입니다.
- 트랙은 어두운 `#15242A`, 채움은 레벨에 따라 어두운 시안 `#1E4E58` → 초록 `#34C759` → 노랑 `#FFD60A` → 주황 `#FF9C33`.
- `mic_gauge_create_center(parent, x, y, w, h)`를 추가했습니다. 시계 화면용 기존 `mic_gauge_create()`(5칸 세로 바)는 그대로 남아 있습니다.

### 2. 탁상시계 화면 게이지 (`main/deskclock.c`)

- 시계 숫자와 날짜 사이(y 250~284)의 5칸 세로 이퀄라이저를 없앴습니다.
- **날짜 아래·날씨 위 빈 띠**(y 335~345, 높이 10px · 폭 240px, 가운데 X=240)에 큰 눈 화면과 같은 가운데 확장 수평 게이지를 넣었습니다. 날짜 라벨(y 290~319)·날씨 라벨(y 361~388)과 각 16px 여유, `[녹음]` 버튼(x 398~462, y 348~388)·시계 숫자(y 58~279)·하단 안내 줄(y 436~456)과 겹침 0px입니다.

### 3. 마이크 게이지 감도 (`main/voice.c`)

- 기존 `MIC_LEVEL_FULL_RMS 2000` 선형은 일반 말소리(RMS 250~500)에서 12~25%밖에 안 올라 거의 안 움직이는 것처럼 보였습니다.
- 바닥 `MIC_LEVEL_FLOOR_RMS 50`을 누르고 그 위에서 `t = (rms − 50) × 100 ÷ (rms − 50 + 250)`로 바꿨습니다. 집 유휴 RMS 20~60 → 0~4%, 보통 말소리 250 → 44% · 600 → 69%, 큰 소리 1500 → 85% · 4000 → 94%로 움직입니다.
- `mic_level_publish` / `voice_get_mic_level`의 400ms 타임아웃과 마이크 OFF·재생 중 0으로 부드럽게 내려가는 동작은 그대로입니다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/mic_gauge.c/.h`, `main/ui.c`, `main/deskclock.c`, `main/voice.c`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(변경 4개 C 파일, CMake 소스 목록).
- **실물 확인 필요**: 큰 눈 화면(눈 아래)과 탁상시계 화면(날짜 아래) 게이지가 겹침 없이 가운데에서 양쪽으로 퍼지는지, 말할 때 감도가 시원하게 올라가는지, 기존 기능이 그대로인지.

---

## 고니봇 v0.6.7 — 부팅 비프음 상향 · 탁상시계/큰 눈 실시간 마이크 레벨 게이지

v0.6.6의 부팅 비프음이 잘 안 들려 비프음만 키운 핫픽스에, 화면에서 소리 크기를 눈으로 보는 마이크 레벨 게이지를 더했습니다. 그 밖의 v0.6.6 기능(128GB SD 4종, SD 파랑/빨강, 알람 테두리 0.9초 6색, 자체 알람·타이머, 브리핑, 연속 대화, mDNS, KITT, 물리 버튼 볼륨, 한글 폰트, ntfy, 충전 상향, 배지 직행, `BRIEF_AUTOPLAY=0`)은 그대로입니다.

### 1. 부팅 비프음 상향 (`main/audio.c/.h`, `main/voice.c`)

- 원인: `boot_beep_once()`가 `audio_play_beep(1568, 60)`과 `audio_play_beep(2093, 110)`을 따로 불러 매번 `spk_open()` → 60ms 출력 → `spk_close()`를 반복했습니다. ES8311/PA 앰프가 깨어나는 동안 소리가 잘렸고 진폭(0.30)도 약했습니다.
- `audio_play_boot_beep()` 하나로 합쳤습니다(기존 `play_tone`·`audio_play_beep`·`audio_play_dingdong`은 그대로). 스피커를 한 번만 열고 **160ms 무음 워밍업** 뒤 **1568Hz 160ms → 70ms 무음 → 2093Hz 240ms → 60ms 무음**(진폭 0.72, 8ms 페이드)을 내고 닫습니다.
- 볼륨 0%(음소거)면 울리지 않습니다. 볼륨 1~74%면 비프 동안만 75%로 임시 상향(`audio_volume_temp_set(75)` → 끝나면 `-1`)하고, NVS `vol`과 화면 볼륨은 그대로입니다.
- `voice.c`의 `boot_beep_once()`는 이 함수만 부르고, SD 로그에 `BOOT 부팅 비프음 재생/생략/실패 (볼륨 N%)` 한 줄을 남깁니다.

### 2. 실시간 마이크 레벨 게이지 (`main/mic_gauge.c/.h` 신규, `main/voice.c/.h`, `main/deskclock.c`, `main/ui.c`)

- `voice.c`가 이미 읽고 있는 마이크 PCM(상시 호출어 감시 30ms 프레임·녹음 100ms 조각)의 RMS를 0~100으로 정규화해 어택/릴리즈 스무딩한 값을 `voice_get_mic_level()`로 노출합니다(atomic, 새 마이크 스트림을 열지 않음). 마이크가 닫혀 400ms 넘게 갱신이 없으면 0.
- **탁상시계 화면**: 시계 숫자와 날짜 사이 빈 띠(y 250~284, 가운데)에 5칸 세로 이퀄라이저 바. 기존 시계·날짜·날씨·배지·KITT·SD 표시·[녹음] 버튼·하단 안내 줄과 겹치지 않습니다.
- **큰 눈 화면**: 들은 말(위쪽 y 48) 아래·눈 이미지(y 142~) 위 빈 띠(y 94~128, 가운데)에 같은 게이지.
- 조용할 땐 어두운 시안, 말소리가 올라오면 초록 → 노랑 → 주황. 100ms 타이머로 값이 바뀐 칸만 다시 그리고, 마이크가 꺼진 스피커 재생·대기 중에는 부드럽게 0으로 내려갑니다.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/audio.c/.h`, `main/voice.c/.h`, `main/mic_gauge.c/.h`(신규), `main/deskclock.c`, `main/ui.c`, `main/CMakeLists.txt`, `docs/index.html`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(기존 22개 C 파일 + `mic_gauge.c`, CMake 소스 목록).
- **실물 확인 필요**: 부팅/재부팅 때 "삐빅"이 크고 또렷하게 들리는지, 음소거(0%)면 안 울리는지, 탁상시계·큰 눈 화면에서 말할 때 게이지가 소리 크기대로 올라갔다 내려오는지, 기존 기능이 그대로인지.

---

## 고니봇 v0.6.6 — 128GB SD카드 4종 활용 (메모 대용량 · 커스텀 알람음/TTS 캐시 · 탁상시계 배경 · 오프라인 로그)

128GB microSD를 본격적으로 활용하는 패키지입니다. SD카드가 없거나 exFAT/마운트 실패로 SPIFFS 폴백이어도 **기존 기능(v0.6.5까지)은 100% 그대로** 동작합니다. 여기에 부팅 비프음, 탁상시계 SD 표시(파랑/빨강), 알람 울림 테두리 깜빡임이 함께 들어갑니다.

### 1. SD카드 진단 표시 (`main/memo_store.c/.h`, `main/web_server.c`, `main/web/index.html`)

- `bsp_sdcard_mount()` 실패 시 정확한 `esp_err_to_name()`(예: `ESP_FAIL` = exFAT/포맷 불일치 의심, `ESP_ERR_TIMEOUT` = 카드 없음/접촉 불량), 코드, `errno`, 원인 힌트를 남겨 **`GET /api/info`의 `sd` 객체**와 웹 상태 화면(저장소 줄 + SD카드 활용 카드)에 그대로 보여 줍니다.
- 자동 포맷은 하지 않습니다(`CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL=n` 유지). FAT32로 포맷하라는 안내만 합니다.
- SD카드가 마운트되면 `/sdcard/{sounds,tts,bg,logs}` 폴더를 준비합니다.

### 2. 음성 메모·대화 대용량 저장 (`main/memo_store.c`, `main/app_config.h`, `main/web_server.c`)

- SD카드 보관 한도를 20건 → **1,000건**(`MEMO_MAX_FILES_SD 1000`)으로 늘렸습니다. 저장 뒤 SD카드 여유가 **50MB 밑으로 떨어질 때만** 오래된 메모부터 정리합니다(`MEMO_SD_MIN_FREE`). SPIFFS 폴백은 기존 3건·256KB 여유 그대로입니다.
- 디렉터리 스캔을 `ids[32]` 고정 배열 없이 한 번 훑는 방식으로 바꿔 1,000건에서도 스택을 쓰지 않습니다.
- 웹 제어판 메모 목록은 **최신 30건**(`MEMO_WEB_LIST_MAX`)만 보여 주고 전체 건수(`total`)를 함께 내려줍니다.

### 3. 커스텀 알람음 · TTS SD카드 캐시 (`main/sd_store.c/.h` 신규, `main/audio.c`, `main/voice.c`, `main/web_server.c`)

- **커스텀 알람음**: `/sdcard/sounds/alarm.wav`(PCM WAV, 8~48kHz · 8/16bit · 모노/스테레오, 최대 2MB)가 있으면 알람 울림 때 기본 딩동 대신 그 WAV를 먼저 재생하고, 없거나 재생에 실패하면 기존 딩동으로 폴백합니다.
- 웹 SD카드 카드에서 알람음 **업로드**(`POST /api/sd/alarm-sound`, WAV 머리말 검증)/**삭제**(`/api/sd/alarm-sound/delete`)/**테스트 재생**(`/api/sd/alarm-sound/test`)이 됩니다.
- **TTS 캐시**: `audio_tts_speak()`가 같은 문구를 다시 읽을 때 `OPENAI TTS` API를 부르지 않고 `/sdcard/tts/tts_<해시>_<길이>.wav`에서 즉시 재생합니다(오늘 아침 브리핑 `briefing_text`, 같은 답변 등). 처음 받은 WAV는 재생을 마친 뒤 저장하고, 120개를 넘으면 가장 오래된 캐시부터 지웁니다. SD카드가 없으면 기존 그대로 TTS API를 부릅니다.

### 4. 대기화면 커스텀 배경 — 디지털 액자 (`main/ui.c/.h`, `main/sd_store.c`, `main/web/index.html`)

- 웹에서 이미지를 고르면 브라우저 `<canvas>`가 480×480으로 자르고 RGB565(작은 바이트 먼저, 460,800바이트)로 변환해 `POST /api/sd/bg/upload` → `/sdcard/bg/wallpaper.bin`에 저장합니다.
- 탁상시계 레이어 맨 뒤에 배경을 깔고 검정 60% 반투명 막을 덮어 큰 시계·날짜·날씨·배지가 잘 보이게 합니다.
- 웹에서 **[배경 적용 ↔ 기본 검정으로 복귀]**(`POST /api/sd/bg?on=0|1`)와 **삭제**(`/api/sd/bg/delete`)가 됩니다. 설정은 NVS `bg_on`에 저장됩니다.
- 배경이 없거나 OFF이거나 SD카드가 없으면 배경 객체 자체를 만들지 않아 **기존 검은 탁상시계 화면과 1px도 다르지 않습니다.**

### 5. 오프라인 자동 로그 (`/sdcard/logs/gonibot.log`) + 웹 조회 (`main/sd_store.c`, `main/voice.c`, `main/main.c`, `main/web_server.c`)

- 부팅·버전, Wi-Fi 연결(SSID/IP/RSSI), SD 마운트 결과, 알람 등록/울림/종료, 호출어 감지, 브리핑, 연속 대화, 메모 저장, 오류를 타임스탬프와 함께 이어 기록합니다(뮤텍스 보호, 1MB를 넘으면 `gonibot.log.1`로 로테이션). 매초 도는 타이머 루프에서는 쓰지 않습니다.
- 웹에서 **최근 로그 보기 / 다운로드**(`GET /api/sd/log?max=32768[&dl=1]`)와 **로그 비우기**(`POST /api/sd/log/clear`)가 됩니다.

### 6. 추가 UI (사용자 요청)

- **부팅·재부팅 비프음**: 오디오 준비가 끝난 `voice_task` 시작 시 짧은 "삐빅"(1568Hz → 2093Hz)을 1회 울립니다. 현재 볼륨이 0%(음소거)이면 울리지 않습니다.
- **탁상시계 SD 표시**: 상단 상태 줄 Wi-Fi 상태와 버전 사이 빈 자리에 작은 `SD` — SD카드 인식 시 **파란색(#4A9EFF)**, 미인식(SPIFFS 폴백) 시 **빨간색(#FF4D4F)**. 배지·시계·KITT·버전·배터리와 겹치지 않습니다.
- **알람 울림 표시 변경**: 화면 전체를 주황 바탕으로 덮던 `UI_MODE_ALARM` 레이어를 없애고, **탁상시계 화면은 그대로** 둔 채 화면 바깥 테두리 14px만 900ms(0.9초)마다 **빨강 #FF3B30 → 주황 #FF9500 → 노랑 #FFD60A → 초록 #34C759 → 파랑 #007AFF → 보라 #AF52DE** 순으로 색이 바뀌며 깜빡이는 투명 오버레이로 바꿨습니다. 안쪽은 완전 투명해서 시계·날짜·날씨·배지가 그대로 보이고, 화면 아무 곳이나 터치하거나 물리 버튼(PWR·+/KEY·BOOT/-)을 누르면 즉시 꺼지며 깜빡임도 사라집니다. 테두리는 위·아래·왼·오른 4개 띠로 나눠 띠 영역만 다시 보냅니다.

### 유지된 것 (v0.6.5까지)

- 자체 알람·타이머([ALARM_...] 태그, NVS `alarms` 최대 8개), 음성 브리핑("아리야" → "브리핑", `BRIEF_AUTOPLAY=0`), 연속 대화 루프/3분 맥락, 가운데 PWR 시계 복귀, "네, 주인님! 말씀하세요.", KITT 일정 속도, mDNS `gonibot.local`, 물리 버튼 볼륨/OSD, 한글 2,350자 폰트, `[PICKLE]` ntfy, 충전 전류 상향, 상단 배지 직행은 그대로입니다.

---

## 고니봇 v0.6.5 — 보드 자체 알람·타이머 (아리가 직접 저장하고 정각에 울림)

"아리야"라고 부른 뒤 **"9시 50분에 알람 맞춰줘"**, **"내일 아침 7시 알람"**, **"10분 뒤 타이머"**처럼 말하면 이제 피클로 넘기지 않고 **고니봇(아리) 본체가 직접 저장하고 정각에 화면과 소리로 울립니다.** "알람 몇 시에 돼 있어?", "알람 꺼줘", "9시 50분 알람 취소해줘", "타이머 취소"도 보드가 직접 처리합니다. v0.6.4의 음성 브리핑("아리야" → "브리핑")·연속 대화, v0.6.3의 PWR 버튼 시계 복귀·호출 응답 "네, 주인님! 말씀하세요."·KITT 일정 속도·mDNS, v0.6.2의 물리 버튼 볼륨·소리 크기 바·게인 ×3.5, v0.6.1의 한글 2,350자 폰트, v0.6.0의 기능은 그대로입니다.

### 1. 알람·타이머 모듈 (`main/alarm.c/.h` 신규, `main/CMakeLists.txt`)

- **최대 8개 슬롯**, NVS namespace `gonibot` 키 **`alarms`**(짧은 키 이름, blob 392바이트)에 저장해 재부팅·전원 꺼짐 후에도 유지합니다. 절대시각 알람과 상대 타이머 모두 목표 **UTC epoch(`time_t`)**로 저장하고, 타이머는 원래 초(`timer_sec`)와 라벨("10분")을 함께 남깁니다.
- **울림 감지**: 시각(SNTP/복원 시각, 2024년 이후)이 유효할 때 1초 안에 도래한 알람을 `alarm_take_due()`가 꺼냅니다. 5분(`ALARM_GRACE_SEC`) 넘게 지난 알람은 놓친 것으로 보고 버립니다(전원을 껐다 켰을 때 옛 알람이 울리지 않게).
- **문자열 도우미**: KST `HH:MM` 표시, 발음용 "오전 9시 50분"·"내일 오전 7시"·"12월 21일 오전 7시", 기간 "10분"·"30초"·"1시간 30분".

### 2. 음성 명령 — gpt-4o-mini가 `[ALARM_...]` 태그로 답한다 (`main/audio.c/.h`, `main/voice.c`)

- 시스템 프롬프트에 **현재 한국 시각(`timesync_kst_tm`) `YYYY-MM-DD HH:MM 요일`**을 주입하고, 알람·타이머는 피클(`[PICKLE]`)이 아니라 태그로 답하게 했습니다(PSRAM `s_chat_sys`, 요청 버퍼 `CHAT_BODY_MAX` 8,192 → 10,240B).
  - `[ALARM_SET] YYYY-MM-DD HH:MM` — 절대시각 알람. 날짜가 없으면(예: "9시 50분") 지금부터 12시간 안에 오는 가장 빠른 시각으로 계산합니다(지금 10:00에 "9시 50분" → 오늘 21:50; 23:00이면 내일 09:50). "오전/오후"가 있으면 그대로 따르고, "내일/모레/오늘"도 처리합니다.
  - `[ALARM_TIMER] 초` — "10분 뒤 타이머" → `[ALARM_TIMER] 600`, "30초 타이머" → `[ALARM_TIMER] 30`. 단위(`10분`, `1시간 30분`)가 붙어 와도 받습니다. 최대 24시간.
  - `[ALARM_LIST]` — 설정된 알람을 빠른 순으로 TTS 요약(최대 3개는 전부, 그 이상은 가장 빠른 두 개).
  - `[ALARM_CANCEL] all | timer | HH:MM[,HH:MM] | nearest` — 전부·타이머만·그 시각·가장 가까운 것.
- 답이 `[ALARM_...]`로 시작하면(`audio_chat_is_alarm()`) 피클(ntfy)로 보내지 않고 `alarm_handle_tag()`가 실행한 뒤 **"네, 오전 9시 50분에 알람 맞출게요."**, **"네, 10분 타이머 맞출게요."**처럼 TTS로 답합니다. 알람 태그답은 대화 히스토리에 넣지 않습니다. 첫 명령(`do_record_cmd`)과 연속 대화 후속 질문(`conversation_followup_loop`) 둘 다에서 처리합니다.

### 3. 정각에 울림 — 화면 + 딩동 + TTS 반복 (`main/voice.c`, `main/ui.c/.h`, `main/audio.c`)

- 음성 태스크가 도래한 알람을 꺼내 **`UI_MODE_ALARM`** 화면(어두운 주황 바탕 + 주황 테두리 · 탁상시계와 같은 184px 큰 시각 `09:50` · `오전 9시 50분 알람`/`10분 타이머` · "버튼이나 화면을 누르면 꺼져요")을 띄우고, **딩동 + "고니 님, 오전 9시 50분 알람입니다!"**(타이머는 "고니 님, 10분 타이머 시간입니다!")를 약 7초 간격(`ALARM_RING_WAIT_MS` 5초 대기 + 재생)으로 반복합니다.
- TTS 문장은 첫 회에 한 번만 받아 PSRAM(512KB `ALARM_TTS_BUF_MAX`)에 캐시해 반복 재생하므로 API를 되풀이해서 부르지 않습니다(키·네트워크가 없으면 딩동만 반복).
- **끄기**: 가운데 `PWR`, 옆 버튼 `+/KEY`·`BOOT/-`(짧게·길게 모두), 화면 아무 곳이나 터치 → 즉시 알람 화면이 시계로 돌아가고, `audio_play_abort_set(alarm_ring_stop_ptr())` 중단 플래그로 **재생 중인 소리도 조각(64~128ms) 단위로 바로 멈춥니다**. 아무도 끄지 않으면 2분(`ALARM_RING_TIMEOUT_MS`) 뒤 스스로 멈춥니다.
- **볼륨**: 기존 볼륨 설정을 존중하되 1~59%면 울림 동안만 60%(`ALARM_TEMP_MIN_VOL`)로 임시 상향합니다(`audio_volume_temp_set()`, NVS `vol`·화면 표시 값은 그대로). 0%(음소거)는 그대로 둡니다.
- 울린 일회성 알람은 자동 비활성화(`alarm_ring_finish()` → NVS 저장)됩니다. 상시 호출어 감시 중에도 30ms마다 도래 여부를 확인해 마이크를 닫고 알람을 울립니다.

### 4. 시계 화면 · 웹 제어판 표시 (`main/deskclock.c`, `main/web_server.c`, `main/web/index.html`)

- **시계 화면**: 레이아웃은 그대로 두고 하단 안내 줄 9초 순환에 알람을 한 칸 끼웁니다 — 4초 "아리야" 안내 → 3초 **"알람 2개 · 오전 9시 50분 알람"**(1개면 "오전 9시 50분 알람", 타이머면 "10분 타이머") → 2초 IP. 알람이 없으면 기존 그대로입니다.
- **웹 제어판**: 새 **알람 · 타이머** 카드에 설정된 알람 목록(설명·도착 시각, 울리는 중 표시)과 개별 **삭제**, **전체 삭제** 버튼이 생겼습니다. `GET /api/info`에 `alarms` 배열·`alarm_ringing`, `POST /api/alarm/delete`(`{"slot":N}` 또는 `{"all":true}`) 추가.

### 변경 파일
`VERSION`, `main/CMakeLists.txt`, `main/alarm.c/.h`(신규), `main/app_config.h`, `main/audio.c/.h`, `main/voice.c`, `main/ui.c/.h`, `main/deskclock.c`, `main/main.c`, `main/web_server.c`, `main/web/index.html`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(21개 C 파일 + CMake 소스 목록). 호스트에서 `alarm.c` 단위 테스트: 절대시각·상대 시각(12시간 규칙)·내일·타이머·목록·취소·도래·만료(5분)·8개 한도 모두 기대대로 동작.
- **실물 확인 필요**: "아리야" → "9시 50분에 알람 맞춰줘"가 피클이 아니라 "네, 오전 9시 50분에 알람 맞출게요."로 답하고 정각에 알람 화면 + 소리가 나는지, PWR·옆 버튼·화면 터치로 바로 꺼지는지, 재부팅 후 알람이 유지되는지, 시계 하단 줄 알람 표시와 웹 알람 카드 삭제가 되는지, 기존 기능(PWR 복귀·볼륨·호출어·피클 ntfy·`BRIEF_AUTOPLAY=0`)이 그대로인지.

---

## 고니봇 v0.6.4 — 음성으로 오늘 브리핑 듣기 · "아리야" 연속 대화(맥락 유지 + 후속 청취)

"아리야"라고 부른 뒤 **"브리핑"**이라고 말하면 gpt-4o-mini나 피클로 보내지 않고 **보드 안의 오늘 브리핑을 바로 재생**합니다. 또 아리가 답을 마치면 **바로 다시 마이크를 열어 후속 말을 듣고**, 최근 대화 맥락을 이어서 답합니다. v0.6.3의 PWR 버튼 시계 복귀·호출 응답 "네, 주인님! 말씀하세요."·KITT 일정 속도·mDNS, v0.6.2의 물리 버튼 볼륨·소리 크기 바·게인 ×3.5, v0.6.1의 한글 2,350자 폰트, v0.6.0의 기능은 그대로입니다.

### 1. 음성 명령으로 오늘 브리핑 바로 듣기 (`main/voice.c`)

- "아리야" 호출 뒤 STT 글에 **`브리핑`**이 들어 있고 **설정·변경·알람·예약·보내기** 같은 다른 작업이 아니면(`is_briefing_request()`) — 예: "브리핑", "브리핑 해줘", "브리핑 읽어줘", "아침 브리핑", "오늘 브리핑" — 즉시 보드 안의 `do_briefing()`을 실행해 Gist의 `briefing_audio_url` WAV(없으면 `briefing_text`를 TTS로)를 읽어 줍니다. gpt-4o-mini 일반 질의나 `[PICKLE]` 피클 전달로 보내지 않습니다.
- `BRIEF_AUTOPLAY`는 **0 그대로**입니다 — 새 브리핑이 와도 혼자 낭독하지 않고, 이 음성 명령이나 웹 `브리핑 듣기` 버튼으로만 들립니다.
- 큰 눈 아래에 "브리핑 들려드릴게요"를 띄우고 재생이 끝나면 "브리핑 끝났어요" 뒤 시계로 돌아갑니다. 브리핑이 없으면 "브리핑이 없어요"를 보여 줍니다. 연속 대화 중에 "브리핑 들려줘"라고 해도 같은 경로로 재생합니다.

### 2. 아리와 자연스러운 연속 대화 — 맥락 유지 + 후속 청취 (`main/audio.c/.h`, `main/voice.c`, `main/app_config.h`)

**대화 맥락(히스토리)**
- `audio_chat_answer()`가 최근 **user/assistant 메시지 최대 6개(3번 주고받음)**를 PSRAM 히스토리에 쌓고, 다음 질문의 Chat Completions `messages`에 시스템 프롬프트 다음·현재 질문 앞에 이어 넣습니다. 성공한 일반 답변만 쌓고 `[PICKLE]` 표시답은 맥락에 넣지 않습니다.
- 요청 JSON 버퍼 `CHAT_BODY_MAX`를 4,096 → **8,192B**(PSRAM 힙)로 늘렸습니다. 히스토리 항목(`CHAT_HIST_TEXT` 320B × 6)도 PSRAM 힙(`audio_bufs_ensure`)이라 voice 태스크(10KB) 스택을 쓰지 않습니다.
- 새 "아리야" 세션을 시작할 때 마지막 대화에서 **3분(`CONV_HIST_TIMEOUT_MS`)이 지났거나 이전 대화를 명시적으로 끝냈으면**(`audio_chat_history_clear()`) 히스토리를 비우고 새 대화로 시작합니다.

**후속 질문 자동 청취(연속 대화 루프)**
- 답변 TTS를 마치면 바로 시계로 돌아가지 않고 250ms 여유 뒤 `ui_voice_listen(true, "더 말씀하세요")`로 바꾸고 **마이크를 자동으로 열어 최대 5초(`CONV_LISTEN_WAIT_MS`)** 후속 말을 듣습니다(발화 뒤 1.5초 침묵이면 종료 — 기존 `capture_pcm` 규칙 그대로).
- 말이 잡히면 Whisper STT → 이전 맥락을 이어 `gpt-4o-mini` 답변 → TTS로 다시 읽어 줍니다. 안전 상한은 **8턴(`CONV_MAX_TURNS`, 첫 질문 포함)**입니다.
- 후속 대답이 `[PICKLE]`이면 ntfy로 전달하고("피클에 전달했어요!") 대화를 마칩니다.
- 아무 말이 없거나(`samples <= 0`, 피크가 `VOICE_STT_MIN_PEAK` 미만, 무음 환각/프롬프트 메아리) **"그만", "됐어", "고마워", "수고했어", "종료"** 같은 종료 의사(짧은 문장, `is_end_intent()`)를 말하면 루프를 끝내고 탁상시계로 돌아갑니다(종료 의사면 히스토리도 초기화).
- **후속 청취 중 PWR 버튼**을 짧게 누르면 취소(`s_conv_cancel`)로 동작해 루프를 즉시 빠져나오고 탁상시계로 복귀합니다. 음성 녹음·변환·재생 중에는 v0.6.3처럼 PWR 시계 복귀를 건너뜁니다.
- 첫 질문 뒤 후속 질문은 메모로 저장하지 않습니다(첫 "아리야" 명령만 기존처럼 저장).

### 변경 파일
`VERSION`, `main/app_config.h`, `main/audio.c/.h`, `main/voice.c`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(20개 C 파일 + CMake 소스 목록).
- **실물 확인 필요**: "아리야" → "브리핑"으로 오늘 브리핑이 바로 나오는지, 답변 뒤 "더 말씀하세요"로 자동 청취되어 이어서 질문이 되는지, "그만/됐어"와 무음으로 끝나는지, 후속 청취 중 PWR로 시계 복귀가 되는지, 3분 지난 새 호출은 맥락이 초기화되는지, 기존 기능(PWR 복귀·볼륨·호출어·피클 ntfy·`BRIEF_AUTOPLAY=0`)이 그대로인지.

---

## 고니봇 v0.6.3 — 가운데 PWR 버튼 시계 복귀 · 호출 응답 “네, 주인님! 말씀하세요.” · KITT 속도 고정 · gonibot.local

보드 가운데 물리 버튼 **`PWR`(Key1)**을 짧게 누르면 큰 눈·알림 상세·퇴근 전 마감 체크 화면에서 **탁상시계로 바로 돌아옵니다.** 호출 응답 문구를 “네, 주인님! 말씀하세요.”로 바꾸고, KITT 스캐너 속도를 항상 일정하게 고쳤으며, **`http://gonibot.local` mDNS**로도 접속할 수 있습니다. v0.6.2의 물리 버튼 볼륨(+/KEY·BOOT/-)·소리 크기 바(OSD)·소프트 게인 ×3.5, v0.6.1의 한글 폰트 2,350자 전체, v0.6.0의 기능은 그대로입니다.

### 1. PWR 버튼 짧은 누름 → 시계 복귀 (`main/app_config.h`, `main/power.c/.h`, `main/voice.c`, `main/ui.c/.h`)

**하드웨어 확인 (Waveshare ESP32-S3-Touch-AMOLED-2.16 스키매틱 KEYS 블록 · AXP2101 Datasheet V1.4 · NuttX 보드 문서)**

| 연결 | 확인 내용 |
|---|---|
| Key1 `PWR` → `PWRON` | 누르면 AXP2101 30번 핀 `PWRON`(내부 100k 풀업 to VINT)이 GND로 당겨짐 |
| `PWRON` → RP6 510R → T1(BSS138) 게이트(R11 1K) | 누르면 게이트 LOW → T1 OFF |
| T1 드레인 `SYS_OUT` (R8 10K 풀업 → VCC3V3) → ESP32-S3 **GPIO16**(24번 핀) | **누르면 HIGH, 안 누르면 T1 ON으로 LOW — active high** (NuttX 보드 문서의 “PWR | GPIO16 | AXP2101 PWRON key, mirrored to GPIO16 (active high)”와 일치) |
| AXP2101 `INTSTS2`(0x49) bit3 `POWERON Short PRESS IRQ` | RW1C(1을 쓰면 지워짐) · `INTEN2`(0x41) bit3 기본 1b · 짧은 누름 기준 `REG 0x27[5:4] IRQLEVEL` 기본 **1.5s** |
| 길게 누르기 전원 꺼짐 | `REG 0x27[3:2] OFFLEVEL` 기본 **6s** — AXP2101 하드웨어 기능 그대로 두고 **설정 레지스터는 건드리지 않음** |

- **동작**: 큰 눈(`UI_MODE_FACE`)·알림 상세(`ALERT`)·마감 체크(`CHECK`) 화면에서 `PWR`을 1.5초 안에 짧게 누르면 `ui_return_to_clock()`이 음성 상태 문구와 예약된 복귀 타이머를 정리하고 **`UI_MODE_CLOCK`으로 즉시 전환**합니다. 음성 **녹음·변환·재생 중(`voice_is_active()`)에는 방해하지 않고 건너뜁니다.** 길게 누르면(1.5초 이상) 시계 복귀를 하지 않습니다(6초 전원 꺼짐은 AXP2101이 처리).
- **감지 두 가지**: ① `key_task`가 15ms마다 GPIO16(active high, 내부 풀업/풀다운 없음)을 40ms 디바운스로 읽어 떼는 순간 누른 시간이 `BTN_PWR_SHORT_MAX_MS`(1500ms) 미만이면 실행. ② 약 150ms마다 `power_pwr_short_press_take()`가 AXP2101 `INTSTS2(0x49)` bit3를 읽어 있으면 `0x08`만 써서 지우고 실행. 같은 누름이 두 경로로 와도 `PWR_DEDUPE_MS`(500ms) 안에는 한 번만. 부팅 때는 `power_pwr_short_press_clear()`로 남은 비트를 비웁니다.
- `+/KEY`·`BOOT/-` 볼륨·길게 녹음·소리 크기 바·게인은 그대로입니다.

### 2. 호출 응답 “네, 주인님! 말씀하세요.” (`main/app_config.h`, `main/voice.c`)

- `WAKE_REPLY_TEXT` `"네, 주인님!"` → **`"네, 주인님! 말씀하세요."`**
- `WAKE_REPLY_NAME` `"wake_reply_master.wav"` → **`"wake_reply_master2.wav"`** — 기존 보드에 이미 캐시된 예전 문구 WAV를 쓰지 않고, 처음 부팅 때 새 문구를 TTS로 한 번 받아 SD카드(또는 SPIFFS)에 저장합니다.
- 큰 눈 아래 안내 문구도 `WAKE_REPLY_TEXT`를 그대로 씁니다.

### 3. KITT 스캐너 속도 출렁임 수정 (`main/deskclock.c`)

- `kitt_timer_cb()`가 고정 40ms 틱당 step을 더하던 것을 **`esp_timer_get_time()` 실제 경과 시간 `dt_ms`(1~120ms로 클램프)** 기반으로 바꿨습니다. 다른 작업(호출어 확인·네트워크 등)으로 LVGL 타이머가 밀려도 이동 속도가 출렁이지 않습니다.
- 속도는 `s_kitt_lively`로 2배 뛰지 않고 **항상 일정**(`KITT_SPEED_Q8_S = 110 × 25 = 2750 Q8/s`, 약 2.4초 1왕복). 소수 나머지는 `s_kitt_frac`에 누적합니다. `s_kitt_lively`는 밝기(88%/100%)와 꼬리 길이(2.6/3.2칸)에만 씁니다.
- 숨은 화면(큰 눈·알림 상세)에서는 시각만 기록해 다시 시계로 돌아올 때 공백이 한 번에 반영되지 않게 했습니다.

### 4. mDNS `http://gonibot.local` (`main/idf_component.yml`, `main/CMakeLists.txt`, `main/wifi_mgr.c`, `main/web/index.html`)

- `espressif/mdns` 컴포넌트(`espressif/mdns: "^1.3.0"`) 추가, `main/CMakeLists.txt` REQUIRES에 `mdns`.
- Wi-Fi 연결 직후 `mdns_start_once()`가 한 번만 `mdns_init()` → `mdns_hostname_set("gonibot")` → `mdns_instance_name_set("Gonibot")` → `mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0)`를 호출합니다. 같은 Wi-Fi의 PC·휴대폰에서 `http://gonibot.local`로 접속할 수 있습니다(IP 접속도 그대로).

### 변경 파일
`VERSION`, `main/app_config.h`, `main/power.c/.h`, `main/ui.c/.h`, `main/voice.c`, `main/deskclock.c`, `main/wifi_mgr.c`, `main/idf_component.yml`, `main/CMakeLists.txt`, `main/web/index.html`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(20개 C 파일 + CMake 소스 목록).
- 회로·레지스터 근거: Waveshare 스키매틱 KEYS 블록(Key1 → PWRON/RP6 510R → T1 게이트, T1 드레인 SYS_OUT → R8 10K → GPIO16), AXP2101 Datasheet V1.4 표 4-1(PWRON 내부 100k 풀업)·6.13.2.24(REG 0x27 IRQLEVEL 기본 1.5s·OFFLEVEL 기본 6s)·6.13.2.41/44(INTEN2 0x41 bit3 기본 1b, INTSTS2 0x49 bit3 RW1C), NuttX 보드 문서(PWR=GPIO16 active high).
- **실물 확인 필요**: 큰 눈/알림 상세/마감 체크 화면에서 가운데 `PWR` 버튼을 짧게 누르면 즉시 시계로 돌아오는지, 6초 길게 누르면 예전처럼 전원이 꺼지는지, 음성 녹음·재생 중에는 시계 복귀를 건너뛰는지, “아리야” 호출 응답이 “네, 주인님! 말씀하세요.”로 새로 받아지는지, KITT 불빛이 일정 속도로 왕복하는지, `http://gonibot.local` 접속이 되는지.

---

## 고니봇 v0.6.2 — 물리 버튼 볼륨 조절 · 소리 크기 바(OSD) · “네, 주인님!” 소리 상향

옆면 물리 버튼(`+/KEY`·`BOOT/-`)으로 스피커 볼륨을 바꾸고 화면 가운데에 **소리 크기 바**를 띄웁니다. “네, 주인님!”, AI 답변 TTS, 음성메모 재생 소리가 작다는 피드백에 맞춰 소프트 게인을 ×2.4 → ×3.5로 올렸습니다. v0.6.1의 한글 폰트 2,350자 전체, v0.6.0의 배지 직행·시계 터치로 눈 안 넘어감·“네, 주인님!”·충전 상향·KITT 14칸·피클 ntfy 직접 명령은 그대로입니다.

### 1. 물리 버튼으로 볼륨 조절 (`main/voice.c`, `main/app_config.h`, `main/audio.c`)

- Waveshare 공식 회로도(`hardware/schematic/ESP32-S3-Touch-AMOLED-2.16-Schematic.pdf`)의 KEYS 블록에서 버튼 핀을 확인했습니다.

| 버튼(실크) | 회로 | GPIO | 동작 |
|---|---|---|---|
| `+/KEY` | Key3 · R18 10K 풀업 · 누르면 LOW | **GPIO18** | 짧게: 볼륨 **+10** · 1초 이상 길게: 녹음 시작/중지(기존 KEY3 기능) |
| `BOOT/-` | Key2 · R9 10K 풀업 · 누르면 LOW | **GPIO0** | 짧게: 볼륨 **-10** |
| `PWR` | Key1 → T1(BSS138) → GPIO16(SYS_OUT) · AXP2101 PWRON | GPIO16 | **건드리지 않음** |

- 볼륨은 0~100 범위에서 ±10(최대 100·최소 0). `audio_volume_set()`이 즉시 적용하고 NVS `vol`에 저장합니다. 재생 중이면 열려 있는 ES8311 코덱에도 `esp_codec_dev_set_out_vol()`로 바로 반영하고, 소프트 게인은 PCM 조각마다 다시 읽어 재생 도중에도 볼륨이 바뀝니다.
- 버튼 폴링 태스크(`key_task`)는 NVS를 쓰므로 스택을 PSRAM 2.5KB → 내부 RAM 4KB로 옮겼습니다.
- `+/KEY`를 짧게 누르면 볼륨, 1초 이상 누르고 있으면 예전처럼 녹음이 시작되고, 녹음 중에 다시 1초 길게 누르면 멈춥니다. 화면 [녹음] 버튼·웹 [음성 녹음]은 그대로입니다.
- GPIO0(`BOOT/-`)는 리셋 때만 부트 모드용 스트래핑 핀이라 평소에는 입력으로 읽기만 합니다(외부 10K 풀업 그대로 사용).

### 2. 화면 소리 크기 바(OSD) (`main/ui.c`, `main/ui.h`, `main/web_server.c`)

- `ui_show_volume_osd(int vol)` — 화면 가운데(320×104, 둥근 모서리·주황 테두리, 반투명 어두운 배경)에 **`볼륨 80%`** 글씨(alert22)와 진행 바(트랙 256×18, 주황 채움)를 띄우고 `VOLUME_OSD_MS`(2초) 뒤 스스로 숨깁니다.
- 시계·큰 눈·알림 상세·퇴근 전 마감 체크 어느 화면에서 눌러도 맨 위에 뜹니다(스크린의 마지막 자식, 터치는 통과시켜 아래 버튼이 그대로 동작). 화면 회전(`screen_rot`)도 다른 UI와 같은 프레임 경로라 0°/90°/180°/270° 모두 정상입니다.
- 웹에서 볼륨을 바꿀 때(`POST /api/volume`)도 기기 화면에 같은 바가 뜹니다.
- 피드백 비프음은 넣지 않았습니다 — 음성 태스크가 스피커를 쓰는 중에 버튼 태스크가 소리를 내면 I2S가 겹치기 때문입니다. 대신 소리 크기 바가 바로 뜨는 것으로 즉각 반응합니다.

### 3. “네, 주인님!”·AI 답변 소리 상향 (`main/audio.c`, `main/app_config.h`)

- 소프트 게인 상한 `AUDIO_SOFT_GAIN_MAX_Q8` **614(×2.4) → 896(×3.5, 약 1.46배)**. 기본 볼륨 70%에서도 ×1.98 → ×2.75.
- `audio_gain_q8()` 값은 볼륨에 비례(0% ×1.0 ~ 100% ×3.5)하며 `wav_stream_play()`·`play_tone()` 모든 재생 경로에 적용됩니다 — “네, 주인님!”(`wake_reply_master.wav`), OpenAI 답변 TTS, 음성메모, 아침 브리핑이 모두 같은 상향을 받습니다.
- 찢어짐 방지: `audio_soft_limit()` 소프트 니 문턱을 75%(24576) → **87.5%(28672)**로 올리고, 문턱 위는 32767에 부드럽게 점근하는 소프트 새터레이터(`knee + head*d/(d+head)`, 기울기 연속)로 바꿔 int32 곱 결과가 `[-32768, 32767]` 안에서 딱딱하게 잘리지 않고 눌리도록 했습니다. 0.9 풀스케일 사인 기준 하드 클립 27% → 0%.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/audio.c`, `main/audio.h`, `main/voice.c`, `main/voice.h`, `main/ui.c`, `main/ui.h`, `main/web_server.c`, `main/web/index.html`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과.
- 버튼 핀은 Waveshare 공식 회로도 KEYS 블록(Key1/Key2/Key3)에서 확인.
- **실물 확인 필요**: 옆 버튼 `+`/`-`로 볼륨이 10씩 바뀌고 소리 크기 바가 2초 뒤 사라지는지, `+/KEY` 1초 길게 누르면 녹음되는지, “네, 주인님!”·AI 답변 소리가 커졌는지.

---

## 고니봇 v0.6.1 — 한글 폰트 2,350자 전체 반영 (□ 깨짐 해결)

v0.6.0 실물에서 안내줄·마감 체크 화면·큰 눈 음성 응답의 일부 한글이 네모(□)로 깨지던 문제를 고쳤습니다. `gonibot_font_hint16`을 포함한 모든 한글 폰트에 **KS X 1001 상용 한글 2,350자 전체**를 넣었습니다. v0.6.0의 기능(배지 직행, 시계 터치로 눈 안 넘어감, “네, 주인님!”, AXP2101 충전 상향, KITT 스캐너 14칸, 고니봇→피클 ntfy 직접 명령)은 그대로입니다.

### 원인
- `gonibot_font_hint16`(16px 안내줄·마감 체크 보조줄·큰 눈 “들은 말”·알림 상세 작은 글씨)이 151자 subset(특정 문구의 글자만)이었고, `gonibot_font_date24`·`gonibot_font_weather22`도 21자·52자 subset이었습니다. gpt-4o-mini 답변, Whisper가 받아쓴 말, Gist의 매장명·거래처명, 새 안내 문구에 subset에 없는 한글(`야` `라` `고` `부` `기` `준` `미` `입` `력` `없` `늘` `건` `항` `목` `체` `밖` `맙` `습` 등)이 오면 LVGL이 글리프를 찾지 못해 `□`로 표시됐습니다.
- v0.6.0까지 KS X 1001 2,350자를 갖고 있던 것은 `gonibot_font_alert22` 하나뿐이었습니다.

### 변경
- `tools/gen_fonts.sh`: 한글이 들어가는 폰트 4종(`hint16`, `alert22`, `date24`, `weather22`)을 같은 문자 집합 `range:0x20-0x7E,ks1001:hangul,·°—℃±→↔∞`으로 생성하도록 통일했습니다(ASCII 95자 + KS X 1001 한글 2,350자 + 화면 기호 8자 = **2,453자**).
- `main/fonts/*.c` 재생성: 4종 모두 2,453자. `gonibot_font_clock184`(시계 숫자·콜론 13자)는 바뀐 것이 없습니다.
- 전체 한글 `AC00-D7A3` 11,172자는 넣지 않았습니다 — 4종 비트맵만 16px 1,224,445B · 22px 2,345,989B ×2 · 24px 2,761,518B = **약 8.68MB**로 `ota_0`/`ota_1` 파티션 한도 0x700000(7,340,032B)을 넘습니다. KS X 1001 2,350자는 실사용 한국어 99.9%를 덮습니다.
- `VERSION` / `main/app_config.h` fallback `FW_VERSION`: `0.6.0` → `0.6.1`.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/fonts/gonibot_fonts.h`, `main/fonts/gonibot_font_{hint16,alert22,date24,weather22}.c`, `tools/gen_fonts.sh`, `main/web/index.html`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과.
- 4종 폰트 모두 KS X 1001 한글 2,350자 + ASCII + `·°—℃±→↔∞` 누락 0자, 글리프 설명 2,454개(id 0 예약 포함) 확인.
- **실물 확인 필요**: “아리야” 안내줄, 퇴근 전 마감 체크 화면, 큰 눈 음성 응답의 어떤 한글도 □로 깨지지 않는지.

---

## 고니봇 v0.6.0 — 배지 직행 · “네, 주인님!” · 충전 상향 · KITT 확장 · 피클 직접 명령

시계 화면에서 손가락 하나로 바로 들어가게 다듬고, 충전과 KITT 스캐너를 키우고, 고니봇이 피클에게 일을 넘기는 길을 열었습니다. v0.5.0의 SD카드 저장 · 즉석 음성 비서(gpt-4o-mini→TTS) · USB 설치 NVS 보존 · 충전 표시, v0.4.16의 호출어 “아리야/아리아”, v0.4.15의 무한 재부팅 긴급 수정·브리핑 자동 낭독 끄기(`BRIEF_AUTOPLAY 0`)는 그대로입니다.

### 1. [마감 체크] 버튼 제거 & 상단 배지 직행 (`main/ui.c`, `main/alerts.c/.h`)

- 시계 화면 오른쪽 아래 파란 `[마감 체크]` 버튼(`s_check_btn`, x 390~462·y 394~430)을 없앴습니다. `[녹음]` 버튼은 그대로입니다.
- 상단 알약 배지를 누르면 바로 그 화면으로 갑니다 — **왼쪽(매출 마감 미입력, `user_data` 0) → `UI_MODE_CHECK`**(퇴근 전 마감 체크), **오른쪽(오늘/내일 납품, 1) · 오늘 일정 OK(2) → `UI_MODE_ALERT`**(알림 상세).
- 오작동 방지: 배지 터치 영역을 `lv_obj_set_ext_click_area(4)`로 바깥 4px까지 넓혀 높이 **36+8=44px**(손가락 최소 크기), 간격도 10→16px로 늘려 터치 영역이 겹치지 않게 했습니다. 알약·화면 자체 터치 모두 **`LV_EVENT_CLICKED`로 통일**해, PRESSED 시점에 화면을 숨길 때 생기던 “배지를 눌렀는데 눈 화면으로도 넘어감” 겹칩을 없앴습니다.
- `closing.c` 마감 체크 화면은 그대로 — 항목 바깥이나 10초 무터치면 시계로 돌아오고, 3개 체크/미입력 현황을 계속 보여 줍니다.

### 2. 시계 터치로 눈 화면 전환 제거 (`main/ui.c`, `main/deskclock.c`)

- `screen_pressed_cb`에서 `UI_MODE_CLOCK`일 때 `UI_MODE_FACE`로 넘기던 동작을 제거했습니다. 큰 눈은 **“아리야” 호출(`ui_voice_listen`)이나 웹 [큰 눈 모드] 버튼으로만** 깨어납니다.
- 알림 상세·마감 체크에서 바깥을 누르면 시계로 돌아오는 동작, 큰 눈에서 터치하면 표정이 바뀌는 동작은 그대로입니다.
- 시계 화면 하단 안내도 `"아리야"라고 부르면 깨어나요`로 바꿨습니다.

### 3. 호출 응답 “네, 주인님!” (`main/app_config.h`, `main/voice.c`)

- 호출 응답 TTS 문구: `"네, 말씀하세요!"` → **`"네, 주인님!"`**, 큰 눈 아래 안내 문구도 `네, 주인님! 말씀하세요`.
- 캐시 파일 이름을 `wake_reply.wav` → **`wake_reply_master.wav`**로 바꿨습니다. SD카드/SPIFFS에 예전 문구 캐시가 남아 있어도 다시 쓰지 않고, 부팅 뒤 새 문구를 TTS로 한 번 받아 새 이름으로 저장합니다.

### 4. AXP2101 충전 전류 상향 (`main/power.c`)

AXP2101 데이터시트 V1.4 8.2절 레지스터 정의를 확인해 `power_init()`에서 적용하고, 부팅 로그에 전/후 값을 남깁니다.

| 레지스터 | 의미 | 비트 정의 | 적용 값 |
|---|---|---|---|
| `REG 0x16` | Input current limit | `[2:0]`: 000=100mA · 001=500mA(POR 기본) · 010=900mA · **011=1000mA** · 100=1500mA · 101=2000mA (`[7:3]` reserved RO) | `011b` (500 → **1000mA**) |
| `REG 0x62` | ICC charger constant current | `[4:0]`: N≤8면 25×N mA, N>8이면 200+100×(N−8) mA — 01011=500 · 01100=600 · 01101=700 · **01110=800mA** (`[7:5]` reserved RO) | `01110b` (**800mA**, 3.7V 1000mAh 배터리 0.8C) |
| `REG 0x18` | Charger/fuel gauge/watchdog on/off | bit3 gauge_en(1) · bit2 btn_chg_en(0) · **bit1 chg_en** · bit0 watchdog_en(0) | bit1 `chg_en=1` 확인(꺼져 있으면 켬) |

- 입력 한도는 PC USB 2.0 포트에서도 무리하지 않는 1000mA로 잡았습니다(1500mA를 원하면 `IN_LIM_1000MA`를 `0x04`로).

### 5. KITT 스캐너 좌우로 더 넓게 (`main/deskclock.c`)

- 사용자 요청 *“키트 불빛을 좌우로 좀더 가게”* 반영 — `y 80~89` 위치와 높이는 그대로 두고, 막대를 `x 115~364`(250px, 8칸) → **`x 33~447`(414px, 14칸, LED 24×8px·간격 6px)**으로 넓혔습니다(좌우 여백 33px).
- 머리 속도도 넓어진 폭에 맞춰 소폭 올려(110 · 활발 220 Q8/틱) 평소 약 **2.4초 1왕복**, 활발 모드 약 **1.2초 1왕복**입니다. 전송량은 480px 전체 폭 밴드 그대로(480×12×2 ≈ 11.5KB/프레임).

### 6. 고니봇 → 피클 직접 명령 (`main/audio.c/.h`, `main/voice.c`, `main/status_client.c/.h`, `main/web_server.c`, `main/web/index.html`)

- **판별**: `"아리야"` 호출 뒤 말한 내용을 `gpt-4o-mini`에 보낼 때, 알람·리마인더·타이머, 세금계산서·납품·발주·매입·매출 기록/조회, 메일 확인/발송, 구글 시트·문서 작업, 일정 등록, 전화·문자처럼 **기기·계정에서 실제로 무언가를 실행해야 하는 명령**이면 답 대신 정확히 **`[PICKLE]`** 한 단어로 답하도록 시스템 프롬프트에 넣었습니다. 마진·원가 계산 등 바로 답할 수 있는 질문은 기존처럼 1~2문장으로 답합니다.
- **전송**: `audio_ntfy_send()` — `https://ntfy.sh/<ntfy_topic>`으로 `{"source":"gonibot","text":"<원문>","ts":<epoch>}`를 HTTPS POST(`Content-Type: text/plain` — 이 JSON 문자열이 ntfy 메시지의 `message`로 그대로 실림). 성공하면 TTS로 **“피클에 전달했어요!”**, 토픽이 없으면 “피클 연결이 아직 설정되지 않았어요”, 실패하면 “피클 전달에 실패했어요”로 안내합니다.
- **토픽 숨김**: 토픽 문자열은 공개 저장소에 하드코딩하지 않습니다. 보드가 5분마다 읽는 비공개 Gist `gonibot-status.json`의 **`"ntfy_topic"` 필드**에서 읽고(`status_client.c`), 웹 [마감·납품 알림] 카드에서 넣은 **NVS `ntfy_topic` 값이 있으면 그걸 우선** 씁니다(`POST /api/ntfy_topic`, 빈 값이면 오버라이드 삭제). 허용 형식: 영문·숫자·`-`·`_` 1~64자(또는 `https://ntfy.sh/<토픽>` 전체 주소).
- 웹 `/api/status`에 `ntfy_topic`·`ntfy_source`(nvs/gist)·`ntfy_gist_topic`, `/api/info`에 `ntfy_topic_set` 추가.

### 변경 파일
`VERSION`, `main/app_config.h`, `main/power.c`, `main/deskclock.c`, `main/alerts.c/.h`, `main/ui.c`, `main/closing.c`, `main/status_client.c/.h`, `main/audio.c/.h`, `main/voice.c`, `main/web_server.c`, `main/web/index.html`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(20개 C 파일 + CMake 소스 목록).
- 토픽 설정은 배포 후 비공개 Gist `gonibot-status.json`에 `"ntfy_topic": "<비밀 토픽>"`을 넣거나, 보드 웹의 [피클 전달 토픽] 칸에서 저장하면 됩니다.
- **실물 확인 필요**: 배지를 눌러 마감 체크·알림 상세로 직행, 시계 터치해도 눈 화면 안 바뀜, “아리야” 호출 시 “네, 주인님!”, 충전 속도·부팅 로그(AXP2101 충전 설정), KITT 좌우 끝 이동, 피클 명령 전달.

---

## 고니봇 v0.5.0 — SD카드 저장 · 즉석 음성 비서 · 퇴근 전 마감 체크 · USB 설치 NVS 보존

사용자가 고른 1호기 기능 중 남은 4가지를 넣은 버전입니다. v0.4.16의 호출어 `"아리야/아리아"`, v0.4.15의 무한 재부팅 긴급 수정·브리핑 자동 낭독 끄기(`BRIEF_AUTOPLAY 0`), v0.4.13의 브리핑 끊김 제거·소프트 게인 ×2.4·초대형 시계(184px)·자동 회전은 그대로입니다.

### 1. USB 웹 플래셔 — 다시 구워도 Wi-Fi·OpenAI 키(NVS) 보존 (`tools/make_manifest.py`, `docs/index.html`)

- **원인**: 기존 `manifest.json`은 `gonibot-merged.bin` 한 덩어리(offset 0)를 0x0~앱 끝까지 써서, 그 안에 0xFF로 채워진 **nvs 파티션(0x9000~0xEFFF)** 까지 덮어썼습니다. 그래서 USB 설치 때마다 Wi-Fi 3슬롯·OpenAI 키·호출어 설정이 지워졌습니다.
- **수정**: manifest를 **파티션별 4개 parts**로 나눴습니다 — `bootloader` `0x0`, `partition-table` `0x8000`, `ota_data` `0xF000`, `gonibot-app` `0x20000`. nvs(0x9000)·phy_init(0x11000)·storage(0xE20000~)는 쓰지 않습니다.
- **워크플로 변경 없이 해결**: GitHub 토큰 권한상 `.github/workflows/*`는 고치지 않고, 워크플로가 부르는 `tools/make_manifest.py`가 `build/`의 `bootloader.bin`·`partition-table.bin`·`ota_data_initial.bin`·`gonibot.bin`을 manifest 옆 `firmware/` 폴더로 직접 복사해 4개 parts를 가리키게 했습니다.
- **중요**: esp-web-tools v10은 `new_install_prompt_erase: true`일 때 "Erase device" 체크박스(기본 꺼짐)를 묻고, 꺼 둔 채 Next를 누르면 전체 칩 소거 없이 parts만 씁니다. false로 바꾸면 묻지 않고 전체 소거해 NVS가 사라지므로 반드시 true로 둡니다. 설치 페이지 안내도 “Erase device는 체크하지 말고 Next”로 바꿨습니다.

### 2. SD카드 마운트 및 저장소 연결 (`main/memo_store.c`, `main/app_config.h`, `sdkconfig.defaults`)

- Waveshare BSP 2.0.2의 `bsp_sdcard_mount()`(SDMMC 1bit, CLK GPIO2 · CMD GPIO1 · D0 GPIO3)로 **FAT32 SD카드를 `/sdcard`에 먼저 마운트**합니다. 없거나 마운트 실패면 기존 SPIFFS(`/storage`)로 폴백합니다.
- 음성메모 `memo_NNNN.wav/.txt`와 호출 응답 캐시 `wake_reply.wav`를 SD카드 우선으로 저장합니다. SD카드에서는 **최근 20건** 보관(SPIFFS는 기존 3건·여유 256KB·ENOSPC 재시도 그대로).
- `sdkconfig.defaults`에 `CONFIG_FATFS_LFN_HEAP=y` 추가 — 기본값(`FATFS_LFN_NONE`)이면 `memo_0001.wav`·`wake_reply.wav` 같은 8.3 초과 이름이 저장되지 않습니다.
- 웹 상태창에 **저장소** 줄과 음성 카드 [메모 저장소]에 SD카드 인식 여부·여유/전체 용량(예: `SD카드 /sdcard · 0건 · 여유 29.4GB`)을 표시합니다. `/api/info`·`/api/voice/status`·`/api/memos`에 `storage`(`sdcard`/`spiffs`/`none`)·`memo_on_sd`·`memo_total_kb` 추가.

### 3. 보드 내 즉석 음성 비서 — gpt-4o-mini 답변 + TTS로 바로 듣기 (`main/audio.c`, `main/voice.c`, `main/ui.c`)

- `"아리야"`로 깨워 말한 질문을 Whisper STT로 받아 **OpenAI Chat(`gpt-4o-mini`)** 에 보내 1~2문장 답을 받고, 기존 `audio_tts_speak()`(`/v1/audio/speech`, tts-1/alloy — 브리핑과 같은 목소리)로 스피커에 바로 읽어 줍니다.
- 시스템 프롬프트에 정육 원가·마진 규칙을 넣었습니다: **1근=600g**, 원가 → 판매가 → 단위당 남는 금액 → **판매가 기준 마진율((판매가−원가)÷판매가)** → 원가 대비 수익률, 마지막에 `"즉, ○○ 팔면 △△원 남고, 판매가 기준 마진율은 약 □%"` 요약, 손질 로스·기타 비용 제외 여부 명시.
- 화면(큰 눈 모드) 위쪽에 **들은 말**(작은 회색 줄), 아래쪽에 **답변 요약**(노란 큰 글씨, 최대 3줄·60자, 넘치면 `...`)을 띄우고, 답을 다 읽으면 6초 뒤 시계로 돌아갑니다. 말하는 동안에도 `"생각 중"`→답 표시가 유지됩니다.
- Whisper 프롬프트 메아리 필터(v0.4.8)를 완화 — `"삼겹살 목살 갈비 마진 계산해줘"`처럼 정육 용어가 2개 이상 들어간 진짜 질문이 막히지 않게, 힌트 문장의 절반 이상(5개)이 겹치거나 `알람→계산서→납품`이 순서대로 나올 때만 메아리로 봅니다.
- 녹음은 기존처럼 메모로도 저장합니다. 웹 음성 카드에 [최근 답변] 줄 추가(`last_answer`).
- 새 설정: `OAI_CHAT_URL`, `OAI_CHAT_MODEL "gpt-4o-mini"`, `OAI_CHAT_MAX_TOKENS 240`. 요청/응답 버퍼(각 4KB)는 PSRAM 힙.

### 4. 퇴근 전 마감 체크 화면 (`main/closing.c/.h`, `main/ui.c`)

- 시계 화면 오른쪽 아래 **[마감 체크]** 버튼(기존 [녹음] 버튼 아래, x 390~462 · y 394~430) 또는 웹 화면 모드의 **📋 마감 체크**(`POST /api/mode?m=check`)로 엽니다.
- Gist `gonibot-status.json`의 `sales_missing` 날짜 범위(`제일 12/16~17`, `곤이네 12/13~17` 등)를 읽어 **제일축산·곤이네 오늘 마감 미입력 여부**를 판정하고, `deliveries`에서 **오늘 납품 건수·중량**(예: `오늘 10건 · 89.0kg`)을 합계합니다.
- 카드 3개를 누를 때마다 체크/해제되는 **터치 체크**(제일축산 마감 입력 · 곤이네 마감 입력 · 오늘 납품 확인). 상태는 NVS `chk_date`(YYYYMMDD)·`chk_bits`에 날짜와 함께 저장해 같은 날 재부팅해도 유지되고, **날이 바뀌면 자동 초기화**됩니다. 3개 모두 체크하면 `모두 확인 완료 — 퇴근하세요!`.
- 항목 바깥을 누르거나 10초 무터치면 시계로 돌아갑니다.

### 5. 충전 표시 (`main/ui.c`, `main/main.c`, `main/web_server.c`)

- 사용자 요청 "충전 꽂히면 뭔가 표시를 해야겠어" 반영 — `power_read()`의 AXP2101 `charging`/`vbus`를 `ui_set_battery(percent, charging, vbus)`로 넘겨 시계 화면 오른쪽 위 배터리 표시를 바꿉니다.
- **충전 중**: `LV_SYMBOL_CHARGE`(번개, FontAwesome 0xF0E7) + 잔량을 **초록색**으로 — 예: `⚡ 8%`.
- **케이블만 꽂힘(충전 중 아님)**: `LV_SYMBOL_USB`(0xF287) + 잔량을 **하늘색**으로.
- 배터리 사용 중에는 기존처럼 잔량별 색(15% 이하 빨강 · 35% 이하 주황 · 그 외 밝은 회색).
- 글리프 확인: 배터리 라벨 폰트는 LVGL 기본 `lv_font_montserrat_16`이고, `lv_font_montserrat_16.c`의 `unicode_list_1`에 61671(0xF0E7 충전 번개)·62087(0xF287 USB)이 들어 있음을 확인했습니다(한글 폰트가 아닌 Montserrat라 깨지지 않음).
- 웹 `/api/info`에 `vbus` 추가, 웹 상태창 배터리 줄에 `⚡충전 중` / `🔌 USB 연결 (충전 중 아님)` 표시.

### 변경 파일
`VERSION`, `sdkconfig.defaults`, `main/app_config.h`, `main/memo_store.c/.h`, `main/audio.c/.h`, `main/voice.c/.h`, `main/ui.c/.h`, `main/closing.c/.h`(신규), `main/web_server.c`, `main/web/index.html`, `main/CMakeLists.txt`, `tools/make_manifest.py`, `docs/index.html`, `README.md`, `ARCHITECTURE.md`, `RELEASE_NOTES.md`.

### 확인
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(20개 C 파일 + CMake 소스 목록).
- `tools/make_manifest.py` 로컬 모의 빌드 시험: parts 4개(0x0/0x8000/0xF000/0x20000), `new_install_prompt_erase: true`, NVS 오프셋 0x9000 제외 확인.
- GitHub Actions 빌드·Release·Pages `0.5.0` 배포 확인(아래 보고 참조).
- **실물 확인 필요**: SD카드 꽂았을 때 웹 저장소 줄이 `SD카드 인식됨`으로 뜨는지, `"아리야"` 질문 뒤 답변 음성·화면 표시, [마감 체크] 화면 터치 체크.

---

## 고니봇 v0.4.16 — 호출어를 "아리야 / 아리아"로 변경

사용자가 호출어를 **"아리"("아리야" / "아리아")** 로 골랐습니다(*"호출어 뭐 없을까 자비스 너무 촌스러워"*).
v0.4.10~v0.4.15의 `"자비스"` 계열 판정은 모두 빼고, `"아리야"`·`"아리아"`와 Whisper가 바꿔 적기 쉬운 변형만 남겼습니다.

### 1. 호출어 판정 (`main/voice.c` `contains_wake_word()`)

- 공백·문장부호를 지우고 소문자로 맞춘 뒤 부분 일치 — `"아리야!"`·`"아리 야"`·`"아리야."`·`"아리야, 오늘 마감 매출"` 모두 잡힙니다.
- **인정 표기(10개)**:
  - 한국어: `아리야` · `아리아` · `알이야` · `알리아` · `알리야` · `하리야` · `하리아`
    (받침 ㄹ 이동 — 알이야/알리아/알리야, ㅇ→ㅎ 혼동 — 하리야/하리아)
  - 영어: `ariya` · `aria` · `arya`
- **제외한 표기** — 2음절과 일상어 혼동:
  - `아리` · `리야` (두 음절 — "아리 3천원" 같은 보통 말에 걸림)
  - `아니야` · `아니` · `아이야` · `아기야` · `아가야` (부정·아이 호칭 등 일상어와 겹침)
  - `마리아`·`말이야`·`서비스`처럼 위 조각을 포함하지 않는 일반 단어는 걸리지 않습니다.
- **호출 응답은 그대로**: `"네, 말씀하세요!"` 캐시 음성(`/storage/wake_reply.wav`)과 큰 눈 `"네, 듣고 있어요"` → 딩동 순서는 바뀌지 않았습니다(호출어가 바뀌어도 캐시를 다시 받을 필요 없음).

### 2. 안내 문구·로그·힌트 (`main/web/index.html`, `main/web_server.c`, `main/voice.c`, `main/app_config.h`)

- 웹 음성 카드: 제목 `음성메모 · "아리야" 호출어`, 버튼 `상시 호출어 "아리야": ON/OFF`, 켤 때 안내 `"아리야"라고 말해 보세요.`
- 설명문의 인정 문구 목록: `"아리야"·"아리아"·"알리야"·"하리야"·"Aria"`
- 시리얼 로그: `상시 호출어(아리야) ON/OFF`
- 본 명령 녹음 힌트(`STT_PROMPT_KO`) 맨 뒤: `자비스` → `아리야` (호출어 감시 STT는 v0.4.9대로 `prompt=NULL` 유지)
- 버전 `VERSION` / `FW_VERSION` 0.4.16.

### 확인

- 호출어 판정 로컬 시험(`scratch/gonibot-check/wake_word_test.py`, `voice.c`의 실제 함수 추출): 인정 **25개** + 비인정 **25개** + NULL 1개 모두 통과.
  - 인정: `아리야`, `아리야!`, `아리야야`, `아리야, 오늘 마감 매출`, `아리야.`, `아리 야`, `아리아`, `아리아!`, `아리아, 오늘 마감 매출`, `아리 아`, `아리아?`, `알이야`, `알이야!`, `알리아`, `알리야`, `알리야!`, `하리야`, `하리야!`, `하리아`, `Ariya`, `ariya!`, `Aria`, `aria!`, `Arya`, `아리야가 알려줬어`
  - 비인정: `아리`, `아리 3천원`, `아리 좀 줘`, `리야`, `아니`, `아니야`, `아니야!`, `아니요`, `아이`, `아이야`, `아기야`, `아가야`, `말이야`, `마리아`, `자비스`, `차비스!`, `고니야`, `고니`, `곤이`, `서비스`, `비스`, `오늘 마감 매출`, `삼겹살 1근 얼마`, ``, `사비`
- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(19개 C 파일 + CMake 소스 목록).
- 실물 확인 필요: `"아리야"` / `"아리아"`로 불러 큰 눈 + `"네, 말씀하세요!"` 뒤 명령이 녹음되는지, 가게 소음에서 오탐이 없는지.

### 변경 파일

`VERSION`, `main/voice.c`, `main/app_config.h`, `main/web/index.html`, `main/web_server.c`, `main/main.c`, `main/ui.c`, `main/voice.h`, `main/deskclock.c`, `main/audio.h`,
`RELEASE_NOTES.md`, `README.md`, `ARCHITECTURE.md`, `docs/index.html`.

---

## 고니봇 v0.4.15 — 🚑 긴급 수정: Wi-Fi가 붙자마자 무한 재부팅(스택 오버플로) 해결

**v0.4.13 / v0.4.14를 올린 보드가 부팅 → 시계 표시 → Wi-Fi 연결(`http://172.30.1.94` 표시) → 화면 꺼짐 → 재부팅을 끝없이 반복**하던 문제를 고쳤습니다.
사용자 제보: *"무한 반복중"* (2026-12-18 10:07 영상 — 상단 `v0.4.13`, IP가 뜬 2~3초 뒤 검은 화면 → 다시 부팅).

### 원인

- v0.4.13에서 `status_snapshot_t.briefing_text`를 **512 → 1024바이트**로 늘리면서 이 구조체가 **1,320 → 1,832바이트(약 1.8KB)** 가 되었습니다.
- 그 구조체를 `fetch_once()`의 **지역변수**로 스택에 두고 있었고(`status_client.c:353`), 같은 함수에 본문 버퍼 `char body[3072]`도 있었습니다.
  → `status` 태스크(스택 8KB, PSRAM)의 **프레임이 5,672바이트**(`-fstack-usage` 측정)로 커져, Gist HTTPS 요청의 **TLS 핸드셰이크가 남은 스택을 넘어** 패닉 재부팅.
- Wi-Fi가 붙고 **1.5초 뒤** 폴링 요청이 시작되므로, 부팅할 때마다 **같은 자리에서** 반복되었습니다. (v0.4.11의 1.3KB 시절에는 8KB로 아슬아슬하게 버티던 여유가 512바이트 늘어나며 넘어졌습니다.)

### 수정

1. **`main/status_client.c` — 요청 버퍼를 스택에서 PSRAM 힙으로**
   - `status_snapshot_t`(1.8KB)와 `char body[3072]`를 `status_fetch_buf_t`(약 4.9KB)로 묶어 **부팅 후 첫 요청 때 PSRAM에 한 번만 할당**하고 계속 재사용합니다(`heap_caps_calloc(MALLOC_CAP_SPIRAM)`, PSRAM이 막히면 내부 RAM으로 폴백).
   - `fetch_once()`는 그 포인터만 쓰므로 **`status_task` 프레임 5,672 → 792바이트**(약 4.9KB 절감).
   - `fetch_once()`는 `status_task` 한 곳에서만 불립니다(웹 [상태 새로고침]은 태스크를 깨우기만 함) — 버퍼 하나를 공유해도 안전합니다.
2. **`main/status_client.c` — 태스크 스택 8KB → 12KB** (PSRAM, 실패 시 내부 RAM 폴백 유지)
   - 큰 버퍼를 걷어낸 뒤에도 TLS 핸드셰이크가 쓸 스택을 넉넉히 남깁니다.
3. **`main/web_server.c` — `status_to_json()`의 `status_snapshot_t`도 힙으로**
   - httpd 태스크 스택(8KB)에 1.8KB를 올리던 것을 `heap_caps_calloc`(PSRAM → 내부 RAM 폴백) + `heap_caps_free`로 바꿨습니다. 할당 실패 시 `status` 없이 나머지 진단 값만 돌려줍니다.
4. **전수 점검** — `status_snapshot_t`를 스택에 올리는 곳은 이제 없습니다:
   `main.c`(LVGL 타이머, static), `voice.c`(브리핑, static), `status_client.c`(정적 `s_snap` + PSRAM 버퍼), `web_server.c`(힙), 나머지(`ui.c`·`alerts.c`·`status_client_get`)는 포인터 전달.
5. **브리핑 자동 낭독 끄기 (사용자 요청)** — *"자동으로읽지마 잠깨니까"*. 이제 새 브리핑이 도착해도 **스스로 소리 내지 않고**, 해시만 기록한 뒤 웹 **[브리핑 듣기]** 로 들을 때 읽습니다(`BRIEF_AUTOPLAY 0`).

### 확인

- `scratch/gonibot-check/check.sh` 문법/타입 검증 통과(19개 C 파일 + CMake 소스 목록).
- `-fstack-usage` 측정: `status_task` **5,672 → 792바이트**, `status_to_json()` **약 1.9KB → 0바이트**(힙).
- 실물 확인 필요: 부팅 후 IP가 떠도 재부팅하지 않고 시계가 유지되는지, 5분 폴링·[상태 새로고침]이 그대로인지.

### 변경 파일

`VERSION`, `main/app_config.h`, `main/status_client.c`, `main/web_server.c`, `main/main.c`,
`RELEASE_NOTES.md`, `README.md`, `ARCHITECTURE.md`, `docs/index.html`.

---

## 고니봇 v0.4.14 — 전격 Z작전 키트(KITT) 빨간 스캐너 불빛

탁상시계 화면의 빈 띠(알림 배지 아래 · 초대형 시계 위)에 **전격 Z작전 키트(KITT) 빨간 스캐너 불빛**을 넣었습니다.
사용자 요청: *"시계 위쪽에 약간 공간 있으면 옛날에 히트 영화 보면 히트차에서 그 불빛이 좌우로 이렇게 왔다 갔다 하잖아. 그거 해 줄 수 있어?"*

### 1. KITT 스캐너 불빛 (`main/deskclock.c`, `main/deskclock.h`)

- **위치**: 배지(`y 38~74`) 아래 · 초대형 시계 잉크(`y 103~244`) 위의 빈 띠 **`y 80~89`** (배지와 6px, 시계와 14px 여백).
  가운데 정렬 **`x 115~364` (폭 250px)** — 어느 배지가 떠도, 배지가 없을 때도 같은 자리라 시계·배지와 겹치지 않습니다.
- **모양**: 어두운 붉은 바탕 막대(`#220404`, 250×10, 둥근 모서리 r=5) 위에 **둥근 LED 8칸**(각 26×8px, 간격 6px, r=4).
- **애니메이션**: 밝은 머리(`#FF6666` 코어 → `#FF1E1E`)가 **왼쪽 ↔ 오른쪽으로 왕복(약 1.6초에 1왕복, 25fps·40ms 타이머)**하며,
  지나간 자리(진행 반대쪽) **2.6칸에 걸쳐 점점 어두워지는 빨간 꼬리**를 남깁니다(꼬리는 `(1−x)²` 곡선).
  위치는 Q8 고정소수점(1칸=256)으로 굴려 끝에서 부드럽게 되돌아옵니다.
- **화면 부하**: `screen_rot.c`의 `LV_EVENT_INVALIDATE_AREA` 480px 전체 폭 밴드 규칙을 그대로 타므로, 띠 높이를 10px로 얇게 유지해
  갱신 밴드를 **480×12×2 ≈ 11.5KB/프레임**으로 묶었습니다. 바뀐 칸 색만 바꾸고 그 막대 영역만 무효화합니다.
- **시계 화면 전용**: 막대는 시계 화면 레이어(`s_clock`) 안에만 있어 **큰 눈·알림 상세 화면에서는 보이지 않고**, 숨어 있는 동안은 타이머도 그리기를 건너뜁니다.

### 2. 브리핑·음성 처리 중엔 더 밝고 경쾌하게 (`main/voice.c/.h`, `main/main.c`)

- `voice_is_active()`(가벼운 상태 읽기 — SPIFFS 조회 없음)를 1초 상태 타이머에서 `deskclock_set_lively()`로 넘겨,
  **아침 브리핑 낭독·음성 녹음·변환 중이면** 스캐너가 **약 0.8초에 1왕복**(2배 빠름)으로 움직이고 **100% 밝기·꼬리 3.2칸**으로 살아납니다.
  평소 시계 화면에서는 **88% 밝기·1.6초 1왕복**으로 차분하게 돕니다.

### 변경 파일

`VERSION`, `main/app_config.h`, `main/deskclock.c`, `main/deskclock.h`, `main/voice.c`, `main/voice.h`, `main/main.c`,
`RELEASE_NOTES.md`, `README.md`, `ARCHITECTURE.md`, `docs/index.html`.

---

## 고니봇 v0.4.13 — 브리핑 끊김 제거 · 스피커 소리 2배 · 메모 ENOSPC 해결 · 상태 즉시 새로고침

실사용 피드백으로 확정한 네 가지를 고쳤습니다.

- **"브리핑 소리 더키워주고 목소리가 좀 끊기네"** → ① 받아서 재생(끊김 제거) + ② 스피커 소프트 게인 최대 ×2.4
- **`메모 파일 쓰기 실패 (0/118444바이트, errno 28)`** (3건 · 남은 906KB) → ③ 보관 3건·여유 256KB + ENOSPC 시 오래된 메모 정리 후 재시도
- Gist에 브리핑을 올린 직후 **`브리핑이 없습니다`** → ④ 웹 `소리 · 아침 브리핑` 카드에 **[상태 새로고침]** + Gist CDN 캐시 우회

### 1. 브리핑 목소리 끊김 제거 (`main/audio.c`, `main/app_config.h`)

- **원인**: `audio_tts_speak()`가 OpenAI TTS HTTP 응답을 `wav_stream_play()`로 **실시간 스트리밍 재생**해서,
  Wi-Fi가 잠깐 출렁이면 I2S 버퍼가 비어 뚝뚝 끊겼습니다.
- **수정**: `audio_tts_speak()`도 **WAV 전체를 PSRAM 버퍼(`AUDIO_WAV_BUF_MAX` = 2.5MB)에 먼저 받은 뒤**
  `audio_play_wav_memory()`로 메모리에서 한 번에 매끄럽게 재생하고 버퍼를 해제합니다.
  2.5MB는 24kHz·16bit·mono 기준 **약 52초**라 30~40초 브리핑(≈1.8MB)이 넉넉히 들어갑니다(PSRAM 여유 7MB 이상).
- `briefing_audio_url`로 받는 **`audio_play_wav_url()`도 같은 방식(통짜 다운로드 → 메모리 재생)**으로 바꿨습니다.
- 재생 전에 다 받으므로 **소리가 나기 시작하기까지 1~2초 더 걸리는 대신 재생 중 끊김은 없습니다.**
  버퍼 상한에 닿으면 로그로 경고하고 받은 데까지 재생합니다.

### 2. 스피커 볼륨·출력 2배 이상 (`main/audio.c`, `main/app_config.h`)

- **원인 확인**: `esp_codec_dev`의 기본 볼륨 곡선은 0~100% = **-50~0dB**로 매핑됩니다.
  BSP 하드웨어 게인 보정(`hw_gain` = 20·log10(3.3/5.0) = **-3.6dB**)이 더해져 볼륨 100%에서도
  ES8311 DAC 레지스터(`0x32`)는 **+3.6dB(0xC6)**에 머뭅니다(레지스터 상한 +32dB, `0xFF`).
  PA(GPIO46)는 on/off만 있고 가변 게인은 없습니다. 즉 볼륨 100%가 이미 코덱 기본 곡선의 최대지만 여유는 있었습니다.
- **수정**: 재생 PCM 경로 두 곳(`wav_stream_play()`, `play_tone()`)에 **소프트웨어 디지털 게인**을 넣었습니다.
  - Q8 고정소수점 `256 + (AUDIO_SOFT_GAIN_MAX_Q8−256)×vol/100` — **볼륨 100%에서 ×2.4**(`614`), 기본 70%에서 ×1.98.
  - 샘플마다 int32로 곱한 뒤 풀스케일의 **75%(24576)를 넘는 부분은 기울기를 1/4로 누르고**(소프트 니)
    마지막에 **-32768..32767로 클램프**해 하드 클리핑으로 찢어지는 소리를 줄였습니다.
  - 적용 대상: **브리핑 TTS·URL 브리핑·메모 재생·호출 응답("네, 말씀하세요!")·딩동·비프** 전부.
  - 같은 100%에서 이전보다 **+7.6dB(진폭 ×2.4)** 커집니다. 그래도 너무 크면 웹 볼륨 슬라이더를 낮추면 게인도 같이 줄어듭니다.

### 3. `메모 파일 쓰기 실패 (0/118444바이트, errno 28)` 해결 (`main/memo_store.c`, `main/app_config.h`)

- **원인**: SPIFFS 파티션(1.875MB)에 메모 3건 + `wake_reply.wav`가 있는 상태에서 `esp_spiffs_info`상 남은 바이트가
  있어도 SPIFFS 페이지/GC 여유가 부족하면 `fwrite`가 **ENOSPC(28)**로 실패했습니다.
- **수정**:
  - 최대 보관 **`MEMO_MAX_FILES` 4 → 3건**, 저장 전 여유분 **`MEMO_SPACE_HEADROOM` 8KB → 256KB**
    (저장 전 `남은 공간 < 파일 크기 + 256KB`면 오래된 메모를 더 지웁니다).
  - **`fopen`/`fwrite`/`fclose` 실패 시**: errno를 바로 잡아 기록하고 → 실패한 반쪽 파일을 `remove()` →
    오래된 메모를 1~2건 지우고 → **최대 2회 다시 시도**(총 3번)합니다. 실패할 때마다 로그에 시도 횟수·바이트·errno를 남깁니다.
  - `wake_reply.wav`는 메모 정리 대상(`memo_NNNN.wav`)이 아니라 그대로 유지됩니다.

### 4. 웹 `상태 새로고침` 버튼 + Gist CDN 캐시 우회 (`main/status_client.c/.h`, `main/web_server.c`, `main/web/index.html`)

- `소리 · 아침 브리핑` 카드에 **[상태 새로고침]** 버튼을 추가했습니다. 누르면 `POST /api/status/refresh` →
  `status_client_refresh_now()`로 폴링 태스크를 즉시 깨우고, **1.2초 뒤 화면을 갱신**한 뒤 결과가 들어올 때까지 최대 12초 더 지켜봅니다.
  (알림 카드의 [지금 새로고침]도 같은 함수를 쓰도록 정리)
- `status_client.c`의 Gist 요청:
  - 요청 URL은 기본 주소 그대로 두고 **요청 시에만 `?t=<epoch>`**을 붙입니다(기존 쿼리가 있으면 `&t=`).
  - `time()`이 아직 안 맞았거나 같은 초에 연속 요청돼도 **매번 커지게** 보정해 CDN 캐시 키가 반드시 달라집니다.
  - **`Cache-Control: no-cache`, `Pragma: no-cache`** 헤더도 함께 보냅니다.
- **덤으로 고친 것**: `briefing_text` 버퍼 **512 → 1024바이트**(오늘 Gist 브리핑이 578바이트라 문장 끝이 잘리고 있었음),
  TTS 요청 JSON 버퍼 `TTS_BODY_MAX` **1800 → 2200바이트**, `do_briefing()`의 스냅샷을 static으로 옮겨 voice 태스크 스택 절약.

### 변경 파일

`VERSION`, `main/app_config.h`, `main/audio.c`, `main/audio.h`, `main/memo_store.c`, `main/status_client.c`, `main/status_client.h`,
`main/voice.c`, `main/web_server.c`, `main/web/index.html`, `RELEASE_NOTES.md`, `README.md`, `ARCHITECTURE.md`, `docs/index.html`.

### 업데이트 방법

- v0.4.0~v0.4.12 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·OpenAI 키·호출어 ON 상태 유지, 파티션 테이블 무변경)
- 업데이트 후 확인: ① 웹 `소리 · 아침 브리핑`에서 **[상태 새로고침]** → `브리핑 글` 갱신 확인
  ② **[브리핑 듣기]** → 처음 1~2초 준비 뒤 끊김 없이 크게 재생되는지
  ③ 음성메모 저장 → `음성메모 · "자비스" 호출어` 카드의 `메모 저장소`가 `3건` 이하로 유지되고 저장 실패가 없는지.

## 고니봇 v0.4.12 — 시계 화면 작은 눈 제거 + 초대형 시계(184px)

요청: **"시계 화면에서 눈 빼고 시계 더 크게 해줄수있어? 침대에서 안보여"**

작은 눈이 차지하던 자리를 시계에 내주고, 시계 숫자를 **140px → 184px**로 키웠습니다.
`23:59` 폭이 **458px**이라 480px 화면에서 좌우 **11px**만 남기고 꽉 찹니다.

### 1. 시계 화면에서 작은 눈 제거 (`main/ui.c`)

- `ui_init()`에서 `eye_mini_init(s_clock)` 호출을 뺐습니다. 상태줄 아래 **y 88~152**를 차지하던
  64×64 작은 눈(스프라이트 2개)이 시계 화면에서 사라집니다.
- **깨어나는 동작은 그대로**입니다 — 시계 화면을 터치하거나 **"자비스"**로 부르면 예전처럼
  `SCREEN_FACE` 큰 눈(232×216 스프라이트 2개, 화면 가득)으로 바뀌고, 10초 동안 터치가 없으면
  시계로 돌아옵니다. 배지를 누르면 알림 상세도 그대로입니다.
- 작은 눈 코드(`eye.c`의 `G_MINI`, `eye_mini_init`)는 남겨 두었습니다. 다시 쓰려면 `ui_init()`에서
  한 줄만 부르면 됩니다. 지금은 초기화하지 않으므로 PSRAM **32KB**(64×64×4 ×2 ×2)와 매 프레임
  스프라이트 렌더링도 함께 줄었습니다.

### 2. 시계 140px → 184px (`main/fonts/gonibot_font_clock184.c`)

- `tools/gen_font.py`(겸 `tools/gen_fonts.sh`)로 Noto Sans CJK KR을 **184px**로 새로 구웠습니다.
  숫자 `0~9` + `:` + `-` + 공백 **13자**, 글리프 비트맵 **75,115 bytes**(4bpp), C 소스 473KB.
  이전 `gonibot_font_clock140.c`는 지웠습니다.
- **폭 실측**(`23:59`, 가장 넓은 조합):

| 폰트 크기 | `23:59` 폭 | 480px 화면 좌우 여백 | 판단 |
| --- | --- | --- | --- |
| 140px (이전) | 350px | 65px | 작음 |
| **184px (적용)** | **458px** | **11px** | **최대치, 채택** |
| 190px | 473px | 3.5px | 여백이 너무 좁아 제외 |
| 196px | 490px | -5px (넘침) | 화면 밖으로 잘림 |

- 글리프 잉크 높이 **142px**, 라벨 위쪽 여백 44~49px(`line_height 221`, `base_line 37`).
- 좌표 변경(`main/deskclock.c`): `Y_CLOCK` **155 → 58**(시계 잉크 y **103~244**),
  `Y_DATE` **316 → 290**(날짜 잉크 y 294~316). 날씨 줄(`Y_WEATHER 361`), 하단 안내줄(`Y_HINT -24`),
  `[녹음]` 버튼(x398, y348)은 그대로입니다. 날씨 줄은 오른쪽 버튼을 피해 왼쪽으로 붙인 v0.4.2 배치 그대로입니다.
- 위에서부터: 상태줄(y 10~30) → 배지 알약(y 38~74) → **초대형 시계(y 103~244)** → 날짜(294~316) →
  날씨(364~385) → 하단 안내·IP(436~456). 배지와 시계 사이 28px, 시계 아래 줄 간격은 약 50px로 고르게 두었습니다.

### 3. 그대로 유지한 것

- **"자비스" 호출어·v0.4.11 적응형 VAD**(`main/voice.c`)는 손대지 않았습니다.
- **화면 전송 규칙**(`main/screen_rot.c`): `LV_EVENT_INVALIDATE_AREA`에서 모든 무효화 영역을
  가로 전체 480px 밴드로 펼치는 규칙, 내부 DMA 48,000B 버퍼, 0/90/180/270° 회전 경로 전부 그대로입니다.
  시계 라벨이 458px로 넓어져도 항상 480px 밴드로 나가므로 1픽셀 깨짐 조건은 바뀌지 않습니다.
- 로컬 문법 검증 `scratch/gonibot-check/check.sh` **통과**.

### 4. 미리보기

- `downloads/gonibot_v0412_preview.png` — 펌웨어의 폰트 C 파일(`gonibot_font_clock184.c` 등)을
  LVGL과 같은 규칙으로 파싱해 480×480으로 그린 화면입니다(작은 눈 없음, 시계 458px).
- `downloads/gonibot_v0412_compare.png` — 세로 배치 3안 비교(채택안이 맨 왼쪽).

## 고니봇 v0.4.11 — "차비스" 인식 추가 + 집·가게 적응형 VAD 감도

실물 캡처(`attachments/2026-12-18/1000019528-...jpg`, 집 방)에서 잡힌 두 가지를 고쳤습니다.
`마이크 RMS 17 (최근 최대 31) · 기준 550`, `들은 말: "차비스!" · 발화 감지 1회 · 호출어 인정 0회`.
분명히 **"자비스!"**라고 불렀는데, ① Whisper가 **`"차비스!"`** 로 적어 호출어 목록에 없었고,
② 조용한 방 말소리가 VAD 문턱 550을 넘지 못해 감시 자체가 거의 돌지 않았습니다.

### 1. "차비스" 계열 인식 추가 (`main/voice.c`, `contains_wake_word()`)

- 한국어 초성 **ㅈ/ㅊ/ㅉ/ㅅ** 혼동 표기를 모두 인정합니다. 기존 `자비스·자비쓰·자비즈·쟈비스`에 더해
  **`차비스`·`차비쓰`·`짜비스`·`사비스`·`샤비스`** 를 넣었습니다. 영문 표기(`jarvis`·`javis`·`jarbis`·`jervis`)는 그대로입니다.
- **`차비`(두 음절)는 넣지 않았습니다** — `차비(車費·교통비)` 같은 보통 말에 걸립니다. `자비`도 그대로 제외입니다(세 음절 이상만 인정).
- 로컬 판정 시험(`${'scratch'}/gonibot-check/wake_word_test.py` — 실제 `voice.c` 함수 본문을 떼어내 호스트에서 컴파일·실행):
  - **인정 23개 통과**: `자비스`, `자비스!`, `자비스야`, `자비스야, 오늘 마감 매출`, `자비스.`, `자 비스`, `자비쓰`, `자비즈`, `쟈비스`,
    **`차비스!`, `차비스`, `차비스, 오늘 마감 매출`, `차비쓰`, `짜비스`, `짜비스!`, `사비스`, `샤비스`**,
    `Jarvis`, `jarvis!`, `Javis`, `jarbis`, `jervis`, `자비스가 알려줬어`
  - **비인정 16개 + NULL 모두 통과**: **`차비`, `차비 3천원`, `차비 좀 줘`**, `자비`, `자비를 베풀다`, `서비스`, `서비스 좋네요`,
    `고니야`, `고니`, `곤이`, `비스`, `자`, `사비`, `오늘 마감 매출`, `삼겹살 1근 얼마`, 빈 문자열

### 2. 집(조용한 방) · 가게(시끄러운 곳) 적응형 VAD (`main/voice.c`)

v0.4.8 가게 오탐의 주원인은 Whisper `prompt` 메아리였고, 그것은 v0.4.9에서 `prompt = NULL`로 이미 막았습니다.
그래서 문턱은 **바탕 소음에 비례해 자동으로 오르내리게** 바꿨습니다. 집에서는 민감하게, 가게에서는 소음이 크면 문턱도 같이 올라갑니다.

| 상수 | v0.4.10 | v0.4.11 | 이유 |
| --- | --- | --- | --- |
| `VOICE_VAD_MIN_RMS` | 550 | **200** | 집 유휴 RMS 17(최대 31)에서 2~3m 말소리가 걸리는 하한 |
| 문턱 계산 | `noise × 2.5` | **`noise × 3 + 40`** (최소 200) | 바탕 소음에 비례해 자동 상승 |
| 바탕 소음 초기값 | 300 | **100** | 감시 시작 직후 문턱 940 → 340, 조용한 방에서 **1.1초** 만에 200까지 내려옴 |
| `VOICE_STT_MIN_PEAK` | 450 | **220** | 호출어 후보 클립 피크가 220 이상이면 Whisper로 보냄 |
| `VOICE_SPEECH_RMS` | 500 | **250** | 명령 녹음 중 "발화 있음" 판정 — 조용한 방 원거리 명령이 무음 취급돼 취소되지 않게 |
| `VOICE_WAKE_LOUD_FRAMES` | 3 (90ms) | **2 (60ms)** | 조용한 방에서 반응을 빠르게 |

- **명령 녹음이 "못 들었어요"로 취소되는 것도 막았습니다** (`capture_pcm()`): 깨어난 뒤 4초 안에 "발화"(250) 판정이 한 번도 없어도,
  그 사이 100ms 피크가 호출어를 잡았던 수준(200)을 넘었으면 작은 말소리로 보고 계속 녹음합니다. 정말 조용할 때만 취소합니다.

- 실제 문턱: **집** = `17×3+40 = 91` → 최소값 **200** / **가게**(바탕 소음 200) = **640**. 별도 설정 없이 장소를 옮기면 몇 초 안에 따라갑니다.
- 지금 적용된 문턱은 웹 음성 카드의 `[마이크] RMS · 최근 최대 · 기준` 줄에 그대로 나옵니다(같은 값이 `/api/voice/status`의 `vad_thresh`).
- **알아 둘 부작용**: 조용한 방에서는 후보가 전보다 많이 잡혀 Whisper 호출이 늘 수 있습니다.
  다만 클립 피크 220 미만은 보내지 않고, 호출어가 아니면 0.8초 쿨다운을 두며, 호출어 감시에는 `prompt`를 보내지 않습니다.
  가게에서는 바탕 소음이 크면 문턱이 함께 올라가 예전처럼 조용해집니다.

### 그대로 유지되는 것

- v0.4.10의 호출어 **"자비스"** → 큰 눈("네, 듣고 있어요") + 딩동 + 캐시된 **"네, 말씀하세요!"** → 4초 명령 대기, 8초 명령 녹음, 결과 2초 표시 후 시계 복귀.
- v0.4.9의 오탐 방지(호출어 감시 STT 힌트 분리), v0.4.8의 메모 저장(SPIFFS 루트)·무음 환각 필터,
  v0.4.7의 자동 회전 기본 ON·축 보정, v0.4.6의 화면 전송 `ESP_ERR_NO_MEM`(257) 해결.
- NVS `hotword` 키 이름·값 그대로 → 업데이트해도 호출어 ON/OFF 상태가 유지됩니다.

### 확인 방법 (업데이트 후)

1. **집 방**에서 2~3m 거리로 **"자비스"** → 웹 음성 카드 `[마이크]`의 `기준`이 **200** 근처인지, `발화 감지`·`호출어 인정`이 올라가는지.
2. `들은 말`에 **"차비스!"** 로 적혀도 깨어나는지(큰 눈 + "네, 말씀하세요!").
3. **가게**에 두고 20~30분 → `기준`이 바탕 소음에 맞춰 **500~700**으로 올라가고, 저절로 녹음이 시작되지 않는지.
4. **"차비 3천원"**·**"자비를 베풀다"**·**"서비스"** 같은 보통 말에는 깨어나지 않는지.

### 업데이트 방법

- v0.4.0~v0.4.10 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·OpenAI 키·호출어 ON 상태 유지, 파티션 테이블 무변경)

## 고니봇 v0.4.10 — 호출어를 "자비스"로 변경

실물에서 **"고니야"**가 잘 안 들린다는 판단으로, 사용자가 호출어를 🤖 **자비스**로 골랐습니다.
이번 버전은 **호출어 이름만 바꾼 버전**입니다 — 깨어나는 절차·소리·메모 저장은 v0.4.9와 같습니다.

### 1. 호출어 판정 목록 (`main/voice.c`, `contains_wake_word()`)

- **한국어**: `자비스` · `자비쓰` · `자비즈` · `쟈비스`
  - 공백·문장부호를 지운 뒤 **부분 일치**로 보므로 `자비스야`·`자비스.`·`자비스가` 모두 잡힙니다.
- **영어(Whisper 표기)**: `jarvis` · `javis` · `jarbis` · `jervis`
- **뺀 것**:
  - `고니`·`곤이`·`코니`·`goni`·`gonnie`·`gonie` — v0.4.9까지의 호출어. 의도에 맞게 정리했습니다.
  - `자비`(두 음절) — `자비(慈悲)`·`"자비를 베풀다"` 같은 보통 말에 걸리므로 넣지 않았습니다. **세 음절 이상만** 인정합니다.
- 로컬 판정 시험 결과: 인정 문구 13개(`자비스`, `자비스야`, `자비스야, 오늘 마감 매출`, `자비스.`, `자 비스`, `자비쓰`, `자비즈`, `쟈비스`, `Jarvis`, `jarvis!`, `Javis`, `jarbis`, `자비스가 알려줬어`)는 모두 잡고,
  비인정 문구 12개(`자비`, `자비를 베풀다`, `서비스`, `고니야`, `고니`, `곤이`, `비스`, `자`, `오늘 마감 매출`, `삼겹살 1근 얼마`, 빈 문자열, NULL)는 모두 걸러냈습니다.

### 2. 웹 제어판·로그 문구 (`main/web/index.html`, `main/web_server.c`, `main/voice.c`)

- 음성 카드 제목: `음성메모 · "고니야" 호출어` → **`음성메모 · "자비스" 호출어`**
- 버튼: `상시 호출어 "고니야": ON/OFF` → **`상시 호출어 "자비스": ON/OFF`**
- 켤 때 안내: `켰습니다. "자비스"라고 말해 보세요.`
- 설명문의 인정 문구 목록: `"자비스"·"자비쓰"·"자비즈"·"Jarvis"`
- 시리얼 로그: `상시 호출어(자비스) ON/OFF`

### 3. Whisper 힌트 (`main/app_config.h`, `STT_PROMPT_KO`)

- **본 명령 녹음** 힌트 맨 뒤에 `자비스`를 덧붙였습니다: `고니봇, 알람, 세금계산서, 납품, 마감, 삼겹살, 목살, 갈비, 정육, 자비스.`
- **호출어 감시 STT는 v0.4.9 그대로 `prompt = NULL`** — 힌트 메아리 오탐을 다시 만들지 않습니다.
- 힌트가 97바이트로 늘어 multipart 머리말은 455바이트(한도 640) — 여유 충분합니다.

### 그대로 유지되는 것

- **"자비스"** → 큰 눈("네, 듣고 있어요") + 딩동 + 캐시된 **"네, 말씀하세요!"** → 4초 명령 대기, 8초 명령 녹음, 결과 2초 표시 후 시계 복귀.
  (대답 문구가 그대로라 `/storage/wake_reply.wav` 캐시도 다시 받을 필요가 없습니다.)
- v0.4.9의 오탐 방지(3프레임·VAD 550·클립 피크 450), 메모 저장(SPIFFS 루트), 자동 회전 기본 ON, 원클릭 OTA.
- NVS `hotword` 키 이름·값 그대로 → 업데이트해도 호출어 ON/OFF 상태가 유지됩니다.

### 확인 방법 (업데이트 후)

1. 2~3m 거리에서 **"자비스"** → 큰 눈 + "네, 말씀하세요!" 뒤에 명령이 녹음·저장되는지.
2. **"자비스, 오늘 마감 매출"**처럼 이어 말해도 명령이 잘리지 않는지(`last_heard`에 무엇으로 들렸는지 확인).
3. **"자비를 베풀다"**·**"서비스"** 같은 보통 말에는 깨어나지 않는지.
4. 웹 음성 카드의 제목·버튼이 `"자비스"`로 표시되고, 켤 때 "자비스"라고 말해 보라는 안내가 나오는지.

### 업데이트 방법

- v0.4.0~v0.4.9 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·OpenAI 키·호출어 ON 상태 유지, 파티션 테이블 무변경)

## 고니봇 v0.4.9 — 호출어 오탐 방지(호출어 감시 STT 힌트 분리 · 소음 문턱 보강)

실물에서 **"왜 가만있다가 녹음을 하지?"** — 아무도 부르지 않았는데 저절로 녹음이 시작되고
`"네, 말씀하세요!"` → `"생각 중"` 화면이 뜨는 일이 있었습니다. v0.4.8에서 넣은 Whisper `prompt` 힌트와
너무 낮은 소음 문턱이 원인이었습니다.

### 1. 호출어 감시 STT와 명령 녹음 STT를 분리 — 힌트는 명령 녹음에만 (`main/audio.c`, `main/audio.h`, `main/voice.c`)

- **원인**: v0.4.8은 호출어 감시(`hotword_monitor_loop`)에서도 `audio_stt_wav()`에 `prompt`를 넣었습니다.
  힌트 첫 단어가 `"고니야"`였기 때문에, 가게 소음이나 작은 잡음이 클립으로 올라가면 Whisper가
  **힌트 첫 단어 `"고니야"`를 메아리처럼 그대로 반환**하는 일이 있었습니다. v0.4.8의 메아리 필터
  (`stt_is_prompt_echo()`)는 매장 용어가 **2개 이상** 겹칠 때만 막아서, `"고니야"` 단독 오탐은 통과시켰습니다.
- **수정**: `audio_stt_wav()`에 `const char *prompt` 인자를 두었습니다.
  - **호출어 감시** → `prompt = NULL`: multipart에 `prompt` 필드를 **아예 넣지 않습니다**(머리말 321바이트).
    힌트가 없으면 메아리로 되돌아올 글도 없으므로, 소음에 `"고니야"`가 튀어나오는 오탐은 원천 차단됩니다.
  - **본 명령 녹음**(`do_record_cmd`) → `STT_PROMPT_KO`: 매장 용어 힌트를 넣어 인식률만 높입니다(머리말 496바이트, 한도 640).
  - 힌트 문구에서 호출어를 뺐습니다: `고니봇, 알람, 세금계산서, 납품, 마감, 삼겹살, 목살, 갈비, 정육.`
- 메아리 필터(`stt_is_prompt_echo()`)는 **본 명령 녹음에만** 남겼습니다. 호출어 쪽은 힌트를 보내지 않으므로
  대신 무음 환각 문장 필터(`stt_is_hallucination()`)만 적용합니다 — 짧은 호출음 클립에 `구독과 좋아요` 같은
  자막 환각이 섞여 들어와도 깨어나지 않습니다.

### 2. 오탐 방지 문턱 보강 (`main/voice.c`, `main/app_config.h`)

- **`loud_frames >= 3`** (2 → 3): 30ms 프레임 3개 = **90ms 이상 연속**으로 기준을 넘어야 호출어 후보로 잡습니다.
  한두 프레임짜리 탁·부스럭 소리로 Whisper를 부르지 않습니다.
- **`VOICE_VAD_MIN_RMS` 400 → 550**: 적응형 기준(`noise_rms × 2.5`)과 함께 쓰이며, 33dB 게인에서 2~3m 말소리는
  충분히 넘고 가게 생활 소음은 걸러집니다. (`VOICE_SPEECH_RMS` 500은 그대로 — VAD를 넘긴 발화는 녹음 중 침묵으로
  오판해 취소하지 않습니다.)
- **Whisper 전송 전 클립 피크 최소 기준 150 → 450**: `/api/voice/status`의 발화 후보라도 클립 피크가 450 미만이면
  **Whisper API 호출 자체를 생략**하고 다시 듣습니다(과금·오탐 방지). 녹음 전체 피크가 450 미만인 명령 녹음도
  변환·저장을 건너뛰고 `무음 — 무시함`으로 표시합니다.
- **호출어 목록 정리** (`contains_wake_word()`): 오탐이 잦던 **`고미`·`구니`는 빼고**
  `고니`·`곤이`·`코니`·`goni`·`gonni`·`gonie`만 유지합니다.

### 3. 그대로 유지되는 것

- v0.4.8의 `"고니야"` → **큰 눈 + 딩동 + 캐시된 "네, 말씀하세요!"** → 4초 명령 대기, 8초 명령 녹음, 결과 2초 표시 후 시계 복귀.
- v0.4.8의 메모 저장 경로(`/storage/memo_NNNN.wav`, SPIFFS 폴더 없음)와 무음 환각 필터.
- v0.4.7의 자동 회전 기본 ON·축 보정, v0.4.6의 화면 전송 `ESP_ERR_NO_MEM`(257) 해결.

### 확인 방법 (업데이트 후)

1. **아무도 부르지 않고** 가게 소음 속에 20~30분 두었을 때, 저절로 `"네, 말씀하세요!"`/`"생각 중"`으로
   들어가지 않는지. 웹 음성 카드의 `발화 감지` 횟수가 v0.4.8보다 확실히 줄어야 합니다.
2. 2~3m 거리에서 **"고니야"** → 큰 눈 + "네, 말씀하세요!" 뒤에 명령이 녹음·저장되는지.
3. `"고니야, 오늘 마감 매출"`처럼 이어 말해도 명령이 잘리는지(`last_heard`에 무엇으로 들렸는지 확인).

### 업데이트 방법

- v0.4.0~v0.4.8 보드는 웹페이지의 **[GitHub 최신 버전으로 업데이트]** 버튼 한 번이면 됩니다.
  (Wi-Fi·방향·볼륨·OpenAI 키 설정 유지, 파티션 테이블 무변경)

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
- **프롬프트 메아리 방지**: Whisper는 무음·잡음에서 `prompt` 글을 그대로 따라 읽는 경우가 있습니다. 그래서 `알람·계산서·납품·마감·삼겹살·목살·갈비·정육·고니봇` 중 **두 개 이상**이 들어 있는 결과는
  메아리로 보고 호출어 인정·메모 텍스트에서 뺍니다(`stt_is_prompt_echo()`). (조용한 클립을 먼저 거르는 것과 함께, 소음에 "고니야"로 잘못 깨어나는 일을 줄입니다.)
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
