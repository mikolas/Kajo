#include "web_cef/cef_chrome_ui_internal.h"

namespace kajo_web {

const char* const kTopbarHtml = R"KAJO(<!doctype html>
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
  .bar-wrap {
    height: var(--metro-topbar-h);
    background: var(--metro-surface-3);
    border-bottom: 1px solid var(--metro-border);
    overflow: hidden;
  }
  .bar-wrap.collapsed {
    height: 6px;
    background: rgba(0, 0, 0, 0.01);
    border-bottom: none;
    border-top: 2px solid var(--metro-border-strong);
  }
  .bar-wrap.collapsed .bar { display: none; }
  .bar {
    height: calc(var(--metro-topbar-h) - 1px);
    display: flex;
    align-items: center;
    gap: 4px;
    padding: 0 8px;
    -webkit-app-region: drag;
  }
  .cluster {
    display: flex;
    align-items: center;
    gap: 4px;
    -webkit-app-region: no-drag;
    flex-shrink: 0;
  }
  .drag-spacer {
    flex: 0 1 16px;
    min-width: 8px;
    height: calc(var(--metro-topbar-h) - 1px);
    -webkit-app-region: drag;
  }
  .btn {
    height: var(--metro-ctrl-h);
    min-width: var(--metro-ctrl-h);
    padding: 0 8px;
    background: var(--metro-surface-4);
    border: 1px solid var(--metro-border);
    color: var(--metro-fg);
    display: inline-flex;
    align-items: center;
    justify-content: center;
    cursor: pointer;
    font-size: var(--metro-sub-size);
    font-weight: 600;
    line-height: 1;
  }
  .btn svg, .pill svg {
    width: var(--metro-icon-size);
    height: var(--metro-icon-size);
    display: block;
    flex-shrink: 0;
  }
  .btn:hover:not(:disabled) {
    background: var(--metro-surface-hover);
    border-color: var(--metro-accent);
  }
  .btn:disabled {
    opacity: 0.35;
    cursor: default;
  }
  .btn.active {
    border-color: var(--metro-accent);
    color: var(--metro-fg-primary);
  }
  .btn.sw-chip {
    border-color: var(--metro-warning);
    color: var(--metro-warning);
    font-size: var(--metro-badge-size);
    letter-spacing: 0.4px;
    padding: 0 8px;
  }
  .toast-pill {
    height: var(--metro-ctrl-h);
    padding: 0 10px;
    display: inline-flex;
    align-items: center;
    background: var(--metro-surface-3);
    border: 1px solid var(--metro-accent);
    color: var(--metro-fg-primary);
    font-size: var(--metro-badge-size);
    font-weight: 600;
    letter-spacing: 0.3px;
    white-space: nowrap;
    flex-shrink: 0;
    -webkit-app-region: no-drag;
  }
  .btn.close {
    background: transparent;
    border-color: transparent;
    color: var(--metro-fg-secondary);
  }
  .btn.close:hover {
    background: var(--metro-urgent);
    border-color: var(--metro-urgent);
    color: var(--metro-fg-primary);
  }
  .omnibar-wrap {
    flex: 1 1 auto;
    min-width: 180px;
    height: var(--metro-ctrl-h);
    display: flex;
    align-items: center;
    background: var(--metro-surface-1);
    border: 1px solid var(--metro-border-strong);
    -webkit-app-region: no-drag;
  }
  .omnibar-wrap.focused {
    border-color: var(--metro-accent);
    background: var(--metro-surface-0);
  }
  .sec-badge {
    padding: 0 8px;
    height: calc(var(--metro-ctrl-h) - 2px);
    display: inline-flex;
    align-items: center;
    font-size: var(--metro-badge-size);
    font-weight: 600;
    color: var(--metro-fg-dim);
    border-right: 1px solid var(--metro-border);
    flex-shrink: 0;
  }
  .sec-badge.tls { color: var(--metro-success); }
  .sec-badge.warn { color: var(--metro-warning); }
  .sec-badge.kajo { color: var(--metro-accent); }
  .omni-field {
    flex: 1 1 auto;
    min-width: 0;
    height: calc(var(--metro-ctrl-h) - 2px);
    position: relative;
    display: flex;
    align-items: center;
  }
  .omni-display {
    position: absolute;
    inset: 0;
    z-index: 1;
    pointer-events: none;
    display: flex;
    align-items: center;
    padding: 0 10px;
    font-size: var(--metro-font-size);
    white-space: nowrap;
    overflow: hidden;
  }
  .omni-host {
    color: var(--metro-fg-primary);
    font-weight: 600;
    flex-shrink: 0;
  }
  .omni-host.kajo-scheme { color: var(--metro-accent); }
  .omni-path {
    color: var(--metro-fg-dim);
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .omni-ph { color: var(--metro-fg-dim); }
  .omnibar-wrap.focused #omniDisplay { display: none; }
  #omnibar {
    width: 100%;
    height: calc(var(--metro-ctrl-h) - 2px);
    position: relative;
    z-index: 2;
    background: transparent;
    border: none;
    padding: 0 10px;
    font-size: var(--metro-font-size);
    color: var(--metro-fg);
  }
  .omnibar-wrap:not(.focused) #omnibar {
    color: transparent;
    caret-color: transparent;
  }
  .omnibar-wrap:not(.focused) #omnibar::selection {
    background: transparent;
    color: transparent;
  }
  .omnibar-wrap:not(.focused) #omnibar::placeholder { color: transparent; }
  .pill {
    height: calc(var(--metro-ctrl-h) - 2px);
    padding: 0 8px;
    background: transparent;
    border: none;
    border-left: 1px solid var(--metro-border);
    color: var(--metro-fg-dim);
    display: inline-flex;
    align-items: center;
    gap: 5px;
    cursor: pointer;
    font-size: var(--metro-badge-size);
    font-weight: 600;
    flex-shrink: 0;
  }
  .pill:hover { background: var(--metro-surface-hover); color: var(--metro-fg-primary); }
  .pill.shield-on { color: var(--metro-warning); }
  .pill.shield-paused { color: var(--metro-fg-dim); }
  .pill.star-on { color: #f5b942; }
  .pill.theme-light { color: #f5b942; }
  .pill.theme-dark { color: var(--metro-accent); }
  .hidden { display: none !important; }
  .dl-btn {
    position: relative;
    gap: 5px;
    padding: 0 8px;
    overflow: hidden;
  }
  .media-btn {
    gap: 4px;
    padding: 0 8px;
    color: var(--metro-fg-dim);
  }
  .media-btn.media-has {
    border-color: var(--metro-accent);
    color: var(--metro-fg-primary);
  }
  .media-btn.media-has .media-cnt {
    color: var(--metro-accent);
    font-weight: 700;
  }
  .dl-btn.dl-busy {
    border-color: var(--metro-accent);
    color: var(--metro-fg-primary);
  }
  .dl-dot {
    width: 6px;
    height: 6px;
    background: var(--metro-success);
    display: none;
  }
  .dl-btn.dl-done .dl-dot { display: inline-block; }
  .dl-prog {
    position: absolute;
    left: 0; right: 0; bottom: 0;
    height: 2px;
    background: var(--metro-border);
    display: none;
    pointer-events: none;
  }
  .dl-btn.dl-busy .dl-prog { display: block; }
  .dl-prog > span {
    display: block;
    height: 100%;
    background: var(--metro-accent);
    transition: width 120ms linear;
  }
  .profile-btn {
    gap: 6px;
    padding: 0 10px;
    font-size: var(--metro-sub-size);
    letter-spacing: 0.4px;
  }
  .dot {
    width: 8px;
    height: 8px;
    background: var(--metro-accent);
    display: inline-block;
  }
  .load-bar {
    position: fixed;
    left: 0; top: 0;
    height: 2px;
    width: 0;
    background: var(--metro-accent);
    transition: width 140ms linear, opacity 180ms ease;
    opacity: 0;
    pointer-events: none;
    z-index: 5;
  }
  .load-bar.active { width: 72%; opacity: 1; }
  @media (max-width: 959px) {
    .bar { padding: 0 6px; gap: 3px; }
    .drag-spacer { display: none; }
    #profileLabel { display: none; }
    .profile-btn { padding: 0 8px; }
    .omnibar-wrap { min-width: 140px; }
  }
  @media (max-width: 639px) {
    .bar { padding: 0 4px; gap: 2px; }
    #secBadge, #btnTabTheme, #btnInstallApp, #btnSettings, #blockedNum { display: none; }
    .omnibar-wrap { min-width: 96px; }
    .btn { padding: 0 6px; }
  }
</style>
</head>
<body>
<div id="loadBar" class="load-bar"></div>
<div id="barWrap" class="bar-wrap">
  <div class="bar">
    <div class="cluster">
      <button id="btnBack" class="btn" title="Back (Alt+Left)" aria-label="Back"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="square" stroke-linejoin="miter"><path d="M13 8H3.5M7.5 4L3.5 8l4 4"/></svg></button>
      <button id="btnFwd" class="btn" title="Forward (Alt+Right)" aria-label="Forward"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="square" stroke-linejoin="miter"><path d="M3 8h9.5M8.5 4l4 4-4 4"/></svg></button>
      <button id="btnReload" class="btn" title="Reload / Stop (Ctrl+R · Shift+R Hard)" aria-label="Reload"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="square" stroke-linejoin="miter"><path d="M13 8a5 5 0 1 1-1.35-3.42"/><path d="M13 2.5v3h-3"/></svg></button>
      <button id="btnRail" class="btn" title="Toggle Tab Rail (Ctrl+B)" aria-label="Toggle Tab Rail"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="square" stroke-linejoin="miter"><rect x="2" y="2.5" width="12" height="11"/><path d="M6 2.5v11"/></svg></button>
    </div>

    <div class="drag-spacer"></div>

    <div id="omniWrap" class="omnibar-wrap">
      <span id="secBadge" class="sec-badge">❖</span>
      <div class="omni-field">
        <div id="omniDisplay" class="omni-display">
          <span id="omniHost" class="omni-host"></span><span id="omniPath" class="omni-path"></span><span id="omniPh" class="omni-ph hidden">Search or enter URL (Ctrl+L · Ctrl+K Palette)</span>
        </div>
        <input id="omnibar" type="text" spellcheck="false" autocomplete="off"
               placeholder="Search or enter URL (Ctrl+L · Ctrl+K Palette)">
      </div>
      <button id="btnShield" class="pill shield-on" title="Adblock &amp; Trackers">
        <svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="square" stroke-linejoin="miter"><path d="M8 2L3 4v4c0 3.2 2.1 5.1 5 6 2.9-.9 5-2.8 5-6V4L8 2z"/></svg><span id="blockedNum">0</span>
      </button>
      <button id="btnTabTheme" class="pill hidden" title="Tab Color Scheme (Auto)" aria-label="Tab Color Scheme"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6"><circle cx="8" cy="8" r="5.5"/><path d="M8 2.5A5.5 5.5 0 0 1 8 13.5Z" fill="currentColor" stroke="none"/></svg></button>
      <button id="btnInstallApp" class="pill hidden" title="Install Site as Web App" aria-label="Install Web App"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="square" stroke-linejoin="miter"><rect x="2" y="2.5" width="9" height="9"/><path d="M5 13.5h9v-9"/><path d="M6.5 5.2v3.6M4.7 7h3.6"/></svg></button>
      <button id="btnStar" class="pill" title="Bookmark Page (Ctrl+D)" aria-label="Bookmark"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="miter"><polygon points="8,2.2 9.8,6 14,6.6 11,9.5 11.7,13.7 8,11.7 4.3,13.7 5,9.5 2,6.6 6.2,6"/></svg></button>
    </div>

    <div class="drag-spacer"></div>

    <div class="cluster">
      <span id="toastPill" class="toast-pill hidden"></span>
      <button id="btnSwRender" class="btn sw-chip hidden" title="Hardware GPU acceleration disabled — open kajo://gpu">⚠ SW RENDER</button>
      <button id="btnMedia" class="btn media-btn hidden" title="Video &amp; Media Downloader (Ctrl+Shift+V)"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="square" stroke-linejoin="miter"><rect x="1.8" y="3" width="12.4" height="10"/><path d="M6.5 5.6L10.8 8 6.5 10.4Z" fill="currentColor" stroke="none"/></svg><span id="mediaCount" class="media-cnt">0</span></button>
      <button id="btnDl" class="btn dl-btn" title="Downloads (Ctrl+J)" aria-label="Downloads">
        <svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="square" stroke-linejoin="miter"><path d="M8 2.5v8M4.5 7.5L8 11l3.5-3.5M3 13.5h10"/></svg><span id="dlCount"></span><span class="dl-dot"></span>
        <span class="dl-prog"><span id="dlProgBar" style="width:0%"></span></span>
      </button>
      <button id="btnZoom" class="btn hidden" title="Reset Zoom (Ctrl+0)"><span id="zoomLabel">100%</span></button>
      <button id="btnProfile" class="btn profile-btn" title="Profiles &amp; Private Mode (Ctrl+Shift+M)">
        <span id="profileDot" class="dot"></span>
        <span id="profileLabel">DEFAULT</span>
      </button>
      <button id="btnSettings" class="btn" title="Web Settings (Ctrl+,)" aria-label="Settings"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="square"><circle cx="8" cy="8" r="2.5"/><path d="M8 1.8v1.6M8 12.6v1.6M1.8 8h1.6M12.6 8h1.6M3.6 3.6l1.1 1.1M11.3 11.3l1.1 1.1M12.4 3.6l-1.1 1.1M4.7 11.3l-1.1 1.1"/></svg></button>
      <button id="btnFloat" class="btn" title="Float / Tile Window" aria-label="Float or Tile"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="square" stroke-linejoin="miter"><rect x="2.5" y="5.5" width="8" height="8"/><path d="M5.5 5.5v-3h8v8h-3"/></svg></button>
      <button id="btnClose" class="btn close" title="Close Browser (Ctrl+Q)" aria-label="Close"><svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="square"><path d="M3.5 3.5l9 9M12.5 3.5l-9 9"/></svg></button>
    </div>
  </div>
</div>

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

const barWrap = document.getElementById('barWrap');
const omni = document.getElementById('omnibar');
const omniWrap = document.getElementById('omniWrap');
const omniDisplay = document.getElementById('omniDisplay');
const omniHost = document.getElementById('omniHost');
const omniPath = document.getElementById('omniPath');
const omniPh = document.getElementById('omniPh');
const btnBack = document.getElementById('btnBack');
const btnFwd = document.getElementById('btnFwd');
const btnReload = document.getElementById('btnReload');
const btnRail = document.getElementById('btnRail');
const secBadge = document.getElementById('secBadge');
const btnShield = document.getElementById('btnShield');
const blockedNum = document.getElementById('blockedNum');
const btnTabTheme = document.getElementById('btnTabTheme');
const btnInstallApp = document.getElementById('btnInstallApp');
const btnStar = document.getElementById('btnStar');
const btnSwRender = document.getElementById('btnSwRender');
const toastPill = document.getElementById('toastPill');
const btnMedia = document.getElementById('btnMedia');
const mediaCount = document.getElementById('mediaCount');
const btnDl = document.getElementById('btnDl');
const dlCount = document.getElementById('dlCount');
const dlProgBar = document.getElementById('dlProgBar');
const btnZoom = document.getElementById('btnZoom');
const zoomLabel = document.getElementById('zoomLabel');
const btnProfile = document.getElementById('btnProfile');
const profileDot = document.getElementById('profileDot');
const profileLabel = document.getElementById('profileLabel');
const loadBar = document.getElementById('loadBar');

let lastState = null;
let lastTabId = 0;
let acSelectedIdx = -1;
let toastTimer = null;
let omniDirty = false;
let pointerDownInOmni = false;
let selectAllOnMouseUp = false;
let ctxMenuOpenOnOmni = false;

window.__kajoToast = (msg) => {
  if (!toastPill) return;
  if (!msg) {
    toastPill.classList.add('hidden');
    return;
  }
  toastPill.textContent = msg;
  toastPill.classList.remove('hidden');
  if (toastTimer) clearTimeout(toastTimer);
  toastTimer = setTimeout(() => {
    toastPill.classList.add('hidden');
    toastTimer = null;
  }, 1800);
};

function updateOmniDisplay(url) {
  omniHost.className = 'omni-host';
  omniHost.textContent = '';
  omniPath.textContent = '';
  omniPh.classList.add('hidden');
  if (!url || url === 'about:blank') {
    omniPh.classList.remove('hidden');
    return;
  }
  if (url.startsWith('view-source:')) {
    omniHost.classList.add('kajo-scheme');
    omniHost.textContent = 'view-source:';
    omniPath.textContent = url.slice('view-source:'.length);
    return;
  }
  if (url.startsWith('file://')) {
    omniHost.classList.add('kajo-scheme');
    omniHost.textContent = 'file://';
    const rawPath = url.slice('file://'.length);
    try { omniPath.textContent = decodeURIComponent(rawPath); } catch (_) { omniPath.textContent = rawPath; }
    return;
  }
  if (url.startsWith('kajo://') || url.startsWith('chrome://')) {
    omniHost.classList.add('kajo-scheme');
    const idx = url.indexOf('/', url.indexOf('://') + 3);
    if (idx >= 0) {
      omniHost.textContent = url.slice(0, idx);
      omniPath.textContent = url.slice(idx);
    } else {
      omniHost.textContent = url;
    }
    return;
  }
  try {
    const u = new URL(url);
    if (u.host) {
      omniHost.textContent = u.host;
      const tail = (u.pathname === '/' && !u.search && !u.hash) ? '' : (u.pathname + u.search + u.hash);
      omniPath.textContent = tail;
      return;
    }
  } catch (_) {}
  omniHost.textContent = url;
}

function resetOmniVisual(blurInput) {
  omniDirty = false;
  ctxMenuOpenOnOmni = false;
  selectAllOnMouseUp = false;
  pointerDownInOmni = false;
  omniWrap.classList.remove('focused');
  try { omni.setSelectionRange(0, 0); } catch (_) {}
  omni.scrollLeft = 0;
  if (lastState) {
    omni.value = lastState.active_url || '';
    updateOmniDisplay(omni.value);
  }
  if (blurInput && document.activeElement === omni) {
    omni.blur();
  }
}

window.__kajoFocusOmnibar = (url) => {
  ctxMenuOpenOnOmni = false;
  selectAllOnMouseUp = false;
  pointerDownInOmni = false;
  const targetUrl = (typeof url === 'string' && url.length > 0)
    ? url
    : ((lastState && lastState.active_url) || '');
  if (!omniDirty) {
    omni.value = targetUrl;
  }
  omniWrap.classList.add('focused');
  omni.focus({ preventScroll: true });
  omni.select();
};

window.__kajoBlurOmnibar = () => {
  acSelectedIdx = -1;
  resetOmniVisual(true);
};

window.__kajoOmniCtxState = (open, keepFocus) => {
  ctxMenuOpenOnOmni = !!open;
  if (!ctxMenuOpenOnOmni && !keepFocus && (!document.hasFocus() || document.activeElement !== omni)) {
    resetOmniVisual(true);
  }
};

barWrap.addEventListener('mouseenter', () => {
  if (lastState && lastState.topbar_mode === 1) send('topbar_hover', { inside: true });
});
barWrap.addEventListener('mousemove', () => {
  if (lastState && lastState.topbar_mode === 1 && !lastState.topbar_hover_open) {
    send('topbar_hover', { inside: true });
  }
});
barWrap.addEventListener('mouseleave', () => {
  if (lastState && lastState.topbar_mode === 1) send('topbar_hover', { inside: false });
});

const SVG_RELOAD = '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="square" stroke-linejoin="miter"><path d="M13 8a5 5 0 1 1-1.35-3.42"/><path d="M13 2.5v3h-3"/></svg>';
const SVG_STOP = '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="square"><path d="M3.5 3.5l9 9M12.5 3.5l-9 9"/></svg>';
const SVG_STAR_OUTLINE = '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="miter"><polygon points="8,2.2 9.8,6 14,6.6 11,9.5 11.7,13.7 8,11.7 4.3,13.7 5,9.5 2,6.6 6.2,6"/></svg>';
const SVG_STAR_FILLED = '<svg viewBox="0 0 16 16" fill="currentColor" stroke="currentColor" stroke-width="1.2" stroke-linejoin="miter"><polygon points="8,2.2 9.8,6 14,6.6 11,9.5 11.7,13.7 8,11.7 4.3,13.7 5,9.5 2,6.6 6.2,6"/></svg>';
const SVG_THEME_AUTO = '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6"><circle cx="8" cy="8" r="5.5"/><path d="M8 2.5A5.5 5.5 0 0 1 8 13.5Z" fill="currentColor" stroke="none"/></svg>';
const SVG_THEME_LIGHT = '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="square"><circle cx="8" cy="8" r="3"/><path d="M8 1.5v2M8 12.5v2M1.5 8h2M12.5 8h2M3.4 3.4l1.4 1.4M11.2 11.2l1.4 1.4M12.6 3.4l-1.4 1.4M4.8 11.2l-1.4 1.4"/></svg>';
const SVG_THEME_DARK = '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="miter"><path d="M12.8 10.2A5.5 5.5 0 0 1 5.8 3.2a5.5 5.5 0 1 0 7 7z"/></svg>';
let lastIsLoading = null;
let lastIsBookmarked = null;
let lastTabTheme = null;

window.__kajoApply = (s) => {
  lastState = s;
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
  acSelectedIdx = typeof s.ac_selected_idx === 'number' ? s.ac_selected_idx : -1;
  const isCollapsed = (s.topbar_mode === 1 && !s.topbar_hover_open);
  barWrap.className = 'bar-wrap' + (isCollapsed ? ' collapsed' : '');

  btnBack.disabled = !s.can_go_back;
  btnFwd.disabled = !s.can_go_forward;
  if (lastIsLoading !== !!s.is_loading) {
    lastIsLoading = !!s.is_loading;
    btnReload.innerHTML = lastIsLoading ? SVG_STOP : SVG_RELOAD;
  }
  loadBar.classList.toggle('active', !!s.is_loading);
  btnRail.classList.toggle('active', s.rail_mode === 2);

  const tabChanged = !!(s.active_tab_id && s.active_tab_id !== lastTabId);
  lastTabId = s.active_tab_id || 0;
  const isActivelyEditing = (document.activeElement === omni && document.hasFocus());
  const nextUrl = s.active_url || '';
  if (tabChanged) {
    resetOmniVisual(true);
    omni.value = nextUrl;
    updateOmniDisplay(nextUrl);
  } else if (!isActivelyEditing && !ctxMenuOpenOnOmni) {
    omniDirty = false;
    omniWrap.classList.remove('focused');
    try { omni.setSelectionRange(0, 0); } catch (_) {}
    omni.scrollLeft = 0;
    omni.value = nextUrl;
    updateOmniDisplay(nextUrl);
  } else {
    updateOmniDisplay(nextUrl);
    if (!omniDirty && omni.value !== nextUrl) {
      const wasAllSelected = (omni.selectionStart === 0 && omni.selectionEnd === omni.value.length);
      omni.value = nextUrl;
      if (wasAllSelected && isActivelyEditing) omni.select();
    }
  }

  const url = s.active_url || '';
  secBadge.className = 'sec-badge';
  if (url.startsWith('https://')) {
    secBadge.textContent = '🔒 HTTPS';
    secBadge.classList.add('tls');
  } else if (url.startsWith('view-source:')) {
    secBadge.textContent = '⟨/⟩ SRC';
    secBadge.classList.add('kajo');
  } else if (url.startsWith('kajo://')) {
    secBadge.textContent = '❖ KAJO';
    secBadge.classList.add('kajo');
  } else if (url.startsWith('file://')) {
    secBadge.textContent = '📄 FILE';
    secBadge.classList.add('kajo');
  } else if (url.startsWith('http://')) {
    secBadge.textContent = 'ⓘ HTTP';
    secBadge.classList.add('warn');
  } else {
    secBadge.textContent = '❖';
  }

  blockedNum.textContent = String(s.tab_blocked || 0);
  btnShield.className = 'pill ' + ((s.adblock_enabled && !s.host_paused) ? 'shield-on' : 'shield-paused');
  btnShield.title = s.host_paused ? 'Protection paused on ' + (s.active_host || 'host') :
                    'Adblock active · ' + (s.tab_blocked || 0) + ' blocked on tab · ' + (s.total_blocked || 0) + ' session';

  const canTabTheme = !!s.active_url && (s.active_url.startsWith('http://') ||
                      s.active_url.startsWith('https://') || s.active_url.startsWith('file://'));
  btnTabTheme.classList.toggle('hidden', !canTabTheme);
  const ts = Number(s.active_tab_color_scheme) || 0;
  const defDark = s.default_color_scheme_dark !== false;
  if (lastTabTheme !== ts) {
    lastTabTheme = ts;
    btnTabTheme.innerHTML = ts === 1 ? SVG_THEME_LIGHT : (ts === 2 ? SVG_THEME_DARK : SVG_THEME_AUTO);
  }
  btnTabTheme.classList.toggle('theme-light', ts === 1);
  btnTabTheme.classList.toggle('theme-dark', ts === 2);
  if (ts === 1) {
    btnTabTheme.title = 'Tab theme: Light (this tab) · Click for ' + (defDark ? 'Dark' : 'Auto');
  } else if (ts === 2) {
    btnTabTheme.title = 'Tab theme: Dark (this tab) · Click for ' + (defDark ? 'Auto' : 'Light');
  } else {
    btnTabTheme.title = 'Tab theme: Auto (' + (defDark ? 'Dark' : 'Light') + ') · Click for ' + (defDark ? 'Light' : 'Dark');
  }

  if (lastIsBookmarked !== !!s.is_bookmarked) {
    lastIsBookmarked = !!s.is_bookmarked;
    btnStar.innerHTML = lastIsBookmarked ? SVG_STAR_FILLED : SVG_STAR_OUTLINE;
  }
  btnStar.classList.toggle('star-on', !!s.is_bookmarked);

  const canInstallApp = !!s.active_url && (s.active_url.startsWith('http://') || s.active_url.startsWith('https://'));
  btnInstallApp.classList.toggle('hidden', !canInstallApp);
  const appInstalled = !!(s.install_draft && s.install_draft.already_installed);
  btnInstallApp.classList.toggle('star-on', appInstalled);
  btnInstallApp.title = appInstalled
    ? ('Web App Installed: ' + (s.install_draft.name || '') + ' (Click to Launch or Manage)')
    : 'Install Site as Web App (Chromeless Window)';

  btnSwRender.classList.toggle('hidden', s.hw_accel_enabled !== false);

  const mc = (s.media_streams || []).length;
  const canUseMedia = !!s.active_url &&
      (s.active_url.startsWith('http://') || s.active_url.startsWith('https://'));
  btnMedia.classList.toggle('hidden', !canUseMedia && mc === 0);
  btnMedia.classList.toggle('media-has', mc > 0);
  btnMedia.classList.toggle('active', s.overlay_mode === 'media');
  mediaCount.textContent = mc > 0 ? String(mc) : '';
  btnMedia.title = mc > 0
    ? ('Video & Media Downloader (' + mc + ' detected) · Ctrl+Shift+V')
    : 'Video & Media Downloader (Click or Ctrl+Shift+V)';

  const dls = s.downloads || [];
  const activeDls = dls.filter(d => d.in_progress);
  btnDl.classList.toggle('active', s.overlay_mode === 'downloads');
  btnDl.classList.toggle('dl-busy', activeDls.length > 0);
  btnDl.classList.toggle('dl-done', activeDls.length === 0 && !!s.downloads_unseen_complete);
  if (activeDls.length > 0) {
    let known = 0, sumPct = 0;
    for (const d of activeDls) {
      if (d.percent >= 0) { sumPct += Math.min(100, d.percent); ++known; }
    }
    const pct = known > 0 ? Math.round(sumPct / known) : -1;
    dlCount.textContent = pct >= 0 ? (pct + '%') : String(activeDls.length);
    dlProgBar.style.width = (pct >= 0 ? pct : 35) + '%';
    btnDl.title = 'Downloads active (' + activeDls.length + ') · Click or Ctrl+J';
  } else {
    dlCount.textContent = '';
    dlProgBar.style.width = '0%';
    btnDl.title = 'Downloads (' + dls.length + ' total) · Ctrl+J';
  }

  btnZoom.classList.toggle('hidden', (s.zoom_pct || 100) === (s.default_zoom_pct || 100));
  zoomLabel.textContent = (s.zoom_pct || 100) + '%';

  profileDot.style.background = s.private_mode ? '#b4009e' : (s.profile_accent || s.accent_color || '#0078d4');
  profileLabel.textContent = s.private_mode ? 'PRIVATE' : (s.profile_name || 'DEFAULT');
};

omni.addEventListener('mousedown', (e) => {
  if (e.button === 2) {
    ctxMenuOpenOnOmni = true;
    omniWrap.classList.add('focused');
    return;
  }
  if (e.button === 0) {
    pointerDownInOmni = true;
    if (!omniWrap.classList.contains('focused')) {
      selectAllOnMouseUp = true;
    }
  }
});
omni.addEventListener('mouseup', (e) => {
  pointerDownInOmni = false;
  if (selectAllOnMouseUp && e.button === 0) {
    selectAllOnMouseUp = false;
    if (document.activeElement === omni && omni.selectionStart === omni.selectionEnd) {
      omni.select();
    }
  }
});
omni.addEventListener('focus', () => {
  omniWrap.classList.add('focused');
  if (!omniDirty && lastState) {
    omni.value = lastState.active_url || '';
  }
  send('topbar_focus', { focused: true });
  if (ctxMenuOpenOnOmni) {
    ctxMenuOpenOnOmni = false;
    return;
  }
  if (!pointerDownInOmni && !selectAllOnMouseUp) {
    omni.select();
  }
});
omni.addEventListener('blur', () => {
  pointerDownInOmni = false;
  selectAllOnMouseUp = false;
  if (ctxMenuOpenOnOmni) {
    return;
  }
  resetOmniVisual(false);
  acSelectedIdx = -1;
  send('topbar_focus', { focused: false });
  setTimeout(() => {
    if (document.activeElement !== omni || !document.hasFocus()) {
      send('ac_close');
    }
  }, 150);
});
window.addEventListener('blur', () => {
  pointerDownInOmni = false;
  selectAllOnMouseUp = false;
  if (ctxMenuOpenOnOmni) {
    return;
  }
  if (omniWrap.classList.contains('focused') || document.activeElement === omni) {
    resetOmniVisual(true);
    acSelectedIdx = -1;
    send('topbar_focus', { focused: false });
    setTimeout(() => {
      if (document.activeElement !== omni || !document.hasFocus()) {
        send('ac_close');
      }
    }, 150);
  }
});
omni.addEventListener('input', () => {
  omniDirty = true;
  acSelectedIdx = -1;
  send('ac_query', { query: omni.value });
});
omni.addEventListener('keydown', (e) => {
  if (e.key === 'Enter') {
    e.preventDefault();
    const val = omni.value;
    if (acSelectedIdx >= 0) {
      send('ac_accept', { index: acSelectedIdx });
    } else {
      send('navigate', { input: val });
    }
    acSelectedIdx = -1;
    resetOmniVisual(true);
    send('topbar_focus', { focused: false });
  } else if (e.key === 'Escape') {
    e.preventDefault();
    acSelectedIdx = -1;
    resetOmniVisual(true);
    send('topbar_focus', { focused: false });
    send('ac_close');
    send('focus_content');
  } else if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    const count = (lastState && typeof lastState.ac_count === 'number') ? lastState.ac_count : 0;
    if (!count || !(lastState && lastState.ac_visible)) return;
    e.preventDefault();
    const delta = (e.key === 'ArrowDown') ? 1 : -1;
    acSelectedIdx = (acSelectedIdx < 0)
      ? (delta > 0 ? 0 : (count - 1))
      : ((acSelectedIdx + delta + count) % count);
    send('ac_step', { delta });
  }
});

btnBack.onclick = () => send('back');
btnFwd.onclick = () => send('forward');
btnReload.onclick = () => send('reload_or_stop');
btnRail.onclick = () => send('toggle_rail');
btnShield.onclick = () => send('toggle_overlay', { mode: 'adblock' });
btnTabTheme.onclick = () => send('cycle_tab_theme');
btnInstallApp.onclick = () => send('open_install_app');
btnStar.onclick = () => send('toggle_bookmark');
btnSwRender.onclick = () => send('open_kajo_page', { page: 'kajo://gpu' });
btnMedia.onclick = () => send('toggle_overlay', { mode: 'media' });
btnDl.onclick = () => send('toggle_overlay', { mode: 'downloads' });
btnZoom.onclick = () => send('zoom_reset');
btnProfile.onclick = () => send('toggle_overlay', { mode: 'profiles' });
document.getElementById('btnSettings').onclick = () => send('open_settings');
document.getElementById('btnFloat').onclick = () => send('toggle_float');
document.getElementById('btnClose').onclick = () => send('close_window');

window.__kajoSetBlocked = (tabBlocked, totalBlocked) => {
  const tb = Number(tabBlocked) || 0;
  const tot = Number(totalBlocked) || 0;
  blockedNum.textContent = String(tb);
  if (lastState) {
    lastState.tab_blocked = tb;
    lastState.total_blocked = tot;
    if (!lastState.host_paused) {
      btnShield.title = 'Adblock active · ' + tb + ' blocked on tab · ' + tot + ' session';
    }
  }
};

send('get_state').then(s => { if (s) window.__kajoApply(s); });
</script>
</body>
</html>
)KAJO";


