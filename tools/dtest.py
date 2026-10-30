#!/usr/bin/env python3
"""Desktop smoke test: boots FlacOS headless, drives mouse/keyboard through QMP, takes screenshots.

    python tools/dtest.py wait 6 shot a.png moveto 40 100 click type "hello" shot b.png

Actions:  wait S | shot FILE | moveto X Y | move DX DY | click | dblclick | rclick | mdown | mup |
          type TEXT | key QCODE[+QCODE...] | log (print serial output so far)
"""
import json
import socket
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))
import build  # noqa: E402
import qtest  # noqa: E402

SERIAL, QMP = 45557, 45558
SHIFTED = {"!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7", "*": "8", "(": "9", ")": "0",
           "_": "minus", "+": "equal", ":": "semicolon", '"': "apostrophe", "<": "comma", ">": "dot", "?": "slash"}
PLAIN = {" ": "spc", "\n": "ret", "-": "minus", "=": "equal", ";": "semicolon", "'": "apostrophe", ",": "comma",
         ".": "dot", "/": "slash", "\\": "backslash", "[": "bracket_left", "]": "bracket_right", "`": "grave", "\t": "tab"}


class Qmp:
    def __init__(self, sock):
        self.s = sock
        self.s.settimeout(5)
        self.buf = b""
        self.recv_json()
        self.cmd("qmp_capabilities")

    def recv_json(self):
        while b"\n" not in self.buf:
            self.buf += self.s.recv(65536)
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line)

    def cmd(self, name, args=None):
        self.s.sendall(json.dumps({"execute": name, **({"arguments": args} if args else {})}).encode() + b"\n")
        while True:
            r = self.recv_json()
            if "return" in r or "error" in r:
                return r

    def key(self, *qcodes):
        self.cmd("send-key", {"keys": [{"type": "qcode", "data": q} for q in qcodes]})
        time.sleep(0.12)

    def rel(self, dx, dy):
        self.cmd("input-send-event", {"events": [{"type": "rel", "data": {"axis": "x", "value": dx}},
                                                 {"type": "rel", "data": {"axis": "y", "value": dy}}]})
        time.sleep(0.02)

    def button(self, name, down):
        self.cmd("input-send-event", {"events": [{"type": "btn", "data": {"down": down, "button": name}}]})
        time.sleep(0.08)


def move_by(q, dx, dy):
    while dx or dy:
        sx = max(-100, min(100, dx)); sy = max(-100, min(100, dy))
        q.rel(sx, sy)
        dx -= sx; dy -= sy


def main():
    acts = sys.argv[1:]
    qargs = build.qemu_args(headless=True, serial="tcp:127.0.0.1:%d,server=on,wait=off" % SERIAL,
                            extra=["-qmp", "tcp:127.0.0.1:%d,server=on,wait=off" % QMP])
    proc = subprocess.Popen(qargs, env=build.tool_env(), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    serial_log = b""
    try:
        ser = qtest.connect(SERIAL, proc)
        q = Qmp(qtest.connect(QMP, proc))
        serial_log += qtest.read_until(ser, b"desktop started", 90)
        time.sleep(2.5)
        screen = [1280, 800]
        i = 0
        while i < len(acts):
            a = acts[i]; i += 1
            if a == "wait":
                time.sleep(float(acts[i])); i += 1
            elif a == "shot":
                ppm = ROOT / "build" / "shot.ppm"
                q.cmd("screendump", {"filename": str(ppm)})
                time.sleep(1.2)
                qtest.ppm_to_png(ppm, acts[i]); i += 1
            elif a == "screen":
                screen[0], screen[1] = int(acts[i]), int(acts[i + 1]); i += 2
            elif a == "moveto":
                x, y = int(acts[i]), int(acts[i + 1]); i += 2
                if "--rel" in sys.argv:
                    move_by(q, -3000, -3000)
                    move_by(q, x, y)
                else:                                   # absolute pointer (VMMouse)
                    q.cmd("input-send-event", {"events": [
                        {"type": "abs", "data": {"axis": "x", "value": x * 0x7FFF // screen[0]}},
                        {"type": "abs", "data": {"axis": "y", "value": y * 0x7FFF // screen[1]}}]})
                time.sleep(0.25)
            elif a == "move":
                move_by(q, int(acts[i]), int(acts[i + 1])); i += 2
            elif a in ("click", "rclick", "dblclick"):
                b = "right" if a == "rclick" else "left"
                for _ in range(2 if a == "dblclick" else 1):
                    q.button(b, True); q.button(b, False)
                time.sleep(0.3)
            elif a == "mdown":
                q.button("left", True)
            elif a == "mup":
                q.button("left", False)
            elif a == "type":
                for ch in acts[i]:
                    if ch.isupper():
                        q.key("shift", ch.lower())
                    elif ch in SHIFTED:
                        q.key("shift", SHIFTED[ch])
                    elif ch in PLAIN:
                        q.key(PLAIN[ch])
                    else:
                        q.key(ch)
                i += 1
            elif a == "key":
                q.key(*acts[i].split("+")); i += 1
            elif a == "log":
                serial_log += qtest.read_until(ser, b"@@never@@", 0.5)
        serial_log += qtest.read_until(ser, b"@@never@@", 0.5)
    finally:
        proc.kill()
    print(serial_log.decode("latin-1").replace("\r", "")[-1500:])


if __name__ == "__main__":
    main()
