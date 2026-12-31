# Kajo "Aero + Metro" Unified UI Design System & Style Guide (`docs/design_system.md`)

**Status:** Authoritative Single Source of Truth (v2)  
**Applies To:** `kajo` (`org.kajo.shell`), `kajo-settings` (`org.kajo.Settings`), `kajo-files` (`org.kajo.Files`), `kajo-player` (`org.kajo.Player`), `kajo-mod` (`org.kajo.Mod`), `kajo-web` (`org.kajo.Web`), `kajo-viewer` (`org.kajo.Viewer`), `kajo-ide` (`org.kajo.IDE`), `kajo-amiga` (`org.kajo.Amiga`), `kajo-greeter` (`org.kajo.greeter`), and future Kajo applications  
**Interactive Reference:** [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html)  
**Master Stylesheet:** [`data/defaults/style.css`](file:///home/mikolas/src/Kajo/data/defaults/style.css) ([`00-tokens.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/00-tokens.css), [`05-chrome.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/05-chrome.css))

---

## 1. Design Philosophy & Non-Negotiable Invariants

The Kajo Desktop Suite blends **Windows 8/10 Metro** (sharp `0px` geometry, high-contrast typographic hierarchy, live accent framing, technical badges) with **Windows Aero Glass / OLED Dark Discipline** (deep `#101010`–`#1a1a1a` layered surfaces, translucent panel/OSD surfaces, sub-0.05% idle resource usage). Every application in the suite **MUST** obey these invariants:

1. **Zero Corner Radius (`0px`):** All windows, cards, popovers, buttons, inputs, dropdowns, sliders, and levelbars use `border-radius: 0px` (sole exception: `3px` keycap radius on `window.osk-window button.osk-key`).
2. **Uniform `1px solid @metro-accent` Window Framing:** All top-level windows and popovers are framed by a symmetric `1px solid @metro-accent` border (never asymmetric `border-top: 3px`; previous 3px top accents on IDE/Amiga are deprecated). Internal cards, rows, and inputs use `1px solid @metro-border`, lighting up to `@metro-accent` on `:hover`, `:focus-within`, `.active`, or `:selected`.
3. **Token-Only Colors:** Every background, border, text color, and semantic highlight comes from the `@metro-*` tokens in [`00-tokens.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/00-tokens.css). Raw hex literals outside `00-tokens.css` are forbidden in new or touched rules.
4. **Cross-Engine Token & Metric Parity:** GTK4 (`00-tokens.css` + `src/theme.c`), Chromium/CEF HTML chrome (`src/web_cef/cef_chrome_state.cc`), and `docs/ui-gallery.html` MUST expose identical default color values and surface steps.
5. **Same Controls, Same Pixels, Same Position, Same Keys:** Shared chrome primitives live in [`05-chrome.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/05-chrome.css) (`window.kajo-window`, `.kajo-header-bar`, `.kajo-ribbon`, `.kajo-find-bar`, `.kajo-find-tag`, `.kajo-status-bar`, `.kajo-muted-hint`, `button.kajo-tool-btn`, `button.kajo-btn-primary`, `button.kajo-btn-danger`, `button.kajo-close-btn`, `.kajo-seg-group`, `button.kajo-seg-btn:checked`, `searchentry.kajo-search-entry`). Apps must not invent per-app header button sizes, status bar heights, or conflicting shortcuts for shared actions.

---

## 2. Color, Surface & Geometry Tokens

### 2.1 Color & Surface Elevation Ladder (`00-tokens.css`)

| GTK4 `@define-color` Token | CSS Variable (`kajo-web` / `ui-gallery.html`) | Default Value | Role |
| :--- | :--- | :--- | :--- |
| `@metro-surface-0` | `--metro-surface-0` / `--surface-tier-0` | `#101010` | Recessed canvas: code editor canvas, media/document well, file grid well |
| `@metro-surface-1` | `--metro-surface-1` | `#121212` | Recessed secondary surface: opaque search inputs, header entries, icon wells |
| `@metro-surface-bg` | `--metro-surface-bg` / `--surface-tier-1` | `#141414` | Primary standalone window and sidebar background |
| `@metro-surface-2` | `--metro-surface-2` / `--surface-tier-2` | `#161616` | Secondary action ribbon, find bar, status bar, and group box |
| `@metro-surface-3` | `--metro-surface-3` / `--surface-tier-3` | `#181818` | Top window header bar, popover body, list row, inline banner, table header |
| `@metro-surface-4` | `--metro-surface-4` / `--surface-tier-4` | `#1a1a1a` | Interactive button, tile card, form entry, and section card surface |
| `@metro-surface-hover` | `--metro-surface-hover` / `--surface-hover` | `#222222` | Hovered button, row, or card surface |
| `@metro-surface-active` | `--metro-surface-active` / `--surface-active` | `#282828` | Pressed / active neutral surface |
| `@metro-panel-bg` | `--metro-panel-bg` | `rgba(18, 18, 18, 0.58)` | Top/bottom panel surface over compositor backdrop glass |
| `@metro-panel-chip` | `--metro-panel-chip` | `rgba(255, 255, 255, 0.0)` | Optional subtle panel widget chip backing (`widget_chip_opacity`) |
| `@metro-glass-bg` | `--metro-glass-bg` | `rgba(18, 18, 18, 0.62)` | Popover, launcher, OSD, notification, and OSK glass surface |
| `@metro-glass-well` | `--metro-glass-well` | `rgba(0, 0, 0, 0.24)` | Recessed code preview, media well, and special key inside glass |
| `@metro-glass-header` | `--metro-glass-header` | `rgba(255, 255, 255, 0.035)` | Translucent popover Zone 1 header and Zone 3 footer band |
| `@metro-glass-control` | `--metro-glass-control` | `rgba(255, 255, 255, 0.065)` | Translucent button, quick tile, row, input, and badge on glass |
| `@metro-glass-hover` | `--metro-glass-hover` | `rgba(255, 255, 255, 0.13)` | Translucent hover glaze on glass controls and panel chips |
| `@metro-glass-border` | `--metro-glass-border` | `rgba(255, 255, 255, 0.10)` | Specular `1px` inner border on glass controls, panel edge, and dividers |
| `@metro-border-subtle` | `--metro-border-subtle` / `--border-subtle` | `#242424` | Inner divider / low-contrast hairline (settings rows, counter strips, splitters) |
| `@metro-border` | `--metro-border` / `--border-struct` | `#2b2b2b` | Structural `1px` divider and inactive control border |
| `@metro-border-strong` | `--metro-border-strong` / `--border-input` | `#333333` | Elevated input and search-bar border |
| `@metro-fg-primary` | `--metro-fg-primary` / `--text-primary` | `#ffffff` | Primary text and active icon foreground |
| `@metro-fg-bright` | `--metro-fg-bright` | `#f0f0f0` | High-contrast body text |
| `@metro-fg-soft` | `--metro-fg-soft` | `#e0e0e0` | Card headings & button labels |
| `@metro-fg-body` | `--metro-fg-body` | `#cccccc` | Standard body/code label |
| `@metro-fg-secondary` | `--metro-fg-secondary` | `#a0a0a0` | Secondary subtitles, metadata, and inactive icons |
| `@metro-fg-muted` | `--metro-fg-muted` | `#999999` | Muted metadata labels |
| `@metro-fg-dim` | `--metro-fg-dim` / `--text-muted` | `#888888` | Dim captions, counter keys, and line locations |
| `@metro-fg-disabled` | `--metro-fg-disabled` / `--text-disabled` | `#666666` | Disabled text & inert labels |
| `@metro-accent` | `--metro-accent` | `#0078d4` | Primary active accent (overridden live from `00-accent.css`) |
| `@metro-accent-hover` | `--metro-accent-hover` | `#1084d8` | Hovered primary accent fill |
| `@metro-urgent` | `--metro-urgent` | `#e81123` | Destructive fills/borders, critical indicators, window close hover |
| `@metro-urgent-text` | `--metro-urgent-text` | `#ff6b6b` | Error / danger **text** on dark surfaces (readable red) |
| `@metro-urgent-bg` | `--metro-urgent-bg` | `#1f1214` | Destructive inline banner surface |
| `@metro-urgent-border` | `--metro-urgent-border` | `#4a1c20` | Destructive inline banner hairline |
| `@metro-warning` | `--metro-warning` | `#ff8c00` | Warning banners, VU meter high zone, modified indicators |
| `@metro-success` | `--metro-success` | `#10893e` | Connected/mounted/running accent fill & border |
| `@metro-success-text` | `--metro-success-text` | `#73c991` | Success / diff-added **text** on dark surfaces |
| `@metro-telemetry` | `--metro-telemetry` | `#00d8f0` | FFT spectrum bars, PAM verifying state, live telemetry metrics |
| `@metro-magenta` | `--metro-magenta` | `#b4009e` | Private mode, AI agent, DIFF lens, select-mode state |

**Live Surface & Glass Token Generation (`theme.toml` → `~/.config/kajo/style.d/00-accent.css`):** `kajo-settings → Theme` exposes 4 curated surface presets (**Aero Charcoal**, **OLED Pitch**, **Frosted Clear**, **Nord Slate**) and live sliders (`glass_tint`, `panel_opacity`, `glass_opacity`, `glass_control_contrast`, `widget_chip_opacity`, `accent_glass_tint`, `surface_base`, `surface_contrast`, `border_opacity`, `secondary_fg_contrast`, `ui_font_family`, and the 4 font size tiers). On startup and save, `shell_theme_sync_from_theme_cfg()` regenerates `00-accent.css` to override `@metro-surface-*` (`0`/`1`/`bg`/`2`/`3`/`4`/`hover`/`active`), `@metro-panel-*`, `@metro-glass-*`, `@metro-border*`, and `@metro-fg-{secondary,muted,dim,disabled}` across all GTK4 apps, while `kajo-web` generates its matching CSS variables in `cef_chrome_state.cc`.

### 2.2 Canonical Geometry & Spacing Metrics (`05-chrome.css`)

| Element | Canonical Class | Height / Size | Padding | Surface / Border |
| :--- | :--- | :--- | :--- | :--- |
| **Window Frame** | `window.kajo-window` | `border-radius: 0px` | `0` | `@metro-surface-bg` / `1px solid @metro-accent` (symmetric) |
| **Header Bar** | `.kajo-header-bar` | `min-height: 36px` | `4px 10px` (`4px 6px` on `.col-m`/`.col-s`) | `@metro-surface-3` / `border-bottom: 1px solid @metro-border` |
| **Action Ribbon / Find Bar** | `.kajo-ribbon`, `.kajo-find-bar` | `min-height: 32px` | `4px 10px` (`4px 6px` on `.col-m`/`.col-s`) | `@metro-surface-2` / `border-bottom: 1px solid @metro-border` |
| **Footer Status Bar** | `.kajo-status-bar` | `min-height: 24px` | `2px 10px` | `@metro-surface-2` / `border-top: 1px solid @metro-border` |
| **Toolbar Button** | `button.kajo-tool-btn` | `min-width: 26px; min-height: 26px` | `2px 8px` | `@metro-surface-4` / `1px solid @metro-border` |
| **Dense Toolbar Button** | `button.kajo-tool-btn.compact` | `min-width: 22px; min-height: 22px` | `1px 6px` | `@metro-surface-4` / `1px solid @metro-border` |
| **Primary CTA Button** | `button.kajo-btn-primary` | `min-height: 26px` | `2px 12px` | `@metro-accent` / `1px solid @metro-accent` |
| **Danger Button** | `button.kajo-btn-danger` | `min-height: 26px` | `2px 10px` | `@metro-surface-4` / `1px solid @metro-urgent` (`@metro-urgent` fill on `:hover`) |
| **Window Close Button** | `button.kajo-close-btn` | `min-width: 26px; min-height: 26px` | `0 6px` | Transparent / borderless (`@metro-urgent` bg + `#ffffff` on `:hover`) |
| **Segmented Toggle** | `.kajo-seg-group` + `button.kajo-seg-btn` | `min-height: 22px` | `2px 8px` | `@metro-surface-0` / `1px solid @metro-border-strong` (`@metro-accent` active) |
| **Overflow Menu Trigger** | `menubutton.kajo-overflow-btn` | `min-width: 26px; min-height: 26px` | `2px 6px` | `@metro-surface-4` / `1px solid @metro-border` (`⋯`, reveals `P3` overflow on `.col-s`) |
| **Mode Tab** | `.kajo-mode-tabs` + `button.kajo-mode-tab` | `min-height: 32px` | `0 10px` (`0 6px` on `.col-m`/`.col-s`) | `@metro-surface-3` + `2px solid @metro-accent` bottom bar when active |
| **Header / Ribbon Search Entry** | `searchentry.kajo-search-entry` | `min-height: 26px` | `2px 8px` | `@metro-surface-1` / `1px solid @metro-border-strong` (`@metro-accent` focus) |
| **Form Entry** | `window.kajo-window entry` | `min-height: 30px` | `5px 10px` | `@metro-surface-4` / `1px solid @metro-border-strong` |
| **Sidebar** | `.kajo-sidebar` | `220px` full / `46px` rail | `0` | `@metro-surface-bg` / `border-right: 1px solid @metro-border` |
| **Split Paned Separator** | `.kajo-paned > separator` | `2px` | `0` | `@metro-border-subtle` (`@metro-accent` on `:hover` / `:active`) |
| **Inline Banner** | `.kajo-inline-banner` | auto | `8px 12px` | `@metro-surface-3` / `border-left: 3px solid @metro-accent` (`.warn` / `.urgent`) |

---

## 3. Typography & Configurable Font Category Sizes

Kajo enforces `"Fira Code", "FiraCode Nerd Font", monospace` globally (`00-tokens.css`, overridden dynamically if `ui_font_family` is set in `theme.toml`) and exposes **4 independent Font Category Size sliders** in `kajo-settings → Theme` emitted by `shell_theme_write_override_css()` in [`src/theme.c`](file:///home/mikolas/src/Kajo/src/theme.c):

| Category Key (`theme.toml`) | Default (`px`) | Range (`px`) | Canonical Classes & Suite Selectors |
| :--- | :--- | :--- | :--- |
| `ui_font_size_px` (**Primary Body & Row Titles**) | `14px` | `11–20px` | `window.kajo-window`, `.kajo-text-body`, `searchentry.kajo-search-entry`, `entry.kajo-entry`, `.row-title`, `.sidebar-label`, `.navigation-sidebar row`, `.files-list-name`, `.files-tile-title`, `entry`, `dropdown > button`, `.shell-widget`, `.shell-osd-label` |
| `font_heading_size_px` (**Section & Window Headers**) | `13px` | `10–18px` | `.kajo-header-title`, `.kajo-text-heading`, `.settings-header-title`, `.shell-popover-title`, `.heading`, `.settings-section-title`, `.sidebar-category-header`, `.mod-track-title`, `.web-brand-mark` |
| `font_subtitle_size_px` (**Subtitles, Buttons & Metadata**) | `12px` | `10–18px` | `.kajo-text-sub`, `button.kajo-tool-btn`, `button.kajo-btn-primary`, `button.kajo-btn-danger`, `button.kajo-mode-tab`, `.row-subtitle`, `.dim-label`, `.shell-popover-subtitle`, `window.shell-settings-window button`, `button.files-nav-btn`, `button.viewer-tool-btn`, `button.ide-toolbar-btn`, `button.mod-mode-tab`, `.files-breadcrumb-btn` |
| `font_badge_size_px` (**Technical Badges, Status Bars & Micro Labels**) | `11px` | `9–16px` | `.kajo-badge`, `.kajo-text-badge`, `.kajo-status-bar`, `button.kajo-seg-btn`, `.shell-popover-badge`, `button.viewer-seg-btn`, `.viewer-status-strip`, `.ide-status-bar`, `.mod-status-bar`, `.amiga-status-bar`, `.files-ctx-shortcut`, `button.files-col-header-btn` |

Note: Font sizes defined inside base stylesheets act as defaults before `00-accent.css` loads or in standalone tests; **every interactive chrome/text class MUST appear in `src/theme.c`** so the user's `theme.toml` sliders scale the entire suite uniformly.

---

## 4. Canonical Window Chrome & Component Primitives

### 4.1 Window Chrome, Header Slot Order & Responsive Tiers
Every standalone Kajo window (`window.kajo-window`) uses the exact 3-zone vertical stack (`root_vbox`, `spacing = 0`):

1. **Zone 1 — Header Bar (`.kajo-header-bar` wrapped in `GtkWindowHandle`):**
   - **Left Slot (Navigation & Identity):** Optional sidebar toggle (`☰`), uppercase `.kajo-header-title`, optional compact nav cluster (`← → ↑ ↻`), and optional live context `.kajo-badge`.
   - **Center Slot (Context / Mode / Search — `hexpand: TRUE`):** Active path breadcrumb / document filename / mode tabs (`.kajo-mode-tabs`) / centered `GtkSearchEntry` (for filter-driven browsers like Settings & Files).
   - **Right Slot (Actions & Window Controls — fixed order right-aligned):** Domain primary CTA (`.kajo-btn-primary`), secondary pane/drawer toggles (`.kajo-tool-btn`), **`[🗗 FLOAT / TILE]`** (`.kajo-tool-btn`, calling `niri_toggle_window_floating()`), and **`[✕]`** (`.kajo-close-btn`, **ALWAYS** rightmost).
2. **Zone 2 — Optional Action Ribbon (`.kajo-ribbon`), Find Bar (`.kajo-find-bar`), & Workspace Canvas:**
   - Optional secondary contextual bar (`32px`, `@metro-surface-2`) and main workspace container (`hexpand/vexpand: TRUE`).
3. **Zone 3 — Footer Status Bar (`.kajo-status-bar`):**
   - Docked `24px` bottom telemetry bar (`@metro-surface-2`, `border-top: 1px solid @metro-border`) holding left state/mode badge, center transient status / active operation progress, and right cursor/selection/time metrics.

#### 4.1.1 Column-Width Scalability, Footprint Classes & Priority Reflow (`S` / `M` / `L` / `XL`, `P0`–`P4`)

Breakpoints anchor directly to `comp.toml` tiling column presets (`[0.33333, 0.5, 0.66667]` + `1.0`) across both laptop (`1440px` / `1920px`) and ultrawide (`3440px` / `3840px`) displays. Every GTK app MUST guarantee **`min-width <= 460px`** so transient shrinks never clip headers or add horizontal header scrollbars:

| Tier | Window Class | Width Range | Typical Compositor Column Context | Mandatory Structural Layout |
| :--- | :--- | :--- | :--- | :--- |
| **`S` (Narrow)** | `.col-s` *(+ legacy `.narrow-col`)* | `460px – 639px` | `1/3` laptop (`~474px`), `1/3` FHD (`~632px`) | Single-pane canvas; `P2` sidebars behind `☰`/`46px` rail; wide `P1` search collapses to `⌕`; `P3` extras move into `.kajo-overflow-btn` (`⋯`); horizontal splits forbidden. |
| **`M` (Half / Companion)** | `.col-m` *(+ legacy `.compact-hdr`)* | `640px – 959px` | `1/2` laptop (`~714px`), `1/2` FHD (`~952px`) | Compact `4px 6px` header (`🗗 FLOAT / TILE` → `🗗`); max 2 panes; splits use **vertical** stacking (`>= 600px`); Class C apps enter **Focus Editor Mode**; `P4` hints & secondary table columns shed. |
| **`L` (Primary Work)** | `.col-l` *(default)* | `960px – 1399px` | `2/3`–`3/4` laptop (`~954–1074px`), `1/3` UW (`~1140px`), `2/3` FHD (`~1272px`) | Full `.kajo-header-title` and full button labels; horizontal 2-pane splits + docked sidebar enabled; inspector drawer available on demand (`Ctrl+I`). |
| **`XL` (Studio / Wide)** | `.col-xl` | `>= 1400px` | Fullscreen laptop (`1440px+`), `1/2`–`2/3` ultrawide (`~1712–2286px`) | Full multi-pane studio layout (3-pane IDE + inspector, 2-column Bento grid, all metadata columns). |

##### Application Footprint Classes (`rules.toml` Defaults)
Not every app expects its full workstation layout in a `1/3` laptop column:

| Footprint Class | `min-usable` | `optimal` | Suite Apps | `rules.toml` & Reflow Contract |
| :--- | :--- | :--- | :--- | :--- |
| **Class A — Sidekick-Capable** | `S` (`460px`) | `M`–`L` | `kajo-settings`, `kajo-files`, `kajo-files --portal`, `kajo-mod`, `kajo-viewer`, `kajo-player` | 100% of primary workflows stay ergonomic down to `480px`. |
| **Class B — Browser / Multi-Pane** | `M` (`640px`) | `L`–`XL` | `kajo-web` | Full chrome at `M`/`L`/`XL`; at `S`, tab rail auto-hides and secondary toolbar chips fold into overflow while back/fwd/reload + omnibar + close remain usable. |
| **Class C — Studio / Workstation** | `L` (`960px`) | `XL` (`>= 1400px`) | `kajo-ide`, `kajo-amiga` | Configured with `min_width_px = 960` in `rules.toml` (half ultrawide or `2/3`–fullscreen laptop). When shrunk to `M`, auto-collapses into **Focus Editor Mode** (code canvas + toggles, zero clipping); below `M` stays single-pane and non-clipping. |

##### Deterministic Priority Hierarchy (`P0` → `P4`)
Every widget belongs to one priority level so every app sheds and rearranges content in the **exact same order**:

| Priority | Role | Examples | Canonical Reflow Action |
| :--- | :--- | :--- | :--- |
| **`P0` (Survival)** | Never hidden, never clipped | Short title, active path/filename (ellipsized), primary canvas, `🗗`, `✕`, core transport | Always visible; text compacts at `M`/`S` (`KAJO MOD` → `MOD`, `🗗 FLOAT / TILE` → `🗗`). |
| **`P1` (Primary Nav & Search)** | Always 1 click or 1 hotkey away | `☰`, mode tabs, `Ctrl+F` search/filter, `←` / `→` | Compact tab labels at `M`/`S`; wide header search collapses to `⌕` toggle opening `.kajo-find-bar` at `S` (never 2-row header reparenting). |
| **`P2` (Secondary Panes)** | Spatial workspace panes | Places/Tree sidebar, Right Inspector, horizontal splits | `XL`: 3-pane; `L`: 2-pane horizontal; `M`: **vertical split** (`>= 600px`) or Focus Mode; `S`: single-pane + drawer/`46px` rail. |
| **`P3` (Secondary Controls & Columns)** | Extra metadata & ribbon tools | `TYPE`/`MODIFIED`/`SUB` table columns, volume `%`, extra toolbar actions | Dropped at `M`; excess toolbar/ribbon buttons move into **`.kajo-overflow-btn` (`⋯`)** at `S`. |
| **`P4` (Ambient Hints)** | Zero functional loss when hidden | Status-bar shortcut hints, `⚡ LAZY FS`, `KAJO` prefix, decorative badges | Shed first at `M` (`< 960px`). |

##### Non-Negotiable Architecture Rules
1. **Single-Row `36px` Header Invariant:** Wrap excessive `P3` buttons into `.kajo-overflow-btn` (`⋯`). Horizontal `GtkScrolledWindow` header bars (`kajo-amiga`) and multi-row header reparenting (`kajo-files`) are deprecated.
2. **Vertical Splits for Tall `M` Columns:** Tiling at `50%` laptop is tall and narrow — horizontal splits require `L` (`>= 960px`), while `M` uses vertical splits (`>= 600px`) or Focus tabs, and `S` stays single-pane.
3. **One Shared `KajoResponsiveController` (`src/common/kajo_chrome.[ch]`):** Centralizes `GdkSurface::notify::width`, tier hysteresis (`.col-s`/`.col-m`/`.col-l`/`.col-xl`), float/title label compaction, auto-collapsed vs user-toggled pane state memory (so cycling narrow → wide restores auto-collapsed panes), and `--column-width` CLI testing (`480`/`710`/`1070`/`1440` `ui-shot.sh` matrix).

### 4.2 Buttons
1. **Standard Action / Nav Button (`button.kajo-tool-btn`):** `#1a1a1a` (`@metro-surface-4`), `1px solid @metro-border`, `min-height: 26px`, `padding: 2px 8px`. `:hover` -> `@metro-surface-hover` + `@metro-accent` border; `.active` / `:checked` -> `@metro-accent` fill. Use `.compact` (`22px`) inside dense telemetry strips.
2. **Primary Accent CTA (`button.kajo-btn-primary`):** `@metro-accent` fill, `#ffffff` bold (`font-weight: 700`), `:hover` -> `@metro-accent-hover` + `@metro-fg-primary` border.
3. **Destructive Button (`button.kajo-btn-danger`):** `@metro-surface-4` background, `1px solid @metro-urgent`, `@metro-urgent-text` label; `:hover` -> solid `@metro-urgent` fill + `#ffffff` text.
4. **Window Close Button (`button.kajo-close-btn`):** Transparent, borderless `26×26px` `✕`; `:hover` -> solid `@metro-urgent` background + `#ffffff` text.
5. **Segmented Control (`.kajo-seg-group` + `button.kajo-seg-btn`):** Joined toggle group inside `1px solid @metro-border-strong` frame (`@metro-surface-0`, `min-height: 22px`, `@metro-accent` fill when `:checked` / `.active`).

### 4.3 Form Controls, Sliders & Meters
- **Opaque Window Search Input (`searchentry.kajo-search-entry`):** `#121212` (`@metro-surface-1`), `1px solid @metro-border-strong`, `min-height: 26px`, `padding: 2px 8px`, `:focus-within` -> `@metro-surface-4` + `@metro-accent` border. **Never** apply glass `.shell-launcher-input` inside opaque app windows.
- **Standard Form Entry (`window.kajo-window entry`, `passwordentry`):** `#1a1a1a` (`@metro-surface-4`), `1px solid @metro-border-strong`, `min-height: 30px`, `padding: 5px 10px`, `14px` `Fira Code`.
- **DropDown (`dropdown > button`):** `0px` radius, `@metro-surface-4`, `1px solid @metro-border`; popover framed by `1px solid @metro-accent`.
- **Sliders (`scale`) & Level Bars (`levelbar`):** `0px` radius throughout (`6px` trough height, `@metro-accent` highlight/fill, semantic 3-zone VU `.low` `@metro-accent`, `.high` `@metro-warning`, `.full` `@metro-urgent`).

#### Switch row vs Toggle card vs Segmented group (choose by what is being set)
| Control | Use for | Notes |
| :--- | :--- | :--- |
| **Switch row** (`kajo-switch` / `GtkSwitch` in a `.widget-row-card`) | A plain on/off preference whose title and subtitle say everything: mute, word wrap, lock on suspend, Wi-Fi power. | `create_action_row(icon, title, subtitle, GtkSwitch)`. |
| **Toggle card** (`.toggle-card`, a `GtkToggleButton`) | A *feature* with a status line (VRR, Autohide), a possible *unsupported* state, or its own sub-settings. | `create_toggle_card()`. State is `:checked`. A 4px left indicator bar lights with `@metro-accent` when on (dim `@metro-border` when off); disabled uses 45% opacity + explanation. |
| **Segmented group** (`.kajo-seg-group` / `.segmented-group`) | 2–4 short, mutually exclusive choices (`PAPER`/`SEPIA`/`DARK`, `TOP`/`BOTTOM`, `ICON-ONLY`/`FULL`). | `create_segmented_group()`. Longer lists stay `GtkDropDown`. |

Never fake an on/off setting with a dropdown, and never ship a toggle that is not backed by real state.

### 4.4 Cards, Rows, Tables & Context Menus
- **Section Cards (`.section-card`, `.section-card-left`, `.section-card-center`, `.section-card-right`):**
  - `@metro-surface-4` (`#1a1a1a`) background, `1px solid @metro-border`, optional `4px` left accent border (`@metro-accent`, `@metro-warning`, or `@metro-success`).
- **Interactive Control / List Rows (`.widget-row-card`, `.files-list-row`, `.files-menu-row`, `.player-queue-row`):**
  - `@metro-surface-3` / `@metro-surface-4` background, `1px solid @metro-border-subtle`, `border-left: 3px solid transparent`, `padding: 6px 10px`.
  - All horizontal children (`icon`, `vbox`, `label`, `button`, `switch`) **MUST** set `valign: GTK_ALIGN_CENTER`.
  - `:hover`: `@metro-surface-hover`, `border-color: @metro-accent`.
  - `:selected` / `.active`: `alpha(@metro-accent, 0.25)` background, `border-color: @metro-accent`, `border-left: 3px solid @metro-fg-primary`.
- **Inline Reveal Banners (`.kajo-inline-banner`):** Used for confirmations, prompts, unlock bars, and archive notices (`@metro-surface-3`, `border-left: 3px solid @metro-accent`; add `.warn` for passphrase/warning or `.urgent` for delete/trash).
- **Files Context & Sort Popovers (`.files-context-popover`, `.files-sort-popover`, `.files-ctx-item`, `.files-ctx-danger`):**
  - Opaque `@metro-surface-bg` (`#141414`) background with `1px solid @metro-accent` border (never translucent glass over dense file grids), `@metro-surface-3` header (`padding: 7px 10px`), and flat `button.files-ctx-item` rows (`@metro-accent` hover fill; `.files-ctx-danger` `@metro-urgent-text` / `@metro-urgent` hover).

---

## 5. Canonical Search & Filter Interaction Contract

Search and filtering across Kajo apps must follow **exactly one of three clearly distinguished UI patterns** so the user always knows whether typing narrows the current list, searches inside a document, or recursively searches disk trees:

| Pattern | Trigger & Escape Behavior | Visual Widget & Placeholder | Exact Semantics |
| :--- | :--- | :--- | :--- |
| **1. In-View Filter** | `Ctrl+F` focuses the filter `GtkSearchEntry`; `Esc` clears non-empty query or blurs back to content (`GtkListView` / `GtkGridView`). | Persistent `searchentry.kajo-search-entry` in header or pane toolbar. Placeholder: `"Filter…"` (never label a single-dir filter `"Search"`). | Instant client-side substring/glob match on currently loaded items (`kajo-settings`, `kajo-files` quick filter, `kajo-mod` playlist & folder view). |
| **2. Recursive Directory / Workspace Search (`kajo-files`, `kajo-ide`, `kajo-amiga`)** | `Ctrl+Shift+F` (or scope toggle `[ THIS FOLDER | SUBFOLDERS ]` beside `kajo-files` `search_entry`). `Esc` cancels active async traversal and returns to filter/directory view. | Async cancellable walk (skipping `.git`/excluded dirs when configured) showing relative subpath matches + match count badge; `Enter` opens/jumps to match. | Mandatory for `kajo-files`: **`kajo-files` MUST provide real recursive subfolder search** alongside single-folder filter, toggled cleanly via scope pills. |
| **3. In-Document Find (`kajo-viewer`, `kajo-web`, non-modal code Find)** | `Ctrl+F` opens and focuses `.kajo-find-bar`; `Enter` / `F3` next match; `Shift+Enter` / `Shift+F3` prev match; `Esc` closes `.kajo-find-bar` and returns focus to document. | Hidden `.kajo-find-bar` directly above document canvas: `FIND:` tag + `.kajo-entry` + `[Aa]` case toggle + `N / M` counter badge + `[▲] [▼]` + `[✕]`. | Preserves clean canvas until invoked; highlights all matches and scrolls current match into view. |

*Domain Note (`kajo-ide`):* In modal Vim-like editing (`NORMAL` mode), `/` activates interactive incremental buffer search (`IDE_ACTION_SEARCH_OPEN`); `Ctrl+F` / `Ctrl+B` keep half/full-page scroll inside editor views unless unified cleanly, while `Ctrl+Shift+F` ALWAYS opens project search.

---

## 6. Canonical Global Keyboard Shortcut Contract

Every standalone desktop application must bind this core table cleanly. Single-character hotkeys (`Space`, `1`–`4`, `r`, `j`/`k`) **MUST NEVER** steal keystrokes while a `GtkEditable` / `GtkEntry` / `GtkSearchEntry` / text input has focus.

| Shortcut | Canonical Suite Action | Required Behavior / Modal Domain Exception |
| :--- | :--- | :--- |
| **`Ctrl+Q`** | Quit / Close Window | MUST close the active window cleanly in **every** standalone app (`settings`, `files`, `viewer`, `player`, `mod`, `ide`, `amiga`, `web`). |
| **`Ctrl+W`** | Close Current Document / Tab (or Window if single-view) | Closes buffer/tab (`kajo-ide`, `kajo-amiga`, `kajo-web`); closes single-document window (`kajo-viewer`, `kajo-player`). In `kajo-ide` NORMAL mode pane cycling moves to `Space w w` (conflict removal target). |
| **`Ctrl+F`** | Filter / Find in Current View | Focuses filter (`settings`, `files`, `files_chooser`, `mod` active pane filter) or opens `.kajo-find-bar` (`viewer`, `web`). (`kajo-ide` modal pager/search documented explicitly). |
| **`Ctrl+Shift+F`** | Global / Recursive Search | Recursive folder search (`kajo-files`), workspace search (`kajo-ide`, `kajo-amiga`). |
| **`Esc`** | Layered Dismiss / Cancel | Dismisses in strict priority order: 1) popup/Quick Look/completion overlay, 2) active inline prompt/auth/find bar, 3) clears active search/filter text & returns focus to canvas, 4) cancels active background operation. |
| **`Ctrl+B`** | Toggle Left Sidebar / Rail | Toggles left navigation/places/tree/tab rail in **all** apps with a left sidebar (`settings`, `files`, `viewer`, `mod` Explorer tree, `web`, `ide`, `amiga`). (`kajo-amiga` Build moves exclusively to `Ctrl+Shift+B` or `F7`, freeing `Ctrl+B` for sidebar consistency). |
| **`Ctrl+I`** | Toggle Right Inspector Drawer | Toggles right inspector/telemetry pane (`files`, `viewer`, `player` stats, `amiga` hardware inspector). |
| **`Ctrl+O`** | Open File / Folder / Project | Opens portal chooser (`files_chooser`) in `player`, `viewer`, `mod`, `ide`, `amiga`. |
| **`Ctrl+L`** | Focus Location / URI / Address Bar | Focuses path/URI entry in `files`, `files_chooser`, `web`. |
| **`Ctrl+,`** | Open App Settings | Opens `kajo-settings --page <app>` or in-app settings dialog across `files`, `player`, `mod`, `web`, `ide`, `amiga`, `viewer`. |
| **`Alt+Left` / `Alt+Right`** | Navigation History Back / Forward | Consistent across `files`, `viewer`, `web`, `ide`, `amiga` (`kajo-mod` uses `Alt+Up/Down` or `[/]` for subsongs so Explorer folder history can use `Alt+Left/Right`). |
| **`Alt+Up` / `Backspace`** | Parent Folder Up | Navigates up one directory in `files`, `files_chooser`, `mod` Explorer. |
| **`Ctrl+R` / `F5`** | Reload / Refresh View | Reloads directory/document/tab (`files`, `viewer`, `web`); in IDEs (`kajo-ide`, `kajo-amiga`) `F5` is **Debug Run** and `Ctrl+R` is reload. |
| **`Ctrl+1`..`Ctrl+4`** | Switch Primary View / Mode | Standard chord (`files` Grid/List, `mod` Deck/Playlist/Library/Split, `viewer` subviews). Single-digit `1`..`4` may stay as bare-key convenience ONLY when `!is_text_input_focused()`. |
| **`Ctrl++` / `Ctrl+-` / `Ctrl+0`** | Zoom In / Out / Reset | Font/page/canvas zoom across `ide`, `amiga`, `viewer`, `web`. |
| **`F1`** | Shortcuts & Help Overlay | Opens unified keybinding cheat-sheet / Help Palette across every standalone app. |
| **`Space`** | Quick Look / Play-Pause Toggle | `Space` toggles Quick Look (`files`, `files_chooser`) or Play/Pause (`player`, `mod`) **strictly when `!is_text_input_focused()`**. |

