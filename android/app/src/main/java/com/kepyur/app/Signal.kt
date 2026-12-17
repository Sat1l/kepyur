package com.kepyur.app

import java.util.Locale
import kotlin.math.max
import kotlin.math.min

// shortcut: first guess, tune on hardware (all of these)
const val WEAK_DB_ANALOG = 15f    // analog's 2-bar line
const val WEAK_DB_HDZERO = 10f    // recordings: 25 dB one antenna, 15.9 / 18.1 dB two, all with a locked picture
const val BAR_FULL_DB = 40f
const val LAT_RISE_MS = 30.0      // over the lowest latency since this lock
const val FPS_DROP = 0.9          // of the highest fps since this lock
const val STUTTER_MS = 100L
const val BACK_MS = 1500L
const val TUNING_MS = 2000L
const val VTX_HOT_LEVEL = 7       // of 8: about 63 °C on most VTXs, 86 °C on the Freestyle V2 (hdzero-vtx)

enum class Tone { NONE, TEXT, MUTED, ACCENT, CAUTION, CRITICAL }   // edges: worst wins by this order
data class AntennaRow(val letter: String, val text: String, val fraction: Float, val tone: Tone,
                      val active: Boolean = false)  // Diversity "Best": this antenna is the one receiving
data class Pill(val title: String, val detail: String, val tone: Tone)
data class VideoState(val channel: String, val antennas: List<AntennaRow>, val fps: String, val fpsTone: Tone,
                      val lat: String, val latTone: Tone, val edge: Tone, val pulse: Boolean,  // edge: all four sides
                      val pill: Pill?, val showStatic: Boolean, val stutterMs: Long,  // stutterMs 0 = none
                      val temp: String? = null, val tempTone: Tone = Tone.TEXT)     // temp null = no row

class SignalTracker {
    private var tunedAt: Long? = null
    private var lockedSinceTune = false
    private var wasLocked = false
    private var backUntil = Long.MIN_VALUE
    private var minLat = Double.POSITIVE_INFINITY
    private var maxFps = 0.0
    private var lastDropped = 0L

    fun tuned(nowMs: Long) {
        tunedAt = nowMs; lockedSinceTune = false; wasLocked = false; backUntil = Long.MIN_VALUE
    }

