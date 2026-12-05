# HoloNight Images

## Codex session scope

The repository where the session starts defines its scope for the entire session.
Start cross-repository work and umbrella work, including changing component
pins and coordinated installation, from the HoloNight umbrella root.

If the session starts in a component checkout or any directory within it,
keep edits, Git operations, and verification scoped to that component. If the
task requires work in the umbrella or another component, stop and tell the
user which work must be done from a new session at the umbrella root. Changing
directories or invoking tools against another checkout does not broaden the
session's scope.

Use Conventional Commits for every new commit: `type(scope): imperative summary`, or `type: imperative summary` when a scope adds no clarity.

Own synchronous image inspection, bounded raster decoding, SVG source loading/inspection/rasterization and structured metadata.
Use caller-owned seekable devices; never open or resolve a pathname. Keep persistent renderers, animation playback,
caches, workers and UI in consumers. Validate SVG resource policy before loading any renderer; retain Qt resource checks.
Run provider CTest and the installed-package test before handoff. Preserve GPL-3.0-or-later provenance from Viewer.



## Development and documentation

Use `task build` and `task test` for incremental native CMake/CTest work. Native builds
consume installed packages; use `CMAKE_PREFIX_PATH` for an explicit development prefix.
Use `task format` for the pinned formatter and `task check` for container acceptance.
Run `task check:integration` for installation/runtime changes. Container builds use
fresh build/prefix directories, separate from `build/dev` and `build/release`.
clangd reads `build/dev/compile_commands.json` directly.

Routine changes need tests and a commit explanation; update user documentation when
behavior changes. Substantial designs need one local SDD describing intent, decisions,
interfaces and acceptance. Cross-project changes need one umbrella note linking local
designs and stating contracts, dependency order and integration checks. Historical SDDs
remain historical. No separate planning, readiness, handoff or closure commits are required.
Keep routine logs and generated evidence in ignored build directories or CI artifacts.
Provider and consumer implementation may proceed together; publish providers before
consumer commits that reference them. Update umbrella pins per coherent milestone.

Clang-tidy translates GCC-only direct-access flags in temporary analysis databases;
no manual database edits are needed. See the umbrella
[translation contract](../docs/initiatives/clang-tidy-compatibility.md) when working
in the coordinated checkout. Standalone helper regressions: `python3 scripts/test-quality.py`.