---

## 7. Canonical Iconography Standard

1. **Vector / Symbolic First:** Interactive toolbar buttons, header actions, and menu rows **MUST** use crisp `16×16px` monochrome stroke SVGs or GTK symbolic icons that inherit `currentColor` (`@metro-fg-*`), ensuring crisp rendering across DPI scales and color accents.
2. **Ad-hoc Color Emoji Deprecation:** Do **not** add new multi-color system Emoji (`📁`, `🎹`, `🎬`, `🌲`, `🐞`, `🔍`) inside buttons or titles; replace existing mixed Emoji/Unicode icons during app conformance migrations with symbolic icons or clean monochrome geometric glyphs.
3. **Standard Glyph Mapping (until all apps share symbolic SVG assets):**

| Action | Symbolic Icon / Glyph | Action | Symbolic Icon / Glyph |
| :--- | :--- | :--- | :--- |
| Back / Forward / Up | `←` / `→` / `↑` (`go-previous/next/up-symbolic`) | Reload / Refresh | `↻` (`view-refresh-symbolic`) |
| Sidebar / Menu Toggle | `☰` (`sidebar-show-symbolic`) | Search / Find | `⌕` / `edit-find-symbolic` |
| Float / Tile | `🗗` (monochrome window-swap glyph) | Close | `✕` (`window-close-symbolic`) |
| Settings | `⚙` (`emblem-system-symbolic`) | Inspector | `ⓘ` (`dialog-information-symbolic`) |

