# Tattie — Agent Guide

Tattie is a code-first, agent-first 3D game engine written in **C11** on **WebGPU** (`webgpu.h` + WGSL), building natively (macOS & Windows via prebuilt Dawn + SDL3) and for the browser (Emscripten + `--use-port=emdawnwebgpu`).

Read [docs/plan.md](docs/plan.md) for the full design and phase checklists.

## Current Phase

**Phase 4: Characters** — skeletal animation playback from a shared glTF humanoid skeleton, recipe-to-mesh character builder with rigid bone parenting, face textures and expressions, `tattie char new` / `tattie char sheet`, Nuklear builder panel, and terrain character controller. Phases 0–3 are done on macOS and the web; the Windows build is still unverified.

## Hard Invariants

1. **C11 + Warnings as Errors:** Every translation unit compiles with `-std=c11`, `-Wall -Wextra -Wpedantic -Werror` (Clang/GCC) or `/W4 /WX` (MSVC). Debug builds enable ASan and UBSan on Clang/GCC.
2. **Core `webgpu.h` only:** Do not rely on Dawn-specific extensions so native and `emdawnwebgpu` stay source-compatible.
3. **Browser owns the main loop:** Never write a blocking `while (running)` loop for interactive rendering. Structure frame stepping as a callback compatible with `emscripten_set_main_loop`.
4. **Decoupled GPU init:** `WGPUDevice` initialization must not depend on SDL3 window creation so headless CLI commands (`tattie shot`, `tattie run`, `tattie test`) work without a window.
5. **Web build stays green:** Keep native and Emscripten builds working from Phase 0 onward.
6. **CLI contract:** Every `tattie` subcommand supports `--json`, returns a non-zero exit code on failure, reports errors with `file:line: message` where applicable, and produces deterministic output.
7. **Plain-text data:** Scenes, worlds, styles, and character recipes live in JSONC text files. No binary editor formats.

## Build Commands

```sh
cmake --preset debug
cmake --build --preset debug

cmake --preset release
cmake --build --preset release

emcmake cmake --preset web
cmake --build --preset web
```

## Git

Work directly on `main`: commit and push to `main` unless told otherwise. Do not create feature branches or PRs by default.
