# Developer Guide & Contribution Rules

This document provides technical guidelines, architecture maps, testing workflows, and contribution standards for developers working on `kajo-comp`, `kajo`, `kajo-indexd`, `kajo-ide`, `kajo-amiga`, `kajo-settings`, `kajo-files`, `kajo-player`, `kajo-mod`, `kajo-web`, `kajo-viewer`, and `kajo-greeter`.

---

## 1. Architecture & Source File Map

The codebase is written in standard C17 (`-std=c17`, plus C++20 `-std=c++20` for `src/mod/mod_backend_sid.cpp` and `src/web_cef/`) using `wlroots-0.20`, `wayland-server`, `wayland-client`, `talloc`, `libinput`, `libpcre2-8`, `xkbcommon`, `cairo`, `pangocairo`, `libpng`, GTK4, `gtksourceview-5`, `gtk4-layer-shell-0` (including `gtk4-session-lock`), `json-glib-1.0`, `gio-2.0`, `libsoup-3.0`, `microdns`, `libprotobuf-c` (`protoc-c`), `libavformat`/`libavcodec`/`libavutil`/`libswresample`/`libswscale`, `libmpv`, `sqlite3`, `libgcrypt`, `adflib` (system or CMake wrap), `libuade`, `bencodetools`, `libsidplayfp`, `libstilview`, `libgme`, `libopenmpt`, `libxmp`, `libpulse`, `libpulse-mainloop-glib`, `libpam`, `poppler-glib`, `libarchive` (plus optional `glycin-2`, `glycin-gtk4-2`, `librsvg-2.0`, `libexif` for `kajo-viewer`, and optional `libelf`/`libdw` `elfutils` for `kajo-amiga`), and the Chromium Embedded Framework (`CEF`, Alloy Views) for `kajo-web`.

