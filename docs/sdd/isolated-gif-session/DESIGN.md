# Installed isolated GIF sessions

`HolonightImages::GifSession` is available in
`<holonight_images/isolated.h>` through the installed CMake target
`HolonightImages::Isolated`. Construct it on the thread that will operate and
destroy it, using a protected `RuntimeOwner::acquire()` lease.
`GenerationLease::supportsGifSessions()` reports the bundle capability.

`open(device, limits, cancelled)` captures an already-open, readable,
seekable device from offset zero. It retains the bytes in the sandbox worker
and leaves the device open. The caller can release the device as soon as
`open` returns. The result carries the logical canvas size and the raw loop
declaration. No declaration means one traversal, zero declares infinite
repeats, and a positive value counts repeats after the initial traversal.

`nextFrame(cancelled)` returns `Frame`, `End`, or `Damaged`. Frames use
`QImage::Format_RGBA8888_Premultiplied` with the raw centisecond delay converted
to milliseconds. Zero stays zero. Successful exhaustion returns `End` on
subsequent calls. `restart(cancelled)` opens a fresh decoder over the captured
bytes and returns the same canvas and loop facts, including after exhaustion.
Applications own playback timing, repeats and look-ahead.

Check `runtime` before reading `result`. Provider rejection or a damaged frame
is a validated outcome. Sandbox availability, malformed replies, the
15-second request deadline, cancellation and failed cleanup are runtime
statuses. A cancelled command discards its reply and triggers verified scope
retirement. Decode and protocol errors also retire the worker.
`close()` is idempotent and reports cleanup failure. Destruction also retires a
remaining worker. As with the isolated raster client, cancellation cannot
interrupt a blocking device read.

## Bundle and decoder

The manifest advertises `gifProtocol: 1`, and the dedicated helper mode
confirms version 1 in its readiness message and each sequenced reply.
Generations without the capability remain usable by the raster client and
reusable raster sessions. Runtime preparation records the ELF dependency
closure, including the privately linked GIFLIB shared library. Verification
requires the GIFLIB inventory entry for a GIF-capable bundle.

The [qualification design](../giflib-qualification/DESIGN.md) records the
GIFLIB candidate and compositing evidence. The installed helper scans GIF
blocks within bounded record and extension budgets. It uses
`DGifGetImageHeader` and `DGifGetLine`, checks that `SavedImages` stays empty
and keeps one canvas, a palette-index row, and a restoration rectangle for
disposal 3. Opaque disposal 2 uses the logical screen's global background.
The caller and worker both enforce canvas budgets, and the caller validates
reply lengths before accepting pixel data.

## Acceptance

- `task check:integration` uses the pinned Qt 6.12.1 image with GIFLIB 6.1.3.
  It stages Release, builds a separate installed CMake consumer, checks the
  relocated inventory and runs the compositor regression matrix through the
  relocated helper.
- `task test:isolated -- --build-type Release --protected-gif` builds Release against host libraries
  and exercises the relocated package under the host user systemd manager.
  The opt-in protected fixture uses `sudo -A` to stage disposable generations
  under `/run` and runs the consumer as the ordinary user. It covers device
  lifetime, restart, exhaustion, provider errors and a legacy raster helper bundled without GIF session support.
  The test-only helper stops inside a GIFLIB scanline read. The consumer
  verifies the pending frame is discarded and its cgroup is empty or gone
  after cancellation. The pause helper is built only for host runtime tests.
