#!/usr/bin/env bash
# 고니봇 LVGL 폰트 5종 생성 (한글 + 숫자 + 기호)
#
# 기준 폰트: Noto Sans CJK KR Regular (SIL Open Font License 1.1)
# 필요 패키지: python3 + Pillow
#
#   bash tools/gen_fonts.sh [NotoSansCJKkr-Regular.ttf 경로]
#
# 생성물(main/fonts/*.c)은 저장소에 커밋되어 있어 빌드에는 이 스크립트가 필요 없다.
set -euo pipefail

cd "$(dirname "$0")/.."

TTF="${1:-/usr/share/fonts/pickle-hwp/NotoSansCJKkr-Regular.ttf}"
if [ ! -f "$TTF" ]; then
    echo "폰트 파일을 찾을 수 없습니다: $TTF" >&2
    exit 1
fi

OUT=main/fonts
mkdir -p "$OUT"

# 1) 초대형 시계 숫자 (HH:MM) — v0.3.0: 96px → 140px, v0.4.12: 140px → 184px
#    (숫자·콜론·대시만 있어 용량 증가 작음. 184px에서 "23:59" 폭 458px → 480px 화면에 좌우 11px 여백)
python3 tools/gen_font.py --ttf "$TTF" --size 184 --name gonibot_font_clock184 \
    --chars "0123456789:- " --out "$OUT/gonibot_font_clock184.c"

# 2) 날짜 줄 (12월 17일 목요일) — 24px
python3 tools/gen_font.py --ttf "$TTF" --size 24 --name gonibot_font_date24 \
    --chars "0123456789:월화수목금토일요년 " --out "$OUT/gonibot_font_date24.c"

# 3) 날씨 줄 (공릉동 5°C · 비) — 22px, WMO 날씨 한국어 전부
python3 tools/gen_font.py --ttf "$TTF" --size 22 --name gonibot_font_weather22 \
    --chars "0123456789 °C·-+공릉동맑음대체로구름조금흐림안개이슬비어는약한강눈날소나기천둥번개우박반씨" \
    --out "$OUT/gonibot_font_weather22.c"

# 4) 작은 안내줄 (터치하면 눈이 크게 깨어나요 / Wi-Fi SETUP · 192.168.4.1) — 16px
#    v0.3.0: 알림 상세 화면의 작은 글씨(기준·없음·화면을 누르면 시계로 돌아갑니다)도 담는다.
#    v0.4.0: 시계 화면 [녹음] 버튼과 음성 안내줄(녹음 중·메모 저장됨·브리핑 재생 중 등)의 글자도 담는다.
python3 tools/gen_font.py --ttf "$TTF" --size 16 --name gonibot_font_hint16 \
    --chars "range:0x20-0x7E,터치하면눈이크게깨어나요연결중°·기준없음화면을누르면시계로돌아갑니다녹음중지메모저장됨짧음실패변환성생각브리핑재생취소됨너무" \
    --out "$OUT/gonibot_font_hint16.c"

# 5) 알림 배지·상세 화면 — 22px, ASCII + KS X 1001 한글 2,350자(상용 음절 전체) + ·°
#    gist JSON의 매장명·거래처명·날짜가 바뀌어도 네모(□)로 깨지지 않게 한다.
python3 tools/gen_font.py --ttf "$TTF" --size 22 --name gonibot_font_alert22 \
    --chars "range:0x20-0x7E,ks1001:hangul,·°" --out "$OUT/gonibot_font_alert22.c"

ls -l "$OUT"
