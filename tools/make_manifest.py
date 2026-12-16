#!/usr/bin/env python3
"""ESP Web Tools(esp-web-tools)용 manifest.json 생성."""
import argparse
import json
import os


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--firmware-dir", default="firmware")
    args = ap.parse_args()

    manifest = {
        "name": "고니봇",
        "version": args.version,
        "home_assistant_domain": "gonibot",
        "funding_url": "https://github.com/merix77/gonibot",
        "new_install_prompt_erase": True,
        "builds": [
            {
                "chipFamily": "ESP32-S3",
                "parts": [
                    {
                        "path": f"{args.firmware_dir}/gonibot-merged.bin",
                        "offset": 0,
                    }
                ],
            }
        ],
    }

    out_dir = os.path.dirname(os.path.abspath(args.out))
    os.makedirs(out_dir, exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"manifest: {args.out} (v{args.version})")


if __name__ == "__main__":
    main()
