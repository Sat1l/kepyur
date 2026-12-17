package com.kepyur.app

import org.junit.Assert.*
import org.junit.Test

class SignalTest {
    private fun st(mode: String = "watch", kind: Int = Native.ANALOG, locked: Boolean = true,
                   ant: List<Double> = listOf(24.0, 18.0), snr: Double? = null, fps: Double = 59.9, lat: Double = 38.0,
                   dropped: Long = 0, usb: String = "ok", frameAge: Long? = null, step: Int = 0, steps: Int = 0,
                   pilots: List<Pilot> = emptyList(), active: Int? = null, poor: Boolean = false): RadioStatus {
        val w = if (mode == "watch") Watch(kind, 5695.0, "R2", locked, fps, 4, ant.size.coerceAtLeast(1), lat, dropped, usb, poor) else null
        return RadioStatus(mode, 5695e6, step, steps, w, ant, snr, frameAge, pilots, 0.4, 0, 0, 30.0, emptyMap(), "x", true,
                           antActive = active)
    }

    // Diversity "Best": the status names the receiving antenna
    @Test fun best_marks_the_receiving_row() {
        val v = SignalTracker().update(st(active = 1), 0, false)
        assertEquals(listOf(false, true), v.antennas.map { it.active })
        assertEquals(listOf("24 dB", "18 dB"), v.antennas.map { it.text })      // analog: both readings are real
    }

    @Test fun hdzero_best_idle_is_an_estimate() {
        val v = SignalTracker().update(st(kind = Native.HDZERO, ant = listOf(24.0, 17.0), active = 0), 0, false)
        assertEquals(listOf("24 dB", "~17 dB"), v.antennas.map { it.text })
        assertEquals(0.425f, v.antennas[1].fraction, 1e-6f)
        assertEquals(listOf(true, false), v.antennas.map { it.active })
    }

    @Test fun hdzero_best_unlocked_rows_are_dashes() {
        val t = SignalTracker(); t.tuned(0)
        val v = t.update(st(kind = Native.HDZERO, locked = false, ant = listOf(0.0, 0.0), active = 0), 5000, false)
        assertEquals(listOf("—", "—"), v.antennas.map { it.text })
    }

    @Test fun no_active_no_mark() {
        assertTrue(SignalTracker().update(st(), 0, false).antennas.none { it.active })
        assertTrue(SignalTracker().update(st(ant = emptyList(), snr = 24.0), 0, false).antennas.none { it.active })
    }

    @Test fun good_signal_no_warnings() {
        val v = SignalTracker().update(st(), 0, false)
        assertEquals(Tone.NONE, v.edge); assertNull(v.pill); assertFalse(v.showStatic)
        assertEquals(listOf("A", "B"), v.antennas.map { it.letter })
        assertEquals(listOf("24 dB", "18 dB"), v.antennas.map { it.text })
        assertTrue(v.antennas.all { it.tone == Tone.TEXT })
        assertEquals(0.6f, v.antennas[0].fraction, 1e-6f); assertEquals(0.45f, v.antennas[1].fraction, 1e-6f)
        assertEquals("59.9", v.fps); assertEquals("38 ms", v.lat); assertEquals("R2 · 5695 MHz", v.channel)
        assertEquals(Tone.TEXT, v.fpsTone); assertEquals(Tone.TEXT, v.latTone); assertFalse(v.pulse); assertEquals(0L, v.stutterMs)
    }

    @Test fun vtx_temp_only_on_a_locked_hdzero_link() {
        val hdz = st(kind = Native.HDZERO)
        assertEquals("5/8", SignalTracker().update(hdz.copy(vtxTemp = 5), 0, false).temp)
        assertNull(SignalTracker().update(hdz, 0, false).temp)                                     // no sensor
        assertNull(SignalTracker().update(st(kind = Native.HDZERO, locked = false).copy(vtxTemp = 5), 0, false).temp)
        assertNull(SignalTracker().update(st().copy(vtxTemp = 5), 0, false).temp)                  // analog
        assertEquals(Tone.CAUTION, SignalTracker().update(hdz.copy(vtxTemp = 7), 0, false).tempTone)
        assertEquals(Tone.CRITICAL, SignalTracker().update(hdz.copy(vtxTemp = 8, vtxHot = true), 0, false).tempTone)
    }

