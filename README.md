# HoloNight Images

For current build, test, container acceptance and provider workflows, see [DEVELOPMENT.md](DEVELOPMENT.md).

Synchronous Qt raster/SVG inspection, bounded decoding/rasterization and structured EXIF facts for HoloNight applications.
Extracted from HoloNight Viewer and Files under GPL-3.0-or-later.

Requires CMake 3.25+, C++23, Qt 6.11 Core/Gui/Svg, libexif and libwebp. Tests additionally use installed GoogleTest >=1.14 (CONFIG) and Python.
The in-process API has no KDE build dependency. Its formats come from the available Qt image handlers. The isolated runtime has an explicit plugin inventory.

```sh
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/release
ctest --test-dir build/release --output-on-failure
cmake --install build/release --prefix /your/prefix
```

Consumers use `find_package(HolonightImages CONFIG REQUIRED)` and link `HolonightImages::Images`.
The installed-package CTest builds and executes a separate consumer using only the staged prefix.

```cpp
#include <holonight_images/image.h>
const HolonightImages::Limits policy{
    256 * 1024 * 1024, 32000000, 32768, 128 * 1024 * 1024,
    1024 * 1024, 64 * 1024 * 1024, 4096};
const std::atomic_bool cancelled{false};
auto result = HolonightImages::decode(openDevice, {.limits = policy, .bound = {512, 512}}, cancelled);
```

The caller owns an already-open, readable, seekable device and grants exclusive access during each call.
Calls begin at offset zero and leave position unspecified. They never close or reopen the source pathname.
Applications own workers, scheduling, caches, UI and translated errors. Cancellation is checked between operations;
a blocking codec call cannot be interrupted. Set Qt's process-wide allocation ceiling at application startup.
Per-call limits reject input/source dimensions before decoding and validate actual output bytes afterwards;
they cannot account for every internal allocation of third-party codecs.
Raster and metadata reads and seeks respect the absolute input byte boundary. Rereads
within it are allowed. A read reaching the boundary probes one extra byte without
passing it to the codec. If the device understates its size, unread trailing bytes
can escape detection. TIFF metadata scanning uses the smaller of the input and TIFF
budgets, excluding the synthetic EXIF prefix.

`inspect` reports canonical format, stored dimensions, intrinsic transformation and policy-oriented dimensions,
and optionally reads EXIF. `decode` reports the same header facts and returns the first raster frame; use
`readMetadata` or `inspect` for EXIF. Output bounds apply after intrinsic orientation and never upscale.
A failed fallback resize or an output exceeding the decoded byte budget returns `ResourceLimit`
with an empty image and the successful header facts. Cancellation takes precedence.
Orientation defaults to Apply exactly once; Ignore exists for consumers that explicitly require stored pixels.
Raster outcomes distinguish Success, Unsupported, Damaged, ResourceLimit, IoFailure and Cancelled. Qt codec
failures without a specific I/O diagnosis are Damaged; an unknown damaged signature may be Unsupported.

