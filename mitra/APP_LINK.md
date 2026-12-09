# RoboSketch app link (BLE, on the head)

The RoboSketch app (github.com/MeetM0/RoboSketchx, not ours to change) turns gallery pictures, photos and typed
text into G-code and streams it over Bluetooth LE. Mitra speaks its default protocol, so the app needs only the
settings below.

**2026-12-08: moved from the motion board to the head.** The ESP32-C6 had to stop everything else to serve the app
(`ble` shell command, RAM). The head (ESP32-S3, PSRAM) runs it next to voice; the motion board only gets link
protocol v2 lines (firmware/docs/HEAD_LINK.md), the same as for every other drawing.

## Where the code is

- `mitra-head/mitra_app_link.h`: NimBLE Nordic UART Service (RX 6e400002 write, TX 6e400003 notify), advertised as
  **Mitra**, MTU 400, always on. The BLE callback only splits bytes (stop / status bytes act at once); lines are
  handled in the `mitra_app` task.
- `mitra-head/mitra_grbl.h`: GRBL-style G-code handling, pure C++. PC test `tests/test_grbl.cc`
  (command in its header; runs in the IDF image).
- `mitra-head/mitra_motion.h`: the stream job (`StreamBegin / StreamPush / StreamEnd / StreamWait`).

## Settings in the app

The app's built-in **Mitra preset** (lib/robot/presets.ts) sets everything below except the paper (it still says the
v6 180 × 105) and the reply timeout (120 s): pick the preset, then set paper 210 × 144 and timeout 300 s by hand.
Checked against the app's code 2026-12-08 (NUS UUIDs, MTU 400, long writes, GRBL character counting, cancel =
`!` + Ctrl-X + wait for the "Grbl" banner + `$X` + pen-up line, G-code always ends with `M2`).

| App page | Setting | Value |
| --- | --- | --- |
| Robot → Paper | Paper | **210 × 144 mm** (v8 drawing area), margin 3 |
| Robot → Pen | Pen mode | Z (up 5, down 0) |
| Robot → Motion | Start | G92 |
| Robot → Connection | Firmware | grbl |
| Robot → Connection | Flow control | grbl, 128-byte buffer |
| Robot → Connection | Reply timeout | **300 s** (the `M2` line is answered when the drawing is finished) |
| Robot → Connection | Web long writes | on (Chrome / Edge) - off also works (20-byte writes) |

Speeds (F) are ignored: the motion board uses its own drawing and travel speeds.

## How it works

- **Paper frame, no fit.** The app's paper IS the drawing area: X0 Y0 = the paper's bottom-left as the child sees
  it (robot x = 105 − X, y = 336 − Y). The app's preview shows the real size.
- **One `ok` per line.** Pen-down points go out as `STROKE` + `CONT` lines of up to 16 points while they arrive, into
  the head's motion queue (48 lines). When the queue is full the `ok` waits: that paces the app. No whole stroke is
  kept in RAM, so one-line drawings of any length work.
- **Off the paper**: a stroke that starts outside the area is skipped (`[MSG:stroke N skipped: ...]`), one that
  leaves it is cut short there (`[MSG:stroke N cut short: ...]`); the job goes on (an `error:` would end it in the
  app). Repeated points (< 0.05 mm) are dropped.
- **End** (`M2` / `M30`): park, wait until everything is drawn, `[MSG:done <drawn> drawn <skipped> skipped]`, `ok`.
- **Stop**: `!` or Ctrl-X stops the arms within one step (STOP on the link), drops the queued lines, lifts the pen
  and answers `Grbl 1.1h ['$' for help] Mitra`. The app disconnecting mid-job stops the same way, and so does
  2 min of silence mid-job (app crashed / phone asleep without disconnecting: the job would block voice drawings).
- **Motion board failure** (stall, out of zone, no answer): every following line answers `error:9 (<why>)` until the
  job's `M2`, which starts a clean job.
- **Busy**: a voice drawing is running -> the app's first stroke answers `error:9 (busy: ...)`; while the app draws,
  voice drawings answer "still drawing".
- `?` → `<Idle|...>` / `<Run|...>` with the app's own X Y (paper mm), `$I` → version, `$$` → paper size, `$X` → ok.

## History

- 2026-10-29 (v6, on the motion board): PC as the app (bleak, GRBL character counting, 20-byte packets): connected at
  MTU 400, 46/46 lines answered in 1.3 s, stop answered with the banner, `$X` / pen up / `$I` / `?` answered.
- 2026-12-08: moved to the head. PC test passes; NOT yet run on the head (build only).
