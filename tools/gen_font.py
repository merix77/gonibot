#!/usr/bin/env python3
"""LVGL 9용 C 폰트 생성기 (한글 + 숫자 + 기호)

LVGL 기본 Montserrat 폰트에는 한글이 없어 네모(□)로 깨진다.
이 스크립트는 TTF/OTF를 Pillow(freetype)로 래스터화해 LVGL 9의
`lv_font_fmt_txt` 형식(4bpp, 무압축) C 소스를 만든다.

사용 예:
  python3 tools/gen_font.py \
      --ttf /usr/share/fonts/pickle-hwp/NotoSansCJKkr-Regular.otf \
      --size 140 --name gonibot_font_clock140 \
      --chars "0123456789:- " --out main/fonts/gonibot_font_clock140.c

  한글 전체가 필요하면 --chars "range:0x20-0x7E,ks1001:hangul,·°" 처럼 ks1001:hangul 토큰을 쓴다
  (KS X 1001 한글 2,350자).

글리프 배치 규칙(LVGL lv_font_conv와 동일):
  - bitmap_index: glyph_bitmap 배열 내 바이트 오프셋 (글리프마다 바이트 정렬)
  - 각 행은 box_w*bpp 비트를 연속으로 채우고, 글리프 끝에서만 바이트 패딩
  - adv_w: 8.4 고정소수점 (픽셀*16)
  - ofs_y = ascent - bbox_bottom (베이스라인 기준, 위로 갈수록 음수)
"""
import argparse
import os
import sys

from PIL import Image, ImageDraw, ImageFont


def ks1001_hangul():
    """KS X 1001 한글 2,350자(가~힣 상용 음절). EUC-KR 0xB0A1~0xC8FE."""
    out = set()
    for hi in range(0xB0, 0xC9):
        for lo in range(0xA1, 0xFF):
            try:
                ch = bytes([hi, lo]).decode("euc_kr")
            except UnicodeDecodeError:
                continue
            if 0xAC00 <= ord(ch) <= 0xD7A3:
                out.add(ord(ch))
    return out


def parse_chars(spec):
    """문자열 또는 'U+0020-0x007E' 형태 범위를 코드포인트 집합으로.

    'ks1001:hangul' 토큰은 KS X 1001 한글 2,350자(상용 음절)를 뜻한다.
    """
    chars = set()
    if spec is None:
        return chars
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if part.startswith("range:"):
            a, b = part[6:].split("-")
            a = int(a, 0)
            b = int(b, 0)
            chars.update(range(a, b + 1))
        elif part == "ks1001:hangul":
            chars.update(ks1001_hangul())
        else:
            chars.update(ord(c) for c in part)
    return chars


def render_glyph(font, ch):
    """(bitmap bytes, box_w, box_h, ofs_x, ofs_y, adv_w) 반환."""
    ascent, descent = font.getmetrics()
    adv = font.getlength(ch)
    bbox = font.getbbox(ch)
    if bbox is None:
        return b"", 0, 0, 0, 0, adv
    x0, y0, x1, y1 = bbox
    # bbox는 (0,0)=어센트 라인 기준. 베이스라인은 y=ascent.
    w = max(0, x1 - x0)
    h = max(0, y1 - y0)
    if w == 0 or h == 0:
        return b"", 0, 0, 0, ascent - y1, adv
    img = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(img)
    d.text((-x0, -y0), ch, font=font, fill=255)
    px = img.load()
    nibbles = []
    for yy in range(h):
        for xx in range(w):
            nibbles.append(px[xx, yy] >> 4)
    out = bytearray()
    i = 0
    while i < len(nibbles):
        hi = nibbles[i] & 0x0F
        lo = nibbles[i + 1] & 0x0F if i + 1 < len(nibbles) else 0
        out.append((hi << 4) | lo)
        i += 2
    ofs_x = x0
    ofs_y = ascent - y1
    return bytes(out), w, h, ofs_x, ofs_y, adv