    @Test fun weak_antenna_clear_picture_no_edge() {
        // the edges go by the picture: weak antennas show in their rows alone
        val v = SignalTracker().update(st(ant = listOf(8.0, 9.0)), 0, false)
        assertEquals(Tone.NONE, v.edge)
        assertTrue(v.antennas.all { it.tone == Tone.CAUTION })
    }

    @Test fun poor_picture_amber_edge() {
        val v = SignalTracker().update(st(poor = true), 0, false)
        assertEquals(Tone.CAUTION, v.edge); assertFalse(v.pulse)
        assertTrue(v.antennas.all { it.tone == Tone.TEXT })
    }

    @Test fun poor_while_unlocked_is_not_amber() {
        val t = SignalTracker()
        t.tuned(0); t.update(st(), 500, false)
        assertEquals(Tone.CRITICAL, t.update(st(locked = false, poor = true), 3000, false).edge)
    }

    @Test fun poor_beats_back() {
        fun back(poor: Boolean): Tone {
            val t = SignalTracker()
            t.tuned(0); t.update(st(), 500, false); t.update(st(locked = false), 3000, false)
            return t.update(st(poor = poor), 4000, false).edge
        }
        assertEquals(Tone.CAUTION, back(true)); assertEquals(Tone.ACCENT, back(false))
    }

    @Test fun hdzero_uses_its_own_threshold() {
        // 12 dB is weak for analog, a working picture for HDZero
        val v = SignalTracker().update(st(kind = Native.HDZERO, ant = listOf(12.0, 12.0)), 0, false)
        assertEquals(Tone.NONE, v.edge)
    }

    @Test fun one_antenna_only_a_row() {
        val v = SignalTracker().update(st(ant = emptyList(), snr = 24.0), 0, false)
        assertEquals(listOf("A"), v.antennas.map { it.letter }); assertEquals("24 dB", v.antennas[0].text)
    }

    @Test fun latency_rising_after_baseline() {
        val t = SignalTracker()
        t.update(st(lat = 38.0), 0, false)
        val v = t.update(st(lat = 96.0), 500, false)
        assertEquals(Tone.CAUTION, v.latTone); assertEquals(Tone.CAUTION, v.edge)
    }

    @Test fun frames_dropping() {
        val t = SignalTracker()
        t.update(st(fps = 59.9), 0, false)
        val v = t.update(st(fps = 41.8), 500, false)
        assertEquals(Tone.CAUTION, v.fpsTone); assertEquals(Tone.CAUTION, v.edge)
    }

    @Test fun dropped_frame_alone_no_edge() {
        // watch.dropped growing turns the readout amber, not the edges
        val u = SignalTracker()
        u.update(st(dropped = 3), 0, false)
        val v = u.update(st(dropped = 5), 500, false)
        assertEquals(Tone.CAUTION, v.fpsTone); assertEquals(Tone.NONE, v.edge)
    }

    @Test fun usb_unstable_critical() {
        val v = SignalTracker().update(st(usb = "unstable"), 0, false)
        assertEquals(Tone.CRITICAL, v.edge); assertEquals(Tone.CAUTION, v.fpsTone)
        assertEquals(Pill("USB link unstable", "", Tone.CRITICAL), v.pill); assertTrue(v.pulse)
    }

    @Test fun usb_fallback_steady_caution() {
        // 20 MS/s after a fault: a working picture, a warning for the whole watch, not an alarm
        val v = SignalTracker().update(st(usb = "fallback"), 0, false)
        assertEquals(Tone.CAUTION, v.edge); assertEquals(Tone.CAUTION, v.fpsTone)
        assertNull(v.pill); assertFalse(v.pulse)
        // and it hides nothing: a search still says so
        val t = SignalTracker()
        t.tuned(0)
        assertEquals("Searching", t.update(st(locked = false, usb = "fallback"), 2500, false).pill?.title)
    }

    @Test fun fresh_tune_unlocked_never_lost() {
        val t = SignalTracker()
        t.tuned(0); t.update(st(), 500, false)   // the last channel had a picture
        t.tuned(10_000)
        for (ms in listOf(10_100L, 11_000L, 12_500L, 15_000L, 30_000L)) {
            val v = t.update(st(locked = false), ms, false)
            assertNotEquals("Signal lost", v.pill?.title); assertFalse(v.pulse)
        }
        assertEquals("Searching", t.update(st(locked = false), 31_000, false).pill?.title)
    }

