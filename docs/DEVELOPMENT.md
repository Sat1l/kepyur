# Kepyur: developer notes

Android FPV receiver for spectating: analog and HDZero. A TP-Link Archer T4U v3 (RTL8812BU) plugged into the
phone streams 40 MS/s raw IQ through [wifi-sdr](https://github.com/snokvist/wifi-sdr) (fork:
`gilankpam/wifi-sdr`, branch `kepyur-android`) and [devourer](https://github.com/OpenIPC/devourer); kepyur
scans the 5.8 GHz bands for analog video and R1..R8 for HDZero, lists the pilots of both in one list, and decodes
the picked one: analog in colour (NTSC and PAL; grey when the colour burst is too weak), HDZero at 960 x 720 with
its OSD.

Releases: CI (`.github/workflows/release.yml`) builds and signs both APKs when a `v*` tag is pushed; the tag must
equal `v` + `versionName` (`android/app/build.gradle.kts`) and `CHANGELOG.md` must have a `## vX.Y.Z` section.
Bump `versionCode` with every release.

The latest phone and Quest APKs from `main` are the rolling **main** pre-release (tag `main-latest`), rebuilt by CI
(`.github/workflows/android.yml`) on every push to `main`. They are debug builds signed with CI's key: when
switching between it, a release, or a locally built kepyur, uninstall first (`adb uninstall com.kepyur.app`).

The web version is the app's own decoder compiled to WebAssembly, talking to the adapter over WebUSB, at 20 MS/s
(what WebUSB can carry); CI (`.github/workflows/pages.yml`) rebuilds it on every push to `main`.

## HDZero

The HDZero decoder lives in `native/dsp/hdz/`; its notes and measurements (speed, gain, two antennas, Quest 3S)
are in [`native/dsp/hdz/README.md`](../native/dsp/hdz/README.md). One radio serves both systems:

- **Scan** for analog, HDZero or both (`Radio::scan(systems)`): HDZero's eight channels first (a third of a
  second), then the analog sweep. Each pilot in the list carries its kind and 1..4 signal bars (analog from its
  SNR, HDZero from its EVM). Neither scan lists the other system's carrier (checked on recordings of both).
- **Watch** any frequency as either system (`Radio::watch(hz, kind)`), whether or not a scan found anything there.
- **Status**: `watch` has the same keys for both systems (kind, channel, locked, fps, bars, antennas, latency,
  load, drops, USB state); each system's own numbers are beside it (`native/radio/radio.h`). `watch.locked`
  means a picture is coming; HDZero's own lock flag (`video.locked`) also comes on, with no frames, on a
  transmitter a channel away.
- The web version stays analog only: HDZero needs 40 MS/s, WebUSB carries 20.

Until the app's screen is redone the HDZero side is reached through the same list (rows say `HDZero`), and from
adb: `scripts/phone.sh scan analog|hdz|both`, `scripts/phone.sh tune 5769 hdz`.

## Layout

- `native/dsp/` — analog video decoder (`demod.cpp` the FM discriminator, `video.cpp` sync and fields, the rest
  its modules: see "Weak signal" below), spectrum + pilot finding. No hardware.
- `native/dsp/hdz/` — HDZero decoder (resampler, OFDM front end, equalizer, block decoder, data link / OSD).
- `native/radio/` — the adapter (wifi-sdr `Receiver`) + a DSP thread: scan, watch, stream test. `radio.cpp` is
  what both systems share, `watch_analog.cpp` and `watch_hdz.cpp` each system's pipeline, `rules.cpp` the list
  and what is watched after a scan.
- `native/jni/` — the app's native side; frames go straight to the video Surface.
- `native/tools/` — desktop: `kp_replay` / `hdz_replay` (recordings), `kp_live` (adapter on this PC), `kp_sim`
  (kp_live against a recording played back as a tunable adapter).
- `native/tests/` — `ctest -L kp` in `build/desktop`. HDZero's checks and the sim's HDZero half need HDZero
  recordings, not in the repository (`-DKEPYUR_HDZ_SPIKE=<dir>`); without them they are left out.
- `android/` — the app (Kotlin, plain Views). `web/` — the web version (`kepyur_web.cpp` + `site/`).
  `scripts/` — build and phone helpers.

## Build

Everything comes from `shell.nix`:

```sh
git clone https://github.com/gilankpam/kepyur && cd kepyur
git submodule update --init third_party/libusb third_party/wifi-sdr
git -C third_party/wifi-sdr submodule update --init external/devourer
nix-shell
scripts/build-desktop.sh      # build/desktop/kp_replay, hdz_replay, kp_live, kp_sim
scripts/build-android.sh      # android/app/build/outputs/apk/phone/debug/app-phone-debug.apk
scripts/build-android.sh quest  # the Quest build: .../apk/quest/debug/app-quest-debug.apk
scripts/build-web.sh          # build/web/site; serve it with: node web/serve.mjs (http://localhost:8080)
```