const char* const kPermHtml = R"KAJO(<!doctype html>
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
  }
  body {
    width: 100%;
    height: 100%;
    overflow: hidden;
    background: var(--metro-surface-bg);
  }
  .panel {
    width: 100%;
    height: 100%;
    display: flex;
    flex-direction: column;
    background: var(--metro-surface-bg);
  }
  .xbtn {
    background: transparent;
    border: 1px solid transparent;
    color: var(--metro-fg-secondary);
    padding: 4px 10px;
    cursor: pointer;
    font-size: var(--metro-badge-size);
  }
  .xbtn:hover { background: var(--metro-urgent); border-color: var(--metro-urgent); color: var(--metro-fg-primary); }
  .btn {
    padding: 5px 10px;
    background: var(--metro-surface-4);
    border: 1px solid var(--metro-border-strong);
    color: var(--metro-fg);
    cursor: pointer;
    font-size: var(--metro-sub-size);
  }
  .btn:hover { background: var(--metro-surface-hover); border-color: var(--metro-accent); }
  .btn.primary { background: var(--metro-accent); border-color: var(--metro-accent); color: var(--metro-fg-primary); }
  .btn.bad:hover { background: var(--metro-urgent); border-color: var(--metro-urgent); color: var(--metro-fg-primary); }
  .perm-bar {
    height: 100%;
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 8px;
    padding: 0 10px;
    background: var(--metro-surface-3);
    border-left: 4px solid var(--metro-warning);
  }
  .perm-msg {
    flex: 1;
    min-width: 0;
    font-size: var(--metro-font-size);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .perm-msg strong { color: #ffffff; }
</style>
</head>
<body>
<div id="root" class="panel"></div>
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

const root = document.getElementById('root');
let renderedInfobarKey = '';

window.__kajoApply = (s) => {
  if (!s) return;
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

  const unresp = s.active_unresponsive || {};
  const dlg = s.active_js_dialog || {};
  const ap = s.active_permission || {};
  let nextKey = '';
  if (unresp.tab_id) {
    nextKey = 'unresp:' + unresp.tab_id + ':' + (unresp.title || unresp.url || '');
  } else if (dlg.req_id && s.overlay_mode !== 'jsdialog') {
    nextKey = 'dlg:' + dlg.req_id;
  } else if (ap.req_id) {
    nextKey = 'perm:' + ap.req_id;
  }
  if (nextKey === renderedInfobarKey && root.children.length > 0) return;
  renderedInfobarKey = nextKey;

  root.innerHTML = '';
  if (unresp.tab_id) {
    const bar = document.createElement('div');
    bar.className = 'perm-bar';
    bar.style.borderLeftColor = 'var(--metro-urgent)';
    const msg = document.createElement('div');
    msg.className = 'perm-msg';
    const s1 = document.createElement('strong');
    s1.textContent = unresp.title || unresp.url || 'Page';
    msg.append('⚠ ', s1, document.createTextNode(' is not responding'));

    const bWait = document.createElement('button');
    bWait.className = 'btn';
    bWait.textContent = 'Wait';
    bWait.onclick = () => send('unresponsive_respond', { tab_id: unresp.tab_id, action: 'wait' });

    const bReload = document.createElement('button');
    bReload.className = 'btn primary';
    bReload.textContent = 'Kill & Reload';
    bReload.onclick = () => send('unresponsive_respond', { tab_id: unresp.tab_id, action: 'reload' });

    const bClose = document.createElement('button');
    bClose.className = 'btn bad';
    bClose.textContent = 'Close Tab';
    bClose.onclick = () => send('unresponsive_respond', { tab_id: unresp.tab_id, action: 'close' });

    bar.append(msg, bWait, bReload, bClose);
    root.appendChild(bar);
    return;
  }

  if (dlg.req_id && s.overlay_mode !== 'jsdialog') {
    const bar = document.createElement('div');
    bar.className = 'perm-bar';
    bar.style.borderLeftColor = 'var(--metro-accent)';
    const msg = document.createElement('div');
    msg.className = 'perm-msg';
    const label = dlg.kind === 'beforeunload'
      ? (dlg.is_reload ? 'Reload site? Unsaved changes may be lost.' : 'Leave site? Unsaved changes may be lost.')
      : (dlg.message || 'Site dialog');
    const s1 = document.createElement('strong');
    s1.textContent = dlg.origin || 'Site';
    msg.append('ℹ ', s1, document.createTextNode(': ' + label));

    if (dlg.kind === 'prompt') {
      const inp = document.createElement('input');
      inp.value = dlg.default_prompt || '';
      inp.style.cssText = 'width:180px;height:26px;padding:0 6px;background:var(--metro-surface-1);border:1px solid var(--metro-border-strong);color:var(--metro-fg);';
      const bOk = document.createElement('button');
      bOk.className = 'btn primary';
      bOk.textContent = 'OK';
      bOk.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id, accept: true, input: inp.value });
      const bCancel = document.createElement('button');
      bCancel.className = 'btn';
      bCancel.textContent = 'Cancel';
      bCancel.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id, accept: false, input: '' });
      inp.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') { e.preventDefault(); bOk.click(); }
        else if (e.key === 'Escape') { e.preventDefault(); bCancel.click(); }
      });
      bar.append(msg, inp, bOk, bCancel);
      root.appendChild(bar);
      setTimeout(() => inp.focus(), 10);
      return;
    }

    if (dlg.kind === 'alert') {
      const bOk = document.createElement('button');
      bOk.className = 'btn primary';
      bOk.textContent = 'OK';
      bOk.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id, accept: true, input: '' });
      bar.append(msg, bOk);
    } else if (dlg.kind === 'beforeunload') {
      const bStay = document.createElement('button');
      bStay.className = 'btn primary';
      bStay.textContent = 'Stay';
      bStay.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id, accept: false, input: '' });
      const bLeave = document.createElement('button');
      bLeave.className = 'btn bad';
      bLeave.textContent = dlg.is_reload ? 'Reload' : 'Leave';
      bLeave.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id, accept: true, input: '' });
      bar.append(msg, bStay, bLeave);
    } else {
      const bCancel = document.createElement('button');
      bCancel.className = 'btn';
      bCancel.textContent = 'Cancel';
      bCancel.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id, accept: false, input: '' });
      const bOk = document.createElement('button');
      bOk.className = 'btn primary';
      bOk.textContent = 'OK';
      bOk.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id, accept: true, input: '' });
      bar.append(msg, bCancel, bOk);
    }
    root.appendChild(bar);
    return;
  }

  if (!ap.req_id) return;
  const bar = document.createElement('div');
  bar.className = 'perm-bar';
  const msg = document.createElement('div');
  msg.className = 'perm-msg';
  const s1 = document.createElement('strong');
  s1.textContent = ap.origin || 'Site';
  const mid = document.createTextNode(' requests ');
  const s2 = document.createElement('strong');
  s2.textContent = ap.label || 'Permission';
  msg.append('⚠ ', s1, mid, s2);

  const bOnce = document.createElement('button');
  bOnce.className = 'btn';
  bOnce.textContent = 'Allow Once';
  bOnce.onclick = () => send('perm_respond', { req_id: ap.req_id, decision: 'once' });

  const bAlways = document.createElement('button');
  bAlways.className = 'btn primary';
  bAlways.textContent = 'Always Allow';
  bAlways.onclick = () => send('perm_respond', { req_id: ap.req_id, decision: 'always' });

  const bDeny = document.createElement('button');
  bDeny.className = 'btn bad';
  bDeny.textContent = 'Deny';
  bDeny.onclick = () => send('perm_respond', { req_id: ap.req_id, decision: 'deny' });

  const bClose = document.createElement('button');
  bClose.className = 'xbtn';
  bClose.textContent = '✕';
  bClose.onclick = () => send('perm_respond', { req_id: ap.req_id, decision: 'dismiss' });

  bar.append(msg, bOnce, bAlways, bDeny, bClose);
  root.appendChild(bar);
};

