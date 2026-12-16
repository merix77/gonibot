## 고니봇 1차 펌웨어 v0.1.0

Waveshare **ESP32-S3-Touch-AMOLED-2.16** (480×480 QSPI AMOLED) 보드용 첫 펌웨어입니다.

### 이번 버전에 들어간 것

- **루나 스타일 입체 발광 눈**: 검정 배경 위 주황·노랑·흰빛으로 번지는 눈 2개, 자연스러운 깜빡임과 시선 이동
- **터치 반응**: 화면을 누르면 기쁨(웃는 눈) · 놀람 · 윙크 · 졸림 표정
- **상태 표시줄**: Wi-Fi 상태, 배터리 %(AXP2101), 펌웨어 버전(v0.1.0), 하단에 IP 주소
- **Wi-Fi 설정 모드**: 설정이 없거나 연결 실패 시 `GoniBot-Setup` 공유기(비밀번호 `gonibot1234`) + 캡티브 포털(`http://192.168.4.1`)
- **로컬 웹페이지**: 눈 표정/색상 테스트, `.bin` 파일 업로드 OTA, GitHub 최신 릴리스 원클릭 OTA, Wi-Fi 변경
- **OTA 지원 파티션**: 16MB 플래시에 `ota_0`/`ota_1` 7MB씩 2슬롯

### 파일

| 파일 | 용도 |
| --- | --- |
| `gonibot-merged.bin` | **USB 1회 설치용** (0x0부터 bootloader+partition+otadata+app 전체) |
| `gonibot-app.bin` | Wi-Fi OTA 업로드용 앱 이미지 |

### USB 설치

[웹 플래셔 페이지](https://merix77.github.io/gonibot/)에서 크롬/엣지로 버튼 한 번 → 포트 선택 → Install.

### 처음 켠 뒤

1. 화면 상단에 `Wi-Fi SETUP` → 휴대폰에서 `GoniBot-Setup` 접속(비밀번호 `gonibot1234`)
2. `http://192.168.4.1` 에서 집 Wi-Fi 저장 → 자동 재부팅
3. 화면 아래 IP로 접속 → 표정 테스트 / 펌웨어 업데이트

> USB로 다시 구우면 Wi-Fi 설정은 초기화됩니다. 평소 업데이트는 웹페이지의 **GitHub 최신 버전으로 업데이트** 버튼을 쓰세요.
