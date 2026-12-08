# Private Images viewport experiment

The overlay adds a one-shot SVG command to an archived copy of Images. It takes
captured SVG bytes, an affine transform from intrinsic document coordinates to
device pixels, and a viewport size in device pixels. The client and helper
validate input, output, dimensions and transform limits. The worker uses the
existing SVG resource validator and paints into a transparent premultiplied
image. The client checks the reply against the requested width, height,
format and byte budget and receives pixels only after verified scope cleanup.

The lab protocol is private to the changed helper. Build and stage the matched
variants with `stage.sh` as shown in the
[umbrella design note](../../../docs/initiatives/viewer-isolated-svg-viewport.md).
`test_wire.py` exercises helper-side framing, transform and budget checks with
a tiny local SVG. The overlay adds a launcher counter and a verification-only
callback at worker readiness. The callback allows the lab to cancel or kill
the specific worker scope and check cleanup after the call returns.