Metadata is best effort: absent or malformed tags remain absent, oversized blocks are skipped with ResourceLimit,
and metadata failure does not invalidate an otherwise decodable raster. Structured facts contain values without
application labels, units or translations. JPEG, PNG, WebP and classic TIFF extraction is bounded; BigTIFF EXIF
is not supported. The private fallback accepts only simple single-bitstream WebP RIFF files; extended and animated
containers retain Qt's interpretation. Plugins advertising the same capability have no guaranteed priority
([Qt plugin selection](https://doc.qt.io/qt-6/qimageioplugin.html)).

See [design](docs/sdd/shared-image-architecture/DESIGN.md) and [verification](docs/sdd/shared-image-architecture/TASKS.md).

## Local sanitizer fuzzing

Opt in using a separate Clang build. The normal library and installed package stay
uninstrumented; fuzz targets are never installed.

```sh
cmake -S . -B build/fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=OFF -DHOLONIGHT_IMAGES_FUZZING=ON
cmake --build build/fuzz --parallel 2
python3 scripts/fuzz-local.py build/fuzz build/fuzz-evidence --seconds 600
```

The runner requires an empty evidence directory, replays generated seeds, then
runs separate raw-EXIF, container-metadata and bounded-decode campaigns. Use
`--harness exif|metadata|decode` to select one. It retains commands, tool versions,
source/binary/seed/corpus hashes, logs and crash artifacts in `campaign.json` and
adjacent files, and exits nonzero on a finding or timeout. Inputs are capped at
1 MiB, RSS at 2 GiB, each input at 10 seconds, each campaign at 600 seconds and
Qt image allocations at 16 MiB. Read/seek faults, cancellation and small resource
budgets are exercised alongside ordinary inputs.

System Qt codecs and libexif/libwebp are not fully sanitizer-instrumented. A
finding is evidence to investigate, not a reason to suppress sanitizer checks.
LeakSanitizer needs an environment without ptrace restrictions. See the
[maintenance verification](docs/sdd/shared-image-maintenance/VERIFICATION.md)
for the retained Qt PDF plugin leak finding and coverage limitations.

## SVG mechanics

`holonight_images/svg.h` is a separate API; raster `decode` still never upscales.
Use `loadSvg(device, inputBytes, cancelled)` to retain bytes from a seekable device. It checks both reported size
and actual bytes, leaves the device open, and never opens a pathname. Viewer and Files use a 10 MiB source limit.
Pass the loaded bytes to `inspectSvg` or `rasterizeSvg`; those byte-based calls assume the caller has bounded input.
SVGZ is unsupported.

`SvgFacts` reports default size, effective Qt viewBox and chosen document size separately. The document size prefers
positive finite default dimensions and falls back to a positive finite viewBox. Fractional pixel lengths and viewBox
geometry stay floating point until `svgPixelSize` rounds to an explicit positive pixel bound. Use the same helper
for requested pixels and cache adequacy, always with the original viewport bound (do not fit a rounded result again).
SVG may enlarge beyond its logical dimensions. Raster source-pixel/extent budgets do not apply to SVG coordinates.

```cpp
#include <holonight_images/svg.h>
auto source = HolonightImages::loadSvg(openDevice, 10 * 1024 * 1024, cancelled);
if (source.outcome == HolonightImages::Outcome::Success) {
  auto preview = HolonightImages::rasterizeSvg(
      source.bytes, {.bound = {512, 512}, .outputBytes = 16 * 1024 * 1024}, cancelled);
  // preview.inspection carries Outcome, facts and any structured resource-policy reason.
}
```

Resource validation happens before renderer loading, including on rasterization. Fragments and embedded base64
PNG/JPEG/GIF/WebP/BMP images with matching raster signatures are permitted. External references, stylesheets,
entity declarations, external DTDs, xml:base and resource-changing animations are rejected with Unsupported and
`SvgResourceReason`. CSS escapes and malformed resource syntax are conservatively unsupported. Ordinary CSS
styles and animation rules are retained; this validator is not a general browser/CSS engine. Embedded image
availability still depends on the corresponding raster handler.

`classifySvgReference` distinguishes fragments, embedded rasters, local files, external and invalid references
without resolving paths. Only an `Unsupported` inspection with `LocalImageReference` is eligible for Viewer's
consumer-owned local linked-image path. Other rejection reasons must not select that path, and rejected documents
must not satisfy Files caches. Files owns translated explanations and its SVG thumbnail-policy version.

Rendering returns transparent ARGB32_Premultiplied pixels, enforces `outputBytes` before QImage allocation, and
uses explicit [Qt SVG options](https://doc.qt.io/qt-6/qtsvg.html). Animation is Disabled by default; Enabled retains
Qt animation handling for Viewer. Neither option enables AssumeTrustedSource. Limits cannot account for every
Qt internal/intermediate allocation; cancellation is cooperative between Qt calls. Consumers own persistent GUI
renderers, scheduling, cache identity, viewport/DPR policy and presentation. A GUI application is required for
SVG content using fonts, as with QSvgRenderer directly.

See the [SVG specification](docs/sdd/shared-svg-support/SPEC.md) and [tasks](docs/sdd/shared-svg-support/TASKS.md).

Qt treats image-element fragment hrefs as filenames rather than document-local references, so these are rejected.
Data URIs must use the lowercase `data:` scheme and contain a decodable raster, preventing Qt's ordinary failed-data
filename fallback. Fragment references in use/paint resources remain allowed. Embedded decode is subject to Qt's
allocation ceiling and renderer resource checks, not the caller's final output-image budget.

## Opt-in isolated image client (Linux)

The host-native isolated bundle includes KDE's AVIF and HEIF Qt plugins.
It decodes the primary still at 8 or 10 bits for SDR sRGB and Display P3 and
delivers sRGB pixels with alpha. PQ and HLG content is unsupported. New bundles
may exceed the old 128 MiB limit and require rebuilt clients before activation.
See the [runtime design](docs/sdd/sandboxed-still-images/DESIGN.md).

`HolonightImages::Isolated` provides synchronous inspection, structured metadata and
first-frame raster decoding, and static SVG rendering. `IsolatedClient` uses a fresh sandboxed helper and
returns success after verified exit and cleanup. Protected installations also
support explicitly owned reusable workers; see the
[protected-generation and session contract](docs/sdd/bounded-sandbox-reuse/DESIGN.md).
The [original raster design and limits](docs/sdd/isolated-raster/DESIGN.md) remain
historical. Existing in-process APIs remain available.

Build and explicitly prepare a host-native runtime before staging (choose a **new**
bundle output directory each time the helper changes):

```sh
cmake -S . -B build/isolated -G Ninja -DCMAKE_BUILD_TYPE=Release -DHOLONIGHT_IMAGES_ISOLATED=ON
cmake --build build/isolated
python3 scripts/prepare-isolated-runtime.py --helper build/isolated/holonight-images-helper \
  --plugins /usr/lib/qt6/plugins --output build/runtime-release
cmake -S . -B build/isolated -DHOLONIGHT_IMAGES_RUNTIME_BUNDLE="$PWD/build/runtime-release"
cmake --install build/isolated --prefix "$PWD/build/staged"
cmake -S . -B build/isolated -DHOLONIGHT_IMAGES_RUNTIME_TESTING=ON
ctest --test-dir build/isolated --output-on-failure
```

`IsolatedClient::rasterizeSvg` accepts a caller-owned seekable device and a positive
pixel bound. It renders self-contained SVGs with animation disabled and returns
logical geometry and owned premultiplied RGBA8 pixels. Callers can lower the 10 MiB
input ceiling and 256 MiB output ceiling. `svgSourceTransaction` also lets
callers choose a render bound after validated inspection or complete without
rendering. Every runtime bundle requires SVG protocol 2, GIF protocol 1 and
reusable-session protocol 1. See the [shared isolated SVG contract and acceptance commands](docs/sdd/shared-isolated-svg-preview/DESIGN.md).

`IsolatedClient::rasterizeSvgViewport` takes a physical viewport size and a
document-to-device affine transform. It returns transparent premultiplied
pixels for that viewport after verified cleanup. This operation requires the
optional `svgViewport` bundle capability under SVG protocol 2.
See the [viewport contract](docs/sdd/isolated-svg-viewport/DESIGN.md).

The installed [GIF session API](docs/sdd/isolated-gif-session/DESIGN.md) uses
`GifSession` with a protected runtime generation. It returns sequential
premultiplied frames, raw delays and the source's loop declaration.
Isolated builds require GIFLIB and bundle its shared library with the helper.

Consumers link `HolonightImages::Isolated`, include `holonight_images/isolated.h`,
and construct `IsolatedClient` with the absolute staged
`libexec/holonight-images/runtime` directory. Check `runtime == RuntimeStatus::Success`
and `result` before examining the provider outcome. Missing/altered runtimes,
namespace denial and infrastructure failures never fall back to in-process decoding.
Runtime operations require Linux unprivileged namespaces, bubblewrap, a user systemd
manager and cgroup v2. The trusted gate loads host dependencies before entering the
verified sandbox; bundled codecs process image bytes only inside that sandbox.

Mutable-directory calls perform complete runtime verification on every call.
Managed installations use root-owned generations and shared directory leases;
`RuntimeOwner` validates once per selection epoch and exposes explicit `refresh()`.
A failed refresh revokes acquisitions without stale fallback. `ReusableSession`
requires a session-capable lease; successful `SessionResult` proves transaction
completion acknowledgement while its helper remains alive. Explicit retirement
verifies terminal cleanup. Worker compromise can persist until recycling.
Keep the session alive and in place throughout each call. During capture and
both transaction callbacks, nested transactions and retirement return
`Unavailable`. The session reports busy through `ready() == false` and
`idleMemoryBytes() == -1`. Change callbacks only between calls.

Cancellation during raster or SVG cache capture discards provisional results
and retires the dispatched worker even if the coordinator catches the exception.
Cleanup failure takes precedence. Cancellation before dispatch preserves readiness.

Startup and active transactions have separate 15-second deadlines; cleanup has a
separate five-second budget. Cancellation checks cannot interrupt blocking device
reads or runtime hashing. Caller output
budgets, the 256 MiB input/transport ceiling, Qt's 256 MiB allocation limit, and the
2 GiB scope memory limit with zero swap serve separate purposes. Sending the borrowed
capture removes one full payload copy; it does not bound total parent RSS. Scope
memory excludes parent capture, verification and output allocations.

Untagged pixels and exact matches to Qt's eight named color spaces, including Adobe
RGB, are supported. Other valid profiles return `Unsupported`; they are neither
converted nor silently dropped. See the [historical consumer and performance evidence](../docs/initiatives/image-isolation.md#corrected-experiment-0-completed-2026-11-09)
for measured behavior and its limits.

For the complete native provider/installed-consumer/fault matrix, run
`task test:isolated` (or `task test:isolated -- --build-type Release --build build/isolated-release`).
This prepares unique production and test-only fault bundles in the ignored build
tree. It requires access to the user session manager and unprivileged namespaces.
Container acceptance builds and stages the opt-in package, but does not claim host
namespace/cgroup runtime acceptance. The default `HOLONIGHT_IMAGES_RUNTIME_TESTING=OFF`
still builds the separate installed consumer; `ON` also executes it.

The installed package exports `HolonightImages_RUNTIME_DIRECTORY`, resolved relative
to the selected package prefix, for consumers constructing an `IsolatedClient`.
After staging or relocating the prefix, select the new package and pass this value
explicitly. Consumer deployment defaults must not embed a temporary DESTDIR.

### Linked SVG resources

Link the installed `HolonightImages::Isolated` target. Pass the runtime directory
and keep a single captured SVG buffer across discovery and rendering. In this
example `captureBeneath` is a consumer callback returning
`std::optional<HolonightImages::SvgResources>`. It opens validated names relative
to a retained directory descriptor and checks for observed file changes.

```cpp
#include <QBuffer>
#include <holonight_images/isolated.h>

QImage preview(const QString& runtime, QByteArray capturedSvg,
               const std::atomic_bool& cancelled, auto captureBeneath) {
  using namespace HolonightImages;
  IsolatedClient client(runtime);
  QBuffer source(&capturedSvg);
  if (!source.open(QIODevice::ReadOnly)) return {};
  const auto found = client.discoverSvgResources(source, cancelled);
  if (found.runtime != RuntimeStatus::Success || !found.result ||
      found.result->outcome != Outcome::Success) return {};
  const auto resources = captureBeneath(found.result->names, cancelled);
  if (!resources) return {};
  const auto rendered = client.rasterizeLinkedSvg(source, *resources, {.bound = {512, 512}}, cancelled);
  if (rendered.runtime != RuntimeStatus::Success || !rendered.result ||
      rendered.result->inspection.outcome != Outcome::Success) return {};
  return rendered.result->image;
}
```

Use `rasterizeLinkedSvgViewport` with the same inputs and a document-to-device
transform for physical viewport rendering. The [installed test consumer](tests/isolated-consumer/linked.cpp)
demonstrates descriptor acquisition, retention and repeated rendering. See the
[linked SVG design](docs/sdd/isolated-linked-svg/DESIGN.md) for limits, supported
static raster formats, live text restrictions and runtime capabilities.
