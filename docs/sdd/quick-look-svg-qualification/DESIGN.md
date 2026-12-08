# Quick Look static SVG sandbox qualification

**Verdict (2026-12-08)** — Pass on the host-native Release build with Qt 6.12.1.
The result supports designing an installed Images operation for self-contained,
static SVGs. The experiment covers the uncached Quick Look path.

The caller captures bytes from an open seekable device with a 10 MiB limit. Qt
inspects and rasterizes the byte payload inside the existing bubblewrap and systemd
scope with animation disabled and a 256 MiB output ceiling. The reply carries SVG
geometry, typed outcome, resource reason and normalized premultiplied RGBA8 pixels.
The parent checks the response layout, bound and outcomes before reading pixels.
The direct control uses the same revision's provider sources and the Quick Look
sequence of loading, inspecting and rendering. The experiment exercises neither
cache behavior nor cancellation during an active Qt render.

The [native report](../../../build/quick-look-svg/quick-look-evidence-_jf8eo8m/report.json)
passed all 19 scenarios, and all 17 launched scopes had verified empty or removed
cgroups. All 12 renders matched direct geometry and pixels exactly and matched
independent dimensions and pixel samples. Local and remote references, malformed
input and both budgets produced the expected outcomes without pixels. The input
budget rejected the source before launch. Both traces show worker execution inside
bubblewrap and zero attempts to access the fixture tree or the referenced local path.
The cancellation case received the worker's acknowledgement before any reply was
readable and returned zero accepted pixels. The report inventories the raw traces,
fixture and executable SHA-256 hashes, replies, pixels and cleanup records. The
fresh provider build passed all 17 focused SVG tests and all three provider CTest
entries, including the installed-package consumer. The comparison runtime passed
its 53 preflight and evidence helper tests.

Run from `holonight-images` on a host with Qt, bubblewrap, strace and a systemd user
manager with cgroup-v2 memory accounting. The runner creates a fresh evidence directory
and prepares its own Qt-only runtime bundle. Failed or incomplete evidence exits nonzero.

```sh
cmake -S experiments/comparison -B build/quick-look-svg -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/quick-look-svg --target qt-worker quick-look-direct capture-probe
python3 experiments/comparison/quick-look-svg.py build/quick-look-svg

cmake -S . -B build/quick-look-provider -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_TESTING=ON -DHOLONIGHT_IMAGES_ISOLATED=OFF
cmake --build build/quick-look-provider
QT_QPA_PLATFORM=offscreen build/quick-look-provider/tests/images-test --gtest_filter='Svg.*'
ctest --test-dir build/quick-look-provider --output-on-failure
```
