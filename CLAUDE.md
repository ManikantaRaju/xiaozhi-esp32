# Mitra head firmware – context for Claude

This folder is the **head** of Mitra, a tabletop drawing robot for children aged 4–7 (handwriting and early maths with
a real pen on paper; the head is a small screen with eyes, a mic, a speaker and a voice assistant). It is a **fork of
[78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)**, branch **`mitra`**, remote `upstream` = the original.
Xiaozhi's own rules for this codebase are in `AGENTS.md` (read it too); this file adds what is Mitra-specific.

The rest of the robot lives in a separate repo, **`C:\MitraLearn\MitraByj`** (branch `firmware-board-fixes`, its own
`CLAUDE.md`): mechanics (OpenSCAD), the motion-board firmware (MicroPython on an ESP32-C6, `firmware/`), the voice
server (`head/server`, Docker), docs. `MitraByj/head/xiaozhi/` is an OLD copy of this board (snapshot 2026-12-09) – do
not edit it; this fork is the source of truth.

## The user and how to work with them

- Practical, short explanations. When they report a problem: explain the cause first, then fix.
- Commit only when they ask (local commits on `mitra`; nothing is pushed yet – they plan to push to GitLab).
- No estimates presented as facts: mark anything ASSUMED; say when something is built but not tested on the head.
- Left / right = the robot's own left / right (it faces the paper and the child; the child sees it mirrored).
- The RoboSketch app (github.com/MeetM0/RoboSketchx, a friend's project, clone `C:\MitraLearn\ext\RoboSketchx`) is NOT
  ours to change: the head speaks its default protocol.
- Children's audio: no audio to the cloud until the user decides (the server's ASR is Groq = cloud for now; the key is
  only in the git-ignored `MitraByj/head/server/data/.config.yaml`).

## Build, flash, monitor

- ESP-IDF **v6.1.1** at `C:\Espressif\frameworks\esp-idf-v6.1.1` (`IDF_TOOLS_PATH=C:\Espressif`, registered in
  `C:\Espressif\esp_idf.json`; v5.5.3 is also installed – not for this project). VS Code ESP-IDF extension 2.3.0;
  workspace settings in `.vscode/settings.json` (git-ignored; must be STRICT JSON – no comments, forward slashes –
  or the extension cannot select the IDF version).
- The user builds / flashes / monitors with the VS Code buttons. Head on **COM9** (UART flashing, 460800); the motion
  board is on COM6. If COM9 is "Access denied", VS Code's monitor holds it.
- From a shell: `cmd /c "call C:\Espressif\frameworks\esp-idf-v6.1.1\export.bat && idf.py build"` (PowerShell: set
  `$env:IDF_TOOLS_PATH='C:\Espressif'` first). Full build ~11 min, incremental ~1–3 min. Flash writes the app AND
  `generated_assets.bin` at 0x800000 (wake word + fonts); Wi-Fi settings (NVS) are kept.
- Windows quirks already solved: `CMAKE_NINJA_FORCE_RESPONSE_FILE` in the top `CMakeLists.txt` (the app's include list is
  longer than a Windows command line); a one-off "file in use" / truncated `.obj` = antivirus or two builds at once –
  delete the object or rebuild.
