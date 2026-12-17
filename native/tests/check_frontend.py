#!/usr/bin/env python3
"""Front end against the Python reference (spike/out/ref, from spike/export_ref.py).

    check_frontend.py HDZ_REPLAY NAME...    cells of every frame both find, notch carriers 64-80 counted apart
    check_frontend.py --partial HDZ_REPLAY  r1-g12 cut in the middle of frames: no frame from a partial picture
    check_frontend.py --lastrow HDZ_REPLAY  the last picture row is whole (its last 10 units are picture, not grey)
    check_frontend.py --chunks HDZ_REPLAY   push in chunks of 1, 4097 and 65536 pairs: identical frames
    check_frontend.py --noise HDZ_REPLAY    VTX off (off-r1): no lock, no frame, exit 0
    check_frontend.py --offset HDZ_REPLAY   r1-g12 at a +3 MHz wrong offset: no lock, no frame
    check_frontend.py --timeline HDZ_REPLAY cut30 (VTX off 8.25-17.65 s): --frames keeps 60 frames a second through
                                            the outage by repeating the last good frame (spec, Verification 3)
    check_frontend.py --pipe HDZ_REPLAY     r1-g12 read from a pipe (as live.sh feeds it): same frames as from the file

A reference frame whose own pilot-phase sequence breaks the 4-symbol cycle (ofdm.pilot_phase misread a symbol,
which shifts all its later cells by one) is wrong by construction and left out. The spec's bar is 99.9 % of cells
outside the notch, or the Python's agreement with itself where that is lower (python_self.py: on the weak
recordings the reference's own decisions are the limit). To catch drift, each recording is also held to what the
native decoder measured when this was written: the mean within 0.05 points, every frame within 0.5 points of the
worst frame then, every clean reference frame found, and no more frames than the recording's length allows.
"""
import os
import subprocess
import sys
import tempfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
SPIKE = os.environ.get("KEPYUR_HDZ_SPIKE") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "kepyur-hd", "spike")
REF = os.path.join(SPIKE, "out", "ref")
STREAM = 334180  # the cells the reference has: 89 rows and 50 units of the 90th
WHOLE = 334800   # a 720p60 frame of the tool's --bits: 90 whole rows
NOTCH = (64, 80)
SELF = {"colours": 0.96642, "gratings-22": 0.99558}  # python_self.py, 2026-11-20 (r1-g12: 0.99994)
MEASURED = {  # native decoder, 2026-11-20: (mean, worst frame), cells equal outside the notch
    "r1-g12": (0.99982, 0.99968), "colours": (0.98179, 0.90577), "gratings-22": (0.99708, 0.98888),
    "edges-05": (0.99970, 0.99953), "levels-10": (0.99973, 0.99968)}
COMB = np.array([k for k in range(-444, 445) if k % 8 == 4])


def run(tool, name, *extra):
    """The tool's frames (n x STREAM) and its status line."""
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "bits")
        r = subprocess.run([tool, os.path.join(SPIKE, "rec", name + ".cs16"), "--bits", out, *extra],
                           check=True, capture_output=True, text=True)
        return np.fromfile(out, np.uint8).reshape(-1, WHOLE)[:, :STREAM], r.stdout.strip()


def reference(name):
    """Cells, notch mask and carriers of the reference frames."""
    cells = np.fromfile(os.path.join(REF, name + ".cells"), np.uint8).reshape(-1, STREAM)
    carrier = np.fromfile(os.path.join(REF, name + ".carrier"), np.int16).reshape(-1, STREAM)
    return cells, (carrier >= NOTCH[0]) & (carrier <= NOTCH[1]), carrier


def phase_breaks(carrier):
    """Pilot-phase cycle breaks in one reference frame, read off which comb carriers each symbol leaves out."""
    segs = np.split(carrier, np.flatnonzero(np.diff(carrier) > 0) + 1)[1:-1]  # whole symbols (highest carrier first)
    ph = []
    for sg in segs:
        present = np.zeros(1024, bool)
        present[sg + 513] = True
        miss = np.flatnonzero(~present[COMB + 513] & ~((COMB >= -8) & (COMB <= 3)))
        ph.append(int(np.bincount(miss % 4, minlength=4).argmax()))
    return sum(b not in ((a - 1) % 4, (a - 2) % 4) for a, b in zip(ph, ph[1:]))  # -2: a QPSK-like symbol skipped


def match(got, ref, notch, clean, window=48):
    """Per clean reference frame, the best tool frame near it (the tool starts at 0 s, the reference at 0.05 s and
    skips frames across its 0.26 s chunk boundaries, so the tool runs ahead): (shares outside, inside the notch)."""
    out = []
    for j in np.flatnonzero(clean):
        best = (0.0, 0.0)
        for i in range(j, min(j + window, len(got))):
            eq = got[i] == ref[j]
            a = eq[~notch[j]].mean()
            if a > best[0]:
                best = (a, eq[notch[j]].mean())
        if best[0] >= 0.8:  # the same frame (different frames agree on 17-31 %)
            out.append(best)
    return np.array(out).reshape(-1, 2)


