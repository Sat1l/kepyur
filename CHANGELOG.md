# Changelog

## Unreleased

- **Lower latency on phones.** The picture is drawn straight to the screen, and each part of it as soon as it
  is received instead of once the whole frame has arrived. By the app's own readout on one phone, analog went
  from 17 to 8 ms and HDZero from 21 to 10 ms; the top of the picture gains the most, the bottom nothing. A
  seam can show across fast motion: Settings → Video → Low latency turns it off. Phones that cannot draw
  straight to the screen show whole frames as before. On the Quest the picture is handed to the headset part
  by part as well; how much sooner the headset shows it has not been measured.

- **Web version: the phone app in the browser.** HDZero (with its OSD) as well as analog, watched at
  40 MS/s, both antennas (Combine or Best), the NTSC colour filter, the channel panel and manual tune with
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
