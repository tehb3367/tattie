---
name: tattie
description: Drive the Tattie C11/WebGPU game engine through its tattie CLI. Use when editing scene or test .jsonc files, building the engine, validating or inspecting scenes, rendering scene screenshots, running headless simulations or tests, or when a tattie hook reports errors.
metadata:
  generator: tattie agent install
  tattie-version: 0.1.0
  content-hash: fnv1a64:e0e075684977e453
---

# Tattie engine CLI

Run everything from the repo root through the debug binary: `./build/debug/tattie` (`build\debug\tattie.exe` on Windows). If it does not exist yet: `cmake --preset debug && cmake --build --preset debug`.

- Every command accepts `--json`; prefer it when you need to read results programmatically.
- Exit codes: `0` success, `1` failure (build, validation or test errors), `2` usage error (bad command, flag or argument).
- Errors print as `file:line:col: error: message`, usually followed by `  hint: ...`. Apply the hint; it names the exact fix.
- Output is deterministic: the same inputs give byte-identical output.

## Commands

| Command | Use it when |
| --- | --- |
| `tattie build [--release \| --web]` | You changed C, CMake or shader code. Configures and builds the `debug` preset by default; compiler errors come back as `file:line:col`. `--web` builds `build/web/tattie.html` with Emscripten, found via `emcmake` on `PATH`, `$EMSDK` or `~/emsdk`. |
| `tattie check [path...]` | You edited any `.jsonc`, `.style.jsonc`, `.world.jsonc`, `.overrides.jsonc`, `.gltf` or `.glb`. Validates scenes, style files, world files (plus referenced styles, override files, and glTF meshes), test files, and glTF 2.0 meshes; directories are searched recursively (skipping `build/` and dot-directories); default `.`. |
| `tattie inspect <scene \| world \| style> [--entity <name>]` | You need the resolved values: defaults filled in, rotations shown as a quaternion plus Euler degrees, generated world entities (`aerial`, `orbit`, `terrain`, `water`, `trees_0`, ...), or parsed style fields for a `.style.jsonc` file. |
| `tattie run <scene \| world> --frames <n> [--seed <u64>] [--hz <ticks/sec>]` | You need the state after `n` fixed ticks (default 60 Hz). Headless and deterministic: prints the simulated time, a 16-hex-digit world `hash` and every live entity. `--input` replays are not available yet. |
| `tattie shot <scene \| world> [--cam <name>] [--style <path>] [-o <out.png>] [--size <W>x<H>] [--frames <n>] [--seed <u64>] [--hz <n>]` | You changed how a scene or world looks (terrain, water, scatter, overrides, meshes, shapes, styles, colours, transforms, cameras) or rendering code and need to see it. Renders one frame headless (no window) to a PNG, then Read the PNG. Defaults: the first entity with a `camera` in file order (`aerial` for `.world.jsonc`), 960x540, `build/shots/<scene>.png` (`build/shots/<scene>-<cam>.png` with `--cam`). `--style` overrides the scene/world `"style"` file. `--frames` steps the simulation first, exactly like `run`. Same inputs give byte-identical PNGs on the same machine. `--json` prints the camera, style, size, object count (`objects`), `output` path and GPU adapter. |
| `tattie test [path...] [--visual [--update]] [--style <path>]` | You changed behaviour or a scene that tests use. Runs the deterministic simulation tests: every `*.test.jsonc` under `tests/` by default. Prints PASS/FAIL per case with expected vs actual. Screenshot (`shot`) expectations are skipped (`SKIP`, counted, not a failure) unless you pass `--visual`, which also renders them headless and compares them with golden PNGs. `--update` (only with `--visual`) records missing or differing goldens. `--style` overrides the style for visual shots. |
| `tattie gpu-info` | You need to know which GPU, backend and limits WebGPU sees. Creates a headless device (no window); fails with a clear error if no adapter is available. |
| `tattie triangle [--frames <n>]` | You changed GPU, surface or window code and need a native smoke test. Opens a window, draws the triangle, quits on Esc/close or after `n` presented frames; `--json` prints the adapter, surface format and pixel size, and frame count. Always pass `--frames` when running it yourself. |
| `tattie serve [--port <n>] [--dir <path>]` | You need to look at the web build in a browser. Serves `build/web` on `http://127.0.0.1:<n>/` (default 8080, `0` picks a free port; `--json` prints the URL) and blocks until Ctrl-C, so run it in the background and stop it when done. The page runs the viewer on `scenes/demo.jsonc`, or on what the URL names with `?scene=<path>&style=<path>&cam=<name>` (for example `tattie.html?scene=worlds/island.world.jsonc`), with `scenes/`, `worlds/`, `styles/`, and `assets/` bundled into the build at link time (rebuild with `--web` after editing them; no reload or `ctl` on the web). |
| `tattie view <scene> [--cam <name>] [--style <path>] [--size <W>x<H>] [--frames <n>] [--seed <u64>] [--hz <n>] [--socket <path> \| --no-ctl]` | A person wants to watch a scene live. Opens a window, runs the simulation in real time and reloads whenever the scene file or active style file changes; if the edit has errors it prints them as `file:line:col` on stderr, shows `ERROR` in the window title and keeps the last good scene/style until fixed. Mouse drag/wheel and arrow/`+`/`-` orbit (`C` cycles cameras). It blocks until closed, so the user normally runs it in their own terminal; if you start it yourself, run it in the background (or pass `--frames <n>` to auto-quit) and close it with `tattie ctl quit`. Listens on `build/view.sock` for `ctl`; a second viewer in the same project fails with a clear error. |
| `tattie ctl <command> [--socket <path>]` | A viewer is open and you need to see or drive it. Commands: `status` (scene, style, frame, fps, paused, camera, last reload result with diagnostics), `screenshot [-o <out.png>]` (renders exactly what the window shows, at its pixel size, through the same renderer; default `build/shots/<scene>-view.png`; Read the PNG it reports), `camera <entity>` / `camera --pos x,y,z --look-at x,y,z` / `camera --reset`, `style [<path> \| --clear]` (switches or clears the active style live), `spawn '<entity json>'` (or `spawn -` for stdin; validated like a scene entity, errors as `<spawn>:line:col`; lost on the next reload, so put permanent entities in the file), `reload`, `pause`, `resume`, `step [n]` (pauses, then advances n ticks), `quit`. Exit 1 with "no viewer is running" when nothing listens. |
| `tattie world gen [--seed <u64>] [-o <out.world.jsonc>] [--name <name>] [--style <path>] [--size <f>] [--resolution <n>] [--height <f>] [--overrides-file <path>] [--reset-overrides]` | Generate or regenerate a procedural island world (`.world.jsonc`, default `worlds/island.world.jsonc`, seed `42`) with layered-noise terrain, toon water plane, tree/rock/flower scatter rules, and `aerial` + `orbit` cameras. Regenerating an existing world file keeps its seed, terrain, water, scatter rules, cameras, `overrides` block and `overrides_file`, changing only the options you pass; `--reset-overrides` drops the overrides. |
| `tattie agent install [--force]` | Rewrites this skill and the tattie hooks in `.claude/settings.json` to match the binary. |

