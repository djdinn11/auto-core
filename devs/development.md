# Development

How to extend Auto Core: shared protocols, runtime commands, and new component projects.

## Shared folder

The `app/shared` folder contains the generic host protocol and command registry. Name-specific protocols and `defaults.ixx` live under `app/components/<name>/shared/`. Reusable runtime facilities such as paths, logging, and named pipes are provided by the core DLL under `app/core`.

The C++23 module catalog is [modules.md](modules.md).

| Folder or Module | Purpose |
| --- | --- |
| `app/shared/command_registry.ixx` | Stores and resolves runtime keymap command names. |
| `app/shared/components_editor_request.ixx` | Shared `--init` / `--seed` parsing. `<name>_ac.exe --settings` launches `auto_core_components.exe --enable <name>` or `--disable <name>`. |
| `app/shared/protocols/component_protocol.ixx` | Generic `ac.component.v2` hello, invoke, and shutdown. |
| `itunes/shared/itunes_protocol.ixx` | iTunes command names used by `itunes_ac.exe`. |
| `journal/shared/journal_protocol.ixx` | Journal command tokens used by `journal_ac.exe`. |
| `slash/shared/slash_protocol.ixx` | Slash recycle-bin command names. |
| `spotify/shared/spotify_protocol.ixx` | Spotify command names used by `spotify_ac.exe`. |
| `taskbar/shared/taskbar_protocol.ixx` | Reserved Main-local taskbar command names. |
| `writer/shared/writer_protocol.ixx` | Writer command names used by `auto_core_writer.exe`. |

## Registering runtime commands

To make a function available to the keymap, advertise it from a hosted child's `ac.component.v2` hello catalog, or list it in the `AC_LAUNCH_DESCRIPTOR` resource of an on-demand component. Catalog descriptions are covered in [keymap-command-descriptions.md](keymap-command-descriptions.md). Main-owned commands (`close_program`, the function-key commands, and the Taskbar commands that must run in the foreground process) are registered in Main. Auto Core refreshes `dist/keymap/keymap_commands.txt` from that registry at startup. Adding an ordinary hosted or on-demand component does not require a Main source change. Taskbar `activate_*` names for configured programs are registered from `data/taskbar/applications/*.map`.

The command registry is a process-lifetime static built in this order: test commands, Main-owned commands, reserved Taskbar commands, configured Taskbar activation commands, hosted hello catalogs and enabled on-demand commands, then the shared names and aliases read from `keymap/activate_commands.map` and `keymap/shared_commands.map`, then the remaining Main-owned Taskbar commands. `auto_core_keymap.exe --build` is the only writer of those maps. Startup reads them and registers an action only when that provider can be invoked. One provider with no saved line keeps the raw command name. A saved provider runs the shared name when it is available, and each available provider also gets its explicit alias. An alias that collides with an existing command or with an alias from either map is reported and omitted. Duplicate `add` / `add_factory` throws `std::logic_error` for Main-local names. A child catalog name that matches an earlier command is skipped; collisions between child catalogs are skipped and logged.

