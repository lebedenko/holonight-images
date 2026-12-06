# Sandboxed GIF decoding qualification

## Decision

Advance GIFLIB 6.1.3 to a separate integration milestone. This qualification
uses the Arch `giflib 6.1.3-2` shared library as installed, with the compositing
adapter confined to the private Images comparison harness.

Stock Qt 6.12.1 from the 2026-11-27 Arch CI candidate repeated the host-native
local-palette failure. The focused cases ran three times each. The reduced
local-palette disposal-2 control and the larger prefix both returned incorrect
frame 2 pixels on each traversal. The global-palette disposal-2 control, raw
delays and repeated exhaustion for absent, finite and infinite loop declarations
passed. File tracing verified that the sandbox opened the CI copy of
`libqgif.so`, SHA-256
`991e68c90e3f461975ecc61a4c816450a9138a20c5defab856f9c31765bab549`.

## Candidate

The private worker opens GIFLIB over captured bytes and uses
`DGifGetImageHeader` and `DGifGetLine` to avoid per-frame entries in
`SavedImages`. It keeps one premultiplied RGBA canvas, the prior rectangle when
disposal 3 requires restoring it, and one palette-index row. The worker
validates frame bounds before decoding, applies GIF interlace passes, preserves
transparent pixels and restores the global background on opaque disposal 2.
The structural GIF scanner supplies intrinsic loop facts and rejects truncation.
Restart opens a fresh decoder over the same captured bytes, and a completed
decoder keeps returning end-of-stream. GIF plain-text rendering is outside the
candidate's raster coverage and returns an error.

The loaded library was `libgif.so.7.2.0`, SHA-256
`bf1b53582f55b37001bbde46f0f3163679ab9925e4285d8fe8d0b73254468a10`.
The qualification ran in the existing Bubblewrap and systemd scope harness.
Exact pixels and raw delays passed for all independent fixtures, including
interlaced rows, transparent canvas, local palettes and consecutive disposal-3
frames. No-loop, finite-loop and infinite-loop cases passed with both partial
and exhausted restarts. Truncated inputs and out-of-bounds frames returned stable
errors. The 1,024-frame retention workload produced no GIFLIB saved-image
entries. Across 64 scope samples, the median RSS and anonymous-memory growth
were each 32 KiB, below the existing 32 MiB threshold. Cancellation was requested
after the input callback entered from `DGifGetLine`. The outstanding response
was discarded, the launcher exited and its scope was verified empty.

The umbrella's ignored `build/qt-6.12.1-ci` directory holds the stock Qt traces,
`stock-probes/results.json` and `giflib-evidence/results.json`. See the
[comparison README](../../../experiments/comparison/README.md) for the candidate
command and [GIFLIB's sequential API](https://giflib.sourceforge.net/gif_lib.html#Sequential%20reading)
for the decoder interface.

## Integration boundary

Images owns the sandboxed sequential decode session over a captured source. It
provides intrinsic loop metadata, premultiplied frames, raw frame delays, and
distinct frame, end and error results. It owns restart over the captured bytes
and cancellation with verified worker cleanup. Viewer owns timing, loop
scheduling and one-frame look-ahead. Production integration should exercise
the installed Images API and runtime bundle before Viewer adopts the provider.
