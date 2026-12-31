# Mitra head firmware – context for Claude

This folder is the **head** of Mitra, a tabletop drawing robot for children aged 4–7 (handwriting and early maths with
a real pen on paper; the head is a small screen with eyes, a mic, a speaker and a voice assistant). It is a **fork of
[78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)**, branch **`mitra`**, remote `upstream` = the original.
Xiaozhi's own rules for this codebase are in `AGENTS.md` (read it too); this file adds what is Mitra-specific.

The rest of the robot lives in a separate repo, **`C:\MitraLearn\MitraByj`** (branch `firmware-board-fixes`, its own
`CLAUDE.md`): mechanics (OpenSCAD), the motion-board firmware (MicroPython on an ESP32-C6, `firmware/`), the voice
server (`head/server`, Docker), docs. The old copy `MitraByj/head/xiaozhi/` is removed; this fork is the source of truth.

## The user and how to work with them

- Practical, short explanations. When they report a problem: explain the cause first, then fix.
- Commit only when they ask. Remotes (since 2026-12-25): this fork `origin` = git@github.com:ManikantaRaju/xiaozhi-esp32.git (PUBLIC fork, branch `mitra`, SSH key `~/.ssh/id_ed25519` on the PC); MitraByj `origin` = gitlab.com/mitralearn/mitrabyj (branch `firmware-board-fixes`). Push when they ask.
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
  setting – board, wake word "Hey Kira" (WakeNet9 `wn9_heykira_tts3`; also active during a conversation since 2026-12-23,
  `CONFIG_WAKE_WORD_DETECTION_IN_LISTENING`: said while Kira speaks it stops her on the head, 10 of 10 in the test), device AEC, BLE (NimBLE peripheral, MTU 400),
  OTA URL. `sdkconfig` is generated (git-ignored): after changing the defaults file, delete `sdkconfig` or edit both.
  `main/boards/mitra-head/config.json` repeats the settings only for Xiaozhi's release script `scripts/build.py`.
- Backup build in Docker: `mitra/docker_build.sh` (header has the command; volumes `xiaozhi-src`, `xiaozhi-ccache`).
- PC test (pure C++): `mitra/tests/test_grbl.cc`, command in its header.
- ALL PC tests at once (head C++ in the IDF Docker image + MitraByj server Python tests): `bash mitra/tools/run_tests.sh`
  (`py` = Python only), ~11 s; it caught a missing PC stub on its first run (2026-12-25).
- Voice test without a person: `mitra/tools/say_test.py "Write A."` (Kokoro on the PC speaker, prints head + server log;
  wake word with `--voice hf_alpha`, it misses now and then). Used 2026-12-24: first ink 2.1-2.2 s, "stop" mid-drawing
  stops the C6 in 0.38 s (pen up), dotted style picked by the LLM, drawings end at (0, 93). 30 min run the same evening
  (12 phrases, frame skip + PSRAM stack in): 0 resets, internal heap flat ~47 KB, reply median 1.1 s. Ink blobs at rest points =
  the pen (user: ignore until the pen is changed).

## What is ours (everything else is upstream Xiaozhi)

