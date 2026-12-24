# Kajo Suite UI Design System & Gallery Conformance Gap Audit

**Status:** Baseline Audit (`feat/design-system-v2` @ `1e34d94`)  
**Date:** 2026-12-23  
**Normative Sources Compared Against:**
- [`docs/design_system.md`](file:///home/mikolas/src/Kajo/docs/design_system.md) (v2 — Tokens §2.1, Geometry §2.2, Typography §3, Chrome & Breakpoints §4.1–§4.4, Search & Filter §5, Global Shortcuts §6, Iconography §7)
- [`data/defaults/styles/00-tokens.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/00-tokens.css) & [`data/defaults/styles/05-chrome.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/05-chrome.css)
- [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html) (Sections `00`–`16`)
- [`scripts/audit.sh`](file:///home/mikolas/src/Kajo/scripts/audit.sh) (`./scripts/audit.sh design`)

---

## 1. Executive Summary & Quantitative Baseline

While the Kajo suite shares surface colors, `0px` corner geometry, and `Fira Code` typography at the top level, individual applications drifted into parallel chrome, button, status bar, search, shortcut, and responsive implementations.

From the `./scripts/audit.sh design` and static source audit on `1e34d94`:
- **Structural Gates Currently Passing (`exit 0`):**
  - Manifest vs. GResource parity: **`12/12`** imported stylesheets cleanly registered in [`data/resources.gresource.xml`](file:///home/mikolas/src/Kajo/data/resources.gresource.xml).
  - Zero-radius invariant: **`0` violations** across [`data/defaults/styles/`](file:///home/mikolas/src/Kajo/data/defaults/styles) (sole permitted exception: `3px` on `.osk-key`).
- **Active Cross-Suite Conformance Gaps:**
  - **`0 / 8` standalone app windows** use canonical `window.kajo-window` / `.kajo-*` chrome primitives yet ([`05-chrome.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/05-chrome.css) was introduced at `1e34d94`).
  - **`80` raw hex color literals** remain outside `00-tokens.css` (concentrated in [`60-ide.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/60-ide.css): `40`, [`50-files-player.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/50-files-player.css): `14`, [`20-popovers-controls.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/20-popovers-controls.css): `10`, [`40-lock-greeter-osk.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/40-lock-greeter-osk.css): `7`, [`55-viewer.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/55-viewer.css): `5`, [`30-settings.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/30-settings.css): `4`).
  - **`9` CSS token value divergences** exist between `kajo-web` ([`cef_chrome_state.cc`](file:///home/mikolas/src/Kajo/src/web_cef/cef_chrome_state.cc)) and `00-tokens.css`, plus **`1,049` lines of dead legacy GTK CSS** ([`80-web.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/80-web.css)) and dead `window.shell-web-window` / `window.shell-web-picker` font-scaling rules in [`src/theme.c`](file:///home/mikolas/src/Kajo/src/theme.c).
  - **`kajo-files` lacks real recursive search:** `search_entry` filters only the active folder, ignores `Esc`, and wears a translucent glass `.shell-launcher-input` class on an opaque header bar.
  - **`Ctrl+Q`, `Ctrl+W`, `Ctrl+F`, `Ctrl+B`, `Ctrl+,`, and `F1` collide or are absent** across multiple apps (`Ctrl+B` is Sidebar in Viewer/Web, Build in Amiga, Page Up in IDE, and unbound in Settings/Files/Mod; `Alt+Left/Right` is History everywhere except Mod where it steps subsongs).
  - **`8` incompatible responsive breakpoint schemes** (`< 720`, `< 768`, `< 980`, `< 1020`, `< 860`/`< 640`, `< 900`/`< 1200`, header `GtkScrolledWindow`, or none at all in `kajo-ide`) instead of the canonical 4-tier `.col-s` (`460–639px`) / `.col-m` (`640–959px`) / `.col-l` (`960–1399px`) / `.col-xl` (`>= 1400px`) + `P0–P4` priority reflow model (`design_system.md` §4.1.1).
  - **Compositor / Greeter Visual Bugs:** `comp_switcher.c` falls back to `#ff3366` instead of `#0078d4`, and `src/greeter/main.c:625` applies misspelled `"greeter-Top-meta"`.

---

## 2. Suite-Wide Compliance Scorecard Matrix

| Binary / Target (`App ID`) | Window Frame | Header & Controls | Footer / Status | Search / Filter | Core Shortcuts (`Ctrl+Q/W/F/B/Esc/F1`) | Responsive Tiers | Tokens & Font Scale | Iconography | Gallery (`ui-gallery.html`) | Severity |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`kajo`** (`org.kajo.shell`) | Panel/Popover `1px` | 3-zone popovers clean | N/A | Launcher `GtkSearchEntry` + `Esc` | Escape / arrows in launcher & lock | Layer-shell sizing | `10-panel.css` `0` hex; `20-*`/`40-*` `17` hex + `3px` top on lock/auth | Launcher Emoji fallback + panel/popover symbolic | §06, §07, §09 | **LOW** |
| **`kajo-greeter`** (`org.kajo.greeter`) | Shares lock `1px` + `3px` top | Card + top bar | Footer bar | N/A | `Esc`, `Tab`, `Up/Down`, `Enter` | Centred card | `40-lock-*` `7` hex; **`greeter-Top-meta` typo** | Monochrome text/icons | Partial in §09 | **LOW** |
| **`kajo-comp`** (`org.kajo.comp`) | `1–2px` scene rects | Custom Cairo/Pango | N/A | Overview filter text via compositor | WM binds | Output-scaled | **#ff3366 fallback**, hardcoded `#0a0a0a`, hardcoded `10pt` Fira Code | Vector / Cairo primitives | Missing dedicated specimen | **MEDIUM** |
| **`kajo-settings`** (`org.kajo.Settings`) | Symmetric `1px` | `.settings-header-bar`, `.files-nav-btn` (`28px`) | `.settings-footer-bar` (`36px`) | Header `GtkSearchEntry` (`Ctrl+F`, `Esc`) | Has `Ctrl+Q/F/Esc`; missing `Ctrl+B/W/F1` | `>=960` wide, `<720` `compact-rail` + `narrow-col` | `30-settings.css` `4` hex + `30` inline C hex | `81` mixed Emoji / Unicode | Mentioned in §§03–06; no bento specimen | **MEDIUM** |
| **`kajo-files`** (`org.kajo.Files`) | Symmetric `1px` | `.settings-header-bar`, `28px` nav, `.shell-launcher-input` | `.files-status-bar` (`@metro-surface-3`, `12px`) | **Single-dir filter only; `Esc` doesn't clear** | Missing `Ctrl+Q/W/B/Shift+F/,/F1` | `<980` 2-row header; `<768` hide sidebar (no CSS classes) | `50-files-player.css` `14` hex, `2` `border-top:3px` | Symbolic ctx menus; `21` Emoji in chrome | §10 | **CRITICAL** |
| **`kajo-files --portal`** (`Chooser`) | Symmetric `1px` (`880×580` float) | Search in sub-toolbar (`tools_row`), not header | `.files-chooser-footer` (`Cancel`/`Accept`) | Single-dir filter only | Has `Ctrl+F/L`, `Esc`; missing `Ctrl+Q/B`, `Alt+Left/Right` | `<720` (`is_narrow`, no CSS class) | Shares `50-files-player.css` (`14` hex) | Symbolic + Emoji mix | Missing dedicated specimen | **HIGH** |
| **`kajo-player`** (`org.kajo.Player`) | Symmetric `1px` | Overlay header (`28px` `.files-nav-btn`) | Fullscreen HUD only (no idle status strip) | **None** in Queue drawer | Has `Ctrl+O/Q/W/I`; missing `Ctrl+F/B/,/F1` | `medium-col` (`768–1019`), `narrow-col` (`<768`), `<640` | Shares `50-files-player.css` (`14` hex) | `0` symbolic, `15` Emoji | Partial HUD in §09 | **HIGH** |
| **`kajo-mod`** (`org.kajo.Mod`) | `@metro-surface-0` + `1px` | Mode tabs (`32px`), overrides `.files-nav-btn` | `.mod-status-bar` (`@metro-surface-1`, `24px`, `10px`) | 2 plain `GtkEntry` boxes (no `Ctrl+F`) | Only `1–4`, `Space`, `Alt+Left/Right` (subsongs!); missing all `Ctrl+*` & `F1` | Closest: `compact-hdr <860`, `narrow-col <640`, `min <=480` | `70-mod.css` **`0` hex**; `2` C hexes | `0` symbolic, `13` Emoji | §13 stale (shows pre-v3 UI) | **HIGH** |
| **`kajo-viewer`** (`org.kajo.Viewer`) | Symmetric `1px` | `.viewer-tool-btn` (`24px`), overrides `.settings-close-btn` | `.viewer-status-strip` (`@metro-surface-3`, `26px`, `10.5px`) | `.viewer-inline-bar` (`Ctrl+F`, `Esc`, `F3`) — matches spec | Strong (`Ctrl+O/B/F/Q`, `Esc`, `F3`, `Alt+L/R`); missing `Ctrl+W/,/R/1..2/F1` | Single `<768` `narrow-col` | `55-viewer.css` `5` hex (`#ffffff` literal); `7` C hexes | `0` symbolic, `8` Emoji/Unicode | §15 | **MEDIUM** |
| **`kajo-ide`** (`org.kajo.IDE`) | **`border-top: 3px`** + `@metro-surface-0` | Mixes `.files-nav-btn` (`28px`) & `.ide-toolbar-btn` (`22px` `#1c1c1c`) | `.ide-status-bar` (`@metro-surface-bg`, `26px`, `11px`) | `/` / `Space s f` overlay, `Space s r/p` drawer | `Ctrl+F`=PgDn, `Ctrl+B`=PgUp, `Ctrl+W`=Pane; missing `Ctrl+Q/,`; has `F1` | **NONE** (clips at `<900px`) | **`60-ide.css` `40` hex**, `3` `3px` borders, `105` C hex | Symbolic + `34` Emoji | §11, §12 | **CRITICAL** |
| **`kajo-amiga`** (`org.kajo.Amiga`) | **`border-top: 3px`** + `@metro-surface-0` | **Scrolled header**, `.amiga-mini-btn` (`18px`), close override | `.amiga-status-bar` (`@metro-surface-2`, `22px`, `10px`) | Sidebar tab (`Ctrl+Shift+F`); plain `Ctrl+F` unbound | `Ctrl+B`=Build; missing `Ctrl+Q/W/F/F1` | `<900` / `<1200` (no `<640` tier) | `85-amiga.css` **`0` hex** (`2` `3px` borders); `5` C hex | `0` symbolic, `21` Emoji | §16 (missing nav link!) | **HIGH** |
| **`kajo-web`** (`org.kajo.Web`) | Frameless CEF + `1px` accent | HTML topbar (`--metro-surface-0`, bordered close button) | None | Find overlay (`Ctrl+F`) + Omnibar (`Ctrl+L`) + Palette (`Ctrl+K`) | Strong browser keys; missing `Ctrl+Q`, `F1` | CEF layout | **`9` token divergences** vs `00-tokens.css`; **`80-web.css` 1,049L dead** | **`16×16` stroke SVGs (benchmark)** | §14 | **HIGH** |

---

## 3. Per-Application Detailed Gap Analysis

### 3.1 `kajo` (`org.kajo.shell` — Panel, 22 Widgets, Popovers, Launcher, OSD, Notifications, Lock, OSK)
- **Files Audited:** [`src/panel.c`](file:///home/mikolas/src/Kajo/src/panel.c), [`src/widgets/widget.h`](file:///home/mikolas/src/Kajo/src/widgets/widget.h), [`src/launcher/`](file:///home/mikolas/src/Kajo/src/launcher), [`src/osd/`](file:///home/mikolas/src/Kajo/src/osd), [`src/notifications/`](file:///home/mikolas/src/Kajo/src/notifications), [`src/lock/`](file:///home/mikolas/src/Kajo/src/lock), [`src/osk/`](file:///home/mikolas/src/Kajo/src/osk), [`10-panel.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/10-panel.css), [`20-popovers-controls.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/20-popovers-controls.css), [`40-lock-greeter-osk.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/40-lock-greeter-osk.css).
- **Strengths:** [`10-panel.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/10-panel.css) has **`0` raw hex literals**; popovers follow the canonical 3-zone structure (`.popover-compact` / `.popover-medium` / `.popover-expanded`, `.shell-popover-header`, `.shell-popover-footer`); `.osk-key` is the sole intentional `3px` radius exception.
- **Concrete Gaps:**
  1. **Raw Hex Literals:** [`20-popovers-controls.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/20-popovers-controls.css) contains **`10` raw hex literals** (`#0c0c0c`, `#1e1e1e`, `#2a1215`, `#3a3a3a`, `#444444`, `#5c1e24`, `#aaaaaa`, `#dddddd`, `#e6e6e6`). [`40-lock-greeter-osk.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/40-lock-greeter-osk.css) contains **`7` raw hex literals** (`#050505`, `#9e9e9e`, `#dddddd`, `#f4f4f6`, `#f6f6fa`).
  2. **`border-top: 3px` Rules:** [`40-lock-greeter-osk.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/40-lock-greeter-osk.css#L25) and [`40-lock-greeter-osk.css:188`](file:///home/mikolas/src/Kajo/data/defaults/styles/40-lock-greeter-osk.css#L188) apply `3px` top borders on lock/greeter cards. Either standardize to symmetric `1px` or explicitly register full-screen modal auth cards as an exception.
  3. **Launcher Iconography:** [`src/launcher/`](file:///home/mikolas/src/Kajo/src/launcher) applies `.shell-launcher-emoji-icon` fallback where `.desktop` icon lookup misses.

### 3.2 `kajo-greeter` (`org.kajo.greeter`)
- **Files Audited:** [`src/greeter/main.c`](file:///home/mikolas/src/Kajo/src/greeter/main.c), [`40-lock-greeter-osk.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/40-lock-greeter-osk.css).
- **Strengths:** Shares `shell-lock-window`, `.lock-card`, `.lock-password-entry`, and `.lock-submit-btn` with `kajo`'s session lock.
- **Concrete Gaps:**
  1. **Dead Misspelled CSS Class (`src/greeter/main.c:625`):** `gtk_widget_add_css_class(host_lbl, "greeter-Top-meta");` uses an uppercase `T`, leaving the host metadata label unstyled if CSS expects lowercase `.greeter-top-meta`.
  2. **Token & Border Drift:** Inherits the `7` raw hex literals and `border-top: 3px` rules from [`40-lock-greeter-osk.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/40-lock-greeter-osk.css).
  3. **Gallery Gap:** [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html) §09 shows `.shell-lock-window` but omits `kajo-greeter` session/user/power bar controls.

### 3.3 `kajo-comp` (`org.kajo.comp` — Switcher, Overview, Screenshot UI)
- **Files Audited:** [`src/comp/comp_switcher.c`](file:///home/mikolas/src/Kajo/src/comp/comp_switcher.c), [`src/comp/comp_overview.c`](file:///home/mikolas/src/Kajo/src/comp/comp_overview.c), [`src/comp/comp_screenshot_ui.c`](file:///home/mikolas/src/Kajo/src/comp/comp_screenshot_ui.c), [`src/comp/comp_text.c`](file:///home/mikolas/src/Kajo/src/comp/comp_text.c).
- **Strengths:** Clean `0px` rect geometry and `1px`/`2px` borders driven by compositor accent config when initialized.
- **Concrete Gaps:**
  1. **Wrong Fallback Accent (`comp_switcher.c:48`):** `k_default_active` is `{ 1.0f, 0.2f, 0.4f, 1.0f }` (**`#ff3366`** hot pink!) instead of Kajo Cobalt Blue `#0078d4` (`{ 0.0f, 0.470588f, 0.831373f, 1.0f }`), unlike [`comp_overview.c:36`](file:///home/mikolas/src/Kajo/src/comp/comp_overview.c#L36) which defaults to `#0078d4`.
  2. **Color & Surface Drift (`comp_switcher.c:42-47`, `comp_overview.c:29`):** Hardcodes `#111111` (not `#101010` / `#141414`) and `#aaaaaa` unselected title text (vs `@metro-fg-secondary` `#a0a0a0`), and `#0a0a0a` backdrop in Overview.
  3. **Font Hardcoding (`comp_text.c:168,214`):** Hardcodes `"Fira Code, monospace 10"` instead of reading `theme.toml` `ui_font_family` / font scale.
  4. **Gallery Gap:** No dedicated specimen in [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html) covering the `Alt+Tab` switcher card, Overview workspace strip, or Screenshot dimension badge.

### 3.4 `kajo-settings` (`org.kajo.Settings`)
- **Files Audited:** [`src/settings/settings_window.c`](file:///home/mikolas/src/Kajo/src/settings/settings_window.c), [`src/settings/pages/`](file:///home/mikolas/src/Kajo/src/settings/pages), [`30-settings.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/30-settings.css).
- **Strengths:** Symmetric `1px solid @metro-accent` window border, full 3-tier Niri column layout down to `480px`, `Ctrl+F` focuses header `GtkSearchEntry`, `Esc` clears search text, `Ctrl+Q` closes window, docked `.settings-footer-bar` with explicit `SAVE & APPLY` / `REVERT`.
- **Concrete Gaps:**
  1. **Chrome Classes & Metrics:** Still uses `shell-settings-window`, `.settings-header-bar`, `button.files-nav-btn` (`28px` vs canonical `26px`), `.settings-close-btn` (`24px` min-height vs `26px`), and `.settings-footer-bar` (`36px` vs `.kajo-status-bar` `24px`, or explicit hybrid action footer status documentation).
  2. **Raw Hex Literals:** [`30-settings.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/30-settings.css) contains `4` preset preview literals (`#114348`, `#1b3a5c`, `#2a1d42`, `#2e2518`); `src/settings/` C code contains `30` inline hex strings (theme presets, live preview tiles).
  3. **Shortcuts (`settings_window.c:853-870`):** Has `Ctrl+F`, `Ctrl+Q`, and `Esc` (only clears non-empty text — doesn't return focus to content when already empty). **Missing `Ctrl+B`** (despite having the `[☰]` collapsible sidebar button `btn_rail`!), **missing `Ctrl+W`**, and **missing `F1`**.
  4. **Responsive Drift (`settings_window.c:627-629`):** Narrow breakpoint is `< 720px` (adding `.narrow-col` and `.compact-rail`), lacking the canonical `640–959px` `.compact-hdr` intermediate tier; float button collapses at `< 720px` (`is_narrow_mode`).
  5. **Iconography:** Uses `81` mixed Emoji/Unicode characters across sidebar items and page/card titles (`⚙`, `🎛`, `🎧`, `🎨`, `🌐`, etc.).
  6. **Gallery Gap:** No dedicated specimen in [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html) showing the 4-zone bento dashboard + `46px` icon rail (currently only in [`docs/kajo-settings-mockup.html`](file:///home/mikolas/src/Kajo/docs/kajo-settings-mockup.html)).

### 3.5 `kajo-files` (`org.kajo.Files`) — **CRITICAL GAP**
- **Files Audited:** [`data/ui/files_window.blp`](file:///home/mikolas/src/Kajo/data/ui/files_window.blp), [`src/files/files_window.c`](file:///home/mikolas/src/Kajo/src/files/files_window.c), [`src/files/files_window_views.c`](file:///home/mikolas/src/Kajo/src/files/files_window_views.c), [`src/files/files_window_keys.c`](file:///home/mikolas/src/Kajo/src/files/files_window_keys.c), [`50-files-player.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/50-files-player.css).
- **Strengths:** Clean symmetric `1px solid @metro-accent` frame, full breadcrumbs + `Ctrl+L` URI entry, hit-tested opaque context menus using **monochrome symbolic icons** (`.files-ctx-icon`), live progress bar, `Ctrl+1`/`Ctrl+2`, `Alt+Left/Right/Up`, `Space` Quick Look.
- **Concrete Gaps:**
  1. **Missing Recursive Search & Broken Filter Ergonomics (Critical):**
     - `search_entry` ([`files_window.blp:153`](file:///home/mikolas/src/Kajo/data/ui/files_window.blp#L153), `"Filter (Ctrl+F)..."`) only narrows `self->all_items` in the **single current folder** (`files_window_views.c:878-887`). There is **no recursive subfolder search**, no scope toggle (`[ THIS FOLDER | SUBFOLDERS ]`), and no `Ctrl+Shift+F` handler (`Ctrl+Shift+F` is unbound).
     - Pressing `Esc` in `files_window_keys.c:33-54` does **not** clear `search_entry` or return focus to Grid/List view.
     - Both `uri_entry` and `search_entry` ([`files_window.blp:147,157`](file:///home/mikolas/src/Kajo/data/ui/files_window.blp#L147)) apply `.shell-launcher-input` (translucent Aero glass styling from `20-popovers-controls.css:417`) inside an opaque header bar instead of opaque `.kajo-search-entry` / `.kajo-entry`.
  2. **Global Shortcuts Missing (`files_window_keys.c`):** **Missing `Ctrl+Q`**, **missing `Ctrl+W`**, **missing `Ctrl+B`** (despite having collapsible `btn_sidebar_toggle`!), **missing `Ctrl+Shift+F`**, **missing `Ctrl+,`**, **missing `F1`**.
  3. **Responsive Drift (`files_window.c:1642-1708`):** Thresholds are `< 980px` (`compact_hdr`) and `< 768px` (`is_narrow`), without adding `.compact-hdr` / `.narrow-col` classes on the window. On `< 980px`, `search_entry` is dynamically reparented into a second header row (`header_sub_bar`).
  4. **CSS Tokens, Chrome & Status Bar Drift ([`50-files-player.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/50-files-player.css)):**
     - `14` raw hex literals (`#000000`, `#1f1214`, `#363636`, `#4a1c20`, `#8c8c8c`, `#989898`, `#9a9a9a`, `#c8c8c8`, `#d6d6d6`, `#d8d8d8`, `#e6e6e6`, `#e8e8e8`, `#efefef`).
     - `2` deprecated `border-top: 3px` rules (`lines 384, 492`).
     - `.files-status-bar` (`line 463`) uses `@metro-surface-3`, `padding: 5px 12px`, and `12px` text vs canonical `.kajo-status-bar` (`@metro-surface-2`, `min-height: 24px`, `padding: 2px 10px`, `11px`).
     - Nav buttons use `.files-nav-btn` (`28px` vs canonical `26px`).
  5. **Iconography:** Header/ribbon/breadcrumbs mix `21` Emoji/Unicode symbols (`📁`, `📄`, `📋`, `📦`, `👁`, `🗑`, `🗗`).

### 3.6 `kajo-files --portal` (`org.kajo.Files.Chooser`)
- **Files Audited:** [`src/files/files_chooser.c`](file:///home/mikolas/src/Kajo/src/files/files_chooser.c).
- **Concrete Gaps:**
  1. **SearchPlacement & Filter-Only Limitation:** `search_entry` sits in a lower sub-toolbar (`tools_row`, line `1305`) instead of the header bar, and filters only the current folder (`chooser_rebuild_filtered_view`).
  2. **Responsive & Class Drift:** Uses `< 720px` (`is_narrow` at line `946`) vs `kajo-files`'s `< 980px`/`< 768px`, and does not apply `.compact-hdr`/`.narrow-col`.
  3. **Shortcuts (`files_chooser.c:1096-1132`):** Has `Esc`, `Ctrl+L`, `Ctrl+F`, `Ctrl+H`, `Space`, `Backspace`/`Alt+Up`; **missing `Ctrl+Q`**, **missing `Ctrl+B`** (despite having `btn_sidebar_toggle`), and **missing `Alt+Left/Right`** history navigation.
  4. **Gallery Gap:** No dedicated specimen in [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html).

### 3.7 `kajo-player` (`org.kajo.Player`)
- **Files Audited:** [`data/ui/player_window.blp`](file:///home/mikolas/src/Kajo/data/ui/player_window.blp), [`src/player/player_window.c`](file:///home/mikolas/src/Kajo/src/player/player_window.c), [`50-files-player.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/50-files-player.css).
- **Strengths:** Uses symmetric `1px` border, handles `Ctrl+O`, `Ctrl+Q`, `Ctrl+W`, `Ctrl+I`, `Space`, `Esc`, and auto-hides video overlay chrome smoothly.
- **Concrete Gaps:**
  1. **Chrome & CSS:** Shares `50-files-player.css` (`14` raw hexes, `2` `border-top: 3px` rules); header uses `.files-nav-btn` (`28px`); header shows only an overlay deck with no `.kajo-status-bar` in idle/queue mode.
  2. **Search / Shortcuts:** Queue & Chapters drawer (`GtkListView`/`navigation-sidebar`) has **no filter/search box (`GtkSearchEntry=False`)**; **`Ctrl+F` is unbound** (bare `F` toggles fullscreen); **`Ctrl+B` is unbound** (Queue drawer uses `Ctrl+P`); **missing `Ctrl+,` and `F1`**.
  3. **Responsive Drift (`player_window.c:1067-1104`):** Uses **`medium-col`** (`768–1019px`), **`narrow-col`** (`< 768px`), and an internal `compact` (`< 640px`), instead of canonical `640–959px` `.compact-hdr` / `< 640px` `.narrow-col`. Also collapses `btn_stats`, `btn_open`, and `btn_queue` to bare Emoji on `< 768px`.
  4. **Iconography:** `0` symbolic icons; `15` Emoji/Unicode glyphs (`🎬`, `📂`, `💬`, `🎧`, `📷`, `🔁`, `🔊`, `🗗`).

### 3.8 `kajo-mod` (`org.kajo.Mod`)
- **Files Audited:** [`src/mod/mod_window.c`](file:///home/mikolas/src/Kajo/src/mod/mod_window.c), [`src/mod/mod_library_view.c`](file:///home/mikolas/src/Kajo/src/mod/mod_library_view.c), [`src/mod/mod_playlist_view.c`](file:///home/mikolas/src/Kajo/src/mod/mod_playlist_view.c), [`70-mod.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/70-mod.css).
- **Strengths:** [`70-mod.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/70-mod.css) has **`0` raw hex literals**; symmetric `1px solid @metro-accent` window border; exemplary `1070px` / `710px` / `480px` zero-clipping responsive layout using `.compact-hdr` and `.narrow-col`.
- **Concrete Gaps:**
  1. **Critical Shortcut Deficit & Collisions (`mod_window.c:2263-2269`):** `on_key_pressed()` handles ONLY bare `1`–`4`, `Space`, and `Alt+Left`/`Alt+Right`.
     - **Direct Collision:** `Alt+Left`/`Alt+Right` steps Subsongs instead of Explorer folder Back/Forward!
     - **Missing Required Keys:** **`Ctrl+Q`** (Close Window), **`Ctrl+W`**, **`Ctrl+F`** (focus active Playlist or Library filter), **`Esc`** (clear active filter / close tree drawer), **`Ctrl+B`** (toggle Explorer left folder tree pane), **`Ctrl+O`** (Add/Open file), **`Ctrl+,`** (Settings → Mod), **`Ctrl+1..4`**, and **`F1`**.
  2. **Chrome & Primitive Drift:**
     - Window background uses `@metro-surface-0` instead of `@metro-surface-bg`.
     - Uses `.mod-mode-tab`, `.mod-seg-group`, and locally overrides `button.files-nav-btn` ([`70-mod.css:407,445`](file:///home/mikolas/src/Kajo/data/defaults/styles/70-mod.css#L407)) instead of `.kajo-mode-tab`, `.kajo-seg-group`, and `.kajo-tool-btn`.
     - `.mod-status-bar` uses `@metro-surface-1` and `10px` text (`min-height: 24px`) vs canonical `@metro-surface-2` and `11px`.
     - Filter boxes (`mod_playlist_view.c:251`, `mod_library_view.c:1367`) use plain `GtkEntry` rather than `GtkSearchEntry.kajo-search-entry` (no clear icon or `search-changed` debounce).
     - Header float collapse triggers at `< 760px` (`mod_window.c:452`) while `.compact-hdr` triggers at `< 860px`.
  3. **Iconography & Gallery Drift:** `0` symbolic icons (`13` Emoji glyphs: `🎹`, `📊`, `📋`, `🗂`, `📁`, `📦`); **Section `13` (`#sec-mod-player`) in [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html) is stale** — it displays the old pre-v3 layout instead of the shipped 2-pane Explorer + `>= 600px` Vertical Split layout.

### 3.9 `kajo-viewer` (`org.kajo.Viewer`)
- **Files Audited:** [`src/viewer/viewer_window.c`](file:///home/mikolas/src/Kajo/src/viewer/viewer_window.c), [`55-viewer.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/55-viewer.css).
- **Strengths:** Symmetric `1px solid @metro-accent` border; best-in-suite collapsible `.viewer-inline-bar` find UX (`Ctrl+F`, `Esc`, `F3`/`Shift+F3`, `Aa`, `0 / 0`); strong core bindings (`Ctrl+O`, `Ctrl+B`, `Ctrl+F`, `Ctrl+Q`, `Esc`, `Alt+Left/Right`, `Ctrl++/-/0`).
- **Concrete Gaps:**
  1. **Duplicate Component Primitives ([`55-viewer.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/55-viewer.css)):** Defines bespoke `button.viewer-tool-btn` (`24px`, `11px`) on `🗗 FLOAT / TILE` and toolbar buttons, bespoke `.viewer-seg-group`/`button.viewer-seg-btn` (`22px`, `10.5px`), and **overrides `.settings-close-btn`** (`lines 9-18`).
  2. **Status Bar & Raw Hexes:** `.viewer-status-strip` uses `@metro-surface-3`, `min-height: 26px`, `10.5px` (vs `@metro-surface-2`, `24px`, `11px`); `55-viewer.css` has `5` raw hexes (`#ffffff`, `#f4ecd8`, `#17191d`) and `viewer_*.c` has `7` inline hexes.
  3. **Shortcuts & Responsive Gaps:** **Missing `Ctrl+W`** (close window/doc), **missing `Ctrl+,`**, **missing `F1`**, and Markdown reloads on bare `r` instead of `Ctrl+R`/`F5` (`viewer_window.c:710`), while bare `r` rotates `90°` in PDF/Image. Uses single `< 768px` `narrow-col` threshold instead of canonical 3 tiers (`>=960` / `640–959` `.compact-hdr` / `<640` `.narrow-col`).
  4. **Iconography:** `0` symbolic icons; `8` Emoji/Unicode glyphs (`▤`, `📂`, `🔍`, `🔒`, `◀/▶` next to `←/→` convention).

### 3.10 `kajo-ide` (`org.kajo.IDE`) — **CRITICAL GAP**
- **Files Audited:** [`src/ide/ide_window.c`](file:///home/mikolas/src/Kajo/src/ide/ide_window.c), [`src/ide/ide_window_ui.c`](file:///home/mikolas/src/Kajo/src/ide/ide_window_ui.c), [`src/ide/ide_fsm_tables.c`](file:///home/mikolas/src/Kajo/src/ide/ide_fsm_tables.c), [`60-ide.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/60-ide.css).
- **Strengths:** Comprehensive `F1` Help Palette (model for the suite's `F1` shortcut contract), crisp 6-column Cairo gutter, `Ctrl++`/`-`/`0` zoom, `Space` leader chord discoverability.
- **Concrete Gaps:**
  1. **Zero Responsive Narrow Support (`responsive_css_classes=[]`):** No width breakpoints exist for header or workspace reflow; in Niri `480px` (`1/3`) and `710px` (`1/2`) columns the header button cluster overflows/clips.
  2. **Mixed Button Heights in Header & Asymmetric Frame:**
     - [`60-ide.css:5-9`](file:///home/mikolas/src/Kajo/data/defaults/styles/60-ide.css#L5-L9) overrides the window frame with **`border-top: 3px solid @metro-accent`** (`3` total `border-top: 3px` rules at lines `8, 422, 521`).
     - In [`ide_window_ui.c:870-965`](file:///home/mikolas/src/Kajo/src/ide/ide_window_ui.c#L870-L965), left view toggles use `files-nav-btn` (`28px`), `▶ BUILD` uses `action-btn-primary` (`30px` padded), and `🗗 FLOAT / TILE` uses `ide-toolbar-btn` (`22px`, literal `#1c1c1c`/`#2e2e2e`!) — **three incompatible button heights on the same header bar**, and `btn_float` never collapses to `🗗`.
  3. **Highest Raw Hex Debt in Suite:** [`60-ide.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/60-ide.css) contains **`40` raw hex literals** (including `#1c1c1c`, `#2e2e2e`, `#dcdcdc`, `#0d0d0d`, `#151515`, `#1e1e1e`, `#383838`, `#666666`) and `src/ide/` contains **`105` inline hex literals** (mix of syntax/Cairo drawing + UI chrome).
  4. **Status Bar & Shortcuts:** `.ide-status-bar` uses `@metro-surface-bg`, `26px`, `padding: 0 12px 0 0` (vs `@metro-surface-2`, `24px`); **`Ctrl+Q` is missing**; **`Ctrl+,` is missing**; **`Ctrl+F` = Page Down** ([`ide_fsm_tables.c:467`](file:///home/mikolas/src/Kajo/src/ide/ide_fsm_tables.c#L467)), **`Ctrl+B` = Page Up** (`line 462`), **`Ctrl+W` = Cycle Pane Focus** (`line 505`, colliding with Close Tab/Buffer).
  5. **Iconography:** Mixes symbolic icons with `34` Emoji glyphs (`🌲`, `🗺`, `📖`, `🔍`, `❓`, `💾`, `🐞`, `🎞`).

### 3.11 `kajo-amiga` (`org.kajo.Amiga`) — **HIGH GAP**
- **Files Audited:** [`src/amiga/amiga_window.c`](file:///home/mikolas/src/Kajo/src/amiga/amiga_window.c), [`src/amiga/amiga_window_chrome.c`](file:///home/mikolas/src/Kajo/src/amiga/amiga_window_chrome.c), [`src/amiga/amiga_window_search.c`](file:///home/mikolas/src/Kajo/src/amiga/amiga_window_search.c), [`85-amiga.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/85-amiga.css).
- **Strengths:** [`85-amiga.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/85-amiga.css) has **`0` raw hex literals**; clean provenance badges; `Ctrl+O`, `Ctrl+,`, `Ctrl+Shift+F`, `Alt+Left/Right` wired cleanly.
- **Concrete Gaps:**
  1. **Deprecated Header Scroll Wrapper & Micro Chrome ([`amiga_window_chrome.c:245-295`](file:///home/mikolas/src/Kajo/src/amiga/amiga_window_chrome.c#L245-L295)):** Wraps the entire header bar in a horizontal `GtkScrolledWindow` (`GTK_POLICY_EXTERNAL`), forces header buttons (`◧`, `⬓`, `◨`, `⚙`, `🗗`) into tiny `18px` / `9.5px` `.amiga-mini-btn.amiga-hdr-icon-btn` tiles (`🗗` is permanently icon-only), and overrides `.settings-close-btn` ([`85-amiga.css:100`](file:///home/mikolas/src/Kajo/data/defaults/styles/85-amiga.css#L100)).
  2. **Asymmetric Borders & Micro Status Bar:** Applies **`border-top: 3px solid @metro-accent`** on both `window.shell-amiga-window` (`line 10`) and `window.shell-amiga-modal` (`line 456`); invents `togglebutton.amiga-seg-btn` and `.amiga-status-bar` (`22px`, `10px`).
  3. **Shortcuts (`amiga_window.c:983-1025`):** **Missing `Ctrl+Q`**, **missing `Ctrl+W`**, **missing plain `Ctrl+F`**, **missing `F1`**, and **colliding `Ctrl+B` = Build** (instead of Left Sidebar toggle).
  4. **Responsive & Iconography:** Only uses `< 900px` / `< 1200px` thresholds (`amiga_window.c:1045`) with no `< 640px` tier; `0` symbolic icons (`21` Emoji glyphs: `🔨`, `🐞`, `🔎`, `📁`, `📂`, `🔧`, `🔌`).

### 3.12 `kajo-web` (`org.kajo.Web` — Chromium/CEF Alloy Views) — **HIGH GAP**
- **Files Audited:** [`src/web_cef/cef_chrome_state.cc`](file:///home/mikolas/src/Kajo/src/web_cef/cef_chrome_state.cc), [`src/web_cef/cef_chrome_assets_bar.cc`](file:///home/mikolas/src/Kajo/src/web_cef/cef_chrome_assets_bar.cc), [`src/web_cef/cef_chrome_pages.cc`](file:///home/mikolas/src/Kajo/src/web_cef/cef_chrome_pages.cc), [`src/web_cef/cef_window.cc`](file:///home/mikolas/src/Kajo/src/web_cef/cef_window.cc), [`src/web_cef/cef_window_events.cc`](file:///home/mikolas/src/Kajo/src/web_cef/cef_window_events.cc), [`80-web.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/80-web.css), [`src/theme.c`](file:///home/mikolas/src/Kajo/src/theme.c).
- **Strengths:** Its `16×16` crisp monochrome inline stroke SVGs (`cef_chrome_assets_bar.cc:289-331`) set the iconography standard for Design System §7; comprehensive browser shortcut set (`Ctrl+T/W/L/F/B/R/,/K`, `Alt+Left/Right`, `F11/F12`); exposes live typography CSS variables.
- **Concrete Gaps:**
  1. **Cross-Engine Token Drift (`cef_chrome_state.cc:166-177`):** **`9` semantic/surface tokens diverge from `00-tokens.css`:**
     - `--metro-surface-0`: `#111111` (GTK `#101010`)
     - `--metro-surface-1`: `#141414` (GTK `#121212`)
     - `--metro-surface-2`: `#181818` (GTK `#161616`)
     - `--metro-surface-3`: `#1a1a1a` (GTK `#181818`)
     - `--metro-surface-4`: `#222222` (GTK `#1a1a1a`)
     - `--metro-border-strong`: `#3c3c3c` (GTK `#333333`)
     - `--metro-fg`: `#ececec` (GTK `#ffffff`)
     - `--metro-fg-dim`: `#9a9a9a` (GTK `#888888`)
     - `--metro-success`: `#2ea043` (GTK `#10893e`), `--metro-warning`: `#d97706` (GTK `#ff8c00`)
     - Private window accent uses `#b146c2` (`cef_chrome_state.cc:156`, `cef_app.cc:721`) instead of `@metro-magenta` `#b4009e`.
     - Internal `kajo://` pages (`cef_chrome_pages.cc:55`) define a **third** duplicate palette (`--bg0:#111111;--bg3:#1e1e1e;--ok:#2ea043;--warn:#d97706`).
  2. **Chrome & Style Drift:** Topbar background (`cef_chrome_assets_bar.cc:18`) uses `--metro-surface-0` instead of GTK's Header Bar `@metro-surface-3`; `.btn.close` (`line 55`) carries a `1px solid var(--metro-border)` box instead of GTK's borderless `.kajo-close-btn`.
  3. **Dead Legacy GTK Code:** [`data/defaults/styles/80-web.css`](file:///home/mikolas/src/Kajo/data/defaults/styles/80-web.css) (`1,049` lines) + all `window.shell-web-window` / `window.shell-web-picker` selectors in [`src/theme.c:617-735`](file:///home/mikolas/src/Kajo/src/theme.c#L617-L735) are completely unused by the Chromium/CEF UI.
  4. **Missing Shortcuts:** No **`Ctrl+Q`** to close the browser window cleanly and no **`F1`** alias to open the command/help palette (`Ctrl+K`).

---

## 4. Interactive UI Gallery ([`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html)) Coverage Gaps

1. **Missing Top-Nav Link (`#sec-amiga`):** The `<nav class="gallery-nav">` jumps from `00` to `15 KAJO VIEWER`, omitting **`16 KAJO AMIGA`**, making Section 16 unreachable from the sticky navigation bar.
2. **Stale Specimen in Section 13 (`#sec-mod-player`):** Still illustrates the pre-v3 `kajo-mod` controls rather than the shipped v3 2-pane Windows-Explorer Library (`mod_library_view.c`) and `>= 600px` Vertical Split (`70-mod.css`).
3. **Missing Dedicated Application Specimens:**
   - `kajo-settings`: 4-zone Bento layout (`46px` icon rail, `58px` telemetry deck, 2-col card grid, `36px` docked action footer) is only in `docs/kajo-settings-mockup.html`.
   - `kajo-files --portal`: FileChooser portal dialog (`org.kajo.Files.Chooser`, `880×580` float, footer filter/filename/cancel/accept) has no gallery specimen.
   - `kajo-greeter` & `kajo-comp`: Session/user greeter bar and compositor `Alt+Tab` switcher / Overview / Screenshot selection badges have no dedicated gallery cards.

---

## 5. Prioritized Phase 2 Conformance Roadmap

Execute app migrations in 5 bounded, verified waves (each compiled cleanly, tested via `meson test` + `asan-test.sh`, and visually inspected with `scripts/ui-shot.sh`):

1. **Wave 1 — Shared Foundation, Dead CSS Removal & Token Sync:**
   - Extract shared GTK4 chrome helpers (`src/common/kajo_chrome.[ch]`: `KajoChromeHeader`, `KajoChromeStatusBar`, **`KajoResponsiveController`** implementing `.col-s`/`.col-m`/`.col-l`/`.col-xl`, Footprint Class A/B/C, `P0–P4` priority shedding, `⋯` overflow menu & universal `--column-width`, plus shared shortcut dispatcher & `F1` shortcut sheet dialog) and add `min_width_px = 960` compositor hints in `rules.toml` for Class C studios.
   - Sync `cef_chrome_state.cc` and `cef_chrome_pages.cc` tokens 1-to-1 with `00-tokens.css` (plus `@metro-magenta` `#b4009e`), remove dead `80-web.css` and `shell-web-*` rules in `src/theme.c`, fix `comp_switcher.c` `#ff3366` fallback -> `#0078d4`, and fix `src/greeter/main.c:625` `greeter-Top-meta` typo.
2. **Wave 2 — Daily Browsers & Audio (`kajo-files` + Portal Chooser, `kajo-mod`, `kajo-settings`):**
   - **`kajo-files`:** Implement async recursive subfolder search (`Ctrl+Shift+F` + `[ THIS FOLDER | SUBFOLDERS ]` scope pills), wire `Esc` filter clear + blur, `Ctrl+Q`/`Ctrl+W`/`Ctrl+B`/`Ctrl+,`/`F1`, remove `.shell-launcher-input` glass class in favor of opaque `.kajo-search-entry`, and adopt `.kajo-*` header/status/3-tier breakpoints (and align `files_chooser.c`).
   - **`kajo-mod`:** Wire `Ctrl+Q`, `Ctrl+W`, `Ctrl+F`, `Esc`, `Ctrl+B` (tree toggle), `Ctrl+O`, `Ctrl+,`, `Ctrl+1..4`, `F1`; move subsongs off `Alt+Left/Right` (to `Alt+Up/Down` or `[/]`) so Explorer folder history uses `Alt+Left/Right`; migrate to `.kajo-*` chrome classes & `GtkSearchEntry`.
   - **`kajo-settings`:** Add `Ctrl+B` (rail toggle), `Ctrl+W`, `F1`, `Esc` focus return, and align `640–959px` `.compact-hdr` / `<640px` `.narrow-col`.
3. **Wave 3 — Viewers & Media (`kajo-viewer`, `kajo-player`, `kajo-web`):**
   - **`kajo-viewer`:** Replace bespoke `.viewer-tool-btn` / `.viewer-seg-btn` / `.viewer-status-strip` / `.settings-close-btn` override with `.kajo-*` classes, align `<640px`/`640–959px` tiers, add `Ctrl+W`, `Ctrl+,`, `Ctrl+R`/`F5` Markdown reload, `Ctrl+1..2`, `F1`.
   - **`kajo-player`:** Add Queue search filter (`Ctrl+F`), `Ctrl+B` Queue toggle, `Ctrl+,`, `F1`, `.kajo-*` button heights, and canonical breakpoints (`compact-hdr` / `narrow-col`).
   - **`kajo-web`:** Add `Ctrl+Q` close window, alias `F1` to palette, align topbar `--metro-surface-3` + borderless close button + exact `00-tokens.css` variables.
4. **Wave 4 — IDEs (`kajo-ide`, `kajo-amiga`), Raw Hex Elimination & Monochrome Symbolic Icons:**
   - Remove `border-top: 3px` window frames; eliminate the `40` raw hexes in `60-ide.css` and `20-popovers-controls.css` / `40-lock-greeter-osk.css` / `50-files-player.css`.
   - **`kajo-ide`:** Unify header buttons to `.kajo-tool-btn` (`26px`), implement 3-tier narrow header/drawer reflow (`min-width <= 460px`), resolve `Ctrl+Q`/`Ctrl+,`/`Ctrl+W`/`Ctrl+B` alignment respecting modal editing.
   - **`kajo-amiga`:** Remove horizontal `GtkScrolledWindow` around header, replace `18px` header icons and `border-top: 3px` with `.kajo-*` chrome, move Build from `Ctrl+B` to `Ctrl+Shift+B`/`F7` (freeing `Ctrl+B` for sidebar toggle), add `Ctrl+Q`/`Ctrl+F`/`F1` and `<640px` narrow tier.
   - Replace remaining mixed Emoji icons in chrome buttons across GTK apps with monochrome symbolic/stroke icons (`docs/design_system.md` §7).
5. **Wave 5 — Gallery Parity & Strict Automated Enforcement:**
   - Update [`docs/ui-gallery.html`](file:///home/mikolas/src/Kajo/docs/ui-gallery.html) (`16 KAJO AMIGA` nav link, v3 `kajo-mod` Explorer/Split in §13, plus `kajo-settings`, Portal Chooser, `kajo-greeter`, and `kajo-comp` specimens).
   - Convert `./scripts/audit.sh design` baseline drift counters (raw hexes, `kajo-web` token parity, `border-top: 3px`, `Ctrl+Q`/`F`/`B` coverage) into hard non-zero CI checks.
