# 고니봇 (GoniBot) 펌웨어

공릉동 정육점 「제일축산」 카운터에서 쓰는 ESP32-S3 데스크 로봇 **고니봇**의 펌웨어입니다.
1차(v0.1.0)는 눈(표정) + Wi-Fi + 무선 업데이트(OTA)까지입니다.

| 항목 | 내용 |
| --- | --- |
| 보드 | Waveshare **ESP32-S3-Touch-AMOLED-2.16** (16MB Flash / 8MB PSRAM) |
| 화면 | 480×480 QSPI AMOLED (CO5300) |
| 터치 | CST9217 |
| 전원 관리 | AXP2101 (배터리 %, 전압) |
| 프레임워크 | ESP-IDF **v5.5.5** + LVGL **9.6.1** |
| 보드 패키지 | `waveshare/esp32_s3_touch_amoled_2_16` **2.0.2** (공식 BSP) |

## 기능 (v0.1.0)

- **루나 스타일 입체 발광 눈**: 검정 배경, 가운데 흰빛 → 노랑 → 주황으로 번지는 눈 2개.
  깜빡임(가끔 두 번), 시선 이동, 부팅 시 눈 뜨기.
- **터치 반응**: 기쁨(웃는 눈 ^ ^) · 놀람 · 윙크 · 졸림.
- **상태줄**: Wi-Fi 상태 · 배터리 % · 버전, 하단에 IP 주소.
- **Wi-Fi 설정**: NVS에 저장. 없거나 6회 실패하면 `GoniBot-Setup` SoftAP + 캡티브 포털(`192.168.4.1`).
- **로컬 웹** (`http://<IP>/`): 표정/색상 테스트, `.bin` 업로드 OTA, **GitHub 최신 릴리스 원클릭 OTA**, Wi-Fi 변경, 재부팅.
- **OTA 2슬롯**: `ota_0` / `ota_1` 각 7MB.

## USB 1회 설치 (웹 플래셔)

https://merix77.github.io/gonibot/ → 크롬/엣지에서 **고니봇 1차 펌웨어 설치** 버튼 → 포트 선택 → Install.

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
  main.c        부팅, 상태 타이머
  eye.c/.h      눈 스프라이트 렌더링 + 표정/깜빡임/시선
  ui.c/.h       화면 구성(상태줄, IP)
  power.c/.h    AXP2101 배터리
  wifi_mgr.c/.h Wi-Fi STA / SoftAP 설정 모드
  web_server.c/.h 로컬 웹 + 캡티브 DNS + OTA 업로드
  ota_github.c/.h GitHub Releases 원클릭 OTA
  web/index.html  로컬 웹페이지 (빌드 시 임베드)
docs/           웹 플래셔 페이지 (GitHub Pages)
tools/          merge_bin.py / make_manifest.py
```

## 라이선스

사용한 공개 자원: Waveshare BSP(Apache-2.0 계열), LVGL(MIT), ESP-IDF(Apache-2.0).
`github.com/Arya-Aghaei/arixware`(MIT)와 루나 로봇 눈 스타일은 **디자인 참고**만 했고 코드는 포함하지 않았습니다.
