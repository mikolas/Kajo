# AGENTS.md — Kajo Desktop Suite Engineering & AI Agent Rules

This document is the authoritative engineering manual for AI coding assistants working on the **Kajo Application Suite & Desktop Environment** (`kajo-comp`, `kajo`, `kajo-ide`, `kajo-amiga`, `kajo-files`, `kajo-player`, `kajo-mod`, `kajo-web`, `kajo-viewer`, `kajo-settings`, `kajo-greeter`). Follow every rule strictly to maximize development velocity and maintain zero-warning, zero-regression quality.

---

## 1. Agent Execution & Speed Rules (Read First)

1. **NO SUBAGENTS (`invoke_subagent` FORBIDDEN)**:
   - **NEVER** spawn subagents (`research`, `self`, etc.). Perform all `ripgrep` (`rg`) searches, file reads, and edits directly in the primary context for maximum speed and zero context loss.
2. **RESPECT "DO NOT EDIT" / "WAIT" DIRECTIVES**:
   - When the user says *"do not edit"*, *"what do you think?"*, or *"wait"*, perform **zero** file writes/edits. Answer or analyze concisely and wait for explicit approval.
3. **DOCUMENTATION (`docs/`) & `ROADMAP.md`**:
   - Active design system documentation ([`docs/design_system.md`](docs/design_system.md)), manuals ([`docs/kajo_ide_manual.md`](docs/kajo_ide_manual.md), [`docs/script_widgets.md`](docs/script_widgets.md)), and the interactive UI style gallery ([`docs/ui-gallery.html`](docs/ui-gallery.html)) live in `docs/`. `ROADMAP.md`, `HARDWARE_FINDINGS.md`, `DEVELOPMENT.md`, and `README.md` are maintained in the **project root directory** (`/home/mikolas/src/Kajo/`).
   - Temporary one-off debug scripts or throwaway notes go in `scratch/` and must never be committed.
4. **DO NOT TOUCH PROTECTED FUNCTIONS**:
   - Do **NOT** modify `populate_app_index` in `src/launcher/launcher_surface.c` unless explicitly instructed by the user.
5. **BUILD & TEST VERIFICATION GATE**:
   - Never claim a task is complete or commit code without running:
     ```bash
     meson compile -C builddir && meson test -C builddir
     ```
   - Both commands **MUST** pass with **0 compiler errors, 0 compiler warnings**, and **100% passing GTest suites**.
   - Also run `scripts/asan-test.sh` for anything touching object lifetimes, async callbacks, string ownership, threads or sockets.
6. **LIVE-SESSION SAFETY**:
   - Never run commands that act on the user's live desktop to "test": `kajo --lock`, `kajo --toggle-*`, Niri actions (`ToggleOverview`, float toggle, …), or the `kajo` shell itself. Probe protocols with harmless actions only, and undo any side effect immediately.
   - For visual checks use `scripts/ui-shot.sh` (isolated headless render). See `DEVELOPMENT.md` §6.
7. **VERIFY UI CHANGES VISUALLY**:
   - A UI change is not done until it was rendered (`scripts/ui-shot.sh`) and compared with `docs/ui-gallery.html`. Compile + tests do not catch layout, CSS or contrast bugs.
8. **NEVER EDIT `subprojects/wlroots` DIRECTLY**:
   - The wlroots fork is maintained in the standalone sibling repository `/home/mikolas/src/wlroots` (`../wlroots`, branch `kajo/0.20.2`, SSH `origin`).
   - `subprojects/wlroots` is a **read-only pinned git submodule** (`docs/spec_wlroots_fork.md` §1 F4–F5). **NEVER** modify files or make commits directly inside `subprojects/wlroots`.
   - Workflow: make all edits and commits in `../wlroots`, then sync `subprojects/wlroots` to the committed ref (`git -C subprojects/wlroots fetch ../wlroots` for local testing, or `git -C subprojects/wlroots fetch --tags && git -C subprojects/wlroots checkout kajo-0.20.2-fx<N>` after pushing a tag from `../wlroots`). Always install Kajo with `meson install -C builddir --skip-subprojects` (`docs/spec_wlroots_fork.md` §4 K3).

