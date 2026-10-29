#!/usr/bin/env python3
"""Converts tools/ca/cacert.pem (the Mozilla root store, as shipped by certifi) into the trust store the browser
loads from /etc/ssl/roots.bin: a sequence of [uint32 little-endian length][DER certificate]."""
import base64
import re
import struct
import sys
from pathlib import Path


def convert(pem_path, out_path):
    text = Path(pem_path).read_text(encoding="ascii", errors="ignore")
    certs = [base64.b64decode("".join(m.split())) for m in
             re.findall(r"-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----", text, re.S)]
    Path(out_path).write_bytes(b"".join(struct.pack("<I", len(c)) + c for c in certs))
    return len(certs)


if __name__ == "__main__":
    src = sys.argv[1] if len(sys.argv) > 1 else str(Path(__file__).resolve().parent / "ca" / "cacert.pem")
    dst = sys.argv[2] if len(sys.argv) > 2 else "roots.bin"
    print("%d certificates -> %s" % (convert(src, dst), dst))
