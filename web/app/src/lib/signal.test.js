// ported from android/app/src/test/java/com/kepyur/app/SignalTest.kt, case for case
import { test, expect } from 'vitest';
import { SignalTracker, Tone, AppState, Sheet, sheetFor } from './signal.js';
import { ANALOG, HDZERO } from './kinds.js';

function st({ mode = 'watch', kind = ANALOG, locked = true, ant = [24.0, 18.0], snr = null, fps = 59.9, lat = 38.0, dropped = 0,
  usb = 'ok', frameAge = null, step = 0, steps = 0, pilots = [], active = null, vtxTemp = null, vtxHot = false, poor = false } = {}) {
  const watch = mode === 'watch'
    ? { kind, mhz: 5695.0, name: 'R2', locked, fps, bars: 4, antennas: Math.max(ant.length, 1), latencyMs: lat, dropped, usb, poor } : null;
  return { mode, freqHz: 5695e6, scanStep: step, scanSteps: steps, watch, antSnrDb: ant, snrDb: snr, frameAgeMs: frameAge, pilots,
    dspLoad: 0.4, dropped: 0, decodeDropped: 0, gainDb: 30, latency: {}, chip: 'x', usb3: true, vtxTemp, vtxHot, antActive: active };
}
const pill = (title, detail, tone) => ({ title, detail, tone });
const row = (letter, text, fraction, tone, active = false) => ({ letter, text, fraction, tone, active });

// Diversity "Best": the status names the receiving antenna
test('best_marks_the_receiving_row', () => {
  const v = new SignalTracker().update(st({ active: 1 }), 0, false);
  expect(v.antennas.map((a) => a.active)).toEqual([false, true]);
  expect(v.antennas.map((a) => a.text)).toEqual(['24 dB', '18 dB']); // analog: both readings are real
});

test('hdzero_best_idle_is_an_estimate', () => {
  const v = new SignalTracker().update(st({ kind: HDZERO, ant: [24.0, 17.0], active: 0 }), 0, false);
  expect(v.antennas.map((a) => a.text)).toEqual(['24 dB', '~17 dB']);
  expect(v.antennas[1].fraction).toBeCloseTo(0.425, 6);
  expect(v.antennas.map((a) => a.active)).toEqual([true, false]);
});

test('hdzero_best_unlocked_rows_are_dashes', () => {
  const t = new SignalTracker(); t.tuned(0);
  const v = t.update(st({ kind: HDZERO, locked: false, ant: [0.0, 0.0], active: 0 }), 5000, false);
  expect(v.antennas.map((a) => a.text)).toEqual(['—', '—']);
});

test('no_active_no_mark', () => {
  expect(new SignalTracker().update(st(), 0, false).antennas.some((a) => a.active)).toBe(false);
  expect(new SignalTracker().update(st({ ant: [], snr: 24.0 }), 0, false).antennas.some((a) => a.active)).toBe(false);
});

test('good_signal_no_warnings', () => {
  const v = new SignalTracker().update(st(), 0, false);
  expect(v.edge).toBe(Tone.NONE); expect(v.pill).toBeNull(); expect(v.showStatic).toBe(false);
  expect(v.antennas.map((a) => a.letter)).toEqual(['A', 'B']);
  expect(v.antennas.map((a) => a.text)).toEqual(['24 dB', '18 dB']);
  expect(v.antennas.every((a) => a.tone === Tone.TEXT)).toBe(true);
  expect(v.antennas[0].fraction).toBeCloseTo(0.6, 6); expect(v.antennas[1].fraction).toBeCloseTo(0.45, 6);
  expect(v.fps).toBe('59.9'); expect(v.lat).toBe('38 ms'); expect(v.channel).toBe('R2 · 5695 MHz');
  expect(v.fpsTone).toBe(Tone.TEXT); expect(v.latTone).toBe(Tone.TEXT); expect(v.pulse).toBe(false); expect(v.stutterMs).toBe(0);
});

test('vtx_temp_only_on_a_locked_hdzero_link', () => {
  const hdz = (o = {}) => st({ kind: HDZERO, ...o });
  expect(new SignalTracker().update(hdz({ vtxTemp: 5 }), 0, false).temp).toBe('5/8');
  expect(new SignalTracker().update(hdz(), 0, false).temp).toBeNull(); // no sensor
  expect(new SignalTracker().update(hdz({ locked: false, vtxTemp: 5 }), 0, false).temp).toBeNull();
  expect(new SignalTracker().update(st({ vtxTemp: 5 }), 0, false).temp).toBeNull(); // analog
  expect(new SignalTracker().update(hdz({ vtxTemp: 7 }), 0, false).tempTone).toBe(Tone.CAUTION);
  expect(new SignalTracker().update(hdz({ vtxTemp: 8, vtxHot: true }), 0, false).tempTone).toBe(Tone.CRITICAL);
});