    fun update(s: RadioStatus, nowMs: Long, unplugged: Boolean): VideoState {
        val w = s.watch
        val locked = !unplugged && w?.locked == true
        if (locked && !wasLocked) {  // a new lock: fresh baselines
            if (lockedSinceTune) backUntil = nowMs + BACK_MS
            lockedSinceTune = true; minLat = Double.POSITIVE_INFINITY; maxFps = 0.0; lastDropped = w!!.dropped
        }
        wasLocked = locked
        val waiting = w != null && !locked && !unplugged
        val tuning = waiting && tunedAt?.let { nowMs - it < TUNING_MS } == true
        val searching = waiting && !tuning && !lockedSinceTune
        val lost = waiting && !tuning && lockedSinceTune

        val weak = if (w?.kind == Native.HDZERO) WEAK_DB_HDZERO else WEAK_DB_ANALOG
        val antennas = s.antSnrDb.ifEmpty { listOfNotNull(s.snrDb) }.mapIndexed { i, db ->
            val letter = ('A' + i).toString()
            // HDZero in Best reads the receiving antenna alone: the other's figure is an estimate from the levels
            val est = if (w?.kind == Native.HDZERO && s.antActive != null && s.antActive != i) "~" else ""
            when {
                lost || unplugged -> AntennaRow(letter, "lost", 0f, Tone.CRITICAL)
                !locked && !searching -> AntennaRow(letter, "—", 0f, Tone.MUTED)
                db.isNaN() -> AntennaRow(letter, "—", 0f, Tone.CAUTION)  // a dead antenna on a live link is a warning
                // HDZero's front end reports 0 while unlocked: no reading
                w?.kind == Native.HDZERO && !locked && db <= 0 -> AntennaRow(letter, "—", 0f, Tone.CAUTION)
                else -> AntennaRow(letter, est + "%.0f dB".format(Locale.US, db), (db / BAR_FULL_DB).toFloat().coerceIn(0f, 1f),
                                   if (searching || db < weak) Tone.CAUTION else Tone.TEXT)
            }.copy(active = s.antActive == i)
        }

        var edge = Tone.NONE   // all four edges: the picture, not the antennas (their rows say those)
        fun both(t: Tone) { edge = maxOf(edge, t) }
        var fpsTone = Tone.MUTED; var latTone = Tone.MUTED; var stutter = 0L
        if (locked) {
            w!!
            fpsTone = Tone.TEXT; latTone = Tone.TEXT
            if (w.poor) both(Tone.CAUTION)   // the decoder calls the picture hard to fly on
            if (w.latencyMs > 0) {  // 0: not measured yet
                if (w.latencyMs > minLat + LAT_RISE_MS) latTone = Tone.CAUTION
                minLat = min(minLat, w.latencyMs)
            }
            val fpsDrop = w.fps < FPS_DROP * maxFps
            if (fpsDrop || w.dropped > lastDropped) fpsTone = Tone.CAUTION   // a dropped frame alone: the readout, not the edges
            maxFps = max(maxFps, w.fps); lastDropped = w.dropped
            if (fpsDrop || latTone == Tone.CAUTION) both(Tone.CAUTION)
            if (nowMs < backUntil) both(Tone.ACCENT)
            // a held HDZero frame: the readout says so, the edges stay calm
            if (w.kind == Native.HDZERO) s.frameAgeMs?.takeIf { it > STUTTER_MS }?.let { stutter = it; fpsTone = Tone.CAUTION }
        }
        // "fallback": a watch at 20 MS/s after faults, steady for the rest of it (a warning); "unstable": faulting now
        val usbBad = w != null && w.usb == "unstable" && !unplugged
        if (usbBad) { both(Tone.CRITICAL); fpsTone = Tone.CAUTION }
        if (w != null && w.usb == "fallback" && !unplugged) { both(Tone.CAUTION); fpsTone = Tone.CAUTION }
        if (lost || unplugged) both(Tone.CRITICAL)

        val ch = w?.let { channelLabel(it.name, it.mhz) } ?: ""
        val pill = when {
            unplugged -> Pill("Adapter unplugged", "plug it back in", Tone.CRITICAL)
            s.mode == "scan" -> Pill("Scanning…", "step ${s.scanStep} of ${s.scanSteps}", Tone.TEXT)
            usbBad -> Pill("USB link unstable", "", Tone.CRITICAL)
            tuning -> Pill("Tuning", ch, Tone.TEXT)
            // HDZero in a mode the decoder does not take: no picture will come until the pilot changes it
            s.undecoded != null && waiting -> Pill("Can't show ${s.undecoded}", "set the VTX to 720p60, 540p90 or 1080p30", Tone.CAUTION)
            searching -> Pill("Searching", ch, Tone.CAUTION)
            lost -> Pill("Signal lost", "picture returns by itself", Tone.CRITICAL)
            s.mode == "idle" && s.pilots.isEmpty() -> Pill("No signal", "", Tone.TEXT)
            else -> null
        }
        return VideoState(ch, antennas,
            if (locked) "%.1f".format(Locale.US, w!!.fps) else "—", fpsTone,
            if (locked) "%.0f ms".format(Locale.US, w!!.latencyMs) else "—", latTone,
            // static only until this channel's first picture: after a loss the last frame stays (where it went down)
            edge, edge == Tone.CRITICAL, pill, !locked && !lockedSinceTune, stutter,
            s.vtxTemp?.takeIf { locked && w!!.kind == Native.HDZERO }?.let { "$it/8" },
            if (s.vtxHot) Tone.CRITICAL else if ((s.vtxTemp ?: 0) >= VTX_HOT_LEVEL) Tone.CAUTION else Tone.TEXT)
    }
}

enum class AppState { NO_ADAPTER, PERMISSION, SWITCHING, OPENING, RUNNING, USB2, ERROR }
enum class Sheet { STATUS_CARD, PANEL, NONE }   // PANEL: the channel panel held open as the start screen

// Unplugged mid-flight keeps the video view (last frame, red edges, pill) instead of the start-up card.
fun sheetFor(state: AppState, mode: String, flying: Boolean): Sheet = when {
    state == AppState.NO_ADAPTER && flying -> Sheet.NONE
    state != AppState.RUNNING -> Sheet.STATUS_CARD
    mode == "idle" -> Sheet.PANEL
    else -> Sheet.NONE
}