`main/boards/mitra-head/`:
- `config.h` – pins (as built): screen ST7735 1.8" 160x128 landscape (SCK 42, MOSI 41, CS 38, DC 40, RST 39; driven by
  Xiaozhi's ST7789 driver), I2S duplex BCLK 47 / WS 21 / amp DIN 3 / mic SD 14 (INMP441 + MAX98357A, no codec chip),
  motion link UART1 TX 2 (1k) / RX 1 at 115200, boot button 0, LED 48. Camera (OV2640): `mitra_camera.h`, on ONLY for a photo (start, settle 6 frames, JPEG to PSRAM, stop), upload in 4 KB parts; Xiaozhi's
  `self.camera.take_photo` (hidden from the LLM). WORKS (2026-12-24, voice "take a photo": park, photo ~1.4 s, saved
  on the PC; whole turn 4.6 s). The server also saves `<photo>_page.jpg` = the sheet straightened top-down (MitraByj
  `head/server/mitra_camera/`, sees ~73 % of the sheet) and answers "too dark" for an unlit room. JPEG quality 6. "Did you draw it?" = photo + check of the last write_text
  against the ink (drawn / partly / not at all; cannot tell which letter; MitraByj CLAUDE.md "HEAD CAMERA").
  `write_text` takes x, y (text centre, mm; y = 0 = the paper's centre): the server writes free drawings on a clean
  place found in a photo (MitraByj `mitra_camera/place.py`, "new paper" clears its memory).
- `mitra_head_board.cc` – the board class: display, buttons, starts `MitraMotion` + `MitraAppLink`, voice MCP tools
  `self.mitra.draw_square / write_text / draw_picture / stop / park / get_status`, and the hidden
  `self.mitra.queue_lines` (the server's drawing engine sends planned lines in parts; hidden from the LLM by the patched
  `mcp_executor.py` in `MitraByj/head/server/patched/`, which also patches connection, mcp_handler and tts_base).
- The speaker amp (MAX98357A) is powered from the robot's **12 V** supply, not USB: with 12 V off the head "speaks"
  (log `<<` lines, speaking state) but nothing is heard, and the motion link (C6 off) echoes the head's own TX and
  catches noise while audio plays. Keep 12 V on for every voice test.
- `mitra_audio_codec.h` – mic: 2 x high-pass 120 Hz then x2 gain (was x8 until 2026-12-23: everything clipped at the
  server, peak 0 dBFS, and the AEC let Kira's own voice through); software AEC reference = the speaker samples, delayed
  15 ms (MEASURED 2026-12-23 by the `MitraAEC` log line, first 8 playbacks after boot; re-measured 2026-12-25 with the
  real speaker in the head: echo +3..+12 ms after the reference, 20 ms was tried and mangled the child's speech, 15 kept; the old 80 ms put the reference
  ~60 ms after the echo, so the AEC cancelled nothing); volume forced to 100 at every start (Xiaozhi scales by (vol/100)^2).
- `mitra_motion.h` – link to the motion board, **protocol v2** (`MitraByj/firmware/docs/HEAD_LINK.md`): numbered
  lines `<id> STROKE x y ...` (<= 16 points) / `CONT` / `PARK` / `SQUARE` / `SPEED` -> `OK free=n` ... `DONE`; PING
  every 1 s (the C6 stops on its own after 3 s of silence); STATUS every 300 ms while a job runs (live pen position
  for the eyes; every 100 ms until the first ink, log `MitraInk: first ink <ms>` = decision 2026-12-25 target <= 2.5 s); every voice / server drawing ends with `MOVE 0 93` = ready pose (near edge centre, = lessons' LOOK_XY; app jobs unchanged; built + flashed 2026-12-25, NOT yet run on paper); 48-line stream queue (`StreamBegin/Push/End/Wait`) = backpressure for the app. One job at a time:
  voice and app answer "busy" to each other. Robot coordinates in mm: AREA x -105..105, y 89.5..228 (the robot is the **v9** build, board variant
  `v9_on_v8`, since 2026-12-17; v8 was y 192..336). Motion-board firmware deployed from the repo 2026-12-24
  (backup of the old one: `C:\MitraLearn\backups\motion_board_2026-12-24`); same night faster lift + lines in
  `variants/v9_on_v8.py` (MITRA 30 mm 53.8 -> 34.2 s; paper check on a fresh sheet OK 2026-12-24); 2026-12-25 low lift between near strokes (0.6), ink 1500, shorter settles: real ink E 8.3 (from HOME) / H 6.3 / A 5.9 s per letter, target now <= 7 s per letter (paper OK) and link UART rxbuf 2048.
- `write_text` style `dotted` (2026-12-09, built, not run on the robot): dots along the strokes (`DotsLines`,
  every max(3, 0.13 x size) mm) sent as link command `DOTS` (motion board: pen taps at hop height, `hop_frac` /
  `tap_ms` set on the board). Text up to 12 characters. PC test: `mitra/tests/test_plan.cc` (stubs in
  `mitra/tests/stubs`), its lines equal MitraByj `head/tools/plan_text.py` (the same planning in Python).
- "Carry on" after "stop" (2026-12-26, idea from the Ductus plotter): `MitraMotion` keeps a copy of each voice /
  server job and which lines the C6 finished; a stop keeps the rest from the start of the interrupted stroke (+ the
  last SPEED); tool `self.mitra.resume`, server shortcut "carry on / go on / keep going / continue". Not for the app's
  stream, forgotten when a new job starts. Live: ELEPHANT stopped with 16 of 23 lines left, carried on, camera check 0.99.
- Link: a line the C6 answers with `ERR args` / `ERR unknown` (garbled: seen at the start of 3 jobs, noise while the
  speaker starts) is sent again once with a new id (2026-12-28, `MitraMotion::Run`; diag event "link: garbled line").
- `mitra_diag.h` (2026-12-26): boot reason (power on / CRASH panic / watchdog / POWER DIP brownout ...) + the last 24
  events (job ends, motion board connected, camera failures, internal heap low points). Hidden tool `self.mitra.diag`;
  the server asks at every connection and keeps it: log line `MitraDiag` + `MitraByj/head/server/data/mitra_diag.log`.
- `mitra_glyphs.h` – letters / digits / pictures as strokes (generated by `MitraByj/head/tools/make_glyphs.py`).
- `mitra_eyes.h` – `MitraEyesDisplay`: full-screen canvas on LVGL's top layer, 20 fps, eyes driven by the device state
  (idle looks around / sleepy after 3 min, connecting = thinking, listening = wide, speaking = bob + the AI's
  emotion), drawing = eyes follow the pen, end of a drawing = happy / surprised / oops; subtitles in the bottom 32 px
  (heard = yellow, said = white, Montserrat 14, Latin only). The stock UI shows for Wi-Fi setup, activation, upgrade,
  errors and 4 s per system message. WORKS on the head (2026-12-09). Added 2026-12-09, built, NOT yet tested on the
  head: thinking face from the end of the child's speech (the head's own VAD, `IsVoiceDetected`) until Mitra's first
  sentence (the server sends "tts start" with the words, so it also shows in the speaking state); the heard text being
  just "stop" (`MitraMotion::IsStopCommand`) stops a running drawing at once, without the LLM. Gate A log lines:
  `MitraTiming` (reply time per turn) and `MitraHeap` (once a minute), read by `mitra/tools/gate_a.py COM9`. The AI's emotion comes from the face emoji the
  server's prompt makes it start each reply with (`MitraByj/head/server/mitra-prompt-template.txt`, rule 2).
- `mitra_app_link.h` + `mitra_grbl.h` – RoboSketch app over BLE: Nordic UART service advertised as "Mitra",
  GRBL-style (one `ok` per line, `!` / Ctrl-X = stop + banner, `M2` = park and answer when finished, 2 min silence
  mid-job = stop). App settings: Mitra preset, then paper 210 x 144 and reply timeout 300 s (`mitra/APP_LINK.md`).
  WORKS with the app on the head (user, 2026-12-25; again 2026-12-31 after the Xiaozhi v2.6.1 merge, carry-on / diag /
  link-resend changes and the ballpoint pen).
- Also ours: the board entry in `main/Kconfig.projbuild` + `main/CMakeLists.txt` (keep when merging upstream),
  `CMakeLists.txt` (defaults + Windows fix), `sdkconfig.defaults.mitra`, `.gitattributes`, `mitra/`.

## Voice server (on the PC)

**Since 2026-12-31 the head talks to OUR OWN server** `MitraByj/server` (container `mitra-server`: websocket 8100,
OTA 8003, photos 8103; same head firmware, Xiaozhi wire format; it runs the brain files in `MitraByj/head/server`).
The old xiaozhi-esp32-server is DELETED (container, images, `patched/`, its Docker files); what follows about it is
history. Start: `cd MitraByj/server && docker compose up -d`. No Xiaozhi code on the PC side any more (the brain talks
to the server through `MitraByj/head/server/mitra_api.py`); the head firmware stays Xiaozhi until our own passes (user, 2026-12-31). MitraByj CLAUDE.md "OWN VOICE SERVER".

`MitraByj/head/server` – xiaozhi-esp32-server in Docker (`docker compose up -d`, container `mitra-voice-server`),
ports 8000 (websocket) and 8003 (OTA / vision). ASR **local Whisper turbo** (default since 2026-12-09, children's
audio stays on the PC: `head/server/local_whisper/start.bat` MUST be running, port 19000 (9000 could be taken by Windows for other programs); Groq still in the config for
adult A/B; beam 1 since 2026-12-23, same words, ~4x faster worst case; a tiny job every 20 s keeps it warm), LLM gemma4 via
Ollama (think off), TTS **local Kokoro-82M** (since 2026-12-23, `head/server/local_tts/start.bat`, port 19002, GPU,
voice `hf_alpha` = Indian female; config entry `LocalKokoro` MUST keep `language: English` or Kira answers in Chinese;
EdgeTTS kept as fallback). Both `start.bat` files restart their server if it crashes. Server VAD end of speech 500 ms
(was upstream 200: split "draw a ... cat" in two). Per-stage reply log `MitraTurn: end->asr | asr->llm | llm->tts_in
| tts_in->audio | total` (`docker logs`). Gemma's window is 8192 tokens (`options.num_ctx`, +68 MB; Ollama's
default 4096 was full after ~15 min) and its rules + tools take ~2800; the history is trimmed in steps
(`patched/dialogue.py`, 10000 -> 4000 characters). Hidden from gemma: queue_lines, draw_picture, get_device_status,
set_theme (`patched/mcp_executor.py`). Whisper runs int8_float16 (1.2 GB instead of 2.2, same words); no clock time in the prompt
(it changed the prompt every minute = full re-read, ~2 s). 2nd 30 min session 2026-12-23: 0 resets, heap flat, server
reply median 1.4 s. PC: Windows "Best performance" + charger (Balanced halved the CPU and doubled every stage), no
sleep while Mitra runs (a standby reset the GPU: Whisper, gemma and Kokoro all failed at once). The ASR text is cleaned before the LLM
(`MitraByj/head/server/mitra_text.py`: wake word removed, lone letter / number -> "Write X"; since 2026-12-23 also: Kira's own
words heard back = dropped (echo filter), one unclear word while Kira speaks = "Stop", "Nein" -> nine, "think ... rhyme" ->
sing, Whisper hallucinations ("Thank you" x n, faint clips) dropped; server ASR minimum 0.72 s in `patched/asr_base.py`). Lessons: `head/server/lesson/`
(engine + `golden_demo.yaml`, LLM tool `mitra_lesson`, demo mode `mitra_lesson_autostart`). Since 2026-12-24 also
`counting` / `addition` / `takeaway` / `numbers` / `letters` / `compare` (more or less, 2026-12-25) (maths and tracing drawings planned on the server, `lesson/mathdraw.py`, sent via
queue_lines; PC tests `lesson/test_lesson.py`; each run live end to end by PC-speaker voice, not with a child). Server
draw guard (`lesson/guard.py`: drawing tools only after draw / write / make or a yes to Kira's offer, else "Shall I draw ...?"), narration while writing (`lesson/narrate.py`), letter answers (`expect: letter`, "And" -> N; free speech "N, like in nose?"), ONE letter-word table `narrate.ABC_WORDS` (N = nose; lessons, hints and confirmations read it, test checks no copies), a write starts with "Let's write E!", child-try plan `MitraByj/head/CHILD_TRY.md`. Server
 shortcuts without the LLM (`lesson/runner.py`): stop, bye, plain "write X", a lesson asked for by name, one unclear
word -> "say it again"; the exit tool closes only after a real goodbye (`patched/handle_exit_intent.py`). Server VAD
also takes loud / soft-but-speechy chunks as voice (`patched/silero.py`: short words through the v9 mic scored as
noise). `self.mitra.draw_picture`
is hidden from the LLM (mitra_draw draws the same). Week report: `MitraByj/head/GATE_A.md`. **No PC address is built in (since 2026-12-18)**: DHCP keeps moving the PC and the TP-Link router would not keep a
reservation. The head finds the PC itself: `mitra_discover.h` broadcasts `MITRA-DISCOVER` on UDP 19001 when Wi-Fi is up
(5 quick tries, then every 10 s for 30 min; found late with a new address = one restart), the PC answers
`MITRA-SERVER` from `local_whisper/server.py`, and the head saves `http://<PC>:8003/xiaozhi/ota/` as Xiaozhi's
`ota_url` (NVS). The server hands out `ws://{host}:8000/...` = the address the head used (`patched/ota_handler.py`).
`CONFIG_OTA_URL` (`msi.local`) is only the fallback: Windows does NOT answer lwIP's simple mDNS query, so it fails.
Local Whisper starts at Windows login (shortcut "Mitra local Whisper" in the user's Startup folder); without it the
head cannot find the PC and nothing is heard. Head log "connect_failed" / "no answer on UDP 19001" = check that
`start.bat` runs and `docker ps`.

## Core use (ESP32-S3, 2 cores)

Core 0: Wi-Fi, BLE controller + NimBLE host, esp_timer, Xiaozhi main loop, `audio_input` (prio 8), our `mitra_link`
(prio 4). Core 1: LVGL (prio 1, incl. the eyes), our `mitra_app` (prio 3). Floating: `audio_afe` (AEC / VAD / wake
word), `opus_codec`, `audio_output`, lwIP. MEASURED 2026-12-24 (`mitra_cpu.h`: log line `MitraCpu` once a minute next
to `MitraHeap`, `MitraStack` = unused stack per task after 5 min): idle core0 30 % / core1 20-24 %, conversation core0
41-53 % / core1 44-66 %; busiest audio_input ~30 %, taskLVGL 8-38 %, opus_codec ~14 %, audio_afe ~11 %; mitra_link
~0 % (so NOT moved). Before the eyes skipped unchanged frames, taskLVGL alone was 50-60 % and core1 85-89 % in a
conversation. Internal RAM (same day): free 52 KB idle / 43.5 KB in a conversation, lowest 13.8 KB = during a photo
(was 6.4 KB) after `mitra_link`'s stack moved to PSRAM and the AEC measuring task ends after its 8 measurements.
`mitra_app` keeps an internal stack (it calls NimBLE; not testable without the phone).

## Open items

- RoboSketch app over BLE: works (user, 2026-12-25). NEXT MILESTONE (decision 2026-12-31): first child session =
  print letters + adding level 1, checklist `MitraByj/head/CHILD_SESSION_CHECKLIST.md`, plan `CHILD_TRY.md`.
- Server only (2026-12-31, MitraByj CLAUDE.md "DECISIONS 2026-12-31"): per-child profiles (Kira asks "Who is
  practising today?", guest = nothing saved, reset only by `lesson/profiles.py` on the PC), print default with cursive
  and notebook lines per child, test-run progress reset, Whisper number loops dropped. No head change.
- Old copy `MitraByj/head/xiaozhi/` removed (MitraByj commit bd7cf12).
- Eyes react to Kira's voice level (2026-12-25, `mitra_voice_level.h`: the AEC reference's loudness drives the talking
  bob and a slight widening): judged fine by the user (2026-12-24; again 2026-12-31 with the unchanged-frame skip).
- Xiaozhi v2.6.1 MERGED into `mitra` (2026-12-26, user's OK; commit addcd2c): no conflicts, clean build, on the head
  wake word / replies / write / stop + carry on / diag all work (trial branch `upstream-merge-test` on GitHub is now
  obsolete). Photo uploads take 0.6-5 s now and then on any version: the Wi-Fi upload, not the server (0.2-0.3 s);
  TCP send buffer only 5760 B = 4 segments, a bigger one would cost internal RAM exactly when a photo is taken.
  30 min soak after the merge: 10/10 turns, 0 resets, chat replies 0.6-1.1 s, idle internal heap ~41 KB (~10 KB less
  than before v2.6.1), lowest 8.4 KB = during a photo -> `CONFIG_CAMERA_PSRAM_DMA=y` (capture DMA buffer in PSRAM,
  `sdkconfig.defaults.mitra`): lowest 14.6 KB after 3 photos in a conversation, photos still clean (1.4 s).
- Taking Xiaozhi updates: `git fetch upstream && git merge upstream/main`, conflicts only in the board lines of
  `main/Kconfig.projbuild` / `main/CMakeLists.txt`; rebuild clean; keep the server's patched files (`MitraByj/head/server/patched/`) in step.
