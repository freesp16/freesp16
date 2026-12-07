# AGENTS.md

## Project Overview & Architecture
- **Language:** ISO C++20 (`CMAKE_CXX_STANDARD 20`, `CMAKE_CXX_EXTENSIONS OFF`)
- **Build System:** CMake (`>= 3.25`) + Ninja + `CMakePresets.json`
- **Primary Hardware Target:** Pioneer DJ TORAIZ SP-16 and DJS-1000 — quad-core **i.MX6 ARMv7 Cortex-A9**, 32-bit `armel` (`-mfloat-abi=softfp -mfpu=neon -mthumb`), **glibc <= 2.13**, fixed 64-frame audio blocks at 44.1 kHz.
- **External Hardware/OS Layer (`deck`):** Fetched via `cmake/Deck.cmake` (`../deck` if present, else pinned `DECK_GIT_TAG`). Re-exported in every translation unit via force-included `src/core/DeckNames.h` as `base::`, `hal::`, `sp16::`, `djs1000::`, `platform::`, `gui::` (`deck::render`), and `midi::` (`deck::midi`).
- **Module Hierarchy (enforced by `tools/lint/check-deps.py`):**
  - `src/core/` — Instrument dimensions (`core/Limits.h`), index types, scopes, capture ring (`CaptureHub.h`)
  - `src/dsp/` — Pure signal kernels, filters, delay lines, sample buffers, time-stretchers (real-time safe)
  - `src/fx/` — Built-in effects, `FxShell`, `FxProcessor` (`AllTypes` vs SP-16 `OnDemand` + `fxSleep`, real-time safe in `process()`)
  - `src/engine/` — Real-time audio engine (`Engine`), `EngineBridge` (SPSC/MPSC/`RetireQueue`), `ForkJoin` (core 1 + core 2 DSP helper), sequencer, voices, mixer, modulation, RT MIDI (`engine/midi_rt/`)
  - `src/model/`, `src/params/`, `src/edit/`, `src/presets/` — Data model, parameter catalogue, commands/undo, presets
  - `src/midi/`, `src/sync/`, `src/audio/` — MIDI `PortManager` (reader/writer threads + `SpscQueue` merge matrix), PRO DJ LINK, audio patches
  - `src/plugin/` — CLAP host (`InstanceProcess.cpp`, `Events.*`, `adapters/` are RT; scanner/loader/UI are message-thread)
  - `src/domain/`, `src/services/` — Operations, project/sample I/O, Pioneer stock interop, offline rendering
  - `src/surface/`, `src/viewmodel/`, `src/gui/` — Panel routing, view models, software & GLES2 screens/widgets
  - `src/app/` — Composition root (`EngineHost`, `AudioHost`, `MidiHost`, `PluginHost`, `units/sp16`, `units/djs1000`)
  - `tests/` — Catch2 unit tests (`tests/unit/`), bit-exact golden audio suites (`tests/golden/`), pixel-exact GUI snapshots (`tests/snapshot/`), Cortex-A9 cycle benchmarks (`tests/bench/`), and multi-threaded soak stress tests (`tests/stress/`)
- **Navigation:** Always inspect `.h` interfaces and callers before modifying `.cpp` files. Respect the module DAG in `tools/lint/check-deps.py`.

## Build & Verification Commands
Run these commands from the repository root after making changes. Never report a task complete if any applicable check fails:
- **Architecture, OS-Isolation & Source RT Linters:**
  `python3 tools/lint/check-deps.py && python3 tools/lint/lint-specifics.py && python3 tools/lint/rt-lint.py`
- **Headless Debug Build + ASan/UBSan + Runtime RT Allocator Hook:**
  `cmake --preset headless && cmake --build --preset headless -j"$(nproc)" && ctest --preset headless -j"$(nproc)"`
- **Optimized ASan/UBSan + RT Hook Soak Test:**
  `cmake --preset headless-relsan && cmake --build --preset headless-relsan -j"$(nproc)" && ./build/headless-relsan/tests/tests_stress_soak --seconds 5 --mode both`
- **ThreadSanitizer Concurrency & Soak Suite (required for bridge, `ForkJoin`, `SeqLock`, MIDI, sync, or CLAP changes):**
  `cmake --preset headless-tsan && cmake --build --preset headless-tsan -j"$(nproc)" && TSAN_OPTIONS="halt_on_error=1" ctest --preset headless-tsan -j"$(nproc)"`
- **Clang Desktop Build, `clang-tidy` Static Analysis, Binary ELF RT Audit & Packaging Metadata:**
  `cmake --preset linux-clang && cmake --build --preset linux-clang -j"$(nproc)" && ctest --preset linux-clang -j"$(nproc)"`
  `./scripts/ci-audit.sh --all build/linux-clang`
  *(Per-file check while iterating: `clang-tidy -p build/linux-clang src/<modified_file>.cpp`)*
- **Boot Smoke Test (2 s diagnostic 440 Hz tone to WAV):**
  `scripts/smoke-boot.sh build/linux-clang/src/app/freesp16 --display=none`
