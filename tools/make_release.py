#!/usr/bin/env python3
"""
Build the firmware images for a GitHub release - one release carries every board.

    python tools/make_release.py              -> all boards (the default; their FIRMWARE_VERSION must match)
    python tools/make_release.py --board s3   -> ESP32-S3 (ES3C28P) only
    python tools/make_release.py --board p4   -> ESP32-P4 (JC4880P443C, firmware-p4/) only
    python tools/make_release.py --board xh-s3e-ai | xmini-c3   -> one of the OLED mini boards only (wiki 22)

    ESP32-S3: dist/PersonalAIBot-ESP32-v<ver>-factory.bin     (+ .sha256)
              dist/PersonalAIBot-ESP32-v<ver>-app.bin         (+ .sha256)
    ESP32-P4: dist/PersonalAIBot-ESP32-v<ver>-factory-p4.bin  (+ .sha256)
              dist/PersonalAIBot-ESP32-v<ver>-app-p4.bin      (+ .sha256)
    XH-S3E-AI / Xmini-C3: ...-factory-xh-s3e-ai.bin / -app-xh-s3e-ai.bin, ...-factory-xmini-c3.bin / -app-xmini-c3.bin

The other boards' names never end in "-app.bin" / "-factory.bin": an S3 (also one on an older firmware) and older
phone apps never take them, and each looks for its own (OTA_ASSET_VARIANT in its src/app/AppConfig.h). The XH-S3E-AI
is an ESP32-S3 as well: the ES3C28P's image would install there and run with the wrong pins and screen.

The app image (the application alone, for the next OTA slot) is what a board downloads when it
updates itself (src/system/OtaUpdater.cpp): its settings and memory stay. With a release key in
src/app/OtaPublicKey.h (tools/ota_keygen.py) it is also signed: dist/...-app.bin.sig (ECDSA P-256,
base64 DER), which boards built with that key require (the P4: firmware-p4/src/app/OtaPublicKey.h).

The factory image (bootloader + partition table + boot_app0 + app + the ESP-SR wake word models in the "model"
partition, merged at 0x0 - the P4's bootloader sits at 0x2000, the bytes before it are 0xFF) can be flashed by
anyone without PlatformIO, e.g. with https://espressif.github.io/esptool-js/ (offset 0x0) or
    esptool.py --chip esp32s3 write_flash 0x0 PersonalAIBot-ESP32-v<ver>-factory.bin
    esptool.py --chip esp32p4 write_flash 0x0 PersonalAIBot-ESP32-v<ver>-factory-p4.bin

Safety: refuses to build while include/secrets.h holds real values (they would be compiled into the
image) and scans the result for API-key-like strings. Wi-Fi / API key are entered on the device.
"""

from __future__ import annotations

import base64
import csv
import hashlib
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"
PLACEHOLDERS = {"", "YourWiFiName", "YourWiFiPassword", "your-gemini-api-key-here"}
KEY_RE = re.compile(rb"AIza[0-9A-Za-z_\-]{30,}|AQ\.[A-Za-z0-9_\-]{30,}")


@dataclass(frozen=True)
class Board:
    key: str          # --board
    project: Path     # the PlatformIO project
    env: str
    chip: str         # esptool --chip
    bootloader: str   # its offset
    suffix: str       # in the file names: "" (S3) / "-p4"
    flash_args: tuple
    source: Path | None = None  # T273: where src/ + include/ are when the project borrows them (firmware-s31 -> ROOT)

    @property
    def build(self) -> Path:
        return self.project / ".pio" / "build" / self.env

    @property
    def src_root(self) -> Path:
        return self.source or self.project

    @property
    def core(self) -> Path:
        """the PlatformIO core the project builds with: its platformio.ini's core_dir (T273: firmware-s31's Arduino 4.0
        core lives outside the repo, E:/APP-JARVIS/.pio-core-s31) or ~/.platformio (its esptool must know the chip,
        its boot_app0 is the one the build used)"""
        ini = (self.project / "platformio.ini").read_text(encoding="utf-8")
        m = re.search(r"^core_dir\s*=\s*(\S+)", ini, re.M)
        if m:
            own = (self.project / m.group(1)).resolve()
            if own.is_dir():
                return own
        return Path.home() / ".platformio"

    def version(self) -> str:
        text = (self.src_root / "src" / "app" / "AppConfig.h").read_text(encoding="utf-8")
        return re.search(r'FIRMWARE_VERSION\s+"([^"]+)"', text).group(1)

    def files(self, ver: str) -> tuple[Path, Path]:
        """(factory, app) in dist/"""
        return (DIST / f"PersonalAIBot-ESP32-v{ver}-factory{self.suffix}.bin",
                DIST / f"PersonalAIBot-ESP32-v{ver}-app{self.suffix}.bin")