---

## 2. Tech Stack & Target Binaries

| Binary | App ID | Role & Key Libraries |
| :--- | :--- | :--- |
| **`kajo-comp`** | `org.kajo.comp` | Scrollable-tiling Wayland compositor (`src/comp/`, `wlroots-0.20` + Vulkan SDF shadows/Dual-Kawase glass/transitions), analytical springs, overview zoom (`Mod+O`), `Alt+Tab` switcher, screenshot UI, and `$KAJO_COMP_SOCKET` JSON IPC. |
| **`kajo`** | `org.kajo.shell` | Wayland panel, 22 widgets, 16-band FFT spectrum visualizer, notification daemon, app launcher, `ShellOSK` virtual keyboard (`zwp_virtual_keyboard_v1` + `zwp_input_method_v2`), bezel touch gestures, foldable posture manager, `ext-idle-notify-v1` screensaver, and `ext-session-lock-v1` PAM lock screen. |
| **`kajo-ide`** | `org.kajo.IDE` | Selection-first modal GTK4 + `GtkSourceView-5` IDE (`src/ide/`) with Nordic text objects (`m i/a`), 6-column Cairo gutter, real async LSP client (`ide_lsp_client.c`, `gopls`/`jdtls`/`clangd`/`rust-analyzer`), DAP debugger (`ide_dap_client.c`, gdb/lldb-dap/dlv, Java via jdtls), GUI Markdown + native Cairo vector Mermaid renderer, 120-command Help Palette, and AI Agent JSON-RPC 2.0 IPC socket. |
| **`kajo-amiga`** | `org.kajo.Amiga` | *(Beta)* Amiga 500/1200 C & Motorola 68000 IDE and hardware debugger (`src/amiga/`) sharing `kajo-ide` editor/LSP cores (`clangd` + `m68k-lsp-server`), `exe_dh0`/`exe_adf`/`flat_bin` targets, live `kajo-amiga.toml` reload + manifest-mtime build invalidation, `adflib` bootable ADF creation, offline Hunk/ELF disassembler, 68k cycle gutter, Amiberry 8.5+ GDB RSP debugging, live Bitplane/Copper/Chips/DMA/Memory visualizers, and offline HRM reference. |
| **`kajo-settings`** | `org.kajo.Settings` | 14-page modular system & suite settings (`src/settings/pages/page_*.c`) with live D-Bus, PipeWire, domain-split TOML (`KajoConfigStore`), `kajo-comp`/Niri IPC, and shader switching. |
| **`kajo-files`** | `org.kajo.Files` | *(Beta)* URI-first GIO/GVFS/UDisks2 file manager (`src/files/`) with natural filename collation, interactive column/popover sorting, hit-tested context menu (`Open With / Set Default`, `libarchive` `Extract Here`), Wayland DnD, `FileChooser` portal (`--portal`), inline LUKS/SMB auth, and `Space` Quick Look (`poppler-glib`, `libarchive`, `KajoPlayerMpv` / `libmpv`, `GtkPicture`, `GtkTextView`). |
| **`kajo-player`** | `org.kajo.Player` | *(Beta)* Hardware-accelerated `libmpv` + `GtkGLArea` video/audio player (`src/player/`) with subtitle/audio stream selectors, external `.srt`/`.ass` loading, sync delay, speed/frame-step, chapters, fullscreen bottom-edge overlay HUD, and MPRIS2 D-Bus provider. |
| **`kajo-mod`** | `org.kajo.Mod` | *(Beta)* 5-tier retro Amiga, C64 SID & tracker player (`src/mod/`, `libuade`, `libsidplayfp`/`reSIDfp`, `libgme`, `libopenmpt`, `libxmp`) with hardware filter controls, HVSC STIL lookup, `.lha`/`.zip` extraction, and 60 FPS oscilloscope/FFT. |
| **`kajo-web`** | `org.kajo.Web` | *(Beta)* Chromium/CEF Alloy Views browser (`src/web_cef/` + `src/web/` core) with native Wayland GPU + VA-API, `kajo-chrome://ui/*` chrome, vertical tab rail (`autohide`/`compact`/`pinned`), isolated multi-profiles + Private mode, IO-thread ABP/cosmetic adblock, idle tab suspension, always-visible Downloads popout + `kajo://downloads`, and `kajo://permissions`. |
| **`kajo-viewer`** | `org.kajo.Viewer` | *(Beta)* Strictly read-only PDF, Markdown (+ Cairo Mermaid) & Image viewer (`src/viewer/`) sharing Poppler + `IdeMarkdownView` cores with `1P`/`2P SPREAD` PDF (`PAPER`/`SEPIA`/`DARK`, outline/thumbnails, `Ctrl+F` highlights, encrypted unlock), live-monitored Markdown + Heading TOC + `RAW SOURCE`, and `glycin-gtk4-2`/`librsvg-2.0`/`libexif` pan-zoom images + filmstrip. |
| **`kajo-greeter`** | `org.kajo.greeter` | Native `greetd` Wayland login greeter (`src/greeter/`) with PAM `--test` mode and multi-monitor `kajo-comp` / Niri / Cage support. |

