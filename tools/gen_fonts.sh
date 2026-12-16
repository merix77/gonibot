#!/usr/bin/env bash
# 고니봇 LVGL 폰트 4종 생성 (한글 + 숫자 + 기호)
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

# 1) 큰 시계 숫자 (HH:MM)
python3 tools/gen_font.py --ttf "$TTF" --size 96 --name gonibot_font_clock96 \
    --chars "0123456789:°C-+ " --out "$OUT/gonibot_font_clock96.c"

# 2) 날짜 줄 (12월 17일 목요일) — 24px
python3 tools/gen_font.py --ttf "$TTF" --size 24 --name gonibot_font_date24 \
    --chars "0123456789:월화수목금토일요년 " --out "$OUT/gonibot_font_date24.c"

# 3) 날씨 줄 (공릉동 5°C · 비) — 22px, WMO 날씨 한국어 전부
python3 tools/gen_font.py --ttf "$TTF" --size 22 --name gonibot_font_weather22 \
    --chars "0123456789 °C·-+공릉동맑음대체로구름조금흐림안개이슬비어는약한강눈날소나기천둥번개우박반씨" \
    --out "$OUT/gonibot_font_weather22.c"

# 4) 작은 안내줄 (터치하면 눈이 크게 깨어나요 / Wi-Fi SETUP · 192.168.4.1) — 16px
python3 tools/gen_font.py --ttf "$TTF" --size 16 --name gonibot_font_hint16 \
    --chars "range:0x20-0x7E,터치하면눈이크게깨어나요연결중°·" \
    --out "$OUT/gonibot_font_hint16.c"

ls -l "$OUT"
