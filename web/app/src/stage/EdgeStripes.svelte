<script>
  // EdgeStripes.kt: 7 px bars on all four edges of the window, one tone; left and right with a 28 px glow, top and
  // bottom (over the picture, where the OSD rows are) the bar alone. A tone fades in over 150 ms; when it clears it
  // holds 2 s (the "back" accent none) and fades out over 600 ms. Only critical pulses.
  import { Tone, toneVar } from '../lib/tone.js';
  let { tone, pulse } = $props();

  let s = $state({ tone: Tone.NONE, on: false, ms: 150 });
  let timer = 0;
  function set(t) {
    if (t !== Tone.NONE) {
      clearTimeout(timer); timer = 0;
      s.tone = t; s.ms = 150; s.on = true;
    } else if (s.on && !timer) {
      const out = () => { s.ms = 600; s.on = false; timer = 0; };
      if (s.tone === Tone.ACCENT) out(); else timer = setTimeout(out, 2000);
    }
  }
  $effect(() => set(tone));
</script>

{#if s.tone !== Tone.NONE}
  <div class="edges" class:pulse={pulse && s.tone === Tone.CRITICAL}
    style:--c={toneVar(s.tone)} style:opacity={s.on ? 1 : 0} style:transition-duration="{s.ms}ms">
    <div class="edge l"><div class="bar"></div><div class="glow"></div></div>
    <div class="edge r"><div class="bar"></div><div class="glow"></div></div>
    <div class="tb t"></div><div class="tb b"></div>
  </div>
{/if}

<style>
  .edges { position: absolute; inset: 0; pointer-events: none; transition-property: opacity; }
  .edge { position: absolute; top: 0; bottom: 0; width: 35px; display: flex; }
  .edge.l { left: 0; }
  .edge.r { right: 0; flex-direction: row-reverse; }
  .bar { width: 7px; background: var(--c); }
  .glow { width: 28px; background: linear-gradient(to right, color-mix(in srgb, var(--c) 55%, transparent), transparent); }
  .r .glow { background: linear-gradient(to left, color-mix(in srgb, var(--c) 55%, transparent), transparent); }
  /* top and bottom between the side bars: no corner drawn twice */
  .tb { position: absolute; left: 7px; right: 7px; height: 7px; background: var(--c); }
  .tb.t { top: 0; }
  .tb.b { bottom: 0; }
  .pulse > * { animation: pulse 1s linear infinite; }
  @keyframes pulse { 0%, 100% { opacity: 0.8; } 25% { opacity: 1; } 75% { opacity: 0.6; } }
</style>