```
src/
├── main.c                          kajo daemon entry point & IPC client mode
├── shell.h/c                       ShellApp — core subsystem wiring & live widget reconciliation
├── panel.h/c                       Panel layer-shell surface & 2px Wayland autohide trigger strip
├── autohide.h/c                    Autohide reveal/hide state machine & live config reload
├── config.h                        Thin include of the per-domain TOML store in config/ (docs/spec_toml_config.md)
├── config/
│   ├── kajo_config_store.h/c       Per-domain TOML 1.1 store, conf.d overlay merger, comment-preserving patcher & GFileMonitor
│   └── schemas/schema_*.c          Domain schemas & defaults (theme, shell, ide, files, mod, web, amiga, search)
├── theme.h/c                       GTK CSS theme engine, override loader, GFileMonitor hot-reload, accent presets & shell_ide_font_stack()
├── theme_export.h/c                Opt-in revertible external GTK3/GTK4 & Qt 6 (qt6ct) theming with pre-Kajo snapshot backup/restore
├── app_init.h/c                    Standalone-app boot: kajo_app_init_theme() / kajo_app_shutdown_theme()
├── icons.h/c                       Icon resolution (Fluent UI SVGs + desktop/theme fallback)
├── dbus_helpers.h/c                Shared GDBus helpers (NetworkManager, BlueZ, UPower)
├── audio/
│   └── pa_conn.h/c                 Shared PulseAudio/PipeWire connection + 2s auto-reconnect (volume, control-center, media, settings audio)
├── cast/                           Reusable in-process Google Cast (CASTV2) libraries (docs/spec_kajo_cast.md)
│   ├── kajo_cast_source.h/c        KajoCastSource, KajoCastMediaProvider hook & bounded 1 MB KajoCastByteStream
│   ├── kajo_cast_profile.h/c       Receiver tier detection, capability caps & cast_profiles.ini override store
│   ├── kajo_cast_discovery.h/c     Map-gated libmicrodns _googlecast._tcp.local scanner & TXT parser
│   ├── cast_server.h/c             libsoup-3.0 HTTP server (ports 8090–8099, 256-bit token, peer lock, 206 Range, CORS VTT)
│   ├── castv2_channel.h/c          GTlsClientConnection :8009, protobuf-c framing, 5s heartbeat, CC1AD845 JSON & graceful STOP
│   ├── kajo_cast_session.h/c       Protocol-agnostic session FSM, 250ms interpolation, black-screen fallback & remux seeking
│   ├── kajo_cast_av.h              Public header for the FFmpeg-backed kajo_cast_av media provider
│   ├── cast_av_probe.c             Profile-aware libavformat probe (level/bit-depth/chroma/HDR) & delivery classifier
│   ├── cast_av_vtt.c               In-RAM SRT/ASS/SSA/VTT & embedded text subtitle -> WebVTT converter
│   ├── cast_av_remux.c             Custom 64 KB AVIOContext fMP4 writer (zero-copy video + AAC / VA-API & libx264 transcode)
│   └── kajo_cast_ui.h/c            Shared Aero + Metro header CAST button, device/profile popover & stage overlay card
├── common/
│   ├── kajo_match.h/c              Shared UTF-8 casefolded substring, multi-token, glob & fuzzy matcher
│   ├── kajo_search_db.h/c          SQLite WAL/FTS5 readonly search reader & $XDG_RUNTIME_DIR/kajo-index.sock client
│   ├── pdf_render.h/c              Poppler page → GdkTexture (files Quick Look, IDE Markdown & kajo-viewer)
│   └── spawn_detached.h/c          Detached app spawning (setsid + SIGPIPE reset + systemd-run app.slice scope)
├── comp/                           kajo-comp scrollable-tiling Wayland compositor (docs/spec_kajo_comp.md)
│   ├── main.c                      kajo-comp entry point: CLI options (--renderer, --mod, --greeter-mode, --exit-with-command)
│   ├── comp_server.h/c             Server lifecycle (root talloc context), backend/renderer/allocator, VK_ERROR_DEVICE_LOST recovery
│   ├── comp_output.c               Outputs: modes, DRM atomic test-before-commit cascade, vrr="on-demand", scene render, hot-unplug
│   ├── comp_window.c               xdg_toplevel/popup lifecycle, activation, interactive drag & focus rules
│   ├── comp_window_chrome.c        1px @metro-accent borders, SSD bars & 24px tabbed column headers (comp_window_private.h)
│   ├── comp_layer.c                zwlr_layer_shell_v1 4-layer exclusive-zone arrangement, focus semantics & layer_rule matching
│   ├── comp_lock_idle.c            ext-session-lock-v1 veil, ext-idle-notify-v1, idle-inhibit-v1 & output-power-management DPMS
│   ├── comp_protocols.c            Wayland globals (screencopy, data-control, virtual-kbd/ptr, IMv2, text-input-v3, fractional-scale, etc.)
│   ├── comp_xwayland.c             wlr_xwayland lazy bridge (immediate DISPLAY export on init): tiled/floating X11 clients & dialog detection
│   ├── comp_input.c                Seat, keyboards (xkb), libinput devices, Mod+drag grabs, bezel/3-finger gestures & Ctrl+Alt+Fn VT switch
│   ├── comp_drag.c                 3-finger touchpad/touchscreen strip & workspace drag controller (comp_gesture.c)
│   ├── comp_overview.c             Zoomed-out workspace overview overlay (Mod+O / toggle-overview) with live thumbnail cards
│   ├── comp_ipc.c                  $XDG_RUNTIME_DIR/kajo-comp.sock line-delimited JSON server: queries, EventStream & actions
│   ├── comp_ipc_watch.c            IPC EventStream subscribers, JSON event broadcasts & connection queues (comp_ipc_private.h)
│   ├── comp_spawn.c                fork/exec without a shell (own session), SIGCHLD reaping, startup command & --exit-with-command
│   ├── comp_text.h/c               PangoCairo ARGB32 text-to-wlr_buffer helper (SSD titlebars, tabbed column headers, overlays)
│   ├── comp_switcher.h/c           Alt+Tab / Alt+Grave MRU window switcher overlay with live wlr_surface thumbnails
│   ├── comp_screenshot.h/c         In-compositor screencopy capture, PNG writer & wl-copy pipe
│   ├── comp_screenshot_ui.c        Interactive Region/Screen/Window screenshot overlay & pointer/key UI (comp_screenshot_private.h)
│   ├── comp_listen.h/c             comp_listen(): talloc-owned listeners that unlink themselves when freed
│   ├── comp_log.h                  COMP_WARN_RETURN (rate-limited, never aborts); no logging of key input
│   ├── fx/                         Vulkan visual effects (docs/spec_comp_effects.md; sole consumer of wlr_kfx_*)
│   │   ├── comp_fx.h               Public compositor-facing FX lifecycle & frame/screenshot/transition hooks
│   │   ├── fx_internal.h           CompFxSystem/CompFxSurface/CompFxSlot internal structures & magic-tag validation
│   │   ├── fx_runtime.c            Scene anchor management, stacking-order prepare, below-node & screenshot passes
│   │   ├── fx_registry.c           Slot vtable registry (SHADOW, GLASS, DIM, TRANSITION)
│   │   ├── fx_shadow.c             2-layer analytical SDF drop shadows (contact + ambient)
│   │   ├── fx_dim.c                Inactive-window tint overlay
│   │   ├── fx_glass.c              7 optical glass materials (frosted, liquid, halation, fluted, acrylic, aero, dichroic), xray cache & blue-noise dither
│   │   ├── fx_transition.c         Window open/close/resize snapshot transitions (18 presets, FX_IN_TEXTURE, H5)
│   │   ├── fx_stub.c               No-op compilation stub when built without WLR_HAS_KFX
│   │   └── shaders/                GLSL 450 fragment shaders (shadow, dim, blur_down, blur_up, glass, glass_dual, transition_single, transition_resize, fx_common.glsl) -> SPIR-V headers
│   └── core/                       Pure core: no wlroots/Vulkan/GLib, built with -Werror and the strict flag set
│       ├── comp_schema_keys.h      Canonical schema key tables for comp.toml, outputs.toml, binds.toml & rules.toml
│       ├── comp_diag.h/c           Collected config diagnostics ("binds.toml:12: unknown action ...")
│       ├── comp_spring.h/c         Analytical 2nd-order damped spring; retargeting preserves position and velocity
│       ├── comp_layout.h/c         Scrolling-tiling model: workspaces, columns, windows, tabbed/stacked & camera target
│       ├── comp_layout_float.c     Floating window stack, move/resize clamping & focus tracking (comp_layout_private.h)
│       ├── comp_overview_core.h/c  Zoomed-out workspace overview band/card geometry & hit-testing (no wlroots/GLib)
│       ├── comp_motion.h/c         Spring-animated strip camera, window geometry & workspace transitions
│       ├── comp_gesture.h/c        3-finger drag & flick velocity/position release state machine
│       ├── comp_binds.h/c          binds.toml parser (xkbcommon keysyms, wheel triggers) and key/wheel lookup
│       ├── comp_rules.h/c          rules.toml parser (PCRE2 regexes) and window/layer rule matching
│       ├── comp_config.h/c         comp.toml & outputs.toml parser, conf.d overlay merger & theme.toml accent reader
│       ├── comp_config_effects.c   [effects] & glass/shadow/transition TOML section parser (comp_config_private.h)
│       ├── comp_fx_core.h/c        Pure FX math: SDF shadow box expansion, Dual-Kawase pyramid sizes & std140 UBO packing
│       └── comp_touch.h/c          Multi-finger touchpad swipe & screen-edge bezel gesture state machines
├── compositor/
│   ├── compositor.h                Compositor abstraction interface (workspaces, windows, outputs, layout & IPC actions)
│   ├── niri.c                      Dual-compositor UNIX socket client ($KAJO_COMP_SOCKET first, fallback $NIRI_SOCKET)
│   └── kajo_comp_ipc.h/c           Pure JSON action formatter & reply/EventStream parser for kajo-comp.sock
├── files/
│   ├── main.c                      kajo-files standalone entry point (org.kajo.Files)
│   ├── files_window.h/c            Main window controller, history stack, breadcrumbs & shortcuts
│   ├── files_window_private.h      Window struct + helpers shared by the files_window_* modules (internal)
│   ├── files_window_views.c        Icon/List view item factories, selection & directory population
│   ├── files_window_ctxmenu.c      Context menu popover + Open With sub-view
│   ├── files_window_keys.c         Keyboard shortcut controller (Space Quick Look, navigation, clipboard)
│   ├── files_model.h/c             KajoFileItem GObject, async GVFS + archive:// enumerator, sort & filter, breadcrumb chain
│   ├── files_ops.h/c               Async Copy/Move/Trash/Restore/Delete/Rename/Mkdir & clipboard
│   ├── files_ops_archive.c         libarchive async extract/compress workers & conflict handling (files_ops_private.h)
│   ├── files_dnd.h/c               Wayland Drag-and-Drop (GtkDragSource / GtkDropTarget) for views, folders, breadcrumbs & sidebar
│   ├── files_portal.h/c            D-Bus FileChooser portal backend (org.freedesktop.impl.portal.FileChooser + Request)
│   ├── files_chooser.h/c           Aero+Metro 880x580 native FileChooser portal dialog window
│   ├── files_diskimage.h/c         UDisks2 loop-mount of ISO / raw disk images (LoopSetup -> Mount -> autoclear)
│   ├── files_sidebar.h/c           Places, Trash, GVolumeMonitor drives & inline GVFS/LUKS auth
│   └── files_quicklook.h/c         Inspector drawer & Space Quick Look modal (img/media/PDF/archive/code)
├── hardware/
│   ├── hw_caps.h/c                 Runtime hardware capability probing (ISH hinge/accel, EC, LEDs)
│   ├── kbd_backlight.h/c           Sysfs & HP EC (0x97 HKBL / 0x96 HKBT) keyboard backlight control
│   └── touch_gestures.h/c          Edge layer-shell bezel swipe gesture recognizers
├── index/                          kajo-indexd thin inotify + SQLite WAL/FTS5 file index daemon (docs/spec_kajo_search.md)
│   ├── main.c                      kajo-indexd entry point, CLI isolation flags & KajoConfigStore subscription
│   ├── index_private.h             Daemon struct & internal helpers
│   ├── index_ignore.c              Path expansion, built-in/user exclusions & per-folder .kajoignore loader
│   ├── index_watcher.c             inotify watch manager, 400ms coalescer & G_PRIORITY_LOW chunked BFS reconciliation
│   └── index_server.c              $XDG_RUNTIME_DIR/kajo-index.sock JSON server (status, register_root, upsert_app_entries, reindex)
├── ide/                            kajo-ide modal editor & IDE (docs/kajo_ide_manual.md)
│   ├── main.c                      kajo-ide standalone entry point (org.kajo.IDE)
│   ├── ide_window.h/c              Main IDE window lifecycle, tab/document coordination & LSP/DAP/Strip wiring
│   ├── ide_window_ui.c             3-zone header, tab ribbon, status bar, chord HUD & bottom drawers
│   ├── ide_window_private.h        Window struct + helpers shared by ide_window*.c & ide_actions.c (internal)
│   ├── ide_actions.c               Action dispatcher + buffer motion/edit execution
│   ├── ide_fsm.h/c                 10-state selection-first modal FSM & Nordic text objects (m i/a)
│   ├── ide_fsm_tables.c            FSM action-name lookup tables & chord hint metadata (ide_fsm_private.h)
│   ├── ide_buffer.h/c              IdeBuffer, text objects, Git diff & Agent snapshots, scheme search paths
│   ├── ide_syntax.c                11-token highlighter (ide_highlight_source_buffer): drives the tree-sitter engine, heuristic lexer fallback
│   ├── ide_ts.c / ide_ts.h         Tree-sitter engine: incremental parse, base token pass + per-language query layer (no GTK)
│   ├── ide_ts_queries.c            Highlight queries for all 17 languages (C, C++, Java, Go, Rust, Bash, JS/TS/TSX, Lua, M68k, SystemVerilog, JSON, TOML, YAML, CSS, HTML)
│   ├── ide_gutter.h/c              68px 6-column Cairo gutter (DAP, LSP, Git, Agent, line nums, folds)
│   ├── ide_tree.h/c                Scroll-stable Project File Explorer, Git porcelain parser & CRUD
│   ├── ide_picker.h/c              Fuzzy File/Buffer/Ripgrep modal & 120-command Help Palette
│   ├── ide_strip_layout.h/c        Pure GTK-free 60/25/15 Code Strip depth model & comp_spring camera
│   ├── ide_strip_graph.h/c         Workspace-only call-graph indexer, 4 graph lenses & LSP bridge
│   ├── ide_strip_graph_ts.c        Tree-sitter symbol/edge extractor & workspace file walker (ide_strip_graph_private.h)
│   ├── ide_strip_view.h/c          GTK4 Code Strip coordinator, navigation, keyboard & LSP sync
│   ├── ide_strip_tiles.c           Code Strip Ancestor Spine, Peekish D+1 & Micro-Tile D+2 widgets (ide_strip_view_private.h)
│   ├── ide_strip_canvas.c          Code Strip Cairo Bezier edge connectors & Overview strip canvas (ide_strip_view_private.h)
│   ├── ide_search.h/c              Regex Search & Replace + async compiler build output drawer
│   ├── ide_lsp.h/c                 LSP manager: per-root clients, document sync & diagnostics lifecycle
│   ├── ide_lsp_parse.c             LSP JSON-RPC location/hover/completion/edit parsers (ide_lsp_private.h)
│   ├── ide_lsp_popovers.c          LSP hover/completion/definition/rename/code-action GTK4 popovers
│   ├── ide_lsp_actions.c           LSP action dispatchers, workspace edits & ripgrep fallbacks
│   ├── ide_lsp_client.h/c          GTK-free async JSON-RPC 2.0 / LSP client (GSubprocess, framing, request queue, capabilities)
│   ├── ide_dap.h/c                 Debugger session state machine, breakpoint sync & stepping commands
│   ├── ide_dap_ui.c                Debugger GTK4 UI panes: call stack, locals, watches & console (ide_dap_private.h)
│   ├── ide_dap_client.h/c          GTK-free async DAP client (adapter process or any GIO stream pair)
│   ├── ide_dap_launch.h/c          Adapter + debuggee discovery (.kajo/debug.json, Meson introspection, Cargo, Delve)
│   ├── ide_dap_java.h/c            Java debug preparation: jdtls executeCommand chain (main class, classpath, JDK, debug port) + TCP connect
│   ├── ide_jsonrpc.h/c             Content-Length framing shared by the LSP and DAP clients
│   ├── ide_tasks.h/c               Build-system detection (Maven/Gradle/Meson/CMake/Cargo/Go/Make/vasm) -> build/test/run/clean commands (no GTK)
│   ├── ide_lsp_servers.h/c         Server registry: extension -> server, project-root markers, launch argv (jdtls JDK, clangd compile db)
│   ├── ide_native_exe.h/c          Native executable discovery for run/debug (Meson/CMake/Make build trees)
│   ├── ide_markdown.h/c            Graphical Markdown preview parser, headings/lists/tables & live task checkboxes
│   ├── ide_markdown_embeds.c       Markdown code blocks, Mermaid diagrams, PDF/image embeds & alerts (ide_markdown_private.h)
│   ├── ide_mermaid.h/c             Pure C11 Cairo/Pango vector Mermaid diagram engine & SVG exporter
│   └── ide_agent_ipc.h/c           AI Agent JSON-RPC 2.0 Unix socket & atomic multi-file diff review
├── amiga/                          kajo-amiga M68k/C IDE & Amiberry debugger (docs/spec_kajo_amiga.md, docs/kajo_amiga_toolchain.md)
│   ├── main.c                      Standalone entry point (org.kajo.Amiga, --attach, --build, --disasm, --preview-mode)
│   ├── amiga_window.h/c            Main IDE window, workspace layout, modal editor, buffer tabs & build orchestration
│   ├── amiga_window_chrome.c       Header bar, sidebar, half-screen switcher & status bar builders
│   ├── amiga_window_debug.c        Amiberry 8.5+ RSP debug loop, breakpoints, stepping, attach task/segment list & patch actions
│   ├── amiga_window_disasm.c       Offline Hunk/ELF & live RSP disassembly tab controller
│   ├── amiga_window_drawer.c       Bottom build log, diagnostics, memory & console drawer
│   ├── amiga_window_inspector.c    Hardware inspector stack sync, sample/live snapshot routing & watchpoints
│   ├── amiga_window_lsp.c          Async `clangd` / `m68k-lsp-server` sync, diagnostics & document formatting
│   ├── amiga_window_manifest.c     Live `GFileMonitor` watcher & selection-preserving `kajo-amiga.toml` reloader
│   ├── amiga_window_preview.c      Standalone UI preview-mode seeder (`--preview-mode`)
│   ├── amiga_window_search.c       Workspace ripgrep search & HRM quick-doc lookup
│   ├── amiga_window_private.h      Internal window struct & helpers shared across amiga_window_*.c
│   ├── amiga_project.h/c           `kajo-amiga.toml` schema, presets, multi-target (`exe_dh0`/`exe_adf`/`flat_bin`), split C/ASM includes & toolchain probe
│   ├── amiga_project_ui.c/h        Welcome view, New Project Wizard & `[⚙ kajo-amiga.toml]` Project Setup editor
│   ├── amiga_build.h/c             Option D native C/ASM DAG build + depfiles + manifest-mtime invalidation, external `make`/`{target}` runner & `DH0:` staging
│   ├── amiga_adf.h/c               OFS/FFS bootable ADF creation via `adflib` + Kickstart 1.3–3.1 bootblock
│   ├── amiga_runner.h/c            Amiberry 8.5+ / FS-UAE launcher, UAE config generator & async stdout/stderr log forwarding
│   ├── amiga_rsp.h/c               GTK-free async Amiberry GDB RSP client (`qRcmd`, `vCont;r`, `QSetExceptionMask`, RLE, register/mem parsers)
│   ├── amiga_symbols.h/c           Amiga Hunk (`HUNK_SYMBOL`/`DEBUG`/`LINE`) + ELF/DWARF3 (`libelf`/`libdw`) + linker `.map` symbol resolver
│   ├── amiga_disasm.h/c            Amiberry `qd` text & fallback M68k disassembler with symbol + LVO enrichment
│   ├── amiga_hunk_disasm.h/c       Offline Amiga Hunk / ELF disassembly runner (`m68k-amiga-elf-objdump`) & section parser
│   ├── amiga_decode.h/c            Pure Amiga chipset/SR/cycle/Copper/Blitter/Sprite/Audio/Bitplane/DMA budget decoders
│   ├── amiga_debug_sidebar.h/c     D0-D7/A0-A7/PC/SR diff-highlighting CPU register sidebar & exception mask toggles
│   ├── amiga_disasm_view.h/c       Disassembly view with gutter breakpoints, PC arrow, TO CURSOR/SET PC/PATCH/TRACE controls
│   ├── amiga_bitplane_view.h/c     Live planar Chip RAM + COLORxx OCS/ECS/AGA framebuffer & plane mask inspector
│   ├── amiga_copper_view.h/c       Decoded Copperlist WAIT/MOVE/SKIP view with COPCON/BLT flags & `qRcmd` scan hits
│   ├── amiga_chips_view.h/c        Audio channel, Blitter minterm, Sprite & CIA-A/B timer inspector views
│   ├── amiga_dma_view.h/c          Scanline DMA cycle budget & custom-chip conflict/contention visualizer
│   ├── amiga_mem_view.h/c          Hex dump, Watchpoints & Register Diff drawer
│   └── amiga_hrm_view.h/c          Offline Amiga Hardware Reference Manual (`$DFFxxx`) Markdown lookup & content search
├── ipc/
│   ├── socket.h/c                  UNIX domain socket server ($XDG_RUNTIME_DIR/kajo.sock)
│   └── ipc_client.h/c              shell_ipc_client_send(): one-line client used by the `kajo` CLI and kajo-settings
├── launcher/
│   ├── launcher_surface.h/c        App launcher overlay surface & prefix plugin router
│   └── emoji_dataset.h             Embedded dataset with 1,914 emoji entries
├── lock/
│   ├── session_lock.h/c            Wayland ext-session-lock-v1 lock screen & logind integration
│   ├── pam_auth.h/c                Asynchronous GTask PAM authentication worker (libpam)
│   ├── screensaver.h/c             Fullscreen layer-shell Metro screen saver & compositor DPMS control
│   └── idle_manager.h/c            Wayland ext-idle-notify-v1 seat timers & logind idle inhibitor FD
├── greeter/
│   ├── main.c                      kajo-greeter GTK4 Layer-Shell / XDG fullscreen / --test UI
│   ├── greetd_ipc.h/c              greetd UNIX socket ($GREETD_SOCK) binary framing & GTask client
│   └── greeter_users.h/c           POSIX getpwent() user discovery & .desktop session parser
├── notifications/
│   └── daemon.h/c                  Freedesktop notification server (org.freedesktop.Notifications)
├── osd/
│   └── osd.h/c                     Volume, brightness & status OSD overlay surface
├── osk/
│   ├── osk.h/c                     ShellOSK 28-column proportional virtual keyboard & IMv2 monitor
│   └── osk_xkb.h/c                 XKB keymap builder & keycode/keysym lookup
├── posture/
│   └── posture_manager.h/c         360° hinge angle posture state machine & auto-rotation
├── portal/
│   └── portal_settings.h/c         org.freedesktop.impl.portal.Settings backend hosted in kajo shell
├── player/
│   ├── main.c                      kajo-player standalone entry point (org.kajo.Player)
│   ├── player_window.h/c           Main window, fullscreen overlay HUD & playback controls
│   ├── player_popovers.c           Subtitle, audio track, speed & chapter popovers (player_window_private.h)
│   ├── player_cast.h/c             KajoPlayerWindow <-> KajoCastSession bridge (local <-> TV handoff, track/MPRIS routing)
│   ├── player_mpv.h/c              libmpv + GtkGLArea OpenGL/EGL engine, track/chapter/telemetry parser
│   ├── player_queue.h/c            Sibling folder media scanner, KajoMediaTrack & queue drawer
│   └── player_mpris.h/c            MPRIS2 D-Bus server (org.mpris.MediaPlayer2.kajo_player)
├── mod/
│   ├── main.c                      kajo-mod standalone entry point (org.kajo.Mod)
│   ├── mod_window.h/c              Main window, telemetry deck, DSP strip, 4-voice header & column reflow
│   ├── mod_inspector.c             Sample/instrument table, STIL/HVSC notes & .nfo inspector drawer (mod_window_private.h)
│   ├── mod_vis.h/c                 Cairo 512-sample stereo oscilloscope & 16-band logarithmic FFT spectrum with peak hold
│   ├── mod_engine.h/c              KajoModEngine VTable, strict 5-tier format router & ProTracker sample header parser
│   ├── mod_backend_uade.c          Priority 1: libuade Amiga 68000 + Paula BLEP/LED filter & eagleplayer engine
│   ├── mod_backend_sid.cpp         Priority 2: libsidplayfp + reSIDfp 6581/8580 C++20 engine, $D400 telemetry & HVSC parser
│   ├── mod_backend_gme.c           Priority 3: libgme 8/16-bit console chiptune engine (SPC, NSF, VGM, GBS, AY, SAP, HES)
│   ├── mod_backend_openmpt.c       Priority 4 & 5: libopenmpt + libxmp PC/extended tracker engines (XM, S3M, IT, MPTM, MED)
│   ├── mod_archive.h/c             libarchive multi-file (.lha/.zip/.7z) extractor, companion filter & CP437 .nfo decoder
│   ├── mod_playlist.h/c            KajoModPlaylist queue manager & recursive directory/archive scanner
│   ├── mod_library_view.c          2-pane Explorer browser & [ FOLDER | ALL ROOTS ] cross-root FTS5 search
│   ├── mod_index_enrich.h/c        Fast 124B PSID/RSID header parser, header-only archive indexer & async dirty sync
│   └── mod_audio.h/c               libpulse 48 kHz S16LE synthesis worker thread, 512-pt Radix-2 FFT, stereo crossfeed & fade
├── settings/
│   ├── main.c                      kajo-settings standalone entry point (org.kajo.Settings)
│   ├── settings_window.h/c         Responsive 3-tier column shell, icon-rail/sidebar & GtkStack
│   ├── settings_common.h/c         Shared Metro card, bento grid, tile, dropdown & IPC helpers
│   └── pages/
│       ├── page_*.c                16 modular preference pages (displays, input, network, bluetooth,
│       │                           audio, theme, panel, widgets, notifications, niri, search, ide, mod, web, amiga, about)
│       └── page_niri_effects.c     Compositor FX controls: shadows, glass materials & transitions (page_niri_private.h)
├── web/                            Shared GTK-free C17 core for kajo-web
│   ├── web_model.h/c               Tab tree, pinned/group ordering, MRU/undo stacks, omnibar classifier, rail FSM & profile registry
│   ├── web_storage.h/c             Per-profile SQLite WAL + FTS5 history, bookmarks, downloads & session JSON persistence
│   ├── web_abp_compiler.h/c        ABP / EasyList safety validator & filter translation utilities
│   ├── web_sync_merge.h/c          Pure UUID/tombstone CRDT merge & AES-256-GCM envelope primitives
│   └── web_media_sniff_core.h/c    Pure HLS/DASH/Vimeo manifest parser, DRM/audio detection & stream classifier utilities
├── web_cef/                        Chromium/CEF Alloy Views browser (kajo-web, docs/spec_kajo_web.md)
│   ├── main.cc                     CEF subprocess routing, --ozone-platform=wayland, single-instance IPC, --app-id/--app & profile launch args
│   ├── cef_app.h/cc                KajoCefApp & BrowserHostCoordinator: GPU/VA-API switches, scheme registration, multi-window orchestration, V8 Notification shim
│   ├── cef_host_coord.h            Per-profile coordinator interface for browser & WebApp windows
│   ├── cef_window.h/cc             Frameless Alloy Views host window, tab reaper teardown, idle/window suspension, Downloads, Find Bar, Palette, install_app & config hot-reload
│   ├── cef_webapp_window.h/cc      Chromeless shared-profile WebApp window (per-app wayland_app_id, scope/auth routing, permission infobar)
│   ├── cef_webapps.h/cc            WebAppStore (webapps.json), Web Manifest parser, scope/auth helpers & XDG .desktop/icon installer
│   ├── cef_notify.h/cc             Async GDBus WebNotificationBridge (org.freedesktop.Notifications)
│   ├── cef_tab.h/cc                CefTabClient load/title/favicon/popup isolation/permission/download/context-menu/hotkey & crash handlers
│   ├── cef_chrome_ui.h/cc          Aero + Metro kajo-chrome://ui/* theme-scaled topbar/rail/popovers & kajo://* internal HTML pages
│   ├── cef_clipboard.h/cc          In-browser text & PNG-normalized image clipboard bridge (CopyTextViaBrowser, CopyImageViaBrowser)
│   ├── cef_media_dl.h/cc           Authenticated loopback proxy, progressive fetcher, async ffmpeg HLS/DASH remuxer & yt-dlp probe/downloader
│   ├── cef_media_net.h/cc          CEF CefURLRequest bridge & Netscape cookie-jar export for authenticated media downloads
│   ├── cef_adblock.h/cc            IO-thread ABP network + host-file + cosmetic CSS blocker & EasyList/EasyPrivacy auto-sync
│   ├── cef_ipc.h/cc                Per-profile single-instance UNIX domain socket server & URL/WebApp forwarder
│   ├── cef_site_util.h             Pure eTLD+1 site matching, private-host check, color/href sanitization, origin favicon fallback & ComputeChromeUiMetrics
│   └── cef_prefs_helper.h/cc       Per-site permission JSON store, log severity, same-site cookie & user script loader
├── monitor/                        System monitor & task manager (kajo-monitor, docs/spec_kajo_monitor.md)
│   ├── main.c                      kajo-monitor entry point (org.kajo.Monitor, --tab, --column-width)
│   ├── monitor_sys.h/c             GTK-free /proc + /sys telemetry collector, MonitorRing & signal/nice helpers
│   ├── monitor_graph.h/c           Reusable Cairo rolling graph widget with hover crosshair
│   ├── monitor_window.h/c          KajoMonitorWindow, map-gated async sampling & global shortcuts
│   ├── monitor_procs.c             PROCESSES tab (GtkColumnView, systemd scope tree, inline confirm & inspector)
│   └── monitor_perf.c              PERFORMANCE tab (sparkline rail + CPU/MEM/GPU/DISK/NET/THERMALS pages)
├── viewer/                         Read-only Aero + Metro PDF, Markdown & Image viewer (kajo-viewer, docs/spec_kajo_viewer.md)
│   ├── main.c                      kajo-viewer standalone entry point (org.kajo.Viewer, --preview-mode)
│   ├── viewer_window.h/c           Main frameless window, mode ribbon, Back/Forward history, Ctrl+F & unlock bar
│   ├── viewer_model.h/c            Pure core: MIME classification, sibling scan, history stack & zoom math
│   ├── viewer_sidebar.h/c          240px sidebar: PDF outline/thumbnails, Markdown heading outline & Image EXIF inspector
│   ├── viewer_pdf.h/c              Poppler continuous 1P/2P renderer, 12-page LRU, search highlights & text copy
│   ├── viewer_markdown.h/c         Shared read-only IdeMarkdownView host, raw view, font scale & GFileMonitor reload
│   └── viewer_image.h/c            Pan/zoom image canvas (glycin-gtk4-2 / librsvg-2.0 / libexif) + filmstrip
├── vendor/
│   ├── tomlc17/                    Vendored TOML 1.1 parser (CK Tan, MIT)
│   └── tinyexpr/                   TinyExpr recursive-descent math expression evaluator
└── widgets/
    ├── widget.h                    ShellWidgetClass vtable interface & mode visibility helper
    ├── registry.h/c                Panel widget registry
    ├── media.c                     MPRIS2 controller & 16-band Cooley-Tukey FFT visualizer
    ├── tray.c                      StatusNotifierItem (SNI) watcher & ARGB32 pixmap decoder
    └── *.c                         22 built-in panel widget implementations

data/
├── org.kajo.*.desktop              Desktop entries for kajo, kajo-ide, kajo-amiga, kajo-files, kajo-player, kajo-mod, kajo-web, kajo-viewer, kajo-settings
├── icons/
│   └── *.svg                       Suite application & UI vector icons (kajo-comp.svg, kajo-web.svg, kajo-viewer.svg, kajo-ide.svg, etc.)
├── index/                          kajo-indexd thin inotify + SQLite WAL/FTS5 file index daemon (docs/spec_kajo_search.md)
│   ├── main.c                      kajo-indexd entry point, CLI isolation flags & KajoConfigStore subscription
│   ├── index_private.h             Daemon struct & internal helpers
│   ├── index_ignore.c              Path expansion, built-in/user exclusions & per-folder .kajoignore loader
│   ├── index_watcher.c             inotify watch manager, 400ms coalescer & G_PRIORITY_LOW chunked BFS reconciliation
│   └── index_server.c              $XDG_RUNTIME_DIR/kajo-index.sock JSON server (status, register_root, upsert_app_entries, reindex)
├── ide/                            kajo-ide modal editor & IDE (docs/kajo_ide_manual.md)
│   └── *.xml                       5 bundled GtkSourceView-5 syntax schemes (kajo-metro-dark, etc.)
├── defaults/
│   ├── {comp,outputs,binds,rules}.toml   Shipped kajo-comp TOML 1.1 default configurations
│   ├── {theme,shell,ide,files,mod,web,amiga}.toml  Shipped per-domain TOML 1.1 default configurations
│   ├── style.css                   Master GTK4 CSS manifest (@import url("styles/..."))
│   ├── styles/                     11 modular CSS partials (00-tokens, 10-panel, 20-popovers-controls, 30-settings,
│   │                               40-lock-greeter-osk, 50-files-player, 55-viewer, 60-ide, 70-mod, 80-web, 85-amiga)
│   └── icon-map.json               Logical-to-symbolic icon mappings
├── session/
│   ├── kajo-session                Session wrapper launching kajo-comp (with D-Bus/systemd env export & crash-loop guard)
│   ├── kajo.desktop                Primary Wayland session entry (Exec=kajo-session)
│   ├── kajo-debug.desktop          Debug Wayland session entry (Exec=kajo-session --debug)
│   ├── kajo-niri.desktop           Alternative Wayland session entry for Niri (Exec=niri-session)
│   ├── kajo-portals.conf           xdg-desktop-portal backend routing (kajo + kajo-files + wlr + gtk)
│   ├── kajo.portal                 Portal descriptor for Settings backend (org.freedesktop.impl.portal.desktop.kajo)
│   ├── kajo-files.portal           Portal descriptor for FileChooser backend (org.freedesktop.impl.portal.desktop.kajo.Files)
│   └── org.freedesktop.impl.portal.desktop.kajo.Files.service.in  D-Bus activation service (delegates to kajo-files-portal.service)
├── systemd/
│   ├── kajo-comp.service           Optional user systemd unit for kajo-comp
│   ├── kajo.service                Optional user systemd unit for kajo shell
│   ├── kajo-files-portal.service.in  D-Bus-activated user systemd unit for kajo-files --portal
│   └── kajo-shutdown.target        Graphical session shutdown target
├── greetd/
│   ├── comp-greeter.toml           Locked-down kajo-comp configuration for greetd (--greeter-mode)
│   ├── niri-greeter.kdl            Alternative Niri configuration for the greetd login session
│   └── kajo-greeter-session        Wrapper launcher script for /etc/greetd/config.toml (prefers kajo-comp --greeter-mode)
├── shaders/
│   └── *.glsl                      Bundled Niri GLSL window open/close/resize shader presets
└── ui/
    └── *.blp                       Blueprint Markup (.blp) declarative UI templates

tests/
├── test_config.c                   Per-domain TOML store tests: defaults parity, round-trip, `conf.d`, patching, subscriptions, migration
├── test_comp_spring.c              kajo-comp analytical 2nd-order spring physics & retargeting continuity tests
├── test_comp_layout.c              kajo-comp scrolling strip, columns, tabbed/stacked, floating & 60k-step randomized invariant tests
├── test_comp_motion.c              kajo-comp springs over the layout: animated resize, workspace strip, cameras, 3-finger drag & flick
├── test_comp_config.c              comp.toml, outputs.toml, binds.toml, rules.toml & spec_kajo_comp.md zero-diagnostic parity tests
├── test_comp_fx_core.c             Pure FX math: SDF shadow expansion, Dual-Kawase pyramid dimensions, std140 UBO packing & rect clamping
├── test_comp_fx_scene.c            Scene-graph FX anchor ordering, stacking-order glass prepare, target pooling/eviction & multi-output screenshot clipping
├── test_comp_hdr.c                 DisplayID 2.0 CTA-861 EDID parser & headless Vulkan 10-bit PQ HDR10 readback invariants
├── comp/
│   ├── comp_test_client.c          Wayland protocol test client (globals, toplevel, layer, lock, screencopy, IPC)
│   ├── comp_headless_smoke.sh      End-to-end headless kajo-comp integration test runner
│   └── comp_fx_shadow_test.sh      Headless Vulkan pixel verification for SDF shadows, dimming, Dual-Kawase glass, xray panels & blue-noise dither
├── fuzz/
│   ├── fuzz_toml_config.c          Corpus/libFuzzer target for the 6 app TOML domain schemas
│   ├── fuzz_comp_config.c          Corpus/libFuzzer target for comp/outputs/binds/rules TOML parsers
│   ├── fuzz_comp_layout.c          Corpus/libFuzzer target for the compositor scrolling-tiling layout engine
│   └── fuzz_ipc_socket.c           Corpus/libFuzzer target for $XDG_RUNTIME_DIR/kajo-comp.sock JSON IPC parser
├── test_pam_auth.c                 Async PAM worker error/null/cancellation handling tests
├── test_idle_manager.c             Idle manager timeout & inhibitor state machine tests
├── test_ipc.c                      UNIX domain socket IPC server/client dispatch tests
├── test_autohide.c                 Autohide state transitions, hold-open & margin calculation tests
├── test_registry.c                 Widget registry completeness & lifecycle tests
├── test_greetd_ipc.c               greetd binary framing, auth roundtrip & session parser tests
├── test_osk_xkb.c                  XKB keymap compilation & keysym/keycode resolution tests
├── test_touch_gestures.c           Bezel touch gesture directional threshold & dual-compositor trigger tests
├── test_files_model.c              KajoFileItem formatting, sorting, filtering & async file op tests
├── test_portals.c                  Settings & FileChooser D-Bus portal backend tests + external GTK/Qt theme backup/revert tests
├── test_player_queue.c             KajoPlayer time/size formatting, media detection & mpv track label tests
├── test_cast.c                     Castv2 framing, TXT parse, HTTP Range/CORS/stream, WebVTT, fMP4 remux & mock TLS tests
├── test_ide_fsm.c                  Kajo IDE 10-state modal FSM, Nordic text objects & chord tests
├── test_dap_client.c               DAP client against tests/mock_dap_adapter.py + launch resolution
├── mock_dap_adapter.py             Scripted debug adapter used by the DAP tests
├── test_ide_tasks.c                Task resolution per build system, nested projects, Java main-class, shell quoting
├── test_lsp_client.c               LSP client against tests/mock_lsp_server.py (handshake queueing, errors, cancel, server death)
├── mock_lsp_server.py              Scripted language server used by the LSP tests
├── test_ide_ts.c                   Tree-sitter engine: token classification for all 17 languages, query validity against the installed grammars, detection, incremental == fresh parse
├── test_ide_buffer.c               Kajo IDE buffer undo/redo, semantic tokens, Git diff, Agent snapshots & palette/HUD cross-checks
├── test_ide_ipc.c                  Kajo IDE JSON-RPC 2.0 framing, Agent IPC dispatch, LSP manager & stalled-client tests
├── test_ide_strip.c                Kajo IDE 60/25/15 Code Strip layout math, magnetic follow, springs, trails & 1,000-tile stress tests
├── test_ide_strip_graph.c          Kajo IDE workspace-only call-graph indexer, Tree-sitter extractor, 4 lenses & mock-LSP bridge tests
├── test_amiga_decode.c             Kajo Amiga pure chipset, M68k cycles, Copper, Blitter, bitplane & DMA budget decoder tests
├── test_amiga_project.c            `kajo-amiga.toml` roundtrip, presets, target kinds (`exe_dh0`/`exe_adf`/`flat_bin`), templates & toolchain probe tests
├── test_amiga_adf.c                `adflib` OFS/FFS bootable ADF roundtrip & Kickstart 1.3–3.1 bootblock tests
├── test_amiga_build.c              Option D depfile/manifest-mtime rebuild, `{target}`/`{file_stem}` external builds, diagnostics & `DH0:` staging tests
├── test_amiga_rsp.c                Amiberry RSP RLE/framing/parsers & async mock RSP server session tests
├── test_amiga_symbols.c            Hunk debug/line/reloc, ELF/DWARF3 loader & linker map symbol/outline tests
├── test_amiga_disasm.c             Amiga disassembler output parsing & LVO/symbol/HW-register enrichment tests
├── test_amiga_runner.c             Amiberry/FS-UAE argv builder, profile compatibility & async process log/exit forwarding tests
├── test_mod_router.c               Kajo Mod 5-tier format router, companion/NFO filter, archive extraction & live PCM synthesis tests
├── test_mod_index.c                Kajo Mod 124B PSID/RSID header parser, STIL/noise guard, archive cascade delete & 60k-entry latency benchmark
├── test_kajo_match.c               Shared UTF-8 diacritic folding, multi-token, glob & fuzzy scoring matcher tests
├── test_search_db.c                kajo_search_db FTS5/trigram ranking, qualifiers, cascade delete & live kajo-indexd inotify/IPC tests
├── test_viewer_model.c             Kajo Viewer pure model: classification, natural sibling image sort, history, zoom math & MD headings
├── test_web_model.c                Kajo Web pure core: rail FSM, tab/MRU/undo, leave-time suspension, favicon persistence, omnibar bangs, profiles, SQLite FTS5 & merge tests
├── test_web_cef_adblock.cc         Kajo Web CEF ABP network filter, host-file, cosmetic CSS & allowlist tests
├── test_web_cef_core.cc            Kajo Web CEF permission store/labels, same-site cookies, site/UI metrics, IPC server, user scripts & log severity tests
├── test_import_chromium_session.py One-shot Chromium/Thorium SNSS/Bookmarks + Favicons importer unit tests (`scripts/import-chromium-session.py`)
├── test_spawn_detached.c           Detached app spawning: setsid/PGID/SID/SIGPIPE/cwd, parent PGID SIGTERM survival & systemd scope
└── test_niri.c                     Mock kajo-comp ($KAJO_COMP_SOCKET) & mock Niri ($NIRI_SOCKET) IPC socket tests
```