BOARDS = {
    # the ES3C28P (2.8"). T271: no board has the car dash / Smart Gauge any more (the BLE OBD env "esp32s3-ble", the
    # release from T118 to T191, is gone too; the last source with it: the local branch `smart-gauge`)
    "s3": Board("s3", ROOT, "esp32s3", "esp32s3", "0x0", "",
                ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # rev v3.x boards (the user's is v3.2, T147); the bootloader keeps its own flash settings
    "p4": Board("p4", ROOT / "firmware-p4", "esp32p4-r3", "esp32p4", "0x2000", "-p4",
                ("--flash-mode", "keep", "--flash-freq", "keep", "--flash-size", "16MB")),
    # T205: LCDWIKI ES3C35P (3.5" ST77922 QSPI) - the same source as "s3", env es3c35p (wiki 25); its own files
    "es3c35p": Board("es3c35p", ROOT, "es3c35p", "esp32s3", "0x0", "-es3c35p",
                     ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # T221: Guition JC3248W535 (3.5" AXS15231B QSPI, no codec) - the same source as "s3", env jc3248w535 (wiki 26)
    "jc3248w535": Board("jc3248w535", ROOT, "jc3248w535", "esp32s3", "0x0", "-jc3248w535",
                        ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # T230: Waveshare ESP32-S3-Touch-LCD-1.54 (240x240 ST7789, ES8311 + ES7210, QMI8658) - the same source as "s3",
    # env ws154 (wiki 27)
    "ws154": Board("ws154", ROOT, "ws154", "esp32s3", "0x0", "-ws154",
                   ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # T233: Seeed SenseCAP Watcher (412x412 round SPD2010, ES8311 + ES7243E, TCA9555, knob) - the same source as "s3",
    # env watcher (wiki 28). 32 MB of flash, used as 16 MB (the same partitions as every S3 board)
    "watcher": Board("watcher", ROOT, "watcher", "esp32s3", "0x0", "-watcher",
                     ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # T244: Spotpear ESP32-S3-LCD-1.54 "muma" (240x240 ST7789, ES8311, touch on some units) - the same source as "s3",
    # env sp154 (wiki 29)
    "sp154": Board("sp154", ROOT, "sp154", "esp32s3", "0x0", "-sp154",
                   ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # T259 / T260: xiaozhi's two camera boards (320x240 ST7789, ES8311 + ES7210) - the ES3C28P's UI, envs zhengchen /
    # chdbox (wiki 30)
    "zhengchen": Board("zhengchen", ROOT, "zhengchen", "esp32s3", "0x0", "-zhengchen",
                       ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    "chdbox": Board("chdbox", ROOT, "chdbox", "esp32s3", "0x0", "-chdbox",
                    ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # the OLED mini boards (wiki 22): their own files, never the ES3C28P's (the XH-S3E-AI is an ESP32-S3 too)
    "xh-s3e-ai": Board("xh-s3e-ai", ROOT / "firmware-s3-mini", "xh-s3e-ai", "esp32s3", "0x0", "-xh-s3e-ai",
                       ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    "xmini-c3": Board("xmini-c3", ROOT / "firmware-c3-mini", "xmini-c3", "esp32c3", "0x0", "-xmini-c3",
                      ("--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB")),
    # T273: Guition JC3636F118C knob (ESP32-S31, 360x360 round ST77916, PDM mic + PCM5100A) - firmware-s31/ with its
    # own copy of src/ + include/ (copied from the S3's, like firmware-p4/) on Arduino 4.0 / IDF 6.1 with its own core
    # (wiki 31). The S31's bootloader sits at 0x2000 (esptool: the first 2 sectors are reserved) - the factory image
    # starts with 0xFF there
    "jc3636f118": Board("jc3636f118", ROOT / "firmware-s31", "jc3636f118", "esp32s31", "0x2000", "-jc3636f118",
                        ("--flash-mode", "keep", "--flash-freq", "keep", "--flash-size", "16MB")),
}


def find_pio() -> str:
    for c in (shutil.which("pio"), shutil.which("platformio"),
              str(Path.home() / ".platformio/penv/Scripts/pio.exe"), str(Path.home() / ".platformio/penv/bin/pio")):
        if c and Path(c).exists():
            return c
    sys.exit("PlatformIO (pio) not found")


def check_secrets_header(board: Board) -> None:
    header = board.src_root / "include" / "secrets.h"
    if not header.exists():
        return
    for name in ("WIFI_SSID", "WIFI_PASSWORD", "GEMINI_API_KEY"):
        m = re.search(rf'^#define\s+{name}\s+"([^"]*)"', header.read_text(encoding="utf-8", errors="replace"), re.M)
        if m and m.group(1) not in PLACEHOLDERS:
            sys.exit(f"{header.relative_to(ROOT)} sets {name}: it would be compiled into the public image.\n"
                     "Rename/remove it (or restore the placeholders) and run again.")


def partitions(board: Board) -> dict[str, tuple[int, int]]:
    """name -> (offset, size) from the project's partition table"""
    ini = (board.project / "platformio.ini").read_text(encoding="utf-8")
    m = re.search(r"^board_build\.partitions\s*=\s*(\S+)", ini, re.M)
    table = board.project / m.group(1) if m else None
    if not table or not table.exists():
        sys.exit(f"no partition table for {board.key}")
    out = {}
    for row in csv.reader(table.read_text(encoding="utf-8").splitlines()):
        cells = [c.strip() for c in row]
        if len(cells) >= 5 and cells[0] and not cells[0].startswith("#"):
            out[cells[0]] = (int(cells[3], 0), int(cells[4], 0))
    return out


def sr_model(board: Board, parts: dict) -> list[str]:
    """[offset, path] of the ESP-SR model pack for the "model" partition (wiki 14), or [] without one.
    Same choice as tools/pio_sr_model.py: models/srmodels.bin (the repo's, for both boards), else the framework's."""
    if "model" not in parts:
        return []
    libs = board.core / "packages/framework-arduinoespressif32-libs" / board.chip / "include"
    if libs.is_dir() and not (libs / "espressif__esp-sr").is_dir():  # T273: the ESP32-S31 (Arduino 4.0) has no ESP-SR
        print(f"[{board.key}] no ESP-SR in the {board.chip} SDK: the model partition stays empty (no wake word)")
        return []
    offset, size = parts["model"]
    pack = ROOT / "models" / "srmodels.bin"
    if not pack.exists():
        pack = board.core / f"packages/framework-arduinoespressif32-libs/{board.chip}/esp_sr/srmodels.bin"
    if not pack.exists():
        sys.exit("The partition table has a model partition but no srmodels.bin was found (wiki 14).")
    if pack.stat().st_size > size:
        sys.exit(f"{pack} does not fit the model partition")
    print(f"[{board.key}] model partition {offset:#x}: {pack.name} ({pack.stat().st_size // 1024} KB, {pack.parent.name})")
    return [hex(offset), str(pack)]


def sign_app(app: Path, board: Board) -> None:
    """<app>.sig for boards that carry the release key (src/app/OtaPublicKey.h); none while there is no key."""
    sig_file = app.parent / (app.name + ".sig")
    sig_file.unlink(missing_ok=True)
    sys.path.insert(0, str(ROOT / "tools"))
    import ota_keygen
    try:
        header = (board.src_root / "src" / "app" / "OtaPublicKey.h").read_text(encoding="utf-8")
        _sign(app, sig_file, ota_keygen, ota_keygen.header_pem(header))
    except ota_keygen.KeygenError as e:
        sys.exit(str(e))


def _sign(app: Path, sig_file: Path, ota_keygen, public: str) -> None:
    if not public:  # signing is optional: boards without a built-in key check sha256 + version marker
        return
    key_path = ota_keygen.key_path()
    if not key_path.exists():
        sys.exit(f"This firmware carries a release key but the private key is not at {key_path}\n"
                 "(set PAB_OTA_SIGNING_KEY, or restore it from your backup): boards would refuse the update.")
    key = ota_keygen.load_private(key_path)
    if ota_keygen.public_pem(key).strip() != public.strip():
        sys.exit(f"{key_path} does not match the public key in OtaPublicKey.h ({app.name})")
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec
    data = app.read_bytes()
    sig = key.sign(data, ec.ECDSA(hashes.SHA256()))  # what OtaVerify.h checks: SHA-256 of the image, DER
    key.public_key().verify(sig, data, ec.ECDSA(hashes.SHA256()))
    sig_file.write_text(base64.b64encode(sig).decode("ascii") + "\n", encoding="ascii")
    print(f"\nOK  {sig_file}  (signed with {key_path.name})")


def esptool_cmd(core: Path | None = None) -> list[str]:
    core = core or Path.home() / ".platformio"
    esptool = core / "packages/tool-esptoolpy/esptool.py"
    # esptool 5 (pioarduino) needs packages (rich_click, ...) that only PlatformIO's own Python has
    penv = next((p for p in (core / "penv/Scripts/python.exe", core / "penv/bin/python",
                             Path.home() / ".platformio/penv/Scripts/python.exe",
                             Path.home() / ".platformio/penv/bin/python") if p.exists()), Path(sys.executable))
    return [str(penv), str(esptool)] if esptool.exists() else [str(penv), "-m", "esptool"]


def build(board: Board, pio: str) -> None:
    check_secrets_header(board)
    subprocess.run([pio, "run", "-e", board.env], cwd=board.project, check=True)
    parts = partitions(board)
    boot_app0 = board.core / "packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin"
    DIST.mkdir(exist_ok=True)
    out, app = board.files(board.version())
    subprocess.run(esptool_cmd(board.core) + ["--chip", board.chip, "merge-bin", "-o", str(out), *board.flash_args,
                    board.bootloader, str(board.build / "bootloader.bin"), "0x8000", str(board.build / "partitions.bin"),
                    "0xe000", str(boot_app0), "0x10000", str(board.build / "firmware.bin")] + sr_model(board, parts),
                   check=True)
    shutil.copyfile(board.build / "firmware.bin", app)  # over-the-air updates (keeps settings)

    # flashed from 0x0 the factory image must end before the memory partition (LittleFS "spiffs"): it would wipe it
    if "spiffs" in parts and out.stat().st_size > parts["spiffs"][0]:
        out.unlink()
        sys.exit(f"{out.name} reaches into the LittleFS partition at {parts['spiffs'][0]:#x}")
    for image in (out, app):
        data = image.read_bytes()
        if KEY_RE.search(data):
            out.unlink(missing_ok=True)
            app.unlink(missing_ok=True)
            sys.exit("An API-key-like string was found in the image - release deleted. Check include/secrets.h.")
        digest = hashlib.sha256(data).hexdigest()
        (image.parent / (image.name + ".sha256")).write_text(f"{digest}  {image.name}\n", encoding="ascii")
        print(f"\nOK  {image}  ({len(data) / 1024:.0f} KB)\nsha256 {digest}")
    print(f"[{board.key}] no secrets found in the image.")
    sign_app(app, board)


def selected() -> list[Board]:
    if "--board" in sys.argv:
        i = sys.argv.index("--board")
        key = sys.argv[i + 1] if i + 1 < len(sys.argv) else ""
        if key in BOARDS:
            return [BOARDS[key]]
        if key != "all":
            sys.exit("--board " + " | ".join(BOARDS) + " | all")
    # T278: the shared code repository (tools/push_code_repo.py) has the ESP32-S3 boards only - "all" = the boards here
    return [b for b in BOARDS.values() if (b.project / "platformio.ini").exists()]


def main() -> None:
    boards = selected()
    versions = {b.key: b.version() for b in boards}
    if len(set(versions.values())) > 1:  # one tag for all: each board checks the tag against its own marker
        sys.exit("FIRMWARE_VERSION differs: " + ", ".join(f"{k} {v}" for k, v in versions.items()) +
                 " - set the same version in each board's src/app/AppConfig.h")
    pio = find_pio()
    for b in boards:
        build(b, pio)


if __name__ == "__main__":
    main()