    @Test fun numbers_ignore_the_device_locale() {
        val was = java.util.Locale.getDefault()
        java.util.Locale.setDefault(java.util.Locale.GERMANY)
        try {
            val v = SignalTracker().update(st(fps = 59.9), 0, false)
            assertEquals("59.9", v.fps)
        } finally { java.util.Locale.setDefault(was) }
    }

    @Test fun tuning_then_searching() {
        val t = SignalTracker()
        t.tuned(0)
        val u = t.update(st(locked = false), 1000, false)
        assertEquals(Pill("Tuning", "R2 · 5695 MHz", Tone.TEXT), u.pill)
        assertTrue(u.antennas.all { it.text == "—" && it.tone == Tone.MUTED })
        val v = t.update(st(locked = false, ant = listOf(3.0, Double.NaN)), 2500, false)
        assertEquals(Pill("Searching", "R2 · 5695 MHz", Tone.CAUTION), v.pill)
        assertEquals("—", v.fps); assertEquals(Tone.MUTED, v.fpsTone); assertEquals("—", v.lat); assertTrue(v.showStatic)
        assertEquals(AntennaRow("A", "3 dB", 0.075f, Tone.CAUTION), v.antennas[0])
        assertEquals(AntennaRow("B", "—", 0f, Tone.CAUTION), v.antennas[1])
        assertEquals(Tone.NONE, v.edge)
        // HDZero's front end reports 0 (or less) while unlocked: no reading, not "0 dB"
        val h = SignalTracker().update(st(kind = Native.HDZERO, locked = false, ant = listOf(0.0, -3.0)), 0, false)
        assertEquals(listOf("—", "—"), h.antennas.map { it.text })
    }

    @Test fun lost_after_lock() {
        val t = SignalTracker()
        t.tuned(0)
        t.update(st(), 500, false)
        val v = t.update(st(locked = false), 3000, false)
        assertEquals(Pill("Signal lost", "picture returns by itself", Tone.CRITICAL), v.pill)
        assertEquals(Tone.CRITICAL, v.edge); assertTrue(v.pulse)
        assertFalse(v.showStatic)  // the last frame stays: where it went down
        assertTrue(v.antennas.all { it.text == "lost" && it.fraction == 0f && it.tone == Tone.CRITICAL })
        assertEquals("—", v.fps); assertEquals("—", v.lat)
    }

    @Test fun back_then_calm() {
        val t = SignalTracker()
        t.tuned(0)
        t.update(st(), 500, false)
        t.update(st(locked = false), 3000, false)
        val v = t.update(st(), 4000, false)
        assertEquals(Tone.ACCENT, v.edge); assertNull(v.pill); assertFalse(v.pulse)
        val w = t.update(st(), 5600, false)
        assertEquals(Tone.NONE, w.edge)
    }

    @Test fun unplugged_critical() {
        val t = SignalTracker()
        t.update(st(), 0, false)
        val v = t.update(st(), 500, true)
        assertEquals(Pill("Adapter unplugged", "plug it back in", Tone.CRITICAL), v.pill)
        assertEquals(Tone.CRITICAL, v.edge); assertFalse(v.showStatic)
        assertTrue(v.antennas.all { it.text == "lost" }); assertTrue(v.pulse)
    }

    @Test fun static_only_before_a_picture() {
        val t = SignalTracker()
        t.tuned(0)
        assertTrue(t.update(st(locked = false), 3000, true).showStatic)   // unplugged before any picture
        t.update(st(), 3500, false)
        t.tuned(4000)                                                       // a new channel: static until it locks
        assertTrue(t.update(st(locked = false), 4500, false).showStatic)
    }

    @Test fun worst_wins() {
        val v = SignalTracker().update(st(ant = listOf(24.0, 9.0), usb = "unstable"), 0, false)
        assertEquals(Tone.CRITICAL, v.edge)
        // a weak antenna is no longer an edge: the "back" accent shows
        val t = SignalTracker()
        t.tuned(0); t.update(st(), 500, false); t.update(st(locked = false), 3000, false)
        val b = t.update(st(ant = listOf(24.0, 9.0)), 4000, false)
        assertEquals(Tone.ACCENT, b.edge)  // a weak antenna is no longer an edge
    }

