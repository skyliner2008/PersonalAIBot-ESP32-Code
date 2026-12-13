# PersonalAIBot-ESP32 — ESP32-S3 firmware source

**English** · [ภาษาไทย](#ภาษาไทย)

A real-time, Thai-speaking voice assistant that runs entirely on an ESP32-S3 board: **Gemini Live** for voice,
long-term memory on the board (BM25 + a small knowledge graph), live data tools (weather, news, TradingView
quotes / analysis, radio, Smart Life devices …), animated eyes and cards on the screen. **No server of its own** —
the board talks to Google's API directly with the user's own key.

This repository is the **source code of the ESP32-S3 firmware**, the project wiki and the docs, published so anyone can
clone it and keep developing it — by hand or with an AI coding assistant (Claude Code, Codex, Gemini CLI, Cursor …).
Ready-made firmware, the phone / PC apps and the other chips (ESP32-P4, ESP32-S31, ESP32-C3) live in the main project:
[skyliner2008/PersonalAIBot-ESP32](https://github.com/skyliner2008/PersonalAIBot-ESP32) (docs + releases).

## Boards (one source, one PlatformIO env each)

| Env | Board | Screen | Wiki |
|---|---|---|---|
| `esp32s3` (default) | ES3C28P (ESP32-S3-N16R8) | 2.8" 320×240 ILI9341V + touch | [01](wiki/01-Hardware-ES3C28P-Pinout.md) |
| `es3c35p` | LCDWIKI ES3C35P | 3.5" 320×480 ST77922 QSPI | [25](wiki/25-ES3C35P-3.5inch.md) |
| `jc3248w535` | Guition JC3248W535 (no mic on board) | 3.5" AXS15231B QSPI | [26](wiki/26-JC3248W535-3.5inch.md) |
| `ws154` | Waveshare ESP32-S3-Touch-LCD-1.54 | 1.54" 240×240 | [27](wiki/27-Waveshare-S3-LCD-1.54.md) |
| `watcher` | Seeed SenseCAP Watcher | 1.45" round 412×412 | [28](wiki/28-SenseCAP-Watcher.md) |
| `sp154` | Spotpear ESP32-S3-LCD-1.54 "muma" | 1.54" 240×240 | [29](wiki/29-Spotpear-S3-LCD-1.54-muma.md) |
| `zhengchen` / `chdbox` | Zhengchen AI camera / CHD ESP32-S3-BOX | 320×240 ST7789 | [30](wiki/30-Zhengchen-Camera-and-CHD-Box.md) |

All need 16 MB flash + 8 MB octal PSRAM (N16R8 class).

## Build and flash

1. Install [PlatformIO](https://platformio.org/install) (VS Code extension, or `pip install platformio` on Python 3.10–3.14).
2. Build: `pio run` (or `pio run -e <env>`). The first build downloads the pinned Arduino-ESP32 3.3.12 / ESP-IDF 5.5 platform.
3. Flash + monitor: `pio run -e <env> -t upload` then `pio device monitor` (115200, type `help` for the console commands).
   On Windows set UTF-8 first or the upload can hang:
   `chcp 65001 > $null; $env:PYTHONUTF8 = "1"; pio run -t upload --upload-port COM3`
4. First boot: tap the three touch targets, then ⚙ → Wi-Fi → API key (your own key from
   [Google AI Studio](https://aistudio.google.com/apikey)). Or put [`tools/sd_card/ai-setup.txt`](tools/sd_card/ai-setup.txt),
   filled in, at the root of a FAT32 micro SD card. Or copy `include/secrets.example.h` to `include/secrets.h` (git-ignored).

Host unit tests (after one `pio run`): `host_tests\run_tests.bat` (MSVC) or `bash host_tests/run_tests.sh` (g++ / clang++).

## Developing with an AI assistant

Open the folder in your AI tool and let it read **[AGENTS.md](AGENTS.md)** first (Claude Code reads it through
[CLAUDE.md](CLAUDE.md), Gemini CLI through [GEMINI.md](GEMINI.md)). It covers the layout, the build rules, the memory
limits of the board and the traps already found. The deep knowledge is in **[wiki/](wiki/00-Home-Dashboard.md)**
(Thai, an Obsidian vault) — [07-Troubleshooting-Log](wiki/07-Troubleshooting-Log.md) records every real problem and its fix.

> If you publish your own builds, change `OTA_REPO` in `src/app/AppConfig.h` to your repository — otherwise the board's
> "update firmware" menu installs the official release over your build.

## Not in this repository

The ESP32-P4 / ESP32-S31 / ESP32-C3 / ESP32-C6 firmware, the XH-S3E-AI mini board, the Android apps, the PC apps
(ESP32-AI Studio, ESP32-AI Flasher) and the release scripts. The wiki and [PROJECT_README.md](PROJECT_README.md)
still describe them because they are shared with the main project.

## License

[MIT](LICENSE) © 2026 skyliner2008. Third-party parts keep their licenses: Helix MP3/AAC decoders (RPSL, `lib/`),
ESP-SR wake-word models (ESPRESSIF MIT, `models/`), Thai fonts from TH Sarabun New, and the libraries PlatformIO
downloads. Data services used at runtime (Gemini API, Open-Meteo, TradingView, …) follow their providers' terms.

---

## ภาษาไทย

ผู้ช่วย AI พูดไทยแบบ real-time ที่ทำงานในบอร์ด ESP32-S3 ทั้งหมด: เสียงผ่าน **Gemini Live**, ความจำระยะยาวในตัวบอร์ด,
tools ข้อมูลสด (อากาศ ข่าว ราคา/วิเคราะห์จาก TradingView วิทยุ อุปกรณ์ Smart Life ฯลฯ), ดวงตาและการ์ดบนจอ —
**ไม่มี server ของตัวเอง** บอร์ดคุยกับ API ของ Google โดยตรงด้วย key ของผู้ใช้เอง

repo นี้คือ **ซอร์สโค้ดเฟิร์มแวร์ ESP32-S3** + wiki + เอกสาร สำหรับให้ทุกคน clone ไปพัฒนาต่อ — เขียนเองหรือใช้ AI
(Claude Code, Codex, Gemini CLI, Cursor ฯลฯ) ก็ได้ ส่วนเฟิร์มแวร์สำเร็จรูป แอปมือถือ / PC และชิปอื่น (P4, S31, C3)
อยู่ที่โปรเจคหลัก [skyliner2008/PersonalAIBot-ESP32](https://github.com/skyliner2008/PersonalAIBot-ESP32)

**เริ่มต้น:** ติดตั้ง PlatformIO → `pio run` → `pio run -e <env> -t upload` → `pio device monitor` (พิมพ์ `help`)
→ บูตครั้งแรกตั้ง Wi-Fi + API key บนจอ หรือใส่ `tools/sd_card/ai-setup.txt` ในการ์ด SD ·
host tests: `host_tests\run_tests.bat` หรือ `bash host_tests/run_tests.sh` (ต้อง `pio run` ก่อน 1 ครั้ง)

**ใช้กับ AI:** เปิดโฟลเดอร์นี้ในเครื่องมือ AI แล้วให้อ่าน [AGENTS.md](AGENTS.md) ก่อน (Claude Code อ่านผ่าน CLAUDE.md)
ความรู้เชิงลึกอยู่ใน [wiki/](wiki/00-Home-Dashboard.md) — ปัญหาจริงที่เจอและวิธีแก้อยู่ใน [07-Troubleshooting-Log](wiki/07-Troubleshooting-Log.md)

> ถ้าจะปล่อยเฟิร์มแวร์ของตัวเอง ให้แก้ `OTA_REPO` ใน `src/app/AppConfig.h` เป็น repo ของคุณ ไม่งั้นเมนู "อัปเดตเฟิร์มแวร์"
> บนบอร์ดจะลง release ทางการทับเฟิร์มแวร์ที่คุณ build

**ไม่มีใน repo นี้:** เฟิร์มแวร์ ESP32-P4 / S31 / C3 / C6, บอร์ดจิ๋ว XH-S3E-AI, แอปมือถือ, แอป PC (Studio, Flasher) และสคริปต์ออก release
(wiki และ [PROJECT_README.th.md](PROJECT_README.th.md) ยังพูดถึงเพราะใช้ร่วมกับโปรเจคหลัก)