---

## 3. Visual Architecture ("Aero + Metro" Design System)

Every standalone Kajo application (`kajo-settings`, `kajo-files`, future `kajo-player`, etc.) **MUST** follow the unified **Aero + Metro** aesthetic rather than default Adwaita:

1. **Window Chrome & CSS Classes**:
   - Undecorated window: `gtk_window_set_decorated(win, FALSE)` with CSS class `shell-settings-window` plus an app-specific class (e.g. `shell-files-window`, `shell-player-window`).
   - Top drag bar: `GtkWindowHandle` wrapping a horizontal `GtkBox` with `.settings-header-bar`, uppercase `.settings-header-title` (`⚙ SYSTEM SETTINGS`, `📁 KAJO FILES`), `"🗗 FLOAT / TILE"` button (call `niri_toggle_window_floating()`; never hand-write the action JSON), and `.settings-close-btn` (`✕`, `#e81123` on hover).
2. **Surface & Border Geometry**:
   - **Zero Corner Radius (`0px`)** on windows, cards, popovers, inputs, and levelbars (exception: `3px` keycap radius on `window.osk-window button.osk-key`).
   - **Dark Surfaces**: `#111111` / `#141414` / `#181818` / `#1a1a1a` backgrounds with `1px solid #2b2b2b` structural borders and `1px solid @metro-accent` window/active borders.
   - **Typography**: `Fira Code` monospace for headers, sidebar items, technical badges (`.shell-popover-badge`), and code previews.
3. **Standalone Theme Initialization & Live CSS Sync**:
   - Every standalone `main.c` **MUST** initialize `ShellTheme` (`shell_theme_new()` + `shell_theme_apply()`) and `ShellIcons` (`shell_icons_init()`) on startup.
   - Whenever `data/defaults/style.css` is edited, sync it to `~/.local/share/kajo/defaults/style.css` and `~/.config/kajo/style.css` so running processes and user overrides immediately reflect the new rules:
     ```bash
     cp data/defaults/style.css ~/.local/share/kajo/defaults/style.css
     cp data/defaults/style.css ~/.config/kajo/style.css
     ```
4. **Pick the control by what is being set** (full spec in `docs/design_system.md` §4.3, specimens in the gallery):
   - **Switch row** (`create_action_row(…, gtk_switch_new())`): plain on/off preference.
   - **Toggle card** (`create_toggle_card()`, `.toggle-card`, a `GtkToggleButton`; lit 4px left bar when on): a *feature* with a status line, an *unsupported* state or its own sub-settings (VRR, Autohide).
   - **Segmented group** (`create_segmented_group()`): 2–4 short exclusive choices. Longer lists stay `GtkDropDown`.
   - Never fake on/off with a dropdown, and never ship a control that is not backed by real state.
