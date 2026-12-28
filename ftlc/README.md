# FTLC on Windows

The playable experiment pairs [FTLC 0.5.0](https://github.com/rysana-os/ftlc/releases/tag/0.5.0) with the existing Clang host. Use it for fast changes to frame scheduling and motion smoothing. The [regular workflow](../CUSTOMISATIONS.md) builds and deploys the release executable. It remains the default.

## Build and run

Open PowerShell 7.4 or later at the checkout root. First run the regular build once to prepare the SDK and game compiler. The FTLC script downloads the pinned Windows compiler to `out\tools\ftlc-0.5.0` if needed and verifies its release hash. It leaves the system search path alone.

~~~powershell
.\build-and-deploy.ps1 -BuildOnly
.\build-ftlc.ps1 -Prepare
.\build-ftlc.ps1 -Fast -Launch
~~~

The test program, its host DLL and its own player data live in `out\build\ftlc\Release`. The script locates the player’s game through the local installation setting. Use `-Game 'path to game package'` to override it. Both builds use the usual game compiler for the locally generated game module. Keep that module and the game package private.

Close the experimental game before rebuilding. For the shortest loop, leave PowerShell open and run `.\build-ftlc.ps1 -Fast`. The script checks the compiler, builds the executable, then tests the actual DLL calls on synthetic guest memory. Add `-Launch` to play. Launch includes a game preparation check.

| Changed files | Command |
| --- | --- |
| `src/motion_smoothing.cpp`, its header, frame planning in `src/frame_cycle.h`, `ftlc/entry.cpp` or the portable endian functions | `.\build-ftlc.ps1 -Fast` |
| SDK calls in `src/main_loop.cpp`, shared interface layouts, launcher, menu, other host code, or changes after a rebase | `.\build-ftlc.ps1` |
| Renderer or SDK | Run the regular build first, then `.\build-ftlc.ps1` |

## Why these files are grouped together

The fast build passes the entry point and the original motion source to FTLC together. It uses `-O3 -march=native -j 10 --cache=off`. The executable is tuned for the local processor. Keep the portable files free of Windows, ImGui and ReXGlue headers. A narrow header supplies big-endian loads and stores with unaligned-safe copies and `std::byteswap`. In local trials, combining both inputs in one source file gave essentially the same time as passing two sources together. One compiler invocation per file added overhead. Caching helped unchanged builds and cost time on edits.

The same frame logic compiles into the regular executable or the FTLC executable. FTLC decides when to simulate, finish leaderboard requests, place interpolated objects, draw and restore them. The DLL keeps Windows timing and presentation, the SDK, PPC calls, graphics and UI. Only fixed-width data and opaque pointers cross the interface. The allocating side owns each object. The host catches SDK exceptions inside the callback and rethrows after the FTLC call returns.

## Repeat the comparisons

Run each command separately on an otherwise idle machine. Results stay under `out\bench`.

~~~powershell
pwsh -NoProfile -File .\ftlc\measure-builds.ps1
pwsh -NoProfile -File .\ftlc\measure-frames.ps1
pwsh -NoProfile -File .\ftlc\measure-game.ps1 -Height 720
pwsh -NoProfile -File .\ftlc\measure-game.ps1 -Height 2160
~~~

The build test uses fresh source copies and previously built SDK binaries. Each clean measurement includes compilation and linking of the application after CMake configuration. The five incremental builds change a real motion constant in a scratch copy. They time the CMake build target or FTLC compiler, excluding script setup, tests, deployment and startup.

The CPU test uses identical portable code in both compilers. It checks 1,024 moving objects across 600 steps and 2,400 pictures, verifies the restored values and compares draw checksums. It reports seven measured runs after warm-up. This isolates a busy interpolation workload.

The game test alternates which executable goes first. Three pairs run the same seeded Deadline round, with identical synthetic input, two pictures per step, no V-sync, a muted 640×360 window and isolated settings and saves. The renderer log must confirm the chosen internal resolution. The script checks input fields and a hash of the game’s 2,500-byte random state across all 800 steps. It discards the first 120 steps for timing. Picture throughput is derived from the simulation timestamps and pictures per step. It measures work submitted by the main loop. It does not count frames displayed by the monitor or validate every pixel.

## Full-host experiment

~~~powershell
pwsh -NoProfile -File .\ftlc\probe-host.ps1 -ScanSdk
~~~

This diagnostic intentionally returns a failure code when the link fails. It requires MinGW-w64 headers and the regular build. Supply `-MingwInclude` if they are outside the GCC installation. The optional SDK scan reads the renderer build’s local compilation database. Inspect `out\ftlc-port\batch.log`, `link.log`, `objects` and `sdk-status.csv`. The script writes source adaptations into a temporary overlay under `out`. It never launches or deploys that output.

The probe adapts time functions, file paths, type-name extraction, SIMD fallbacks and the Windows include order. It uses the real SDK headers. A common PPC header avoids inconsistent type declarations across translation units. Miniz uses only the in-memory APIs required here. Windows declarations are sufficient for compilation, but binary compatibility still needs work. FTLC measured 8-byte `long` and 4-byte `wchar_t` on this host. Windows APIs expect 4 and 2 bytes respectively.

All 43 host C++ units and miniz emitted FTLC objects. Both attempts to link reached the SDK’s external logging state, `g_slot_levels`. Adding the SDK logger from source exposed further spdlog and ReXGlue settings dependencies. The Windows compiler cannot use the existing MSVC import libraries or produce the required shared libraries with `-shared`. Several SDK components export the same factory names in separate DLLs. A single executable would need a static registry for them. Windows structured exceptions, Vulkan type checks and Direct3D headers also remain unresolved. The SDK scan covers C++ compilation entries under its own source tree. Third-party dependencies, generated game code and final linking require separate work.
