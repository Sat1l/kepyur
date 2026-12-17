// Hosts kepyur.wasm (web/kepyur_web.cpp). Its main thread serves libusb's proxied WebUSB calls and the stream's
// bulk-IN reads; it never blocks.
// Page -> worker: {t:'cmd', text}, {t:'canvas', canvas} (the video's OffscreenCanvas, once: frames are drawn here).
// Worker -> page: {t:'ready'}, {t:'fatal', msg}, {t:'ev', json}, {t:'painted', n, ms} (each second), {t:'log', text}.
import createKepyur from './kepyur.js';
import { wsdrBulkIn } from './wsdr_bulkin.js';

const queue = [];
let mod = null;
const handle = (m) => {
  if (m.t === 'cmd') {
    const p = mod.stringToNewUTF8(m.text);
    mod._kp_cmd(p);
    mod._free(p);
  } else if (m.t === 'canvas') {
    video.canvas = m.canvas;
    video.ctx = m.canvas.getContext('2d', { alpha: false, desynchronized: true });
  }
};

// The video: each frame (RGBA in the wasm heap, malloc'd by on_frame) drawn on the page's canvas, then freed and
// acked with how long it took from the decoder (Radio::note_display). The heap is shared memory, which ImageData
// cannot wrap: one copy into an ImageData kept per frame size.
const video = { canvas: null, ctx: null, img: null, n: 0, ms: 0, since: 0 };
function onFrame(p, w, h, ts) {
  let shown = 0;
  try {
    if (video.ctx) {
      if (video.canvas.width !== w || video.canvas.height !== h) {
        video.canvas.width = w;
        video.canvas.height = h;
      }
      if (!video.img || video.img.width !== w || video.img.height !== h) video.img = new ImageData(w, h);
      video.img.data.set(bulk.M.HEAPU8.subarray(p, p + w * h * 4));
      video.ctx.putImageData(video.img, 0, 0);
      shown = Math.max(Date.now() - ts, 0.01);
      video.n++;
      video.ms += shown;
    }
  } finally {
    bulk.M._free(p);
    bulk.M._kp_frame_ack(shown);
  }
  const now = performance.now();
  if (now - video.since > 1000) {
    self.postMessage({ t: 'painted', n: video.n, ms: video.n ? video.ms / video.n : 0 });
    video.n = 0;
    video.ms = 0;
    video.since = now;
  }
}
self.onmessage = ({ data }) => (mod ? handle(data) : queue.push(data));

// The stream's bulk-IN reader: wifi-sdr's web/site/wsdr_bulkin.js (src/bulkin_js.h has the contract), copied beside
// this file by scripts/build-web.sh.
const bulk = { M: null };
const { wsdrBulkStart, wsdrBulkStop } = wsdrBulkIn(() => bulk.M, (text) => self.postMessage({ t: 'log', text }));

try {
  const m = await createKepyur({
    wsdrBulkStart,
    wsdrBulkStop,
    onEvent: (json) => self.postMessage({ t: 'ev', json }),
    onFrame,
    print: (text) => self.postMessage({ t: 'log', text }),
    printErr: (text) => self.postMessage({ t: 'log', text }),
  });
  bulk.M = m;
  m._kp_init();
  mod = m;
  self.postMessage({ t: 'ready' });
  for (const q of queue.splice(0)) handle(q);
} catch (e) {
  self.postMessage({ t: 'fatal', msg: String(e?.message ?? e) });
}
