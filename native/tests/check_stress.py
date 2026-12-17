#!/usr/bin/env python3
"""Tracking and re-lock on made-up long recordings (spike/out/stress, from spike/make_stress.py).

    check_stress.py HDZ_REPLAY

Every delivered frame must equal, at >= 99.9 % outside carriers 64-80, a frame of the tool's own run over
r1-g12 (which check_frontend.py holds to the Python's reference; the reference itself has no frames before
0.05 s nor across its chunk joins). Frame counts are against the reference's 102 frames of r1-g12.
loop: >= 5 x 102 - 5 x 6 frames (lock back within 6 frames of every seam); ppm+-20 and ramp: >= 102 - 3 per
pass; the clock of ppm+-20 within 3 ppm of r1-g12's +-20; the carrier at the end of ramp r1-g12's + 40 kHz
+- 2 kHz.
"""
import os
import re
import subprocess
import sys
import tempfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
SPIKE = os.environ.get("KEPYUR_HDZ_SPIKE") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "kepyur-hd", "spike")
STREAM = 334180  # the cells the reference has: 89 rows and 50 units of the 90th
WHOLE = 334800   # a 720p60 frame of the tool's --bits: 90 whole rows
REF_FRAMES = 102


def run(tool, path):
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "bits")
        r = subprocess.run([tool, path, "--bits", out], check=True, capture_output=True, text=True)
        status = r.stdout.strip()
        num = {k: float(v) for k, v in re.findall(r"(frames|locked|carrier|clock|dropped) (-?[\d.]+)", status)}
        return np.fromfile(out, np.uint8).reshape(-1, WHOLE)[:, :STREAM], status, num


def worst_match(frames, base, mask):
    """The lowest, over `frames`, of the best agreement with any frame of `base` (outside the notch)."""
    sub = mask.copy()
    sub[np.arange(len(sub)) % 16 != 0] = False  # pick the candidate on a 1/16 sample, then score it in full
    worst = 1.0
    for f in frames:
        best = int(np.argmax([(f[sub] == b[sub]).mean() for b in base]))
        worst = min(worst, (f[mask] == base[best][mask]).mean())
    return worst


def stress(tool):
    base, base_status, b = run(tool, os.path.join(SPIKE, "rec", "r1-g12.cs16"))
    carrier = np.fromfile(os.path.join(SPIKE, "out", "ref", "r1-g12.carrier"), np.int16, count=STREAM)
    mask = ~((carrier >= 64) & (carrier <= 80))
    print(f"r1-g12: {base_status}")
    ok = True
    cases = [("loop", 5, lambda n: True),
             ("ppm+20", 1, lambda n: abs(n["clock"] - (b["clock"] + 20)) <= 3),
             ("ppm-20", 1, lambda n: abs(n["clock"] - (b["clock"] - 20)) <= 3),
             ("ramp", 2, lambda n: abs(n["carrier"] - (b["carrier"] + 40e3)) <= 2e3)]
    for name, passes, status_ok in cases:
        got, status, n = run(tool, os.path.join(SPIKE, "out", "stress", name + ".cs16"))
        need = passes * REF_FRAMES - (passes * 6 if name == "loop" else passes * 3)
        worst = worst_match(got, base, mask) if len(got) else 0.0
        good = len(got) >= need and worst >= 0.999 and status_ok(n)
        ok &= good
        print(f"{name}: {status} | {len(got)} frames (need {need}), worst match {worst * 100:.3f} % {'ok' if good else 'FAIL'}")
    return ok


if __name__ == "__main__":
    sys.exit(0 if stress(sys.argv[1]) else 1)
