#!/usr/bin/env python3
"""把 build/juying.exe 打成一个可安装的 JuYing-Setup-x.y.z.exe。

做法：把程序本体作为 RCDATA 资源塞进安装器（tools/setup.cpp），
再用 rc.exe 编资源、cl.exe 链接。需要 MSVC 环境（CI 里由
ilammy/msvc-dev-cmd 提供；本机用 vcvars64）。

用法：
  python tools/make_installer.py --exe build/juying.exe --out dist \
      [--icon res/app.ico] [--version 0.2.0]
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def read_version() -> str:
    text = (ROOT / "src" / "version.h").read_text(encoding="utf-8")
    m = re.search(r'JY_VERSION\s+"([^"]+)"', text)
    return m.group(1) if m else "0.0.0"


def run(cmd: list[str], cwd: Path) -> None:
    print("[installer]", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=str(cwd), check=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default="build/juying.exe")
    ap.add_argument("--out", default="dist")
    ap.add_argument("--icon", default="res/app.ico")
    ap.add_argument("--version", default=read_version())
    args = ap.parse_args()

    exe = (ROOT / args.exe).resolve()
    icon = (ROOT / args.icon).resolve()
    out_dir = (ROOT / args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    if not exe.exists():
        print(f"[installer] 找不到 {exe}，先构建程序", file=sys.stderr)
        return 1

    out = out_dir / f"JuYing-Setup-{args.version}-x64.exe"
    with tempfile.TemporaryDirectory() as tmp:
        tmpdir = Path(tmp)
        rc_file = tmpdir / "setup.rc"
        # 资源：1 图标 / 2 程序本体
        # rc 把反斜杠当转义（D://a//juying 里的 \j 会被吃掉），统一写正斜杠
        rc_file.write_text(
            f'#pragma code_page(65001)\n'
            f'1 ICON "{icon.as_posix()}"\n'
            f'2 RCDATA "{exe.as_posix()}"\n',
            encoding="utf-8-sig",
        )
        source = ROOT / "tools" / "setup.cpp"
        if shutil.which("cl") and shutil.which("rc"):
            res = tmpdir / "setup.res"
            run(["rc", "/nologo", "/fo", str(res), str(rc_file)], tmpdir)
            obj = tmpdir / "setup.obj"
            run(
                [
                    "cl", "/nologo", "/MT", "/O2", "/EHsc", "/utf-8", "/W3", "/std:c++17",
                    "/DUNICODE", "/D_UNICODE",
                    f"/I{ROOT / 'src'}",
                    "/c", str(source), f"/Fo{obj}",
                ],
                tmpdir,
            )
            run(
                [
                    "link", "/nologo", f"/OUT:{out}", "/SUBSYSTEM:WINDOWS",
                    str(obj), str(res),
                    "user32.lib", "shell32.lib", "ole32.lib", "advapi32.lib", "uuid.lib",
                ],
                tmpdir,
            )
        elif shutil.which("g++") and shutil.which("windres"):
            res_obj = tmpdir / "setup_res.o"
            run(["windres", "-c", "65001", str(rc_file), "-O", "coff", "-o", str(res_obj)], tmpdir)
            run(
                [
                    "g++", "-std=c++17", "-O2", "-municode", "-mwindows",
                    "-DUNICODE", "-D_UNICODE",
                    f"-I{ROOT / 'src'}",
                    str(source), str(res_obj),
                    "-static", "-static-libgcc", "-static-libstdc++",
                    "-o", str(out),
                    "-luser32", "-lshell32", "-lole32", "-ladvapi32", "-luuid",
                ],
                tmpdir,
            )
        else:
            print("[installer] 需要 MSVC (cl/rc) 或 MinGW (g++/windres)", file=sys.stderr)
            return 1

    print(f"[installer] {out} ({out.stat().st_size // 1024} KB)", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