---

## 2. Build, Test & Debug Workflow

### Prerequisites
- For `kajo-comp`: `wayland-server`, `talloc`, `libinput`, `libpcre2-8` (`pcre2`), `cairo`, `pangocairo` (`pango`), `libpng`, `xorg-xwayland`, plus the build dependencies of Kajo's wlroots fork (`subprojects/wlroots`, built statically; [`docs/spec_wlroots_fork.md`](docs/spec_wlroots_fork.md)): `libdrm`, `seatd` (libseat), `libdisplay-info`, `libliftoff`, `lcms2`, `pixman`, `mesa` (`gbm`, `egl`), `vulkan-icd-loader`, `vulkan-headers`, `glslang`, `hwdata`, `libxcb`, `xcb-util-wm`, `xcb-util-renderutil`, `xcb-util-errors`. The system `wlroots0.20` package is not used.
- `gtk4` (≥ 4.12), `gtksourceview-5`, `gtk4-layer-shell` (≥ 1.0)
- `wayland-client`, `wayland-protocols`, `wayland-scanner`, `xkbcommon`
- `json-glib-1.0`, `gio-2.0`, `gio-unix-2.0`
- `libpulse`, `libpulse-mainloop-glib`
- `pam` (`libpam`)
- `poppler-glib`, `libarchive`, `mpv` (`libmpv`), `egl`, `glesv2`
- `glycin-2`, `glycin-gtk4-2`, `librsvg-2.0`, `libexif` *(optional for `kajo-viewer`; falls back cleanly if absent)*
- `uade` (`libuade`), `bencodetools`, `libsidplayfp` (provides `libstilview`), `libgme`, `libopenmpt`, `libxmp` (for `kajo-mod`)
- `sqlite3` (for `kajo-web` history, bookmarks, and download records)
- `libgcrypt`
- `adflib` (falls back cleanly to CMake subproject `subprojects/adflib.wrap` if absent, requiring `cmake`)
- `elfutils` (`libelf`, `libdw` — optional for `kajo-amiga` DWARF3 symbol loading)
- Chromium Embedded Framework (`CEF` binary distribution under `/usr/lib/cef`, `/usr/include/cef`, `/usr/src/cef` by default, or overridden via `-Dcef_lib_dir=... -Dcef_include_dir=... -Dcef_src_dir=...` — required for `kajo-web` and its 2 C++ unit test suites `web-cef-adblock` & `web-cef-core`; skipped cleanly if absent)
- `blueprint-compiler`, `meson`, `ninja`, `cmake`
- Tree-sitter (optional, enables the `kajo-ide` syntax engine). Runtime + grammars on Arch / CachyOS:
  - official / CachyOS repos: `tree-sitter`, `tree-sitter-c`, `tree-sitter-bash`, `tree-sitter-javascript`, `tree-sitter-lua`, `tree-sitter-rust`
  - AUR: `tree-sitter-cpp`, `tree-sitter-css`, `tree-sitter-go`, `tree-sitter-html`, `tree-sitter-java`, `tree-sitter-json`, `tree-sitter-toml`, `tree-sitter-typescript` (also provides TSX), `tree-sitter-yaml`, `tree-sitter-m68k`, `tree-sitter-systemverilog-git`
  - `meson.build` probes `tree-sitter` via pkg-config and each `libtree-sitter-<lang>` via `find_library()` (several grammars ship no header or `.pc` file, so their entry points are declared in `src/ide/ide_ts.c`). A missing grammar only disables that language's tree-sitter path.
  - Highlight rules for every tree-sitter language live in `src/ide/ide_ts_queries.c`. A shared base pass (`ide_ts.c`) colors comments, strings, numbers, keywords, operators and primitive types; the query adds the context-sensitive roles (methods vs. fields, declaration names, calls, annotations), with a small convention fallback (UPPER_SNAKE → constant; Java PascalCase → type). The `ide-ts` test compiles every query against the installed grammars, so a grammar update that renames a node fails `meson test` instead of silently dropping colors.