def frontend(tool, names):
    ok = True
    for name in names:
        got, status = run(tool, name)
        ref, notch, carrier = reference(name)
        clean = np.array([phase_breaks(c) == 0 for c in carrier])
        m = match(got, ref, notch, clean)
        out, inside = m.mean(0) if len(m) else (0.0, 0.0)
        worst = m[:, 0].min() if len(m) else 0.0
        mean0, worst0 = MEASURED[name]
        bar = max(min(0.999, SELF.get(name, 1.0)), mean0 - 0.0005)
        most = int(os.path.getsize(os.path.join(SPIKE, "rec", name + ".cs16")) / 4 / 40e6 * 60) + 1
        good = (out >= bar and worst >= worst0 - 0.005 and len(m) == clean.sum() and len(ref) - 3 <= len(got) <= most)
        ok &= good
        print(f"{name}: {status} | tool {len(got)} frames (at most {most}), reference {len(ref)} ({(~clean).sum()} with "
              f"phase breaks), matched {len(m)}; cells equal {out * 100:.3f} % outside carriers 64-80 (bar {bar * 100:.2f}), "
              f"worst frame {worst * 100:.2f} % (floor {(worst0 - 0.005) * 100:.2f}), {inside * 100:.1f} % inside "
              f"{'ok' if good else 'FAIL'}")
    return ok


def partial(tool):
    """r1-g12 from 0.013 s for 0.5 s (both ends inside a frame): every delivered frame must equal, at >= 99.9 %
    outside the notch, a frame of the whole-file run (itself checked against the reference by `frontend`; the
    reference has no frames before 0.05 s nor across its chunk boundaries, so it cannot vouch for all of them)."""
    whole, _ = run(tool, "r1-g12")
    part, status = run(tool, "r1-g12", "--start", "0.013", "--seconds", "0.5")
    ref, notch, _ = reference("r1-g12")
    mask = ~notch[0]  # the notch cells of any frame: close enough to leave junk out of a match score
    worst = 1.0
    for f in part:
        worst = min(worst, max((f == w)[mask].mean() for w in whole))
    in_ref = sum(max((f == r)[mask].mean() for r in ref) >= 0.999 for f in part)
    good = len(part) >= 25 and worst >= 0.999
    print(f"partial: {status} | {len(part)} frames, worst match with the whole-file run {worst * 100:.3f} %, "
          f"{in_ref} also in the reference {'ok' if good else 'FAIL'}")
    return good


def frames(tool, rec, *extra):
    """RGBX frames (bytes) and the status text of `hdz_replay REC --frames`."""
    r = subprocess.run([tool, os.path.join(SPIKE, "rec", rec + ".cs16"), "--frames", *extra], capture_output=True, check=True)
    return r.stdout, r.stderr.decode().strip()


def last_row(tool):
    """The picture's last 8 lines right of column 800 (the 90th row's last 10 units) are picture, not grey: their
    cells come with the next frame's first symbols (kepyur before 2026-12-10 left them out: 3 distinct values)."""
    got, status = frames(tool, "r1-g12")
    pic = np.frombuffer(got, np.uint8).reshape(-1, 720, 960, 4)[10:, 712:, 800:, :3]
    values = len(np.unique(pic))
    print(f"last row: {status} | {len(pic)} frames, {values} distinct values in its last 10 units")
    return len(pic) > 50 and values > 50


def chunks(tool):
    runs = {c: frames(tool, "r1-g12", "--seconds", "0.3", "--chunk", c) for c in ("1", "4097", "65536")}
    n = {c: len(f) // (960 * 720 * 4) for c, (f, _) in runs.items()}
    good = n["65536"] >= 10 and runs["1"][0] == runs["65536"][0] and runs["4097"][0] == runs["65536"][0]
    print(f"chunks: frames per chunk size {n}, {'identical' if good else 'DIFFERENT'}")
    return good


def pipe(tool):
    want, _ = frames(tool, "r1-g12", "--seconds", "0.3")
    cat = subprocess.Popen(["cat", os.path.join(SPIKE, "rec", "r1-g12.cs16")], stdout=subprocess.PIPE)
    # (--band: without it the tool reads the recording's start twice, to tell the band, which a pipe cannot give)
    r = subprocess.run([tool, "/dev/stdin", "--band", "27", "--frames", "--seconds", "0.3"], stdin=cat.stdout, capture_output=True)
    cat.stdout.close(), cat.kill(), cat.wait()
    good = r.returncode == 0 and len(want) > 0 and r.stdout == want
    print(f"pipe: exit {r.returncode} {r.stderr.decode().strip()} | {len(r.stdout) // (960 * 720 * 4)} frames, "
          f"{'same' if good else 'DIFFERENT'} as from the file")
    return good


def no_lock(tool, rec, *extra):
    r = subprocess.run([tool, os.path.join(SPIKE, "rec", rec + ".cs16"), *extra], capture_output=True, text=True)
    status = r.stdout.strip()
    good = r.returncode == 0 and " frames 0 " in " " + status and " locked 0 " in status
    print(f"{rec} {' '.join(extra)}: exit {r.returncode} | {status} {'ok' if good else 'FAIL'}")
    return good


def timeline(tool):
    rec = os.path.join(SPIKE, "rec", "cut30.cs16")
    r = subprocess.run([tool, rec, "--start", "7", "--seconds", "13", "--frames"], capture_output=True, check=True)
    n = len(r.stdout) // (960 * 720 * 4)
    good = 13 * 60 - 6 <= n <= 13 * 60 + 1  # all but the few before the first lock
    print(f"timeline: {r.stderr.decode().strip()} | {n} frames out for 13 s (want {13 * 60 - 6}..{13 * 60 + 1}) "
          f"{'ok' if good else 'FAIL'}")
    return good


if __name__ == "__main__":
    modes = {"--pipe": pipe, "--timeline": timeline, "--partial": partial, "--lastrow": last_row, "--chunks": chunks, "--noise": lambda t: no_lock(t, "off-r1"),
             "--offset": lambda t: no_lock(t, "r1-g12", "--offset", "1.0e6")}
    if sys.argv[1] in modes:
        sys.exit(0 if modes[sys.argv[1]](sys.argv[2]) else 1)
    sys.exit(0 if frontend(sys.argv[1], sys.argv[2:]) else 1)
