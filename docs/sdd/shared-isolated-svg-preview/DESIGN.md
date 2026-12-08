# Shared isolated SVG preview

`IsolatedClient::svgSourceTransaction` captures a caller-owned seekable device
from offset zero, within the supplied input limit. The one-shot helper
validates the document with animation disabled and retains its prepared
renderer. A successful inspection carries the exact default size, view box
and document size. The client validates the inspection before invoking the
synchronous coordinator.

The coordinator returns no bound for an inspect-only completion, or a positive
pixel bound for one render. The second request carries the bound and the
original limits without a source payload. The client validates exact geometry
against inspection and checks the pixel dimensions, premultiplied RGBA8 layout,
stride and output budget. One-shot acknowledgement, normal helper exit and
verified hierarchical cleanup precede delivery. Cancellation discards all
provisional results. Cleanup failure takes precedence. Fixed-bound callers can
continue to use `rasterizeSvg`.

Every bundle requires SVG protocol 2, GIF protocol 1 and reusable-session
protocol 1. Preparation probes all three versions and includes the Qt SVG and
GIFLIB dependencies. Both explicit paths and protected generations verify
the same inventory and capability requirements before launching an operation.
Reusable and GIF sessions require a protected generation lease. Generation
selection still uses the existing manifest digest and ownership policy.

Run Release provider, relocated package, real worker fault and protected GIF
acceptance from the Images checkout:

```sh
python3 scripts/test-isolated-runtime.py --build build/shared-svg   --build-type Release --protected-gif
sudo -A build/shared-svg/tests/isolated-generation-test
python3 scripts/test-installed-svg.py build/shared-svg build/shared-svg/runtime-XXXXXXXX
```

Use the runtime evidence directory printed by the first command. The final
command records fixture and binary hashes, normalized pixels, syscall traces,
and scope cleanup evidence. It requires strace and the host user systemd
manager.
