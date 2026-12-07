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

- **macOS:** Xcode Command Line Tools (`clang`), `cmake`, `ninja` (`brew install cmake ninja`), and Emscripten (`emsdk`, or `brew install emscripten`) for web builds
- **Windows:** MSVC or Clang, `cmake`, `ninja`, and `emsdk` for web builds
- **Emscripten:** tested with emsdk 7.0.1 (Dawn's release notes list 5.0.6 for the pinned `emdawnwebgpu` package; 7.0.1 builds and runs it unchanged). `tattie build --web` finds it on its own: `emcmake` on `PATH`, else `$EMSDK/emsdk_env.sh`, else `~/emsdk/emsdk_env.sh` (`emsdk_env.bat` under `%EMSDK%` or `%USERPROFILE%\emsdk` on Windows).
- **Dawn** is not installed by hand: the first configure downloads Google's prebuilt Dawn release (pinned version and SHA-256 in `cmake/dawn.cmake`) into `third_party/dawn/` and reuses it afterwards. Set `-DTATTIE_DAWN_ROOT=<dir>` to use a local Dawn install instead.
- **cglm** (math, header-only) is fetched at configure time from its pinned release (version and SHA-256 in `cmake/cglm.cmake`) and included as a system header. **cgltf** (glTF 2.0 loader) is vendored in `third_party/cgltf/` and **stb_image_write** / **stb_image** (PNG encoding and texture/image reading) are vendored in `third_party/stb/` (each with `PINNED` and `LICENSE`).
- **SDL3** comes from an installed package when CMake can find one (`brew install sdl3` on macOS); otherwise the pinned SDL3 source release in `cmake/sdl3.cmake` is fetched and linked statically (always the case with `-DTATTIE_SDL3_FETCH=ON`).

## Quick Start

```sh
# Configure and build (Debug, with ASan + UBSan)
cmake --preset debug
cmake --build --preset debug

# Run the CLI
./build/debug/tattie --help
./build/debug/tattie --version --json

# GPU: headless device info (no window), then the native triangle window
./build/debug/tattie gpu-info --json
./build/debug/tattie triangle              # Esc or close to quit
./build/debug/tattie triangle --frames 120 --json

# Headless screenshot of a scene or world (no window)
./build/debug/tattie shot scenes/toon_demo.jsonc
./build/debug/tattie shot scenes/toon_demo.jsonc --style styles/cosy.style.jsonc -o build/shots/toon-cosy.png

# Generate a procedural island world (seed 42) and shoot from the aerial camera
./build/debug/tattie world gen --seed 42
./build/debug/tattie shot worlds/island.world.jsonc --cam aerial
./build/debug/tattie shot worlds/island.world.jsonc --style styles/street.style.jsonc -o build/shots/island-street.png

# Live viewer: reloads when the scene or style file changes; drive it from another terminal
./build/debug/tattie view scenes/toon_demo.jsonc
./build/debug/tattie ctl status
./build/debug/tattie ctl style styles/cosy.style.jsonc
./build/debug/tattie ctl screenshot          # build/shots/toon_demo-view.png
./build/debug/tattie ctl quit

# Web build: the scene viewer in the browser (Chrome, Edge, Safari 26+)
./build/debug/tattie build --web           # finds emsdk, configures and builds build/web/
./build/debug/tattie serve                 # http://127.0.0.1:8080/ until Ctrl-C (--port <n>, --dir <path>)

# Or by hand, with emsdk_env sourced
emcmake cmake --preset web
cmake --build --preset web
```

The web page (`build/web/tattie.html` + `.js` + `.wasm`) has no command line: it runs the viewer on `scenes/demo.jsonc` unless the URL picks something else with `?scene=`, `&style=` and `&cam=`, for example `tattie.html?scene=worlds/island.world.jsonc&cam=orbit&style=styles/street.style.jsonc` (`scenes/`, `styles/`, `assets/`, and `worlds/` are embedded into the build with `--embed-file`, so rebuild after editing them; no reload or `ctl` on the web) in a full-window canvas sized for `devicePixelRatio`, and shows a message instead if `navigator.gpu` is missing. Its HTML shell is `web/shell.html`. WebGPU needs a secure context, so open it over `http://127.0.0.1` or `localhost` (which `tattie serve` uses), not `file://`.

## Scenes

Scenes are JSONC files (comments and trailing commas allowed). Each entity is an object whose keys are component names; `name` is required and must be unique within the scene.

```jsonc
{
  "version": 1,
  "entities": [
    {
      "name": "spinner",
      "transform": { "position": [0, 1, 0], "rotation": [0, 45, 0], "scale": [1, 1, 1] },
      "velocity": { "linear": [0, 0, 0], "angular": [0, 90, 0] },
      "shape": { "kind": "cube", "color": [0.95, 0.45, 0.35] },
    },
    {
      "name": "camera",
      "transform": { "position": [0, 3, 8], "rotation": [-15, 0, 0] },
      "camera": { "fov": 50 },
    },
  ],
}
```

- `style` (optional top-level key): path to a `.style.jsonc` file (relative to the scene file) defining palette, 1D toon lighting ramp, rim light, outlines, and shadows (`styles/street.style.jsonc`, `styles/cosy.style.jsonc`).
- `transform`: `position` and `scale` are `[x, y, z]`; `rotation` is Euler XYZ degrees `[x, y, z]` or a quaternion `[x, y, z, w]`. Missing fields default to identity.
- `velocity`: `linear` in units per second, `angular` in degrees per second.
- `shape`: `kind` is `"cube"` (default), `"sphere"` or `"plane"` (unit size, centred; the plane lies in XZ facing +Y); `color` is sRGB `[r, g, b]` in 0..1 (default `[0.8, 0.8, 0.8]`).
- `mesh`: loads a glTF 2.0 `.gltf`/`.glb` model (e.g. `assets/mascot.glb`) with `path`, optional `color` tint `[r, g, b]` or `palette_color` name, plus `cast_shadow`, `receive_shadow`, and `outline` booleans (default `true`).
- `camera`: looks down the entity's local -Z with +Y up; `fov` is the vertical field of view in degrees (1 to 179, default 60), `near`/`far` default to 0.1 and 1000.
- `orbit_camera`: deterministic orbit rig (`target` or `target_entity`, `yaw`, `pitch`, `distance`, clamp limits, and `yaw_speed` turntable animation) updated by the `camera_rig` system.
- `follow_camera`: deterministic follow rig (`target_entity`, `offset`, `look_offset`, `damping`) updated by the `camera_rig` system.

```sh
./build/debug/tattie check                       # validate every *.jsonc, *.style.jsonc, *.gltf and *.glb
./build/debug/tattie check scenes/toon_demo.jsonc
./build/debug/tattie inspect styles/street.style.jsonc --json
./build/debug/tattie inspect scenes/demo.jsonc --entity spinner
```

## Screenshots

`tattie shot` renders one frame of a scene without a window: it creates a headless WebGPU device, loads the scene (scene errors are reported like `check`), optionally steps it `--frames` ticks exactly like `tattie run`, renders offscreen into an `rgba8unorm-srgb` texture, reads it back and writes a PNG.

```sh
./build/debug/tattie shot scenes/demo.jsonc                         # build/shots/demo.png, 960x540, first camera
./build/debug/tattie shot scenes/demo.jsonc --cam camera --frames 60 --size 640x640 --json
./build/debug/tattie shot scenes/demo.jsonc -o build/shots/custom.png --seed 7
```

- `--cam <name>` picks a camera entity (default: the first entity with a `camera` component in file order; unknown names list the cameras in the hint). `--style <path>` overrides the scene's `"style"` file. The default output is `build/shots/<scene>.png`, or `build/shots/<scene>-<cam>.png` with `--cam`; directories are created as needed.
- `--json` prints `{"ok":true,"command":"shot","scene":...,"camera":...,"frames":...,"seed":...,"hz":...,"width":...,"height":...,"objects":...,"output":...,"adapter":...,"backend":...}`; GPU failures exit 1 with the WebGPU error message.
- The renderer (`src/render_scene.c` + `src/render_toon.c`) supports both the Phase 1 preview path (for scenes with no style/mesh) and the Phase 2 WebGPU toon renderer: glTF 2.0 meshes and RGBA8 textures, depth buffer, 1D ramp texture (`nearest` or `linear`), Fresnel rim light, inverted-hull outlines, projected blob shadows, and a PCF directional shadow map. `shot`, `view` and `ctl screenshot` all share it.
- Identical inputs give byte-identical PNGs on the same machine (debug and release); other GPUs may differ slightly, which is why `test --visual` compares with a perceptual tolerance.

## Live viewer

`tattie view <scene>` opens a window (raised to the front) and runs the scene in real time: the fixed-step simulation advances from wall-clock time, and the title shows the scene, camera, frame and frames per second (the web page also shows fps and frame time in the top-left corner). It is built on the same per-frame callback as everything else (`tt_app_frame`), so the web build runs it unchanged under `emscripten_set_main_loop_arg`.

```sh
./build/debug/tattie view scenes/demo.jsonc                    # Esc or close to quit
./build/debug/tattie view scenes/demo.jsonc --cam camera --size 1280x720 --seed 7
./build/debug/tattie view scenes/demo.jsonc --frames 120 --json --no-ctl   # smoke test
```

- Reload: every 250 ms the viewer checks the scene file and active style file for changes and reloads automatically. A successful scene reload restarts the simulation at frame 0 with the same seed (style-only reloads swap the style live without resetting the simulation). An edit with errors prints the diagnostics as `file:line:col: error:` on stderr, adds `ERROR: n errors` to the window title and keeps showing the last good scene/style; fixing the file recovers automatically.
- Controls: left drag orbits (driving an active `orbit_camera` or free orbit), right drag (or Shift + left drag) pans, wheel and `+`/`-` zoom, arrow keys orbit, C cycles scene cameras, R returns to the scene camera, Space pauses, `.` steps one tick, F5 reloads, Esc quits.
- `--frames <n>` quits after n rendered frames; `--json` prints `{"ok":true,"command":"view","scene":...,"camera":...,"rendered_frames":...,"sim_frame":...,"reloads":...,"reload_failures":...,"scene_ok":...}` on exit. A scene with errors at startup, or an unknown `--cam`, exits 1 with diagnostics like `shot`.

### Controlling the viewer: `tattie ctl`

The viewer listens on a Unix domain socket, `build/view.sock` in the project root (`--socket <path>` on both sides to override, `--no-ctl` to disable). It accepts and reads without blocking from its frame callback, with no threads. A second viewer in the same project fails with a clear error; a socket left behind by a crashed viewer is detected (nothing accepts on it) and replaced. `ctl` with no viewer running exits 1.

```sh
./build/debug/tattie ctl status                     # scene, frame, fps, paused, camera, last reload + diagnostics
./build/debug/tattie ctl screenshot -o build/shots/a.png   # what the window shows, at its pixel size
./build/debug/tattie ctl camera --pos 6,5,6 --look-at 0,0.5,0
./build/debug/tattie ctl camera camera              # back to a camera entity (or --reset)
./build/debug/tattie ctl style styles/cosy.style.jsonc   # switch style live (or --clear)
./build/debug/tattie ctl spawn '{"name":"tower","transform":{"position":[-2,1.5,-2],"scale":[1,3,1]},"shape":{"kind":"cube"}}'
./build/debug/tattie ctl pause && ./build/debug/tattie ctl step 30 && ./build/debug/tattie ctl resume
./build/debug/tattie ctl reload
./build/debug/tattie ctl quit
```

- Protocol: one JSON object per line each way. Requests look like `{"cmd":"status"}`, `{"cmd":"screenshot","output":"/abs/out.png"}`, `{"cmd":"camera","entity":"camera"}`, `{"cmd":"camera","position":[6,5,6],"look_at":[0,0.5,0]}`, `{"cmd":"camera","reset":true}`, `{"cmd":"spawn","json":"<entity JSONC text>"}`, `{"cmd":"step","count":30}`, `{"cmd":"pause"}`, `{"cmd":"resume"}`, `{"cmd":"reload"}`, `{"cmd":"quit"}`. Unknown commands and keys are errors. Responses are `{"ok":true,"command":"<cmd>",...}` or `{"ok":false,"command":...,"error":"...","diagnostics":[...]}`.
- `--json` prints the viewer's response line as is; text mode pretty-prints it, and failures print diagnostics as `file:line:col` on stderr. Exit codes: 0 ok, 1 failure (no viewer, or the viewer rejected the command), 2 usage error.
- `spawn` validates the entity exactly like a scene entity (unknown components, field types, ranges, duplicate names); positions are relative to the JSON you passed, e.g. `<spawn>:1:33: error: unknown kind 'cub'`. `spawn -` reads the entity from stdin.
- `screenshot` renders the current view offscreen through the same renderer at the window's pixel size and writes a PNG (default `build/shots/<scene>-view.png`, overwritten each time); `-o` paths are resolved against the caller's directory.

## Running and testing simulations

`tattie run` loads a scene, steps it headless for an exact number of fixed ticks (default seed 1, 60 Hz) and prints every live entity plus a 64-bit hash of the world state (entities in slot order, their components as serialized through the schema, the frame counter and the RNG state). The same scene, seed, tick rate and frame count give byte-identical output in debug and release builds and on every CPU: simulation trig goes through `src/detmath.c` instead of the platform libm.

```sh
./build/debug/tattie run scenes/demo.jsonc --frames 60
./build/debug/tattie run scenes/demo.jsonc --frames 600 --seed 42 --hz 120 --json
```

`tattie test` runs deterministic simulation tests from `*.test.jsonc` files (default: everything under `tests/`, recursively, in sorted order). Each case loads the scene into a fresh world, steps `frames` ticks and checks its expectations:

```jsonc
{
  "version": 1,
  "scene": "../scenes/demo.jsonc", // relative to this file
  "seed": 1,                       // optional defaults for every case: seed, hz, frames, tolerance
  "cases": [
    {
      "name": "one second at 60 Hz",
      "frames": 60,
      "expect": [
        { "entity": "spinner", "transform.rotation": [0, 135, 0] },
        { "entity": "drifter", "transform.position": [-2.5, 0.5, 2], "tolerance": 1e-3 },
        { "entity": "ghost", "alive": false },
        { "entity_count": 6 },
        { "hash": "31bbbb15ba710b95" },
      ],
    },
  ],
}
```

- `"<component>.<field>"` checks one field, written exactly as in a scene file (rotation as Euler XYZ degrees or a quaternion, angular velocity in degrees per second). Numbers pass within `tolerance` (default `1e-4`, in the field's units); rotations compare by the angle between them, so `[0, 225, 0]` matches `[0, -135, 0]`.
- `"alive"` checks whether a live entity has that name; `"entity_count"` counts live entities; `"hash"` must match `tattie run ... --json` exactly.
- Failures report `file:line:col` of the failing key with expected and actual values. Exit code 0 when every case passes, 1 on any failure, 2 on usage errors.
- `tattie check` validates test files too (including that the referenced scene loads cleanly). `run --input <replay>` is not available yet.

```sh
./build/debug/tattie test
./build/debug/tattie test tests/demo.test.jsonc --json
```

### Visual tests

A `shot` expectation renders the case's world (after its `seed`/`hz`/`frames`) headless and compares it with a golden PNG:

```jsonc
{ "shot": "golden/demo-start.png", "camera": "camera", "size": [480, 270], "threshold": 0.03, "max_diff_ratio": 0.001 }
```

| Key | Default | Meaning |
| --- | --- | --- |
| `shot` | required | Golden PNG, relative to the test file (goldens live in `tests/golden/`). |
| `camera` | first camera in the scene | Camera entity to shoot from; `check` verifies it exists. |
| `size` | `[480, 270]` | `[width, height]` in pixels, 1 to 4096 each. |
| `threshold` | `0.03` | Per-pixel perceptual colour distance (YIQ, as in pixelmatch; 0 identical, 1 black vs white; 0.03 is about 8/255 of brightness) above which a pixel counts as changed. |
| `max_diff_ratio` | `0.001` | Fraction of changed pixels allowed before the shot fails. |

- Plain `tattie test` (what the Stop hook runs) never touches the GPU: shots are reported as skipped (`SKIP` for visual-only cases, a `(n shots skipped)` note otherwise, and a count in the summary and JSON). Skipped is not a failure. Shot cameras are still checked against the simulated world.
- `tattie test --visual` renders every shot on a headless WebGPU device (no window) and compares. Changed pixels that are only a 1-pixel edge shift (the same colour exists within one pixel in the other image, in both directions) are excused, so rasterization differences between GPUs and drivers do not fail tests. A missing golden, an unreadable golden or a size mismatch is a failure.
- On failure the new render and a diff image are written to `build/test-diffs/<test-file-stem>/<case>-actual.png` and `<case>-diff.png` (golden dimmed to grey, changed pixels red, excused edge pixels yellow; cases with several shots add `-1`, `-2`, ...). The failure points at the `shot` key as `file:line:col` and its hint names both images.
- `tattie test --visual --update [path...]` writes goldens that are missing, unreadable, a different size or failing; goldens that already pass are left byte-for-byte alone. It prints `wrote <golden>` for each. `--update` without `--visual` is a usage error (exit 2). PNG output is deterministic, so re-recording on the same machine gives identical files.
- JSON adds `"visual"`, `"update"`, `"skipped"` and `"shots": {"total","passed","failed","skipped","written"}` at the top level, and per case `"skipped"` plus a `"shots"` array: `golden`, `camera`, `width`, `height`, `threshold`, `max_diff_ratio`, `status` (`skipped`, `passed`, `failed`, `written`), `pixels`, `diff_pixels`, `edge_pixels`, `diff_ratio`, `max_delta` (largest non-excused per-pixel distance, same scale as `threshold`) and the `actual`/`diff` image paths (null unless written).

```sh
./build/debug/tattie test --visual
./build/debug/tattie test --visual --update tests/cameras.test.jsonc
```

## Claude Code integration

```sh
./build/debug/tattie agent install   # writes .claude/skills/tattie/SKILL.md, merges hooks into .claude/settings.json
```

The skill teaches the CLI and file formats; it is embedded in the binary, so rerun `agent install` after upgrading (`--force` replaces a locally edited skill). The hooks run `build/debug/tattie agent hook <event>`: PostToolUse checks edited `.jsonc` files, Stop runs the debug build plus `tattie test` and sends failures back to Claude, SessionStart prints the current phase, test status and latest screenshot (`build/shots/`).

To change the skill, edit its template `src/agent/SKILL.md.in` (`@VERSION@` and `@HASH@` are filled in by the binary), rebuild, then run `tattie agent install`.

## Layout

```text
tattie/
├── CMakeLists.txt      # Cross-platform native + Emscripten build
├── CMakePresets.json   # debug / release / web presets
├── AGENTS.md           # Agent guide and engine invariants (Claude, Gemini, others)
├── CLAUDE.md           # Imports AGENTS.md for Claude Code
├── cmake/
│   ├── dawn.cmake      # Pinned prebuilt Dawn / emdawnwebgpu download (version + SHA-256)
│   ├── sdl3.cmake      # SDL3: installed package, else pinned static source build
│   ├── cglm.cmake      # Pinned header-only cglm download (version + SHA-256)
│   └── embed_skill.cmake # Turns the skill template into a C string table at build time
├── docs/
│   └── plan.md         # Full architecture & phase roadmap
├── web/
│   └── shell.html      # Emscripten HTML shell: full-window #canvas, no-WebGPU message
├── third_party/
│   ├── cgltf/          # Vendored cgltf.h (pinned release, LICENSE)
│   └── stb/            # Vendored stb_image.h + stb_image_write.h (pinned commit, LICENSE)
├── assets/
│   └── mascot.glb      # Sample textured glTF 2.0 mascot model (generated by tools/gen_mascot.py)
├── styles/
│   ├── street.style.jsonc # Jet Set Radio inspired hard-band toon style preset
│   └── cosy.style.jsonc   # Animal Crossing inspired soft warm toon style preset
├── scenes/
│   ├── demo.jsonc      # Phase 1 example scene
│   └── toon_demo.jsonc # Phase 2 glTF toon showcase scene (orbit + follow cameras)
├── tests/
│   ├── *.test.jsonc    # Deterministic simulation and screenshot tests (`tattie test`)
│   ├── golden/         # Golden PNGs for `tattie test --visual`
│   ├── scenes/         # Scenes used only by tests
│   └── styles/         # Style files used only by tests
└── src/
    ├── main.c          # Entrypoint (web: runs `view scenes/demo.jsonc`, no CLI args)
    ├── cli.h / cli.c   # `tattie` CLI dispatch, help and version
    ├── cmd_*.c         # One file per subcommand (build, check, inspect, run, test, serve, ...)
    ├── agent/SKILL.md.in # Source of the Claude Code skill written by `tattie agent install`
    ├── scene.h / .c    # JSONC scene loader and validator
    ├── style.h / .c    # JSONC style file loader, palette resolver and validator
    ├── mesh.h / .c     # glTF 2.0 mesh and RGBA8 texture loader (cgltf + stb_image)
    ├── schema.h / .c   # Component field reflection (load, validate, dump)
    ├── detmath.h / .c  # Bit-reproducible sin/cos for simulation code
    ├── gpu.h / .c      # WebGPU instance/adapter/device init (async state machine, no SDL)
    ├── gpu_surface.h / .c     # Surface configure/acquire/present (no SDL)
    ├── gpu_surface_sdl.h / .c # SDL3 window -> WGPUSurface (Metal layer, HWND, canvas)
    ├── render_triangle.h / .c # Embedded WGSL triangle pipeline
    ├── render_scene.h / .c    # Scene renderer dispatch and Phase 1 preview path
    ├── render_toon.h / .c     # WebGPU 3D toon renderer (ramp, rim, outlines, blob + shadow map)
    ├── offscreen.h / .c       # Headless render to a texture and readback (shot, visual tests)
    ├── png.h / .c             # Deterministic PNG encoding (stb_image_write) and reading (stb_image)
    ├── image_diff.h / .c      # Perceptual image diff with edge-shift tolerance (visual tests)
    ├── app.h / .c      # Interactive per-frame callback (tt_app_frame) with ready/event/update/render hooks
    ├── viewer.h / .c   # `tattie view`: reload on change, orbit camera, screenshots
    ├── viewer_ctl.c    # Viewer side of the `ctl` socket protocol
    ├── ipc.h / .c      # Non-blocking AF_UNIX socket helper (POSIX, Windows afunix.h)
    ├── file_stamp.h / .c # Size + modification time of a file, for reload polling
    ├── app_driver_native.c / app_driver_web.c # The only frame loop: native loop or emscripten_set_main_loop_arg
    ├── test_file.h / .c # *.test.jsonc parser and validator
    └── ...             # ECS, JSONC parser, diagnostics, filesystem helpers
```