- Settings: `sdkconfig.defaults.mitra` (loaded after Xiaozhi's defaults by the top `CMakeLists.txt`) holds EVERY Mitra
  setting – board, wake word "Hey Kira" (WakeNet9 `wn9_heykira_tts3`), device AEC, BLE (NimBLE peripheral, MTU 400),
  OTA URL. `sdkconfig` is generated (git-ignored): after changing the defaults file, delete `sdkconfig` or edit both.
  `main/boards/mitra-head/config.json` repeats the settings only for Xiaozhi's release script `scripts/build.py`.
- Backup build in Docker: `mitra/docker_build.sh` (header has the command; volumes `xiaozhi-src`, `xiaozhi-ccache`).
- PC test (pure C++): `mitra/tests/test_grbl.cc`, command in its header.

## What is ours (everything else is upstream Xiaozhi)

`main/boards/mitra-head/`:
- `config.h` – pins (as built): screen ST7735 1.8" 160x128 landscape (SCK 42, MOSI 41, CS 38, DC 40, RST 39; driven by
  Xiaozhi's ST7789 driver), I2S duplex BCLK 47 / WS 21 / amp DIN 3 / mic SD 14 (INMP441 + MAX98357A, no codec chip),
  motion link UART1 TX 2 (1k) / RX 1 at 115200, boot button 0, LED 48. Camera pins listed, camera OFF.
- `mitra_head_board.cc` – the board class: display, buttons, starts `MitraMotion` + `MitraAppLink`, voice MCP tools
  `self.mitra.draw_square / write_text / draw_picture / stop / park / get_status`, and the hidden
  `self.mitra.queue_lines` (the server's drawing engine sends planned lines in parts; hidden from the LLM by the patched
  `mcp_executor.py` in `MitraByj/head/server/patched/`, which also patches connection, mcp_handler and tts_base).
- `mitra_audio_codec.h` – mic: 2 x high-pass 120 Hz then x8 gain; software AEC reference = the speaker samples, delayed
  80 ms (ASSUMED, tune if Mitra hears itself); volume forced to 100 at every start (Xiaozhi scales by (vol/100)^2).
- `mitra_motion.h` – link to the motion board, **protocol v2** (`MitraByj/firmware/docs/HEAD_LINK.md`): numbered
  lines `<id> STROKE x y ...` (<= 16 points) / `CONT` / `PARK` / `SQUARE` / `SPEED` -> `OK free=n` ... `DONE`; PING
  every 1 s (the C6 stops on its own after 3 s of silence); STATUS every 300 ms while a job runs (live pen position
  for the eyes); 48-line stream queue (`StreamBegin/Push/End/Wait`) = backpressure for the app. One job at a time:
  voice and app answer "busy" to each other. Robot coordinates in mm: AREA x -105..105, y 192..336 (v8).
- `mitra_glyphs.h` – letters / digits / pictures as strokes (generated by `MitraByj/head/tools/make_glyphs.py`).
- `mitra_eyes.h` – `MitraEyesDisplay`: full-screen canvas on LVGL's top layer, 20 fps, eyes driven by the device state
  (idle looks around / sleepy after 3 min, connecting = thinking, listening = wide, speaking = bob + the AI's
  emotion), drawing = eyes follow the pen, end of a drawing = happy / surprised / oops; subtitles in the bottom 32 px
  (heard = yellow, said = white, Montserrat 14, Latin only). The stock UI shows for Wi-Fi setup, activation, upgrade,
  errors and 4 s per system message. WORKS on the head (2026-12-09).
- `mitra_app_link.h` + `mitra_grbl.h` – RoboSketch app over BLE: Nordic UART service advertised as "Mitra",
  GRBL-style (one `ok` per line, `!` / Ctrl-X = stop + banner, `M2` = park and answer when finished, 2 min silence
  mid-job = stop). App settings: Mitra preset, then paper 210 x 144 and reply timeout 300 s (`mitra/APP_LINK.md`).
  Built, NOT yet tested with the app on the head.
- Also ours: the board entry in `main/Kconfig.projbuild` + `main/CMakeLists.txt` (keep when merging upstream),
  `CMakeLists.txt` (defaults + Windows fix), `sdkconfig.defaults.mitra`, `.gitattributes`, `mitra/`.

## Voice server (on the PC)

`MitraByj/head/server` – xiaozhi-esp32-server in Docker (`docker compose up -d`, container `mitra-voice-server`),
ports 8000 (websocket) and 8003 (OTA / vision). ASR Groq whisper-large-v3, LLM gemma4 via Ollama (think off), TTS
EdgeTTS en-IN. The PC's address is hard-coded in TWO places: OTA URL here (`sdkconfig.defaults.mitra`) and the
websocket URL in the server config. **Now 192.168.88.8** (was .5 until 2026-12-09 – DHCP changed it; the user should
reserve it in the router). Head log "connect_failed" to the server = check the PC's IP (`ipconfig`) and `docker ps`.

## Core use (ESP32-S3, 2 cores)

Core 0: Wi-Fi, BLE controller + NimBLE host, esp_timer, Xiaozhi main loop, `audio_input` (prio 8), our `mitra_link`
(prio 4). Core 1: LVGL (prio 1, incl. the eyes), our `mitra_app` (prio 3). Floating: `audio_afe` (AEC / VAD / wake
word, heaviest), `opus_codec`, `audio_output`, lwIP. Not measured yet (FreeRTOS run-time stats are enabled; a CPU
stats command would show the load). Candidate: move `mitra_link` to core 1.

## Open items

- Test the RoboSketch app link on the head (connect, gallery drawing, Cancel mid-drawing, disconnect), and voice with
  BLE on next to Wi-Fi.
- Push this fork to GitLab; then remove `MitraByj/head/xiaozhi/` (old copy).
- Eyes ideas not done: react to the voice level (the talking bob is a fixed rhythm).
- Taking Xiaozhi updates: `git fetch upstream && git merge upstream/main`, conflicts only in the board lines of
  `main/Kconfig.projbuild` / `main/CMakeLists.txt`; rebuild clean; keep the server's patched files (`MitraByj/head/server/patched/`) in step.
