# Isolated SVG viewport

`IsolatedClient::rasterizeSvgViewport()` extends the one-shot SVG protocol.
The caller supplies an open seekable device, a physical pixel size, a
document-to-device affine transform and input and output byte ceilings.
The client and helper both require a positive size with each extent at most
16,384 pixels and four bytes per pixel within the output ceiling. The
transform must be invertible and its six affine coefficients must be finite
and bounded. The helper applies the existing static SVG resource policy
before painting into a transparent viewport.

Replies return SVG resource reasons and intrinsic geometry alongside
premultiplied RGBA8 pixels. The normal one-shot lifecycle verifies worker
cleanup before releasing a reply. Cancellation discards provisional pixels.

Bundle preparation probes the helper for optional `svgViewport: 1` support
under SVG protocol 2. Verification reads this capability from the checked
manifest for explicit bundles and protected generations. A viewport request
on a bundle without the capability returns runtime unavailability before
launch. Existing SVG operations continue to use protocol 2 independently
of the new capability.