## On the phone

The adapter takes the USB-C port, so adb runs over Wi-Fi (Developer options → Wireless debugging):

```sh
scripts/phone.sh pair 192.168.1.23:37000 123456   # once ("Pair device with pairing code")
scripts/phone.sh connect 192.168.1.23:41000       # the port on the Wireless debugging screen
scripts/phone.sh install
scripts/phone.sh usbtest    # 60 s at 40 MS/s + 60 s at 20 MS/s, then scan/watch; logs -> logs/
scripts/phone.sh run        # normal start
scripts/phone.sh scan hdz   # while it runs: scan for analog | hdz | both
scripts/phone.sh tune 5769 hdz   # watch a frequency as analog | hdz, found or not
scripts/phone.sh logs NAME  # pull kepyur.log + logcat
scripts/phone.sh record2    # while watching: record 5 s of both antennas into rec/ (see Two antennas)
```

## On the Quest 3 / 3S

The `quest` build is an immersive app: the picture is fixed to the head like goggles, the readout
and edge warnings beside it, black around it or your room (Settings › Quest view › Passthrough).
The channel list, manual tune and settings open in a Horizon window over the scene: pinch with the
left hand, palm toward you, or press the left controller's ≡. Picking a channel closes it.

```sh
export KEPYUR_FLAVOR=quest ANDROID_SERIAL=QUEST_IP:5555   # phone.sh drives the Quest build
scripts/phone.sh install
scripts/phone.sh run        # and scan / tune / logs as on the phone
```

Settings › Quest view: Passthrough (off by default), Picture size 30-60° (default 40°), Distance
0.5-5 m, Stats. Passthrough costs CPU: Horizon holds the CPU at 1.65 GHz (level 3) while it is on,
the speed of a flat app; with it off, levels 4-5 (1.92-2.05 GHz) are allowed (`trade_cpu_for_gpu_amount`
-1). The headset's refresh follows the video (60 fps: 120 Hz). The picture and the overlay are
Android-surface layers the compositor reads itself (`native/quest/`).

First run, Quest 3S, 2026-11-30, HDZero on two antennas: 60 fps, 120 Hz, about 13 ms. The app runs
on cpu3-5 alone (the `immersive` cpuset) and the radio's threads take 2.4 of those three cores at
1.92 GHz (`/proc/PID/task/TID/schedstat`: each waits a fifth of its time for a core; the status line's
per-thread `cpu %` does not show it). Unasked, Horizon picks the CPU level by utilization (`crcs` in
logcat: "Clock levels changed"): 1.92 GHz with dips to 1.65 several times a minute and to 1.38 GHz
during each adapter reopen, and every large run of dropped front-end blocks (4 in 10 min, 105-918
blocks) fell on a dip. So the app asks for `XR_EXT_performance_settings` CPU sustained-high when the
session begins: 2 min after, the level stayed at 4 (1.92 GHz, cores 86 % busy), nothing dropped,
two reopens included. Not measured: longer, in flight, with passthrough on. The margin is still
thin. (`debug.oculus.cpuLevel`, if set over adb, pins the CPU until a reboot and hides all of this.)

## Known issues

**On a Quest the picture freezes for about 2.5 s, once every one to four minutes.** The adapter stops
sending samples in the middle of the stream (the "jam"). The app notices after 0.2 s, tries a restart,
then reopens the adapter (1.6-1.9 s) and carries on; the last frame stays up meanwhile. Seen on a
Quest 3S with analog and with HDZero, and with both adapters tried (`2357:0138`, `2357:0115`); not on
the desktop (15 minutes without one). How often depends on the USB-C adapter between the headset and
the Wi-Fi adapter: 0.9 a minute with one, 0.26 with another (2026-11-30), so try another one, or a
shorter path. The cause is not confirmed: what was measured and ruled out is in
[`native/dsp/hdz/README.md`](../native/dsp/hdz/README.md), "Quest 3S".

## Desktop bench

```sh
build/desktop/kp_replay rec/demo.cs16            # lock numbers
build/desktop/kp_replay rec/r4.cs16 --cnr 8      # with noise added (CNR in an 18 MHz channel)
build/desktop/kp_replay rec/r4.cs16 --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 720x484 -i -
KP_SIM_FILE=rec/r4.cs16 build/desktop/kp_sim --scan   # scan -> watch without hardware
build/desktop/kp_live --scan analog --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 720x484 -framerate 60 -fflags nobuffer -i -
build/desktop/kp_live --watch 5658 --kind hdz --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 960x720 -framerate 60 -fflags nobuffer -i -   # (720p60; 720x536 and 1440x1080 in the other modes)
```

