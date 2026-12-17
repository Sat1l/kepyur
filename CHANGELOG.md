# Changelog

## Unreleased

## v0.0.3 — 2026-12-15

- **wifi-sdr on upstream main of 2026-12-15** (a79f701): the adapter frees a USB 3 stall itself once one has
  been seen (an RX-DMA pulse from its onboard program), no USB 3 link sleep, and a bank judged late per data
  packet. Run on a Quest 3S: analog R4 and HDZero R2, 6 minutes together, one stall restart (before the pulse was
  armed); too short to call the Quest's stalls fixed.

Not yet run on a phone, a Quest or an adapter:

- **Quest: the latency figure read about 2.6 ms too high** at 120 Hz. It counted how long the headset takes to
  show one of the app's own frames; the picture does not go that way, and the headset takes it later (measured on
  a Quest 3S: 11.5 ms from its take to the panel lit, not 14.1). The picture is no sooner, only the figure is right.
- **More from fpvDROID (2026-12-15)**, each change under its author's name:
  - **Analog: a weak signal gets 30 dB of gain** (was 15): about 6 dB less receiver noise, snow turned into a
    colour picture on fpvDROID's measurements. A strong one steps down after a second at the receiver's ceiling,
    and the gain is back up at once when the signal collapses (a quad behind a wall).
  - **Analog: a weak VTX a few MHz off the channel is acquired** and no longer drawn shifted to the left; no
    coloured snow on a weak, filtered signal.
  - **HDZero: more picture in a fade**: headers found in fades, a sample gap costs a frame instead of half a
    second, 540p60 without its grid of wrong blocks, blocks received badly keep the picture before for a frame or
    two instead of flashing, one antenna takes the adapter's offset out (a channel such as R2 that locked badly on
    one antenna now does).
  - **HDZero: less CPU** (the resampler in 16-bit floats on phones, a faster block decoder on arm64), and the front
    end leaves the fastest core while a warm phone caps its clock.
  - **HDZero Auto gain stops at 36 dB** and reads only samples taken at the gain in use.
  - **Phone, Low latency: a picture that froze until a tap** on some phones (a Pixel 10 Pro XL) is fixed.
- **Analog: about 2 dB more reach at the default rate.** The adapter's receive filter was 40 MHz wide where it
  was meant to be 20, so noise and neighbours from beside the channel folded into the picture. Found and
  measured by [fpvDROID](https://github.com/Auburn/fpvDROID); fixed in wifi-sdr. It needs a fixed gain, so:
- **Analog: Auto gain no longer uses the chip's own gain control**, which stepped the gain thousands of times a
  second on FM video (black streaks on a middling signal). Auto is now a fixed gain that drops only while a
  transmitter is close enough to overload the adapter. fpvDROID's.
- **Analog: fainter stripes after each sync and trails after OSD letters are gone** (the adapter's own DC
  filter is undone: fpvDROID's Blind spot repair).
- **Analog: no more grey flicker after a VTX power cycle** that only a channel change cleared (a signal locked
  upside down is found again). fpvDROID's.
- **Two antennas on Combine: a weak picture that only antenna B has is no longer lost** to antenna A's noise.
  fpvDROID's.
- **Late blocks of samples are dropped by the adapter's driver** instead of being used as they are (wifi-sdr's
  own way now; the gap is filled so the picture stays in step).
- **Blocks of samples the adapter sent half-written are blanked** instead of decoded (wifi-sdr now flags them),
  as dropped ones are.
- **Web: the USB reader is wifi-sdr's own now** (it took kepyur's and improved it): a reader that falls behind no
  longer has its blocks overwritten, and 512 reads are kept queued at every rate.