## Loop

1. Edit a `.jsonc` file. A PostToolUse hook runs `tattie check` on it; if it reports errors, fix them before doing anything else.
2. `tattie inspect <scene>` to confirm the values you meant.
3. `tattie run` / `tattie test` to confirm behaviour over time.
4. `tattie shot <scene>` and Read the PNG it reports to check the scene looks right (shapes where you expect, sensible colours, camera framing). Use `--frames <n>` to see a later moment and `--cam <name>` for another camera.
   - If the user has a viewer open (`tattie ctl status` exits 0), they are watching the file you edit: after each edit run `tattie ctl status` to confirm the reload succeeded (`reload.ok`), then `tattie ctl screenshot` and Read the PNG to see what they see. Don't start a second viewer; use `ctl camera` to look from another angle instead.
5. After C/CMake changes, `tattie build`, then `tattie test`. After touching shaders, rendering code or a scene that visual tests use, also run `tattie test --visual` (the Stop hook does not), shoot and look.
6. When you finish, a Stop hook runs the debug build and `tattie test`. If it blocks with errors, fix them and finish again; never leave the build red.

## Scene files (`.jsonc`)

JSONC: `//` and `/* */` comments and trailing commas are allowed; keys must be double-quoted; duplicate keys are errors. Unknown top-level keys, components and fields are errors (the hint suggests the closest name).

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

