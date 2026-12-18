#!/usr/bin/env python3
"""ESP Web Tools(esp-web-tools)용 manifest.json 생성 (v0.5.0: NVS 보존 USB 설치).

v0.4.x까지는 0x0부터 합친 gonibot-merged.bin 한 덩어리(offset 0)만 올려서
USB 설치 때 nvs 파티션(0x9000~0xEFFF)까지 0xFF로 덮어써 Wi-Fi·OpenAI 키가 지워졌다.

v0.5.0부터는 파티션별 파일 4개를 각자의 오프셋에 따로 써서 nvs 영역을 건드리지 않는다.
  - bootloader.bin       → 0x0000
  - partition-table.bin  → 0x8000
  - ota_data_initial.bin → 0xF000 (otadata)
  - gonibot.bin(app)     → 0x20000 (ota_0)
nvs(0x9000~0xEFFF)·phy_init(0x11000)·storage(0xE20000~)는 쓰지 않아 기존 설정이 남는다.

빌드 워크플로(.github/workflows/build.yml)는 dist/site/firmware에 merged/app 두 개만 복사한 뒤
이 스크립트를 부른다. 워크플로를 고치지 않아도 되도록, 이 스크립트가 build/ 산출물에서
bootloader·partition-table·ota_data_initial을 읽어 manifest 옆 firmware/ 폴더로 직접 복사한다.

esp-web-tools v10 동작 메모:
  - `new_install_prompt_erase: true` → 설치 전 "Erase device" 체크박스(기본 꺼짐)를 물어본다.
    체크하지 않고 Next를 누르면 전체 칩 소거(eraseFlash) 없이 parts만 쓴다 → NVS 보존.
  - false/없음 → 묻지 않고 곧바로 전체 칩 소거(_startInstall(true))를 해 버려 NVS가 지워진다.
    그래서 반드시 true로 둔다.
"""
import argparse
import json
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PART_CSV = os.path.join(ROOT, "partitions.csv")
PARTITION_TABLE_OFFSET = 0x8000  # sdkconfig 기본값
BOOTLOADER_OFFSET = 0x0000       # ESP32-S3


def die(msg):
    print(f"오류: {msg}", file=sys.stderr)
    sys.exit(1)


def parse_offsets(csv_path):
    """partitions.csv에서 otadata / ota_0(app) 오프셋을 읽는다 (merge_bin.py와 같은 규칙)."""
    offsets = {}
    with open(csv_path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#")[0].strip()
            if not line or line.lower().startswith("name"):
                continue
            cols = [c.strip() for c in line.split(",")]
            if len(cols) < 5:
                continue
            name, subtype, offset = cols[0], cols[2], cols[3]
            if name in ("otadata", "ota_0") and offset:
                offsets[name] = int(offset, 16)
            if subtype == "ota_0" and offset and "ota_0" not in offsets:
                offsets["ota_0"] = int(offset, 16)
    if "otadata" not in offsets:
        die("partitions.csv에 otadata 파티션이 없습니다")
    if "ota_0" not in offsets:
        die("partitions.csv에 ota_0 파티션 오프셋이 없습니다")
    return offsets


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--firmware-dir", default="firmware")
    ap.add_argument("--build-dir", default=os.path.join(ROOT, "build"))
    args = ap.parse_args()

    off = parse_offsets(PART_CSV)
    build = args.build_dir

    # (원본, manifest 안 상대경로 파일명, 플래시 오프셋)
    parts_src = [
        (os.path.join(build, "bootloader", "bootloader.bin"), "gonibot-bootloader.bin", BOOTLOADER_OFFSET),
        (os.path.join(build, "partition_table", "partition-table.bin"), "gonibot-partition-table.bin", PARTITION_TABLE_OFFSET),
        (os.path.join(build, "ota_data_initial.bin"), "gonibot-ota_data.bin", off["otadata"]),
        (os.path.join(build, "gonibot.bin"), "gonibot-app.bin", off["ota_0"]),
    ]

    out_dir = os.path.dirname(os.path.abspath(args.out))
    fw_dir = os.path.join(out_dir, args.firmware_dir)
    os.makedirs(fw_dir, exist_ok=True)

    parts = []
    for src, name, offset in parts_src:
        if not os.path.isfile(src):
            die(f"빌드 산출물이 없습니다: {src} (idf.py build 뒤에 실행해야 합니다)")
        dst = os.path.join(fw_dir, name)
        # 이미 같은 내용이면(예: 워크플로가 복사해 둔 gonibot-app.bin) 다시 쓰지 않는다
        if not (os.path.isfile(dst) and os.path.getsize(dst) == os.path.getsize(src)):
            shutil.copyfile(src, dst)
        parts.append({
            "path": f"{args.firmware_dir}/{name}",
            "offset": offset,
        })
        print(f"  part {offset:#08x}  {os.path.getsize(dst):>8,} bytes  {args.firmware_dir}/{name}")

    manifest = {
        "name": "고니봇",
        "version": args.version,
        "home_assistant_domain": "gonibot",
        "funding_url": "https://github.com/merix77/gonibot",
        # true = 설치 전 Erase device 체크박스(기본 꺼짐)를 물어본다. false면 묻지 않고 전체 소거 → NVS 소실.
        "new_install_prompt_erase": True,
        "builds": [
            {
                "chipFamily": "ESP32-S3",
                "parts": parts,
            }
        ],
    }

    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"manifest: {args.out} (v{args.version}, parts {len(parts)}개, NVS 보존)")


if __name__ == "__main__":
    main()