send('get_state').then((s) => {
  if (s) window.__kajoApply(s);
  send('overlay_ready', { role: 'perm' });
});
</script>
</body>
</html>
)KAJO";


const char* const kAcHtml = R"KAJO(<!doctype html>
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
  }
  body {
    width: 100%;
    height: 100%;
    overflow: hidden;
    background: var(--metro-surface-bg);
  }
  .panel {
    width: 100%;
    height: 100%;
    display: flex;
    flex-direction: column;
    background: var(--metro-surface-bg);
  }
  .hdr {
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding: 8px 12px;
    background: var(--metro-surface-3);
    border-bottom: 1px solid var(--metro-border);
    font-size: var(--metro-heading-size);
    letter-spacing: 0.7px;
    text-transform: uppercase;
  }
  .hdr-title { color: var(--metro-fg-primary); font-weight: 600; }
  .xbtn {
    background: transparent;
    border: 1px solid transparent;
    color: var(--metro-fg-secondary);
    padding: 4px 10px;
    cursor: pointer;
    font-size: var(--metro-badge-size);
  }
  .xbtn:hover { background: var(--metro-urgent); border-color: var(--metro-urgent); color: var(--metro-fg-primary); }
  .list {
    flex: 1 1 auto;
    overflow-y: auto;
    padding: 4px;
  }
  .item {
    display: flex;
    align-items: center;
    justify-content: space-between;
    gap: 8px;
    padding: 8px 10px;
    border-left: 3px solid transparent;
    cursor: pointer;
    border-bottom: 1px solid var(--metro-border-subtle);
  }
  .item:hover, .item.sel {
    background: var(--metro-surface-3);
    border-left-color: var(--metro-accent);
  }
  .item-main { min-width: 0; flex: 1; }
  .item-title {
    color: #ffffff;
    font-size: var(--metro-font-size);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .item-sub {
    color: var(--metro-fg-dim);
    font-size: var(--metro-sub-size);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .badge {
    padding: 2px 6px;
    font-size: var(--metro-badge-size);
    border: 1px solid var(--metro-border-strong);
    background: var(--metro-surface-2);
    color: var(--metro-fg-dim);
    text-transform: uppercase;
    flex-shrink: 0;
  }
  .badge.accent { border-color: var(--metro-accent); color: #ffffff; }
</style>
</head>
<body>
<div id="root" class="panel"></div>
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

const root = document.getElementById('root');

function ensureChrome() {
  let listEl = root.querySelector('#listEl');
  if (listEl) return listEl;
  root.innerHTML = '';
  const hdr = document.createElement('div');
  hdr.className = 'hdr';
  const t = document.createElement('span');
  t.className = 'hdr-title';
  t.textContent = 'OMNIBAR SUGGESTIONS';
  const x = document.createElement('button');
  x.className = 'xbtn';
  x.textContent = 'ESC';
  x.onmousedown = (e) => { e.preventDefault(); send('ac_close'); };
  x.onclick = () => send('ac_close');
  hdr.append(t, x);
  root.appendChild(hdr);
  listEl = document.createElement('div');
  listEl.id = 'listEl';
  listEl.className = 'list';
  root.appendChild(listEl);
  return listEl;
}

window.__kajoApply = (s) => {
  if (!s) return;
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

  const listEl = ensureChrome();
  listEl.innerHTML = '';
  const itemsData = s.autocomplete || [];
  const activeIdx = s.ac_selected_idx ?? -1;
  itemsData.forEach((it, idx) => {
    const row = document.createElement('div');
    row.className = 'item' + (idx === activeIdx ? ' sel' : '');
    const m = document.createElement('div');
    m.className = 'item-main';
    const t = document.createElement('div');
    t.className = 'item-title';
    t.textContent = it.label || it.payload;
    const sub = document.createElement('div');
    sub.className = 'item-sub';
    sub.textContent = it.sublabel || '';
    m.append(t, sub);
    const b = document.createElement('span');
    b.className = 'badge' + (it.kind === 'tab' ? ' accent' : '');
    b.textContent = it.kind;
    row.append(m, b);
    row.onmousedown = (e) => {
      e.preventDefault();
      send('run_suggestion', { action: it.action, payload: it.payload, tab_id: it.tab_id });
    };
    listEl.appendChild(row);
  });
};

document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') {
    e.preventDefault();
    send('ac_close');
  }
});

send('get_state').then((s) => {
  if (s) window.__kajoApply(s);
  send('overlay_ready', { role: 'ac' });
});
</script>
</body>
</html>
)KAJO";


}  // namespace kajo_web
