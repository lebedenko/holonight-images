# Isolated linked SVG resources

## Contract and ownership

An installed consumer can retain an SVG and its static raster dependencies as
bytes. Every operation runs synchronously in a fresh verified worker. The
parent checks structure and budgets. Only the worker interprets XML and codecs.
The provider never resolves source paths, mounts a resource directory, issues
resource descriptors or creates temporary files. Application scheduling, caches,
document lifetime and integration remain consumer responsibilities.

`discoverSvgResources(source, cancelled)` returns
`IsolatedResult<SvgResourceDiscovery>`. A successful discovery contains names in
first-use order, with each name listed once. Any failure leaves the list empty.
Discovery checks resource policy and XML structure. Geometry and actual renderability
are established during rendering. Callers retain one immutable copy of the main
bytes and supply an open, readable, seekable device positioned by the client.

`rasterizeLinkedSvg(source, resources, options, cancelled)` accepts a
`QMap<QString, QByteArray>` under the name `SvgResources`. The viewport variant
adds a document-to-device transform before cancellation. Both return
`IsolatedResult<SvgRenderResult>` and reuse the existing disabled-animation
renderer, fractional geometry, physical bounds, transparency and pixel format.
Every render checks the complete set of references again, even after successful
discovery. Missing and extra resources fail. Render requests can be repeated
without reacquiring files. Ordinary SVG operations still reject linked images
with `LocalImageReference`.

## Acquisition example

The [installed consumer](../../../tests/isolated-consumer/linked.cpp) builds the
[comparison adapter](../../../experiments/comparison/linked-acquisition.cpp)
as test code. It duplicates the caller's directory and main file descriptors,
captures the regular main file and verifies its identity beneath the directory.
The fixture uses the adapter's reserved name `main.svg`. After isolated discovery
the adapter independently checks relative names and prefix collisions. It opens
regular files with nonblocking `openat2` and the combined `RESOLVE_BENEATH`,
`RESOLVE_NO_SYMLINKS` and `RESOLVE_NO_XDEV` flags. An unavailable syscall fails
closed. The adapter checks device, inode, mode, size and nanosecond modification
and change times around each read, then reopens every name and the main file
under the pinned directory before publication. Cancellation or any observed
change discards the pending map. These checks detect observed changes. They
cannot guarantee an atomic multi-file snapshot.

## Validation and budgets

Plain relative image hrefs may include descendants, Unicode and repeated names.
The XML pass recognizes unqualified href and the XLink namespace. It rejects
conflicting attributes, absolute names, empty and dot components, traversal,
control characters, backslashes, URL schemes, percent encoding, queries and
linked fragments. It retains the ordinary rules for embedded raster data,
paint and use fragments, CSS, xml:base, entities, external stylesheets and
resource-changing animation. A single unsafe reference rejects the document.
The headless worker has no GUI font database. Linked documents with live
text, tspan or textArea return `Unsupported` with `FontUnavailable` before Qt
can abort. Title, description and stylesheet text survive serialization.

| Quantity | Ceiling |
| --- | ---: |
| Main device | 10 MiB |
| Linked occurrences and unique names | 256 each |
| UTF-8 name | 1,024 bytes |
| Each JSON control | 65,536 bytes |
| Main and unique captured resources together | 256 MiB |
| Serialized XML including data URIs | 256 MiB |
| Cumulative decoded image budget | 256 MiB |
| Output | 256 MiB |

The smallest applicable limit wins. Both peers check the manifest and subtract
lengths from the remaining input budget before transfer or allocation. The
helper checks signatures and static container eligibility, including APNG and
WebP animation indicators. Linked PNG, JPEG, BMP and WebP must pass both the
raster decoder and Qt's embedded-image policy. A compact WebP readable only
through the provider's fallback can therefore fail. GIF, TIFF, SVG and unknown
linked formats are ineligible.

