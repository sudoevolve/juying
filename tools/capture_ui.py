#!/usr/bin/env python3
"""Capture the production UI with public fixtures and isolated app storage (Windows)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parent.parent
SHOTS = (
    "home", "home-dark", "charts", "search", "detail-play", "settings",
    "mobile-home", "mobile-detail", "cloud", "library", "mobile-charts",
    "mobile-search", "mobile-cloud", "mobile-settings",
    "loading-history", "mobile-loading-history",
    "source-quality", "mobile-source-quality",
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--output", type=Path, default=ROOT / "screenshots")
    parser.add_argument("--refresh-data", action="store_true", help="replace public metadata fixture from live discovery feeds")
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--original", action="store_true", help="capture original effects for a pixel comparison")
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("the capture executable currently uses Windows/DirectWrite")
    from PIL import Image

    build = args.build_dir.resolve()
    if not args.skip_build:
        subprocess.run(["cmake", "-S", str(ROOT), "-B", str(build)], check=True)
        subprocess.run(["cmake", "--build", str(build), "--config", "Release", "--target", "jyuicheck"], check=True)
    fixture = ROOT / "tools/fixtures/ui.json"
    storage = build / "ui-data"
    storage.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, LOCALAPPDATA=str(storage))
    # The application is never booted and never reads personal account/config files.
    command = [str(build / "Release/jyuicheck.exe"), "--fetch" if args.refresh_data else "--fixture", str(fixture),
               "--capture", str(build / "ui-captures")]
    if args.original:
        command += ["--original-effects", "--original-blend"]
    subprocess.run(command, env=env, cwd=ROOT, check=True)
    args.output.mkdir(parents=True, exist_ok=True)
    manifest = {"renderer": "Windows shared CPU renderer / DirectWrite",
                "mobile_images": "390x844 logical-pixel layout previews; not Android device captures",
                "data": "public recommendation snapshot; detail episodes and search results are demo data",
                "fixture_sha256": hashlib.sha256(fixture.read_bytes()).hexdigest(), "images": {}}
    for name in SHOTS:
        with Image.open(build / f"ui-captures/{name}.bmp") as image:
            image = image.convert("RGB")
            image.save(args.output / f"{name}.png", optimize=True)
            manifest["images"][name] = list(image.size)
    (args.output / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Verified and exported {len(SHOTS)} PNGs to {args.output}")


if __name__ == "__main__":
    main()
