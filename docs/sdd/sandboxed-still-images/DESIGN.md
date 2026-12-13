# Sandboxed AVIF and HEIF stills

The isolated Images helper recognizes AVIF and HEIF by content. The host-native
bundle includes the KDE Qt image plugins and their transitive ELF dependencies.
Container orientation determines presentation geometry. The helper converts SDR
pixels to sRGB with alpha intact and rejects PQ and HLG. Multi-image containers
use the primary still. The existing image limits and worker lifecycle apply.
Sequence playback and AVIF/HEIF EXIF metadata are outside this milestone.

The qualified Release dependency inventory on the development host measured
137,798,240 bytes (131.415 MiB) across 76 files including the manifest. The bundle ceiling is 144 MiB
and the file ceiling is 128. Clients built with the old 128 MiB limit reject this
bundle. Consumers with the new limit can still use the previous generation for
its existing formats. The installed consumer fixtures cover geometry, primary
selection, alpha, SDR color, HDR rejection and malformed or over-budget inputs.
