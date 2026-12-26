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

# v0.6.1: 한글이 들어가는 폰트 4종 공통 문자 집합.
#   ASCII 0x20-0x7E + KS X 1001 한글 2,350자(상용 음절 전체) + 화면에 쓰는 기호(· ° — ℃ ± → ↔ ∞)
#   v0.6.0까지는 hint16·date24·weather22가 특정 문자열만 뽑은 subset이라
#   gpt-4o-mini 답변·Gist의 매장명/거래처명·마감 체크 문구에서 없는 글자가 □로 깨졌다.
#   AC00-D7A3 11,172자를 넣으면 4종 합계만 7MB를 넘어 ota_0 파티션(0x700000 = 7.34MB)에 들어가지 않는다.
KO_CHARS="range:0x20-0x7E,ks1001:hangul,·°—℃±→↔∞"

# 1) 초대형 시계 숫자 (HH:MM) — v0.3.0: 96px → 140px, v0.4.12: 140px → 184px
#    (숫자·콜론·대시만 있어 용량 증가 작음. 184px에서 "23:59" 폭 458px → 480px 화면에 좌우 11px 여백)
python3 tools/gen_font.py --ttf "$TTF" --size 184 --name gonibot_font_clock184 \
    --chars "0123456789:- " --out "$OUT/gonibot_font_clock184.c"

# 2) 날짜 줄 (12월 17일 목요일) — 24px, v0.6.1: 전체 한글 2,350자
python3 tools/gen_font.py --ttf "$TTF" --size 24 --name gonibot_font_date24 \
    --chars "$KO_CHARS" --out "$OUT/gonibot_font_date24.c"

# 3) 날씨 줄 (공릉동 5°C · 비) — 22px, v0.6.1: 전체 한글 2,350자 (WMO 날씨 한국어 포함)
python3 tools/gen_font.py --ttf "$TTF" --size 22 --name gonibot_font_weather22 \
    --chars "$KO_CHARS" --out "$OUT/gonibot_font_weather22.c"

# 4) 작은 안내줄 (터치하면 눈이 크게 깨어나요 / Wi-Fi SETUP · 192.168.4.1) — 16px
#    v0.6.1: subset(151자) → ASCII + KS X 1001 한글 2,350자 전체.
#    gpt-4o-mini 답변 요약·들은 말(Whisper STT)·마감 체크 카드·알림 상세 문구까지 어떤 한글이 와도 깨지지 않게 한다.
python3 tools/gen_font.py --ttf "$TTF" --size 16 --name gonibot_font_hint16 \
    --chars "$KO_CHARS" --out "$OUT/gonibot_font_hint16.c"

# 5) 알림 배지·상세 화면 — 22px, v0.6.1: ASCII + KS X 1001 한글 2,350자 + 기호
#    gist JSON의 매장명·거래처명·날짜가 바뀌어도 네모(□)로 깨지지 않게 한다.
python3 tools/gen_font.py --ttf "$TTF" --size 22 --name gonibot_font_alert22 \
    --chars "$KO_CHARS" --out "$OUT/gonibot_font_alert22.c"

ls -l "$OUT"

# 6) v2.0.9 아날로그 시계 3시 날짜창 숫자 (0~9) — 29px, FreeSans Regular (GPL+FE 오픈소스 폰트)
#    날짜창에 어울리는 균일한 획 굵기의 레귤러 숫자. (온도 라벨 TEMP26 도 같은 폰트 26px)
FREE="/usr/share/fonts/truetype/freefont/FreeSans.ttf"
if [ -f "$FREE" ]; then
    python3 tools/gen_font.py --ttf "$FREE" --size 29 --name gonibot_font_date29 \
        --chars "0123456789" --out "$OUT/gonibot_font_date29.c"
    python3 tools/gen_font.py --ttf "$FREE" --size 26 --name gonibot_font_temp26 \
        --chars "0123456789-°" --out "$OUT/gonibot_font_temp26.c"
    # 7) v2.0.10 아날로그 시계 우상 배터리 % 라벨 — FreeSansBold 12px 숫자·%·- (예: 91% · 18% · --%)
    FREE_BOLD="/usr/share/fonts/truetype/freefont/FreeSansBold.ttf"
    if [ -f "$FREE_BOLD" ]; then
        python3 tools/gen_font.py --ttf "$FREE_BOLD" --size 12 --name gonibot_font_bat12 \
            --chars "0123456789%-" --out "$OUT/gonibot_font_bat12.c"
    else
        echo "건너뜀: $FREE_BOLD 없음 (gonibot_font_bat12.c 는 저장소에 커밋되어 있음)" >&2
    fi
else
    echo "건너뜀: $FREE 없음 (gonibot_font_date29.c · gonibot_font_temp26.c · gonibot_font_bat12.c 는 저장소에 커밋되어 있음)" >&2
fi