test('weak_antenna_clear_picture_no_edge', () => {
  // the edges go by the picture: weak antennas show in their rows alone
  const v = new SignalTracker().update(st({ ant: [8.0, 9.0] }), 0, false);
  expect(v.edge).toBe(Tone.NONE);
  expect(v.antennas.every((r) => r.tone === Tone.CAUTION)).toBe(true);
});

test('poor_picture_amber_edge', () => {
  const v = new SignalTracker().update(st({ poor: true }), 0, false);
  expect(v.edge).toBe(Tone.CAUTION); expect(v.pulse).toBe(false);
  expect(v.antennas.every((r) => r.tone === Tone.TEXT)).toBe(true);
});

test('poor_while_unlocked_is_not_amber', () => {
  const t = new SignalTracker();
  t.tuned(0); t.update(st(), 500, false);
  expect(t.update(st({ locked: false, poor: true }), 3000, false).edge).toBe(Tone.CRITICAL);
});

test('poor_beats_back', () => {
  const back = (poor) => {
    const t = new SignalTracker();
    t.tuned(0); t.update(st(), 500, false); t.update(st({ locked: false }), 3000, false);
    return t.update(st({ poor }), 4000, false).edge;
  };
  expect(back(true)).toBe(Tone.CAUTION); expect(back(false)).toBe(Tone.ACCENT);
});

test('hdzero_uses_its_own_threshold', () => {
  // 12 dB is weak for analog, a working picture for HDZero
  const v = new SignalTracker().update(st({ kind: HDZERO, ant: [12.0, 12.0] }), 0, false);
  expect(v.edge).toBe(Tone.NONE);
});

test('one_antenna_only_a_row', () => {
  const v = new SignalTracker().update(st({ ant: [], snr: 24.0 }), 0, false);
  expect(v.antennas.map((a) => a.letter)).toEqual(['A']); expect(v.antennas[0].text).toBe('24 dB');
});

test('latency_rising_after_baseline', () => {
  const t = new SignalTracker();
  t.update(st({ lat: 38.0 }), 0, false);
  const v = t.update(st({ lat: 96.0 }), 500, false);
  expect(v.latTone).toBe(Tone.CAUTION); expect(v.edge).toBe(Tone.CAUTION);
});

test('frames_dropping', () => {
  const t = new SignalTracker();
  t.update(st({ fps: 59.9 }), 0, false);
  const v = t.update(st({ fps: 41.8 }), 500, false);
  expect(v.fpsTone).toBe(Tone.CAUTION); expect(v.edge).toBe(Tone.CAUTION);
});

test('dropped_frame_alone_no_edge', () => {
  // watch.dropped growing turns the readout amber, not the edges
  const u = new SignalTracker();
  u.update(st({ dropped: 3 }), 0, false);
  const v = u.update(st({ dropped: 5 }), 500, false);
  expect(v.fpsTone).toBe(Tone.CAUTION); expect(v.edge).toBe(Tone.NONE);
});

test('usb_unstable_critical', () => {
  const v = new SignalTracker().update(st({ usb: 'unstable' }), 0, false);
  expect(v.edge).toBe(Tone.CRITICAL); expect(v.fpsTone).toBe(Tone.CAUTION);
  expect(v.pill).toEqual(pill('USB link unstable', '', Tone.CRITICAL)); expect(v.pulse).toBe(true);
});

test('usb_fallback_steady_caution', () => {
  // 20 MS/s after a fault: a working picture, a warning for the whole watch, not an alarm
  const v = new SignalTracker().update(st({ usb: 'fallback' }), 0, false);
  expect(v.edge).toBe(Tone.CAUTION); expect(v.fpsTone).toBe(Tone.CAUTION);
  expect(v.pill).toBeNull(); expect(v.pulse).toBe(false);
  // and it hides nothing: a search still says so
  const t = new SignalTracker();
  t.tuned(0);
  expect(t.update(st({ locked: false, usb: 'fallback' }), 2500, false).pill?.title).toBe('Searching');
});

