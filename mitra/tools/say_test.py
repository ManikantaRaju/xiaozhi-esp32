"""Voice test without a person (2026-12-24): speaks a phrase on the PC speaker with the local Kokoro TTS (the head must
hear the speaker), then prints the head's serial log and the voice server's log from that window. Close the VS Code
monitor first (only one program can hold COM9); the head is not reset.

    python mitra/tools/say_test.py "Hey Kira."  --voice hf_alpha --wait 5     (wake word: hf_alpha wakes it best)
    python mitra/tools/say_test.py "Write A." --wait 30
    python mitra/tools/say_test.py "Take a photo." --wait 15                   (photo in MitraByj head/server/data/photos)

Needs: local_tts/start.bat running (port 19002), the container mitra-server (MitraByj/server), pyserial. Kokoro's af_heart was
heard reliably as the 'child' on 2026-12-24 (am_michael was taken as noise by the server VAD).
"""
import argparse
import json
import re
import subprocess
import sys
import threading
import time
import urllib.request
import winsound

import serial

sys.stdout.reconfigure(encoding="utf-8")   # the server log has Chinese text
ap = argparse.ArgumentParser()
ap.add_argument("text")
ap.add_argument("--wait", type=float, default=15, help="seconds to listen after the phrase")
ap.add_argument("--voice", default="af_heart")
ap.add_argument("--port", default="COM9")
ap.add_argument("--head", default=r"Mitra|State|>>|<<|Wake|E \(|W \(", help="regex for the head lines to show")
ap.add_argument("--server", default=r"Mitra|shortcut|heard|TURN|LESSON|SESSION|Traceback|Error",
                help="regex for the server lines to show")
a = ap.parse_args()

req = urllib.request.Request("http://127.0.0.1:19002/v1/audio/speech",
                             data=json.dumps({"input": a.text, "voice": a.voice, "speed": 0.9}).encode(),
                             headers={"Content-Type": "application/json"})
wav = urllib.request.urlopen(req, timeout=30).read()

lines, stop = [], threading.Event()


def reader():
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = a.port, 115200, 0.3
    s.dtr = s.rts = False                     # no reset of the head
    s.open()
    buf = b""
    while not stop.is_set():
        buf += s.read(4000)
    s.close()
    lines.extend(buf.decode(errors="replace").splitlines())


t = threading.Thread(target=reader)
t.start()
since = time.strftime("%Y-%m-%dT%H:%M:%S")
time.sleep(0.5)
winsound.PlaySound(wav, winsound.SND_MEMORY)
time.sleep(a.wait)
stop.set()
t.join()

print("---- head")
for line in lines:
    if re.search(a.head, line):
        print(line[:220])
print("---- server")
out = subprocess.run(["docker", "logs", "mitra-server", "--since", since], capture_output=True, text=True,
                     encoding="utf-8", errors="replace")
for line in (out.stdout + out.stderr).splitlines():
    if re.search(a.server, line) and "IGNORED" not in line:
        print(line[:220])
