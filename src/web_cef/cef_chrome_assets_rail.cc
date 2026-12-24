#include "web_cef/cef_chrome_ui_internal.h"

namespace kajo_web {

const char* const kRailHtml = R"KAJO(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<link rel="stylesheet" href="kajo-chrome://ui/theme.css">
<style>
  html, body {
    height: 100vh;
    overflow: hidden;
    background: transparent;
  }
  .rail {
    height: 100vh;
    display: flex;
    flex-direction: column;
    border-right: 1px solid var(--metro-border);
    background: var(--metro-surface-bg);
  }
  .rail.side-right {
    border-right: none;
    border-left: 1px solid var(--metro-border);
  }
  .rail.overlay-elevated {
    border-right: 1px solid var(--metro-accent);
  }
  .rail.side-right.overlay-elevated {
    border-right: none;
    border-left: 1px solid var(--metro-accent);
  }
  .rail.collapsed-strip {
    background: rgba(0, 0, 0, 0.01);
    border: none;
    border-left: 2px solid var(--metro-border-strong);
  }
  .rail.side-right.collapsed-strip {
    border-left: none;
    border-right: 2px solid var(--metro-border-strong);
  }
  .edge-ticks {
    display: none;
    position: fixed;
    top: 8px;
    bottom: 8px;
    left: 0;
    width: 3px;
    flex-direction: column;
    gap: 3px;
    pointer-events: none;
    overflow: hidden;
  }
  .rail.side-right .edge-ticks {
    left: auto;
    right: 0;
  }
  .rail.collapsed-strip .edge-ticks { display: flex; }
  .edge-tick {
    width: 3px;
    height: 11px;
    background: #555555;
    flex-shrink: 0;
  }
  .edge-tick.active {
    background: var(--metro-accent);
    height: 16px;
  }
  .edge-tick.suspended { background: #2d2d2d; }
  .rail.collapsed-strip .rail-head,
  .rail.collapsed-strip .pinned-grid,
  .rail.collapsed-strip .tab-list,
  .rail.collapsed-strip .rail-foot { display: none; }
  .pinned-grid {
    display: grid;
    grid-template-columns: repeat(4, 1fr);
    gap: 3px;
    padding: 5px 6px;
    border-bottom: 1px solid var(--metro-border);
    background: var(--metro-surface-1);
    flex-shrink: 0;
  }
  .pinned-grid.hidden { display: none; }
  .rail.compact .pinned-grid {
    grid-template-columns: 1fr;
    padding: 4px;
  }
  .pin-tile {
    position: relative;
    height: calc(var(--metro-ctrl-h) + 8px);
    background: var(--metro-surface-2);
    border: 1px solid var(--metro-border);
    display: flex;
    align-items: center;
    justify-content: center;
    cursor: pointer;
  }
  .pin-tile:hover { background: var(--metro-surface-hover); border-color: var(--metro-border-strong); }
  .pin-tile.active {
    background: var(--metro-surface-3);
    border-color: var(--metro-accent);
    box-shadow: inset 0 -2px 0 var(--metro-accent);
  }
  .pin-tile.suspended { opacity: 0.72; }
  .pin-tile.drop-above { border-left: 2px solid var(--metro-accent); }
  .pin-tile.drop-below { border-right: 2px solid var(--metro-accent); }
  .pin-mute {
    position: absolute;
    right: 1px;
    bottom: 0;
    font-size: var(--metro-badge-size);
    line-height: 1;
  }
  .tab-row.drop-above { box-shadow: inset 0 2px 0 var(--metro-accent); }
  .tab-row.drop-below { box-shadow: inset 0 -2px 0 var(--metro-accent); }
  .ctx-menu {
    position: fixed;
    z-index: 50;
    min-width: 204px;
    max-width: 260px;
    background: var(--metro-surface-bg);
    border: 1px solid var(--metro-accent);
    padding: 3px 0;
    box-shadow: 0 4px 16px rgba(0, 0, 0, 0.7);
  }
  .ctx-menu.hidden { display: none; }
  .ctx-item {
    display: flex;
    align-items: center;
    justify-content: space-between;
    width: 100%;
    padding: 6px 10px;
    background: transparent;
    border: none;
    color: var(--metro-fg);
    font-size: var(--metro-sub-size);
    text-align: left;
    cursor: pointer;
  }
  .ctx-item:hover:not(:disabled) {
    background: var(--metro-surface-hover);
    color: var(--metro-fg-primary);
  }
  .ctx-item:disabled { opacity: 0.35; cursor: default; }
  .ctx-sep { height: 1px; background: var(--metro-border); margin: 3px 0; }
  .ctx-sub {
    padding: 4px 8px 6px 10px;
    border-top: 1px solid var(--metro-border);
    background: var(--metro-surface-0);
  }
  .ctx-sub-lbl {
    font-size: var(--metro-badge-size);
    color: var(--metro-fg-dim);
    text-transform: uppercase;
    letter-spacing: 0.6px;
    margin-bottom: 4px;
  }
  .ctx-chips {
    display: flex;
    flex-wrap: wrap;
    gap: 3px;
    margin-bottom: 4px;
  }
  .ctx-chip {
    padding: 2px 6px;
    font-size: var(--metro-badge-size);
    background: var(--metro-surface-2);
    border: 1px solid var(--metro-border-strong);
    color: var(--metro-fg);
    cursor: pointer;
  }
  .ctx-chip.active, .ctx-chip:hover {
    border-color: var(--metro-accent);
    color: #ffffff;
  }
  .ctx-grp-row {
    display: flex;
    gap: 3px;
  }
  .ctx-grp-inp {
    flex: 1;
    min-width: 0;
    padding: 2px 5px;
    background: var(--metro-surface-1);
    border: 1px solid var(--metro-border-strong);
    color: var(--metro-fg-primary);
    font-size: var(--metro-badge-size);
  }
  .rail-head {
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding: 6px;
    gap: 4px;
    border-bottom: 1px solid var(--metro-border);
    flex-shrink: 0;
  }
  .newtab-btn {
    flex: 1;
    min-height: var(--metro-ctrl-h);
    background: var(--metro-surface-4);
    border: 1px solid var(--metro-border);
    color: var(--metro-fg);
    cursor: pointer;
    font-size: var(--metro-sub-size);
    font-weight: 600;
    text-align: left;
    padding: 0 10px;
    display: flex;
    align-items: center;
    justify-content: space-between;
  }
  .newtab-btn:hover { border-color: var(--metro-accent); background: var(--metro-surface-hover); }
  .rail.compact .rail-head { padding: 6px 4px; justify-content: center; }
  .rail.compact .newtab-btn { justify-content: center; padding: 0; text-align: center; }
  .tab-list {
    flex: 1 1 auto;
    overflow-y: auto;
    overflow-x: hidden;
    padding: 4px 0;
  }
  .group-hdr {
    display: flex;
    align-items: center;
    justify-content: space-between;
    min-height: calc(var(--metro-badge-size) + 15px);
    height: auto;
    padding: 3px 8px;
    font-size: var(--metro-badge-size);
    font-weight: 700;
    letter-spacing: 0.8px;
    color: var(--metro-fg-dim);
    background: var(--metro-surface-1);
    border-top: 1px solid var(--metro-border);
    border-bottom: 1px solid var(--metro-border);
    cursor: pointer;
    text-transform: uppercase;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .group-hdr:hover { color: var(--metro-fg); }
  .tab-row {
    position: relative;
    display: flex;
    align-items: center;
    gap: 8px;
    padding: 5px 8px 5px 11px;
    border-left: 3px solid transparent;
    cursor: pointer;
    min-height: calc(var(--metro-font-size) + var(--metro-badge-size) + 21px);
    height: auto;
    overflow: hidden;
  }
  .rail.compact .tab-row {
    justify-content: flex-start;
    padding: 4px 2px 4px 11px;
    gap: 0;
  }
  .tab-row:hover { background: var(--metro-surface-hover); }
  .tab-row.active {
    background: var(--metro-surface-3);
    border-left-color: var(--metro-accent);
  }
  .tab-row.suspended { opacity: 0.78; }
  .tab-row.suspended .tab-title { color: var(--metro-fg-dim); }
  .tab-row.suspended .fav, .pin-tile.suspended .fav {
    filter: grayscale(100%);
    opacity: 0.65;
    border-style: dashed;
  }
  .fav {
    width: calc(var(--metro-icon-size) + 4px);
    height: calc(var(--metro-icon-size) + 4px);
    flex-shrink: 0;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    background: var(--metro-surface-2);
    border: 1px solid var(--metro-border);
    font-size: var(--metro-badge-size);
    color: var(--metro-accent);
    overflow: hidden;
  }
  .fav img { width: var(--metro-icon-size); height: var(--metro-icon-size); display: block; }
  .tab-text {
    flex: 1 1 auto;
    min-width: 0;
    display: flex;
    flex-direction: column;
  }
  .rail.compact .tab-text,
  .rail.compact .tab-actions,
  .rail.compact .rail-foot-label { display: none; }
  .tab-title {
    font-size: var(--metro-font-size);
    line-height: 1.25;
    color: var(--metro-fg);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .tab-domain {
    font-size: var(--metro-badge-size);
    line-height: 1.2;
    color: var(--metro-fg-dim);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .tab-actions {
    display: flex;
    align-items: center;
    gap: 2px;
    flex-shrink: 0;
  }
  .mini-btn {
    width: calc(var(--metro-sub-size) + 10px);
    height: calc(var(--metro-sub-size) + 10px);
    background: transparent;
    border: none;
    color: var(--metro-fg-dim);
    cursor: pointer;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    font-size: var(--metro-sub-size);
    padding: 0;
  }
  .mini-btn:hover { background: var(--metro-surface-hover); color: var(--metro-fg-primary); }
  .mini-btn.close:hover { background: var(--metro-urgent); color: #ffffff; }
  .tab-row:not(:hover) .mini-btn.close { opacity: 0.3; }
  .rail-foot {
    border-top: 1px solid var(--metro-border);
    padding: 6px 8px;
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 4px;
    font-size: var(--metro-badge-size);
    color: var(--metro-fg-dim);
    flex-shrink: 0;
  }
  .mode-btn {
    min-height: calc(var(--metro-ctrl-h) - 4px);
    height: auto;
    padding: 0 8px;
    background: var(--metro-surface-2);
    border: 1px solid var(--metro-border);
    color: var(--metro-fg-dim);
    cursor: pointer;
    font-size: var(--metro-badge-size);
  }
  .mode-btn:hover { border-color: var(--metro-accent); color: #ffffff; }
</style>
</head>
<body>
<div id="railRoot" class="rail">
  <div id="edgeTicks" class="edge-ticks"></div>
  <div class="rail-head">
    <button id="btnNewTab" class="newtab-btn" title="New Tab (Ctrl+T)">
      <span id="newTabLabel">+ NEW TAB</span>
      <span class="rail-foot-label">^T</span>
    </button>
  </div>
  <div id="pinnedGrid" class="pinned-grid hidden"></div>
  <div id="tabList" class="tab-list"></div>
  <div class="rail-foot">
    <span id="tabCount" class="rail-foot-label">1 TAB</span>
    <div style="display:flex;gap:3px;align-items:center;">
      <button id="btnReopen" class="mode-btn rail-foot-label" title="Reopen Closed Tab (Ctrl+Shift+T)" disabled>↺</button>
      <button id="btnPalette" class="mode-btn rail-foot-label" title="Command Palette (Ctrl+K)">⌘K</button>
      <button id="btnMode" class="mode-btn" title="Cycle Rail Mode (Compact / Pinned / Autohide)">⇆</button>
    </div>
  </div>
</div>
<div id="tabCtxMenu" class="ctx-menu hidden"></div>

<script>
const send = (cmd, extra = {}) => {
  if (!window.cefQuery) return Promise.resolve(null);
  return new Promise((resolve) => {
    window.cefQuery({
      request: JSON.stringify({ cmd, ...extra }),
      onSuccess: (res) => { try { resolve(JSON.parse(res)); } catch { resolve(null); } },
      onFailure: () => resolve(null)
    });
  });
};

const railRoot = document.getElementById('railRoot');
const edgeTicks = document.getElementById('edgeTicks');
const pinnedGrid = document.getElementById('pinnedGrid');
const tabList = document.getElementById('tabList');
const btnNewTab = document.getElementById('btnNewTab');
const newTabLabel = document.getElementById('newTabLabel');
const tabCount = document.getElementById('tabCount');
const btnReopen = document.getElementById('btnReopen');
const btnMode = document.getElementById('btnMode');
const tabCtxMenu = document.getElementById('tabCtxMenu');

let lastRailState = null;
let ctxTabId = null;
let dragTabId = null;
let holdSent = false;

function setRailHold(hold) {
  if (holdSent === hold) return;
  holdSent = hold;
  send('rail_hold', { hold });
}

window.__kajoCloseCtxMenu = () => {
  if (ctxTabId === null && tabCtxMenu.classList.contains('hidden')) return;
  ctxTabId = null;
  tabCtxMenu.classList.add('hidden');
  tabCtxMenu.innerHTML = '';
  if (!dragTabId) setRailHold(false);
};

railRoot.addEventListener('mouseenter', () => {
  send('rail_hover', { inside: true });
});
railRoot.addEventListener('mousemove', () => {
  if (lastRailState && lastRailState.rail_mode !== 2 && !lastRailState.rail_hover_open) {
    send('rail_hover', { inside: true });
  }
});
railRoot.addEventListener('mouseleave', () => {
  if (ctxTabId === null && !dragTabId) {
    send('rail_hover', { inside: false });
  }
});
window.addEventListener('blur', () => {
  window.__kajoCloseCtxMenu();
  if (!dragTabId && lastRailState && lastRailState.rail_hover_open) {
    send('rail_hover', { inside: false });
  }
});
document.addEventListener('mousedown', (e) => {
  if (ctxTabId !== null && !tabCtxMenu.contains(e.target)) {
    window.__kajoCloseCtxMenu();
  }
});
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape' && ctxTabId !== null) {
    e.preventDefault();
    window.__kajoCloseCtxMenu();
  }
});

btnNewTab.onclick = () => send('new_tab');
btnReopen.onclick = () => send('reopen_tab');
document.getElementById('btnPalette').onclick = () => send('toggle_overlay', { mode: 'palette' });
btnMode.onclick = () => send('cycle_rail_mode');

function makeFavicon(t) {
  const box = document.createElement('span');
  box.className = 'fav';
  if (t.loading) {
    box.textContent = '◌';
    return box;
  }
  if (t.favicon_url) {
    const img = document.createElement('img');
    img.referrerPolicy = 'no-referrer';
    img.loading = 'lazy';
    img.src = t.favicon_url;
    img.onerror = () => {
      box.textContent = t.pinned ? '★' : ((t.domain || t.title || 'K')[0] || 'K').toUpperCase();
    };
    box.appendChild(img);
    return box;
  }
  box.textContent = t.pinned ? '★' : ((t.domain || t.title || 'K')[0] || 'K').toUpperCase();
  return box;
}

function openTabCtxMenu(t, x, y) {
  if (!lastRailState) return;
  ctxTabId = t.id;
  setRailHold(true);
  tabCtxMenu.innerHTML = '';

  const addItem = (label, disabled, onClick) => {
    const b = document.createElement('button');
    b.className = 'ctx-item';
    b.textContent = label;
    b.disabled = !!disabled;
    b.onclick = (e) => {
      e.stopPropagation();
      window.__kajoCloseCtxMenu();
      onClick();
    };
    tabCtxMenu.appendChild(b);
  };

  addItem(t.pinned ? 'Unpin Tab' : 'Pin Tab', false, () => send('toggle_pin', { tab_id: t.id }));
  addItem(t.muted ? 'Unmute Tab' : 'Mute Tab', false, () => send('toggle_mute', { tab_id: t.id }));
  addItem('Duplicate Tab', false, () => send('duplicate_tab', { tab_id: t.id }));
  addItem('Suspend Tab', t.active || t.suspended, () => send('suspend_tab', { tab_id: t.id }));

  const sub = document.createElement('div');
  sub.className = 'ctx-sub';
  const subLbl = document.createElement('div');
  subLbl.className = 'ctx-sub-lbl';
  subLbl.textContent = 'Move to Group';
  sub.appendChild(subLbl);

  const groups = [];
  for (const cand of (lastRailState.tabs || [])) {
    if (cand.group && !groups.includes(cand.group)) groups.push(cand.group);
  }
  const chips = document.createElement('div');
  chips.className = 'ctx-chips';
  const addChip = (lbl, grpVal, isAct) => {
    const ch = document.createElement('button');
    ch.className = 'ctx-chip' + (isAct ? ' active' : '');
    ch.textContent = lbl;
    ch.onclick = (e) => {
      e.stopPropagation();
      window.__kajoCloseCtxMenu();
      send('set_tab_group', { tab_id: t.id, group: grpVal });
    };
    chips.appendChild(ch);
  };
  if (t.group) addChip('None', '', false);
  for (const g of groups) addChip(g, g, t.group === g);
  if (groups.length || t.group) sub.appendChild(chips);

  const bNewGrp = document.createElement('button');
  bNewGrp.className = 'ctx-chip';
  bNewGrp.style.width = '100%';
  bNewGrp.textContent = '+ New Group...';
  bNewGrp.onclick = (e) => {
    e.stopPropagation();
    window.__kajoCloseCtxMenu();
    send('open_group_prompt', { tab_id: t.id });
  };
  sub.appendChild(bNewGrp);
  tabCtxMenu.appendChild(sub);

  const sep = document.createElement('div');
  sep.className = 'ctx-sep';
  tabCtxMenu.appendChild(sep);

  addItem('Close Tab', false, () => send('close_tab', { tab_id: t.id }));
  addItem('Close Other Tabs', (lastRailState.tabs || []).length <= 1, () => send('close_other_tabs', { tab_id: t.id }));

  tabCtxMenu.classList.remove('hidden');
  const mw = tabCtxMenu.offsetWidth || 190;
  const mh = tabCtxMenu.offsetHeight || 220;
  const px = Math.max(4, Math.min(x, window.innerWidth - mw - 4));
  const py = Math.max(4, Math.min(y, window.innerHeight - mh - 4));
  tabCtxMenu.style.left = px + 'px';
  tabCtxMenu.style.top = py + 'px';
}

function attachDragHandlers(el, t) {
  el.draggable = true;
  el.addEventListener('dragstart', (e) => {
    dragTabId = t.id;
    setRailHold(true);
    if (e.dataTransfer) {
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('text/plain', String(t.id));
    }
  });
  el.addEventListener('dragover', (e) => {
    if (dragTabId === null || dragTabId === t.id) return;
    e.preventDefault();
    const r = el.getBoundingClientRect();
    const after = t.pinned ? (e.clientX > r.left + r.width / 2) : (e.clientY > r.top + r.height / 2);
    el.classList.toggle('drop-above', !after);
    el.classList.toggle('drop-below', after);
  });
  el.addEventListener('dragleave', () => {
    el.classList.remove('drop-above', 'drop-below');
  });
  el.addEventListener('drop', (e) => {
    e.preventDefault();
    const after = el.classList.contains('drop-below');
    el.classList.remove('drop-above', 'drop-below');
    const srcId = dragTabId;
    dragTabId = null;
    if (ctxTabId === null) setRailHold(false);
    if (srcId !== null && srcId !== t.id) {
      send('move_tab', { tab_id: srcId, target_id: t.id, after, group: t.group || '' });
    }
  });
  el.addEventListener('dragend', () => {
    dragTabId = null;
    for (const d of document.querySelectorAll('.drop-above, .drop-below')) {
      d.classList.remove('drop-above', 'drop-below');
    }
    if (ctxTabId === null) setRailHold(false);
  });
}

let lastRailSig = '';

window.__kajoApply = (s) => {
  lastRailState = s;
  const tabsSig = (s.tabs || []).map(t =>
    [t.id, t.title || '', t.url || '', t.domain || '', t.group || '', t.favicon_url || '',
     t.pinned ? 1 : 0, t.active ? 1 : 0, t.loading ? 1 : 0, t.audible ? 1 : 0, t.muted ? 1 : 0, t.suspended ? 1 : 0].join('\x1f')
  ).join('\x1e');
  const railSig = [
    s.private_mode ? 1 : 0, s.profile_accent || '', s.accent_color || '',
    s.ui_font_family || '', s.ui_font_size_px || 0, s.heading_size_px || 0,
    s.sub_size_px || 0, s.badge_size_px || 0, s.topbar_height_px || 0,
    s.control_height_px || 0, s.icon_size_px || 0,
    s.rail_mode, s.rail_side, s.rail_hover_open ? 1 : 0,
    s.closed_tab_count || 0, s.show_tab_domains ? 1 : 0,
    (s.collapsed_groups || []).join(','), tabsSig
  ].join('|');
  if (railSig === lastRailSig) return;
  lastRailSig = railSig;

  const ds = document.documentElement.style;
  const acc = s.private_mode ? '#b4009e' : (s.profile_accent || s.accent_color || '#0078d4');
  ds.setProperty('--metro-accent', acc);
  if (s.accent_color) ds.setProperty('--metro-theme-accent', s.accent_color);
  if (s.ui_font_family) ds.setProperty('--metro-font', '"' + s.ui_font_family + '", "Fira Code", monospace');
  if (s.ui_font_size_px) ds.setProperty('--metro-font-size', s.ui_font_size_px + 'px');
  if (s.heading_size_px) ds.setProperty('--metro-heading-size', s.heading_size_px + 'px');
  if (s.sub_size_px) ds.setProperty('--metro-sub-size', s.sub_size_px + 'px');
  if (s.badge_size_px) ds.setProperty('--metro-badge-size', s.badge_size_px + 'px');
  if (s.topbar_height_px) ds.setProperty('--metro-topbar-h', s.topbar_height_px + 'px');
  if (s.control_height_px) ds.setProperty('--metro-ctrl-h', s.control_height_px + 'px');
  if (s.icon_size_px) ds.setProperty('--metro-icon-size', s.icon_size_px + 'px');
  const isCompact = (s.rail_mode === 1 && !s.rail_hover_open);
  const isAutohideCollapsed = (s.rail_mode === 0 && !s.rail_hover_open);
  const isOverlay = (s.rail_hover_open && (s.rail_mode === 0 || s.rail_mode === 1));
  railRoot.className = 'rail' +
    (s.rail_side === 1 ? ' side-right' : '') +
    (isCompact ? ' compact' : '') +
    (isOverlay ? ' overlay-elevated' : '') +
    (isAutohideCollapsed ? ' collapsed-strip' : '');
  btnMode.title = 'Rail Mode: ' + (s.rail_mode === 0 ? 'AUTOHIDE' : (s.rail_mode === 1 ? 'COMPACT' : 'PINNED')) + ' (click to cycle)';

  if (isAutohideCollapsed) {
    edgeTicks.innerHTML = '';
    for (const t of (s.tabs || []).slice(0, 48)) {
      const tk = document.createElement('div');
      tk.className = 'edge-tick' + (t.active ? ' active' : (t.suspended ? ' suspended' : ''));
      edgeTicks.appendChild(tk);
    }
    pinnedGrid.innerHTML = '';
    pinnedGrid.classList.add('hidden');
    tabList.innerHTML = '';
    return;
  }

  newTabLabel.textContent = isCompact ? '+' : '+ NEW TAB';
  tabCount.textContent = s.tabs.length + (s.tabs.length === 1 ? ' TAB' : ' TABS');
  btnReopen.disabled = !(s.closed_tab_count > 0);

  if (ctxTabId !== null && !(s.tabs || []).some(t => t.id === ctxTabId)) {
    window.__kajoCloseCtxMenu();
  }

  const pinnedTabs = (s.tabs || []).filter(t => t.pinned);
  pinnedGrid.innerHTML = '';
  pinnedGrid.classList.toggle('hidden', pinnedTabs.length === 0);
  for (const t of pinnedTabs) {
    const tile = document.createElement('div');
    tile.className = 'pin-tile' + (t.active ? ' active' : '') + (t.suspended ? ' suspended' : '');
    tile.title = (t.title || t.url) + (t.url ? '\n' + t.url : '');
    tile.appendChild(makeFavicon(t));
    if (t.muted || t.audible) {
      const pm = document.createElement('span');
      pm.className = 'pin-mute';
      pm.textContent = t.muted ? '🔇' : '🔊';
      tile.appendChild(pm);
    }
    tile.onclick = () => send('activate_tab', { tab_id: t.id });
    /* Pinned tabs ignore middle-click close */
    tile.onauxclick = (e) => { if (e.button === 1) e.preventDefault(); };
    tile.oncontextmenu = (e) => { e.preventDefault(); openTabCtxMenu(t, e.clientX, e.clientY); };
    attachDragHandlers(tile, t);
    pinnedGrid.appendChild(tile);
  }

  const prevScroll = tabList.scrollTop;
  const collapsed = new Set(s.collapsed_groups || []);
  tabList.innerHTML = '';

  const renderTabs = (tabs, groupName) => {
    if (!tabs.length) return;
    if (groupName) {
      const hdr = document.createElement('div');
      hdr.className = 'group-hdr';
      hdr.textContent = (collapsed.has(groupName) ? '▸ ' : '▾ ') + groupName;
      hdr.onclick = () => send('toggle_group', { group: groupName });
      tabList.appendChild(hdr);
      if (collapsed.has(groupName)) return;
    }
    for (const t of tabs) {
      const row = document.createElement('div');
      row.className = 'tab-row' + (t.active ? ' active' : '') + (t.suspended ? ' suspended' : '');
      row.title = (t.title || t.url) + (t.url ? '\n' + t.url : '');
      row.appendChild(makeFavicon(t));

      const txt = document.createElement('div');
      txt.className = 'tab-text';
      const title = document.createElement('div');
      title.className = 'tab-title';
      title.textContent = (t.title || t.domain || 'New Tab');
      txt.appendChild(title);
      if (s.show_tab_domains && (t.domain || t.suspended)) {
        const dom = document.createElement('div');
        dom.className = 'tab-domain';
        dom.textContent = (t.domain || t.url || '') + (t.suspended ? ' · zzz' : '');
        txt.appendChild(dom);
      }
      row.appendChild(txt);

      const act = document.createElement('div');
      act.className = 'tab-actions';
      const mb = document.createElement('button');
      mb.className = 'mini-btn';
      mb.textContent = t.muted ? '🔇' : '🔊';
      mb.style.opacity = (t.muted || t.audible) ? '1' : '0.45';
      mb.title = t.muted ? 'Unmute Tab (Ctrl+M)' : 'Mute Tab (Ctrl+M)';
      mb.onclick = (e) => { e.stopPropagation(); send('toggle_mute', { tab_id: t.id }); };
      act.appendChild(mb);
      const pb = document.createElement('button');
      pb.className = 'mini-btn';
      pb.textContent = t.pinned ? '◆' : '◇';
      pb.title = t.pinned ? 'Unpin Tab' : 'Pin Tab';
      pb.onclick = (e) => { e.stopPropagation(); send('toggle_pin', { tab_id: t.id }); };
      act.appendChild(pb);

      const cb = document.createElement('button');
      cb.className = 'mini-btn close';
      cb.textContent = '×';
      cb.title = 'Close Tab';
      cb.onclick = (e) => { e.stopPropagation(); send('close_tab', { tab_id: t.id }); };
      act.appendChild(cb);
      row.appendChild(act);

      row.onclick = () => send('activate_tab', { tab_id: t.id });
      row.onauxclick = (e) => { if (e.button === 1) { e.preventDefault(); if (!t.pinned) send('close_tab', { tab_id: t.id }); } };
      row.oncontextmenu = (e) => { e.preventDefault(); openTabCtxMenu(t, e.clientX, e.clientY); };
      attachDragHandlers(row, t);
      tabList.appendChild(row);
    }
  };

  const unpinned = (s.tabs || []).filter(t => !t.pinned);
  renderTabs(unpinned.filter(t => !t.group), '');

  const seenGroups = [];
  for (const t of unpinned) {
    if (t.group && !seenGroups.includes(t.group)) seenGroups.push(t.group);
  }
  for (const g of seenGroups) {
    renderTabs(unpinned.filter(t => t.group === g), g);
  }
  tabList.scrollTop = prevScroll;
};

send('get_state').then(s => { if (s) window.__kajoApply(s); });
</script>
</body>
</html>
)KAJO";


const char* const kCtxMenuHtml = R"KAJO(<!doctype html>
<html>
<head>
<meta charset="utf-8">
<link rel="stylesheet" href="kajo-chrome://ui/theme.css">
<style>
  html {
    width: 100vw;
    height: 100vh;
    overflow: hidden;
    background: var(--metro-surface-bg);
    border: 1px solid var(--metro-accent);
    font-family: var(--metro-font);
  }
  body {
    width: 100%;
    height: 100%;
    overflow: hidden;
    background: var(--metro-surface-bg);
    font-family: var(--metro-font);
  }
  #ctxScroll {
    width: 100%;
    height: 100%;
    overflow-y: auto;
    overflow-x: hidden;
    background: var(--metro-surface-bg);
  }
  #ctxList {
    padding: 3px 0;
  }
  .ctx-back {
    display: flex;
    align-items: center;
    gap: 6px;
    width: 100%;
    padding: 6px 10px;
    background: var(--metro-surface-0);
    border: none;
    border-left: 3px solid transparent;
    border-bottom: 1px solid var(--metro-border);
    color: var(--metro-fg-dim);
    font-size: var(--metro-badge-size);
    text-transform: uppercase;
    letter-spacing: 0.6px;
    text-align: left;
    cursor: pointer;
    white-space: nowrap;
  }
  .ctx-back:hover, .ctx-back.active {
    background: var(--metro-surface-3);
    border-left-color: var(--metro-accent);
    color: #ffffff;
  }
  .ctx-item {
    display: flex;
    align-items: center;
    gap: 6px;
    width: 100%;
    padding: 6px 12px 6px 8px;
    background: transparent;
    border: none;
    border-left: 3px solid transparent;
    color: var(--metro-fg);
    font-size: var(--metro-sub-size);
    text-align: left;
    cursor: pointer;
    line-height: 1.25;
  }
  .ctx-item.active:not(.disabled) {
    background: var(--metro-surface-hover);
    border-left-color: var(--metro-accent);
    color: var(--metro-fg-primary);
  }
  .ctx-item.disabled {
    opacity: 0.36;
    cursor: default;
  }
  .ctx-mark {
    width: 14px;
    text-align: center;
    flex-shrink: 0;
    color: var(--metro-accent);
    font-size: var(--metro-sub-size);
    font-weight: 700;
  }
  .ctx-lbl {
    flex: 1 1 auto;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }
  .ctx-accel {
    margin-left: 16px;
    color: var(--metro-fg-dim);
    font-size: var(--metro-badge-size);
    flex-shrink: 0;
  }
  .ctx-arrow {
    margin-left: 12px;
    color: var(--metro-fg-dim);
    font-size: var(--metro-badge-size);
    flex-shrink: 0;
  }
  .ctx-item.active:not(.disabled) .ctx-accel,
  .ctx-item.active:not(.disabled) .ctx-arrow {
    color: var(--metro-fg-soft);
  }
  .ctx-sep {
    height: 1px;
    background: var(--metro-border);
    margin: 3px 0;
  }
</style>
</head>
<body tabindex="-1">
<div id="ctxScroll"><div id="ctxList"></div></div>
<script>
const send = (cmd, extra = {}) => {
  if (!window.cefQuery) return Promise.resolve(null);
  return new Promise((resolve) => {
    window.cefQuery({
      request: JSON.stringify({ cmd, ...extra }),
      onSuccess: (res) => { try { resolve(JSON.parse(res)); } catch { resolve(null); } },
      onFailure: () => resolve(null)
    });
  });
};

const scrollEl = document.getElementById('ctxScroll');
const listEl = document.getElementById('ctxList');
let currentSeq = 0;
let hadFocus = false;
let stack = [];
let renderedRows = [];

function curFrame() {
  return stack.length ? stack[stack.length - 1] : null;
}

function setActiveIndex(rowIdx) {
  const f = curFrame();
  if (!f) return;
  f.activeIdx = rowIdx;
  renderedRows.forEach((r, i) => {
    if (r && r.el) r.el.classList.toggle('active', i === rowIdx && r.selectable);
  });
  if (rowIdx >= 0 && renderedRows[rowIdx] && renderedRows[rowIdx].el) {
    renderedRows[rowIdx].el.scrollIntoView({ block: 'nearest' });
  }
}

function clearUi() {
  currentSeq = 0;
  hadFocus = false;
  stack = [];
  renderedRows = [];
  listEl.innerHTML = '';
}

function selectItem(item, e) {
  if (!item || !item.enabled || item.type === 'separator' || item.type === 'submenu') return;
  const seq = currentSeq;
  clearUi();
  send('ctx_select', {
    seq,
    command_id: item.id,
    shift: !!(e && e.shiftKey),
    ctrl: !!(e && e.ctrlKey),
    alt: !!(e && e.altKey),
    middle: !!(e && e.button === 1)
  });
}

function cancelMenu() {
  const seq = currentSeq;
  if (!seq) return;
  clearUi();
  send('ctx_cancel', { seq });
}

function pushSubmenu(item) {
  if (!item || !item.enabled || !item.children || !item.children.length) return;
  stack.push({ title: item.label || 'SUBMENU', items: item.children, activeIdx: -1 });
  renderCurrentLevel(true);
}

function popSubmenu() {
  if (stack.length <= 1) return false;
  stack.pop();
  renderCurrentLevel(true);
  return true;
}

function renderCurrentLevel(notifyResize) {
  const f = curFrame();
  listEl.innerHTML = '';
  renderedRows = [];
  if (!f) return;

  if (stack.length > 1) {
    const backBtn = document.createElement('button');
    backBtn.type = 'button';
    backBtn.tabIndex = -1;
    backBtn.className = 'ctx-back';
    backBtn.textContent = '‹ ' + (f.title || 'BACK');
    const backIdx = renderedRows.length;
    renderedRows.push({ el: backBtn, isBack: true, selectable: true });
    backBtn.addEventListener('mouseenter', () => setActiveIndex(backIdx));
    backBtn.addEventListener('click', (e) => {
      e.preventDefault();
      e.stopPropagation();
      popSubmenu();
    });
    listEl.appendChild(backBtn);
  }

  (f.items || []).forEach((item) => {
    if (!item || item.type === 'separator') {
      const sep = document.createElement('div');
      sep.className = 'ctx-sep';
      listEl.appendChild(sep);
      renderedRows.push(null);
      return;
    }

    const rowIdx = renderedRows.length;
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.tabIndex = -1;
    btn.className = 'ctx-item' + (item.enabled ? '' : ' disabled');

    const mark = document.createElement('span');
    mark.className = 'ctx-mark';
    if (item.checked) {
      mark.textContent = (item.type === 'radio') ? '■' : '✓';
    }
    btn.appendChild(mark);

    const lbl = document.createElement('span');
    lbl.className = 'ctx-lbl';
    lbl.textContent = item.label || '';
    btn.appendChild(lbl);

    if (item.accel) {
      const acc = document.createElement('span');
      acc.className = 'ctx-accel';
      acc.textContent = item.accel;
      btn.appendChild(acc);
    }

    if (item.type === 'submenu') {
      const arr = document.createElement('span');
      arr.className = 'ctx-arrow';
      arr.textContent = '▸';
      btn.appendChild(arr);
    }

    const selectable = !!item.enabled;
    renderedRows.push({ el: btn, item, selectable });

    btn.addEventListener('mouseenter', () => {
      setActiveIndex(selectable ? rowIdx : -1);
    });

    btn.addEventListener('click', (e) => {
      e.preventDefault();
      e.stopPropagation();
      if (item.type === 'submenu') {
        pushSubmenu(item);
      } else {
        selectItem(item, e);
      }
    });

    btn.addEventListener('auxclick', (e) => {
      if (e.button !== 1) return;
      e.preventDefault();
      e.stopPropagation();
      selectItem(item, e);
    });

    listEl.appendChild(btn);
  });

  if (f.activeIdx >= 0 && renderedRows[f.activeIdx] && renderedRows[f.activeIdx].selectable) {
    setActiveIndex(f.activeIdx);
  } else {
    f.activeIdx = -1;
  }
  scrollEl.scrollTop = 0;

  if (notifyResize && currentSeq) {
    const reqSeq = currentSeq;
    listEl.style.display = 'inline-block';
    listEl.style.minWidth = '214px';
    const natW = Math.ceil(listEl.getBoundingClientRect().width) + 2;
    listEl.style.display = '';
    listEl.style.minWidth = '';
    const w = Math.max(216, Math.min(340, natW));
    const h = Math.max(32, Math.ceil(listEl.getBoundingClientRect().height) + 2);
    requestAnimationFrame(() => {
      if (currentSeq !== reqSeq) return;
      if (Math.abs(w - window.innerWidth) > 1 || Math.abs(h - window.innerHeight) > 1) {
        send('ctx_resize', { seq: reqSeq, w, h });
      }
    });
  }
}

window.__kajoClearCtxMenu = clearUi;

window.__kajoOpenCtxMenu = (payload) => {
  if (!payload) return;
  const ds = document.documentElement.style;
  if (payload.accent) ds.setProperty('--metro-accent', payload.accent);
  if (payload.font) ds.setProperty('--metro-font', '"' + payload.font + '", "Fira Code", monospace');
  if (payload.font_size) ds.setProperty('--metro-font-size', payload.font_size + 'px');
  if (payload.sub_size) ds.setProperty('--metro-sub-size', payload.sub_size + 'px');
  if (payload.badge_size) ds.setProperty('--metro-badge-size', payload.badge_size + 'px');

  currentSeq = Number(payload.seq) || 0;
  hadFocus = document.hasFocus();
  stack = [{ title: '', items: payload.items || [], activeIdx: -1 }];
  renderCurrentLevel(true);
  if (document.body) document.body.focus();
  window.focus();
};

window.addEventListener('focus', () => {
  hadFocus = true;
});

window.addEventListener('blur', () => {
  if (currentSeq && hadFocus) {
    cancelMenu();
  }
});

document.addEventListener('contextmenu', (e) => {
  e.preventDefault();
});

function moveActive(delta) {
  const f = curFrame();
  if (!f) return;
  const indices = [];
  renderedRows.forEach((r, i) => { if (r && r.selectable) indices.push(i); });
  if (!indices.length) return;
  const curPos = indices.indexOf(f.activeIdx);
  let nextPos;
  if (curPos === -1) {
    nextPos = (delta >= 0) ? 0 : (indices.length - 1);
  } else {
    nextPos = (curPos + delta + indices.length) % indices.length;
  }
  setActiveIndex(indices[nextPos]);
}

document.addEventListener('keydown', (e) => {
  const f = curFrame();
  if (!f || !currentSeq) return;
  if (e.key === 'Escape') {
    e.preventDefault();
    if (!popSubmenu()) cancelMenu();
  } else if (e.key === 'ArrowDown') {
    e.preventDefault();
    moveActive(1);
  } else if (e.key === 'ArrowUp') {
    e.preventDefault();
    moveActive(-1);
  } else if (e.key === 'Home') {
    e.preventDefault();
    const idx = renderedRows.findIndex(r => r && r.selectable);
    if (idx >= 0) setActiveIndex(idx);
  } else if (e.key === 'End') {
    e.preventDefault();
    for (let i = renderedRows.length - 1; i >= 0; --i) {
      if (renderedRows[i] && renderedRows[i].selectable) {
        setActiveIndex(i);
        break;
      }
    }
  } else if (e.key === 'ArrowRight') {
    const r = (f.activeIdx >= 0) ? renderedRows[f.activeIdx] : null;
    if (r && r.selectable && r.item && r.item.type === 'submenu') {
      e.preventDefault();
      pushSubmenu(r.item);
    }
  } else if (e.key === 'ArrowLeft') {
    if (stack.length > 1) {
      e.preventDefault();
      popSubmenu();
    }
  } else if (e.key === 'Enter' || e.key === ' ') {
    const r = (f.activeIdx >= 0) ? renderedRows[f.activeIdx] : null;
    if (!r || !r.selectable) return;
    e.preventDefault();
    if (r.isBack) {
      popSubmenu();
    } else if (r.item && r.item.type === 'submenu') {
      pushSubmenu(r.item);
    } else {
      selectItem(r.item, e);
    }
  }
});

send('ctx_ready');
</script>
</body>
</html>
)KAJO";

}  // namespace kajo_web