5. **Use tokens, not literals**: colours come from the `@metro-*` `@define-color` tokens in `style.css` (`@metro-surface-0…4`, `-warning`, `-success`, `-telemetry`, `-urgent`, `-urgent-text`, `-accent`). Every new component goes into `docs/ui-gallery.html` **and** `docs/design_system.md` in the same change.

---

## 4. Critical GTK4, GIO, PipeWire & Wayland Pitfalls (DO NOT REPEAT)

### A. GTK4 Widget & Layout Traps
- **Vertical Alignment in Horizontal Rows (`GtkBox`)**:
  When packing an icon (`GtkImage`), text column (`GtkBox`), and chevron/button into a horizontal row, **ALWAYS** set `gtk_widget_set_valign(..., GTK_ALIGN_CENTER)` on the parent `hbox` AND on `icon`, `vbox`, `label`, and `button`. Omitting `valign` causes single-line labels to float to the top edge of the cell next to taller icons.
- **`GtkFlowBox` & `GtkListBox` Double-Click Activation**:
  When `activate-on-single-click: false` is set on `GtkFlowBox` or `GtkListBox`, GTK4 natively selects on 1 click and emits `child-activated` / `row-activated` on double-click and `Enter`. **NEVER** attach a separate `GtkGestureClick` to inner tile/row boxes—it steals the click sequence and breaks activation.
- **GTK4 CSS Background Override**:
  GTK4's built-in theme applies `background-image` gradients to `button`, `entry`, and `row:selected`. Setting `background-color` alone in `style.css` will fail unless `background: none; background-image: none;` is also set.
- **No Un-Scoped Dynamic `GtkCssProvider`**:
  Never pass generic selectors (`box`, `button`, `label`) to `gtk_css_provider_load_from_string()` registered on `gdk_display_get_default()`. Always scope dynamic CSS to unique class names (`.swatch-0`, `.accent-tile-0`).

### B. GIO & Async File Launching Traps
- **Never Use `g_autoptr(GtkUriLauncher)` for Fire-and-Forget Launches**:
  `g_autoptr(GtkUriLauncher)` unrefs and cancels the async D-Bus portal call the instant the function returns.
  To open files/URIs in their default desktop application, use:
  1. `g_app_info_launch_default_for_uri(uri, NULL, &err)`
  2. Fallback: `g_app_info_get_default_for_type(content_type, FALSE)` + `g_app_info_launch()`
  3. Fallback: `g_spawn_async()` with `xdg-open`.
- **D-Bus Calls That Create System State (UDisks2 `LoopSetup`, `Mount`, `Loop.Delete`)**:
  Always pass a reply callback: `g_dbus_connection_call(..., NULL /*callback*/, ...)` is sent as `NO_REPLY_EXPECTED`, and udisksd silently ignored such a polkit-checked `Loop.Delete` (leaking `/dev/loopN`). Never cancel these calls in flight (GIO drops the reply naming the new device/mount); honour cancellation after they return and clean up what was created.
- **URI-First File Operations**:
  Never assume `g_file_get_path(file)` is non-NULL. Virtual GVFS locations (`trash:///`, `network:///`, `recent:///`, unmounted `smb://`) have no local POSIX path; always operate on `GFile *` and check `G_FILE_ATTRIBUTE_STANDARD_TARGET_URI` when navigating virtual folders.

### C. PipeWire / PulseAudio (`libpulse`) Traps
- **Never Hardcode `2` Channels on Volume Writes**:
  Virtual surround sinks (e.g. 7.1 `effect_input.virtual-surround-7.1-hesuvi`, `Dolby Access`) have `8` channels. Calling `pa_cvolume_set(&cv, 2, vol)` on an 8-channel sink is rejected by PipeWire/PulseAudio. Always store `sink_channels = info->channel_map.channels` from `pa_sink_info` and pass `sink_channels` to `pa_cvolume_set()`.
