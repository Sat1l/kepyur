// ported from android/app/src/test/java/com/kepyur/app/ChannelsTest.kt and TuneTest.kt, case for case
import { test, expect } from 'vitest';
import { parseChannels, nearestChannel, channelLabel, hdzeroUses, pushRecent, encodeRecent, decodeRecent, bandGrid } from './channels.js';

const list = parseChannels('[{"name":"R1","mhz":5658},{"name":"R2","mhz":5695},{"name":"R4","mhz":5732}]');
const t = (i, kind = 0) => ({ hz: list[i].mhz * 1e6, kind });

test('channel_label_format', () => {
  expect(channelLabel('R2', 5695.0)).toBe('R2 · 5695 MHz');
  expect(channelLabel('', 5700.4)).toBe('5700 MHz');
});

test('nearest_channel_within_4mhz', () => {
  expect(nearestChannel(list, 5697.0)?.name).toBe('R2');
  expect(nearestChannel(list, 5676.0)).toBeNull();
});

test('hdzero_channels', () => {
  for (const n of ['R1', 'R8', 'F2', 'F4', 'L1', 'L3', 'L8', 'E1', 'F1']) expect(hdzeroUses(n), n).toBe(true);
  for (const n of ['A1', 'A8', 'B2', 'E2', 'F3', 'L9', 'R0']) expect(hdzeroUses(n), n).toBe(false);
});

test('recent_dedupes_and_caps', () => {
  let r = [];
  for (const i of [1, 0, 2, 1]) r = pushRecent(r, t(i));
  expect(r).toEqual([t(1), t(2), t(0)]);
  r = pushRecent(r, { hz: 5800e6, kind: 0 });
  expect(r.length).toBe(3);
});

test('recent_round_trip_and_garbage', () => {
  const x = [{ hz: 5695e6, kind: 0 }, { hz: 5658e6, kind: 1 }];
  expect(encodeRecent(x)).toBe('5695000000:0,5658000000:1');
  expect(decodeRecent(encodeRecent(x))).toEqual(x);
  expect(decodeRecent('x:y,,')).toEqual([]);
});

test('band_grid_order_and_sort', () => {
  const names = ['A3', 'L1', 'R8', 'E2', 'B1', 'R1', 'F4', 'R3', 'A1', 'F1', 'E1'];
  const grid = bandGrid(names.map((n, i) => ({ name: n, mhz: 5600 + i })));
  expect(grid.map((g) => g[0])).toEqual(['R', 'F', 'E', 'B', 'A']);
  expect(grid[0][1].map((c) => c.name)).toEqual(['R1', 'R3', 'R8']);
  expect(grid[4][1].map((c) => c.name)).toEqual(['A1', 'A3']);
  expect(bandGrid([{ name: 'A1', mhz: 1 }, { name: 'R1', mhz: 2 }]).map((g) => g[0])).toEqual(['R', 'A']);
});
