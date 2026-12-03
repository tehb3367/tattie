# Tattie

A code-first, agent-first 3D game engine written in C11 on WebGPU. One codebase ships natively to desktop (macOS & Windows) and to the browser (WebAssembly).

See [docs/plan.md](docs/plan.md) for the full vision, technical decisions, and phased roadmap.

## Tech Stack

- **Language:** C11 (warnings as errors, ASan/UBSan in Debug)
- **Graphics:** WebGPU (`webgpu.h`) + WGSL — prebuilt Dawn natively, Emscripten + `emdawnwebgpu` for web
- **Windowing / Input:** SDL3 (decoupled from `WGPUDevice` for headless CLI rendering)
- **UI:** Nuklear | **Math:** cglm | **Data:** JSONC | **Models:** cgltf | **Images:** stb | **Audio:** miniaudio
- **Build:** CMake

## Prerequisites (Phase 0)

- **macOS:** Xcode Command Line Tools (`clang`), `cmake`, `ninja` (`brew install cmake ninja`), and Emscripten (`brew install emscripten` or `emsdk`) for web builds
- **Windows:** MSVC or Clang, `cmake`, `ninja`, and `emsdk` for web builds
- Prebuilt Dawn + SDL3 wiring will be added next as part of Phase 0.

## Quick Start

```sh
# Configure and build (Debug, with ASan + UBSan)
cmake --preset debug
cmake --build --preset debug

# Run the CLI
./build/debug/tattie --help
./build/debug/tattie --version --json

# Web build (requires Emscripten / emcmake)
emcmake cmake --preset web
cmake --build --preset web
```

## Layout

```text
tattie/
├── CMakeLists.txt      # Cross-platform native + Emscripten build
├── CMakePresets.json   # debug / release / web presets
├── AGENTS.md           # Agent guide and engine invariants (Claude, Gemini, others)
├── CLAUDE.md           # Imports AGENTS.md for Claude Code
├── docs/
│   └── plan.md         # Full architecture & phase roadmap
└── src/
    ├── main.c          # Entrypoint
    ├── cli.h / cli.c   # `tattie` CLI dispatch and subcommands
```