### Compiling & Running the Test Suite
Every change must compile with **0 errors and 0 warnings** and pass all 50 automated test suites (47 core + `comp-fx-shadow` with bundled wlroots + 2 CEF suites when CEF is installed):

```bash
# Clone with the wlroots submodule (existing clones: git submodule update --init)
git clone --recursive https://github.com/mikolas/Kajo.git

# Configure (defaults to prefix=~/.local)
meson setup builddir

# Compile all targets (kajo-comp, kajo, kajo-indexd, kajo-ide, kajo-amiga, kajo-files, kajo-player, kajo-mod, kajo-web, kajo-viewer, kajo-settings, kajo-greeter)
meson compile -C builddir

# Run all 67 automated test suites
meson test -C builddir

# Install to ~/.local/bin and ~/.local/share/kajo. --skip-subprojects keeps the
# statically linked wlroots (headers, .a, .pc) out of the install tree.
meson install -C builddir --skip-subprojects

# When updating portal/systemd units inside an already-running session:
systemctl --user daemon-reload
systemctl --user reload dbus-broker
systemctl --user restart xdg-desktop-portal
```

### Automated Test Suites (`meson test -C builddir`)
| Suite Name | Binary | Coverage |
| :--- | :--- | :--- |
| `config-roundtrip` | `test-config` | `KajoConfigStore` per-domain TOML: compiled-vs-shipped defaults parity, round trips and clamping, `conf.d` overlays with base-save isolation, concurrent readers, syntax-error preservation, comment/unknown-key preserving patch, patcher never writing an unparsable file, subscriber thread delivery, legacy `config.json` migration. |
| `fuzz-toml-config` | `test-fuzz-toml-config` | Smoke run of the libFuzzer entry point over all six domain schemas (`theme`, `shell`, `ide`, `files`, `mod`, `web`). |
| `comp-spring` | `test-comp-spring` | Compositor spring: parameter validation, settling for the spring presets, analytical velocity vs numerical derivative, overshoot by damping class, continuity of position and velocity across retargets. |
| `comp-layout` | `test-comp-layout` | Compositor layout model: add/remove/focus, exact column geometry, `comp_layout_set_column_width` / `comp_layout_move_column_to_index` / `comp_layout_column_bounds` (tiled `Mod + drag`), zoomed overview band/card geometry & hit-testing (`comp_overview_core.c`), camera target per centering mode, presets and maximize, consume/expel and window heights, tabbed columns, floating, dynamic workspaces, action-name table, and a 60 000-step randomized sequence checking invariants after every step. |
| `comp-motion` | `test-comp-motion` | Compositor animation and gestures: animated resize of the rightmost column (the former no-animation case), snap mode and floating sizes, continuous workspace strip, per-workspace cameras, no animation when an empty workspace above is removed, drag override and velocity hand-off on release, stationary windows, stable workspace ids, side-effect-free drag release targets (column-edge resting positions, focus in the drag direction), and the 3-finger gesture state machine (axis lock, rubber band, velocity, projection, workspace picks, and release decisions from a snapshot taken before the gesture is reset). |
| `comp-config` | `test-comp-config` | `comp.toml`, `outputs.toml`, `binds.toml`, and `rules.toml`: every accepted form, every rejection path with its exact message, duplicate keys, planned-but-unavailable actions, `toggle-overview`, regex semantics (PCRE2, `\d`, escaped dots, unanchored), rule override order, `[effects]` / `[effects.shadow]` (`strength`, `unfocused_scale`) / `[effects.glass]` / `[effects.dim]` / `[effects.transitions]` schemas, `kajo-portals.conf` / `.portal` / D-Bus `.service` / `kajo-files-portal.service` cross-checks, and that the `binds.toml` and `rules.toml` examples in `docs/spec_kajo_comp.md` parse with **zero** diagnostics. Also: `[touch].swipe_horizontal` steers only the touchscreen drag (the touchpad always scrolls columns). |
| `comp-fx-core` | `test-comp-fx-core` | Pure FX math (`src/comp/core/comp_fx_core.c`): 2-layer SDF shadow anchor box expansion, Dual-Kawase pyramid dimensions (power-of-two halving + `16×16` floor), `std140` UBO packing for `shadow.frag`, `dim.frag`, `blur_down.frag`, `blur_up.frag`, `glass.frag`, `glass_dual.frag`, `transition_single.frag`, and `transition_resize.frag`, 7 optical glass style sample-reach & transform math (GS1–GS3), easing curves, effective output resolution under `WL_OUTPUT_TRANSFORM_*`, rectangle clamping, linear $3\times 3$ colour filter matrix builders (grayscale, night-light Kelvin white point, protanopia/deuteranopia/tritanopia CVD aids, strength interpolation), and ITU-R BT.2390 EETF PQ Hermite spline properties. |
| `comp-fx-scene` | `test-comp-fx-scene` | Scene-graph FX anchor lifecycle & output stage (`src/comp/fx/`): `SHADOW_ANCHOR` / `GLASS_ANCHOR` / `DIM_ANCHOR` sibling ordering, `COMP_FX_SLOT_MAGIC` validation against non-FX `node.data` pointers, $O(N)$ stacking-order glass traversal, hidden-tree (`!wlr_scene_node_coords`) target release, target pool reuse/eviction, `kfx_vk_renderer_run_target_chain` validation, multi-output straddling screenshot clipping, 7 optical glass styles & `aux_target` lifecycle (GS4–GS9), cross-GPU FP32 8-bit/10-bit blue-noise dither quantization, per-pixel SDR/HDR colour filter readback, X6 SDR reference white scaling, and X6 ITU-R BT.2390 PQ tone-mapping verification on headless Vulkan. |
| `comp-hdr` | `test-comp-hdr` | DisplayID 2.0 CTA-861 EDID parser and headless Vulkan 10-bit PQ (`DRM_FORMAT_XRGB2101010`) SDR/HDR white scaling, auto-peak BT.2390 tone mapping & linear Night Light invariants. |
| `comp-fx-shadow` | `tests/comp/comp_fx_shadow_test.sh` | Headless Vulkan pixel verification: 2-layer SDF drop shadows (contact + ambient monotony, tiling suppression, `shadow = false` / `opacity = 0.0` rules, `scale = 2` HiDPI), inactive-window dimming (`dim_inactive`), 3-pass Dual-Kawase frosted glass (`blur = true`, `blur_popups = true`, `xray = true` panel over red window, retracted autohide strip suppression, adjacent opaque occluder halo check, and 16×16 blue-noise dither variance). |
| `fuzz-comp-layout`, `fuzz-comp-config`, `fuzz-ipc-socket` | `test-fuzz-comp-*`, `test-fuzz-ipc-socket` | Corpus-driver builds of the three compositor libFuzzer targets in `tests/fuzz/` (layout engine, TOML config parsers, and `$XDG_RUNTIME_DIR/kajo-comp.sock` JSON IPC parser/dispatcher). |
| `comp-headless` | `tests/comp/comp_headless_smoke.sh` | Runs `kajo-comp` on the wlroots headless backend with the pixman renderer and a private `XDG_RUNTIME_DIR`: required globals present, 200 connect/disconnect cycles, toplevel/popup/layer-shell/session-lock lifecycles, lazy XWayland `DISPLAY` export & `xwayland.enabled = false` isolation, IPC queries (`Version`, `Outputs`, `Workspaces`, `Windows`, `KeyboardLayouts`), `EventStream`, actions (including `toggle-overview`), `Alt+Tab` switcher, screenshot capture, and `--greeter-mode` lockdown. |
| `comp-audit` | `scripts/audit.sh comp` | Fails if `src/comp` uses `assert`/`abort`/`g_error`/sleeps/blocking subprocess calls or a `waitpid` without `WNOHANG`, if `src/comp/core` includes wlroots, Vulkan or GLib headers, or if `wlr_kfx_*` / `WLR_HAS_KFX` appear outside `src/comp/fx/`. |
| `pam-auth` | `test-pam-auth` | `shell_pam_authenticate_async` worker thread lifecycle, empty password rejection, cancellation. |
| `greetd-ipc` | `test-greetd-ipc` | Mock `greetd` UNIX socket server (`uint32_t LE` + JSON), auth success/failure/cancel, JSON quote/backslash escaping, `getpwent()` user discovery, and `.desktop` `%U` field code stripping. |
| `idle-manager` | `test-idle-manager` | Idle timeout configuration, Keep Awake inhibitor toggling, callback notification. |
| `autohide-state` | `test-autohide` | Panel autohide states (`VISIBLE`, `HIDING`, `HIDDEN`, `REVEALING`), 2px trigger strip margins, popover/launcher hold-open, and live config reload. |
| `ipc-socket` | `test-ipc` | `$XDG_RUNTIME_DIR/kajo.sock` command dispatch (`lock`, `screensaver`, `reload-config`, etc.). |
| `widget-registry` | `test-registry` | Verifies all 22 registered `ShellWidgetClass` definitions have valid `.id` and `.name` fields. |
| `osk-xkb` | `test-osk-xkb` | XKB keymap generation (`us`, `fi`, etc.) and keysym/keycode resolution for `ShellOSK`. |
| `touch-gestures` | `test-touch-gestures` | Bezel swipe gesture directional thresholds, off-axis rejection, and action dispatch against both mock `kajo-comp` and mock Niri sockets. |
| `files-model` | `test-files-model` | `KajoFileItem` formatting, sorting and filtering, async file operations (non-clobbering move, cancellation), Wayland Drag-and-Drop validation and same-fs move / cross-fs copy / Trash action logic (`files_dnd.c`), breadcrumb chain and selection restore, clipboard parsing and 4 MB cap, executable toggle, `archive://` URI round-trip and path normalizer, archive listing/extraction/compression hardening (symlinked destination, hardlinks, `..`/absolute entries, modes, preview cache), disk-image classification and UDisks2 reply helpers. |
| `portals` | `test-portals` | `org.freedesktop.impl.portal.Settings` (`ReadAll`, `Read`, `NotFound`, `SettingChanged` over private `GTestDBus`), `org.freedesktop.impl.portal.FileChooser` (`OpenFile`, `SaveFile`, `SaveFiles`, `Request.Close()`, glob/MIME filters, non-clobbering target URIs), and external GTK/Qt theme export (pre-Kajo backup snapshot, accent update, partial disable, bit-exact full revert). |
| `player-queue` | `test-player-queue` | `kajo-player` time/size formatting, sibling-folder media detection and mpv track-label helpers. |
| `cast` | `test-cast` | `CASTV2` protobuf framing, mDNS TXT parsing, receiver profiles + `cast_profiles.ini` persistence, `CastServer` HTTP auth/Range/416/CORS WebVTT/multi-chunk/stream, SRT/ASS→WebVTT, profile-aware probing & VA-API/`libx264` fMP4 transcode, and mock `GTlsServerConnection` receiver end-to-end + black-screen fallback tests. |
| `mod-router` | `test-mod-router` | `kajo-mod` 5-tier format router (`UADE` vs `libsidplayfp` vs `libgme` vs `libopenmpt` vs `libxmp`), Amiga companion (`smpl.*`, `.ins`) & `.nfo` filtering, ProTracker sample header parsing, `libarchive` bundle extraction, and live non-zero PCM synthesis. |
| `kajo-match` | `test-kajo-match` | Shared `kajo_match` UTF-8 casefolding/diacritics, multi-token matching, glob wildcards, and ranked fuzzy scoring. |
| `search-db` | `test-search-db` | SQLite WAL/FTS5 (`fts_docs` + `fts_trigram`) ranking, qualifiers (`ext:`, `in:`, `artist:`, `chip:`), `ON DELETE CASCADE` trigger cleanup, idempotent `register_root`, and live `kajo-indexd` `inotify` + Unix socket IPC tests. |
| `mod-index` | `test-mod-index` | Fast 124B PSID/RSID header parser, opt-in STIL & non-SID sample-noise guard, `get_dirty_files_for_exts()`, `archive://` virtual row `ON DELETE CASCADE`, raw-file search under `domain="mod"`, and 60,000-entry `<15 ms` query latency benchmark. |
| `viewer-model` | `test-viewer-model` | `kajo-viewer` pure model: extension/MIME classification, natural sibling image scan & sorting, Back/Forward `ViewerHistory` stack, zoom stepping / `FIT` scale math, and fenced-code-safe Markdown heading outline extraction (`ide_markdown_extract_headings()`). |
| `monitor` | `test-monitor` | `kajo-monitor` `MonitorRing` wraparound, systemd cgroup unit parsing, mock `/proc`+`/sys` CPU/memory/ZRAM/net/process collector deltas, and `KajoMonitorWindow` lifecycle across tabs and responsive widths. |
| `web-model` | `test-web-model` | Pure C `kajo-web` core: vertical rail autohide/reveal/hold/focus FSM, tab tree/pin/group/MRU/undo invariants, leave-time idle suspension & favicon persistence, omnibar URL & bang classifier, profile registry round-trip, SQLite WAL + FTS5 history/bookmarks/downloads/session storage, CRDT sync merge & E2EE envelope, and stream classifier helpers. |
| `web-cef-adblock` | `test-web-cef-adblock` | `CefAdblockEngine` ABP network rules (`$third-party`, `$script`, `$domain=...`, multi-part eTLD+1 matching, strict option validation, exceptions `@@`), hosts-file rules, cosmetic element-hiding selectors, per-host shield pause/allowlist, and filter pack loading. |
| `web-cef-core` | `test-web-cef-core` | CEF preference/helper logic: permission store persistence & revocation, permission key/label formatting, same-site cookie matching, `IsLocalOrPrivateHost`, `SanitizeSafeHref`, `DeriveOriginFaviconFallback`, `ComputeChromeUiMetrics`, `ProfileIpcServer` URL & WebApp forwarding round-trip, `WebAppStore`/manifest parsing/scope & auth matching/XDG desktop+icon install, `~/.config/kajo/web/scripts/*.{js,css}` loader, and log severity parsing. |
| *(Python unittest)* | `tests/test_import_chromium_session.py` | One-shot Chromium/Thorium session (`SNSS` / `Bookmarks`) and read-only `Favicons` DB importer (`scripts/import-chromium-session.py`): ordering, pins, groups, running-instance guard, backup, and merge. Run via `python3 -m unittest discover -s tests -p "test_import_chromium_session.py"`. |
| `ide-fsm` | `test-ide-fsm` | 10-state modal FSM transitions, Nordic text objects, `Space` leader chords (including all 20 `Space t *` Code Strip chords), and per-mode `[keys.<state>]` remapping. |
| `dap-client` | `test-dap-client` | DAP client session flow against the mock adapter (breakpoints, conditional breakpoints, stop, stack, nested variable expansion, watch evaluation, evaluate, errors, adapter death) and debuggee/adapter discovery. |
| `ide-tasks` | `test-ide-tasks` | Build/test/run/clean command resolution for every supported build system. |
| `lsp-client` | `test-lsp-client` | Async LSP client against the scripted mock server. The `ide-ipc` suite additionally drives `IdeLspManager` end to end (diagnostics, rename, format, definition, references, signature help, call hierarchy, raw request bridge) and unit-tests text edits, snippets and the server registry. |
| `amiga-decode` | `test-amiga-decode` | Pure Amiga decoders: CPU `SR` flags, M68k cycle estimator, hardware register/LVO/Blitter/RGB tables, Copper disassembly/scan, bitplane rendering/probing & DMA budget. |
| `amiga-project` | `test-amiga-project` | `kajo-amiga.toml` TOML roundtrip, presets, target kinds (`exe_dh0`/`exe_adf`/`flat_bin`), Makefile fallback templates & toolchain probe. |
| `amiga-adf` | `test-amiga-adf` | `adflib` OFS/FFS bootable ADF roundtrip & Kickstart 1.3–3.1 `FindResident("dos.library")` bootblock handling. |
| `amiga-build` | `test-amiga-build` | Depfile/manifest-mtime incremental rebuilds, `shared_sources`, compiler diagnostics, automatic `DH0:` staging & async external build success/fail/cancel. |
| `amiga-rsp` | `test-amiga-rsp` | Amiberry RSP packet framing, RLE decoding/register/memory parsers & async mock RSP server session (breakpoints, `vCont`, `qRcmd`). |
| `amiga-symbols` | `test-amiga-symbols` | Amiga Hunk `SYMBOL`/`DEBUG`/`LINE` + relocation, ELF/DWARF3 loader (`libelf`/`libdw`) & linker `.map` symbol/outline lookups. |
| `amiga-disasm` | `test-amiga-disasm` | Amiga disassembly block parsing with symbol, LVO (`exec.library`), and custom-chip register enrichment. |
| `amiga-runner` | `test-amiga-runner` | Emulator `argv` construction, Amiberry/FS-UAE profile compatibility & async subprocess stdout/stderr/exit forwarding. |
| `ide-ts` | `test-ide-ts` | Tree-sitter token classification for all 17 languages, language detection, incremental re-parse equals a fresh parse, error tolerance. |
| `ide-buffer` | `test-ide-buffer` | `IdeBuffer` undo/redo, semantic tokens, Git diff, agent snapshots, Help Palette vs. `IdeFsm` chord cross-checks, Which-Key HUD forward/backward validation, documented 120-command palette count parity, and the style-scheme use-after-free regression test (run under `scripts/asan-test.sh`). |
| `ide-ipc` | `test-ide-ipc` | JSON-RPC framing, agent IPC dispatch, LSP manager workflows (including `ide_lsp_manager_request_raw()`), a real unix-socket round-trip, and a stalled-client case proving the main loop is never blocked. |
| `ide-strip` | `test-ide-strip` | Pure GTK-free Code Strip engine (`ide_strip_layout.c` + `comp_spring.c`): `60% \| 25% \| 15%` & Zen `96% \| 4%` geometry, promote/surface Ancestor Spine invariants, magnetic follow/unlink/resync & spring settling, vertical Trails, pin state, and a 1,000-tile stress test. |
| `ide-strip-graph` | `test-ide-strip-graph` | Workspace-only call-graph indexer (`ide_strip_graph.c`): enclosing symbol detection, Tree-sitter + ripgrep fallback, stdlib/external suppression (`WS ONLY`), all 4 lenses (`CALLS`, `TYPES`, `IMPACT`, `DIFF`), 1,000-call stress, and async mock-LSP call hierarchy / definition queries. |
| `spawn-detached` | `test-spawn-detached` | Detached app launcher helper (`src/common/spawn_detached.c`): missing/invalid command handling, `setsid()` new `PGID`/`SID`, `SIGPIPE` `SIG_DFL` restore, `cwd` preservation, survival across parent process-group `SIGTERM`, and transient `app.slice` systemd scope isolation when user systemd is reachable. |
| `niri-ipc` | `test-niri` | Dual-compositor IPC client (`src/compositor/niri.c` + `kajo_comp_ipc.c`): mock `kajo-comp` (`$KAJO_COMP_SOCKET`) and mock Niri (`$NIRI_SOCKET`) sockets, priority selection when both env vars are set, `Outputs` query & `EventStream` parsing, `ToggleWindowFloating`, `ReloadConfig`, `SetOutputConfig`, `SetLayoutConfig`, `DpmsOff`, `ConfirmQuit`, output auto-matching, and rejection logging. |

