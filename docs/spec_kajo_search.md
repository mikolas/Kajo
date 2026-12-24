# Specification: Unified Search, Index Daemon (`kajo-indexd`) & App Domain Indexing (`docs/spec_kajo_search.md`)

**Status:** Implemented (Phases 1–3 complete on branch `feat/unified-search`)  
**Target Binaries:** `kajo-indexd`, `kajo`, `kajo-settings`, `kajo-mod`, and standalone GTK suite apps (`kajo-files`, `kajo-player`, `kajo-ide`, `kajo-amiga`, `kajo-viewer`)  
**Shared Cores:** `src/common/kajo_match.{h,c}`, `src/common/kajo_search_db.{h,c}`  
**Config Integration:** `KajoConfigStore` domain `search.toml` (`src/config/schemas/schema_search.c`)  
**Core Dependencies:** `glib-2.0`, `gio-2.0`, `sqlite3`, Linux `inotify` (`<sys/inotify.h>`) — **zero new external dependencies**

---

## 1. Objectives, Architecture & Time-to-Value Ordering

Search across Kajo currently suffers from two separate problems:
1. **Interaction & matching drift:** `Ctrl+F` hotkeys are uniform across the suite, but placements, widgets, `Esc` behavior, UTF-8 casefolding, whitespace handling, and multi-token/fuzzy matching diverge across `launcher`, `files`, `settings`, `player`, `mod`, `ide`, and `amiga`.
2. **Missing persistent fast search across disk roots and `kajo-mod` libraries:** Searching across all `kajo-mod` roots (`"ocean"` across C64 `.sid` / Amiga modules) or quickly finding files from the launcher currently has no persistent index. Heavy central format-plugin daemons (`localsearch`, `baloo`) bloat dependencies and crash on malformed media, while periodic crawlers (`dsearch`, `plocate`) miss newly added files and waste battery/SSD writes.

To deliver immediate daily value without over-engineering, implementation is split into **three sequential layers (Phases)**:

| Phase | Scope | Immediate Value Delivered |
| :--- | :--- | :--- |
| **Phase 1 — Matcher & Suite Search Parity** | Shared UTF-8 ranked matcher (`kajo_match`), find/filter Chrome & `Esc` fixes across existing apps | Multi-word, Nordic UTF-8, and consistent `Ctrl+F` / `.kajo-find-bar` / `Esc` behavior across the entire desktop immediately. |
| **Phase 2 — `kajo-indexd`, Launcher `/` & `kajo-settings`** | Thin `inotify` + SQLite WAL/FTS5 daemon (`files` table), read-only query helper (`kajo_search_db`), Launcher `/` file search, `search.toml` + `kajo-settings --page search` | Sub-5ms general file search right from the launcher (`/`) with real-time `inotify` updates and explicit root/exclusion controls. |
| **Phase 3 — App-Fed Domain Indexing (`kajo-mod` First)** | App-fed `app_entries` (`domain = 'mod'`), fast 124B PSID/RSID header parser, optional opt-in STIL indexing, archive member indexing, `kajo-mod` `[ THIS FOLDER \| ALL ROOTS ]`, Launcher `/` cross-domain launch | Search `"ocean"` across every `kajo-mod` root instantaneously (finding both `Ocean_Loader_1.sid` and games released by `"1985 Ocean"`), and launch hits directly from launcher `/`. |

### Core Design Principle: Thin Core Indexer + App-Fed Domain Metadata

