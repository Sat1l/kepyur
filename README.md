# Kepyur

## What's different from the original

This fork adds a native macOS receiver for one TP-Link Archer T3U Plus (`2357:0138`) and live HDZero Nano 90 decoding. It tracks the last upstream revision before HDZero removal (8d4cc73). The Mac app shares the updated analog DSP and keeps this fork’s Nano 90 decoder, radio and pinned Archer driver. Other builds use upstream’s multi-mode HDZero receiver. The Android, Quest and web instructions from the original project follow below. [Upstream baseline](https://github.com/gilankpam/kepyur/tree/8d4cc732b6685929552ec60aa09b050910bb7b41)

### Run it on a Mac

On Apple Silicon, install Apple's Command Line Tools and Homebrew, then run

```sh
git clone https://github.com/Sat1l/kepyur.git
cd kepyur
brew install cmake ninja pkg-config libusb
./scripts/build-macos.sh
open build/macos/Kepyur.app
```

The build targets macOS 14 or later, fetches the pinned receiver sources, builds the adapter firmware, bundles libusb and signs the app locally. The first build also fetches checksum-verified GNU binutils if a MIPS toolchain is needed. Reception runs locally.

Connect the Archer over USB 3 and click **Connect**. Choose a signal under **Found channels**, or select the video mode, enter a channel or frequency, and click **Tune**. For a Nano 90 transmitting at 540p90 on R1, select **HDZero 540p90** and enter `R1` or `5658` MHz. **Preview** exercises the analog decoder and display with generated NTSC bars.

### Receiver, decoder and output

- **Reception.** The app combines the Archer's two receive paths on the tuned channel. It corrects the narrow dip near the receiver's tuning frequency before resampling. The adapter firmware skips expired sample banks, and the USB driver reports gaps so the receiver can resume after late transfers. A macOS activity assertion keeps capture scheduled when the viewer loses focus. [Pinned receiver changes](https://github.com/Sat1l/wifi-sdr/commit/f22a24df2b295aed840c18dce03eea48c2a86d03)
- **HDZero.** The CPU resamples each antenna from 40 to 27 MS/s, synchronizes OFDM symbols, runs a 1,024-point FFT, combines the carriers and reconstructs the picture. The port integrates fumimatsu's Nano 90 picture layouts and extends them to live 540p90 framing and raw-sample replay. Apple Silicon optimizations cover the mixer and filter, FFT input rotation, carrier processing, block decoding and colour conversion. [Upstream PR #10](https://github.com/gilankpam/kepyur/pull/10) · [Decoder details](native/macos/archer/dsp/hdz/README.md)
- **Playback.** **Low latency** updates HDZero 540p90 in strips when reception is clean. The lower rows hold the last accepted picture until new rows arrive. If a candidate with a preview is discarded, the viewer restores the last accepted picture. **Stable** schedules complete frames with a 40 ms presentation buffer to smooth bursts in USB delivery.
- **Chroma repair.** Enable it in **Stable** to reduce isolated off-color blocks in HDZero 540p90. The receiver checks the surrounding blocks and the preceding accepted picture before changing color.
- **Chroma denoise.** Enable it in either playback mode to reduce fine color grain in HDZero 540p90. It filters the chroma locally as rows decode.
- **OBS.** Enable **OBS Output**, add a **Syphon Client** source in OBS and select **[Kepyur] FPV Video**. Kepyur publishes the decoded frames directly. OBS Studio 32.1 was tested with its OpenGL renderer. Its Metal renderer can show a blank source.

### What we tested

Live tests used an M1 Pro MacBook Pro, a physical Archer T3U Plus and HDZero transmitters on R1 at 60 and 90 fps. We also exercised USB recovery, background capture with the transmitter off, synthetic NTSC preview, and Syphon output with the viewer hidden.

We saved both antenna signals and replayed the same samples with Archer correction enabled. The table compares the builds immediately before and after the final resampler change. Timings are medians of four interleaved benchmark batches per build. Each batch takes the fastest of three in-memory decodes. USB capture and display latency are outside the timer.

| R1 recording | Resampling | Full CPU decode | Output check |
|---|---:|---:|---|
| 540p90, 3 seconds | 0.550 → 0.409 s | 1.254 → 1.115 s | 269/269 frames byte-identical, zero reported drops |
| 720p60, 5 seconds | 0.915 → 0.651 s | 2.162 → 1.902 s | 292/292 frames byte-identical, one reported drop in both builds |

The resampler also produced identical samples across 80 combinations of tuning offset, correction setting and input chunk size. The HDZero unit checks and all eight desktop regression tests passed. To benchmark your own pair of R1 `.cs16` recordings, run

```sh
build/macos/hdz_replay r1.cs16 --b r1-b.cs16 --offset -2000000 --correct-dc-notch --540p90 --bench
```

Omit `--540p90` for the standard 720p60 feed. The sample offset above corresponds to an Archer tuned to 5660 MHz with the transmitter on 5658 MHz.

---

**Watch FPV video on your phone or Meta Quest, analog and HDZero, with a USB Wi-Fi adapter.**

![Scanning: live HDZero video on the left, the channels found so far on the right](docs/scanning.jpg)

<img src="docs/manual-tune.jpg" width="49%" alt="Tune manually: the channel grid, with recent channels on the left"> <img src="docs/settings.jpg" width="49%" alt="Settings: video options, each marked if it costs more CPU">

Plug a TP-Link Archer T4U v3 into your phone or headset, hit Scan, and Kepyur finds every analog and HDZero
video signal in the air and shows you the one you pick. Spectate a race, follow a friend's flight, or keep an
eye on your own quad, with no goggles and no receiver module.

## What it does

- **Analog and HDZero in one app.** One scan finds both: analog across the 5.8 GHz bands (NTSC and PAL, in
  colour) and HDZero on Raceband and the Lowband (720p60, 540p90, 540p60 and 1080p30, at the VTX's 4:3 or 16:9, with
  the pilot's OSD drawn over the picture).
- **Meta Quest 3 / 3S.** An immersive mode with the picture fixed in front of you like goggles, over black or
  your room (passthrough). Adjust the picture size and distance to taste.
- **Two antennas.** The adapter's two antennas are combined for a cleaner picture that holds through fades
  (Settings → Video → Diversity → Combine). Best is there if you want less CPU: it receives on the better
  antenna alone. For now the change from one antenna to the other is a bit rough on HDZero: the picture can
  glitch briefly when it switches.
- **Built for spectating.** Your last-used channels on the start screen, a manual tune grid, signal and
  latency at a glance, warning stripes at the screen's edges when the signal fades, and the last frame kept on screen after a
  signal loss, so you can see where the drone went down.
- **Low latency.** Measured and shown on screen: about 13 ms on a Quest 3S with HDZero.
- **In the browser too.** The [web version](https://gilankpam.github.io/kepyur/) runs the same receiver in
  Chrome or Edge on a computer, analog and HDZero, with the phone app's screens: a laptop ground station
  with nothing to install. It also works offline and can be installed as an app.

## What you need

- A supported **USB Wi-Fi adapter** (see below).
- An **Android phone** (Android 10 or newer, 64-bit) with a USB-C OTG adapter, or a **Meta Quest 3 / 3S**.

## Supported Wi-Fi adapters

| Adapter | USB ID | Status |
|---|---|---|
| TP-Link Archer T4U v3 | `2357:0115` | Tested |
| TP-Link Archer T3U | `2357:012d` | Tested |
| TP-Link Archer T3U Plus | `2357:0138` | Tested |
| Other RTL8812BU adapters with Realtek's own ID | `0bda:b812` | Should work, untested |

Have another USB 3 adapter that [devourer](https://github.com/OpenIPC/devourer) supports? It can be supported
too: [open an issue](https://github.com/gilankpam/kepyur/issues) with the adapter's name and USB ID.

## Get it

Download the latest APK from the [Releases page](https://github.com/gilankpam/kepyur/releases):

- `kepyur-vX.Y.Z-android.apk` for Android phones
- `kepyur-vX.Y.Z-quest.apk` for the Meta Quest 3 / 3S (sideload it with developer mode on)

Newer releases install over older ones. See what changed in the [changelog](CHANGELOG.md).

On the Quest, open the channel list and settings by pinching with your left hand, palm toward you, or by
pressing the left controller's ≡ button.

## Web version

**https://gilankpam.github.io/kepyur/**: plug the adapter into your computer, click Connect, and use your
monitor as the video receiver. Works in Chrome and Edge (Firefox and Safari have no WebUSB). It is the phone
app in a browser window: analog and HDZero (with its OSD), both antennas, the channel panel, manual tune,
Settings and the readout.

- **At the field without internet:** open the page once at home. After that it loads offline, and Chrome or
  Edge can install it as an app (the install icon in the address bar).
- **Keys:** `C` the channel list, `S` stats, `F` full screen, `Esc` closes. Move the mouse over the picture for
  Tune, Stats and Settings.
- **HDZero needs a fast enough computer** and a steady USB 3 link at 40 MS/s. If yours can't keep up, the
  picture stutters and the readout and edges say so (dropped frames, "USB link unstable"). Analog is watched at
  20 MS/s, which leaves the link twice the time.

- **Windows:** swap the adapter's driver for WinUSB once with [Zadig](https://zadig.akeo.ie/) (Options → List All
  Devices → the adapter, e.g. "802.11ac NIC" with USB ID 2357 0115 → WinUSB → Replace Driver). The page walks
  you through it under "First time on Windows?". Untested so far: reports welcome (open the page with `?debug`
  and use Copy report).
- **Linux:** keep the `rtw88_8822bu` driver off the adapter and give your user access to it (a udev rule).
- **macOS:** nothing to set up.

## Known issues

- **Quest:** the picture freezes for about 2.5 s once every one to four minutes while the app restarts the
  adapter. How often depends on the USB-C adapter between the headset and the Wi-Fi adapter, so try another
  one or a shorter path.

## Building and technical notes

How it works, how to build it, and the measurements behind it are in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

The analog decoder's weak-signal work and comb filter, the analog gain, the repair of the adapter's blind spot,
the choice of antenna on a weak signal, and the HDZero decoder as it is now (its modes, the whole last row, the
VTX's picture shape) are [fpvDROID](https://github.com/Auburn/fpvDROID)'s, a fork of kepyur; its picture processing came from [Play RX](https://github.com/scerstt/PlayRX).

Kepyur stands on [wifi-sdr](https://github.com/snokvist/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer),
which turn the adapter's Wi-Fi chip into a software-defined radio.

## License

GPL-2.0 (wifi-sdr is GPL-2.0-only): see [LICENSE](LICENSE). The fonts included from other projects are listed
with their licenses in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Kepyur is an independent project, not affiliated with or endorsed by HDZero, Divimath, TP-Link or Meta.