- **Subscribe to `PA_SUBSCRIPTION_MASK_SERVER`**:
  Always include `PA_SUBSCRIPTION_MASK_SERVER` alongside `SINK` and `SOURCE` so default output/input routing changes trigger `pa_context_get_server_info()` immediately.
- **Auto-Reconnect on Server Restart**:
  When `pa_context_get_state()` enters `PA_CONTEXT_FAILED` or `PA_CONTEXT_TERMINATED` (e.g. `systemctl --user restart pipewire-pulse`), schedule a 2-second reconnect timer (`g_timeout_add_seconds(2, ...)`), cleaning up the timer ID on widget/page destruction.

### D. Wayland Layer-Shell & Resource Discipline
- **Never Use `opacity: 0` on Autohide / Gesture Strips**:
  GTK4 skips rendering surfaces with `opacity: 0`, which stops Wayland `wl_surface.commit` and breaks pointer/touch enter events on 2px edge trigger strips. Use `background-color: rgba(0, 0, 0, 0.01)` instead.
- **Popout- & Map-Gated Resource Architecture**:
  - PulseAudio monitor streams (`@DEFAULT_MONITOR@`) must start corked (`PA_STREAM_START_CORKED`), uncork on `map`, and re-cork on `unmap`.
  - Quick Look media in `kajo-files` MUST use `KajoPlayerMpv` (`libmpv` + `GtkGLArea`) rather than GTK4's `GtkVideo` (`GtkGstMediaFile` / `libgstplay-1.0`), which leaks corked PipeWire `Playback Stream` clients (`pw-top`) and crashes inside the `GstPlay` background thread when rapidly switching files. Call `kajo_player_mpv_stop()` when Quick Look is hidden or switched to a non-media item.
  - Idle background CPU usage across `kajo` must remain `< 0.05%`.

### E. Security & Credential Hardening (`pam_auth`, `session_lock`, `kajo-greeter`)
- Copy and immediately clear `GtkPasswordEntry` text before dispatching async PAM or `greetd` verification, reset `show-peek-icon`, and scrub temporary buffers with `explicit_bzero()`.
- Never serialize plaintext passwords through `JsonBuilder` / `JsonGenerator`.
- Always call `gtk_window_set_interactive_debugging(FALSE)` on lock and greeter windows.

---

## 5. Modular Codebase Standards

1. **No Monolithic Files**:
   - Settings pages live in `src/settings/pages/page_*.c`.
   - File browser subsystems are split across `src/files/{main,files_window,files_model,files_ops,files_sidebar,files_quicklook}.c`.
   - Panel widgets live in `src/widgets/*.c` and **MUST** define both `.id` and `.name` in their `ShellWidgetClass` struct.
   - Keep files under ~1500 lines and functions under ~150. Split by responsibility behind a private header (`*_private.h`), not by line count.
2. **No Mock Data or Hardcoded D-Bus Paths**:
   - Every UI list must query live system state (NetworkManager, BlueZ `GDBusObjectManager`, PipeWire, UPower, `GVolumeMonitor`, Niri IPC).
3. **Zero Memory / `GVariant` / Widget Leaks**:
   - Use `g_autoptr` / `g_autofree` consistently, unref `GVariant`s and `GFileInfo`s, cancel in-flight `GCancellable`s in `dispose()`, and remove existing child widgets before repopulating dynamic containers.

---

## 6. Git Branching, Commit & PR Workflow

1. **Feature / Bugfix Branches Only**:
   - Never commit directly to `master` unless explicitly instructed. Create a descriptive branch (`feat/<name>`, `fix/<name>`).
