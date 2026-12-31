# Kajo System Monitor Specification (`kajo-monitor`, `org.kajo.Monitor`)

Companion full-window process manager and live hardware telemetry utility for the Kajo Desktop Suite, designed in the **Option A (Task Manager-style)** 2-tab layout (`PROCESSES | PERFORMANCE`) and adhering to the `0px` Aero + Metro design system (`docs/design_system.md`).

---

## 1. Architecture (`src/monitor/`)

| File | Responsibility |
| :--- | :--- |
| `monitor_sys.h/c` | GTK-free Linux `/proc` + `/sys` telemetry collector (`MonitorCollector`, `MonitorSnapshot`), 60-sample fixed `MonitorRing`, systemd cgroup unit parser (`monitor_parse_cgroup_unit()`), on-demand per-PID inspector (`exe`, `cwd`, `cmdline`, `smaps_rollup` PSS/Swap, `fd` count, `io`), and `kill()` / `setpriority()` wrappers. Accepts custom `proc_root` / `sys_root` for deterministic unit tests. |
| `monitor_graph.h/c` | Reusable Cairo `GtkDrawingArea` rolling chart supporting up to 3 layered `MonitorRing` series, fixed or auto Y-max, subtle grid lines, and pointer hover crosshair callbacks. Zero frame-clock animations; redraws only on sample ticks or hover changes. |
| `monitor_window.h/c` | `KajoMonitorWindow` (`GtkApplicationWindow`), `KajoResponsiveController` (`KAJO_FOOTPRINT_A`), single-row `36px` `.kajo-header-bar`, `24px` `.kajo-status-bar`, map-gated timer, single-flight `GTask` + `KajoAliveToken` + `GCancellable` async sampling, and global keyboard shortcuts. |
| `monitor_procs.c` | `PROCESSES` tab: `GtkColumnView` + `GListStore` virtualized table with `APPS`/`USER`/`ALL` scope, `TREE`/`FLAT` systemd unit grouping, `kajo_match` live filter, sortable columns with heat-tinted CPU/Memory cells, inline urgent confirm banner, and collapsible `Ctrl+I` Process Inspector drawer. |
| `monitor_perf.c` | `PERFORMANCE` tab: left sparkline selector rail (flips to horizontal strip at `M`/`S`) and 6 detail pages (`CPU` with `OVERALL`/`LOGICAL` toggle, `MEMORY & ZRAM` stacked composition bar, `GPU`, `DISK & STORAGE`, `NETWORK`, `THERMALS & POWER`). |
| `main.c` | Standalone `GtkApplication` (`org.kajo.Monitor`, `--tab processes|performance`, `--column-width PX`), initialized via `kajo_app_init_theme()`. |

---

## 2. Honesty & Resource Discipline

- **Zero Fake Metrics:** GPU busy/VRAM/clock/temperature, RAPL package power, fan RPM, and battery telemetry display `N/A` whenever the host kernel/sysfs does not expose them.
- **Zero Main-Loop Blocking:** All `/proc` and `/sys` sweeps run on a single-flight `GTask` worker thread with pending-sample coalescing.
- **Map-Gated Sampling:** The refresh timer (`1s` / `2s` / `5s`) runs only while the window is mapped and unpaused (`Space`).
- **Panel Companion:** The `cpu-mem` panel popover exposes a compact `MONITOR ↗` button launching `kajo-monitor` via `kajo_spawn_detached_argv()`.

---

## 3. Keyboard Shortcuts

- `1` / `2` — Switch between `PROCESSES` and `PERFORMANCE`
- `Ctrl+F` / `/` — Focus process filter
- `Ctrl+B` — Toggle `PERFORMANCE` metric rail
- `Ctrl+I` — Toggle Process Inspector drawer
- `Space` — Pause / resume sampling
- `Delete` / `Shift+Delete` — Prompt `SIGTERM` / `SIGKILL` (inline banner)
- `Esc` — Cancel confirm, close inspector, or clear filter
- `F1` / `?` — Keyboard shortcuts dialog
- `Ctrl+Q` — Quit