Mappings in `dist/keymap.map` are the key map. If `keymap.map` is missing, run `auto_core_keymap.exe --seed` to write a seed of every `key_codes` name (`numpad_0` / `numpad_1` filled, other keys left blank as `key =`). If workspace use or file load fails, Main installs a two-key emergency map in memory and does not write `keymap.map`. See [main.md](main.md#keymap).

## Defaults vs live files

A public clone should not contain another person's keymap, journal print-choice table, or machine-specific config. `dist/` is gitignored. Portable text is compiled; the live files are written when missing:

- `data/journal/<factory_name>.list` — `journal_ac.exe --builder --seed` writes a missing starter alias file from [`journal_factories.ixx`](../app/components/journal/shared/journal_factories.ixx). An existing file is left unchanged. `journal_ac.exe --config --init` and `--seed` launch that owner, then `journal_ac.exe --cloud`, `journal_ac.exe --clock`, and `journal_ac.exe --series`, each for its own missing file. `journal_ac.exe --series` also creates a missing `series.db`.
- `keymap.map` — `auto_core_keymap.exe --seed` writes a seed (`numpad_0` / `numpad_1` filled, every other `key_codes` name blank) followed by a blank line and an empty `[commands]` section. `--build` creates that file only when it does not exist, using the short numpad and media template, a blank line, and `[commands]` filled from the command names
- `components.list` — `auto_core_components.exe --edit --seed` creates it from installed `*_ac.exe` names that already have `config/components/<name>.ini`, and adds `log_merger` when `app\auto_core_log_merger.exe` is present. A later `--edit` keeps a saved `log_merger` line if that executable is missing
- `config/*.ini` — Main host INIs are written only by `auto_core_settings.exe --config` from [`app/main/shared/defaults.ixx`](../app/main/shared/defaults.ixx). A component `<name>.ini` is written only by `<name>_ac.exe --config` from that child's `shared/defaults.ixx`
- `dist/data/server/` — default Server data directory. `server_ac.exe --config --init` and `--seed` write a missing `config/components/server.ini`, then launch `server_ac.exe --editor` for missing `port.id` and `document_root.id` and `server_ac.exe --builder --seed` for missing `index.html` and `styles.css`. `--seed` always requests the starter site. `--init` asks first. An existing file is left unchanged. The builder reads `document_root.id` and writes only under a relative document root from [`default_site.ixx`](../app/components/server/shared/default_site.ixx)

`--seed` leaves an existing `keymap.map` unchanged. `--build` updates only its final `[commands]` name list, keeps one blank line before that section, and leaves the preceding text in place when that update is accepted. A no-argument `auto_core_keymap.exe` seeds a missing map, runs that build once, then offers rebuild or exit. An existing `components.list` or Journal `<factory_name>.list` file is left unchanged. `*.local.ini` / `*.local.ixx` are gitignored and are not loaded.

Alias lines are `name = factory(arguments)`. `journal_ac.exe` loads those aliases into its hello catalog at startup. Restart Journal after a change; a new alias does not require a rebuild. A new factory requires a registry entry and a rebuild of `journal_ac.exe`. `auto_core_writer.exe --builder` replaces `<writer directory>/insert_text.list` from `text/*.txt`. `auto_core_writer.exe` loads those `insert_*` names at startup. Restart Writer after a catalog change; editing a text file does not require a rebuild. `auto_core_keymap.exe --build` publishes both keymap command lists and fills `keymap.map` `[commands]` from the command names only. A merged catalog line is `name [Provider] - description`, or `name [Provider]` when the description is empty. Per-provider lists stay `name - description`. The description is not copied into `[commands]`. Do not commit the live alias file. Per-program `.map` definitions live in `<installation>\data\taskbar\applications` (portable default gitignored `dist/data/taskbar/applications/`). `auto_core_taskbar.exe --builder` creates a missing `.map` and does not overwrite an existing one. `auto_core_taskbar.exe --config` writes only `config/taskbar_policy.ini`. `--init` and `--seed` then launch the builder; `--seed` is noninteractive. After map generation succeeds, the builder launches `auto_core_taskbar.exe --run --refresh-cache`, which replaces `winkey_map.cache`. That cache is not missing-only. A keymap catalog failure does not skip the refresh. Version 1 `.map` syntax is section/key.

## Main process session

`auto_core.exe` constructs `ac::Component auto_core`, then
`ac::main::components::initialize()` reads `components.list`
once (or discovers `*_ac.exe` if that file is unreadable)
and starts each enabled generic child:

1. If `taskbar` is enabled, start it first (control pipe, hello, then
   snapshot `connect`). Snapshot failure keeps the child and skips native
   Win+position.
2. Start every other enabled hosted name: create `ac_{name}_pipe` and
   launch `{name}_ac.exe --run` without waiting. Then wait for those
   `ac.component.v2` hellos in parallel (5s window). A name whose executable
   embeds `AC_LAUNCH_DESCRIPTOR` is not started. `log_merger` and `logger`
   are not hosted. A missing exe, bad
   hello, or timeout disables only that child.
3. `initialize_keymap()` then registers advertised catalog names from
   started children, plus commands from each enabled executable's
   `AC_LAUNCH_DESCRIPTOR`.

The returned `Session` is RAII. `close_program()` sends v1 `shutdown` to every
generic child, then waits under the single deadline in `shutdown.ini` until
that process has exited and its component job is empty. The hello metadata
declares `termination_policy = graceful` (the default) or
`termination_policy = force_allowed`; Main never infers policy from a
component name. Only `force_allowed` uses `TerminateJobObject`. A hosted
component that cannot be assigned to its job is not started. A component
whose executable embeds `AC_LAUNCH_DESCRIPTOR` is not a session
child. When that name is enabled, Main registers the command names in the
resource and launches `{name}_ac.exe --run` plus those descriptor
arguments on demand. Journal parameterized names
and print-choice aliases are advertised in the same hello catalog.

Process lifetime, hook, F-lock, and crash restart are in [main.md](main.md).

## Adding a new component

From-scratch Visual Studio steps (File → New → Project, no copy of an
existing child) are in [new-component.md](new-component.md).

Put the project at `app/components/<name>/`. Import
`..\..\..\msbuild\AutoCore.props` once (relative). Target name is
`<name>_ac` for short children (`dash_ac`, `example_ac`, `itunes_ac`,
`journal_ac`, `server_ac`, `slash_ac`,
`spotify_ac`, `wake_ac`). Leave `auto_core` unsuffixed. Taskbar is `auto_core_taskbar` under `app/main/taskbar`, and Writer is `auto_core_writer` under `app/main/writer`. Neither is a component target. A component does not get a separate `<name>_config` or `<name>_settings` target.

Enable a v1 child in live `dist/components.list` (`name` or `name on`).
Advertise
commands in the child's hello catalog and bind them in live
`<installation root>/keymap.map`. Main does not need a per-component protocol
file or `register_with` entry. An on-demand component is any listed name
whose executable embeds `AC_LAUNCH_DESCRIPTOR`. Dash and Slash
are the current on-demand components. Do not start a v1 session for a
component that embeds that resource.

Every component's settings menu is `<name>_ac.exe --settings`, and a missing INI points at `<name>_ac.exe --config`. A third-party component implements the same commands. See [component-commands.md](component-commands.md). Or run `auto_core_components.exe --edit`
so a live catalog full-syncs
discovered `<name>_ac.exe` names that already have `config/components/<name>.ini`.
`auto_core_components.exe --edit` builds that list from those discovered names.
Do not put ordinary component names in `auto_core.dll`.

A clone does not need an `obj` junction. If you want intermediates
elsewhere, create a directory junction to `obj` yourself and keep it out
of git.