- **SP-16 Hardware ABI (`armel`, glibc <= 2.13) & QEMU Check (Docker hosts):**
  `scripts/armel-check.sh` *(headless + unit/golden/soak tests + ARMv7 ELF RT audit under `qemu-arm`)*
  `scripts/unit-build.sh` *(stripped SP-16 binary `deliverables/unit-armel/freesp16`)*

## C++20, RT Audio & SP-16 Hardware Conventions
- **Style:** Follow `.clang-format` (Allman braces, 4-space indent, 120 columns, space after `!` and before control-statement parens). Keep RT interfaces `noexcept`.
- **Determinism & Bit-Exactness:** Keep `-ffp-contract=off -fno-math-errno` invariants intact so scalar, x86_64 SSE2, and ARMv7 NEON produce bit-exact golden outputs (`tests/golden/` parity cases).
- **Zero Hardcoded Dimensions & Layer Isolation:** Use `core/Limits.h` (`core::kTracks`, `core::kScenes`, `core::kKnobs`, `core::kBlockFrames`) instead of raw literals `16`/`6`, keep OS/arch headers/macros strictly inside `deck` or OS-specific boundaries (`tools/lint/lint-specifics.py`), and keep `src/dsp/`, `src/fx/`, `src/engine/`, `src/midi/`, and `src/sync/` strictly free of GUI, display, X11, Wayland, and EGL/GLES dependencies (`./scripts/ci-audit.sh --rt-audit`).
- **Real-Time Audio Safety:** Applies to `src/engine/`, `src/dsp/`, `src/fx/`, `src/plugin/clap/InstanceProcess.cpp`, `src/plugin/clap/Events.*`, `src/plugin/adapters/`, and `engine::parallel::ForkJoin`. Never allocate (`new`/`delete`/`malloc`/`free`/`make_unique`/`make_shared` or growing container ops like `push_back`/`resize`/`reserve`), lock mutexes/condvars, throw exceptions, use `std::string`/`std::function`, log (`printf`/`std::cout`), or touch files in RT code. Message-thread setup/teardown living in RT files (constructors, `prepare()`, `build()`, `makeInstance()`, `collect()`) must carry an explicit `// rt-ok: <reason>` and never be called from `Engine::process*`, `FxProcessor::process`, `ForkJoin::run`/`workerLoop`, or CLAP `process()`.
- **Lock-Free Cross-Thread Communication:**
  - *Message thread -> Audio thread:* Post typed commands via `EngineBridge` (`base::rt::SpscQueue`); swap heap objects via `install()`/`installRaw()` so superseded objects retire through `base::rt::RetireQueue` (>= 2-block grace) and are destroyed off-RT in `EngineBridge::collect()`. Refcounted `dsp::SampleBuffer` swaps must never drop the final reference on the audio thread.
  - *Panel / MIDI -> Audio thread:* Post live triggers via `EngineBridge::postNote()` (`base::rt::MpscQueue`) and MIDI events via `midi::PortManager` per-slot `base::rt::SpscQueue` rings.
  - *Audio thread -> UI thread:* Publish telemetry via `Engine::UiFeed` (`base::rt::SeqLock`), discrete events via `EventQueue` (`SpscQueue`), and capture audio via `core::capture::CaptureRing`.
  - *Audio thread <-> DSP helper (SP-16 core 1 <-> core 2):* Hand off disjoint track masks via `engine::parallel::ForkJoin` (`alignas(64)` release/acquire atomics + `base::os::waitWhileEqual`/`wakeOne`), never `std::mutex` or `std::condition_variable`.
- **SP-16 Hardware & ABI Budgets:** Guard all third-party CLAP audio calls with `base::os::KeepDenormalMode` (protects ARMv7 VFP/NEON FTZ/DN state). Preserve `fx::Instances::OnDemand` and `fxSleep=true`, stay within the 24 MiB FX RAM budget (`tests/unit/engine/test_fx_memory.cpp`) and Cortex-A9 cycle budgets (`tests/bench/`), and keep every symbol compatible with **glibc <= 2.13** and 32-bit `armel`/`softfp` ABI (watch 64-bit `size_t`/pointer assumptions and narrowing conversions — enforced by stricter `bugprone-narrowing-conversions` in `src/{dsp,fx,engine,midi}/.clang-tidy`).
- **No Firmware:** Never commit Pioneer firmware, keys, disk images, recordings of the instrument, or disassembly-derived artifacts.

## Workflow Rules
- **Plan First & Compatibility Review:** For changes touching shared headers (`src/core/`, `src/engine/`, `src/model/`, `src/params/`, `src/midi/`), threading/RT paths, on-disk/interop formats (`.sixteen` CBOR, Pioneer `PIONEER DJ SAMPLER` import/export), `sdk/sp16-clap/`, or SP-16 target ABI, document invariants and compatibility impact before editing.
- **Tests & Clean Fixes:** Add or update Catch2 tests in `tests/unit/<module>/` alongside changes, verify `tests/golden/` parity for DSP/FX edits, and fix `-Werror`, `clang-tidy`, and sanitizer findings directly rather than silencing real bugs with blind casts or pragmas.
- **Minimal Diffs:** Do not reformat untouched files or refactor unrelated modules during targeted fixes.
