"""Build and test the Windows package from pinned public dependencies (Python 3.11+)."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import configparser
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import urllib.request
import zipfile


ROOT = Path(__file__).resolve().parents[1]
VOICES = "https://huggingface.co/rhasspy/piper-voices/resolve/v1.0.0/de/de_DE"
ENGLISH = ("https://huggingface.co/rhasspy/piper-voices/resolve/"
           "bae641dcb5a608cff81ccaf7ff018baaca1a33e1/en/en_US/ljspeech/medium")
ASSETS = {
    "en_US-ljspeech-medium.onnx": (f"{ENGLISH}/en_US-ljspeech-medium.onnx",
                                  "6f52a751e2349abe7a76735eb09dc1875298c77ea2342ffd2fef79ff81b87f22"),
    "en_US-ljspeech-medium.onnx.json": (f"{ENGLISH}/en_US-ljspeech-medium.onnx.json",
                                       "141d612cc0a95ed7efc1ca936b845c2364967f2e9217c5dbfcf69fc4d6c65860"),
    "LJ-Speech-MODEL_CARD.txt": (f"{ENGLISH}/MODEL_CARD",
                                 "fbee1529c89d36b3fe76d7e9f3f832dce17f44900a52d76a9bda735654766b4d"),
    "sdk.zip": ("https://codeload.github.com/teamspeak/ts3client-pluginsdk/zip/refs/tags/26",
                "f4e8a8bf4129f3cf7b1c11df66fcde39290ef4c6334fb59d50863b740baabc33"),
    "world.zip": ("https://codeload.github.com/mmorise/World/zip/c794856b537758a3d300757db2e5e31685a822c2",
                  "d729f7ce3db8dd8f471eb270b02df9430b5493623e0ff72e00bfc28fffecfe29"),
    "compiler.zip": ("https://github.com/mstorsjo/llvm-mingw/releases/download/20250613/llvm-mingw-20250613-ucrt-x86_64.zip",
                     "45145c035d9246e1de16f1873aa9afa863d93909f4a8f363e2eb38a04031d3c3"),
    "sqlite.zip": ("https://www.sqlite.org/2025/sqlite-amalgamation-3500400.zip",
                   "1d3049dd0f830a025a53105fc79fd2ab9431aea99e137809d064d8ee8356b032"),
    "runtime.zip": ("https://github.com/rhasspy/piper/releases/download/2023.11.14-2/piper_windows_amd64.zip",
                    "f3c58906402b24f3a96d92145f58acba6d86c9b5db896d207f78dc80811efcea"),
    "espeak-ng-source.zip": ("https://codeload.github.com/rhasspy/espeak-ng/zip/0f65aa301e0d6bae5e172cc74197d32a6182200f",
                             "150fc955926a084a77ebe25c9e8287bde2e2a17bbf9b23a25c147b556837949f"),
    "onnxruntime_ThirdPartyNotices.txt": ("https://raw.githubusercontent.com/microsoft/onnxruntime/v1.14.1/ThirdPartyNotices.txt",
                                         "cc63920441c5681cfb1663caf1de1858349b517fc1bed9ca669a85bc526cd13e"),
    "voice.onnx": (f"{VOICES}/thorsten/medium/de_DE-thorsten-medium.onnx",
                   "7e64762d8e5118bb578f2eea6207e1a35a8e0c30595010b666f983fc87bb7819"),
    "voice.onnx.json": (f"{VOICES}/thorsten/medium/de_DE-thorsten-medium.onnx.json",
                        "974adee790533adb273a1ac88f49027d2a1b8f0f2cf4905954a4791e79264e85"),
    "karlsson.onnx": (f"{VOICES}/karlsson/low/de_DE-karlsson-low.onnx",
                     "f9793bf7e461a472b3916cf260774bfc9812e9eb72601b147ed649d01064e8fe"),
    "karlsson.onnx.json": (f"{VOICES}/karlsson/low/de_DE-karlsson-low.onnx.json",
                          "3b2095adbfeede316f22007a0a09d4bfc25514b7189850740b06800a6cfb9838"),
}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def fetch(cache, name):
    url, expected = ASSETS[name]
    target = cache / name
    if target.is_file() and digest(target) == expected:
        return
    for attempt in range(3):
        try:
            request = urllib.request.Request(url, headers={"User-Agent": "TS3-Kanalansage-release"})
            with tempfile.NamedTemporaryFile(dir=cache, delete=False) as dest:
                temp = Path(dest.name)
                try:
                    with urllib.request.urlopen(request, timeout=180) as source:
                        shutil.copyfileobj(source, dest)
                finally:
                    dest.close()
            if digest(temp) != expected:
                raise ValueError(f"Checksum mismatch: {name}")
            temp.replace(target)
            return
        except (OSError, ValueError):
            if attempt == 2:
                raise
            time.sleep(2 ** attempt)
        finally:
            if "temp" in locals():
                temp.unlink(missing_ok=True)


def package(cache, output, work):
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(lambda name: fetch(cache, name), ASSETS))
    stage = work / "package"
    plugins = stage / "plugins"
    data = plugins / "kanalansage"
    notices = data / "lizenzen"
    shutil.copytree(ROOT / "third_party/notices", notices)
    shutil.copyfile(ROOT / "Komponenten.txt", notices / "Komponenten.txt")
    shutil.copyfile(cache / "LJ-Speech-MODEL_CARD.txt", notices / "LJ-Speech.txt")
    for name in ["espeak-ng-source.zip", "onnxruntime_ThirdPartyNotices.txt"]:
        shutil.copyfile(cache / name, notices / name)
    shutil.copyfile(ROOT / "package.ini", stage / "package.ini")
    shutil.copyfile(ROOT / "Liesmich.txt", data / "Liesmich.txt")
    (data / "stimmen").mkdir()
    for suffix in [".onnx", ".onnx.json"]:
        english = "en_US-ljspeech-medium" + suffix
        shutil.copyfile(cache / english, data / "stimmen" / english)
        shutil.copyfile(cache / ("voice" + suffix), data / ("voice" + suffix))
        shutil.copyfile(cache / ("karlsson" + suffix), data / "stimmen" / ("karlsson" + suffix))
    with zipfile.ZipFile(cache / "runtime.zip") as runtime:
        for item in runtime.infolist():
            path = Path(item.filename).relative_to("piper")
            if item.is_dir() or not (path.parts[0] == "espeak-ng-data" or path.suffix == ".dll" or path.name == "piper.exe"):
                continue
            target = data / path
            target.parent.mkdir(parents=True, exist_ok=True)
            with runtime.open(item) as source, target.open("wb") as dest:
                shutil.copyfileobj(source, dest)
    roots = {}
    for tool in ["compiler", "world", "sdk", "sqlite"]:
        location = work / tool
        with zipfile.ZipFile(cache / (tool + ".zip")) as archive:
            archive.extractall(location)
        roots[tool], = location.iterdir()
    subprocess.run(["pwsh", "-NoProfile", "-File", str(ROOT / "build.ps1"),
                    "-Sdk", str(roots["sdk"]), "-WorldSource", str(roots["world"]), "-SqliteSource", str(roots["sqlite"]),
                    "-Compiler", str(roots["compiler"] / "bin/x86_64-w64-mingw32-g++.exe"),
                    "-PluginDirectory", str(plugins), "-Test"], check=True)
    config = configparser.ConfigParser(interpolation=None)
    config.read_string("[package]\n" + (ROOT / "package.ini").read_text(encoding="utf-8-sig"))
    version = config["package"]["Version"]
    target = output / f"TS3-Kanalansage-{version}-Win64.ts3_plugin"
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED, compresslevel=5) as archive:
        for p in sorted(stage.rglob("*")):
            if p.is_file():
                info = zipfile.ZipInfo(p.relative_to(stage).as_posix(), (2020, 1, 1, 0, 0, 0))
                info.compress_type = zipfile.ZIP_DEFLATED
                with p.open("rb") as source, archive.open(info, "w") as dest:
                    shutil.copyfileobj(source, dest)
    with zipfile.ZipFile(target) as archive:
        if archive.testzip() is not None:
            raise RuntimeError("Invalid TeamSpeak package")
    print(target.name, digest(target), flush=True)


if __name__ == "__main__":
    args = argparse.ArgumentParser()
    args.add_argument("--cache", type=Path, default=Path(tempfile.gettempdir()) / "TS3-Kanalansage-Buildcache")
    args.add_argument("--output", type=Path, default=ROOT / "Release")
    options = args.parse_args()
    options.cache.mkdir(parents=True, exist_ok=True)
    options.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="TS3-Paket-") as work:
        package(options.cache.resolve(), options.output.resolve(), Path(work))
