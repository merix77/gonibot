#!/usr/bin/env python3
"""ESP-IDF 빌드 산출물을 USB 1회 플래싱용 단일 bin으로 합친다.

0x0 부터 bootloader + partition table + otadata + app(ota_0) 순서로 채우고
빈 구간은 0xFF로 메운다. (esptool 버전 차이 없이 동작하도록 직접 구현)

출력:
  gonibot-merged.bin  : USB 웹 플래셔 / esptool write_flash 0x0 용
  gonibot-app.bin     : Wi-Fi OTA 업로드용 (앱 이미지 단독)
"""
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
PART_CSV = os.path.join(ROOT, "partitions.csv")
OUT_MERGED = os.path.join(ROOT, "gonibot-merged.bin")
OUT_APP = os.path.join(ROOT, "gonibot-app.bin")

PARTITION_TABLE_OFFSET = 0x8000  # sdkconfig 기본값


def die(msg):
    print(f"오류: {msg}", file=sys.stderr)
    sys.exit(1)


def parse_offsets(csv_path):
    """partitions.csv에서 otadata / ota_0 오프셋을 읽는다."""
    offsets = {}
    app = None
    with open(csv_path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#")[0].strip()
            if not line or line.lower().startswith("name"):
                continue
            cols = [c.strip() for c in line.split(",")]
            if len(cols) < 5:
                continue
            name = cols[0]
            if name in ("otadata", "ota_0", "ota_1", "nvs", "phy_init"):
                if cols[3]:
                    offsets[name] = int(cols[3], 16)
            if cols[2] == "ota_0" and cols[3]:
                app = int(cols[3], 16)
    if "otadata" not in offsets:
        die("partitions.csv에 otadata 파티션이 없습니다")
    if app is None:
        die("partitions.csv에 ota_0 파티션 오프셋이 없습니다")
    offsets["app"] = app
    return offsets


def read(path):
    if not os.path.isfile(path):
        die(f"빌드 산출물이 없습니다: {path}")
    with open(path, "rb") as f:
        return f.read()


def main():
    off = parse_offsets(PART_CSV)

    parts = [
        (0x0000, os.path.join(BUILD, "bootloader", "bootloader.bin")),
        (PARTITION_TABLE_OFFSET, os.path.join(BUILD, "partition_table", "partition-table.bin")),
        (off["otadata"], os.path.join(BUILD, "ota_data_initial.bin")),
        (off["app"], os.path.join(BUILD, "gonibot.bin")),
    ]

    blobs = []
    for offset, path in parts:
        data = read(path)
        blobs.append((offset, data, os.path.relpath(path, ROOT)))
        print(f"  {offset:#08x}  {len(data):>8,} bytes  {os.path.relpath(path, ROOT)}")

    # 오프셋 순서 확인 및 겹침 검사
    blobs.sort(key=lambda b: b[0])
    total = 0
    prev_end = 0
    for offset, data, name in blobs:
        if offset < prev_end:
            die(f"{name} 이미지가 이전 이미지와 겹칩니다")
        prev_end = offset + len(data)
        total = prev_end

    image = bytearray(b"\xff") * total
    for offset, data, _ in blobs:
        image[offset:offset + len(data)] = data

    with open(OUT_MERGED, "wb") as f:
        f.write(image)

    shutil.copyfile(os.path.join(BUILD, "gonibot.bin"), OUT_APP)

    print()
    print(f"합친 이미지: {os.path.basename(OUT_MERGED)}  {len(image):,} bytes "
          f"(0x0 ~ {len(image):#x})")
    print(f"OTA 앱 이미지: {os.path.basename(OUT_APP)}  {os.path.getsize(OUT_APP):,} bytes")
    free = 16 * 1024 * 1024 - len(image)
    print(f"16MB 플래시 여유: {free:,} bytes")


if __name__ == "__main__":
    main()