### Running kajo-comp

```bash
# Headless (no window, nothing on screen): runs COMMAND as a client and exits with its status
WLR_BACKENDS=headless WLR_RENDERER=pixman ./builddir/kajo-comp --exit-with-command -- wayland-info
# Nested in your current Wayland session (opens a window; "Mod" mapped to Alt so the host keeps Super)
WLR_BACKENDS=wayland ./builddir/kajo-comp --mod alt -- kitty
# ASan/LSan run: suppress only Mesa's EGL driver allocations (see the file)
LSAN_OPTIONS=suppressions=$PWD/scripts/lsan-comp.supp ASAN_OPTIONS=detect_leaks=1 <asan build>/kajo-comp ...
```

### Fuzzing the compositor core (libFuzzer)

`meson test` only runs the fuzz targets over a small built-in corpus. For real fuzzing, build them with clang:

```bash
clang -g -O1 -fsanitize=fuzzer,address,undefined -DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION \
  tests/fuzz/fuzz_comp_layout.c src/comp/core/comp_layout.c -lm -o /tmp/fuzz-comp-layout
clang -g -O1 -fsanitize=fuzzer,address,undefined -DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION -D_POSIX_C_SOURCE=200809L \
  tests/fuzz/fuzz_comp_config.c src/comp/core/comp_{diag,layout,binds,rules,config}.c src/vendor/tomlc17/tomlc17.c \
  $(pkg-config --cflags --libs xkbcommon libpcre2-8) -lm -o /tmp/fuzz-comp-config
mkdir -p /tmp/fz && /tmp/fuzz-comp-config -max_total_time=300 /tmp/fz   # seed /tmp/fz with real .toml files for coverage
```