- `version` (required): must be `1`. `style` (optional): path to a `.style.jsonc` file (relative to the scene file) that enables the Phase 2 toon renderer. `entities` (optional): array of objects.
- Each entity's keys are component names. An omitted component is absent; an omitted field takes its default.
- `name` (required): string, 1 to 63 bytes, unique within the scene. Entities are referred to by name (`inspect --entity`, cameras).
- `transform`:
  - `position` `[x, y, z]`, default `[0, 0, 0]`.
  - `rotation`: either `[x, y, z]` Euler degrees, applied about the fixed X axis, then Y, then Z; or a quaternion `[x, y, z, w]` (normalised on load; zero length is an error). Default identity.
  - `scale` `[x, y, z]`, default `[1, 1, 1]`.
- `velocity` (integrated by the `movement` system every fixed tick):
  - `linear` `[x, y, z]` in units per second, default zeros.
  - `angular` `[x, y, z]` in degrees per second, default zeros. It is a rotation-rate vector: its direction is the world-space axis and its length the speed.
- `shape` (drawn by `shot` and `view`; needs a `transform` to be placed, otherwise it sits at the origin):
  - `kind`: `"cube"` (default; 1 unit wide, centred), `"sphere"` (diameter 1, centred) or `"plane"` (1x1 in X and Z at y = 0, facing +Y; size it with `scale` x and z). Other strings are errors with a did-you-mean hint.
  - `color` `[r, g, b]`, each 0 to 1, sRGB like a colour picker (`[1, 1, 1]` white), default `[0.8, 0.8, 0.8]`.
- `mesh` (glTF 2.0 `.gltf`/`.glb` model, e.g. `assets/mascot.glb`; triggers the toon renderer):
  - `path` (required): path to a `.gltf` or `.glb` file (relative to the scene file or repo root).
  - `color` `[r, g, b]` tint (0..1 sRGB, default `[1, 1, 1]`); `palette_color`: optional palette color name from the active style.
  - `cast_shadow`, `receive_shadow`, `outline`: booleans, all default `true`.
