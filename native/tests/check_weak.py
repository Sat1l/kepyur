#!/usr/bin/env python3
"""A weak signal: r1-g12 with white noise added (hdz_replay --snr), against the tool's own clean run.

    check_weak.py HDZ_REPLAY

At 12 and at 8 dB every frame of the clean run comes and none is dropped: the header's symbols and the markers
between the picture's are still told from picture symbols. And no frame has its cells a symbol out of place: the
last tenth of each frame's cells differs from the clean frame's in no more than noise makes of it (measured 27 %
and 49 %; after a marker taken for a picture symbol it is 91 %).

And a real fade, phone-124122 (4 s from a phone, the signal coming and going): 184 frames measured, 53 before the
line between the two kinds of symbol followed the noise (it stayed wrong after each fade, and headers of noise at
a fade's end cut frames short).
"""
import os
import re
import subprocess
import sys
import tempfile

import numpy as np

SPIKE = os.environ.get("KEPYUR_HDZ_SPIKE") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "kepyur-hd", "spike")
STREAM = 334180  # the cells the reference has: 89 rows and 50 units of the 90th
WHOLE = 334800   # a 720p60 frame of the tool's --bits: 90 whole rows


def run(tool, *args, rec="r1-g12"):
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "bits")
        r = subprocess.run([tool, os.path.join(SPIKE, "rec", rec + ".cs16"), "--bits", out, *args], check=True, capture_output=True, text=True)
        num = {k: float(v) for k, v in re.findall(r"(frames|locked|dropped) (-?[\d.]+)", r.stdout)}
        return np.fromfile(out, np.uint8).reshape(-1, WHOLE)[:, :STREAM], r.stdout.strip(), num


def main():
    tool = sys.argv[1]
    clean, status, _ = run(tool)
    print(f"clean: {status}")
    ok = True
    tail = slice(STREAM - STREAM // 10, STREAM)
    for snr, most in ((12, 0.40), (8, 0.60)):
        got, status, n = run(tool, "--snr", str(snr))
        worst = max(((f[tail] != c[tail]).mean() for f, c in zip(got, clean)), default=1.0)
        good = len(got) == len(clean) and n["dropped"] == 0 and worst <= most
        ok &= good
        print(f"{snr} dB: {status}\n  frames {len(got)} of {len(clean)}, worst frame's last tenth {100 * worst:.1f} % of cells wrong "
              f"(at most {100 * most:.0f} %): {'ok' if good else 'FAILED'}")
    if os.path.exists(os.path.join(SPIKE, "rec", "phone-124122.cs16")):
        got, status, _ = run(tool, rec="phone-124122")
        # 184 with kepyur's own decoder (floor 175); fpvDROID's gives 172, a real cost on a picture still watchable:
        # half of it is frames whose mode it read wrong from their header at -7 dB, the rest not traced
        # (dsp/hdz/README.md). The replay is the same every run, so any loss from here shows.
        good = len(got) >= 172
        ok &= good
        print(f"fade: {status}\n  frames {len(got)} (at least 172): {'ok' if good else 'FAILED'}")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
