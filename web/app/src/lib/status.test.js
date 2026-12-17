// ported from android/app/src/test/java/com/kepyur/app/StatusTest.kt, case for case
import { test, expect } from 'vitest';
import { parseStatus, pictureAspect } from './status.js';
import { ANALOG, HDZERO } from './kinds.js';

test('parse_watching_analog_two_antennas', () => {
  const s = parseStatus(`{"mode":"watch","freq_hz":5695000000,"antennas":2,"dsp_load":0.4,"gain_db":30,"chip":"x","usb3":true,
    "watch":{"kind":"analog","mhz":5695,"name":"R2","locked":true,"fps":59.9,"bars":4,"antennas":2,"latency_ms":38,"dropped":0,"usb":"ok"},
    "ant_snr_db":[24,18],"snr_db":21,"latency":{"usb_q":1.5,"total":38},
    "pilots":[{"kind":"analog","mhz":5658,"name":"R1","std":"PAL","bars":3,"snr":12,"age_s":2}]}`);
  const w = s.watch;
  expect(w.kind).toBe(ANALOG); expect(w.mhz).toBe(5695); expect(w.name).toBe('R2');
  expect(w.locked).toBe(true); expect(w.fps).toBe(59.9); expect(w.bars).toBe(4); expect(w.antennas).toBe(2);
  expect(w.latencyMs).toBe(38); expect(w.dropped).toBe(0); expect(w.usb).toBe('ok');
  expect(s.antSnrDb).toEqual([24, 18]); expect(s.snrDb).toBe(21);
  expect(s.latency.total).toBe(38); expect(s.usb3).toBe(true);
  expect(s.pilots.length).toBe(1); expect(s.pilots[0].kind).toBe(ANALOG); expect(s.pilots[0].ageS).toBe(2);
});

test('picture_poor_parsed', () => {
  expect(parseStatus('{"mode":"watch","watch":{"kind":"analog","locked":true,"picture":"poor"},"pilots":[]}').watch.poor).toBe(true);
});

test('picture_missing_reads_ok', () => {
  expect(parseStatus('{"mode":"watch","watch":{"kind":"analog","locked":true},"pilots":[]}').watch.poor).toBe(false);
});

test('parse_hdzero_frame_age', () => {
  const s = parseStatus('{"mode":"watch","watch":{"kind":"hdzero","mhz":5658,"name":"R1"},"video":{"frame_age_ms":180},"pilots":[]}');
  expect(s.frameAgeMs).toBe(180); expect(s.watch.kind).toBe(HDZERO);
});

test('parse_vtx_temp_byte', () => {
  const t = (b) => parseStatus(`{"mode":"watch","link":{"vtx_temp":${b}},"pilots":[]}`);
  expect(t(0x85).vtxTemp).toBe(5); expect(t(0x85).vtxHot).toBe(false);
  expect(t(0xcf).vtxTemp).toBe(8); expect(t(0xcf).vtxHot).toBe(true); // level clamps to 8, bit 6 = heat protect
  expect(t(0x05).vtxTemp).toBeNull(); expect(t(0x45).vtxHot).toBe(false); // bit 7 clear: no sensor
  expect(t(0).vtxTemp).toBeNull();
});

test('parse_ant_active', () => {
  expect(parseStatus('{"mode":"watch","ant_snr_db":[24,17],"ant_active":1}').antActive).toBe(1);
  expect(parseStatus('{"mode":"watch","ant_snr_db":[24,17],"ant_active":0}').antActive).toBe(0);
  expect(parseStatus('{"mode":"watch","ant_snr_db":[24,17]}').antActive).toBeNull();
});

test('parse_idle_without_optional_keys', () => {
  const s = parseStatus('{"mode":"idle","pilots":[]}');
  expect(s.watch).toBeNull(); expect(s.antSnrDb).toEqual([]); expect(s.snrDb).toBeNull(); expect(s.frameAgeMs).toBeNull();
  expect(s.scanSteps).toBe(0); expect(s.vtxTemp).toBeNull();
});

test('parse_accepts_an_object', () => {
  // the page gets status already parsed from the worker's event
  expect(parseStatus({ mode: 'scan', scan_step: 3, scan_steps: 9 }).scanStep).toBe(3);
});

// HDZero: the picture's shape as the VTX says it, and a mode the decoder does not take
test('parse_hdzero_mode_and_shape', () => {
  const s = parseStatus('{"mode":"watch","hdz_format":"1080p30","hdz_decoded":true,"aspect":"16:9"}');
  expect(s.aspect).toBe('16:9'); expect(s.undecoded).toBeNull();
  const u = parseStatus('{"mode":"watch","hdz_format":"720p50","hdz_decoded":false,"aspect":null}');
  expect(u.aspect).toBeNull(); expect(u.undecoded).toBe('720p50');
  const a = parseStatus('{"mode":"watch"}');
  expect(a.aspect).toBeNull(); expect(a.undecoded).toBeNull();
});

test('picture_shape_follows_the_vtx', () => {
  const hd = (aspect) => ({ watch: { kind: HDZERO }, aspect });
  expect(pictureAspect(hd('16:9'), 4 / 3)).toBe(16 / 9);
  expect(pictureAspect(hd(null), 16 / 9)).toBe(16 / 9); // not known (yet): as it was
  expect(pictureAspect(hd('4:3'), 16 / 9)).toBe(4 / 3);
  expect(pictureAspect({ watch: { kind: ANALOG }, aspect: '16:9' }, 16 / 9)).toBe(4 / 3); // analog is 4:3 whatever was there
  expect(pictureAspect({ watch: null, aspect: '16:9' }, 16 / 9)).toBe(4 / 3);
});
