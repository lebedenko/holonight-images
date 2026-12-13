#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
images=$(cd "$(dirname "$0")/../.." && pwd)
run=$(realpath -m "${1:?pass a new build directory}")
plugins=${2:?pass the host Qt plugin directory}
mkdir "$run"
baseline=3fff1c40b74628bc1a886f11748b4e4d27dbffa1
mkdir "$run/source"
git -C "$images" archive "$baseline" | tar -x -C "$run/source"
git -C "$run/source" apply "$images/experiments/svg-viewport/viewport.patch"

for variant in baseline clipped; do
  source="$run/source"
  if [[ $variant == baseline ]]; then
    mkdir "$run/baseline-source"
    git -C "$images" archive "$baseline" | tar -x -C "$run/baseline-source"
    source="$run/baseline-source"
  fi
  build="$run/$variant-build"
  prefix="$run/$variant"
  bundle="$run/$variant-bundle"
  cmake -S "$source" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF -DHOLONIGHT_IMAGES_ISOLATED=ON \
    -DHOLONIGHT_IMAGES_RUNTIME_BUNDLE="$bundle" -DCMAKE_INSTALL_PREFIX="$prefix"
  cmake --build "$build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
  python3 "$source/scripts/prepare-isolated-runtime.py" \
    --helper "$build/holonight-images-helper" --plugins "$plugins" --output "$bundle"
  cmake --install "$build"
done
