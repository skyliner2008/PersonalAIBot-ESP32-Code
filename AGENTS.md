# AGENTS.md — PersonalAIBot-ESP32 (ESP32-S3 firmware)

Guide for AI coding assistants (Claude Code, Codex, Gemini CLI, Cursor, Copilot …) and for people.
Read it before changing anything; the details are in `wiki/` (Thai).

## What this is

Firmware for a real-time Thai-speaking voice assistant on ESP32-S3 boards (16 MB flash + 8 MB octal PSRAM).
Everything runs on the board: Gemini Live over a WebSocket (voice in / voice out), long-term memory on the SD card
(or LittleFS), live data tools (HTTPS only), the UI (animated eyes, cards, settings menus, a Thai/English on-screen
keyboard), Internet radio / MP3, an ESP-SR wake word, OTA updates. **There is no server of its own.** Market data is
read-only from TradingView — there is no broker / MT5 / trading connection, and none should be added.

PlatformIO + Arduino-ESP32 3.3.12 / ESP-IDF 5.5 (pioarduino platform 55.03.312, pinned in `platformio.ini`).
One source tree builds every S3 board; the board is picked by the env:

| Env | Board | Define |
|---|---|---|
| `esp32s3` (default) | ES3C28P 2.8" | (none) |
| `es3c35p` | LCDWIKI ES3C35P 3.5" | `BOARD_ES3C35P` |
| `jc3248w535` | Guition JC3248W535 3.5" (external I2S mic) | `BOARD_JC3248W535` |
| `ws154` | Waveshare ESP32-S3-Touch-LCD-1.54 | `BOARD_WS154` |
| `watcher` | Seeed SenseCAP Watcher (console on UART0 via CH342) | `BOARD_WATCHER` |
| `sp154` | Spotpear ESP32-S3-LCD-1.54 "muma" | `BOARD_SP154` |
| `zhengchen` / `chdbox` | Zhengchen AI camera / CHD ESP32-S3-BOX | `BOARD_ZHENGCHEN` / `BOARD_CHDBOX` |

Pins and per-board features: `include/pins_config.h` (one `#if defined(BOARD_…)` block per board).

## Commands

- Build: `pio run` (default env) · `pio run -e <env>` · all envs: `pio run -e esp32s3 -e es3c35p …`
- Flash: `pio run -e <env> -t upload` · serial console: `pio device monitor` (115200, type `help`).
  Windows: set UTF-8 first, otherwise esptool's progress output can hang the upload:
  `chcp 65001 > $null; $env:PYTHONUTF8 = "1"; $env:PYTHONIOENCODING = "utf-8"; pio run -t upload --upload-port COM3`.
  Never combine `-t nobuild` with `-t upload` (pioarduino then leaves out the flash addresses).
- Host unit tests (portable code, run after one `pio run`, which fetches ArduinoJson):
  `host_tests\run_tests.bat` (MSVC, Windows) or `bash host_tests/run_tests.sh` (g++ / clang++). Add a test for new
  portable logic (parsers, math, text handling) in `host_tests/test_*.cpp` and list new files in both run scripts.
- Release images (factory + OTA app, with a scan for keys in the image): `python tools/make_release.py --board s3`
  (or `--board <env>`). It refuses to run when `include/secrets.h` holds real values.
- Credentials for a dev build (optional): copy `include/secrets.example.h` to `include/secrets.h` (git-ignored).
  Normal setup is on the board (⚙ → Wi-Fi / API key) or `tools/sd_card/ai-setup.txt` on the SD card.

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | setup / loop, the serial console (`help`) |
| `src/agent/` | `AgentController.cpp` (setup / loop) split by concern: `AgentSession` (Gemini session), `AgentMic`, `AgentRoutines`, `AgentDevice`, `AgentLessons`, `AgentLiveModes`; tool declarations `AgentTools.*`; data tools `WebTools*.cpp`, market tools `Market*.cpp`, `SmartHome.*` (Tuya cloud), `Scheduler`, `TaskList`, `Personas` |
| `src/ai/` | Gemini Live client (own WebSocket frame reader on the ESP-IDF transport), text model, model fallback |
| `src/audio/` | I2S, codecs (ES8311, ES7210, ES7243E), wake word (ESP-SR), radio / MP3 (`lib/helix-*`) |
| `src/ui/` | screens: eyes / face, cards, settings, keyboard, radio, navigation |
| `src/display/` | display drivers (LovyanGFX) and the generated Thai fonts |
| `src/memory/` | long-term memory: BM25 + knowledge graph, episodic log (wiki 08) |
| `src/app/` | `AppConfig.h` (version, OTA repo, limits), settings (NVS / SD), `SecretBox` (AES-256-GCM for Wi-Fi password + API key) |
| `src/phone/` | link to the phone app: GPS, Google Maps navigation, turn warnings (wiki 18) |
| `src/system/` | storage, SD card, OTA updater, PSRAM tasks, I/O expanders |
| `src/util/` | small header-only portable helpers — most are covered by host tests |
| `lib/` | Helix MP3 / AAC decoders (RPSL) · `models/srmodels.bin` = ESP-SR wake words, flashed by `tools/pio_sr_model.py` |
| `tools/` | build helpers (`pio_strip_paths.py`, `pio_sr_model.py`), `make_release.py`, font / root-CA / model generators |
| `wiki/` | Obsidian vault in Thai — start at `wiki/00-Home-Dashboard.md` |

