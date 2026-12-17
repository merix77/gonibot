# 고니봇 (GoniBot) 펌웨어

공릉동 정육점 「제일축산」 카운터에서 쓰는 ESP32-S3 데스크 로봇 **고니봇**의 펌웨어입니다.
v0.3.0은 **탁상시계(작은 눈 + 140px 큰 시계 + 날짜 + 공릉동 날씨 + 마감·납품 알림 배지)**,
**알림 상세 화면**, **큰 눈 표정 모드**, **화면 방향 0°/90°/180°/270°**, 그리고 **Wi-Fi 3슬롯(집·가게·핫스팟)** 자동 연결입니다.

| 항목 | 내용 |
| --- | --- |
| 보드 | Waveshare **ESP32-S3-Touch-AMOLED-2.16** (16MB Flash / 8MB PSRAM) |
| 화면 | 480×480 QSPI AMOLED (CO5300) |
| 터치 | CST9217 |
| 전원 관리 | AXP2101 (배터리 %, 전압) |
| 프레임워크 | ESP-IDF **v5.5.5** + LVGL **9.6.1** |
| 보드 패키지 | `waveshare/esp32_s3_touch_amoled_2_16` **2.0.2** (공식 BSP) |

## 기능 (v0.3.0)

- **탁상시계 모드(기본)**: 작은 루나 눈 2개(깜빡임·시선 이동) + **140px 큰 디지털 시계(KST)** + `12월 17일 목요일` + `공릉동 5°C · 비` + 하단 안내.
- **마감·납품 알림 배지**: 상태줄 아래·작은 눈 위에 알약 배지.
  - `마감 미입력 N`(주황) — 미입력 매출이 있을 때
  - `내일 납품 N건` / `오늘 납품 N건` / `12/18 납품 N건`(파랑) — 예정 납품이 있을 때
  - 둘 다 없으면 `오늘 일정 OK`(초록), 받은 데이터가 없으면 숨김.
  - **배지를 누르면 알림 상세 화면**(미입력 매출 목록 + 예정 납품 거래처·건수·kg 카드). 화면을 누르거나 10초 무터치 시 시계로 복귀.
  - 데이터: 비공개 Gist `gonibot-status.json` RAW를 **Wi-Fi 연결 직후 1회 + 5분마다** HTTPS로 폴링(실패 시 1분 뒤).
    금액·원가 없이 매장명·날짜·거래처·건수·중량만 담는다. 주소는 `main/app_config.h`의 `STATUS_URL_DEFAULT`이며 웹페이지에서 NVS(`st_url`)로 바꿀 수 있다.
- **알림용 한글 폰트**: `gonibot_font_alert22` — ASCII + **KS X 1001 한글 2,350자 전체** + `·°`. JSON의 매장명·거래처명이 바뀌어도 □로 깨지지 않는다.
- **화면 방향 0° / 90° / 180° / 270°**: CO5300은 하드웨어 회전(MV 비트)이 없고 BSP의 `bsp_display_rotation_set()`은 터치를 돌리지 않으므로, 펌웨어가 **LVGL flush 콜백에서 픽셀을 회전**하고 **터치 read 콜백에서 좌표를 역변환**한다(서로 정확한 역함수). 웹페이지 버튼으로 바꾸며 값은 NVS(`rot`)에 저장된다. 0°는 v0.2.0과 동일.
- **큰 눈 모드**: 시계/눈 영역을 누르면 전체 화면 큰 눈으로 깨어나고, 터치마다 기쁨·놀람·윙크·졸림. 10초 무터치 시 시계로 복귀.
- **한글 폰트 내장**: Noto Sans CJK KR에서 필요한 글자만 뽑은 LVGL C 폰트 5종(`main/fonts`). Montserrat에는 한글이 없어 □로 깨진다.
- **시각**: SNTP(KST) + 시스템 타이머, 마지막 시각 NVS 저장으로 전원 재투입에도 대략 맞음.
- **날씨**: Open-Meteo(키 불필요) 부팅 후 1회 + 20분마다, WMO 코드를 한국어로.
- **Wi-Fi 3슬롯**: 집·가게·핫스팟을 저장하고 부팅 때 스캔해 신호 센 슬롯부터 자동 연결. 6회 실패 시 `GoniBot-Setup` SoftAP + 캡티브 포털(`192.168.4.1`). v0.1.0 단일 설정은 슬롯 1로 자동 이전.
- **로컬 웹** (`http://<IP>/`): 슬롯 목록 추가·수정·삭제·연결, 시계/큰 눈 모드 전환, 표정/색상 테스트,
  **마감·납품 알림 상태·지금 새로고침·알림 주소 설정**, **화면 방향 0°/90°/180°/270°**, `.bin` 업로드 OTA, GitHub 원클릭 OTA, 재부팅.
- **OTA 2슬롯**: `ota_0` / `ota_1` 각 7MB.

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
| storage | data/spiffs | 0xE20000 | 1.875MB |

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
  main.c         부팅, 상태 타이머
  eye.c/.h       눈 스프라이트 렌더링 (큰 눈 232x216, 작은 눈 64x64) + 표정/깜빡임/시선
  deskclock.c/.h 탁상시계 화면(시계·날짜·날씨·하단 안내)
  ui.c/.h        두 모드 전환, 상태줄, 10초 무터치 복귀
  timesync.c/.h  SNTP(KST) + NVS 마지막 시각
  weather.c/.h   Open-Meteo 공릉동 날씨 + WMO 한국어
  status_client.c/.h 비공개 Gist 알림 JSON 폴링 (5분, NVS "st_url")
  alerts.c/.h    시계 화면 알약 배지 + 알림 상세 화면
  screen_rot.c/.h 화면 방향 0/90/180/270 (flush 픽셀 회전 + 터치 역변환, NVS "rot")
  power.c/.h     AXP2101 배터리
  wifi_mgr.c/.h  Wi-Fi 3슬롯 + 스캔 자동 연결 / SoftAP 설정 모드
  web_server.c/.h 로컬 웹 + 캡티브 DNS + OTA 업로드
  ota_github.c/.h GitHub Releases 원클릭 OTA
  fonts/         한글 LVGL 폰트 (gen_fonts.sh로 생성)
  web/index.html  로컬 웹페이지 (빌드 시 임베드)
docs/           웹 플래셔 페이지 (GitHub Pages)
tools/          merge_bin.py / make_manifest.py / gen_font.py / gen_fonts.sh
```

## 라이선스

사용한 공개 자원: Waveshare BSP(Apache-2.0 계열), LVGL(MIT), ESP-IDF(Apache-2.0),
Noto Sans CJK KR(SIL Open Font License 1.1 — 필요한 글자만 폰트로 추출해 내장).
`github.com/Arya-Aghaei/arixware`(MIT)와 루나 로봇 눈 스타일은 **디자인 참고**만 했고 코드는 포함하지 않았습니다.
