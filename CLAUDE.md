# CLAUDE.md

The project guide for every AI assistant is AGENTS.md — imported here:

@AGENTS.md

## Claude Code

- Start a task by reading the matching wiki page (`wiki/00-Home-Dashboard.md` lists them) and searching
  `wiki/07-Troubleshooting-Log.md` for the symptom.
- Build to check a change: `pio run -e <env>` for every env the change touches (shared code → at least `esp32s3`
  and one small-screen env such as `ws154`); run the host tests when portable code changed.
- Flashing and serial access need the user's board: ask which COM port before `-t upload`, and put any setting a
  test changes back the way it was.

## ภาษาไทย (สรุป)

เฟิร์มแวร์ผู้ช่วย AI พูดไทยบน ESP32-S3 (Gemini Live + ความจำในบอร์ด + tools ข้อมูลสด) ไม่มี server ของตัวเอง ·
build `pio run -e <env>` · แฟลช `pio run -e <env> -t upload` · host tests `host_tests\run_tests.bat` ·
ห้ามใส่รหัส Wi-Fi / API key ในโค้ด · แก้ C++ ด้วย Edit tool · แก้พฤติกรรมแล้วอัปเดต wiki + change log ·
ตอบผู้ใช้ด้วยภาษาที่ผู้ใช้ใช้