### Sanitizer Run (ASan + UBSan)
Run the whole suite under AddressSanitizer and UndefinedBehaviorSanitizer in a throwaway build directory (does not touch `builddir/`):

```bash
scripts/asan-test.sh            # builds in /tmp/kajo-asan and runs meson test
ASAN_OPTIONS=detect_leaks=1 scripts/asan-test.sh   # also report leaks (expect fontconfig/pango cache noise)
```

Run this before merging any change that touches object lifetimes, async callbacks, or string ownership. Code style for new code is described in `.clang-format` (existing files are not reformatted in bulk).

### Running & Debugging Individual Executables
```bash
# 1. Run main desktop shell
./builddir/kajo

# 2. Run settings app directly on a specific page
./builddir/kajo-settings --page audio

# 3. Run file manager on a path or GVFS URI
./builddir/kajo-files ~/Downloads

# 4. Run kajo-greeter in safe desktop preview mode (uses PAM verification, no logout)
./builddir/kajo-greeter --test --cmd kajo-session

# 5. Run kajo-greeter inside a nested kajo-comp --greeter-mode window on your desktop
WLR_BACKENDS=wayland KAJO_GREETER_TEST=1 ./builddir/kajo-comp --greeter-mode --exit-with-command -- ./builddir/kajo-greeter

# 6. Or run kajo-greeter inside a nested Niri compositor window on your desktop
KAJO_GREETER_TEST=1 KAJO_GREETER_QUIT_NIRI=1 niri -c data/greetd/niri-greeter.kdl

# 7. Run kajo-web (native Wayland CEF browser, or ephemeral software fallback)
./builddir/kajo-web https://github.com/mikolas/Kajo
./builddir/kajo-web --private --no-hw-accel kajo://gpu

# 8. Run kajo-viewer (read-only PDF, Markdown, Image viewer or standalone previews)
./builddir/kajo-viewer --preview-mode md

# 9. Run kajo-amiga (Amiga IDE, direct RSP attach, headless build, or UI preview)
./builddir/kajo-amiga
./builddir/kajo-amiga --attach 127.0.0.1:2345
./builddir/kajo-amiga --build
./builddir/kajo-amiga --preview-mode project
```

