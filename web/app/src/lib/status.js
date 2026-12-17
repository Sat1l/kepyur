// Status.kt: the radio's status JSON (Radio::status_json) as the UI reads it
import { ANALOG, HDZERO } from './kinds.js';

const kindOf = (s) => (s === 'hdzero' ? HDZERO : ANALOG);
const num = (v, d = 0) => (typeof v === 'number' && Number.isFinite(v) ? v : d);

/** json: the status text, or the object already parsed */
export function parseStatus(json) {
  const o = typeof json === 'string' ? JSON.parse(json) : json;
  const w = o.watch;
  const watch = w ? {
    kind: kindOf(w.kind), mhz: num(w.mhz), name: w.name ?? '', locked: w.locked === true, fps: num(w.fps),
    bars: num(w.bars), antennas: num(w.antennas, 1), latencyMs: num(w.latency_ms), dropped: num(w.dropped), usb: w.usb ?? 'ok',
    poor: w.picture === 'poor', // the decoder calls the picture hard to fly on; missing (an older radio): no
  } : null;
  // the status packet's byte: bit 7 = the VTX has a sensor, bit 6 = heat protect, bits 3..0 = level 0..8 (hdzero-vtx)
  const t = num(o.link?.vtx_temp);
  const age = o.video?.frame_age_ms;
  return {
    mode: o.mode ?? 'idle', freqHz: num(o.freq_hz), scanStep: num(o.scan_step), scanSteps: num(o.scan_steps), watch,
    antSnrDb: Array.isArray(o.ant_snr_db) ? o.ant_snr_db.map((x) => (typeof x === 'number' ? x : NaN)) : [],
    snrDb: 'snr_db' in o && o.snr_db != null ? num(o.snr_db, NaN) : null,
    frameAgeMs: typeof age === 'number' && age >= 0 ? age : null, // -1: no frame yet
    pilots: (o.pilots ?? []).map((p) => ({ kind: kindOf(p.kind), mhz: num(p.mhz), name: p.name ?? '', std: p.std ?? '', bars: num(p.bars), ageS: num(p.age_s) })),
    dspLoad: num(o.dsp_load), dropped: num(o.dropped), decodeDropped: num(o.decode_dropped), gainDb: num(o.gain_db),
    latency: o.latency ?? {}, chip: o.chip ?? '', usb3: o.usb3 === true,
    vtxTemp: t & 0x80 ? Math.min(t & 0xf, 8) : null, vtxHot: (t & 0xc0) === 0xc0,
    antActive: typeof o.ant_active === 'number' ? o.ant_active : null, // Diversity "Best": the antenna receiving now (0 = A)
    // HDZero: the shape the VTX says its picture has (null: not known), and the mode it says it is in when that is
    // one the decoder does not take (then no picture comes)
    aspect: o.aspect === '4:3' || o.aspect === '16:9' ? o.aspect : null,
    undecoded: o.hdz_decoded === false ? (o.hdz_format ?? '') : null,
  };
}

/** The shape the picture is shown at: HDZero's as the VTX says it (kept while it is not known), analog 4:3. */
export function pictureAspect(s, last) {
  if (s.watch?.kind !== HDZERO) return 4 / 3;
  return s.aspect === '16:9' ? 16 / 9 : s.aspect === '4:3' ? 4 / 3 : last;
}
