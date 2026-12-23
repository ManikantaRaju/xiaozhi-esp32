"""Gate A numbers from the head's serial log (week brief 2026-12-09). Run it INSTEAD of the VS Code monitor (only one
program can hold COM9), talk to Mitra, press Ctrl-C to stop: it prints the table.

    python mitra/tools/gate_a.py COM9            (live; also saves the raw log to gate_a_<time>.log)
    python mitra/tools/gate_a.py gate_a_x.log    (again from a saved log)

What it reads (the head prints these lines, mitra_eyes.h / application.cc):
  MitraTiming: reply N ms (voice end -> first sentence), thinking face M ms after voice end
      reply = the end of the child's speech (head voice detector: 100 ms of silence, so the real end is ~0.1 s
      earlier) until Mitra's first sentence arrives on the head (its audio starts with it, ASSUMED + ~0.1 s output
      buffer). Target <= 1.5 s.  thinking face: target <= 0.2 s.
  MitraHeap: internal A (min B), psram C (min D)      once a minute: must stay flat over a 30 min session
  Abort speaking                                    Mitra stopped talking because it was interrupted (count)
  MitraMotion: ... done in X s                       drawings
"""
import datetime
import re
import statistics
import sys


def lines_from(src):
    if src.upper().startswith("COM") or src.startswith("/dev/"):
        import serial
        log = open("gate_a_%s.log" % datetime.datetime.now().strftime("%m%d_%H%M"), "w", encoding="utf-8",
                   buffering=1)    # line by line: the log survives if the program is killed instead of Ctrl-C
        s = serial.Serial(src, 115200, timeout=0.5)
        print("reading %s (Ctrl-C to stop) -> %s" % (src, log.name))
        try:
            while True:
                b = s.readline()
                if not b:
                    continue
                t = b.decode("utf-8", "replace").rstrip()
                log.write(t + "\n")
                if "MitraTiming" in t or "Abort speaking" in t or "done in" in t or "MitraHeap" in t:
                    print(" ", re.sub(r"\x1b\[[0-9;]*m", "", t))
                yield t
        except KeyboardInterrupt:
            log.close()
            return
    else:
        with open(src, encoding="utf-8", errors="replace") as f:
            yield from f


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else "COM9"
    reply, face, heap, aborts, draws = [], [], [], 0, []
    for t in lines_from(src):
        m = re.search(r"MitraTiming: reply (\d+) ms .*thinking face (-?\d+) ms", t)
        if m:
            reply.append(int(m.group(1)))
            if int(m.group(2)) >= 0:
                face.append(int(m.group(2)))
        m = re.search(r"MitraHeap: internal (\d+) \(min (\d+)\), psram (\d+) \(min (\d+)\)", t)
        if m:
            heap.append(tuple(int(x) for x in m.groups()))
        if "Abort speaking" in t:
            aborts += 1
        m = re.search(r"MitraMotion: (.*): done in ([\d.]+) s", t)
        if m:
            draws.append((m.group(1), float(m.group(2))))

    def row(name, v, unit, target):
        if not v:
            return "| %s | no data | | %s |" % (name, target)
        return "| %s | median %d %s, worst %d %s (%d turns) | | %s |" % (name, statistics.median(v), unit, max(v), unit,
                                                                     len(v), target)
    print("\n| Gate A | measured | pass | target |\n|---|---|---|---|")
    r = row("reply time (voice end -> first sentence)", reply, "ms", "<= 1500 ms")
    print(r.replace("| |", "| %s |" % ("yes" if reply and statistics.median(reply) <= 1500 else "no")))
    r = row("eyes: voice end -> thinking face", face, "ms", "<= 200 ms")
    print(r.replace("| |", "| %s |" % ("yes" if face and statistics.median(face) <= 200 else "no")))
    print("| interruptions (Abort speaking) | %d | count the tries by hand | >= 8 of 10 |" % aborts)
    if heap:
        mins = (heap[-1][0] - heap[0][0], heap[-1][2] - heap[0][2])
        print("| heap over %d min | internal %+d B, psram %+d B (lowest internal %d B) | %s | flat |" % (
            len(heap) - 1, mins[0], mins[1], min(h[1] for h in heap), "yes" if mins[0] > -4096 else "CHECK"))
    for what, secs in draws:
        print("| drawing: %s | %.1f s | | |" % (what, secs))


if __name__ == "__main__":
    main()