- **`kajo-indexd` indexes files ONLY (never parses document/media formats):** It links only GLib/GIO, SQLite3, and Linux `inotify`. It tracks `path`, `dir_path`, `name`, `ext`, `size`, `mtime_ns`, `inode`, and `is_dir`. No PDF, EXIF, tracker, or SID libraries run inside the daemon.
- **Applications own and feed their own domain records:** Each application reads its own library formats (using libraries it already links) and sends lightweight clean metadata rows to `kajo-indexd` over IPC (`domain = 'mod'`, etc.).
- **SQLite WAL concurrent readers + single writer:** Queries in `kajo`, `kajo-mod`, and future consumers open `index.db` directly via `SQLITE_OPEN_READONLY` (~1–3 ms latency, zero IPC round-trip, continues working even if the daemon restarts). Mutations flow through `kajo-indexd` via `$XDG_RUNTIME_DIR/kajo-index.sock` to eliminate `SQLITE_BUSY` lock contention.
- **Resource discipline (`AGENTS.md §4.D`, `§8`):** `< 0.05%` idle CPU (event-driven `inotify`, zero periodic background timers), bounded watch count, and **zero edits to `populate_app_index()` in [`src/launcher/launcher_surface.c`](file:///home/mikolas/src/Kajo/src/launcher/launcher_surface.c)**.

---

## 2. Phase 1 — Suite-Wide Search Uniformity & Shared Matcher (`kajo_match`)

### 2.1 Observed Gaps in the Current Codebase (Remediated in Phase 1)

| Component | Current Defect Observed | Phase 1 Remediation |
| :--- | :--- | :--- |
| **`src/files/files_model.c`** (`kajo_file_item_matches_filter`) | Raw single-substring `strstr` only; query is **not whitespace-trimmed** (trailing space breaks match); multi-word queries (`"report 2026"`) fail unless contiguous. | Trim whitespace + route through shared `kajo_match_tokens()` (multi-token AND + glob `*`/`?` preservation). |
| **`src/settings/settings_window.c`** (`apply_sidebar_visibility_and_filter`) | Uses `g_ascii_strdown` (breaks non-ASCII labels/keywords); requires contiguous substring; shows blank sidebar with no `"No matching settings"` hint when 0 rows match. | Route through `kajo_match_fields()` (UTF-8 folded multi-token + subsequence score) and show a `.kajo-muted-hint` empty-state row when `visible_count == 0`. |
| **`src/player/player_queue.c` & `player_window.c`** | Uses `g_ascii_strdown` + contiguous `strstr`; `Esc` only clears filter while `queue_search_entry` has focus (stays stuck after clicking a track). | Route `track_matches_filter()` through `kajo_match_text()` (UTF-8 multi-token); let window `Esc` handler clear active `queue_search_entry` text whenever non-empty before falling back. |
| **`src/mod/mod_library_view.c`** (`node_text_matches`, `on_lib_search_changed`) | Uses `g_ascii_strdown` + contiguous `strstr` (breaks on Nordic/European chars like `Hülsbeck` vs `HÜLSBECK` and multi-word queries). | Route `node_text_matches()` and Playlist filter through `kajo_match_text()` (UTF-8 folded multi-token match). |
| **`src/ide/ide_picker.c` & `src/ide/ide_window*.c`** | `ide_fuzzy_score()` uses `g_ascii_tolower` (fails UTF-8); `Ctrl+F` uses a non-editable bottom `GtkLabel` (`inline_search_bar`) with no cursor/paste/`[Aa]`/`N/M`; `.shell-launcher-input` class used inside opaque `ide_picker.c` & `ide_search.c` windows. | Upgrade `ide_fuzzy_score()` wrapper to `kajo_match_fuzzy_utf8()`; wire `Ctrl+F` to a real collapsible top `.kajo-find-bar` (matching [`viewer_window.c`](file:///home/mikolas/src/Kajo/src/viewer/viewer_window.c#L1361-L1404)), while keeping Vim `/` fast-path working; replace `.shell-launcher-input` with `.kajo-search-entry` / `.kajo-entry`. |
| **`src/amiga/amiga_window_search.c` & `amiga_window.c`** | Left sidebar `search_entry` requires pressing `Enter`, omits `--smart-case` in `rg`, shows no busy/count/empty state, lacks `Esc` clear/refocus, and has no in-buffer `Ctrl+F` find. | Upgrade sidebar search to live debounced (`180ms`) `rg --smart-case` with `.kajo-search-entry`, match-count/busy badge, and `Esc` dismiss/refocus editor; add top `.kajo-find-bar` for in-buffer `Ctrl+F` while `Ctrl+Shift+F` focuses workspace `rg`. |
| **`src/launcher/launcher_surface.c`** (`update_launcher_results`) | Contiguous `strstr` only for bare app search, `:` emoji, and `w:` windows; typing `"kvw"` or `"files portal"` finds nothing. | Keep `populate_app_index()` untouched; route query scoring in `update_launcher_results()` through `kajo_match_fuzzy()` and sort matched apps by `(score, launch_count)` descending. |

### 2.2 Shared Matching Engine *(Proposed: `src/common/kajo_match.{h,c}`)*

All GTK-free string normalization and matching live in `kajo_match`:

```c
typedef enum {
    KAJO_MATCH_SUBSTRING = 0, /* Exact / prefix / contiguous substring + multi-token AND */
    KAJO_MATCH_FUZZY     = 1, /* Substring tiers + ordered subsequence fuzzy fallback + glob */
} KajoMatchMode;

typedef struct {
    gboolean matched;
    int      score; /* Higher = better: exact > prefix > substring > multi-token > fuzzy */
} KajoMatchResult;

char           *kajo_match_fold(const char *str); /* g_strstrip + g_utf8_casefold */
KajoMatchResult kajo_match_text(const char *query, const char *candidate, KajoMatchMode mode);
KajoMatchResult kajo_match_fields(const char *query, const char *const *fields, gsize n_fields, KajoMatchMode mode);
```

- **Default contract:**
  - Queries are always whitespace-trimmed and UTF-8 casefolded once per filter update (`kajo_match_fold`).
  - **Tier 1 (Exact / Prefix):** `score >= 1000`.
  - **Tier 2 (Contiguous Substring):** `score >= 500` (plus word-boundary bonus).
  - **Tier 3 (Multi-Token AND):** Space-separated tokens matched independently anywhere in any candidate field (order-independent, e.g. `"ocean 1985"` matches `"1985 Ocean Software"`).
  - **Tier 4 (Subsequence Fuzzy, `KAJO_MATCH_FUZZY` only):** For Pickers (`kajo-ide`, Launcher) and ranked lists so `"kvw"` finds `kajo-viewer` without cluttering strict file/document filters.
  - **Glob fast-path:** When query contains `*` or `?`, `g_pattern_spec_match_string()` on folded strings takes precedence (used by `kajo-files` & `--portal`).
  - **In-document / In-buffer Find** (`kajo-viewer`, `kajo-web`, `kajo-ide` `.kajo-find-bar`, `kajo-amiga` `.kajo-find-bar`) explicitly **never** uses fuzzy matching — only exact/smart-case literal substring search.

### 2.3 Phase 1 Acceptance Criteria & Verification

1. Unit suite `tests/test_kajo_match.c`: tests UTF-8 Nordic folding (`ä`/`Ä`, `ö`/`Ö`, `ü`/`Ü`), whitespace trimming, multi-token unordered matching, glob patterns, and ranked fuzzy scoring under ASan.
2. Zero compiler warnings (`meson compile -C builddir`), `./scripts/audit.sh design` exits `0`, `scripts/ui-shot.sh` confirms `.kajo-find-bar` alignment in `kajo-ide` and `kajo-amiga` across `L`/`M`/`S`, `meson test` and `scripts/asan-test.sh` pass 100%.

---

## 3. Phase 2 — File Index Daemon (`kajo-indexd`), Launcher `/` & `kajo-settings` Page

### 3.1 SQLite WAL + FTS5 Schema (`~/.cache/kajo/index.db`)

Managed exclusively by `kajo-indexd` with `PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=ON;`:

```sql
CREATE TABLE roots (
    id          INTEGER PRIMARY KEY,
    path        TEXT NOT NULL UNIQUE,
    source      TEXT NOT NULL,          -- 'user' | 'app:mod' | ...
    recursive   INTEGER NOT NULL DEFAULT 1,
    added_at_ns INTEGER NOT NULL
);

CREATE TABLE files (
    id          INTEGER PRIMARY KEY,
    root_id     INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,
    path        TEXT NOT NULL UNIQUE,
    dir_path    TEXT NOT NULL,
    name        TEXT NOT NULL,
    ext         TEXT NOT NULL DEFAULT '',
    size        INTEGER NOT NULL DEFAULT 0,
    mtime_ns    INTEGER NOT NULL,
    inode       INTEGER NOT NULL DEFAULT 0,
    is_dir      INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX idx_files_dir  ON files(dir_path);
CREATE INDEX idx_files_ext  ON files(ext);

-- Application-fed domain metadata rows (noise-free, cleaned automatically on file delete)
CREATE TABLE app_entries (
    id              INTEGER PRIMARY KEY,
    domain          TEXT NOT NULL,      -- 'mod', 'web', ...
    file_id         INTEGER REFERENCES files(id) ON DELETE CASCADE,
    uri             TEXT NOT NULL UNIQUE, -- POSIX path or archive:///path#member
    root_path       TEXT NOT NULL,
    title           TEXT NOT NULL DEFAULT '',
    subtitle        TEXT NOT NULL DEFAULT '',
    tags            TEXT NOT NULL DEFAULT '',
    description     TEXT NOT NULL DEFAULT '',
    launcher_expose INTEGER NOT NULL DEFAULT 1,
    source_mtime_ns INTEGER NOT NULL
);
CREATE INDEX idx_app_domain_file ON app_entries(domain, file_id);
CREATE INDEX idx_app_domain_root ON app_entries(domain, root_path);

-- Ranked FTS5 search index over both raw file names/paths and app_entries
-- Columns map cleanly to BM25 weights: name(10), title(9), subtitle(5), tags(4), path(2), description(1)
CREATE VIRTUAL TABLE fts_docs USING fts5(
    entity_kind UNINDEXED, -- 'file' | 'app'
    domain      UNINDEXED, -- '' for raw files, 'mod', ...
    entity_id   UNINDEXED, -- files.id or app_entries.id
    name,
    title,
    subtitle,
    tags,
    path,
    description,
    tokenize = 'unicode61 remove_diacritics 2'
);

-- Trigram auxiliary table for short arbitrary substring queries (e.g. '6581', 'huls')
CREATE VIRTUAL TABLE fts_trigram USING fts5(
    entity_kind UNINDEXED,
    domain      UNINDEXED,
    entity_id   UNINDEXED,
    name,
    title,
    subtitle,
    tags,
    path,
    description,
    tokenize = 'trigram'
);
```

- **Why keep `fts_docs` + `fts_trigram`:** `unicode61` handles prefix tokens (`oce*`), multi-word AND (`"ocean loader"`), and diacritic folding (`"hulsbeck"` ↔ `"Hülsbeck"`) cleanly; for tokens `>= 3` characters matching inside filenames like `turrican` (`rican`) or `6581`, `fts_trigram` gives sub-5ms arbitrary-substring hits without linear table scans. Queries `< 3` chars fall back safely to prefix / `LIKE` on `files.name`.

### 3.2 Indexing Daemon Design (`kajo-indexd`, `src/index/`)

1. **Systemd User Unit (`data/kajo-indexd.service`):**
   - Runs as a standalone session daemon (`Nice=19`, `IOSchedulingClass=idle`, `MemoryHigh=256M`) — keeps all `inotify` and SQLite write churn completely out of `kajo` compositor/panel UI processes.
2. **Scoped `inotify` Watch Strategy (No Blind `$HOME` Watching):**
   - Watches **only** configured non-excluded directories under `roots` (`IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_DELETE_SELF | IN_MOVE_SELF`).
   - Built-in hard exclusions (never watched, never walked): `.git`, `node_modules`, `builddir`, `build`, `target`, `.cache`, `.local/share/Trash`, `.wine`, `.steam`, `SteamLibrary`, `*.tmp`, `*.part`, `*.crdownload`, plus optional `.kajoignore` files inside roots and user patterns in `search.toml`.
   - **Write Coalescing:** Events accumulate in a hash table keyed by path and flush via a `400 ms` `g_timeout_add` idle/debounce timer in single batched SQLite WAL transactions (`BEGIN IMMEDIATE ... COMMIT`), preventing write amplification during downloads, builds, or archive unpacks.
   - **Watch Cap Protection:** Enforces configurable `max_watches` (default `131072`, range `4096..524288`, clamped to 80% of `/proc/sys/fs/inotify/max_user_watches`). If hit, halts watch expansion cleanly and exposes a clear `watch_limit_reached` warning in IPC status and `kajo-settings --page search`.
3. **Startup Reconciliation (Non-Blocking Chunked BFS Walk):**
   - On daemon launch (and when a genuinely new root is added or `reindex` is triggered), performs a `G_PRIORITY_LOW` idle chunked per-directory walk comparing `(mtime_ns, size, inode)` against `files` via `idx_files_root_dir ON files(root_id, dir_path)`, committing in ~25 ms slices and running `sqlite3_wal_checkpoint_v2(..., SQLITE_CHECKPOINT_PASSIVE, ...)` on completion. `register_root` is idempotent on already-watched roots so repeated client sync calls never restart an active walk. Once synced, `kajo-indexd` sleeps on `inotify` and Unix socket events (`0.00%` idle CPU).
4. **Targeted App Enrichment (`kajo-mod`):**
   - `kajo-indexd` starts cleanly on demand via `kajo_index_client_ensure_running()` (trying `systemctl --user start kajo-indexd.service` then `kajo-indexd`). Apps sync dirty domain metadata (`kajo_search_db_get_dirty_files_for_exts()`) on startup, root refresh, and while `status.scanning` is `true` (live `domain_dirty` push broadcasts are deferred).

### 3.3 Shared DB Reader & IPC Client *(Proposed: `src/common/kajo_search_db.{h,c}`)*

```c
typedef struct {
    char    *uri;          /* POSIX path or virtual URI (archive:///...) */
    char    *path;         /* backing filesystem path */
    char    *title;
    char    *subtitle;
    char    *tags;
    char    *domain;       /* "" for raw file, "mod", ... */
    gint64   file_id;
    gint64   size;
    gint64   mtime_ns;
    gboolean is_dir;
    double   rank;
} KajoSearchResult;

typedef struct {
    const char *domain;        /* NULL = all launcher-exposed + files; "files"; "mod" */
    const char *root_prefix;   /* Optional directory/root scope filter */
    const char *query;         /* Supports space tokens + field qualifiers ext:, in:, artist:, chip: */
    gboolean    include_dirs;
    gboolean    include_files;
    guint       limit;
} KajoSearchQuery;

/* Direct SQLITE_OPEN_READONLY query (< 3ms typical, thread-safe, zero daemon dependency) */
GPtrArray *kajo_search_db_query(const char *db_path_opt, const KajoSearchQuery *q, GError **err);

/* Returns paths + file_ids under root_path where domain row is missing or source_mtime_ns != files.mtime_ns */
GPtrArray *kajo_search_db_get_dirty_files(const char *db_path_opt,
                                          const char *domain,
                                          const char *const *roots,
                                          GError **err);

/* Writer IPC ($XDG_RUNTIME_DIR/kajo-index.sock) — newline JSON-RPC / batched upserts */
gboolean   kajo_index_client_register_root(const char *path, const char *source, GError **err);
gboolean   kajo_index_client_upsert_app_entries(const char *domain, const GPtrArray *entries, GError **err);
gboolean   kajo_index_client_trigger_reindex(const char *root_opt, GError **err);
```

### 3.4 Launcher `/` File Search Integration (`src/launcher/launcher_surface.c`)

- **Trigger (`/`):** Typing `/` activates indexed file search alongside existing `:`, `=`, `>`, `w:` plugins (updating `LauncherItemType` with `LAUNCHER_ITEM_FILE` and preserving **`populate_app_index()` untouched**).
- **Direct Filesystem Path Fast-Path:**
  - If the raw query starts with `/` and matches an existing local file/directory (or `~/...` expands to one, e.g. `/etc/hosts`, `/home/mikolas/src`), row 0 shows `"Open path: <path>"` immediately even if outside watched roots.
- **Query Execution & Qualifiers:**
  - Strips leading `/`, runs `kajo_search_db_query()` with `limit = 40` (non-blocking or debounced cleanly if DB grows).
  - Supports lightweight filters: `ext:pdf`, `in:music`, `artist:tel`, `chip:6581`.
  - **Row Layout:** File type icon, primary title (`title` if enriched else filename), secondary subtitle (`author • released` + abbreviated parent path or relative root subpath).
- **Actions:**
  - `Enter` / Click: if `domain == "mod"`, hands URI directly to `kajo-mod` (running single-instance append-and-play); otherwise opens via `g_app_info_launch_default_for_uri()` (respecting `AGENTS.md §4.B` — never `GtkUriLauncher`).
  - `Shift+Enter`: opens parent directory / reveals item in `kajo-files`.
  - `Ctrl+C`: copies absolute path to Wayland clipboard.

### 3.5 Config Schema & `kajo-settings` Search Page

- **Config Domain (`search.toml`, `KAJO_CONFIG_DOMAIN_SEARCH` in `src/config/schemas/schema_search.c`):**
  - `enabled` (`bool`, default `true`)
  - `roots` (`GStrv`, defaults: `~/Documents`, `~/Downloads`, `~/Music`, `~/Pictures`, `~/Videos`, `~/Desktop`)
  - `exclude_patterns` (`GStrv`, defaults above)
  - `max_watches` (`int`, default `131072`, range `4096..524288`)
  - `index_sid_stil` (`bool`, default `false` — keeps Phase 3 opt-in cleanly wired)
- **Settings UI (`src/settings/pages/page_search.c`, `--page search`):**
  - Follows Aero + Metro `create_toggle_card()`, `create_section_card()`, explicit **REBUILD INDEX** button, and explicit **SAVE & APPLY** (+ REVERT) footer (`AGENTS.md §7`):
    - **Card 1 — Daemon & Live Status:** Toggle card for `kajo-indexd` (`systemctl --user` / IPC status), telemetry badges for `FILES INDEXED`, `DOMAIN ENTRIES`, `INOTIFY WATCHES (used / limit)`, warning banner if `watch_limit_reached`, and `↻ REBUILD INDEX` action.
    - **Card 2 — Watched Folders (`roots`):** Editable folder list (`+ ADD FOLDER` via portal chooser + remove button), showing read-only badges for app-registered roots (e.g. `KAJO-MOD`) so users see why `~/HVSC` / `~/Modland` are tracked.
    - **Card 3 — Exclusions & Retro Metadata Options:** Exclusion glob list + `.kajoignore` hint + toggle switch for `Index HVSC STIL.txt Descriptions (SID)`.

### 3.6 Phase 2 Acceptance Criteria & Verification

1. `tests/test_search_db.c`: tests SQLite FTS5 ranking (`name`/`title` beats `description`), UTF-8 diacritic folding, trigram substring matching, `ON DELETE CASCADE` when deleting files, dirty-file detection, and live `inotify` create/modify/rename/delete propagation in a temp directory (`meson test` + ASan).
2. Interactive launcher `/` verified via `scripts/ui-shot.sh`: direct path `/tmp/...`, general file hits, and `kajo-settings --page search` screenshots across `1070px` / `710px` / `480px`.

---

## 4. Phase 3 — Application Domain Integration (`kajo-mod` First + Cross-Domain Launcher)

### 4.1 `kajo-mod` Library Indexing Pipeline (`domain = 'mod'`)

Rather than keeping `kajo-mod` limited to filtering the currently open folder or building a separate private cache DB inside `kajo-mod`, `kajo-mod` plugs directly into `kajo-indexd` (`app_entries` with `domain = 'mod'`):

1. **Automatic Root Registration:** Whenever `kajo-mod` loads `mod.toml` roots (`mod_library_view.c`) or adds a new root directory, it calls `kajo_index_client_register_root(root_path, "app:mod", ...)` so `kajo-indexd` indexes the filenames immediately and watches them with `inotify`.
2. **Incremental Background Enrichment (`GTask` + `GCancellable`):**
   - On startup, root reload, and while `status.scanning` is active (`schedule_index_poll_for_win()`), `kajo-mod` calls `kajo_search_db_get_dirty_files_for_exts("mod", roots, ...)` covering `.sid` and archive formats (`.lha`, `.lzh`, `.lzx`, `.zip`, `.7z`, `.tar`, `.tgz`, `.gz`) so plain tracker modules never duplicate rows in `app_entries` and clean restarts do zero redundant work.
   - Batches upserts (500 items/message) back to `kajo-indexd` over `$XDG_RUNTIME_DIR/kajo-index.sock`.
3. **Strict Signal-vs-Noise Metadata Policy:**

| Format Group | What Is Extracted & Indexed | Explicitly Excluded (Noise Guard) |
| :--- | :--- | :--- |
| **C64 `.sid` (PSID/RSID)** | **Fast 124-byte header read only** (never initializes `libsidplayfp`): `title` (`name`), `subtitle` (`"<author> • <released>"`), `tags` (`"SID MOS6581 PAL"` / `8580` / `NTSC`), `subsongs`. Finds `"ocean"` both in filename (`Ocean_Loader_1.sid`) **and** header `released` (`"1985 Ocean"` on `Wizball.sid`). | Sample/emulation runtime state. HVSC `STIL.txt` text goes **only** into low-weight `description` and **only when `search.toml` `index_sid_stil = true` (default `false`)**. |
| **Amiga & Trackers (`.mod`, `.tfmx`, `.ahx`, `.med`, `.xm`, `.it`, `.s3m`, `.spc`, `.nsf`, `.sap`, etc.)** | Filename, relative path under root, lightweight header song title (optional for formats with trivial 20–32 byte headers), engine tag (`UADE`, `GME`, `OPENMPT`, `XMP`). Never spawns `uadecore`. | **No `description` and zero sample/instrument text indexing.** Module sample tables contain ripper greetings and generic drum names that severely pollute search results. |
| **Archives (`.lha`, `.zip`)** | Member paths inside archive indexed as virtual `app_entries` (`uri = "archive:///abs/path.lha#mdat.turrican2"`, linked to the parent archive's `file_id` with `ON DELETE CASCADE`). Deletion/rename of the `.lha` automatically cleans all member rows. | Never decompresses archive streams during indexing (central directory headers only via `libarchive`). |

### 4.2 `kajo-mod` Library Search UI Upgrade (`src/mod/mod_library_view.c`, `src/mod/mod_window.c`)

- **Preserve `LAZY FS` browsing:** Expanding folders in the left tree continues to use fast lazy directory reads with zero heavy pre-scans.
- **Canonical Scope Pills Beside `entry_search`:** Mirrors `kajo-files` (`[ THIS FOLDER | SUBFOLDERS ]`) with **`[ THIS FOLDER | ALL ROOTS ]`**:
  - **`THIS FOLDER` (`Ctrl+F`):** Existing instant in-folder filter over currently loaded `content_store` via shared UTF-8 `kajo_match_text()`.
  - **`ALL ROOTS` (`Ctrl+Shift+F` or clicking pill):** Queries `kajo_search_db_query()` constrained to `domain = 'mod'` across every registered root (merging any un-enriched recent `files` under `mod` roots so newly dropped tunes still appear immediately by filename!).
- **Cross-Root Result Presentation:**
  - Each row shows: Engine/Format badge (`SID` / `UADE` / `GME` / `MOD`), enriched `title` (or filename), `author • released` subtitle when present, and dimmed relative root path (`HVSC/MUSICIANS/G/Galway_Martin/Wizball.sid`).
  - Double-click / `Enter` calls the existing playback/queue path directly (handling `archive://` members seamlessly); `Space` toggles Play/Pause when list has focus; `Esc` clears search and returns to the active folder list.

### 4.3 Launcher `/` Cross-Domain Deduplication & Direct Play

- When launcher `/` executes `kajo_search_db_query()` across all exposed domains (`domain = NULL`), results sharing the same `file_id` are **deduplicated**, preferring the enriched `app_entries` row (so a `.sid` shows `"Wizball — Martin Galway • 1987 Ocean [SID]"` instead of only a bare path).
- Virtual archive entries (`archive:///.../turrican2.lha#mdat.turrican2`) appear cleanly and launch straight into the running single-instance `kajo-mod` process (via existing DBus/GtkApplication append-and-play handling).

### 4.4 Deferred Extension Seams (Out of Initial Scope, Zero Rework Later)

Once Phases 1–3 are shipped and proven in daily use, the same schema (`app_entries` + `fts_docs` + `kajo_search_db_query`) supports future additions cleanly without altering the daemon or database format:
- **`kajo-files` (`Ctrl+Shift+F`):** Fast-path `kajo_search_db_query()` when searching inside an indexed root, falling back to `kajo_files_search_recursive_async()` on unindexed or virtual (`smb://`/`sftp://`) paths.
- **`kajo-web` Bookmarks & History (`domain = 'web'`):** Feed bookmarks/history titles into `app_entries` (optional `file_id NULL` rows) to make web pages searchable from launcher `/`.

### 4.5 Phase 3 Acceptance Criteria & Verification

1. **Header Parser & Enrichment Tests:** Validate 124-byte PSID/RSID extraction (`title`, `author`, `released`, chip model, subsong count), archive cascade delete via SQLite `ON DELETE CASCADE`, and opt-in STIL indexing off by default.
2. **Scale & Latency Gate:** Benchmark `kajo_search_db_query("ocean")` over 60,000+ SID/mod entries in `app_entries` — query execution + UI row population must remain responsive (`< 15 ms` DB query time).
3. **Full Suite & Visual Checks:** Zero warnings (`meson compile -C builddir`), `./scripts/audit.sh design` exits `0`, `meson test -C builddir` and `./scripts/asan-test.sh` pass 100%, and `scripts/ui-shot.sh` verifies `kajo-mod` `ALL ROOTS` search across `1070px`, `710px`, and `480px`.
