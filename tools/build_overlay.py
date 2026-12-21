# tools/build_overlay.py
from pathlib import Path
import argparse
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def build_overlay(sdk: Path):
    jars = list((sdk / "platforms").glob("android-*/android.jar"))
    if not jars:
        raise RuntimeError("Android SDK platform android.jar is required; pass --sdk")
    android = max(jars, key=lambda f: int(re.search(r"android-(\d+)", str(f)).group(1)))
    d8s = list((sdk / "build-tools").glob("*/lib/d8.jar"))
    if not d8s:
        raise RuntimeError("Android SDK D8 is required; pass --sdk")
    d8 = max(d8s, key=lambda f: tuple(int(v) for v in re.findall(r"\d+", f.parent.parent.name)))
    javac = shutil.which("javac")
    java = shutil.which("java")
    if not javac or not java:
        raise RuntimeError("JDK javac and java must be on PATH")

    classes = ROOT / "build/overlay/classes"
    dex = ROOT / "build/overlay/dex"
    if classes.exists():
        shutil.rmtree(classes)
    if dex.exists():
        shutil.rmtree(dex)
    classes.mkdir(parents=True, exist_ok=True)
    dex.mkdir(parents=True, exist_ok=True)

    java_files = [str(f) for f in (ROOT / "jni/overlay-java").rglob("*.java")]
    subprocess.run([javac, "--release", "8", "-encoding", "UTF-8", "-cp", str(android), "-d", str(classes)] + java_files, check=True)
    class_files = [str(f) for f in classes.rglob("*.class")]
    subprocess.run([java, "-cp", str(d8), "com.android.tools.r8.D8", "--release", "--min-api", "26", "--lib", str(android), "--output", str(dex)] + class_files, check=True)

    blob = (dex / "classes.dex").read_bytes()
    assert blob.startswith(b"dex\n")
    generated = ROOT / "jni/generated"
    generated.mkdir(parents=True, exist_ok=True)
    text = "#pragma once\n#include <cstddef>\nalignas(8) static const unsigned char kOverlayDex[] = {\n"
    text += "\n".join(",".join(f"0x{v:02x}" for v in blob[i : i + 16]) + "," for i in range(0, len(blob), 16)) + "\n};\n"
    (generated / "overlay_dex.hpp").write_bytes(text.encode("utf-8"))
    print(f"Built overlay_dex.hpp ({len(blob)} bytes dex)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--sdk", required=True, type=Path)
    args = parser.parse_args()
    build_overlay(args.sdk.resolve())