**Configuration while developing** (see `docs/spec_toml_config.md`):

```bash
# Use a throw-away config directory instead of ~/.config/kajo (never touches your real files)
KAJO_CONFIG_DIR=/tmp/kajo-cfg ./builddir/kajo-settings

# Read shipped defaults from the source tree (the lookup no longer checks the current
# directory or a compiled-in source path; without this, a missing user file falls back to the
# installed defaults in ~/.local/share/kajo/defaults, /usr/local/share/kajo/defaults, /usr/share/kajo/defaults,
# and finally to the compiled defaults, which the test suite keeps identical to data/defaults/*.toml)
KAJO_DEFAULTS_DIR=$PWD/data/defaults ./builddir/kajo
```

---

## 3. IPC Protocol Reference

### A. Kajo Shell Socket (`$XDG_RUNTIME_DIR/kajo.sock`)
Line-delimited UTF-8 commands (`<command>\n`) sent by `kajo <flag>` or `kajo-settings`:

| Command | Aliases | Action |
| :--- | :--- | :--- |
| `launcher-toggle` | `toggle-launcher` | Toggles the application launcher overlay. |
| `launcher-open` | — | Opens the application launcher overlay. |
| `launcher-close` | — | Closes the application launcher overlay. |
| `lock` | `lock-session` | Activates the `ext-session-lock-v1` PAM lock screen. |
| `screensaver` | `start-screensaver` | Activates the fullscreen Metro screen saver overlay. |
| `reload-config` | — | Reloads `~/.config/kajo/shell.toml` (plus `conf.d/*.toml`) and reconciles panel geometry, idle timers, and active widgets in-place. |
| `reload-theme` | — | Reloads `style.css` and `~/.config/kajo/theme-override.css` across all surfaces. |
| `volume-up` | `volume+` | Increases default audio sink volume by 5% + shows OSD. |
| `volume-down` | `volume-` | Decreases default audio sink volume by 5% + shows OSD. |
| `volume-mute` | `volume-toggle` | Toggles default audio sink mute + shows OSD. |
| `brightness-up` | `brightness+` | Increases backlight brightness by 5% + shows OSD. |
| `brightness-down` | `brightness-` | Decreases backlight brightness by 5% + shows OSD. |
| `toggle-osk` | `osk-toggle` | Toggles the on-screen virtual keyboard (`ShellOSK`). |
| `show-osk` | `osk-open` | Shows the on-screen virtual keyboard. |
| `hide-osk` | `osk-close` | Hides the on-screen virtual keyboard. |

### B. `greetd` Socket (`$GREETD_SOCK`)
Binary length-prefixed framing (`uint32_t` native-endian length + UTF-8 JSON payload) implemented in `src/greeter/greetd_ipc.c`:
1. `{"type": "create_session", "username": "<user>"}`
2. `{"type": "post_auth_message_response", "response": "<password>"}`
3. `{"type": "start_session", "cmd": ["..."], "env": ["..."]}` (or `{"type": "cancel_session"}` on failure).

### C. Kajo Compositor Socket (`$XDG_RUNTIME_DIR/kajo-comp.sock` / `$KAJO_COMP_SOCKET`)
Line-delimited UTF-8 JSON requests (`<json>\n`) implemented in `src/comp/comp_ipc.c` and consumed by `src/compositor/{niri.c,kajo_comp_ipc.c}` (full specification in [`docs/spec_kajo_comp.md`](docs/spec_kajo_comp.md) §5.3):
- **Queries**: `"Version"`, `"Outputs"`, `"Workspaces"`, `"Windows"`, `"FocusedWindow"`, `"FocusedOutput"`, `"KeyboardLayouts"` $\rightarrow$ returns `{"Ok": {"<Variant>": ...}}`.
- **Event Stream**: `"EventStream"` $\rightarrow$ returns `{"Ok": "Handled"}` followed by an initial snapshot (`WorkspacesChanged`, `WindowsChanged`, `KeyboardLayoutsChanged`) and live incremental events (`WindowOpenedOrChanged`, `WindowClosed`, `WindowFocusChanged`, `WorkspaceActivated`, `OutputsChanged`, `KeyboardLayoutSwitched`, `ConfigLoaded`).
- **Actions**: `{"Action": {"<ActionName>": {<args>}}}` (including `FocusColumnLeft`/`Right`, `ConsumeIntoColumn`, `ExpelFromColumn`, `ToggleColumnTabbedDisplay`, `ToggleWindowFloating`, `ToggleOverview`, `FocusWindow`, `FocusWorkspace`, `SwitchLayout`, `SetOutputConfig`, `SetLayoutConfig`, `ReloadConfig`, `DpmsOn`/`DpmsOff`, `ConfirmQuit`) $\rightarrow$ returns `{"Ok": "Handled"}` or `{"Err": {"msg": "..."}}`.

---

## 4. How to Add a New Panel Widget