---

## 8. Conformance Enforcement (`scripts/audit.sh design`) & Migration Scope

- Run `./scripts/audit.sh design` to validate (all checks fail with exit `1` on drift):
  1. **Manifest vs GResource Parity (Hard Gate):** Every `@import url("styles/<file>")` in [`data/defaults/style.css`](file:///home/mikolas/src/Kajo/data/defaults/style.css) MUST be embedded in [`data/resources.gresource.xml`](file:///home/mikolas/src/Kajo/data/resources.gresource.xml).
  2. **Zero-Radius Invariant (Hard Gate):** Any `border-radius` other than `0px` outside `window.osk-window` / `.osk-key` (`3px`) fails the check.
  3. **Token, Cross-Engine, Chrome & Shortcut Conformance (Hard Gate):** Verifies `0` raw hex literals outside `00-tokens.css`, `0` `kajo-web` token divergences against `00-tokens.css`, `0` deprecated `border-top: 3px` or external `.settings-close-btn` overrides, and universal `Ctrl+Q` / `Ctrl+F` / `Ctrl+B` bindings across all 7 standalone GTK apps (`files`, `settings`, `viewer`, `player`, `mod`, `ide`, `amiga`).
- **Migration Status:** Complete. `00-tokens.css`, `05-chrome.css`, [`src/common/kajo_chrome.h`](file:///home/mikolas/src/Kajo/src/common/kajo_chrome.h), [`docs/design_system.md`](file:///home/mikolas/src/Kajo/docs/design_system.md), [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html), all 8 standalone desktop apps, and the shell/lock/greeter stylesheets conform to Design System v2 (`audit.sh design` exits `0`).

---

## 9. Suite Application & Component Specifications

### 9.1 File Explorer (`kajo-files`) Places Sidebar, Volumes & Inline Prompts
- **Places & Volumes Sidebar (`.files-sidebar`, `230px` width):**
  - Grouped by uppercase `.sidebar-category-header` (`PLACES`, `PINNED FOLDERS`, `DEVICES & DRIVES`, `NETWORK`).
  - **Pinned Folders (`PINNED FOLDERS`):** Shown conditionally **only when at least one folder is pinned** (persisted in `files.toml` under `[pinned] folders = [...]`). Folders can be pinned/unpinned from their context menu (only exposed for folders, never regular files); each pinned sidebar row accepts Drag-and-Drop and provides a compact `✕` unpin button (`.files-eject-btn`).
  - **Mounted Volume Rows (`.files-drive-row`):** Two-line row showing volume icon, label, free/total GB readout, a `6px` `.files-drive-bar` capacity `levelbar` (`#10893e` normal, `#ff8c00` >75%, `#e81123` >90%), and a compact `⏏` eject/unmount button (`.files-eject-btn`).
- **Hybrid Breadcrumb / Raw URI Bar (`.files-breadcrumb-bar`):**
  - Full root-to-leaf segment buttons (`.files-breadcrumb-btn`, with `⌂ <user>` badge on `$HOME` and `📦 <archive>` on `archive://` roots) separated by `▸` chevrons, auto-scrolled flush-right after layout so the leaf directory and immediate parents are always visible.
  - Mouse wheel scrolls the breadcrumb bar horizontally (`48px` per tick); `Ctrl+Click` or middle-click opens any ancestor segment in a new window; right-clicking any segment opens the **Breadcrumb Subfolder Jump Popover** (`SUBFOLDERS` badge, up to 50 sorted child directories with `… and N more subfolder(s)` overflow note, `🗔 Open in New Window`, and `🔗 Copy Path / URI`).
  - Clicking `✎` (`Ctrl+L`) switches inline to a full-width monospace URI entry (`file:///`, `archive:///`, `smb://`, `trash:///`, `sftp://`).
- **Multi-Selection, Inspector & Responsive Transfer Progress (`kajo-files`):**
  - Rubber-band and `Ctrl`/`Shift` multi-selection (`GtkMultiSelection`) preserves the full selected URI set across live directory refreshes.
  - Right-clicking when `> 1` items are selected opens the **Batch Context Menu** (`N ITEMS SELECTED` title, `BATCH` badge) exposing only true batch actions (`Compress to Archive...`, `Copy`, `Cut`, `Copy Path / URI`, `Restore from Trash`, `Move to Trash`, `Delete Permanently`).
  - The right-hand Inspector pane (`.files-inspector-pane`) includes a **`☑ EXECUTABLE (+X)`** toggle button (`chmod +x/-x`) for local regular files.
  - While an async file operation is active, the bottom status region reveals a full-width flush `5px` `0px`-radius `GtkProgressBar` (`.files-op-progress-bar`, `@metro-accent` fill over `#262626` trough) that scales `100%` with the window width, paired with live status text (`MOVING 3/12 — filename`), byte/percentage readout (compacting to `%` + `[ ✕ ]` at narrow widths `< 768px`), and the danger **`[ ✕ CANCEL ]`** button (`Esc`).
- **Open With Built-in Rows (`.files-menu-row`):**
  - For disk images (`.iso`, `.img`, `.raw`) the Open With sub-view starts with **`💿 Mount Disk Image`** (UDisks2 loop-mount, then navigates into the mount) above the application list. It is not an application, so "Set as Default" does not apply to it. Plain **Open** browses an ISO as `archive://` and mounts `.img` / `.raw`.
- **Contextual Inline Reveal Bars (`GtkRevealer`):**
  - **New Folder / New File / Rename / Compress / Delete Confirm Bar (`.files-prompt-bar`):** `#181818` surface with `border-left: 3px solid @metro-accent`, inline `GtkEntry`, and `[ CREATE ]` / `[ RENAME ]` / `[ COMPRESS ]` / `[ DELETE PERMANENTLY ]` / `[ CANCEL ]` buttons.
  - **Virtual Read-Only Archive Banner (`.files-prompt-bar`):** Shown when browsing inside `archive://<path>!/<subpath>`, displaying `📦 ARCHIVE VIEW (READ-ONLY) — <archive> / <subpath>` alongside `[ 📦 EXTRACT ALL ]` and `[ ↩ EXIT ]` buttons.
  - **LUKS / SMB Authentication Bar (`.files-auth-bar`):** `#181818` surface with `border-left: 3px solid #ff8c00`, passphrase `GtkPasswordEntry` (or username/domain/password fields for `smb://`), and `[ 🔓 UNLOCK ]` action.
  - **Trash Action Banner (`.files-trash-bar`):** `#1f1214` surface with `1px solid #4a1c20` and `border-left: 3px solid #e81123`, offering `[ ↺ RESTORE ALL ]` and destructive `[ 🗑 EMPTY TRASH ]`.
- **Native FileChooser Portal Dialog (`.shell-files-chooser`, `.files-chooser-toolbar`, `.files-chooser-footer`):**
  - Undecorated `880×580` `GtkWindow` (`org.kajo.Files.Chooser`, floating rule in `rules.toml`) reusing `KajoFilesSidebar`, virtualized Grid/List views, breadcrumbs/URI edit, `+ 📁` inline folder creation, `Space` Quick Look, and a bottom `.files-chooser-footer` hosting caller `choices` (checkboxes/dropdowns), `FILENAME:` entry (save modes), MIME/glob filter `GtkDropDown`, `[ CANCEL ]`, and primary `.action-btn-primary` accept button.
- **Drag-and-Drop Feedback (`.files-drop-target-hover`, `.files-dnd-badge`):**
  - Drop targets (Grid/List canvas, folder tiles/rows, breadcrumb segments, Places/Drives/Trash sidebar rows) highlight with `alpha(@metro-accent, 0.22)` background and `1px solid @metro-accent` border; outbound drags display a monospace `.files-dnd-badge` (`@metro-surface-3`, `1px solid @metro-accent`).

### 9.2 Kajo IDE (`kajo-ide`) Code Canvas, Tree Explorer, Diff & Debugger Components
- **Buffer Tab Ribbon (`.ide-tab-ribbon`, `.ide-tab-pill`):**
  - `#161616` strip with `1px solid #2b2b2b` bottom border. Each `.ide-tab-pill` displays `[1..9]` index, file icon, filename, state badge (`●` dirty in `@metro-accent`, `⚡` reloaded in `#00d8f0`, `⚠` collision in `#e81123`), and `×` close button. Active tab uses `#101010` background and `border-top: 2px solid @metro-accent`.
- **Disk Conflict Resolution Banner (`.ide-conflict-bar`) & Conditional Breakpoint Bar (`.ide-cond-bp-bar`):**
  - Inline bars directly above the editor canvas (`@metro-surface-3`, `border-bottom: 1px solid @metro-border`, `3px` semantic left accent bar: `@metro-warning` for external disk conflict `[ ↻ RELOAD FROM DISK ]` / `[ ✓ KEEP MY EDITS ]`; `@metro-urgent` for conditional breakpoint expression entry `[ ✓ SET ]` / `[ ✕ CLEAR ]`).
- **Hierarchical Project File Tree (`.ide-tree-sidebar`, `.ide-tree-row`):**
  - Compact `26px`-tall tree rows with `1px solid #242424` vertical indentation guides, folder chevrons (`▾`/`▸`), file-type icon, filename (colored `#ff8c00` if modified, `#e81123` if containing LSP errors), and right-aligned Git status pill (`.ide-git-badge`: `M` `#ff8c00`, `A` `#10893e`, `U` `#00d8f0`, `D` `#e81123`).
- **Code Canvas, 6-Column Cairo Gutter & Minimap (`.ide-editor-canvas`, `.ide-gutter`, `.ide-minimap`):**
  - `#101010` canvas with `#171717` current-line highlight, `alpha(@metro-accent, 0.32)` selection fill (or `rgba(255, 140, 0, 0.28)` in `SELECT` mode), and end-of-line inline diagnostic pills (`.ide-inline-diag-pill`).
  - `56px` left gutter (`#121212`, `border-right: 1px solid #222222`) rendering 6 columns: Breakpoint (`●` `#e81123`), Diagnostic (`✖`/`⚠`/`ℹ`), DAP PC (`▶` `#ffd700`), Line Number, Git/Agent Diff Bar (`+` `#10893e`, `~` `#0078d4`, `_` `#e81123`, Agent `#b4009e`), and Fold Chevron (`▾`/`▸`).
- **Modal Status Bar & Mode Pills (`.ide-status-bar`, `.ide-mode-pill`):**
  - `26px` bottom bar with bold uppercase `.ide-mode-pill`: `NORMAL` (`@metro-accent`), `SELECT` (`#ff8c00`), `INSERT` (`#10893e`), `MATCH` (`#b4009e`), `LEADER` (`#00d8f0`), `TREE`/`DRAWER`/`PICKER` (`#0078d4`).
  - Three zones like the gallery: left (mode pill, file, hot-reload), center `.ide-status-chord` (pending leader/match chord, `@metro-warning`), right (`.shell-popover-badge.agent` magenta AGENT badge, LSP badge that gains `.success` once the server is ready, diagnostics `.urgent`, encoding/position).
- **Right-Click Code Menu (`popover.menu modelbutton`):**
  - GTK `extra menu` on the editor: `0px` radius, Fira Code, `@metro-accent` hover fill, `#2b2b2b` separators. Holds only code actions (definition, implementation, references, hover, rename, code actions, format); server-only rows are disabled until the language server is ready. Specimen: `.ide-code-menu` in `docs/ui-gallery.html`.
  - The path breadcrumb shortens to `repo ▸ … ▸ parent ▸ dir ▸ file` beyond 5 segments and ellipsizes at the start; the full path is the tooltip.
- **Pixel-Anchored LSP Completion & Hover Popovers (`.ide-lsp-popover`):**
  - Framed by `1px solid @metro-accent` at cursor `(x, y)` coordinates. Completion rows include a `18×18px` `.ide-symbol-badge` (`ƒ` Function `#dcdcaa`, `S` Struct `#4ec9b0`, `v` Variable `#569cd6`, `k` Keyword `#c586c0`, `m` Macro `#00d8f0`), symbol label, and right-aligned type signature.
- **Unified & Word-Level Diff Hunk Cards (`.ide-diff-card`):**
  - Used in Search & Replace (`Space s r` / `s p`) and Agent Transaction Review (`Space d s`). Hunk header strip (`@@ -140,6 +140,8 @@`) in `#181818` with `[ ✓ ACCEPT HUNK ]` / `[ ✕ REVERT HUNK ]` buttons; deleted lines use `rgba(232, 17, 35, 0.16)` with `#ff8080` text (`rgba(232, 17, 35, 0.42)` on changed tokens) and added lines use `rgba(16, 137, 62, 0.18)` with `#85e89d` text (`rgba(16, 137, 62, 0.45)` on changed tokens).
- **DAP Debugger 3-Pane Inspector (`.ide-dap-inspector`):**
  - Horizontal 3-column layout in the bottom drawer: Call Stack list (active frame highlighted with `▶` `#ffd700`), expandable Scopes/Locals variable tree, and interactive Debug Console / REPL entry.
- **Call-Depth Code Strip (`.ide-strip-toolbar`, `.ide-strip-spine`, `.ide-strip-col-d0/d1/d2`, `.ide-strip-peek-code`):**
  - Opt-in `60% | 25% | 15%` spatial workspace (`Space t s`): far-left `28px` Ancestor Spine (`.ide-strip-spine-pill`), `60%` leftmost live `GtkSourceView` (`D0`, optional top `30%` `.ide-strip-pin-pane` & soft `#0a0a0a` out-of-scope veil), `25%` vertically scrollable Peekish `D+1` target list (`.in-band` `2px` accent rail, `.active-peek` 5-line syntax preview, amber `.ide-strip-resync-btn` on manual scroll), `15%` compact `D+2` Micro-Tiles, live Cairo Bezier dependency bridges, and 4 color-coded Lens buttons (`.lens-calls` `#0078d4`, `.lens-types` `#00d8f0`, `.lens-impact` `#ffb900`, `.lens-diff` `#b4009e`). Full interactive specimens in `docs/kajo-ide-strip-mockup.html` and `docs/kajo-ide-strip-storyboard.html`.

### 9.3 Full Graphical Markdown & Cairo Vector Mermaid Components (`.ide-md-document`)
- **Document Typography & Inline Code:**
  - Rendered as native GTK4 widgets (never terminal ASCII art). Headings `.ide-md-h1` (`22px` bold, `1px solid #2b2b2b` bottom border), `.ide-md-h2` (`18px`), `.ide-md-h3` (`15px`), proportional body text (`14px`, `#dddddd`), and `.ide-md-code-inline` (`Fira Code` `12px`, `#00d8f0` on `#1e1e1e`, `1px solid #333333`, `padding: 1px 5px`).
- **GitHub-Flavored Callout Alert Cards (`.ide-md-alert`):**
  - `#161616` card with `1px solid #2b2b2b` and `4px` semantic left border: `.note` (`#0078d4`, `ℹ NOTE`), `.tip` (`#10893e`, `💡 TIP`), `.important` (`#b4009e`, `⚑ IMPORTANT`), `.warning` (`#ff8c00`, `⚠ WARNING`), `.caution` (`#e81123`, `🛑 CAUTION`).
- **Fenced Code Blocks with Copy Header (`.ide-md-codeblock`):**
  - `#101010` syntax-highlighted `GtkSourceView` framed by `1px solid #2b2b2b`, topped by a `#181818` `.ide-md-codeblock-header` displaying the language badge (`[ C99 ]`) and `[ 📋 COPY ]` button.
- **Graphical Tables (`.ide-md-table`) & Interactive Task Checklists (`.ide-md-task-row`):**
  - `GtkGrid` table with `#181818` uppercase header cells and `1px solid #2b2b2b` borders; task list items use live `GtkCheckButton` widgets synced bi-directionally with `- [ ]` / `- [x]` in the source buffer.
- **Cairo Vector Mermaid Diagram Card (`.ide-mermaid-card`, `.ide-mermaid-canvas`):**
  - Anti-aliased vector graph canvas (`#101010` background, `1px solid #2b2b2b`) with a top `.ide-mermaid-toolbar` (`[ 🔍− ] [ 100% ] [ 🔍+ ] [ ⛶ FIT ] [ 💾 EXPORT SVG ] [ 📷 EXPORT PNG ]`). Nodes render as crisp Metro boxes (`#181818` fill, `1.5px` `@metro-accent` or semantic stroke) connected by Cubic Bézier vector paths; clicking any node jumps the editor cursor to its source line.

### 9.4 Retro Amiga, C64 SID & Tracker Music Player (`kajo-mod`) Components (v3 Explorer + Vertical Split)
- **Zero-Overlay Persistent Transport + Multi-View Architecture:**
  - **Window & Column Breakpoints:** Default `1070×856` (`75%` column on `1440×900` displays). Vertical **`⬒ SPLIT 4`** (Explorer Library top ~`58%` + Full-Width Playlist bottom ~`42%`) works down to `600px` (`50%` `710px` and `75%` `1070px`), falling back below `600px` (`33%` `480px`) to the last selected single-pane view (`LIBRARY` or `PLAYLIST`). Below `760px`, the `DECK` inspector collapses from 2 columns to segmented tabs; below `650px`, the playlist `SUB` column hides; below `560px`, the Explorer shows a compact `📁 TREE` toggle in `.mod-crumb-bar` to hide/show `.mod-exp-tree-pane`.
  - **Header Mode Tabs (`.mod-mode-tabs`, `.mod-mode-tab`):** Frameless `34px` title bar hosting `📊 DECK 1`, `📋 PLAYLIST [N] 2`, `🗂 LIBRARY 3`, and `⬒ SPLIT 4` (active bottom border `2px solid @metro-accent`), switching cleanly via clicks or keys `1`–`4`.
  - **Slim Persistent Now-Playing & Transport Strip (`.mod-transport-strip`):** Always visible (~`90px`) above the active workspace body: `.mod-np-dot` state square (playing/paused/stopped), ellipsized title/path, timecode, clickable `kajo_mod_micro_vu_new()` 4-bar meter (`.mod-micro-vu-btn`, jumps to `DECK`), clickable `.mod-dsp-summary-btn` (`A500 · LED AUTO · 70%`, jumps to `DECK`), `⏮`/`▶⏸`/`⏹`/`⏭` transport, `.mod-subsong-box` stepper, `.mod-loop-btn` cycler (`ADVANCE` / `LOOP` / `NEXT MOD`), seek scale, and mute + volume scale.
  - **Full-Height `DECK` View (`.mod-deck-view`):** 6-column telemetry grid (`.mod-counter-strip`), gated 60 FPS Oscilloscope + 16-Band FFT (`.mod-scope-deck`, `.mod-channel-pill` `[M]`/`[S]` pills), `.mod-dsp-strip` (`FLT`, `LED`, `SID`, `SEP%`, `TEMPO×`), and `.mod-pane-card` Samples/`$D400` + STIL/`.NFO` inspector.
  - **2-Pane Windows-Explorer `LIBRARY` (`.mod-roots-strip`, `.mod-explorer-paned`, `listview.mod-exp-tree-list`, `listview.mod-exp-content-list`) & Full-Width `PLAYLIST` (`.mod-pl-listbox`):** Left pane navigates folders & `.lha`/`.zip` containers only (`kajo_mod_library_list_containers()`); right pane shows clickable breadcrumbs + `[▶ PLAY ALL]` / `[+ ALL]` batch bar + flat zero-indentation subfolders/tracks (`▶` Append & Play, `+` Enqueue). Single-click in Playlist selects rows without interrupting playback; double-click/`Enter` activates or **Append & Play**s. Pinned library roots persist in `mod.toml` `[library] roots = [...]`, and `.cus`/`.cust`/`.custom` + all 179 UADE `eagleplayer.conf` formats resolve lazily (`⚡ LAZY FS`).

### 9.5 System & Suite Settings (`kajo-settings`) Scalable Niri Column Architecture
- **Interactive Reference:** [`docs/kajo-settings-mockup.html`](file:///home/mikolas/src/Kajo/docs/kajo-settings-mockup.html)
- **3-Tier Niri Column Reflow (`540px` / `814px` / `1088px` / `1634px`, strict `min-width <= 480px`):**
  - **Narrow Column ($< 720\text{px}$ — Niri `1/3` `0.33333` column at `~540px`):** Left navigation compacts to a **`46px` Icon Rail** (`.navigation-sidebar`, toggleable via `[☰]` in `.settings-header-bar`) so all **16 pages** remain 1-click accessible without a mobile "Back" drill-down, leaving `~494px` for the 1-column card canvas.
  - **Default Column ($720\text{..}959\text{px}$ — Niri `1/2` `0.50` column at `~814px`):** Displays the **`196px` Category Sidebar** (`HARDWARE & SYSTEM`, `SHELL & COMPOSITOR`, `KAJO SUITE APPS`, `SYSTEM INFO` with right-aligned live telemetry micro-badges) + 1-column card stack.
  - **Wide Column ($\ge 960\text{px}$ — Niri `2/3` `0.66667` at `~1088px` & `1.0` at `~1634px`):** Displays the `196px` Category Sidebar + **2-column balanced Bento Card Grid** (`.settings-card-grid`, with `.span-full` for full-width matrices/lists).
- **4-Zone Full-Height Vertical Architecture (`100vh`):**
  1. **Zone 1 (`vexpand: FALSE`, `36px`):** Window Chrome Header Bar (`.settings-header-bar`) with `[☰]` rail toggle, `⚙ SYSTEM SETTINGS`, page index badge (`[ 16 / 16 • ABOUT ]` / section index), live search filter (`Ctrl+F`), `[🗗 FLOAT / TILE]`, and `[✕]`.
  2. **Zone 2 (`vexpand: FALSE`, `58px`):** Pinned **Page Telemetry & Hardware Status Deck** (`.settings-page-deck`, `.settings-counter-strip`) displaying the page title, config/D-Bus subtitle, backend badges, and a **4-column homogeneous telemetry strip** that never wraps across `480px..1920px`.
  3. **Zone 3 (`vexpand: TRUE`):** Scrollable **Page Content Canvas** (`.settings-scroll-canvas`) where every setting row uses `.widget-row-card` (`hexpand: TRUE`, `PANGO_ELLIPSIZE_END` on `.row-title` / `.row-subtitle`, zero hardcoded `width-chars` traps) and dynamic list/matrix cards set `vexpand: TRUE` to absorb Niri's full-height column.
  4. **Zone 4 (`vexpand: FALSE`, `36px`):** Docked **Action & Persistence Footer Bar** (`.settings-footer-bar`) pinned at the bottom of the viewport with live dirty/saved status indicator, page secondary action, `[ ↺ REVERT ]`, and `[ ✓ SAVE & APPLY ]`.
- **16 Modular Pages:** `displays`, `input`, `network`, `bluetooth`, `audio`, `theme`, `panel`, `widgets`, `notifications`, `niri`, `search`, `ide`, `mod`, `web`, **`amiga` (`Kajo Amiga`)**, and `about`.

### 9.6 Wayland Panel Bar, Widget Chips, 3-Zone Popovers & OSD (`kajo`)
- **Panel Container (`window.shell-panel`, `#panel-container`, `.shell-panel-left`, `.shell-panel-center`, `.shell-panel-right`):**
  - `@metro-panel-bg` (`rgba(18, 18, 18, 0.58)`) surface with `1px` subtle edge hairlines and `0px` corner radius.
  - When hidden in OLED smart autohide mode (`#panel-container.autohide-hidden`), background uses `rgba(0, 0, 0, 0.01)` (never `transparent` or `opacity: 0`) so Wayland pointer/touch enter events fire reliably on the `2px` trigger strip.
- **Single-Item Widget Chips (`.shell-widget`, `menubutton.shell-widget > button`):**
  - `0px` corner radius, `padding: 0 6px`, `min-height: 0px` (scales freely with `cfg->panel_height` `24..64px`), `Fira Code` `ui_font_size_px` (`14px` default).
  - Inner icon + label rows are built with `shell_widget_pack_bar_box()` (`6px` spacing, `GTK_ALIGN_CENTER` on box, `GtkImage`, and `GtkLabel`), and icons size dynamically from `shell_widget_get_icon_size(widget)` without hardcoded CSS `min-width` overrides.
  - `:hover`: `@metro-glass-hover`. `:active`, `:checked`, and **`menubutton.shell-widget > button:checked`** (while popover is open): `@metro-accent` fill with `@metro-fg-primary` text.
  - **Widget Modes (`ShellWidgetMode`):** Every chip supports `ICON`, `LABEL`, and `FULL` modes (`shell_widget_apply_mode_visibility()` never hides both icon and label). Empty contextual widgets (`window` when unfocused, `tray` when `0` SNI items exist, `privacy` when mic/cam are idle, `backlight` on unsupported desktops) set `visible = FALSE` rather than leaving blank hoverable slots.
  - **Semantic Chip States:** `.shell-widget-volume.muted` (`@metro-fg-secondary`), `.shell-widget-battery.critical` (`@metro-urgent` bottom bar + `@metro-urgent-text` foreground at $\le 15\%$ discharging), `.shell-widget-dnd.active` & `.shell-widget-privacy.active` (`@metro-warning` bottom bar + foreground), and `.shell-widget-idle-inhibitor.active` (`@metro-telemetry` bottom bar + foreground).
- **Multi-Item Strip Widgets (`.shell-widget-workspaces`, `.shell-widget-tray`):**
  - Outer strip containers stay `transparent` on `:hover`; hover and active states apply strictly to individual child items:
    - `.workspace`: `2px 8px` flat tile, `:hover` `@metro-glass-hover`, `.active` / `.focused` `alpha(@metro-accent, 0.14)` + `2px solid @metro-accent` bottom indicator, `.urgent` `@metro-urgent` fill, and `<= 18px` `.workspace-app-icon` buttons.
    - `button.tray-item-button`: per-item `:hover` `@metro-glass-hover` and `:checked` `@metro-accent`.
- **Mandatory 3-Zone Popover Architecture (`popover.shell-popover`):**
  - Framed by `1px solid @metro-accent`, `@metro-glass-bg` (`rgba(18, 18, 18, 0.62)`), `0px` radius, and a canonical width-tier class on the root box: `.popover-compact` (`280px`), `.popover-medium` (`380px`), or `.popover-expanded` (`480px`).
  - **Zone 1 (`.shell-popover-header`):** `@metro-glass-header` header with uppercase `.shell-popover-title` + live right-aligned `.shell-popover-badge` (`.active`, `.success`, `.peak-warn`, `.urgent`).
  - **Zone 2 (`.shell-popover-body`):** Interactive controls following §4.3 (`GtkSwitch` rows, `GtkToggleButton.toggle-card` quick tiles, `.segmented-group` for 2–4 exclusive choices such as Power Profiles and Keyboard Backlight/Timeout, `selection-mode: none` on `GtkListBox` device lists, and `ScrolledWindow` height caps on unbounded telemetry/device lists). All inner controls inside popovers use `@metro-glass-control` / `@metro-glass-hover` / `@metro-glass-border` so `SOURCE_OVER` compositing preserves backdrop blur translucency.
  - **Zone 3 (`.shell-popover-footer`):** `@metro-glass-header` footer housing contextual actions and `kajo-settings --page <id>` shortcuts; destructive actions (`Power Off`, `Reboot`, `Close Window`) use `.destructive-action` and require explicit confirmation before invoking `logind` shutdown/reboot.
- **OSD & Notification Overlays (`window.shell-osd`, `.shell-notification-card`):**
  - `.shell-osd-card` (`240×48px`) centers icon, `0px`-radius `@metro-accent` `levelbar`, and tabular `.shell-osd-label` (`GTK_ALIGN_CENTER`).
  - `.shell-notification-card` uses `1px solid @metro-accent` + `4px` left bar (`@metro-urgent` when `urgency == 2` via `.critical` in both live overlay toasts and notification history) and compact `.popover-dismiss-btn` (`✕`, `@metro-urgent` hover).

### 9.7 Kajo Web (`kajo-web`) Standalone Browser & Zero-Jump Tab Rail
- **Alloy Views + Aero + Metro Chrome (`kajo-chrome://ui/*`, `src/web_cef/`):**
  - `kajo-web` runs as a frameless Chromium/CEF Alloy Views host window whose chrome views (`topbar.html`, `rail.html`, `overlay.html`) synchronize dynamically with live `theme.toml` `@metro-*` CSS variables (`--metro-accent`, `--metro-surface-*`, `ui_font_family`, all 4 typography sizes `ui_font_size_px`, `font_heading_size_px`, `font_subtitle_size_px`, `font_badge_size_px`, dynamic `--metro-topbar-h`/`--metro-ctrl-h`/`--metro-icon-size`, `0px` corner radius, `1px` borders).
  - Private windows display a magenta `[ 🕶 PRIVATE ]` chip and border highlight; standard profile windows tint the `1px` frame and profile dot when `profile_border_accent = true`.
- **Theme-Scaled Top Chrome Bar (`kajo-chrome://ui/topbar.html` — `42px` bar / `30px` controls / `16px` inline SVGs at `14px` body font):**
  - Left: Crisp `16×16` inline SVG Back, Forward, Reload/Stop, and vertical rail toggle buttons.
  - Center: Unified editable omnibar with semantic TLS indicator (`kajo://`, `HTTPS`, HTTP warning), domain/URL input + autocomplete dropdown (open tabs, bookmarks, history, `!` search bangs), zoom indicator pill (`100%` / reset), bookmark star SVG, inline ad-block shield (`[ 🛡 <N> ]`), and a `2px` bottom load progress hairline.
  - Right: Contextual `[ ⚠ SW RENDER ]` badge (when GPU acceleration is disabled), `[ 🕶 PRIVATE ]`, **always-visible Downloads button (`↓`)** with active count + live aggregate progress fill bar, active Profile chip (`[ ● DEFAULT ]`), Settings (`kajo-settings --page web`), Float/Tile (`niri_toggle_window_floating`), and Close (`#e81123` hover) buttons. Topbar supports `autohide` (Zen mode).
- **Zero-Jump Vertical Tab Rail (`autohide` / `compact` / `pinned`):**
  - Left or right vertical rail starting cleanly at `y = 0` with `48px`-default compact rail (`ui_font_size_px`-scaled), fixed icon slots (live spinner / site favicon / domain monogram badge + audio/mute dot), pinned favicon tiles, collapsible accent-bar groups, grayed-out dashed favicons + `· zzz` badge on sleeping/lazy-restored tabs, drag-to-reorder, and a single-row footer (`+ NEW TAB`, reopen/palette/mode).
- **Aero Popovers, Command Palette & Built-In `kajo://` Pages (`src/web_cef/cef_chrome_ui.cc`):**
  - Shield (per-site allowlist + `kajo://adblock`), **Downloads** (active progress bars, speed/MB, Pause/Resume/Cancel, Open File/Folder, plus `kajo://downloads`), and **Profile Switcher** popovers follow Kajo's 3-zone Aero + Metro geometry inside `overlay.html`, alongside inline `Ctrl+F` Find Bar, `Ctrl+K` Command & Tab Palette, Startup Profile Picker, and themed internal pages (`kajo://newtab`, `kajo://history`, `kajo://bookmarks`, `kajo://adblock`, `kajo://permissions`, `kajo://downloads`, `kajo://gpu`, `kajo://crashed`, `kajo://about`).
  - Specification: [`docs/spec_kajo_web.md`](file:///home/mikolas/src/Kajo/docs/spec_kajo_web.md).

### 9.8 Kajo Viewer (`kajo-viewer`) Document & Image Chrome
- **Frameless Aero + Metro Read-Only Window (`.shell-viewer-window`, `data/defaults/styles/55-viewer.css`):**
  - 34px `GtkWindowHandle` top bar (`▤ KAJO VIEWER`, active filename, format/size `.shell-popover-badge`, `📂 OPEN`, `🗗 FLOAT / TILE`, close button).
  - 36px **Contextual Mode Ribbon** (`.viewer-mode-ribbon`) switching controls between PDF (`1P`/`2P SPREAD`, `FIT W`/`FIT P`/`100%`, `90°`, `PAPER`/`SEPIA`/`DARK`), Markdown (`NARROW`/`COMFORT`/`FULL`, `A-`/`A+`, `RAW SOURCE`, `🔒 READ-ONLY`, `✎ OPEN IN IDE`), and Image (`PREV`/`NEXT`, `FIT`/`1:1`/`FILL`, `90°`, `FLIP`, `ALPHA`, `STRIP`, `COPY`) using `.viewer-seg-group` / `.viewer-seg-btn` and `.viewer-tool-btn` (`0px` corners).
  - Collapsible 240px left sidebar (`.viewer-sidebar`) hosting PDF `OUTLINE` / `PAGES` thumbnails, Markdown auto-generated Heading Outline, and Image EXIF/Decoder Inspector.
  - Opt-in inline `Ctrl+F` Find bar & Encrypted PDF unlock bar (`.viewer-inline-bar`, `.warn`), recessed `#101010` document canvas (`.viewer-canvas-scroll`), optional bottom filmstrip (`.viewer-filmstrip`), and 26px telemetry strip (`.viewer-status-strip`).
  - Specification: [`docs/spec_kajo_viewer.md`](file:///home/mikolas/src/Kajo/docs/spec_kajo_viewer.md) & interactive mockup [`docs/kajo-viewer-mockup.html`](file:///home/mikolas/src/Kajo/docs/kajo-viewer-mockup.html).

### 9.9 Kajo Amiga (`kajo-amiga`) 68000 IDE & Hardware Inspector Chrome
- **Frameless Aero + Metro Window (`.shell-amiga-window`, `data/defaults/styles/85-amiga.css`):**
  - Top bar with `📁 PROJ` workspace menu, `🌲 TREE`, target/profile dropdowns + mismatch badge (`.amiga-compat-warn`), `BUILD`/`DEBUG`/`STOP`/`ATTACH`/`↻ SNAP`, `FLOAT / TILE`, and close button.
  - 2-row scrollable 68000 CPU register & beam strip (`.amiga-cpu-strip`, `.amiga-reg-chip`, `.amiga-sr-pill`, `.amiga-beam-meta`) with amber `.amiga-reg-changed` highlights and checkpoint triggers.
  - Shared `src/ide/` editor core (`GtkSourceView-5` + Tree-sitter `m68k`/`c` + Column-7 static `n(r/w)` cycle gutter) paired with live Motorola disassembly (`.amiga-disasm-list`) and 4-tab `kajo-amiga.toml` Form / Raw TOML editor.
  - Right 5-tab Hardware Inspector (`.amiga-insp-tabs`, `BPL`, `COP`, `CHIPS`, `DMA`, `HRM`) enforcing explicit provenance badges: `.amiga-badge-live` (`[ LIVE ]`), `.amiga-badge-snapshot` (`[ EMU SNAPSHOT ]`), `.amiga-badge-watched` (`[ WATCHED ]`), and `.amiga-badge-placeholder` (`[ WO — UNAVAILABLE ]`).
  - Global configuration stored in `~/.config/kajo/amiga.toml` (`KajoAmigaCfg`, `kajo-settings --page amiga`).
  - Specification: [`docs/spec_kajo_amiga.md`](file:///home/mikolas/src/Kajo/docs/spec_kajo_amiga.md) & interactive mockup [`docs/kajo-amiga-mockup.html`](file:///home/mikolas/src/Kajo/docs/kajo-amiga-mockup.html).

### 9.10 Shared Google Cast Device Picker & Stage Card (`kajo_cast_ui`)
- **CSS Classes (`data/defaults/styles/20-popovers-controls.css`):** `.cast-header-btn`, `.cast-popover`, `.cast-active-box`, `.cast-active-title`, `.cast-profile-dropdown`, `.cast-disconnect-btn`, `.cast-device-list`, `.cast-stage-card`, `.cast-stage-icon`, `.cast-stage-title`, `.cast-mode-badge`.
- **Header Button (`kajo_cast_ui_get_button()`):** Standard `.kajo-tool-btn` `GtkMenuButton` with `video-display-symbolic` icon and `CAST` label (label hides at `col <= KAJO_COL_M`; lights `.active` while connected/connecting/launching).
- **Map-Gated Device Popover (`.cast-popover`, `320px`):** Starts `libmicrodns` discovery strictly on `map` and stops on `unmap`. Displays discovered receivers with `[ TV ]` / `[ AUDIO ]` badges, model/IP subtitle, and (when connected) an active-session `.cast-active-box` showing the resolved profile tier (`4K HDR` / `SMART TV` / `1080P LEGACY` / `AUDIO ONLY`), a remote volume scale, a per-device `PROFILE` override dropdown (`.cast-profile-dropdown`: `AUTO`, `MAX QUALITY`, `H.264 COMPAT`, `FORCE DIRECT`), and `.cast-disconnect-btn`.
- **Stage Overlay Card (`.cast-stage-card`):** Centered `0px` card replacing the video canvas while casting, showing `CASTING TO: <DEVICE>`, media title, delivery mode badge (`[ DIRECT PLAY ]`, `[ AUDIO REMUX ]`, `[ TRANSCODE ]`, `[ REMOTE URL ]`, `[ LIVE STREAM ]`, with delivery rationale tooltip), playback status badge, and `[ STOP CASTING & RESUME HERE ]`.
- **Specification:** [`docs/spec_kajo_cast.md`](file:///home/mikolas/src/Kajo/docs/spec_kajo_cast.md).

### 9.11 Kajo System Monitor (`kajo-monitor`, `org.kajo.Monitor`)
- **CSS Classes (`data/defaults/styles/88-monitor.css`):** `window.shell-monitor-window`, `.mon-summary-badge`, `.mon-live`, `.mon-paused`, `.mon-rate-dropdown`, `.mon-sort-bar`, `.mon-sort-btn`, `columnview.mon-proc-table`, `.mon-heat-0..3`, `.mon-inspector`, `.mon-perf-rail`, `togglebutton.mon-perf-tile`, `.mon-graph-area`, `.mon-pd-page`, `.mon-chart-box`, `.mon-core-cell`, `levelbar.mon-core-bar`, `.mon-stat-card`, `.mon-meter-row`.
- **Layout:** Option A 2-tab (`PROCESSES | PERFORMANCE`) standalone window (`KAJO_FOOTPRINT_A`, `460px` minimum width). `PROCESSES` uses flat `0px` heat-tinted cells, inline urgent confirm banner, and collapsible `Ctrl+I` inspector drawer; `PERFORMANCE` uses a sparkline selector rail (`4px` active left bar, flips horizontal at `M`/`S`) paired with crisp Cairo rolling charts.
- **Specification:** [`docs/spec_kajo_monitor.md`](file:///home/mikolas/src/Kajo/docs/spec_kajo_monitor.md).