    @Test fun hdzero_stutter() {
        val v = SignalTracker().update(st(kind = Native.HDZERO, frameAge = 180), 0, false)
        assertEquals(180L, v.stutterMs); assertEquals(Tone.CAUTION, v.fpsTone)
        assertEquals(Tone.NONE, v.edge)
        assertEquals(0L, SignalTracker().update(st(frameAge = 180), 0, false).stutterMs)
        assertEquals(0L, SignalTracker().update(st(kind = Native.HDZERO, frameAge = 40), 0, false).stutterMs)
    }

    @Test fun scanning_pill() {
        val v = SignalTracker().update(st(mode = "scan", step = 14, steps = 40), 0, false)
        assertEquals(Pill("Scanning…", "step 14 of 40", Tone.TEXT), v.pill); assertTrue(v.showStatic)
    }

    @Test fun idle_without_pilots_says_no_signal() {
        assertEquals(Pill("No signal", "", Tone.TEXT), SignalTracker().update(st(mode = "idle"), 0, false).pill)
        val p = Pilot(Native.ANALOG, 5658.0, "R1", "PAL", 3, 2)
        assertNull(SignalTracker().update(st(mode = "idle", pilots = listOf(p)), 0, false).pill)
    }

    @Test fun antenna_floor_clamps() {
        val v = SignalTracker().update(st(ant = listOf(-30.0, 60.0)), 0, false)
        val a = v.antennas[0]
        assertEquals(0f, a.fraction, 0f); assertEquals(Tone.CAUTION, a.tone); assertEquals("-30 dB", a.text)
        assertEquals(1f, v.antennas[1].fraction, 0f)
    }

    @Test fun antenna_nan_is_empty() {
        val v = SignalTracker().update(st(ant = listOf(24.0, Double.NaN)), 0, false)
        val b = v.antennas[1]
        assertEquals(0f, b.fraction, 0f); assertEquals("—", b.text); assertEquals(Tone.CAUTION, b.tone)
        assertEquals(Tone.NONE, v.edge)
    }

    @Test fun idle_holds_the_panel_open() {
        assertEquals(Sheet.PANEL, sheetFor(AppState.RUNNING, "idle", false))
        assertEquals(Sheet.NONE, sheetFor(AppState.RUNNING, "watch", false))
        assertEquals(Sheet.NONE, sheetFor(AppState.RUNNING, "scan", false))
    }

    @Test fun unplugged_while_flying_keeps_video_view() {
        assertEquals(Sheet.NONE, sheetFor(AppState.NO_ADAPTER, "watch", true))
        assertEquals(Sheet.STATUS_CARD, sheetFor(AppState.NO_ADAPTER, "idle", false))
        assertEquals(Sheet.STATUS_CARD, sheetFor(AppState.SWITCHING, "watch", true))
    }

    // the VTX is in a mode the decoder does not take: no picture comes, and the pill says which mode instead of searching
    @Test fun a_mode_not_decoded_is_named() {
        val t = SignalTracker()
        t.tuned(0)
        val s = st(kind = Native.HDZERO, locked = false).copy(undecoded = "720p50")
        assertEquals(Pill("Can't show 720p50", "set the VTX to 720p60, 540p90 or 1080p30", Tone.CAUTION), t.update(s, 2500, false).pill)
        // also after a picture was there (the pilot changed the mode in flight): not "Signal lost"
        val u = SignalTracker()
        u.tuned(0); u.update(st(kind = Native.HDZERO), 500, false)
        assertEquals("Can't show 720p50", u.update(s, 9000, false).pill?.title)
        // a picture is a picture
        assertNull(SignalTracker().update(st(kind = Native.HDZERO).copy(undecoded = "720p50"), 0, false).pill)
        // and it is said of the watch: not on the idle screen after Stop (the status keeps the last watch's word)
        assertEquals("No signal", t.update(st(mode = "idle").copy(undecoded = "720p50"), 12000, false).pill?.title)
    }
}
