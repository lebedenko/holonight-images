# Installed isolated static SVG rendering

The [shared isolated SVG preview design](../shared-isolated-svg-preview/DESIGN.md)
supersedes this initial wire and bundle contract. The original qualification
and evidence below are retained for reference.

`HolonightImages::IsolatedClient::rasterizeSvg` captures a caller-owned, open
seekable device from offset zero and sends the bytes to a fresh helper. The
required positive pixel bound allows enlargement. The input and output ceilings
default to 10 MiB and 256 MiB and callers can lower them. Capture failures
return provider outcomes before runtime selection. The caller retains the open
device and its position is unspecified after the call.

The helper calls the Images provider with animation disabled. The provider
validates references before Qt loads the SVG. The reply preserves default
size, view box, document size, outcome and resource rejection reason. The
client verifies the requested viewport, format, stride and byte count before
reading the pixel payload, and returns owned premultiplied RGBA8 pixels.
One-shot acknowledgement, normal helper exit and hierarchical cgroup cleanup
precede delivery. A cancelled call discards any provisional reply. Cleanup
failure takes precedence over cancellation and provider outcomes.

The one-shot wire envelope includes a versioned SVG operation, with only source
bytes, byte ceilings and the pixel bound supplied by the caller. Reusable
sessions and source transactions continue to handle raster operations. Bundle
preparation probes the helper and writes `svgProtocol` to the hashed inventory
manifest. Both explicit bundles and protected generation leases require that
capability and its bundled Qt SVG library before launch. Older bundles continue
to serve their existing operations. Embedded PNG and BMP use QtGui, while
JPEG, GIF and WebP use the existing runtime image plugins.

## Reproduce local acceptance

Run from the Images checkout on a host with the user systemd manager, cgroup v2,
bubblewrap, Qt image plugins and strace. The protected GIF regression stages
disposable test bundles under `/run` through `sudo -A`.

```sh
cmake -S . -B build/installed-static-svg -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DHOLONIGHT_IMAGES_ISOLATED=ON -DHOLONIGHT_IMAGES_RUNTIME_TESTING=ON
cmake --build build/installed-static-svg -j 6
ctest --test-dir build/installed-static-svg --output-on-failure \
  -R '^(images|svg-without-image-plugin|isolated-(capture|protocol|verification|transaction|cleanup))$'
python3 scripts/test-isolated-runtime.py --build build/installed-static-svg \
  --build-type Release --protected-gif --jobs 6
python3 scripts/test-installed-svg.py build/installed-static-svg \
  build/installed-static-svg/runtime-XXXXXXXX
```

Use the evidence directory printed by the native runtime script in the last
command. The SVG runner creates a fresh `svg-acceptance-*` directory. It stores
hashes, exact comparison results, normalized pixels, syscall traces for embedded
PNG and a rejected local reference, and fault and cancellation cleanup evidence.
It uses the qualification suite's fixtures and independent geometry and pixel
expectations at 128, 512 and 1401 pixels. The relocated consumer also checks
capture failures, resource reasons, malformed input, both byte limits, static
animation behavior and legacy capability rejection. The native installed-package
test exercises protected SVG selection alongside the raster and GIF regressions.
