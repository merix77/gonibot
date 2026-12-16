# 고니봇 (GoniBot) 펌웨어

공릉동 정육점 「제일축산」 카운터에서 쓰는 ESP32-S3 데스크 로봇 **고니봇**의 펌웨어입니다.
v0.2.0은 **탁상시계(작은 눈 + 큰 시계 + 날짜 + 공릉동 날씨)** 와 **큰 눈 표정 모드**,
그리고 **Wi-Fi 3슬롯(집·가게·핫스팟)** 자동 연결입니다.

| 항목 | 내용 |
| --- | --- |
| 보드 | Waveshare **ESP32-S3-Touch-AMOLED-2.16** (16MB Flash / 8MB PSRAM) |
| 화면 | 480×480 QSPI AMOLED (CO5300) |
| 터치 | CST9217 |
| 전원 관리 | AXP2101 (배터리 %, 전압) |
| 프레임워크 | ESP-IDF **v5.5.5** + LVGL **9.6.1** |
| 보드 패키지 | `waveshare/esp32_s3_touch_amoled_2_16` **2.0.2** (공식 BSP) |

## 기능 (v0.2.0)

- **탁상시계 모드(기본)**: 작은 루나 눈 2개(깜빡임·시선 이동) + 큰 디지털 시계(KST) + `12월 17일 목요일` + `공릉동 5°C · 비`.
- **큰 눈 모드**: 화면을 누르면 전체 화면 큰 눈으로 깨어나고, 터치마다 기쁨·놀람·윙크·졸림. 10초 무터치 시 시계로 복귀.
- **한글 폰트 내장**: Noto Sans CJK KR에서 필요한 글자만 뽑은 LVGL C 폰트 4종(`main/fonts`). Montserrat에는 한글이 없어 □로 깨진다.
- **시각**: SNTP(KST) + 시스템 타이머, 마지막 시각 NVS 저장으로 전원 재투입에도 대략 맞음.
- **날씨**: Open-Meteo(키 불필요) 부팅 후 1회 + 20분마다, WMO 코드를 한국어로.
- **Wi-Fi 3슬롯**: 집·가게·핫스팟을 저장하고 부팅 때 스캔해 신호 센 슬롯부터 자동 연결. 6회 실패 시 `GoniBot-Setup` SoftAP + 캡티브 포털(`192.168.4.1`). v0.1.0 단일 설정은 슬롯 1로 자동 이전.
- **로컬 웹** (`http://<IP>/`): 슬롯 목록 추가·수정·삭제·연결, 시계/큰 눈 모드 전환, 표정/색상 테스트, `.bin` 업로드 OTA, GitHub 원클릭 OTA, 재부팅.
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