## Limits and traps (learned on real boards)

- **App slot = 5 MB** (`partitions_sr.csv`, two OTA slots). The image was ~4.9 MB at v4.9.37. PlatformIO's "Flash %"
  leaves out `.eh_frame`: check the size of `.pio/build/<env>/firmware.bin` against 5,242,880 bytes.
  `src/` is built with `-fno-exceptions` and no unwind tables — do not use `try` / `throw` there.
- **Internal RAM is the scarce resource, not PSRAM.** Big buffers and network / decoder task stacks go to PSRAM
  (`src/system/PsramTask.h`, `util/PsramAlloc.h`). A task whose stack is in PSRAM must never write the flash itself
  (NVS, LittleFS, OTA) — hand the write to a task with an internal stack.
- **Gemini tool declarations are sent with every session**, so they cost tokens: keep descriptions short; rarely used
  tools go in the `use_tool` toolbox instead of a declaration of their own (wiki 09 / 20 / 24).
- **Gemini Live:** the native-audio Live model refuses the TEXT response modality — get structured output through a
  function call. A resumed session keeps the system instruction it started with: a changed prompt needs a fresh session
  (wiki 05).
- **Data tools use verified HTTPS only** (`httpRequest` refuses `http://`). Use honest, public sources: never spoof a
  browser user agent or work around a bot check / CAPTCHA — find another source instead.
- **Thai text is UTF-8 everywhere**; the bitmap fonts are generated by `tools/gen_thai_font.py` / `gen_lang_fonts.py`.
- **OTA:** `OTA_REPO` in `src/app/AppConfig.h` is the GitHub repository the board updates from. A fork that publishes
  its own images must point it at its own repository. Release image signing is optional (`tools/ota_keygen.py`; the
  private key stays outside the repository).
- Before you assume a hardware cause, read `wiki/07-Troubleshooting-Log.md` — most odd behaviour (audio pops, Wi-Fi
  drops, TLS timeouts, touch offsets) is already there with its fix.

## Rules

- **Never commit secrets:** `include/secrets.h`, API keys, Wi-Fi passwords, `*.pem`, OTA signing keys. Images made
  with real secrets must not be published.
- Edit C++ with a file-editing tool, not shell heredocs / generated scripts: those can turn `\n` inside C++ strings
  into real line breaks.
- When behaviour changes, update the matching `wiki/` page and add a row to the change log in
  `wiki/00-Home-Dashboard.md`; record real problems and their fixes in `wiki/07-Troubleshooting-Log.md`.
  Keep `PROJECT_ARCHITECTURE_SPEC.md` identical to `wiki/PROJECT_ARCHITECTURE_SPEC.md`.
- New board = a new env in `platformio.ini` + a `BOARD_…` block in `include/pins_config.h` + a wiki page; keep the
  default ES3C28P build unchanged.
- Bump `FIRMWARE_VERSION` in `src/app/AppConfig.h` for every image you hand out (the OTA check compares it).
- Reply to the user in their own language (the wiki and many comments are Thai).

## Not in this repository

The wiki and `PROJECT_README*.md` also describe parts of the main project that are **not** here: the ESP32-P4
(`firmware-p4/`), ESP32-S31 (`firmware-s31/`), ESP32-C3 / XH-S3E-AI mini boards, the ESP32-C6 Zigbee firmware, the
Android apps (`tools/mobile_app`), the PC apps (ESP32-AI Studio `tools/pc_app`, ESP32-AI Flasher `tools/pc_flasher`)
and the maintainer's release / publish scripts. Treat those references as background; do not try to build them here.
The serial protocol the apps use is the console in `src/main.cpp` (wiki 10 / 17 describe it).
