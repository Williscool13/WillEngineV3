# WillEngineV3

## Validation

`python scripts/stress/run_stress.py quick` is the per-change check: module layering, unit tests, container stresses, one headless boot with a few scenes and Play, about 35 s in the debug build excluding the build itself. It fails on a crash, hang, shutdown hang, AccessCheck hit, new layering violation, a pipeline that never loads or any error line not in its `KNOWN_ERRORS` list, and prints wave counts per phase, flagging a change. `scripts/stress/check_layers.py` reads the last build's dependency records against its `ALLOWED` table, so nested includes count; `layer_baseline.json` holds existing violations and only shrinks; it is empty, so any upward include fails. `cmake --build <dir> --target layer-link-checks` links each module into a DLL against only what it may use, catching calls into a higher module; it is not part of `quick`. `#if WILL_EDITOR` code only counts in builds that compile it, so check non-editor code with `run_stress.py layers --config packaged`. `soak` is the long run. `--list` shows every stress; entries take `*N` and `:10m`. AccessCheck exists wherever `WDEBUG` is on (debug, development, debugpackaged; off in packaged, profile and release); debug is the default config. Engine runs pass `--always-parallel`: a normal run inlines any wave that cost under 100 us last time, and systems that never overlap cannot show a race.

`--headless` (or `run_stress.py --serve`) boots the editor with no game window and no rendering: the render graph never runs, while pipelines, asset loads, descriptors and BLAS builds use the real device. The MCP tools work except `capture_screenshot` and `pick_pixel`. `--serve --render` renders in a window on the second monitor instead. Stresses declare which they need; only `scene_churn` renders, so GPU faults only surface there.

Stress cases carry the hidden `[.stress]` tag in `engine-tests`. When adding one, break the code it guards and confirm it fails.

## Live engine access (MCP)

Editor builds run an MCP server on `http://127.0.0.1:8787/mcp` (`--mcp-port=<n>` to change it; `--help` lists every launch argument in `engine.log`). Profile and debugpackaged builds compile it too (`WILL_ENGINE_ENABLE_MCP`, off in packaged) but only listen when `--mcp-port` is given, and register no editor-only tools (`generate_assets`, `set_run_mode`, `select_entities`, `save_scene`, `pick_pixel`); there `set_camera` and `w.cam` switch on the debug camera (`w.debug_camera 0|1`), which renders in place of the game camera, and a `--play` shot list drives it. `.mcp.json` registers `will-engine` as `scripts/mcp/will_engine_proxy.py`, a stdio proxy that connects per call, so the editor can start and stop without a `/mcp` reconnect: the tool list comes from `.claude/mcp_tools_cache.json` while it is down, calls then return "engine not running", and a changed list is announced with `tools/list_changed` (pass `--port` to the proxy if the editor uses `--mcp-port`). When the editor is running, use these tools before asking the user to check something by hand.

- `get_engine_status` - readiness. Poll it after any mutation; `settled` means nothing has loaded for 30 frames; `runSeconds` is how long the current Play or Simulate has run.
- `get_frame_timings` - CPU and GPU frame timing, culling and pipeline counters. Safe to poll.
- `query_assets`, `query_scene`, `get_entity`, `find_entities` - what the engine knows about, and what is in the live scene.
- `spawn_entity` - a prefab, a model, or an empty entity, optionally parented.
- `get_component`, `set_component` - one component's fields as the scene file's `key|value` lines (floats as 0x hex bits); `set_component` replaces top-level lines like an inspector edit, with the edit-commit hook, scene modified flag and one undo step.
- `generate_assets` - source files (`.glb`, standalone images, `.hdr`, `.ttf`) to engine assets, as the Asset Generation panel does; `"missing"` means everything not generated yet. Poll `get_engine_status.assetGeneration` until each entry is `done` or `failed`.
- `load_scene` - unloads everything and loads a scene by name or id; loading the current scene reloads its file. Run the console command `w.rescan` first for a file written since the last scan. Refuses when a loaded scene has unsaved edits unless `discardChanges` is true.
- `get_deform_jobs` - which skinned meshes and ropes the last frame re-deformed, with their drawn and picked LOD.
- `save_scene` - Ctrl+S on the current scene, with the editor's toast; `all` is Ctrl+Shift+S. Refused in play or simulate.
- `set_run_mode` - `edit`, `simulate` or `play`, as the toolbar buttons do; stopping restores the pre-run scene.
- `get_camera`, `set_camera` - the editor camera pose; `set_camera` takes a position plus either a look-at target or a quaternion, and optionally the field of view.
- `exec_console_command`, `list_console_commands` - the in-game developer console, with printed output returned.
- `capture_screenshot` - returns a PNG path immediately; `frames` > 1 captures consecutive render frames as `<stem>_NNN.png`. Poll `get_engine_status.screenshotInFlight` until false, then read the files.
- `pick_pixel` - what is under a viewport pixel. Arm it with `{u, v}` (0..1, top-left origin, the image `capture_screenshot` saves), then call it with no args for the entity, primitive, material and emissive-light state; `resolved` is false until the GPU answers.
- `get_log_info` - where `engine.log` is and how to read it. The log is the return channel for side effects: every engine-thread call is bracketed by `mcp/<callId> begin` and `end` lines.

Ids on the wire are 16 hex digits. If a question needs a tool that does not exist, propose the tool rather than working around it; a tool is one handler plus one registration line in `src/engine/mcp/mcp_tools_engine.cpp` (engine data) or `src/game/mcp/game_mcp_tools.cpp` (game types).