The helper charges dimensions at a minimum of four bytes per pixel, allowing
for higher depths, and includes embedded rasters. A counting XML pass charges
each occurrence and its data URI prefix plus four bytes per three input bytes
rounded up to a full group. Only then does the worker decode unique resources
and serialize into a bounded memory device. XML tokens preserve document
structure and styling. Nonstandard XLink prefixes become equivalent SVG hrefs
for Qt. The ordinary validator checks the serialized document before renderer
load. The process memory limit also covers Qt internals and transient copies.
Large inputs can hit the deadline or process limit before a logical ceiling.

## Wire and failures

SVG protocol 2 retains operations 0 through 6. The helper probe
`--svg-linked-resources-version` enables optional manifest member
`svgLinkedResources` with integer value 1. Verified leases retain the capability
for their own generation. Requests 7, 8 and 9 select discovery, bounded render
and viewport render. Operation 9 also requires `svgViewport` version 1.
Missing support returns `Unavailable` before launch. Older bundles retain their
previous operations. Invalid advertised versions fail verification.

Linked controls carry the capability version, main byte length and a resources
array in strictly increasing QString key order. Each entry has a name and byte
length. Raw main bytes precede the raw resource segments in manifest order.
Discovery sends an empty array and replies with outcome, reason, names and no
pixel payload. Render responses use the validated SVG geometry and pixel
protocol. Invalid lengths, transforms, duplicates, unexpected replies and
trailing output fail closed. The existing acknowledgement, cancellation,
deadlines, verified retirement and cleanup failure precedence apply. Callers
must check runtime status and the optional result before provider outcomes.
There is no in-process fallback.

## Local qualification

Run the following from the component on a capable host. Keep the desktop
environment for sudo askpass. The host tests use disposable protected fixtures.

```sh
python3 scripts/test-isolated-runtime.py --build build/linked --build-type Release --protected-gif
python3 scripts/test-installed-linked.py build/linked
python3 scripts/test-installed-svg.py build/linked "$evidence"
sudo -A build/linked/tests/isolated-generation-test
sudo -A python3 scripts/test-protected-runtime.py --helper build/linked/holonight-images-helper
```

Use the runtime evidence directory printed by the first command for
`$evidence`. Run the session executable as the ordinary user with
`HN_SESSION_RUNTIME`, `HN_SESSION_FAULT_RUNTIME` and `HN_SESSION_STARTUP_RUNTIME`
pointing to protected selections of the production, fault and startup-fault
bundles. Raw logs and traces stay under the ignored build tree.

The Release run passed 17 CTest entries. Separate protected runs exercised
all 8 generation tests and 12 session tests. The installed consumer compared
normalized RGBA against a direct Qt oracle and independent pixels after asset
deletion and main-file replacement. Cases included fractional size, alpha,
repeat rendering, a 2048 by 1024 output, rotation, zoom and pan. Fault tests
covered blocked transfer, cancellation after receipt, wrong operation and
premature exit. Injection of ENOSYS prevented capture. Eight worker traces
showed no original directory or resource lookup. The generation tests covered
selection changes, lease retention and rollback.

### Timing observations

These measurements are local observations for application migration. The
self-contained SVG latency gates do not apply to this multi-stage workflow.
An optimized test harness timed the worker's private preparation function
(validation, raster preflight, decode and XML rewriting) separately from the
subsequent ordinary validation and 2048 by 1024 render. Each row is the median
of 31 calls using the same source with two references to one PNG. These
measurements exclude launch, wire transfer and cleanup.

| Raster | PNG bytes | Preparation including rewrite | Static render |
| --- | ---: | ---: | ---: |
| 3 by 4 | 108 | 0.196 ms | 3.732 ms |
| 512 by 512 | 2,229 | 1.083 ms | 5.489 ms |

In an untraced relocated-consumer run the 3 by 4 fixture took 0.069 ms
for descriptor capture and revalidation and 94 ms for isolated discovery.
The first 32 by 16 render took 113 ms, or 207 ms including acquisition and
discovery. The 2048 by 1024 render took 141 ms, or 235 ms with the same
acquisition and discovery costs. The respective worker peaks were 3,981,312
bytes for discovery, 5,238,784 bytes for the small render and 30,674,944
bytes for the large render. These peaks exclude parent allocations.