Measured on bench recordings (R4 NTSC VTX on the bench): 96.5 % of lines locked, no lock losses
over 10 s.

## Weak signal

Since 2026-12-04 the analog decoder is [fpvDROID](https://github.com/Auburn/fpvDROID)'s (GPL-2.0, a fork of
kepyur; its picture processing came from [Play RX](https://github.com/scerstt/PlayRX)), taken at its `707d023`.
What it does to keep a picture, each a `DecoderOpts` flag that `kp_replay` turns off to see the others by
themselves:

- `--no-hold`: the line grid held by the fold of many lines when single hsyncs are no longer found
  (`line_hold.h`, `fold.h`; the status line says `held` and counts `holds`), such a signal acquired by that
  fold (`acquire.h`) and its fields found by their half lines (`vert_sync.h`).
- `--no-flywheel`: a field begun where the fields before say when its vertical sync is not found
  (`field_rhythm.h`, `fields coasted`).
- `--no-coast`: through a dropout the lines and fields run on for as long as the lock had lasted, 5 s at most,
  instead of the lock being given up after half a second. The screen shows snow for that long.
- `--no-filter`: a low-pass 7 to 13 MHz wide ahead of the discriminator while the sync is noisy
  (`channel_filter.h`; the status line has `sync snr` and `filter N MHz at` its middle `(levels N spectrum N`: the
  width each rule asks for), and the log a line each time it comes in or changes width), and what it takes of the
  colour given back (`filter_colour.h`).
- `--no-levels`: the sync levels follow a transmitter whose signal jumps or slides with the picture's
  brightness (`sync_levels.h`).

The picture is 720 x 484 (NTSC) / 720 x 576, BT.601's line with a sliver either side (`video_std.h`). The comb
filter (`Radio::set_comb`, Settings' Colour filter) is the whole-line separator (`line_separator.h`), NTSC and
PAL. `PictureOpts::smooth_lines` came with it and has no setting. A held signal counts as locked for the app
(`watch.locked`, and `video.holding` beside it).

**The chip's blind spot, and Settings' Analog at 40 MS/s.** The chip takes out what lies at its own centre (its
DC, `dc_restore.h`), and it tunes on a 5 MHz grid: with the centre nearest the channel that hole is in the video's
swing, on one brightness. On a strong signal the repair puts it back; on a weak one the repair is off, and that
brightness is sparkles (recorded 2026-12-16, an R4 VTX about 2 dB over the noise, `rec/spot-5770` against
`rec/spot-5765`, the same spot with the chip one grid step lower and the same 7 MHz filter: 93.4 → 96.4 % of lines,
26 → 1 fields coasted, the noise on the worst brightness 3 dB down). At 40 MS/s a watch tunes the chip beside the
channel (`rules.h analog_centre`: 4.5 to 7.5 MHz, fpvDROID's off-centre tuning; `kp_live --rate 40`), which clears
any transmitter's swing. At 20 MS/s it does not: the stream ends 10 MHz from its centre, and no step serves every
transmitter (the one that clears a shallow sync puts the DC on a deep one's tip).

**How wide the filter is.** By the sync depth the decoder has from clean lines, smoothed over 0.3 s, and by that
alone once there is one (2026-12-17). Before, the wider of two: six times the deepest sync seen in the last minute,
and far enough to reach the sync tip where the spectrum shows it. Flights with an R4 VTX whose sync is 1.12 MHz deep
(7 MHz) had the filter at 9 to 11 MHz in a quarter of the weak moments: where a fade ends the clean depth reads 1.4
to 1.6 MHz for a few ms, and the deepest seen kept that. And on `rec/edge-near` with noise added the spectrum had
the tip 1.5 MHz too far out: 10 MHz, against 7 the picture over its noise -2.0 → -0.4 dB at `--cnr 9` and -6.8 →
-4.7 dB at 6 (lines 79.9 → 89.8 % and 39.4 → 50.0 %). The two old rules still size the filter of a watch that has
had no clean lines yet. Flown since, before the smoothing: 7 MHz every time it came in, and four times 9 MHz for 3 to
9 ms; with the smoothing not yet. Below about 60 % the lines figure of one replay
jumps by several points with a start 10 ms later; judge a weak-signal change by the picture over its noise on a still
scene, or over several `--start`s.

Old decoder → this one, frames shown / lock losses / lines that found their hsync, noise added with `--cnr`:

| recording | CNR | before | now |
|---|---|---|---|
| `r4`, 3 s (175 frames) | 8 dB | 173 / 0 / 95.9 % | 175 / 0 / 96.6 % |
| | 6 dB | 151 / 0 / 91.0 % | 175 / 0 / 96.4 % |
| | 4 dB | 50 / 0 / 73.0 % | 176 / 0 / 95.1 % |
| | 3 dB | 9 / 1 / 0 % | 175 / 0 / 91.3 % |
| | 2 dB | 0 / 11 / 0 % | 175 / 0 / 84.9 % |
| `ab-still` antenna A, 5 s (297 frames) | 8 dB | 233 / 2 / 0 % | 296 / 0 / 92.5 % |
| | 4 dB | 150 / 3 / 0 % | 297 / 0 / 82.2 % |
| `ab-still` both combined | 4 dB | 262 / 1 / 0 % | 296 / 0 / 95.6 % |
| `ab-still` Best | 4 dB | 224 / 1 / 0 % | 297 / 0 / 91.7 % |

A frame counted is a picture in its place, not a clean one: at 2 to 3 dB it is mostly snow. With `--no-filter`
the lines locked are the old decoder's (84.1 % at 5 dB on `r4`) and the frames are all still there: the filter
is what finds the hsyncs, the hold and the flywheel what keeps the fields. Not measured: a real weak signal,
a flight, a PAL recording (the tests' PAL is synthetic).

Not fpvDROID's as it was: the front end keeps kepyur's hand-vectorised DC sum and halfband, the channel filter is
four outputs at a time by hand, the luma, colour and sync filters run in one pass a piece ahead of the pulse
tracking (`picture_filters.cpp`, rings twice as long: `rings.h`), with the sync path's low-pass in the picture
filters' spare lane and its median without branches. For that the comb filter is taken when the decoder is made
(fpvDROID switches it while decoding). Same lock counters as fpvDROID's code on eleven replays; picture bytes
0.001 to 0.02 % apart, the comb filter's on a clean signal 4.8 % (by one level), and 6.5 % on a signal with
nothing left of it (sync snr under 2). CPU per second of signal, old → fpvDROID's as it was → now: this PC (GCC) demod 73 → 127 → 73 ms
and decode 92 → 170 → 130 ms; a phone's mid core (vivo V2413 cpu4, the NDK's Clang, `kp_replay` on
`bench.cs16`) demod 141 → 194 → 143 and decode 264 → 318 → 263-270. The channel filter, while in, adds 43 ms
(PC) and 82 ms (that core) to the demod at 40 MS/s. The Quest has not been measured.

Taken from fpvDROID on 2026-12-09 (branch `fpvdroid-backports`), none of it run on hardware here:

- **A signal acquired upside down is acquired again** (a0efd2d): the grey flicker after a VTX power cycle.
  `acquire.h` `UpsideDown`; test `acquired_upside_down_then_upright`.
- **Combine on a weak signal** (f565441): where neither antenna's estimate reads a carrier, the antenna whose weak
  reading is higher, not A alone. `dsp/m2m4.h`; `kp_combine_test`.
- **Auto gain is the app's** (dcb5b75): a fixed 15 dB with the chip's frame detector off, 0 dB while the stream is
  clipped. `radio/rules.h` `AnalogGain`; `kp_radio_unit`. With a fixed gain wifi-sdr gives a 20 MS/s stream the
  chip's 20 MHz receive filter (wifi-sdr #39): until then every 20 MS/s watch had the 40 MHz one and 10 to 20 MHz
  from the centre folded in (fpvDROID measured 2 dB on a weak signal). `set_gain(< 0)` has the chip's control, and
  the folding, back.
- **The adapter's DC filter undone** (Blind spot repair, 3f57a59 as of fpvDROID 565a8b6): `dsp/dc_restore.*` and
  `radio/blind_spot_repair.*` as they are, ahead of the combiner; on by default, off with `--ez undc false`
  (phone), `kp_live --no-undc`; `kp_replay --undc` does it on a recording. ctest `dc`.
  On our own recordings (PC, 2026-12-09): `rec/ab-still` (40 MS/s, both antennas, strong) reads 12.6 dB on each
  antenna's constant-envelope estimate as recorded and 25 dB with `--undc`, the same 176 frames and 96.6 % of
  lines either way; it costs about 77 ms a second of IQ there (two antennas at 40 MS/s; a 20 MS/s watch of one
  antenna has a quarter of the samples). `rec/rec-164411` (20 MS/s) comes out the same with and without. Both
  were recorded with the chip's gain control on, which the repair stands aside for while it steps.

**HDZero, 2026-12-10: fpvDROID's decoder whole** (`native/dsp/hdz` is theirs at `565a8b6`; what changed and the
checks: `native/dsp/hdz/README.md`, its first section). How kepyur's own code stands around it:

- **The watch** (`radio/watch_hdz.cpp`) keeps kepyur's threads, strips and queues. It builds the resampler and the
  front end for a band (`hdz::Band`, `Radio::_band`): the wide one at the start of every watch, the narrow
  (540p60) once `hdz::BandProbe` has seen it in two stretches of samples in a row while the front end has no
  lock (`detect_hdz`). Both bands come from the 40 MS/s stream: a change of band builds a new front end and does
  not retune. The mode inside the band is the front end's business; each frame arrives with its `hdz::Mode`.
- **The picture** is the mode's size (`Frame::width`, `height`: 960 x 720, 720 x 536, 1440 x 1080) and changes
  with the mode during a watch. A strip's cells are its own rows' (from its first row's first), decoded to their
  place in the picture.
- **Status JSON**: `hdz_format` (the mode's name, or the one the VTX's status packet names that the decoder does
  not take), `hdz_decoded` (false then: no frames come, `Status::held`), `hdz_band` (27 or 17), `aspect`
  (`"4:3"`, `"16:9"`, `null` while not known: `hdz::picture_aspect`). `hdz_auto` is always true.
- **The apps** (`Status.kt` / `status.js` `pictureAspect`): HDZero at the status's shape, kept while it is null;
  analog 4:3. Quest: `quest::quads(size, distance, wide)`.
- **The scan** tries `kHdzChannels` (20: Raceband, the Lowband, E1, F1, F2, F4), each in the wide band and, with
  no lock, in the narrow. The front end also locks, badly, on the edge of a VTX 20 MHz away (F1 and F2: in
  `kp_sim` a VTX on F1 read -21 dB there and -7 dB on F2), so `merge_pilots` drops an HDZero sighting within
  25 MHz of a better one of the same minute. Not covered: in `kp_sim`, which has no anti-alias filter, a VTX on
  E1 was also listed on R3 (27 MHz) and one on R3 on F2 (28 MHz); whether an adapter shows that is not known.
- **A format cannot be forced** any more (`Radio::set_hdz_format`, `kp_live --format`, the web's `hdzformat`).
- **Checks added**: `ctest -R '^hdz$'` (fpvDROID's on their synthetic transmitter, 387), `hdz_lastrow`,
  `sim_modes` (the radio on made-up VTXs: one that goes between 720p60 and 1080p30, one that says 1080p24, a
  540p60 one found by the scan; `kp_hdz_tests --write` makes their three 480 MB recordings in the build
  directory), the band check under noise in `hdz_unit`. `sim` and `sim_modes` run alone (`RUN_SERIAL`): they are
  real time and count pictures in a fixed stretch of seconds, and beside seven other tests `sim_modes` came
  under its count (57 pictures where it asks 60, nothing dropped by the radio).
- **Kept out of their files, to carry on the next sync** (marked `// kepyur:`): `tools/hdz_replay.cpp` has
  `--bits` back and no `--osd-font`; `tests/hdz_tests.cpp` has no scan and OSD-drawing tests and has `--write`.

Not measured: anything on a phone or a Quest (the decoder's speed on the PC is as before), the scan's time with 20
channels on an adapter (8 took a third of a second), any mode but 720p60 on a VTX.

Left in fpvDROID: tuning beside the channel, its spectrum tab, its radio's HDZero scan (which channels are worth
trying from the band picture) and the OSD drawn into the picture.

**Taken from fpvDROID on 2026-12-15** (565a8b6..ea1b779, branch `fpvdroid-sync`): each of their commits cherry-picked
with its author and message (`git log --author=Jordan`; what kepyur changed in one is its `kepyur:` paragraph, its
source the last line). Nothing of it run on a phone, a Quest or an adapter; `ctest -L kp` (76), the web, phone and
Quest builds.

- **`native/dsp/hdz` is theirs at ea1b779** but `README.md` (kepyur's): 23 HDZero commits, new `channel.cpp`,
  `prefix.cpp`, `doubt.cpp`, `mrc.h`. The resampler always takes the adapter's offset out (`remove_dc()` is gone):
  on `ab-r2-bench-g30` antenna A alone now decodes R2 (374 frames, under 60 before; `check_sim.py`). Blocks
  received badly keep the picture before (`blocks.h` `Hide`): always on in `watch_hdz.cpp`, no setting (fpvDROID's
  default; 3 to 7 % of the decode). The resampler runs in 16-bit floats on arm64 with FP16 (`resample.h`); their
  speed figures are from two phones, not the Quest. Their tests: `hdz_rules`, `hdz_hide`, and `hdz` and
  `weak_signal` as a ctest entry a case (`cmake/case_tests.cmake`, labelled `kp`).
- **The HDZero front end is let off the fastest core while the phone caps its clock** (`cores.h` `PinRule`).
- **Analog**: the fold's read before its sums fixed; colour line by line only on clean bursts; the sync low-pass
  four samples a step with the comb filter (`biquad.h` `FourAhead`); the channel filter wide enough for the sync tip
  and placed where the signal lies (`dsp/carrier_span.*`; a weak VTX 2-3 MHz off the tuning now acquires).
- **Analog Auto gain** is theirs (`radio/analog_gain.*`, `docs/analog-gain.md`): 30 dB for a weak signal, 15 or 0
  for a strong one (a second at the receiver's ceiling), up at once when it collapses; only banks the chip stamped
  at the pick are read. Their gain owner (`GainControl`, `StampedGain`) is not taken: `watch_analog.cpp`
  `watch_gain_analog` does that part. Their levels are from a Pixel 8 Pro: not checked on the T4U or T3U Plus.
- **HDZero Auto gain**: a stretch is read only when every bank of it was taken at the gain in use (no skip after a
  change), and it stops at 36 dB (`rules.h` `GainControl::kTop`).
- **Low latency on the phone**: no compositor auto refresh where the swaps are seen to reach it (`front_buffer.h`;
  a Pixel 10 Pro XL's picture froze until a tap); after 8 that do not, it is started again with auto refresh.

Not taken: their analog speed work (4765a41: it meets kepyur's own vectorised demod), the analog DVR (ea1b779), the
USB stream's framing rewrite and the patched wifi-sdr it needs (1b94654, a387d56), the watch-side HDZero speed-ups
of c8acbf9 (their radio), the spectrum tab (ac45db5).

## Picture grade

The edges turn amber when the watch's status says `"picture":"poor"` (`radio/picture_grade.h`): a half second's
mean of the picture's own measure past a line, ok again past a second one. Lines in `radio/radio.h`, set on
recordings (2026-12-17) by where a frame turns hard to fly on; not yet checked in the air.

- **Analog, `sync_snr`** (the sync's depth over its noise): poor under 7, ok over 9. `kp_replay` prints it.

  | recording | sync snr (per second) | picture |
  |---|---|---|
  | `rec-164411`, `edge-near`, `ab-still` | 110-270 | clean |
  | `ab-move` | 20-72 | clean |
  | `ab-still --cnr 3` | 15-17 (4.5 the first second) | sparkles, flyable |
  | `edge-snowy`, `spot-5765`, `spot-5770` | 10-14 | snowy, flyable |
  | `edge-gone` (held) | 2.8-5.9 | the room barely there |
  | `snow20`, `snow40` (held) | 1.6-3.5 | snow |

  (`bench1m-*`, `edge1-4-*`, `far-*`: no analog carrier found, read 0, left out.)
- **HDZero, damaged share** (the 8 x 8 halves past the hide's limit, frames lost counted whole): poor over 0.45,
  ok under 0.30. `hdz_replay` prints it each second.

  | recording | damaged | picture |
  |---|---|---|
  | `r1-g12` | 0 | clean |
  | `r1-g12 --snr 12` / `10` | 0.06 / 0.19 | a few sparkles: the hide covers them |
  | `phone-124122` (the fade) | 0.04-0.19, 1-5 frames lost a second | clean to the eye |
  | `osd-kepyur-g33-4s` | 0.03-0.18 | clean to the eye |
  | `r1-g12 --snr 8` | 0.44 | busy blocks, the room still readable |
  | `r1-g12 --snr 7` / `6` / `5` | 0.59 / 0.73 / 0.85 | hard to fly on |

## Speed

`kp_replay` ends with the CPU each stage took per second of signal, on one core. `scripts/phone.sh bench` builds it
for arm64 and runs it on the phone or headset (no adapter: 1.2 s of `rec/ab-still.cs16`, one antenna and both, on a
core of the fastest class and one of the next, with the core's clock read during the run).

This PC, 5 s of `rec/ab-still.cs16` (R4 NTSC, 40 MS/s), ms of CPU per second of signal, before → after the
2026-11-30 speed work. The device builds are the NDK's Clang, so beside GCC there is an x86-64 build by that
compiler with the Android toolchain's flags, run here:

| build | demod | decode | decode with the colour filter | combine (two antennas) | unpack, one / two antennas |
|---|---|---|---|---|---|
| GCC | 124 → 72 | 226 → 89 | 290 → 156 | 62 | |
| NDK Clang, x86-64 | 63 → 57 | 248 → **75** | 303 → 129 | 44 | 21.6 → 7.9 / 43.1 → 18.6 |

On a Quest 3S (`scripts/phone.sh bench`, 2026-11-30, headset awake, both decoders in one session; by the wall
clock, so with whatever else the headset ran on that core):

| core, clock read during the run | demod | decode | combine (two antennas) |
|---|---|---|---|
| cpu2 at the 1.65 GHz cap | 371–393 → 309 | 1050–1107 → **489–502** | 252 |
| cpu0 at 1.92 GHz | 293 → 255 | 840 → 397 | 199 |

Before, the decode thread needed more than the capped core had (the live run of that morning dropped 35 blocks
a second from its queue); now it needs half of one. The gain is 2.2 × there against 3.3 × on the PC: the
headset's core is held back by the filters' feedback (a biquad's next sample waits for the last one's two
multiply-adds: 9 ns a sample for one section of four alone, 10.9 ns for both, 18 ns for the seven one after
the other; timed there with the loop on its own). Stage times at the cap, of 490 ms: filters 215, their inputs
and the sync median 65, sync tracking with the bursts, levels and frames 80, the picture 125.

What changed, with the HDZero decoder's methods (plain loops over straight arrays that the compilers vectorise; `dsp/vec.h`,
four floats by the compilers' vector type, where they do not):

- Decoder filters: the eight biquads a sample (sync, luma × 2 and its notch, chroma × 4) are two sections of
  four side by side, over blocks of 1024 samples into the rings (the notch is the second section's fourth lane,
  one sample behind: luma goes into its ring a sample late); the chroma oscillator is a table of turns from the
  block's start; the sync path's median is a pass of its own.
- Sync tracking goes straight to the next sample under the threshold (or overdue) between pulses: 9 in 10
  samples, tested sixteen at a time.
- Picture: per line, each pixel's place among the samples, then luma, chroma, U/V, PAL averaging and RGB as
  separate passes in float (were double arithmetic, ring masks and range tests per pixel).
- Halfband: even and odd places as straight arrays, six products for each output (the filter is the same from
  both ends), four outputs at a time; the DC sum in four parts.
- Radio: a bank's samples are cut from the 32-bit halves of the adapter's words, each antenna in its own loop.

Output: the same up to rounding. Against the frames of the decoder before, on eleven cases (still and moving
takes, 20 and 40 MS/s, 8 dB CNR, colour filter, woven, two antennas): 99.94–99.99 % of bytes equal, none more than
1 apart (3 on the moving take), frames and locked lines the same. Simulated PAL (`fpv_sim.py`) the same, but for
the first frame, where colour comes on 13 lines earlier in one case and later in the other: which way the first
burst's ±45° is read is decided by rounding. The arm64 build under `qemu-aarch64` draws the same frames.

Not measured: a watch on the Quest with this decoder (the status line's `cpu demod / decode`, drops), anything
on the phone. Not done, by size on the Quest: the filters on a thread of their own (they are over half the
decode; the HDZero decoder splits its front end the same way), the combiner's sums on every 4th sample (it is the larger
half of what two antennas add to the demod thread), the colour filter's own loop (two fifths of the decode with
it on). Tried there, no gain: the filters in direct form 1 (14.7 ns a sample), their outputs stored whole and
sorted after (11.6 ns).

## Latency

While watching, the app's label ends with the picture's age in ms when it is handed to the screen: the sum of the
radio's stages, each averaged over the last second's frames (`native/radio/radio.h`, `note_display`). The parts
are in the status (`"latency"`) and in the log's `status:` line:

| part | what | how |
|---|---|---|
| usb queue | a bank of samples waiting for the DSP thread | measured |
| demod | unpack, combine, demod of that bank | measured |
| decode queue | its samples waiting for the decode thread (up to 26 ms when that thread is behind) | measured |
| decode | from there to the finished frame | measured |
| field | a field is shown when it is complete: its last line is new, its first most of a field old; the mean | from the standard: NTSC 7.9 ms, PAL 9.4 ms; 1.0 ms where the phone draws straight into the display's buffer: the field then goes up in strips of 32 lines as they are decoded (Settings → Video → Low latency, on by default); the same on the Quest, where every strip is posted to the picture's layer as it comes, the whole picture each time (485 posts a second, never over 0.7 ms for a buffer: the layer keeps the newest) |
| display | copying the frame and posting it to the screen's queue | measured (the app; 0 in `kp_live`) |

Not in it: the camera and VTX, the adapter and USB before a bank arrives (a bank is 0.2 ms long), the screen after
the post (its compositor and refresh). `kp_sim` on this PC: 0.01 + 0.05 + 0.01 + 0.08 + 7.9 = 8.1 ms.

HDZero is measured the same way, with its own stages: usb queue, resample, front end, equalize (each from the
queue before it to the queue after), decode queue, decode, and `frame` in place of `field`: half the 409 symbols
a frame's picture takes (the 17 before them are its header) plus the 15 symbols the equalizer waits for after a
frame's last, 8.6 ms from the decoder's constants (1.5 ms where the phone draws straight into the display's
buffer: the frame then goes up in strips of 10 picture rows, 80 lines; 2.2 ms on the Quest, in strips of 18 rows,
larger because the whole picture is posted to the layer with each). `kp_sim` on this PC,
one antenna: 0.0 + 0.1 + 0.0 + 0.1 + 0.0 + 1.3 + 8.6 = 10.0 ms. Not measured on a phone or a Quest yet. The
status's `watch.latency_ms` is the total for whichever system is watched.

## Two antennas

The RTL8812BU sends both of its antennas in every sample. Settings → Video → Diversity, **Combine** (the default
in the app; one antenna in `kp_live` and the web version; `kp_live --antennas 2`) adds them in phase before the
FM demodulator, each weighted by how clean it is (`native/dsp/combine.h`): the picture holds through fades that
take out one antenna. The scan still listens on antenna A.

How clean an antenna is, and the phase between the two, are measured in the 10 MHz around the carrier, not over the
whole stream (2026-12-16; `combine.h`). Over the whole stream a weak carrier is under the estimate's floor, more so
at 40 MS/s, and whatever else is in the stream counts as carrier: with the chip tuned beside the channel a tone
16.4 MHz over its centre did, and two antennas were worse than one. Recorded R4 VTX at the edge, both antennas under
the noise, lines that find their hsync with an 8 MHz channel filter (the weak start's), before → after: `rec/edge-gone` (20 MS/s)
41.0 → 54.2 %; `rec/snow20` 18.3 → 19.7 % and the picture over its noise -4.2 → -3.8 dB; `rec/snow40` (the same
spot at 40 MS/s, the chip beside the channel) 6.0 → 16.2 % and -6.9 → -2.3 dB. Strong takes decode as before. It
costs the combiner a third more (PC: 30 → 41 ms a second of signal at 20 MS/s, 60 → 85 at 40).

Diversity **Best** (`kp_live --antennas best`, `kp_replay --select`; debug: `--es diversity best|combine`, and
`--ei antennas 1` for antenna A alone, which the settings no longer offer) receives on one antenna at a time,
for about one antenna's CPU: analog the cleaner one (the combiner's select mode: its sums over an eighth of the
samples, a change of antenna carries the carrier's phase through, so it is free), HDZero the stronger one while
the one in use is weak (`native/dsp/hdz/select.h`; there a change damages its frame, see
`native/dsp/hdz/README.md` "Best antenna"). The status then has `ant_active` (0 = A, 1 = B) and the readout
marks that antenna; HDZero's figure for the idle antenna is an estimate from the two levels (`~17 dB`).
Measured on this PC (2026-12-01): analog, combine 58 ms per second of signal, best 16 ms; `ab-move` frames of
600: A 489, B 558, best 584, combined 585, and with noise added best gets about a third of what combining adds
over the better antenna (348 against 315 and 413); picture noise on the still take with noise added: combined
2.0 to 2.3 dB cleaner than the better antenna, best 0.1 to 0.5 dB. Not measured on a phone or a Quest.

While watching with both, the app's label ends with `A x B y dB` (status `ant_snr_db`): each antenna's carrier
over its noise as the combiner measures it, mean power over mean power for the last second. It is for telling
the antennas apart and seeing a fade, not a CNR to quote: a clean signal on the bench reads 12-14 dB (the
video's fast edges are not constant in amplitude after the receiver's filter and count as noise), the moving
take 6-10 dB (A) and 8-12 dB (B), the still take with noise added to 8 dB CNR 4-6 dB.

```sh
build/desktop/kp_live --watch 5769 --antennas 2 --record 5 rec/take   # rec/take.cs16 + take-b.cs16 + take.json
scripts/antennas.sh rec/take.cs16          # antenna A alone, B alone, both combined: frames and lines locked
build/desktop/kp_replay rec/take.cs16 --b rec/take-b.cs16 --frames | ffplay ...
ctest --test-dir build/desktop -L kp       # the combiner's self-check (ninja -C build/desktop kp_combine_test first)
```

Measured on the PC (T3U Plus, R4 NTSC VTX, 2026-11-30; `scripts/antennas.sh`):

| take | antenna A | antenna B | combined |
|---|---|---|---|
| 10 s, VTX moved around | 489 frames, 3 lock losses, 89.4 % lines | 558, 0, 91.9 % | 585, 0, 95.8 % |
| 5 s still, + noise to 8 dB CNR (`--cnr 8`) | 233, 2, 0 % | 268, 0, 92.4 % | 295, 0, 96.0 % |
| the same at 6 dB CNR | 211, 4, 0 % | 247, 5, 0 % | 285, 0, 94.4 % |

On these adapters antenna B does not lead A (0.4 samples or less; `Combiner::kLeadNs`). The combiner costs
half as much again as the demodulator (61 ms per second of IQ on a Ryzen 9 7900). Not yet measured on the phone.
