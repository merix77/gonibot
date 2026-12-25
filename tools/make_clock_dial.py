#!/usr/bin/env python3
"""고니봇 v2.0.9 아날로그 시계 다이얼 변환기 — 이미지 → 466×466 RGB565 LE (434,312 B)

사용 예:
  python3 tools/make_clock_dial.py 사진.png -o dial.rgb565
  python3 tools/make_clock_dial.py 사진.png -o dial.rgb565 --fit contain --bg 000000

- 출력 형식: 466×466 픽셀, RGB565 리틀엔디언, 정확히 434,312 바이트.
  (0xRRRRRGGGGGGBBBBB → 하위 바이트 먼저. LV_COLOR_FORMAT_RGB565 그대로)
- 핏
  cover   : 466×466 정사각형을 꽉 채우도록 중앙 크롭 (기본값)
  contain : 전체가 보이게 축소하고 남는 부분은 --bg 색으로 채움
- 실물 36mm(377px) 크기는 사진 안의 다이얼 지름이 466px 안에서 377px로 들어오게 미리 맞춰 둔
  이미지를 넣는 것을 전제로 합니다 (이 스크립트는 크기·형식 변환만 담당).
- 이 도구는 상표·로고 이미지를 만들지 않습니다. 사용자가 가진 이미지를 변환할 뿐입니다.
"""
import argparse
import sys

from PIL import Image

SIZE = 466
EXPECTED_BYTES = SIZE * SIZE * 2  # 434,312


def hex_rgb(s):
    s = s.strip().lstrip("#")
    if len(s) == 3:
        s = "".join(c * 2 for c in s)
    if len(s) != 6:
        raise argparse.ArgumentTypeError("색은 RRGGBB 또는 #RRGGBB 형식입니다")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def fit_image(im, mode, bg):
    im = im.convert("RGB")
    w, h = im.size
    if mode == "cover":
        side = min(w, h)
        x0 = (w - side) // 2
        y0 = (h - side) // 2
        crop = im.crop((x0, y0, x0 + side, y0 + side))
        return crop.resize((SIZE, SIZE), Image.LANCZOS)
    # contain
    scale = min(SIZE / w, SIZE / h)
    nw, nh = max(1, round(w * scale)), max(1, round(h * scale))
    small = im.resize((nw, nh), Image.LANCZOS)
    out = Image.new("RGB", (SIZE, SIZE), bg)
    out.paste(small, ((SIZE - nw) // 2, (SIZE - nh) // 2))
    return out


def to_rgb565_le(im):
    px = im.load()
    buf = bytearray(SIZE * SIZE * 2)
    i = 0
    for y in range(SIZE):
        for x in range(SIZE):
            r, g, b = px[x, y]
            v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            buf[i] = v & 0xFF
            buf[i + 1] = (v >> 8) & 0xFF
            i += 2
    return bytes(buf)


def main():
    ap = argparse.ArgumentParser(description="이미지 → 고니봇 시계 다이얼 466×466 RGB565 LE (434,312 B)")
    ap.add_argument("image", help="입력 이미지 (PNG/JPG 등)")
    ap.add_argument("-o", "--out", default="dial.rgb565", help="출력 .rgb565 파일")
    ap.add_argument("--fit", choices=["cover", "contain"], default="cover")
    ap.add_argument("--bg", type=hex_rgb, default=(0, 0, 0), help="contain 빈칸 색 (기본 000000)")
    args = ap.parse_args()

    im = Image.open(args.image)
    out = fit_image(im, args.fit, args.bg)
    data = to_rgb565_le(out)
    if len(data) != EXPECTED_BYTES:
        print("크기 오류", len(data), file=sys.stderr)
        sys.exit(1)
    with open(args.out, "wb") as f:
        f.write(data)
    print(f"{args.out}: {len(data):,} bytes ({SIZE}x{SIZE} RGB565 LE)")
    print("고니봇 웹 「화면 · 설정 → 시계 화면」에서 이 파일을 고르고 [선택한 다이얼 올리기]를 누르세요.")


if __name__ == "__main__":
    main()
