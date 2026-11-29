#!/usr/bin/env python3
"""The Linux packaging files (plan §13.2 "Packaging"): the .desktop file and the udev rule example pass their
validators (when installed), and packaging/linux/make-appdir.sh lays out an AppDir whose AppRun starts the program."""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
build = pathlib.Path(os.environ.get("APP_BINARY_DIR", root / "build" / "linux-clang"))
packaging = root / "packaging" / "linux"
failures = []

desktop = packaging / "freesp16.desktop"
if shutil.which("desktop-file-validate"):
    r = subprocess.run(["desktop-file-validate", str(desktop)], capture_output=True, text=True)
    if r.returncode != 0 or r.stdout.strip():
        failures.append(f"desktop-file-validate: {r.stdout}{r.stderr}")
entries = dict(line.split("=", 1) for line in desktop.read_text(encoding="utf-8").splitlines() if "=" in line)
if entries.get("Exec", "").split()[0] != "freesp16" or entries.get("Icon") != "freesp16":
    failures.append("the .desktop file must start freesp16 with the freesp16 icon")

rules = packaging / "70-freesp16-midi.rules"
if shutil.which("udevadm") and subprocess.run(["udevadm", "verify", "--help"], capture_output=True).returncode == 0:
    r = subprocess.run(["udevadm", "verify", str(rules)], capture_output=True, text=True)
    if r.returncode != 0:
        failures.append(f"udevadm verify: {r.stdout}{r.stderr}")

program = build / "src" / "app" / "freesp16"
if not program.exists():
    print("the app is not built: AppDir check skipped")
    if failures:
        print("\n".join(failures))
        sys.exit(1)
    sys.exit(77)

with tempfile.TemporaryDirectory() as d:
    appdir = pathlib.Path(d) / "freesp16.AppDir"
    r = subprocess.run(["sh", str(packaging / "make-appdir.sh"), str(build), str(appdir)], capture_output=True,
                       text=True)
    if r.returncode != 0:
        failures.append(f"make-appdir.sh failed: {r.stderr}")
    else:
        for rel in ["AppRun", "freesp16.desktop", "freesp16.png", "usr/bin/freesp16",
                    "usr/share/applications/freesp16.desktop", "usr/share/icons/hicolor/512x512/apps/freesp16.png",
                    "usr/share/freesp16/resources/atlas", "usr/share/freesp16/resources/controllers"]:
            if not (appdir / rel).exists():
                failures.append(f"AppDir lacks {rel}")
        if not os.access(appdir / "AppRun", os.X_OK):
            failures.append("AppRun is not executable")
        r = subprocess.run([str(appdir / "AppRun"), "--help"], capture_output=True, text=True, timeout=30)
        if r.returncode != 0 or "audio_device" not in r.stdout:
            failures.append(f"AppRun --help: exit {r.returncode}, {r.stderr}")

if failures:
    print("\n".join(failures))
    sys.exit(1)
print("ok")