2. **Wait for Explicit PR / Merge Instruction**:
   - Keep commits local until the user asks to open a PR or push.
   - When asked to open a PR: push the branch (`git push -u origin <branch>`) and run `gh pr create`.
   - When asked to merge: run `gh pr merge <num> --merge --delete-branch`, verify `master` is updated locally, and keep `README.md`, `DEVELOPMENT.md`, and `ROADMAP.md` synchronized with the merged state.
3. **wlroots Fork Submodule (`../wlroots`)**:
   - Keep `subprojects/wlroots` clean at a pinned commit/tag from `/home/mikolas/src/wlroots` (`../wlroots`). All `wlroots` edits, commits, and tags (`kajo-0.20.2-fx<N>`) happen in `../wlroots`, then `subprojects/wlroots` is updated to point at that commit (`docs/spec_wlroots_fork.md` §1 F4–F5).

---

## 7. Dos & Don'ts (Findings From the Codebase Health Audit)

**Async & lifetimes**
- DO pass a `GWeakRef` (GObject owners) or an "alive" `GCancellable` token (plain structs) to every callback that can fire after its owner is destroyed. Never pass a raw `self` to async I/O, D-Bus, mount, dialog or `GTask` callbacks.
- DO duplicate a string before freeing the field it came from (`g_free(x->f); x->f = g_strdup(arg)` is a use-after-free when `arg == x->f`).
- DON'T block the GTK main loop: no `g_spawn_sync`, `*_call_sync` or blocking socket reads on UI paths. Use `GSubprocess` + async finish with a cancellable; read sockets asynchronously with a timeout.
- DON'T touch the owner in a callback that finished with `G_IO_ERROR_CANCELLED`.

**External protocols**
- DO call shared helpers (`niri_toggle_window_floating()`, `niri_reload_config()`, `shell_ipc_client_send()`); DON'T hand-write protocol JSON. Niri struct-variant actions need `{"Action":{"Name":{}}}`; the bare-string form is rejected, and `niri_send_action()` now warns on `{"Err":…}` replies.
- DO verify a protocol shape against the real service with a *harmless* equivalent action, and cover it with the mock-Niri test (`tests/test_niri.c`).

**Code health**
- DON'T duplicate subsystems: PulseAudio → `ShellPaConn` (`src/audio/pa_conn.c`), IPC client → `ipc_client.c`, PDF rendering → `common/pdf_render.c`, standalone theme boot → `kajo_app_init_theme()`, accent presets → `theme.c`. Add to the shared module instead of copying.
- DON'T put `static` helpers that another module needs behind a copy; expose them through the module's private header with a prefixed name.
- DON'T leave dead UI (controls that change only their own label) or documented-but-missing features. README/manual describe what exists; unbuilt work goes to `ROADMAP.md`.
- DO fix mismatches by the rule: functionality complete but contradicting the docs → keep it, fix the docs; docs claim something unbuilt → build it or drop the claim.

**Persistence & UX**
- DO give settings pages an explicit **SAVE & APPLY** (+ REVERT where edits preview live); don't write `config.json` on every slider tick.
- DO render text drawn outside CSS (Cairo, Pango markup) with `shell_ide_font_stack()` so a missing font falls back like the CSS does, and convert units correctly (CSS px → Pango pt ×0.75).

**Tooling**
- DO use `scripts/audit.sh` (`sizes`, `dups`, `blocking`, `lifetimes`, `colors`, `warnings`, `tidy`) before large refactors and `scripts/ui-shot.sh` for visual review. Treat analyzer output as leads: confirm each finding before "fixing" it (`g_autofree` and flag-enum casts are known false positives).