- **HDZero: the decoder is now fpvDROID's**, their fork of kepyur's with what kepyur lacked. Checked on the PC with
  their synthetic transmitter and kepyur's recordings (all of which are 720p60); no mode has been run on a VTX
  with this build:
  - **The bottom right corner of the picture is picture.** Its last 8 lines right of column 800 were flat grey.
  - **540p90 at full sensor (crop) and 1080p30** are decoded, beside 720p60 and the Nano 90's three formats.
    The picture is the mode's own size (720 × 536, 1440 × 1080).
  - **A VTX in a mode that cannot be shown is named**: "Can't show 720p50" in place of an endless search or a
    picture of noise (720p50, 720p30, 1080p24).
  - **The picture's shape follows the VTX**: 16:9 for a wide camera or 1080p30, 4:3 otherwise. On the Quest a
    16:9 picture is as tall as the 4:3 one and wider.
  - **The Lowband.** A scan also looks on L1–L8, E1, F1, F2 and F4, and manual tune offers L1–L8, E1 and F1 for
    HDZero beside the rest. The scan's HDZero part visits 20 channels where it visited 8 and tries each in two
    bands: about two and a half times as long in the simulator, not timed on an adapter. A VTX also seen, weakly,
    on the channel 20 MHz beside its own (F1 and F2) is listed once.
  - **The mode is always found by the app.** The debug options that forced one are gone (`kp_live --format`, the
    web's HDZero format buttons).
  - The Nano 90's 540p60 is received at 40 MS/s like the other modes (was 20).
  - Fine texture is decoded at 0.7 of the strength kepyur used (fpvDROID's choice from their recordings: less
    of a woven ripple over grass, leaves and sky), and colour is worked out for each pixel. Not compared on our
    own pictures.
  - **A cost on a weak signal:** on our recording of a fading signal, whose picture is speckled but watchable,
    it shows 172 frames where the old decoder showed 184 (about 6 % fewer, spread over the recording). About
    half of that is frames whose header noise made read as another mode, which the old one-mode decoder never
    asked; the rest is not traced.

## v0.0.2 — 2026-12-05

- **Analog keeps its picture on a weak signal.** Where the picture used to tear, drop fields and go to
  "no signal", it now stays in place and gets snowy instead: the line and field timing are held through
  noise and short dropouts (up to 5 s, then it searches again), and a narrower channel filter comes in by
  itself while the signal is noisy. On a bench recording with noise added the old decoder showed 150 of 297
  pictures at 4 dB carrier-to-noise and lost lock three times; this one shows all of them and loses none.
  The decoder work is [fpvDROID](https://github.com/Auburn/fpvDROID)'s, brought back into kepyur. Not yet
  flown.
- **Colour filter for PAL too.** Settings → Video → Colour filter (was NTSC colour filter) is fpvDROID's comb
  filter over whole lines, which works on both standards.
- **The NTSC picture is 720 × 484** (was 480) and a little wider on both standards: the whole camera picture and
  the outer OSD characters, which were cut by about a third.

- **HDZero keeps its picture on a weak signal.** The picture used to freeze well before the signal was
  unusable: the start of each frame was no longer recognised in noise, although the picture itself was still
  nearly clean. It now keeps coming, more and more speckled, until the signal is really gone, and parts that are
  noise alone are left out so the last good picture stays in their place. On recordings of a VTX on a drone
  indoors it showed between a tenth and three quarters of the frames before and nearly all of them now; with
  noise added on the bench the picture now lasts about 8 dB further.

- **Fewer stutters with HDZero on phones.** With the low-latency picture the stream from the adapter restarted
  20 to 40 times a minute on one phone, each a 0.2 s freeze. A block of samples that arrives late or with a
  part missing is now used as it is, the missing part blank, instead of starting the stream over.

- **Analog is watched at 20 MS/s from the start.** The picture is the same as at 40 (the adapter's filter passes
  the same 20 MHz either way) for half the data: less work for the phone and a steadier USB link. Before, a
  watch began at 40 and fell back to 20 only after the link had faulted three times.

- **Starts on the last channel.** Opening the app goes straight back to the channel last watched instead of
  waiting on the start panel for a tap on Last used. The panel is a swipe in from the right edge away.

- **Lower latency on phones.** The picture is drawn straight to the screen, and each part of it as soon as it
  is received instead of once the whole frame has arrived. By the app's own readout on one phone, analog went
  from 17 to 8 ms and HDZero from 21 to 10 ms; the top of the picture gains the most, the bottom nothing. A
  seam can show across fast motion: Settings → Video → Low latency turns it off. Phones that cannot draw
  straight to the screen show whole frames as before. On the Quest the picture is handed to the headset part
  by part as well; how much sooner the headset shows it has not been measured.

- **Web version: the phone app in the browser.** HDZero (with its OSD, at 40 MS/s) as well as analog,
  both antennas (Combine or Best), the NTSC colour filter, the channel panel and manual tune with
  recent channels, Settings, the readout, warning stripes, stats, and the video view kept on an unplug (a
  replug returns to the channel). It works offline once opened and can be installed as an app. Keys: `C`
  channels, `S` stats, `F` full screen, `Esc` closes. Not yet tried on hardware: HDZero in the browser, and
  how much CPU drawing 60 fps HDZero costs there.

- **Diversity: Combine or Best.** Settings → Video → Diversity is now a choice. Combine adds both antennas
  together, as before. Best receives on the better antenna alone, for about the CPU of one antenna; the link
  status marks the antenna that is receiving. "Off" (antenna A only) is gone: if you had Diversity off you now
  get Best.

## v0.0.1 — 2026-11-30

First release. Two APKs:
- `kepyur-v0.0.1-android.apk` — Android phones
- `kepyur-v0.0.1-quest.apk` — Meta Quest 3 / 3S

### New
- **HDZero.** Kepyur now receives HDZero as well as analog. One scan finds both; the
  HDZero OSD is drawn over the video, and the readout shows the VTX's temperature level.
- **Meta Quest 3 / 3S.** An immersive build: the picture is fixed to your head, with
  passthrough or black around it, and adjustable size and distance. The channel list and
  settings open in a window (left palm-up pinch, or the left controller's menu button).
- **Two antennas**, on by default, combined for a cleaner picture; signal per antenna on
  the readout.
- **Latency** measured and shown in the readout.

### Changed
- New phone interface: the channel panel is the start screen with your last-used
  channels, a manual tune grid with recent channels, Settings (Video, Link status,
  About with a USB test), the readout at any screen edge, warning stripes, and stats in
  the top-left corner. Controls fade out; a second tap on the picture hides them.
- After a signal loss the last frame stays on screen instead of static, so you can see
  where the drone went down.
- Back to the last channel after an unplug mid-flight.
- A rescan drops a channel that has gone off the air.
- Analog decoding about twice as fast (Quest 3S).

### Known issues
- Quest: the USB adapter's stream stops every one to four minutes; the app reopens it,
  about 2.5 s without a new frame.
