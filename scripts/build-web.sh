#!/usr/bin/env bash
# The web version: libusb (Emscripten/WebUSB backend) -> kepyur.{js,wasm}, the page (web/app) -> the site in build/web/site.
# Run inside nix-shell (or nix-shell --arg web true). Serve it locally with: node web/serve.mjs
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/build/web
export EM_CACHE=${EM_CACHE:-$OUT/emcache}
tool() { command -v "${KEPYUR_MIPS_PREFIX:-mipsel-unknown-linux-gnu-}$1" || command -v "mipsel-linux-gnu-$1"; }

emcmake cmake -S "$ROOT/web/libusb" -B "$OUT/libusb" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DLIBUSB_SRC="$ROOT/third_party/libusb" -DWSDR_EXC_FLAGS="-fwasm-exceptions;-pthread" \
  -DCMAKE_INSTALL_PREFIX="$OUT/prefix" >/dev/null
cmake --build "$OUT/libusb"
cmake --install "$OUT/libusb" >/dev/null

# devourer finds libusb with pkg-config; emcmake passes EM_PKG_CONFIG_PATH on, and nix's pkg-config wrapper reads
# its per-platform variable instead of PKG_CONFIG_PATH
EM_PKG_CONFIG_PATH=$OUT/prefix/lib/pkgconfig PKG_CONFIG_PATH_x86_64_unknown_linux_gnu=$OUT/prefix/lib/pkgconfig \
  emcmake cmake -S "$ROOT/web" -B "$OUT/wasm" -G Ninja -DCMAKE_BUILD_TYPE=Release -DLIBUSB_PREFIX="$OUT/prefix" \
  -DMIPS_AS="$(tool as)" -DMIPS_LD="$(tool ld)" -DMIPS_OBJCOPY="$(tool objcopy)" >/dev/null
cmake --build "$OUT/wasm" --target kepyur

# the page (web/app, Svelte) into $OUT/site; the radio (worker.js, wsdr_bulkin.js, kepyur.js, kepyur.wasm) under r/BUILD/: a URL per
# build, so a cache or CDN can never pair one build's kepyur.js with another's wasm
export KEPYUR_BUILD=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo dev)
BUILD=$KEPYUR_BUILD
npm ci --prefix "$ROOT/web/app" --no-audit --no-fund
npm run build --prefix "$ROOT/web/app"
mkdir -p "$OUT/site/r/$BUILD"
mv "$OUT/site/worker.js" "$OUT/site/r/$BUILD/"
cp "$OUT/wasm/kepyur.js" "$OUT/wasm/kepyur.wasm" "$ROOT/third_party/wifi-sdr/web/site/wsdr_bulkin.js" "$OUT/site/r/$BUILD/"
echo "export const BUILD = '$BUILD';" >"$OUT/site/build.js"
# the service worker: its cache is named by the build (and a new sw.js per deploy is how browsers find the update);
# it caches every file of the site for offline use
sed -i "s/__KEPYUR_BUILD__/$BUILD/" "$OUT/site/sw.js"
(cd "$OUT/site" && find . -type f ! -name precache.json ! -name sw.js ! -name '*.LICENSE' | sed 's|^\./||' | sort |
  node -e 'const f = require("fs").readFileSync(0, "utf8").trim().split("\n"); process.stdout.write(JSON.stringify({ build: process.argv[1], files: ["./", ...f] }))' "$BUILD") >"$OUT/site/precache.json"
ls -la "$OUT/site"