def c_bytes(data, per_line=16):
    lines = []
    for i in range(0, len(data), per_line):
        chunk = data[i:i + per_line]
        lines.append("    " + " ".join(f"0x{b:02x}," for b in chunk))
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ttf", required=True)
    ap.add_argument("--size", type=int, required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--chars", default="range:0x20-0x7E")
    ap.add_argument("--extra-codepoints", default="")
    ap.add_argument("--out", required=True)
    ap.add_argument("--line-height", type=int, default=0,
                    help="0이면 ascent+descent")
    args = ap.parse_args()

    codepoints = parse_chars(args.chars)
    for tok in args.extra_codepoints.replace(" ", "").split(","):
        if tok:
            codepoints.add(int(tok, 0))
    if 0x20 not in codepoints:
        codepoints.add(0x20)
    codepoints = sorted(codepoints)

    font = ImageFont.truetype(args.ttf, args.size)
    ascent, descent = font.getmetrics()
    line_height = args.line_height or (ascent + descent)

    bitmaps = bytearray()
    glyphs = []  # (bitmap_index, adv_w, box_w, box_h, ofs_x, ofs_y)
    # id 0은 예약
    glyphs.append((0, 0, 0, 0, 0, 0))
    missing = []
    for cp in codepoints:
        ch = chr(cp)
        data, w, h, ox, oy, adv = render_glyph(font, ch)
        if w == 0:
            # 공백처럼 잉크가 없는 글자(또는 글리프 없음)
            glyphs.append((len(bitmaps), int(round(adv * 16)), 0, 0, 0, 0))
            continue
        idx = len(bitmaps)
        bitmaps.extend(data)
        glyphs.append((idx, int(round(adv * 16)), w, h, ox, oy))

    range_start = codepoints[0]
    unicode_list = [cp - range_start for cp in codepoints]
    if unicode_list and max(unicode_list) > 0xFFFF:
        print("오류: cmap 범위가 16비트를 넘습니다", file=sys.stderr)
        sys.exit(1)

    name = args.name
    guard = "LV_FONT_" + name.upper()

    out = []
    out.append("/*******************************************************************************")
    out.append(f" * 고니봇 LVGL 폰트: {name}")
    out.append(f" * Size: {args.size} px, Bpp: 4, 글리프 {len(codepoints)}자"
               f" ({os.path.basename(args.ttf)} → tools/gen_font.py)")
    out.append(" * 자동 생성 파일 — 직접 고치지 말고 tools/gen_font.py를 고칠 것.")
    out.append(" ******************************************************************************/")
    out.append("")
    out.append("#ifdef __has_include")
    out.append("    #if __has_include(\"lvgl.h\")")
    out.append("        #ifndef LV_LVGL_H_INCLUDE_SIMPLE")
    out.append("            #define LV_LVGL_H_INCLUDE_SIMPLE")
    out.append("        #endif")
    out.append("    #endif")
    out.append("#endif")
    out.append("")
    out.append("#ifdef LV_LVGL_H_INCLUDE_SIMPLE")
    out.append("    #include \"lvgl.h\"")
    out.append("#else")
    out.append("    #include \"lvgl/lvgl.h\"")
    out.append("#endif")
    out.append("")
    out.append("#ifndef LV_FONT_DECLARE")
    out.append("    #define LV_FONT_DECLARE(font_name) extern const lv_font_t font_name;")
    out.append("#endif")
    out.append("")
    out.append(f"LV_FONT_DECLARE({name})")
    out.append("")
    out.append(f"#ifndef {guard}")
    out.append(f"    #define {guard} 1")
    out.append("#endif")
    out.append(f"#if {guard}")
    out.append("")
    out.append("/*-----------------")
    out.append(" *    BITMAPS")
    out.append(" *----------------*/")
    out.append("")
    out.append("static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {")
    out.append(c_bytes(bitmaps))
    out.append("};")
    out.append("")
    out.append("/*-----------------")
    out.append(" *  GLYPH DESCRIPTORS")
    out.append(" *----------------*/")
    out.append("")
    out.append("static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {")
    out.append("    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,")
    for i, (idx, adv, w, h, ox, oy) in enumerate(glyphs[1:]):
        cp = codepoints[i]
        label = repr(chr(cp)) if 0x20 <= cp < 0x7F else f"U+{cp:04X}"
        out.append(f"    {{.bitmap_index = {idx}, .adv_w = {adv}, .box_w = {w}, "
                   f".box_h = {h}, .ofs_x = {ox}, .ofs_y = {oy}}}, /* {label} */")
    out.append("};")
    out.append("")
    out.append("/*-----------------")
    out.append(" *    CHARACTER MAP")
    out.append(" *----------------*/")
    out.append("")
    out.append("static const uint16_t unicode_list_0[] = {")
    row = []
    for i, v in enumerate(unicode_list):
        row.append(f"0x{v:04x}")
        if len(row) == 10:
            out.append("    " + ", ".join(row) + ",")
            row = []
    if row:
        out.append("    " + ", ".join(row) + ",")
    out.append("};")
    out.append("")
    out.append("static const lv_font_fmt_txt_cmap_t cmaps[] = {")
    out.append("    {")
    out.append(f"        .range_start = {range_start}, .range_length = {max(unicode_list) + 1}, "
               f".glyph_id_start = 1,")
    out.append("        .unicode_list = unicode_list_0, .glyph_id_ofs_list = NULL, "
               f".list_length = {len(unicode_list)}, .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY")
    out.append("    }")
    out.append("};")
    out.append("")
    out.append("static const lv_font_fmt_txt_dsc_t font_dsc = {")
    out.append("    .glyph_bitmap = glyph_bitmap,")
    out.append("    .glyph_dsc = glyph_dsc,")
    out.append("    .cmaps = cmaps,")
    out.append("    .kern_dsc = NULL,")
    out.append("    .kern_scale = 0,")
    out.append("    .cmap_num = 1,")
    out.append("    .bpp = 4,")
    out.append("    .kern_classes = 0,")
    out.append("    .bitmap_format = 0,")
    out.append("    .stride = 0,")
    out.append("};")
    out.append("")
    out.append("/*-----------------")
    out.append(" *  PUBLIC FONT")
    out.append(" *----------------*/")
    out.append("")
    out.append(f"const lv_font_t {name} = {{")
    out.append("    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,")
    out.append("    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,")
    out.append(f"    .line_height = {line_height},")
    out.append(f"    .base_line = {descent},")
    out.append(f"    .subpx = LV_FONT_SUBPX_NONE,")
    out.append(f"    .underline_position = {-max(1, args.size // 14)},")
    out.append(f"    .underline_thickness = {max(1, args.size // 18)},")
    out.append("    .static_bitmap = 1,")
    out.append("    .dsc = &font_dsc,")
    out.append("    .fallback = NULL,")
    out.append("    .user_data = NULL,")
    out.append("};")
    out.append("")
    out.append(f"#endif /*{guard}*/")
    out.append("")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("\n".join(out))

    print(f"{args.out}: {len(codepoints)}자, 비트맵 {len(bitmaps):,} bytes, "
          f"line_height {line_height}, base_line {descent}")


if __name__ == "__main__":
    main()
