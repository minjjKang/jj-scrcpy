"""Bootstrap a self-contained Windows x64 C11 toolchain for building scrcpy v5.2."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import venv
import zipfile


REPOSITORY_DIRECTORY = Path(__file__).resolve().parents[1]

PACKAGES = {
    "w64devkit": {
        "version": "2.9.1",
        "filename": "w64devkit-x64-2.9.1.7z.exe",
        "url": "https://github.com/skeeto/w64devkit/releases/download/v2.9.1/w64devkit-x64-2.9.1.7z.exe",
        "sha256": "9208c19755cd4964b7915b9afcf02c66d493a4c870c4b3e83f6c538d9c1237a5",
    },
    "meson": {
        "version": "1.12.0",
        "filename": "meson-1.12.0-py3-none-any.whl",
        "url": "https://files.pythonhosted.org/packages/07/68/b0117422eb0a46d9d8d9e328f0c5b5c835179bfc058688bca35c90c89eba/meson-1.12.0-py3-none-any.whl",
        "sha256": "71f133147fa0fcfe8f4df49fa1045771064947834538409e5d97b3613aac8b4e",
    },
    "ninja": {
        "version": "1.13.2",
        "filename": "ninja-win.zip",
        "url": "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip",
        "sha256": "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65",
    },
    "sdl": {
        "version": "3.4.22",
        "filename": "SDL3-devel-3.4.22-mingw.zip",
        "url": "https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-devel-3.4.22-mingw.zip",
        "sha256": "18ae5d4d6fd5ee3d2f1b1333d317f849a3e0ac4dc1c607e2d8adc20a652ad24f",
    },
    "ffmpegSource": {
        "version": "9.1",
        "filename": "ffmpeg-9.1.tar.xz",
        "url": "https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz",
        "sha256": "1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433",
    },
    "scrcpyRuntime": {
        "version": "5.2",
        "filename": "scrcpy-win64-v5.2.zip",
        "url": "https://github.com/Genymobile/scrcpy/releases/download/v5.2/scrcpy-win64-v5.2.zip",
        "sha256_url": "https://github.com/Genymobile/scrcpy/releases/download/v5.2/SHA256SUMS.txt",
    },
}


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def fetch_expected_sha256(package: dict[str, str]) -> str:
    if "sha256" in package:
        return package["sha256"].lower()
    req = urllib.request.Request(package["sha256_url"], headers={"User-Agent": "scrcpy-tray-bootstrap"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        text = resp.read().decode("utf-8")
    target = package["filename"]
    for line in text.splitlines():
        parts = line.strip().split()
        if len(parts) >= 2 and parts[-1].lstrip("*") == target:
            return parts[0].lower()
    raise RuntimeError(f"SHA-256 entry for {target} not found in {package['sha256_url']}")


def download_verified(package: dict[str, str], directory: Path) -> tuple[Path, str]:
    destination = directory / package["filename"]
    expected_hash = fetch_expected_sha256(package)

    if destination.exists():
        actual = file_sha256(destination)
        if actual != expected_hash:
            raise RuntimeError(f"Cached archive SHA-256 mismatch for {destination}: {actual} != {expected_hash}")
        print(f"[cache] {destination.name}")
        return destination, expected_hash

    tmp = destination.with_name(destination.name + ".partial")
    tmp.unlink(missing_ok=True)
    print(f"[download] {package['url']}")
    try:
        req = urllib.request.Request(package["url"], headers={"User-Agent": "scrcpy-tray-bootstrap"})
        with urllib.request.urlopen(req, timeout=180) as response:
            with tmp.open("wb") as output:
                shutil.copyfileobj(response, output)
        actual = file_sha256(tmp)
        if actual != expected_hash:
            raise RuntimeError(f"Downloaded archive SHA-256 mismatch for {destination.name}: {actual} != {expected_hash}")
        tmp.replace(destination)
    except Exception:
        tmp.unlink(missing_ok=True)
        raise

    return destination, expected_hash


def ensure_clean_extraction(destination: Path, expected_hash: str) -> bool:
    marker = destination / ".archive-sha256"
    if marker.exists() and marker.read_text(encoding="ascii").strip() == expected_hash:
        return False
    if destination.exists():
        shutil.rmtree(destination)
    return True


def extract_zip(archive_path: Path, destination: Path, expected_hash: str) -> None:
    if not ensure_clean_extraction(destination, expected_hash):
        return
    print(f"[extract] {archive_path.name} -> {destination}")
    destination.mkdir(parents=True, exist_ok=True)
    resolved_dest = destination.resolve()
    with zipfile.ZipFile(archive_path) as archive:
        for member in archive.infolist():
            member_path = (destination / member.filename).resolve()
            if not member_path.is_relative_to(resolved_dest):
                raise RuntimeError(f"Unsafe path in archive: {member.filename}")
        archive.extractall(destination)
    (destination / ".archive-sha256").write_text(expected_hash, encoding="ascii")


def extract_ffmpeg(archive_path: Path, directory: Path, expected_hash: str) -> Path:
    version = PACKAGES["ffmpegSource"]["version"]
    destination = directory / f"ffmpeg-{version}"
    if not ensure_clean_extraction(destination, expected_hash):
        return destination
    print(f"[extract] {archive_path.name} -> {destination}")
    with tarfile.open(archive_path) as archive:
        archive.extractall(directory, filter="data")
    (destination / ".archive-sha256").write_text(expected_hash, encoding="ascii")
    return destination


def extract_w64devkit(archive_path: Path, directory: Path, expected_hash: str) -> Path:
    destination = directory / "w64devkit"
    if ensure_clean_extraction(destination, expected_hash):
        print(f"[extract] {archive_path.name} -> {destination}")
        subprocess.run([str(archive_path), "-y", f"-o{directory}"], check=True)
        (destination / ".archive-sha256").write_text(expected_hash, encoding="ascii")
    return destination


def install_meson(archive_path: Path, directory: Path) -> Path:
    env_dir = directory / "python"
    meson_exe = env_dir / "Scripts/meson.exe"
    expected_ver = PACKAGES["meson"]["version"]

    if meson_exe.exists():
        res = subprocess.run([str(meson_exe), "--version"], capture_output=True, text=True)
        if res.returncode == 0 and res.stdout.strip() == expected_ver:
            return meson_exe

    if not env_dir.exists():
        print(f"[venv] creating {env_dir}")
        venv.EnvBuilder(with_pip=True).create(env_dir)

    py_exe = env_dir / "Scripts/python.exe"
    print(f"[pip] installing {archive_path.name}")
    subprocess.run([str(py_exe), "-m", "pip", "install", "--no-index", "--no-deps", "--force-reinstall", str(archive_path)], check=True)
    return meson_exe


def configure_ffmpeg_headers(source_directory: Path, toolchain_directory: Path) -> None:
    marker = source_directory / ".native-headers-configured"
    if marker.exists():
        return
    print("[configure] generating FFmpeg public headers")
    tmp_dir = toolchain_directory / "tmp"
    tmp_dir.mkdir(exist_ok=True)
    env = os.environ.copy()
    env["TMPDIR"] = "../tmp"
    shell = toolchain_directory / "w64devkit/bin/sh.exe"
    command = (
        'export PATH="../w64devkit/bin:$PATH"; '
        "./configure --target-os=mingw32 --arch=x86_64 --cc=gcc "
        "--disable-everything --disable-programs --disable-doc "
        "--disable-autodetect --disable-x86asm --disable-static --enable-shared "
        "--enable-d3d11va"
    )
    subprocess.run([str(shell), "-c", command], cwd=source_directory, env=env, check=True)
    marker.write_text(f"FFmpeg {PACKAGES['ffmpegSource']['version']} headers configured for MinGW x64\n", encoding="ascii")


def parse_ffmpeg_header_version(header_path: Path, prefix: str) -> str:
    text = header_path.read_text(encoding="utf-8")
    major = re.search(rf"#define\s+{prefix}_VERSION_MAJOR\s+(\d+)", text)
    minor = re.search(rf"#define\s+{prefix}_VERSION_MINOR\s+(\d+)", text)
    micro = re.search(rf"#define\s+{prefix}_VERSION_MICRO\s+(\d+)", text)
    if not (major and minor and micro):
        raise RuntimeError(f"Could not parse version macros from {header_path}")
    return f"{major.group(1)}.{minor.group(1)}.{micro.group(1)}"


def detect_dll_stem(runtime_dir: Path, prefix: str) -> str:
    matches = sorted(runtime_dir.glob(f"{prefix}-*.dll"))
    if not matches:
        raise RuntimeError(f"Could not find {prefix}-*.dll in {runtime_dir}")
    return matches[0].stem


def write_build_configuration(toolchain_directory: Path, runtime_directory: Path, meson_executable: Path) -> Path:
    ffmpeg_dir = toolchain_directory / f"ffmpeg-{PACKAGES['ffmpegSource']['version']}"
    compiler_bin = toolchain_directory / "w64devkit/bin"
    pkg_dir = toolchain_directory / "pkgconfig"
    pkg_dir.mkdir(exist_ok=True)

    ffmpeg_specs = [
        ("libavformat", "avformat", "LIBAVFORMAT"),
        ("libavcodec", "avcodec", "LIBAVCODEC"),
        ("libavutil", "avutil", "LIBAVUTIL"),
        ("libswresample", "swresample", "LIBSWRESAMPLE"),
    ]
    detected = {}
    for pc_name, dll_prefix, macro_prefix in ffmpeg_specs:
        version_hdr = ffmpeg_dir / pc_name / ("version_major.h" if False else "version.h")
        major_hdr = ffmpeg_dir / pc_name / "version_major.h"
        ver_text = version_hdr.read_text(encoding="utf-8")
        if major_hdr.exists():
            ver_text += "\n" + major_hdr.read_text(encoding="utf-8")
        major = re.search(rf"#define\s+{macro_prefix}_VERSION_MAJOR\s+(\d+)", ver_text)
        minor = re.search(rf"#define\s+{macro_prefix}_VERSION_MINOR\s+(\d+)", ver_text)
        micro = re.search(rf"#define\s+{macro_prefix}_VERSION_MICRO\s+(\d+)", ver_text)
        if not (major and minor and micro):
            raise RuntimeError(f"Could not parse {macro_prefix} version in {ffmpeg_dir / pc_name}")
        version = f"{major.group(1)}.{minor.group(1)}.{micro.group(1)}"
        dll_stem = detect_dll_stem(runtime_directory, dll_prefix)
        detected[pc_name] = {"version": version, "dll": f"{dll_stem}.dll"}
        lines = [
            f"Name: {pc_name}",
            f"Description: FFmpeg {PACKAGES['ffmpegSource']['version']} headers linked to scrcpy v{PACKAGES['scrcpyRuntime']['version']} runtime",
            f"Version: {version}",
            f'Libs: -L"{runtime_directory.as_posix()}" -l{dll_stem}',
            f'Cflags: -I"{ffmpeg_dir.as_posix()}"',
        ]
        (pkg_dir / f"{pc_name}.pc").write_text("\n".join(lines) + "\n", encoding="utf-8")

    sdl_ver = PACKAGES["sdl"]["version"]
    sdl_headers = toolchain_directory / f"sdl-release/SDL3-{sdl_ver}/x86_64-w64-mingw32/include"
    if not (runtime_directory / "SDL3.dll").exists():
        raise RuntimeError(f"SDL3.dll not found in {runtime_directory}")
    sdl_lines = [
        "Name: sdl3",
        f"Description: SDL {sdl_ver} headers linked to scrcpy v{PACKAGES['scrcpyRuntime']['version']} runtime",
        f"Version: {sdl_ver}",
        f'Libs: -L"{runtime_directory.as_posix()}" -lSDL3',
        f'Cflags: -I"{sdl_headers.as_posix()}"',
    ]
    (pkg_dir / "sdl3.pc").write_text("\n".join(sdl_lines) + "\n", encoding="utf-8")

    cfg = {
        "compiler": str(compiler_bin / "gcc.exe"),
        "archiver": str(compiler_bin / "ar.exe"),
        "windres": str(compiler_bin / "windres.exe"),
        "objdump": str(compiler_bin / "objdump.exe"),
        "pkgConfig": str(compiler_bin / "pkg-config.exe"),
        "meson": str(meson_executable),
        "ninja": str(toolchain_directory / "ninja-release/ninja.exe"),
        "pkgConfigDirectories": [str(pkg_dir)],
        "compilerBinDirectory": str(compiler_bin),
        "runtimeDirectory": str(runtime_directory),
        "ffmpeg": detected,
        "sdl": {"version": sdl_ver, "dll": "SDL3.dll"},
    }
    cfg_path = toolchain_directory / "build.local.json"
    cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
    return cfg_path


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache-directory", type=Path, default=REPOSITORY_DIRECTORY / ".toolchain")
    args = parser.parse_args()

    if sys.platform != "win32":
        raise RuntimeError("Windows host is required.")
    if platform.machine().lower() not in {"amd64", "x86_64"}:
        raise RuntimeError(f"Windows x64 is required; found {platform.machine()}.")
    if sys.version_info < (3, 10):
        raise RuntimeError(f"Python >= 3.10 is required; found {sys.version}.")

    tc_dir = args.cache_directory.resolve()
    dl_dir = tc_dir / "downloads"
    dl_dir.mkdir(parents=True, exist_ok=True)

    downloaded: dict[str, tuple[Path, str]] = {}
    for name, pkg in PACKAGES.items():
        downloaded[name] = download_verified(pkg, dl_dir)

    extract_w64devkit(downloaded["w64devkit"][0], tc_dir, downloaded["w64devkit"][1])
    extract_zip(downloaded["ninja"][0], tc_dir / "ninja-release", downloaded["ninja"][1])
    extract_zip(downloaded["sdl"][0], tc_dir / "sdl-release", downloaded["sdl"][1])
    extract_zip(downloaded["scrcpyRuntime"][0], tc_dir / "scrcpy-release", downloaded["scrcpyRuntime"][1])
    ffmpeg_dir = extract_ffmpeg(downloaded["ffmpegSource"][0], tc_dir, downloaded["ffmpegSource"][1])
    configure_ffmpeg_headers(ffmpeg_dir, tc_dir)
    meson_exe = install_meson(downloaded["meson"][0], tc_dir)

    runtime_dir = tc_dir / f"scrcpy-release/scrcpy-win64-v{PACKAGES['scrcpyRuntime']['version']}"
    if not runtime_dir.is_dir():
        candidates = [p for p in (tc_dir / "scrcpy-release").iterdir() if p.is_dir()]
        if len(candidates) == 1:
            runtime_dir = candidates[0]
        else:
            raise RuntimeError(f"Could not locate extracted scrcpy runtime under {tc_dir / 'scrcpy-release'}")

    cfg_path = write_build_configuration(tc_dir, runtime_dir, meson_exe)
    print(f"[done] build config: {cfg_path}")
    print(f"[done] runtime dir : {runtime_dir}")


if __name__ == "__main__":
    main()
