#!/usr/bin/env python3
"""Headless smoke test: boots FlacOS in QEMU, types commands over the serial
console and optionally saves a screenshot of the framebuffer.

    python tools/qtest.py [--shot out.png] [--wait N] "dir" "type readme.txt" ...
"""
import json
import socket
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
import build  # noqa: E402

SERIAL_PORT, QMP_PORT = 45555, 45556


def connect(port, proc, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        if proc.poll() is not None:
            sys.exit("QEMU exited early (code %s)" % proc.returncode)
        try:
            return socket.create_connection(("127.0.0.1", port), timeout=2)
        except OSError:
            time.sleep(0.3)
    sys.exit("could not connect to port %d" % port)


def read_until(sock, marker, timeout):
    sock.settimeout(0.5)
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        try:
            chunk = sock.recv(4096)
            if not chunk:
                break
            buf += chunk
            if marker in buf:
                break
        except socket.timeout:
            pass
        except OSError:                      # QEMU went away: return what we have
            break
    return buf


def ppm_to_png(src, dst):
    data = Path(src).read_bytes()
    parts = data.split(None, 4)
    w, h = int(parts[1]), int(parts[2])
    pix = data[len(data) - w * h * 3:]
    raw = b"".join(b"\0" + pix[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    Path(dst).write_bytes(png)


def main():
    args = sys.argv[1:]
    shot = None
    wait = 3.0
    while args and args[0].startswith("--"):
        opt = args.pop(0)
        if opt == "--shot":
            shot = args.pop(0)
        elif opt == "--wait":
            wait = float(args.pop(0))
        elif opt == "--cmdfile":
            args = Path(args.pop(0)).read_text(encoding="utf-8").splitlines() + args
    cmds = args

    qargs = build.qemu_args(headless=True, serial="tcp:127.0.0.1:%d,server=on,wait=off" % SERIAL_PORT,
                            extra=["-qmp", "tcp:127.0.0.1:%d,server=on,wait=off" % QMP_PORT])
    proc = subprocess.Popen(qargs, env=build.tool_env(), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        ser = connect(SERIAL_PORT, proc)
        qmp = connect(QMP_PORT, proc)
        prompt = b"\x1b[39m % "          # end of the default zsh-style prompt
        boot = read_until(ser, prompt, 90)
        out = boot
        if prompt not in boot:
            print("!! shell prompt not reached")
        keys = {"<TAB>": "\t", "<UP>": "\x1b[A", "<DOWN>": "\x1b[B", "<LEFT>": "\x1b[D", "<C-d>": "\x04"}
        for c in cmds:
            for k, v in keys.items():
                c = c.replace(k, v)
            ser.sendall(c.encode() + b"\r")
            time.sleep(0.2)
            out += read_until(ser, prompt, 20)
        time.sleep(wait)
        out += read_until(ser, b"@@never@@", 0.5)

        if shot:
            qmp.sendall(json.dumps({"execute": "qmp_capabilities"}).encode() + b"\n")
            time.sleep(0.3)
            ppm = ROOT / "build" / "shot.ppm"
            qmp.sendall(json.dumps({"execute": "screendump", "arguments": {"filename": str(ppm)}}).encode() + b"\n")
            time.sleep(1.5)
            ppm_to_png(ppm, shot)

        text = out.decode("latin-1").replace("\r", "")
        import re
        text = re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", text)
        print(text)
    finally:
        proc.kill()


if __name__ == "__main__":
    main()
