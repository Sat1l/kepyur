// Channels.kt: the radio's channel table, labels, HDZero's channels, Recent, the tune grid
/** @typedef {{name: string, mhz: number}} Channel  @typedef {{hz: number, kind: number}} Tuned */

export const parseChannels = (json) => JSON.parse(json).map((c) => ({ name: String(c.name ?? ''), mhz: Number(c.mhz) || 0 }));

export function nearestChannel(list, mhz) {
  let best = null;
  for (const c of list) if (!best || Math.abs(c.mhz - mhz) < Math.abs(best.mhz - mhz)) best = c;
  return best && Math.abs(best.mhz - mhz) <= 4 ? best : null;
}

export const channelLabel = (name, mhz) => (name.trim() ? `${name} · ` : '') + `${Math.round(mhz)} MHz`;

// The channels an HDZero VTX can be set to: Raceband, the Lowband, E1, F1, F2, F4 (the radio's kHdzChannels).
export const hdzeroUses = (name) => /^[LR][1-8]$/.test(name) || ['E1', 'F1', 'F2', 'F4'].includes(name);

export const pushRecent = (list, t) =>
  [t, ...list.filter((x) => !(x.kind === t.kind && Math.abs(x.hz - t.hz) <= 1e6))].slice(0, 3);

export const encodeRecent = (list) => list.map((t) => `${Math.round(t.hz)}:${t.kind}`).join(',');

export function decodeRecent(s) {
  const out = [];
  for (const part of s.split(',')) {
    const [a, b] = part.split(':');
    const hz = Number(a), kind = Number(b);
    if (a && b && Number.isFinite(hz) && Number.isInteger(kind)) out.push({ hz, kind });
  }
  return out;
}

// Rows of the channel table in the order pilots read them; other bands (L) have no row.
export const bandGrid = (channels) =>
  [...'RFEBA'].map((b) => [b, channels.filter((c) => c.name[0] === b)
    .sort((x, y) => (parseInt(x.name.slice(1)) || 0) - (parseInt(y.name.slice(1)) || 0))])
    .filter(([, cs]) => cs.length);