test('fresh_tune_unlocked_never_lost', () => {
  const t = new SignalTracker();
  t.tuned(0); t.update(st(), 500, false); // the last channel had a picture
  t.tuned(10_000);
  for (const ms of [10_100, 11_000, 12_500, 15_000, 30_000]) {
    const v = t.update(st({ locked: false }), ms, false);
    expect(v.pill?.title).not.toBe('Signal lost'); expect(v.pulse).toBe(false);
  }
  expect(t.update(st({ locked: false }), 31_000, false).pill?.title).toBe('Searching');
});

test('numbers_ignore_the_device_locale', () => {
  // toFixed always writes a '.'; toLocaleString would not
  expect(new SignalTracker().update(st({ fps: 59.9 }), 0, false).fps).toBe('59.9');
});

test('tuning_then_searching', () => {
  const t = new SignalTracker();
  t.tuned(0);
  const u = t.update(st({ locked: false }), 1000, false);
  expect(u.pill).toEqual(pill('Tuning', 'R2 · 5695 MHz', Tone.TEXT));
  expect(u.antennas.every((a) => a.text === '—' && a.tone === Tone.MUTED)).toBe(true);
  const v = t.update(st({ locked: false, ant: [3.0, NaN] }), 2500, false);
  expect(v.pill).toEqual(pill('Searching', 'R2 · 5695 MHz', Tone.CAUTION));
  expect(v.fps).toBe('—'); expect(v.fpsTone).toBe(Tone.MUTED); expect(v.lat).toBe('—'); expect(v.showStatic).toBe(true);
  expect(v.antennas[0]).toEqual(row('A', '3 dB', 0.075, Tone.CAUTION));
  expect(v.antennas[1]).toEqual(row('B', '—', 0, Tone.CAUTION));
  expect(v.edge).toBe(Tone.NONE);
  // HDZero's front end reports 0 (or less) while unlocked: no reading, not "0 dB"
  const h = new SignalTracker().update(st({ kind: HDZERO, locked: false, ant: [0.0, -3.0] }), 0, false);
  expect(h.antennas.map((a) => a.text)).toEqual(['—', '—']);
});

test('lost_after_lock', () => {
  const t = new SignalTracker();
  t.tuned(0);
  t.update(st(), 500, false);
  const v = t.update(st({ locked: false }), 3000, false);
  expect(v.pill).toEqual(pill('Signal lost', 'picture returns by itself', Tone.CRITICAL));
  expect(v.edge).toBe(Tone.CRITICAL); expect(v.pulse).toBe(true);
  expect(v.showStatic).toBe(false); // the last frame stays: where it went down
  expect(v.antennas.every((a) => a.text === 'lost' && a.fraction === 0 && a.tone === Tone.CRITICAL)).toBe(true);
  expect(v.fps).toBe('—'); expect(v.lat).toBe('—');
});

test('back_then_calm', () => {
  const t = new SignalTracker();
  t.tuned(0);
  t.update(st(), 500, false);
  t.update(st({ locked: false }), 3000, false);
  const v = t.update(st(), 4000, false);
  expect(v.edge).toBe(Tone.ACCENT); expect(v.pill).toBeNull(); expect(v.pulse).toBe(false);
  const w = t.update(st(), 5600, false);
  expect(w.edge).toBe(Tone.NONE);
});

test('unplugged_critical', () => {
  const t = new SignalTracker();
  t.update(st(), 0, false);
  const v = t.update(st(), 500, true);
  expect(v.pill).toEqual(pill('Adapter unplugged', 'plug it back in', Tone.CRITICAL));
  expect(v.edge).toBe(Tone.CRITICAL); expect(v.showStatic).toBe(false);
  expect(v.antennas.every((a) => a.text === 'lost')).toBe(true); expect(v.pulse).toBe(true);
});

test('static_only_before_a_picture', () => {
  const t = new SignalTracker();
  t.tuned(0);
  expect(t.update(st({ locked: false }), 3000, true).showStatic).toBe(true); // unplugged before any picture
  t.update(st(), 3500, false);
  t.tuned(4000); // a new channel: static until it locks
  expect(t.update(st({ locked: false }), 4500, false).showStatic).toBe(true);
});

