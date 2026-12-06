# Game Engine Plan

Dec 3, 2026 · @Derry

## Vision

Tattie (working name) is a code-first 3D game engine written in C. Claude Code drives it from the terminal, and the same game ships to the browser and as a desktop download.

- **Code and text, no editor UI.** Scenes, worlds, characters and materials live in plain text files. A viewer window shows the result but never owns the data. Its one panel, the character builder, writes straight to text files.
- **Agent-first.** Every engine feature is reachable through a CLI with machine-readable output, so Claude Code can build, run, inspect, screenshot and test the game itself.
- **Fast character and world creation.** Recipe files, procedural generation and a character builder you and Claude use together, instead of hand modelling.
- **Learning is the point.** No deadline. The goal is to understand how engines work by building one, and to find a way of making games with agents that doesn't produce sloppy results.
- **Finish line for v1:** a small game playable in the browser and on desktop (see First game).
- This plan is not set in stone—we can deviate.

## Core tech decisions

The engine is written in C on WebGPU, so one codebase builds natively for desktop and to WASM for the browser.

| Area | Choice | Why |
| --- | --- | --- |
| Language | C (C11 or newer) | Nothing hidden. One binary is both the engine and its CLI |
| Graphics API | WebGPU through the `webgpu.h` C header | The same API on desktop and in the browser |
| Shaders | WGSL | WebGPU's own shader language, so shaders run on both targets unchanged |
| Native WebGPU | Dawn (prebuilt binaries) | Chrome's implementation, from the same codebase as the browser build. Using prebuilt binaries keeps C builds fast for the agent loop |
| Web build | Emscripten + emdawnwebgpu | Add `--use-port=emdawnwebgpu` at compile and link ([Dawn README](https://dawn.googlesource.com/dawn/+/HEAD/src/emdawnwebgpu/pkg/README.md)) |
| Build system | CMake | Dawn documents a CMake setup that targets web and native from one project |
| Window and input | SDL3 | Gamepads, text input and a full platform layer. Needs a small adapter for the WebGPU surface; kept decoupled from `WGPUDevice` init for headless mode |
| UI and text | Nuklear | Pure single-header C UI library with built-in font baking, used for the character builder panel and in-game HUD/speech bubbles |
| Math | cglm | Ready-made vectors, matrices and quaternions |
| Game objects | Entity component system | Built from scratch in Phase 1 |
| Text files | JSONC | JSON with comments and trailing commas, parsed with yyjson or your own parser |
| 3D models | cgltf | Single-file C library for glTF |
| Images | stb\_image, stb\_image\_write | Load textures, and write PNG screenshots for the agent |
| Audio | miniaudio | Single-file, cross-platform |
| Safety net | Warnings as errors; ASan and UBSan in debug builds | Catches memory mistakes early, yours or the agent's |

**Browser rules to design for from day one**

- WebGPU runs in Chrome and Edge, Firefox (Windows from 141, Apple Silicon Macs on macOS Tahoe from 145) and Safari 26 ([web.dev](https://web.dev/blog/webgpu-supported-major-browsers)).
- The browser owns the loop. Each frame runs as a callback, so there's no blocking `while (running)` loop.
- Files come from a virtual file system, so assets get bundled into the web build.
- Only the core of `webgpu.h` is stable. Dawn-specific extras can change, so stick to the core API.
- The web build must keep working from Phase 0 onward. Porting later is far more painful.

## The agent loop

Claude Code drives the engine through one CLI. A skill teaches it the commands, and hooks check its work automatically. It's the same pattern Rex and Herdr use.

&#91;embedded content: agent loop · 4 steps, one feedback path\]

A failed check, a wrong-looking screenshot or a failed build all go straight back to Claude, so it can only finish on a green build.

**The pattern to copy**

- **Rex:** the `rex` CLI opens terminal panes, types into them and reads their screens. Claude Code reports its state to Rex (idle, working, done, blocked, error), and `rex skill setup` installs a skill that teaches agents the CLI ([Rex skill](https://www.aitmpl.com/component/skills/productivity/rex-claude)).
- **Herdr:** `herdr integration install claude` connects Claude Code. Agents and scripts use its CLI or socket to prompt agents, wait on them and report state ([Herdr docs](https://herdr.dev/docs/agents/)).
- **Takeaway:** a CLI with stable, machine-readable output, a skill the tool installs itself, and hooks or a socket for live state.

**The `engine` CLI**

The real command will be `tattie`. This plan writes `engine` as a placeholder.

| Command | What it does | Output |
| --- | --- | --- |
| `engine build [--web]` | Compiles the native or web build | Errors as `file:line: message` |
| `engine serve [--port <n>]` | Serves the web build on `127.0.0.1` so a browser can open it | The URL, then a log line per request |
| `engine check [path]` | Validates scenes, worlds, characters and shaders | Each problem with file, line and a fix hint |
| `engine shot <scene> --cam <name> -o out.png` | Renders one frame without opening a window | A PNG that Claude reads |
| `engine inspect <scene> [--entity <id>]` | Lists entities and their components | JSON |
| `engine run <scene> --frames <n> --input <replay>` | Runs the game headless and repeatably | Final state as JSON, optional screenshots |
| `engine test [--visual]` | Runs deterministic simulation tests by default; `--visual` runs tolerant screenshot comparisons | Pass or fail per test, diff images for visual failures |
| `engine view <scene>` | Opens the viewer, which reloads when files change | A window |
| `engine ctl <command>` | Controls the open viewer over a local socket: camera, spawn, reload, screenshot | JSON |
| `engine world gen` / `engine char new` | Generators, added in Phases 3 and 4 | New text files |
| `engine agent install` | Writes the skill and hooks into the project's `.claude/` folder | Files written |

Rules for every command: `--json` output, a non-zero exit code on failure, errors that name the file and line, and the same result every run.

**Claude Code integration**

- **Skill** (`.claude/skills/engine/SKILL.md`): when to use each command, the text file formats, the build-check-screenshot loop (including running `engine test --visual` when touching shaders, rendering or scenes), and the art style rules. `engine agent install` writes it, like `rex skill setup`.
- **PostToolUse hook** on Edit and Write: runs `engine check` on the changed file. Exit code 2 sends the problems straight back to Claude ([hooks reference](https://code.claude.com/docs/en/hooks)).
- **Stop hook:** runs `engine build` and headless simulation tests (`engine test`, without `--visual`) so it stays fast and 100% deterministic across Mac and Windows. On failure it returns `decision: "block"` with the reason, so Claude keeps working instead of finishing on a broken build.
- **SessionStart hook:** prints the current phase, failing tests and the latest screenshot path as context.
- **Later:** hooks can also sit in the skill's frontmatter or ship as a plugin, if you ever package the engine for other people.

**Live view:** run `engine view` in a pane beside Claude Code (Rex, Herdr or a plain split). Claude edits text files, the viewer reloads, and you watch. `engine ctl` lets Claude move the camera or take screenshots in the open viewer.

## Art direction

Both references are toon styles, so build one toon renderer with a few settings and mix them. The target is a mashed-together style, tuned from screenshots in Phase 2.

|  | Street style (Jet Set Radio) | Cosy style (Animal Crossing, Tomodachi Life) |
| --- | --- | --- |
| Shading | 2 or 3 hard bands | Soft gradient with a gentle rim light |
| Outlines | Thick and black | None, or thin and coloured |
| Colour | Saturated, high contrast | Pastel, warm |
| Characters | Stylised, angular proportions | Big heads, short bodies, round shapes |
| Worlds | Urban, hard edges | Rounded trees, soft terrain, cosy props |

**A starting mix to try:** cosy shapes, proportions and palette, with the street style's shading bands and outlines as settings to dial in. Round, simple characters are still the easiest to build from recipes, and every setting lives in the style file, so Claude can render variations side by side for you to compare.

**What the renderer needs (Phase 2):**

- Toon lighting driven by a small ramp texture. The ramp alone decides banded or soft shading.
- Outlines, either by drawing an enlarged copy of the mesh's back faces in black or as an edge-detection pass after rendering
- Rim lighting
- Swappable face textures for expressions
- Simple shadows: blob shadows first, shadow maps later

**Keep the style in a text file.** The ramp, outline width and a fixed colour palette live in one style file, and every generator picks colours only from that palette. A shared palette is the cheapest guard against output that looks sloppy, and the agent can try variants and screenshot them.

## First game

A small, cosy third-person game on a generated island: walk around, meet a few villagers and collect things. It uses every engine part this plan cares about, without combat or complex AI.

- **Player:** third-person movement, a follow camera, jumping
- **World:** one island generated from a world file, with trees, rocks and flowers scattered over it
- **Characters:** 3 to 5 villagers built from recipe files, with idle and walk animations and a speech bubble when you get close
- **Goal:** find the items hidden around the island, with a simple counter on screen
- **Audio:** footsteps, an ambient loop and a pickup sound
- **Ships as:** a web page and a desktop download

**Done when** someone else can play it for five minutes in a browser without help.

**Out of scope for v1:** combat, saving, multiplayer, inventories, and physics beyond collision.

## Roadmap

Six phases, then an open-ended Later. There are no dates: a phase is finished when its done-when check passes.

&#91;embedded content: roadmap · 6 phases, each ending in a done-when check\]

The checklists for each phase follow.

### Phase 0: Skeleton

- [ ] CMake project that builds on the Mac and the Windows PC
- [x] Set up prebuilt Dawn binaries and SDL3, plus the small adapter that gives SDL3 a WebGPU surface
- [x] Decouple `WGPUDevice` initialization from SDL3 window creation so headless mode works cleanly
- [x] Window, clear colour, then a triangle natively
- [x] The same triangle in the browser through Emscripten
- [x] `engine` binary with a `build` subcommand
- [x] Warnings as errors, plus an ASan/UBSan debug build

**Done when** one codebase draws the triangle natively and in Chrome and Safari, one command each.

### Phase 1: Agent loop

- [x] ECS core: entities, components and systems
- [x] Offscreen rendering and `engine shot` writing a PNG
- [x] First JSONC scene format describing entities and components, and `engine check` with `file:line` errors
- [x] `engine inspect` with JSON output
- [x] Fixed timestep, seeded randomness and `engine run --frames`
- [x] `engine view` with reload on file change, and `engine ctl`
- [x] `engine agent install` writing the skill and the PostToolUse, Stop and SessionStart hooks
- [x] `engine test` with deterministic simulation tests by default, plus `--visual` with a loose tolerance/perceptual diff for screenshot comparison

**Done when** Claude Code can edit a scene file, get errors back automatically, screenshot the result and pass the tests, with no help from you.

### Phase 2: 3D basics and toon renderer

- [x] cglm for vectors, matrices and quaternions (pulled in early for `shot` in Phase 1)
- [ ] glTF mesh loading with cgltf, plus textures
- [ ] Orbit and follow cameras, depth buffer
- [ ] Toon lighting from a ramp texture, rim light
- [ ] Outlines
- [ ] Blob shadows, then a shadow map
- [ ] Style file with ramp, outline settings and palette

**Done when** one glTF model renders in both art styles, switched only by editing the style file.

### Phase 3: Worlds

- [ ] Terrain mesh from layered noise
- [ ] Island shape that falls off into the sea, plus a water plane
- [ ] Scatter rules for trees, rocks and flowers
- [ ] World file format: a seed, rules and a separate override layer
- [ ] `engine world gen` and an aerial screenshot camera

**Done when** `engine world gen --seed 42` makes an island Claude can adjust and screenshot, and hand edits survive regeneration.

### Phase 4: Characters

- [ ] Skeletal animation playback from a shared glTF humanoid skeleton (idle, walk, run and jump)
- [ ] Recipe-to-mesh builder using rigid bone parenting: attach simple shapes (head, body, limbs) directly to skeleton bones, coloured from the palette
- [ ] Face textures and expression swaps
- [ ] `engine char new` with a turntable preview
- [ ] Character builder panel in the viewer using Nuklear: sliders and colour pickers that write to the recipe file
- [ ] `engine char sheet` rendering a contact sheet of recipe variations to pick from
- [ ] Character controller and collision with the terrain

**Done when** you and Claude can design a villager together in the builder and see it walking around the island.

### Phase 5: The game

- [ ] Gameplay systems built on the ECS
- [ ] Villagers, collectibles, plus speech bubbles and the on-screen counter using Nuklear
- [ ] Audio with miniaudio
- [ ] Hosted web build, plus desktop builds for Mac and Windows

**Done when** the First game's done-when passes.

### Later

Real physics, a scripting layer, post-processing and better rendering, a second game.

## Decisions

All key architectural questions were settled on 3 Dec 2026.

| Question | Decision | Notes |
| --- | --- | --- |
| Native WebGPU library | Dawn (prebuilt binaries) | Same codebase as the browser build (`emdawnwebgpu`); prebuilt binaries keep C compile times fast |
| Window and input | SDL3 (decoupled from GPU init) | Needs a small adapter to make a WebGPU surface; `WGPUDevice` initializes independently for headless CLI runs |
| UI and text | Nuklear | Single-header C library with built-in font baking for the character builder panel and game HUD/speech bubbles |
| Text file format | JSONC | JSON plus `//` and `/* */` comments and trailing commas. Parse with yyjson or write your own |
| Math | cglm | Ready-made vectors, matrices and quaternions |
| Game objects | ECS from the start | Built in Phase 1, so scene files describe entities and components |
| Testing & Stop hook | Split test tiers + tolerant visual diffs | Stop hook runs `engine build` + headless sim tests; `engine test --visual` uses a loose tolerance on demand |
| Art style | Both looks as settings, mashed together | The mix gets tuned from screenshots in Phase 2 |
| Characters | Rigid bone parenting + shared builder | Attach procedural shapes rigidly to a shared glTF skeleton (no procedural skinning); builder panel writes to the same recipe file Claude edits |
| Terminal workspace | No Rex or Herdr integration yet | Run the viewer from any terminal |
| Name | Tattie (working name) | Named after lucky tatties, the Scottish sweet. Also the CLI command: `tattie shot island.jsonc` |

## Resources and sources

**Learning**

- [Learn WebGPU for C++](https://eliemichel.github.io/LearnWebGPU/) by Elie Michel: the best starting guide, built on `webgpu.h`
- [Build an app with WebGPU](https://developer.chrome.com/docs/web-platform/webgpu/build-app): Chrome's guide to one codebase for desktop and web
- [Handmade Hero](https://handmadehero.org): Casey Muratori building a game engine from scratch in C-style code
- *Game Engine Architecture* by Jason Gregory: the reference book for how engine systems fit together

**Libraries**

- [webgpu-headers](https://github.com/webgpu-native/webgpu-headers) (`webgpu.h`), [Dawn](https://dawn.googlesource.com/dawn), and [WebGPU-distribution](https://github.com/eliemichel/WebGPU-distribution) (prebuilt binaries)
- [SDL3](https://wiki.libsdl.org/SDL3)
- [Nuklear](https://github.com/Immediate-Mode-UI/Nuklear)
- [cglm](https://github.com/recp/cglm), [yyjson](https://github.com/ibireme/yyjson), [cgltf](https://github.com/jkuhlmann/cgltf), [stb](https://github.com/nothings/stb), [miniaudio](https://miniaud.io)

**Sources checked for this plan**

- [WebGPU is now supported in major browsers](https://web.dev/blog/webgpu-supported-major-browsers) (web.dev, 25 Nov 2025)
- [Emdawnwebgpu README](https://dawn.googlesource.com/dawn/+/HEAD/src/emdawnwebgpu/pkg/README.md) (Dawn)
- [Claude Code hooks reference](https://code.claude.com/docs/en/hooks)
- [Drive Claude Code sessions in Rex](https://www.aitmpl.com/component/skills/productivity/rex-claude)
- [Herdr agents docs](https://herdr.dev/docs/agents/)
- [Meshy Rigging API](https://docs.meshy.ai/en/api/rigging)
- [Common JSONC Specification](https://jsonc-spec.codeberg.page)