**kajo-ide (tree-sitter, LSP, DAP, popovers)**
- DO add or change highlighting only in `src/ide/ide_ts_queries.c` (all 17 languages); the `ide-ts` test compiles every query against the installed grammars. DON'T reintroduce per-language hand classifiers.
- DO keep `ide_lsp_client`, `ide_dap_client`, `ide_jsonrpc`, `ide_tasks` GTK-free and covered by the mock servers in `tests/`; UI glue lives in `ide_lsp.c`, `ide_dap.c`, `ide_window.c`.
- DO dismiss and re-anchor LSP popovers on scroll, focus loss and Escape (their autohide stays FALSE so completion/rename can take typing); DON'T leave a popover on a fixed rectangle.
- DO route every new IDE UI element through `docs/ui-gallery.html` (specimen + usage note) and `docs/design_system.md`, and register new commands in the Help Palette.

---

## 8. Honesty, Completeness & Verification Rules (Apply to Every Component)

These rules apply to the whole suite (shell, widgets, launcher, lock/greeter, settings, files, player, IDE, scripts, docs), not to any one app. They exist because earlier work shipped things that *looked* finished but were not. Examples, from different areas: UI hints and palette entries that advertised actions which did not exist; a timeout checked only on the next input event so stale state ran as a different command; features that only showed a notice, or a "real" backend that was a stub/scaffold while docs implied otherwise; two parallel mechanisms for the same job with the wrong one active; and unrequested ambient behavior. Trust is the product.

**1. No fake functionality, no placeholders presented as features**
- DON'T add a menu row, button, hint, shortcut, setting, doc bullet or ROADMAP "done" item for behavior that is not implemented end to end. A stub is either not added, or labelled `(planned)` / `(not implemented)` in the UI **and** docs, and disabled.
- DON'T ship a handler that only shows a toast/notice and call the feature supported.
- DON'T use mock data, hardcoded results or silent fallbacks that mask a missing backend. A fallback must be visibly identified as one (UI and docs).
- Every user-visible claim (README, manuals, gallery, help text, settings labels) must be traceable to code you read in this session. If you cannot point to the function, do not write the claim.

**2. One source of truth; no parallel mechanisms**
- Before adding a mechanism, search for an existing one doing the same job. If two exist, say so and unify or remove one; never leave both active "for now".
- Derive hints, labels, help text and docs from the data they describe (tables, registries, config schemas), or add a test that fails when they drift apart.

**3. Stateful and time-based code: model every transition**
- A timeout needs a real timer that changes state **and** refreshes the UI; never evaluate expiry lazily on the next event.
- On expired/invalid input, swallow it. Never re-dispatch it into another state where it means something different.
- For any state machine, async flow, popover/dialog lifecycle or reconnect logic, enumerate entry, exit, timeout, cancellation, focus/pointer interruption and error paths, and test the "wait, then input" and "interrupted midway" cases, not only the happy path.

**4. Do what was asked; no ambient behavior**
- DON'T add automatic, unrequested behavior (auto-popups, auto-open panels, focus stealing, background activity). Information and actions appear only through an explicit user action. Extras are opt-in, default off, or asked about first.
- When the user rejects a behavior, remove it fully (code, hints, docs, gallery, tests) and report what was removed.

**5. Verification is not "it compiled"**
- A passing build proves only what the tests cover. In the final report state: what you ran, what you observed, and what you did **not** verify (not run interactively, mock-only, optional dependency absent, fallback path untested).
- Exercise the real thing when cheap (real services, tools, files, hardware paths) rather than only mocks; say so when only mocks were used.
- Don't write "works", "fully supported", "complete" or "parity" without evidence. Use precise wording ("X and Y verified against the real service; Z not implemented").
- When claiming parity with a reference implementation, compare feature by feature and list the gaps.

**6. Reporting discipline**
- Final reports list: done, partial, stubbed, untested, and any decision the user did not ask for. Gaps come first.
- When you find an earlier mistake (yours or inherited), say so immediately with root cause and fix or flag it. Never paper over it.
- On "do not edit" / RCA requests, deliver analysis with file:line evidence and wait.

**7. Docs and tests must be able to fail**
- Prefer tests that cross-check tables (registry vs UI hints vs docs) over prose that silently drifts.
- Counts in docs ("N commands", "N suites", "N languages") are verified by command when written and updated in the same commit as the change.