test('worst_wins', () => {
  const v = new SignalTracker().update(st({ ant: [24.0, 9.0], usb: 'unstable' }), 0, false);
  expect(v.edge).toBe(Tone.CRITICAL);
  // a weak antenna is no longer an edge: the "back" accent shows
  const t = new SignalTracker();
  t.tuned(0); t.update(st(), 500, false); t.update(st({ locked: false }), 3000, false);
  const b = t.update(st({ ant: [24.0, 9.0] }), 4000, false);
  expect(b.edge).toBe(Tone.ACCENT);
});

test('hdzero_stutter', () => {
  const v = new SignalTracker().update(st({ kind: HDZERO, frameAge: 180 }), 0, false);
  expect(v.stutterMs).toBe(180); expect(v.fpsTone).toBe(Tone.CAUTION);
  expect(v.edge).toBe(Tone.NONE);
  expect(new SignalTracker().update(st({ frameAge: 180 }), 0, false).stutterMs).toBe(0);
  expect(new SignalTracker().update(st({ kind: HDZERO, frameAge: 40 }), 0, false).stutterMs).toBe(0);
});

test('scanning_pill', () => {
  const v = new SignalTracker().update(st({ mode: 'scan', step: 14, steps: 40 }), 0, false);
  expect(v.pill).toEqual(pill('Scanning…', 'step 14 of 40', Tone.TEXT)); expect(v.showStatic).toBe(true);
});

test('idle_without_pilots_says_no_signal', () => {
  expect(new SignalTracker().update(st({ mode: 'idle' }), 0, false).pill).toEqual(pill('No signal', '', Tone.TEXT));
  const p = { kind: ANALOG, mhz: 5658.0, name: 'R1', std: 'PAL', bars: 3, ageS: 2 };
  expect(new SignalTracker().update(st({ mode: 'idle', pilots: [p] }), 0, false).pill).toBeNull();
});

test('antenna_floor_clamps', () => {
  const v = new SignalTracker().update(st({ ant: [-30.0, 60.0] }), 0, false);
  const a = v.antennas[0];
  expect(a.fraction).toBe(0); expect(a.tone).toBe(Tone.CAUTION); expect(a.text).toBe('-30 dB');
  expect(v.antennas[1].fraction).toBe(1);
});

test('antenna_nan_is_empty', () => {
  const v = new SignalTracker().update(st({ ant: [24.0, NaN] }), 0, false);
  const b = v.antennas[1];
  expect(b.fraction).toBe(0); expect(b.text).toBe('—'); expect(b.tone).toBe(Tone.CAUTION);
  expect(v.edge).toBe(Tone.NONE);
});

test('idle_holds_the_panel_open', () => {
  expect(sheetFor(AppState.RUNNING, 'idle', false)).toBe(Sheet.PANEL);
  expect(sheetFor(AppState.RUNNING, 'watch', false)).toBe(Sheet.NONE);
  expect(sheetFor(AppState.RUNNING, 'scan', false)).toBe(Sheet.NONE);
});

test('unplugged_while_flying_keeps_video_view', () => {
  expect(sheetFor(AppState.NO_ADAPTER, 'watch', true)).toBe(Sheet.NONE);
  expect(sheetFor(AppState.NO_ADAPTER, 'idle', false)).toBe(Sheet.STATUS_CARD);
  expect(sheetFor(AppState.SWITCHING, 'watch', true)).toBe(Sheet.STATUS_CARD);
});

// the VTX is in a mode the decoder does not take: no picture comes, and the pill says which mode instead of searching
test('a_mode_not_decoded_is_named', () => {
  const t = new SignalTracker();
  t.tuned(0);
  const s = { ...st({ kind: HDZERO, locked: false }), undecoded: '720p50' };
  expect(t.update(s, 2500, false).pill).toEqual(pill("Can't show 720p50", 'set the VTX to 720p60, 540p90 or 1080p30', Tone.CAUTION));
  // also after a picture was there (the pilot changed the mode in flight): not "Signal lost"
  const u = new SignalTracker();
  u.tuned(0); u.update(st({ kind: HDZERO }), 500, false);
  expect(u.update(s, 9000, false).pill?.title).toBe("Can't show 720p50");
  // a picture is a picture
  expect(new SignalTracker().update({ ...st({ kind: HDZERO }), undecoded: '720p50' }, 0, false).pill).toBeNull();
  // and it is said of the watch: not on the idle screen after Stop (the status keeps the last watch's word)
  expect(t.update({ ...st({ mode: 'idle' }), undecoded: '720p50' }, 12000, false).pill?.title).toBe('No signal');
});