1. **Create `src/widgets/my_widget.c`**:
   Every `ShellWidgetClass` **must** initialize both `.id` and `.name` (Rule #7):
   ```c
   #include "widget.h"

   const ShellWidgetClass my_widget_class = {
       .id      = "my-widget",
       .name    = "My Widget",
       .create  = my_widget_create,
       .destroy = my_widget_destroy,
       .get_widget = my_widget_get_widget,
       .enable  = my_widget_enable,
       .disable = my_widget_disable,
   };
   ```
2. **Register in `src/widgets/registry.c`** and add `'src/widgets/my_widget.c'` to `sources` and `widget_sources` in `meson.build`.

---

## 5. Strict Coding, Resource & Security Standards

1. **No Mock Data in UI**: All Wi-Fi APs, Bluetooth devices, PipeWire sinks/sources/streams, UPower batteries, compositor outputs (`kajo-comp` & Niri), and system users/sessions must query live system interfaces.
2. **Popout-Gated Resource Architecture**: PulseAudio monitor streams (`@DEFAULT_MONITOR@`) must start corked (`PA_STREAM_START_CORKED`), uncork on popover `map`, and re-cork on popover `closed`/`unmap`. High-frequency timers (30 FPS FFT) must be removed when unmapped so idle background CPU stays $<0.05\%$.
3. **Credential & Lock/Greeter Hardening**:
   - Never leave plaintext passwords in `GtkPasswordEntry` while asynchronous PAM or `greetd` verification is in flight—copy, clear the widget buffer immediately, reset `show-peek-icon` (`FALSE` $\rightarrow$ `TRUE`) so visibility returns to masked mode, and scrub temporary buffers with `explicit_bzero()`.
   - Never pass passwords through `JsonBuilder` / `JsonGenerator` (which allocate unscrubbed heap copies).
   - Always disable GTK interactive debugging (`gtk_window_set_interactive_debugging(FALSE)`) on lock and greeter surfaces, and set `prctl(PR_SET_DUMPABLE, 0)` in `kajo-greeter`.
4. **Autohide Wayland Surface Visibility**: Never set `opacity: 0` on `#panel-container.autohide-hidden` in `style.css` (GTK4 skips rendering nodes with `opacity: 0`, which prevents Wayland surface buffer commits and breaks pointer enter events on the 2px trigger strip).

---

## 6. Visual Inspection & UI Debugging

Compiling and unit tests do not catch layout, CSS or contrast bugs. Every UI change must be **rendered and compared with `docs/ui-gallery.html`** before it is called done.

### 6.1 Headless screenshots (`scripts/ui-shot.sh`)
Renders a Kajo app in a nested `cage` compositor on wlroots' headless backend (its own Wayland socket, 1280×720 output) and captures it with `grim`. Needs `cage` and `grim`; nothing appears on your desktop.

```bash
meson compile -C builddir
scripts/ui-shot.sh -o /tmp/ide.png builddir/kajo-settings --page ide      # one settings page
scripts/ui-shot.sh -o /tmp/ide-editor.png builddir/kajo-ide src/ide/ide_window.c
scripts/ui-shot.sh -o /tmp/files.png builddir/kajo-files ~/Downloads
scripts/ui-shot.sh -d 6 -o /tmp/p.png builddir/kajo-player some.mkv       # -d: seconds to wait
scripts/ui-shot.sh -d 4 -o /tmp/web.png builddir/kajo-web --no-hw-accel --private kajo://newtab
scripts/ui-shot.sh -d 2.5 -o /tmp/viewer.png builddir/kajo-viewer --preview-mode pdf
scripts/ui-shot.sh -o /tmp/amiga.png builddir/kajo-amiga --preview-mode project
```

The script is isolated on purpose: private `XDG_RUNTIME_DIR`, `KAJO_COMP_SOCKET`/`NIRI_SOCKET`/`WAYLAND_DISPLAY`/`DISPLAY` unset (compositor actions and `kajo` IPC can never reach your real session), throwaway **copies** of `~/.config/kajo` and `~/.local/share/kajo`, and the working tree's `style.css` copied over the CSS so you see your changes (`-k` keeps your installed CSS). It refuses to run the `kajo` shell. The D-Bus buses are your real ones, so pages read live state (Wi-Fi list, paired devices) but nothing is clicked. Do not wrap it in `dbus-run-session` (it activates your installed services and leaves FUSE mounts behind).

Limits: the output is fixed at 1280×720 and there is no input, so only the top of long/scrolling pages is visible and dialogs/popovers that need a click cannot be opened. For those, review the Blueprint/C code and test in a real session. Log lines such as `Gtk-CRITICAL` are echoed after the capture; treat any as a bug.

### 6.2 How to analyze a screenshot
Open the PNG (image viewer, or an AI agent reading the file) and crop/zoom for detail: `python3 -c "from PIL import Image; Image.open('/tmp/x.png').crop((420,150,1260,310)).resize((1680,320)).save('/tmp/crop.png')"`. Check, against the gallery:

| Check | What a deviation looks like |
| :--- | :--- |
| **Control type** | A tile/button/dropdown standing in for a switch, toggle card or segmented group (see §6.3) |
| **Geometry** | Rounded corners (only the OSK keycap may have 3px), double borders, a dropdown with an inner darker box |
| **Alignment** | Slider/dropdown columns starting at different x per row; labels floating above neighbours; readouts in different styles |
| **Overflow** | Right-hand content clipped at the viewport edge (also test at the default 960×640 window) |
| **Contrast/state** | Subtitle text unreadable on an accent fill; no visible difference between on/off/disabled |
| **Tokens** | Colours that don't match `@metro-*` roles; `Inter`/proportional text where Fira Code is required |
| **Fonts** | Preview text in a proportional font: the requested family is not installed and the code used a bare family name instead of `shell_ide_font_stack()` |

`fc-match "Fira Code"` shows what a family really resolves to. Validate CSS without a display:
`python3 -c "import gi;gi.require_version('Gtk','4.0');from gi.repository import Gtk;p=Gtk.CssProvider();p.connect('parsing-error',lambda *a:print(a[2].message));p.load_from_path('data/defaults/style.css')"` (no output = 0 errors).

On a real session, `GTK_DEBUG=interactive kajo-settings` opens the GTK inspector to read computed CSS nodes and `G_MESSAGES_DEBUG=all` shows GLib debug output.

### 6.3 UI controls: which one, and how
Specimens: `docs/ui-gallery.html` §04–§06. Rules: `docs/design_system.md` §4.3. Pick by what is being set:

| Control | Use for | Create it with |
| :--- | :--- | :--- |
| **Switch row** | Plain on/off preference whose title/subtitle say everything (mute, word wrap, lock on suspend) | `create_action_row(icon, title, subtitle, gtk_switch_new())` |
| **Toggle card** | A feature with a status line, an *unsupported* state or its own sub-settings (VRR, Autohide) | `create_toggle_card(icon, title, subtitle, active)`; read `gtk_toggle_button_get_active()`, react to `"toggled"`, update text with `toggle_card_set_subtitle()` |
| **Segmented group** | 2–4 short mutually exclusive choices (Top/Bottom, ICON-ONLY/TEXT-ONLY/FULL, 2/4/8) | `create_segmented_group(labels, selected)`; `segmented_group_connect/get_selected/set_selected` |
| **Dropdown** | Longer lists (timeouts, shaders, devices) | `create_string_dropdown(items)` or `DropDown` in Blueprint |

The **toggle card** (`.toggle-card`, shared with the panel's Control Center quick tiles) shows state with a 4px left indicator bar: dim `@metro-border` when off, lit `@metro-accent` when on, with only a faint tint on the body so text keeps its contrast; disabled = 45% opacity with the reason in the subtitle. Example:

```c
GtkWidget *vrr = create_toggle_card("display-symbolic", "Variable Refresh Rate (VRR)",
                                    available ? "Adaptive Sync Disabled" : "Unsupported by this output", active);
gtk_widget_set_sensitive(vrr, available);
g_signal_connect(vrr, "toggled", G_CALLBACK(on_vrr_toggled), NULL);   /* update the subtitle in the handler */
```

Adding a new component = implement the helper, add CSS in `data/defaults/style.css` (using tokens), add a specimen with usage notes to `docs/ui-gallery.html`, add the rule to `docs/design_system.md`, render it with `scripts/ui-shot.sh`, then sync the CSS (AGENTS.md §3).

---

## 7. Code Analysis for Bad Practices

Layered, cheapest first. Treat tool output as leads and confirm each finding by reading the code.

| Tool | Command | Finds | Notes |
| :--- | :--- | :--- | :--- |
| Normal build | `meson compile -C builddir` | Compiler errors/warnings (`-Wall -Wextra`) | Must be 0 warnings |
| ASan + UBSan | `scripts/asan-test.sh` | Use-after-free, overflows, UB (found the `scheme_id` UAF) | Leak reports from fontconfig/pango caches are noise; `ASAN_OPTIONS=detect_leaks=1` to see them |
| Extra warnings | `scripts/audit.sh warnings` | `-Wshadow -Wformat=2 -Wnull-dereference -Wduplicated-cond -Wlogical-op -Wcast-qual -Wstrict-prototypes` | `-Wcast-qual` on sort comparators is benign |
| Static analyzer | `scripts/audit.sh tidy` | clang-analyzer: null derefs, dead stores, stream misuse (found `if (x) {…}` followed by an unconditional `x->…`) | False positives: `g_autofree` (reported as leak), flag-enum casts, `sizeof(*ptr)` in `g_new0` |
| Function/file size | `scripts/audit.sh sizes` | Split candidates (> ~150-line functions, > ~1500-line files) | Heuristic parser |
| Duplication | `scripts/audit.sh dups` | Copy-pasted 8-line windows grouped by file pair | Whole re-implemented subsystems are not exact clones: grep for `pa_context_connect`, `kajo.sock`, `poppler_page_render` too |
| UI-thread blocking | `scripts/audit.sh blocking` | `g_spawn_sync`, `*_call_sync`, `g_bus_get_sync` | Each hit is a potential freeze; prefer `GSubprocess`/async D-Bus |
| Callback lifetimes | `scripts/audit.sh lifetimes` | Async calls with a NULL cancellable and a raw user_data | Hits that pass a `GWeakRef`/ctx struct are fine |
| Colour drift | `scripts/audit.sh colors` | Raw hex literals that should be `@metro-*` tokens | |

Manual techniques that paid off:
- **Probe external protocols with a harmless equivalent.** To learn whether `{"Action":"X"}` is valid, send an action with the same shape but no visible effect (e.g. `ToggleWindowUrgent` on a bogus id) with a short Python socket script and read the `{"Ok"|"Err"}` reply. Never send an action that changes the live session.
- **Mutation-check new tests.** Re-introduce the bug in a scratch copy (e.g. the old `"ToggleWindowFloating"` string) and confirm the test fails; a regression test that cannot fail is worthless.
- **Check what a family/format really resolves to** (`fc-match`, `file`, a Pango font map load) instead of assuming the name works.
- **Compare claims with code.** `rg` the README/manual feature claims against `src/` (e.g. spawn of a language server, a config key) before trusting documentation.
- **Audit ownership by pattern.** `rg "g_free\(.*\);\s*\n.*= g_strdup\("` style aliasing, `->pa_ctx` style raw pointers captured by callbacks, `static` helpers copied into several files.
- `meson test -C builddir --print-errorlogs` for failures; `G_DEBUG=fatal-warnings` makes any GLib/GTK warning abort a test under a debugger.

Recommended loop for a risky change: `audit.sh` leads → fix → `meson compile && meson test` → `scripts/asan-test.sh` → `scripts/ui-shot.sh` (for UI) → docs/gallery updated in the same commit.
