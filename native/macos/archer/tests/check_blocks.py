#!/usr/bin/env python3
"""Block decoder against the Python reference (spike/out/ref, from spike/export_ref.py).

    check_blocks.py coef HDZ_REPLAY    coefficients of frame 0, byte for byte
    check_blocks.py rgb HDZ_REPLAY     pictures of frames 0-2 within +-1 per channel
"""
import os
import subprocess
import sys
import tempfile

import numpy as np

REF = os.path.join(os.environ.get("KEPYUR_HDZ_SPIKE") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "kepyur-hd", "spike"), "out", "ref")
NAMES = ["r1-g12", "colours", "gratings-22", "edges-05", "levels-10"]


def coef(tool):
    bad = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name in NAMES:
            prefix = os.path.join(tmp, name)
            subprocess.run([tool, "--coef-from-bits", os.path.join(REF, name + ".cells"), "0", prefix], check=True)
            for ext in (".lcoef", ".ccoef"):
                same = open(prefix + ext, "rb").read() == open(os.path.join(REF, name + ext), "rb").read()
                print(f"{name}{ext}: {'same' if same else 'DIFFERENT'}")
                bad += not same
    return bad == 0


def rgb(tool):
    ok = True
    for name in NAMES:
        ref = np.fromfile(os.path.join(REF, name + ".rgb"), np.uint8).reshape(3, 720, 960, 3).astype(int)
        for f in range(3):
            out = subprocess.run([tool, "--from-bits", os.path.join(REF, name + ".cells"), "--frame", str(f)],
                                 check=True, capture_output=True).stdout
            got = np.frombuffer(out, np.uint8).reshape(720, 960, 4)[..., :3].astype(int)
            d = np.abs(got - ref[f])
            print(f"{name} frame {f}: max diff {d.max()}, pixels differing {(d.max(2) > 0).mean() * 100:.3f} %")
            ok &= d.max() <= 1
    return ok


if __name__ == "__main__":
    sys.exit(0 if {"coef": coef, "rgb": rgb}[sys.argv[1]](*sys.argv[2:]) else 1)