- `camera` (a viewpoint for `shot` and `view`; it looks down the entity's local -Z axis with +Y up, so with no rotation it faces -Z. `rotation: [-15, 0, 0]` tilts it 15 degrees down, `[0, 90, 0]` turns it to face -X):
  - `fov`: vertical field of view in degrees, 1 to 179, default 60.
  - `near`, `far`: clip distances, defaults 0.1 and 1000; `far` must be greater than `near`.
- `orbit_camera` (drives an entity's `transform` deterministically via `camera_rig`):
  - `target` `[x, y, z]` (default `[0, 0, 0]`) or `target_entity` (optional entity name to track).
  - `yaw` (deg, default 0), `pitch` (deg, default 20, positive = elevated looking down), `distance` (default 5), `min_distance` (0.5), `max_distance` (100), `min_pitch` (-85), `max_pitch` (85), `yaw_speed` (deg/s turntable rotation, default 0).
- `follow_camera` (follows an entity deterministically via `camera_rig`):
  - `target_entity` (required entity name), `offset` `[x, y, z]` (default `[0, 3, 6]`), `look_offset` `[x, y, z]` (default `[0, 1, 0]`), `damping` (default 8; 0 = instant snap).
- Scenes without `"style"` or `mesh` use the Phase 1 preview look; scenes with `"style"` or `mesh` (or `--style <path>`) render with the Phase 2 toon renderer (1D ramp texture, Fresnel rim light, inverted-hull outlines, blob shadows, and PCF directional shadow map). See `scenes/toon_demo.jsonc`.
- Numbers must fit a 32-bit float. Scenes use +Y as up.

## Style files (`*.style.jsonc`, under `styles/`)

Style files control the toon renderer look without editing scene geometry. Two presets ship in `styles/`: `styles/street.style.jsonc` (3 hard `nearest` shading bands, thick ink outlines, saturated palette, lime rim, combined blob+map shadows) and `styles/cosy.style.jsonc` (5-stop `linear` warm gradient, thin cocoa outlines, warm pastel palette, gentle rim, soft blob shadows).

- `version` (required): `1`; `name`: style label.
- `palette`: object mapping color names to `[r, g, b]` (0..1 sRGB). Color fields (`background`, `light.*`, `ramp.stops[]`, `rim.color`, `outline.color`) accept `[r, g, b]` or any defined palette name.
- `background`: sky clear color.
- `light`: `direction` `[x, y, z]` (toward the light, normalized on load), `color`, `ambient`, `shadow_tint`.
- `ramp`: `filter` (`"nearest"` or `"linear"`), `stops` (2 to 16 RGB/RGBA/palette colors from shadow to highlight).
- `rim`: `color`, `power` (0.1..64), `strength` (0..4).
- `outline`: `enabled` (bool), `width` (0..1), `color`.
- `shadow`: `mode` (`"none"`, `"blob"`, `"map"`, `"both"`), `blob_strength`, `blob_softness`, `blob_radius_scale`, `map_resolution` (64..4096), `map_bias`, `map_strength`.

## World files (`*.world.jsonc` & `*.overrides.jsonc`, under `worlds/`)

World files describe a deterministic procedural island that works everywhere a scene works (`tattie shot`, `tattie view`, `tattie run`, `tattie inspect`, `tattie check`, `tattie test`). Generate one with `tattie world gen --seed 42` (see `worlds/island.world.jsonc`).

- `version` (required): `1`; `name`: label; `seed` (required): unsigned 64-bit integer driving terrain noise and per-rule scatter RNG streams; `style` (optional): path to a `.style.jsonc` file (default `../styles/cosy.style.jsonc`).
- `terrain`: `size` (8..512), `resolution` (8..256), `height_scale`, `sea_level`, `sea_floor`, `octaves` (1..10), `frequency`, `lacunarity`, `persistence`, `island_radius`, `island_falloff`, `beach_height`, `cliff_slope`, and biome colors `sand_color`, `grass_color`, `rock_color`, `peak_color`.
- `water`: `enabled` (bool), `level`, `size`, `color`, `foam_color`, `foam_width` (renders a toon ocean plane with shallow-water tint and shoreline foam hugging the island coast).
- `scatter`: array of up to 16 deterministic prop rules, each with unique `name` (entity IDs are `<name>_<candidate>`, such as `trees_3` or `trees_17`; numbers have gaps and stay stable when height tweaks, removals or rule tuning alter which candidates get placed, but a new seed or renaming or reordering rules reshuffles them, so use `tattie inspect` to find IDs), `kind` (`"tree"`, `"rock"`, `"flower"`, or `"mesh"` with `mesh` glTF path), `density`, `min_spacing`, `min_height`, `max_height`, `max_slope` (0..1), `scale_min`, `scale_max`, `color`, `trunk_color`, optional `palette_color`, `cast_shadow`, and `outline`.
- `cameras`: `aerial` (default camera for `tattie shot`) and `orbit` camera specs (`target`, `yaw`, `pitch`, `distance`, `fov`, optional `yaw_speed`).
- Override layer: either inline `"overrides": { ... }` or a separate file via `"overrides_file": "island.overrides.jsonc"` (validated by `tattie check` and hot-reloaded by `tattie view`; both survive `tattie world gen` regeneration):
  - `height_tweaks`: `[{ "x", "z", "radius", "delta", "falloff": "smooth" | "linear" | "flat" }]` applied before terrain normals and scatter placement.
  - `move_props`: `[{ "id": "trees_0", "position": [x, y, z], "snap_to_terrain": true, "yaw": 45, "scale": 1.5, "color": [r, g, b] }]`.
  - `remove_props`: `["rocks_0", ...]`.
  - `add_props`: `[{ "name", "kind": "tree" | "rock" | "flower" | "mesh", "mesh", "position": [x, y, z], "snap_to_terrain": true, "yaw", "scale", "color", "trunk_color", "cast_shadow", "outline" }]`.

## Test files (`*.test.jsonc`, under `tests/`)

```jsonc
{
  "version": 1,
  "scene": "../scenes/demo.jsonc",
  "frames": 60,
  "cases": [
    {
      "name": "spinner turns 90 degrees in one second",
      "expect": [
        { "entity": "spinner", "transform.rotation": [0, 135, 0] },
        { "entity": "drifter", "transform.position": [-2.5, 0.5, 2], "tolerance": 0.001 },
        { "entity_count": 4 },
      ],
    },
  ],
}
```

- `scene` is relative to the test file. `seed`, `hz`, `frames` and `tolerance` can be set at the top level as defaults or per case; every case needs a `name`, `frames` and a non-empty `expect`.
- Entity checks name an `entity` plus `"component.field": value` pairs (same units and forms as the scene file) and/or `"alive": true | false`. Numbers match within `tolerance` (a small default, printed in failures; it is in the field's units); rotations match within `tolerance` degrees of angle.
- World checks go in their own object: `"entity_count": n` or `"hash": "<16 hex digits>"` (copy it from `tattie run <scene> --frames <n> --json`; any change to the simulation changes it).
- Screenshot checks also go in their own object: `{ "shot": "golden/demo-start.png", "camera": "camera", "style": "../styles/street.style.jsonc", "size": [480, 270], "threshold": 0.03, "max_diff_ratio": 0.001 }`. Only `shot` is required; `style` is optional (can also be set at top level or per case) and overrides the scene's style. The case's `seed`/`hz`/`frames` run first, so the shot shows the state after those frames.

### Visual tests (`tattie test --visual`)

- `shot` is a golden PNG path relative to the test file; keep goldens in `tests/golden/`. Goldens are committed files: create or change them only on purpose.
- Comparison is perceptual and tolerant, not byte-exact: a pixel counts as changed when its colour differs by more than `threshold` (YIQ perceptual distance, 0 = identical, 1 = black vs white; 0.03 is about 8/255 of brightness) and it is not just a 1-pixel edge shift (those are excused). The shot fails when changed pixels exceed `max_diff_ratio` of the image (0.001 = 0.1%), or when the golden is missing or a different size.
- On failure it writes `build/test-diffs/<test-file-stem>/<case>-actual.png` (the new render) and `<case>-diff.png` (golden dimmed to grey, changed pixels red, excused edge pixels yellow) and prints both paths with `file:line:col` at the `shot` key. Read both images before deciding: the red areas show what moved or changed colour.
- New visual test or intended look change: `tattie test --visual --update [path...]` writes missing goldens and re-records failing ones (matching goldens are left untouched) and lists each `wrote <path>`. Read every written PNG to confirm it looks right, then `tattie test --visual` must pass. Never `--update` just to silence a failure you did not intend.
- `--json` adds `skipped`, a `shots` summary (`total`, `passed`, `failed`, `skipped`, `written`) and per case a `shots` array with `status`, `diff_pixels`, `diff_ratio`, `max_delta`, `edge_pixels`, and the `actual`/`diff` image paths.
- `tattie check` validates shot keys, sizes, ranges and that the camera exists, and warns when a golden does not exist yet.

## Hooks installed by `tattie agent install`

- PostToolUse (Edit|Write): `tattie agent hook post-tool-use` checks the edited `.jsonc` file; errors arrive as hook feedback.
- Stop: `tattie agent hook stop` runs `tattie build` and `tattie test` (without `--visual`, so screenshot checks are skipped there); failures block stopping, up to 3 times per turn, and stop early if a retry leaves the same errors.
- SessionStart: `tattie agent hook session-start` prints the current phase, test status and latest screenshot.
- The hooks run `build/debug/tattie`. If they report that it is missing, build it.
