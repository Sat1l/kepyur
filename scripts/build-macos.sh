#!/usr/bin/env bash
# Build the native Finder app. Only the small programs loaded into the adapter are MIPS.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
[[ $(uname -s) == Darwin ]] || { echo "Run this script on macOS." >&2; exit 1; }
for tool in cmake ninja pkg-config; do
  command -v "$tool" >/dev/null || { echo "Install the build dependencies: brew install cmake ninja pkg-config libusb" >&2; exit 1; }
done
pkg-config --exists libusb-1.0 || { echo "Install libusb: brew install libusb" >&2; exit 1; }
git submodule update --init third_party/archer-sdr
git -C third_party/archer-sdr submodule update --init external/devourer

tc="$root/build/toolchain"
prefix=${KEPYUR_MIPS_PREFIX:-mipsel-linux-gnu-}
if ! command -v "${prefix}as" >/dev/null; then
  prefix="$tc/prefix/bin/mipsel-linux-gnu-"
  if [[ ! -x ${prefix}as || ! -x ${prefix}ld || ! -x ${prefix}objcopy ]]; then
    version=2.44
    archive="binutils-$version.tar.xz"
    digest=ce2017e059d63e67ddb9240e9d4ec49c2893605035cd60e92ad53177f4377237
    mkdir -p "$tc"
    (
      cd "$tc"
      if [[ ! -f $archive ]]; then
        curl --fail --location --retry 2 -o "$archive.part" "https://ftp.gnu.org/gnu/binutils/$archive"
        echo "$digest  $archive.part" | shasum -a 256 -c -
        mv "$archive.part" "$archive"
      fi
      echo "$digest  $archive" | shasum -a 256 -c -
      stage=$(mktemp -d "$tc/staging.XXXXXX")
      trap 'rm -rf "$stage"' EXIT
      tar xf "$archive" -C "$stage"
      mkdir "$stage/obj"
      cd "$stage/obj"
      "../binutils-$version/configure" --target=mipsel-linux-gnu --prefix="$tc/prefix" \
        --disable-nls --disable-werror --disable-gdb --disable-gprof --disable-gprofng \
        --disable-sim --disable-dependency-tracking --without-zstd --with-system-zlib
      make -j"${CMAKE_BUILD_PARALLEL_LEVEL:-8}" MAKEINFO=true all-gas all-ld all-binutils
      make MAKEINFO=true install-gas install-ld install-binutils
    )
  fi
fi

export KEPYUR_MIPS_PREFIX="$prefix"
# This is a local build for the Mac running it. Tune the decoder for its CPU.
cpu_flag=-mcpu=native
if [[ $(uname -m) == x86_64 ]]; then cpu_flag=-march=native; fi
cmake -S native -B build/macos -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG $cpu_flag" -DKEPYUR_RADIO=ON -DKEPYUR_ARCHER=ON "$@"
cmake --build build/macos --target Kepyur kp_live kp_sim kp_replay hdz_replay
app="$root/build/macos/Kepyur.app"
exe="$app/Contents/MacOS/Kepyur"
usb_path=$(otool -L "$exe" | awk '/libusb-1\.0[.0-9]*\.dylib / {print $1; exit}')
usb_name=$(basename "$usb_path")
mkdir -p "$app/Contents/Frameworks"
cp -f "$(pkg-config --variable=libdir libusb-1.0)/$usb_name" "$app/Contents/Frameworks/$usb_name"
chmod u+w "$app/Contents/Frameworks/$usb_name"
embedded="@executable_path/../Frameworks/$usb_name"
if [[ $usb_path != "$embedded" ]]; then install_name_tool -change "$usb_path" "$embedded" "$exe"; fi
usb_license="$(pkg-config --variable=prefix libusb-1.0)/COPYING"
if [[ -f $usb_license ]]; then cp "$usb_license" "$app/Contents/Resources/libusb-COPYING"; fi
codesign --force --sign - "$app/Contents/Frameworks/$usb_name"
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"
echo "Launch with: open \"$root/build/macos/Kepyur.app\""
