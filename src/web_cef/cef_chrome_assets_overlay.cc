#include "web_cef/cef_chrome_ui_internal.h"

namespace kajo_web {

const char* const kOverlayHtml = R"KAJO(<!doctype html>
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
  .search-box {
    width: 100%;
    padding: 9px 12px;
    background: var(--metro-surface-1);
    border: none;
    border-bottom: 1px solid var(--metro-border-strong);
    color: var(--metro-fg-primary);
    font-size: var(--metro-font-size);
  }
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
  .act-row {
    display: flex;
    gap: 6px;
    padding: 8px 10px;
    border-top: 1px solid var(--metro-border);
    background: var(--metro-surface-3);
    flex-wrap: wrap;
  }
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
  .find-bar {
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 6px 8px;
    height: 100%;
  }
  .find-input {
    flex: 1;
    padding: 6px 10px;
    background: var(--metro-surface-1);
    border: 1px solid var(--metro-border-strong);
    color: var(--metro-fg-primary);
    font-size: var(--metro-font-size);
  }
  .find-input:focus { border-color: var(--metro-accent); }
  .stat-grid {
    display: grid;
    grid-template-columns: repeat(3, 1fr);
    gap: 6px;
    padding: 10px;
  }
  .stat-card {
    background: var(--metro-surface-2);
    border: 1px solid var(--metro-border);
    padding: 8px;
  }
  .stat-num { font-size: calc(var(--metro-font-size) + 4px); color: #ffffff; font-weight: 600; }
  .stat-lbl { font-size: var(--metro-badge-size); color: var(--metro-fg-dim); margin-top: 2px; }
  .prog {
    height: 4px;
    background: var(--metro-surface-0);
    margin-top: 4px;
    border: 1px solid var(--metro-border);
  }
  .prog > div { height: 100%; background: var(--metro-accent); }
  .form-body {
    padding: 12px;
    display: flex;
    flex-direction: column;
    gap: 9px;
    flex: 1;
  }
  .form-lbl {
    font-size: var(--metro-badge-size);
    color: var(--metro-fg-dim);
    text-transform: uppercase;
    letter-spacing: 0.6px;
    margin-bottom: 3px;
  }
  .form-inp {
    width: 100%;
    padding: 6px 10px;
    background: var(--metro-surface-1);
    border: 1px solid var(--metro-border-strong);
    color: var(--metro-fg-primary);
    font-size: var(--metro-font-size);
  }
  .form-inp:focus { border-color: var(--metro-accent); }
  .btn.bad:hover { background: var(--metro-urgent); border-color: var(--metro-urgent); color: #ffffff; }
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
let curState = null;
let selectedIdx = 0;
let editingProfileId = '';
let confirmDeleteProfileId = '';
let renderedModalKey = '';
let forceOverlayRender = false;

window.__kajoOverlayStep = (delta) => {
  const items = root.querySelectorAll('.item');
  if (!items.length) return;
  selectedIdx = Math.max(0, Math.min(items.length - 1, selectedIdx + delta));
  items.forEach((el, i) => el.classList.toggle('sel', i === selectedIdx));
  items[selectedIdx].scrollIntoView({ block: 'nearest' });
};

window.__kajoOverlayFocus = () => {
  const inp = root.querySelector('input');
  if (inp) { inp.focus(); inp.select(); }
};

function renderHeader(title) {
  const hdr = document.createElement('div');
  hdr.className = 'hdr';
  const t = document.createElement('span');
  t.className = 'hdr-title';
  t.textContent = title;
  const x = document.createElement('button');
  x.className = 'xbtn';
  x.textContent = 'ESC';
  x.onclick = () => send('close_overlay');
  hdr.append(t, x);
  return hdr;
}

window.__kajoApply = (s) => {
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

  const modeChanged = !curState || curState.overlay_mode !== s.overlay_mode;
  const forceNow = forceOverlayRender;
  forceOverlayRender = false;
  curState = s;
  if (modeChanged) {
    selectedIdx = 0;
    editingProfileId = '';
    confirmDeleteProfileId = '';
    renderedModalKey = '';
  }
  const mode = s.overlay_mode || '';

  if (mode === 'find') {
    if (!modeChanged && root.querySelector('#findInput')) {
      const cnt = root.querySelector('#findCount');
      if (cnt) cnt.textContent = s.find_count > 0 ? (s.find_active + '/' + s.find_count) : '0/0';
      const mc = root.querySelector('#findCase');
      if (mc) mc.classList.toggle('primary', !!s.find_match_case);
      return;
    }
    root.innerHTML = '';
    const bar = document.createElement('div');
    bar.className = 'find-bar';
    const inp = document.createElement('input');
    inp.id = 'findInput';
    inp.className = 'find-input';
    inp.placeholder = 'Find in page...';
    inp.value = s.find_query || '';
    const cnt = document.createElement('span');
    cnt.id = 'findCount';
    cnt.className = 'badge';
    cnt.textContent = s.find_count > 0 ? (s.find_active + '/' + s.find_count) : '0/0';
    const prev = document.createElement('button');
    prev.className = 'btn'; prev.textContent = '▲';
    prev.onclick = () => send('find_step', { forward: false });
    const next = document.createElement('button');
    next.className = 'btn'; next.textContent = '▼';
    next.onclick = () => send('find_step', { forward: true });
    const mc = document.createElement('button');
    mc.id = 'findCase';
    mc.className = 'btn' + (s.find_match_case ? ' primary' : '');
    mc.textContent = 'Aa';
    mc.onclick = () => send('find_toggle_case');
    const close = document.createElement('button');
    close.className = 'xbtn'; close.textContent = '✕';
    close.onclick = () => send('close_overlay');

    inp.addEventListener('input', () => send('find_query', { query: inp.value, forward: true }));
    inp.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); send('find_step', { forward: !e.shiftKey }); }
      else if (e.key === 'Escape') { e.preventDefault(); send('close_overlay'); }
    });
    bar.append(inp, cnt, prev, next, mc, close);
    root.appendChild(bar);
    setTimeout(() => { inp.focus(); inp.select(); }, 10);
    return;
  }

  if (mode === 'palette') {
    const itemsData = s.palette_results || [];
    let listEl = root.querySelector('#listEl');
    let searchEl = root.querySelector('#searchEl');
    if (modeChanged || !listEl) {
      root.innerHTML = '';
      root.appendChild(renderHeader('⌘ COMMAND & SHORTCUTS PALETTE (CTRL+K / F1)'));
      searchEl = document.createElement('input');
      searchEl.id = 'searchEl';
      searchEl.className = 'search-box';
      searchEl.placeholder = 'Type command, open tab, bookmark or URL...';
      searchEl.addEventListener('input', () => send('palette_query', { query: searchEl.value }));
      searchEl.addEventListener('keydown', (e) => {
        if (e.key === 'ArrowDown') { e.preventDefault(); window.__kajoOverlayStep(1); }
        else if (e.key === 'ArrowUp') { e.preventDefault(); window.__kajoOverlayStep(-1); }
        else if (e.key === 'Escape') { e.preventDefault(); send('close_overlay'); }
        else if (e.key === 'Enter') {
          e.preventDefault();
          const cur = (curState.palette_results || [])[selectedIdx];
          if (cur) send('run_suggestion', { action: cur.action, payload: cur.payload, tab_id: cur.tab_id });
        }
      });
      root.appendChild(searchEl);
      setTimeout(() => searchEl.focus(), 10);
      listEl = document.createElement('div');
      listEl.id = 'listEl';
      listEl.className = 'list';
      root.appendChild(listEl);
    }

    listEl.innerHTML = '';
    if (selectedIdx >= itemsData.length) selectedIdx = 0;
    itemsData.forEach((it, idx) => {
      const row = document.createElement('div');
      row.className = 'item' + (idx === selectedIdx ? ' sel' : '');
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
    return;
  }

  /* Preserve active user input in form/modal overlays across background state pushes. */
  if (!modeChanged && !forceNow) {
    if (mode === 'bookmark' && root.querySelector('#bmTitle')) return;
    if (mode === 'new_group' && root.querySelector('#grpNameInp')) return;
    if (mode === 'install_app' && root.querySelector('#appNameInp')) {
      const d = s.install_draft || {};
      const existingInp = root.querySelector('#appNameInp');
      if (d.name && !existingInp.dataset.dirty) existingInp.value = d.name;
      const scInp = root.querySelector('#appScopeInp');
      if (d.scope && scInp && !scInp.dataset.dirty) scInp.value = d.scope;
      const thInp = root.querySelector('#appThemeInp');
      const sw = root.querySelector('#appThemeSwatch');
      if (d.theme_color && thInp && !thInp.dataset.dirty) {
        thInp.value = d.theme_color;
        if (sw) sw.style.background = d.theme_color;
      }
      const icInp = root.querySelector('#appIconInp');
      if (d.icon_url && icInp && !icInp.dataset.dirty) icInp.value = d.icon_url;
      return;
    }
    if (mode === 'profiles') {
      const ae = document.activeElement;
      if (ae && (ae.id === 'newProfileInp' || ae.classList.contains('prof-rename-inp'))) {
        return;
      }
    }
    if (mode === 'jsdialog') {
      const dlg = s.active_js_dialog || {};
      const key = 'jsdialog:' + (dlg.req_id || 0);
      if (renderedModalKey === key && root.firstChild) return;
    }
    if (mode === 'auth') {
      const a = s.active_auth_dialog || {};
      const key = 'auth:' + (a.req_id || 0);
      if (renderedModalKey === key && root.querySelector('#authUserInp')) return;
    }
    if (mode === 'certerror') {
      const c = s.active_cert_error || {};
      const key = 'certerror:' + (c.req_id || 0);
      if (renderedModalKey === key && root.firstChild) return;
    }
    if (mode === 'ext_proto') {
      const p = s.active_ext_proto || {};
      const key = 'ext_proto:' + (p.req_id || 0);
      if (renderedModalKey === key && root.firstChild) return;
    }
  }

  root.innerHTML = '';
  const makeMainBox = (titleTxt, subTxt) => {
    const m = document.createElement('div');
    m.className = 'item-main';
    const t = document.createElement('div');
    t.className = 'item-title';
    t.textContent = titleTxt;
    const sub = document.createElement('div');
    sub.className = 'item-sub';
    sub.textContent = subTxt;
    m.append(t, sub);
    return m;
  };
  const makeStatCard = (val, lblTxt) => {
    const c = document.createElement('div');
    c.className = 'stat-card';
    const n = document.createElement('div');
    n.className = 'stat-num';
    n.textContent = String(val);
    const l = document.createElement('div');
    l.className = 'stat-lbl';
    l.textContent = lblTxt;
    c.append(n, l);
    return c;
  };

  if (mode === 'adblock') {
    root.appendChild(renderHeader('🛡 SHIELD & CONTENT BLOCKER'));
    const grid = document.createElement('div');
    grid.className = 'stat-grid';
    grid.append(
      makeStatCard(s.tab_blocked || 0, 'TAB BLOCKED'),
      makeStatCard(s.total_blocked || 0, 'SESSION BLOCKED'),
      makeStatCard(s.adblock_rules || 0, 'ACTIVE RULES')
    );
    root.appendChild(grid);

    const list = document.createElement('div');
    list.className = 'list';
    for (const fl of (s.filter_lists || [])) {
      const row = document.createElement('div');
      row.className = 'item';
      const badge = document.createElement('span');
      badge.className = 'badge' + (fl.rule_count > 0 ? ' accent' : '');
      badge.textContent = fl.rule_count > 0 ? 'LOADED' : (s.filter_update_busy ? 'SYNC...' : 'EMPTY');
      row.append(makeMainBox(fl.name || '', (fl.rule_count || 0) + ' rules'), badge);
      row.onclick = () => send('open_kajo_page', { page: 'kajo://adblock' });
      list.appendChild(row);
    }
    root.appendChild(list);

    const act = document.createElement('div');
    act.className = 'act-row';
    const bPause = document.createElement('button');
    bPause.className = 'btn ' + (s.host_paused ? 'primary' : '');
    bPause.textContent = s.host_paused ? ('Resume on ' + (s.active_host || 'Host')) : ('Pause on ' + (s.active_host || 'Host'));
    bPause.disabled = !s.active_host;
    bPause.onclick = () => send('toggle_host_adblock');

    const bUpdate = document.createElement('button');
    bUpdate.className = 'btn';
    bUpdate.textContent = s.filter_update_busy ? 'Updating...' : 'Update Lists';
    bUpdate.disabled = !!s.filter_update_busy;
    bUpdate.onclick = () => send('update_filter_lists');

    const bDash = document.createElement('button');
    bDash.className = 'btn';
    bDash.textContent = 'Dashboard (kajo://adblock)';
    bDash.onclick = () => send('open_kajo_page', { page: 'kajo://adblock' });
    act.append(bPause, bUpdate, bDash);
    root.appendChild(act);
  } else if (mode === 'media') {
    const streams = s.media_streams || [];
    const isHttp = !!s.active_url &&
        (s.active_url.startsWith('http://') || s.active_url.startsWith('https://'));
    const fmtSize = (b) => {
      if (!b || b <= 0) return '';
      if (b >= 1073741824) return (b / 1073741824).toFixed(2) + ' GB';
      if (b >= 1048576) return (b / 1048576).toFixed(1) + ' MB';
      if (b >= 1024) return (b / 1024).toFixed(0) + ' KB';
      return b + ' B';
    };
    const fmtDur = (sec) => {
      if (!sec || sec <= 0) return '';
      const total = Math.round(sec);
      const h = Math.floor(total / 3600);
      const m = Math.floor((total % 3600) / 60);
      const sc = total % 60;
      return h > 0 ? (h + ':' + String(m).padStart(2, '0') + ':' + String(sc).padStart(2, '0'))
                   : (m + ':' + String(sc).padStart(2, '0'));
    };

    root.appendChild(renderHeader('⬇ VIDEO & MEDIA DOWNLOADER (' + streams.length + ')'));
    const bar = document.createElement('div');
    bar.className = 'act-row';
    if (s.yt_dlp_available && isHttp) {
      const bProbe = document.createElement('button');
      bProbe.className = 'btn';
      bProbe.textContent = s.ytdlp_probing ? '⏳ Probing...' : '🔍 Probe Formats (yt-dlp)';
      bProbe.disabled = !!s.ytdlp_probing;
      bProbe.onclick = () => send('probe_page_ytdlp');
      bar.appendChild(bProbe);

      const bYt = document.createElement('button');
      bYt.className = 'btn primary';
      bYt.textContent = '⬇ Best (yt-dlp)';
      bYt.onclick = () => send('download_page_ytdlp');
      bar.appendChild(bYt);
    } else {
      const note = document.createElement('span');
      note.className = 'item-sub';
      note.style.marginRight = 'auto';
      note.textContent = !s.ffmpeg_available
        ? 'ffmpeg not found in PATH — HLS/DASH remuxing disabled'
        : 'HLS/DASH/MP4 captured natively · Install yt-dlp for YouTube/site extractors';
      bar.appendChild(note);
    }
    if (streams.length > 0) {
      const bClr = document.createElement('button');
      bClr.className = 'btn';
      bClr.textContent = 'Clear';
      bClr.onclick = () => send('clear_tab_media');
      bar.appendChild(bClr);
    }
    root.appendChild(bar);

    if (s.ytdlp_probe_error) {
      const errBox = document.createElement('div');
      errBox.className = 'stat-card';
      errBox.style.cssText = 'margin:0 8px 6px 8px;padding:8px 10px;border-left:3px solid var(--metro-urgent);';
      const et = document.createElement('div');
      et.className = 'item-sub';
      et.style.color = 'var(--metro-urgent-text)';
      et.textContent = 'yt-dlp: ' + s.ytdlp_probe_error;
      errBox.appendChild(et);
      root.appendChild(errBox);
    }

    const list = document.createElement('div');
    list.className = 'list';
    if (!streams.length) {
      const empty = document.createElement('div');
      empty.className = 'stat-card';
      empty.style.cssText = 'margin:8px;padding:14px;';
      const t = document.createElement('div');
      t.className = 'item-title';
      t.textContent = 'No media streams captured on this tab yet';
      const sub = document.createElement('div');
      sub.className = 'item-sub';
      sub.style.marginTop = '4px';
      sub.textContent = s.yt_dlp_available
        ? 'Play a video to capture HLS/DASH/MP4 streams automatically, or click Probe Formats above.'
        : 'Play a video to capture HLS (.m3u8), DASH (.mpd), or progressive MP4/WebM streams.';
      empty.append(t, sub);
      list.appendChild(empty);
    }
    for (const m of streams) {
      const row = document.createElement('div');
      row.className = 'item';
      const metaParts = [];
      if (m.source === 'ytdlp') metaParts.push('yt-dlp');
      else if (m.mime_type) metaParts.push(m.mime_type);
      else if (m.kind) metaParts.push(m.kind);
      if (m.has_audio_track) metaParts.push('+AUDIO' + (m.audio_lang ? ('(' + m.audio_lang + ')') : ''));
      const ds = fmtDur(m.duration_sec);
      if (ds) metaParts.push(ds);
      const ss = fmtSize(m.size_bytes);
      if (ss) metaParts.push(ss);
      if (m.codecs) metaParts.push(m.codecs);
      if (m.has_drm) metaParts.push('DRM PROTECTED');
      if (m.uri && !m.uri.startsWith('ytdlp://')) metaParts.push(m.uri);
      row.appendChild(makeMainBox(m.label || m.uri || '', metaParts.join(' · ')));

      if (m.uri && (m.uri.startsWith('http://') || m.uri.startsWith('https://')) && !m.has_drm) {
        const play = document.createElement('button');
        play.className = 'btn';
        play.textContent = '▶ Player';
        play.title = 'Open stream in kajo-player';
        play.onclick = (e) => { e.stopPropagation(); send('play_in_kajo_player', { uri: m.uri }); };
        row.appendChild(play);
      }

      const isStream = (m.kind === 'HLS' || m.kind === 'DASH');
      const dl = document.createElement('button');
      dl.className = 'btn primary';
      if (m.has_drm) {
        dl.textContent = '🔒 DRM';
        dl.disabled = true;
        dl.title = 'DRM-protected streams cannot be downloaded';
      } else {
        dl.textContent = m.is_audio_only ? '⬇ Audio' : (isStream ? '⬇ Save MP4' : '⬇ Save');
        if (isStream && !s.ffmpeg_available && m.source !== 'ytdlp') {
          dl.disabled = true;
          dl.title = 'ffmpeg not found in PATH';
        }
        dl.onclick = (e) => {
          e.stopPropagation();
          send('download_media_uri', {
            uri: m.uri,
            ytdlp_format_id: m.ytdlp_format_id || '',
            audio_only: !!m.is_audio_only
          });
        };
      }
      row.appendChild(dl);
      list.appendChild(row);
    }
    root.appendChild(list);
  } else if (mode === 'downloads') {
    const fmtBytes = (b) => {
      if (!b || b <= 0) return '0 B';
      if (b >= 1073741824) return (b / 1073741824).toFixed(2) + ' GB';
      if (b >= 1048576) return (b / 1048576).toFixed(1) + ' MB';
      if (b >= 1024) return (b / 1024).toFixed(1) + ' KB';
      return b + ' B';
    };
    const dls = s.downloads || [];
    root.appendChild(renderHeader('↓ DOWNLOADS (' + dls.length + ')'));
    const list = document.createElement('div');
    list.className = 'list';
    if (!dls.length) {
      const empty = document.createElement('div');
      empty.className = 'stat-card';
      empty.style.cssText = 'margin:8px;padding:14px;';
      const t = document.createElement('div');
      t.className = 'item-title';
      t.textContent = 'No downloads yet';
      const sub = document.createElement('div');
      sub.className = 'item-sub';
      sub.style.marginTop = '4px';
      sub.textContent = 'Save folder: ' + (s.download_dir || '~/Downloads');
      empty.append(t, sub);
      list.appendChild(empty);
    }
    for (const d of dls) {
      const row = document.createElement('div');
      row.className = 'item';
      row.style.cursor = 'default';
      let st = 'ACTIVE';
      if (d.complete) st = 'DONE';
      else if (d.canceled) st = d.error ? ('FAILED · ' + d.error) : 'CANCELED';
      else if (d.paused) st = 'PAUSED';
      else if (d.percent >= 0) st = d.percent + '%';
      const sz = fmtBytes(d.received) + (d.total > 0 ? (' / ' + fmtBytes(d.total)) : '');
      const spd = (d.in_progress && !d.paused && d.speed > 0) ? (' · ' + fmtBytes(d.speed) + '/s') : '';
      const mainBox = makeMainBox(d.filename || d.url || 'download', st + ' · ' + sz + spd);
      const prog = document.createElement('div');
      prog.className = 'prog';
      const bar = document.createElement('div');
      const w = d.complete ? 100 : Math.max(0, Math.min(100, d.percent || 0));
      bar.style.width = w + '%';
      if (d.complete) bar.style.background = 'var(--metro-success)';
      else if (d.canceled) bar.style.background = 'var(--metro-urgent)';
      else if (d.paused) bar.style.background = 'var(--metro-warning)';
      prog.appendChild(bar);
      mainBox.appendChild(prog);
      row.appendChild(mainBox);

      if (d.in_progress) {
        if (d.paused) {
          const r = document.createElement('button');
          r.className = 'btn primary'; r.textContent = '▶'; r.title = 'Resume';
          r.onclick = () => send('resume_download', { id: d.id });
          row.appendChild(r);
        } else {
          const p = document.createElement('button');
          p.className = 'btn'; p.textContent = '⏸'; p.title = 'Pause';
          p.onclick = () => send('pause_download', { id: d.id });
          row.appendChild(p);
        }
        const c = document.createElement('button');
        c.className = 'btn bad'; c.textContent = '✕'; c.title = 'Cancel';
        c.onclick = () => send('cancel_download', { id: d.id });
        row.appendChild(c);
      } else if (d.complete) {
        const o = document.createElement('button');
        o.className = 'btn primary'; o.textContent = 'Open'; o.title = 'Open file';
        o.onclick = () => send('open_download_file', { path: d.full_path });
        const f = document.createElement('button');
        f.className = 'btn'; f.textContent = '📁'; f.title = 'Show in kajo-files';
        f.onclick = () => send('open_download_folder', { path: d.full_path });
        const rm = document.createElement('button');
        rm.className = 'btn bad'; rm.textContent = '✕'; rm.title = 'Remove from list';
        rm.onclick = () => send('remove_download', { id: d.id, db_id: d.db_id || 0 });
        row.append(o, f, rm);
      } else {
        if (d.url) {
          const rt = document.createElement('button');
          rt.className = 'btn primary'; rt.textContent = '↻'; rt.title = 'Retry download';
          rt.onclick = () => send('retry_download', { url: d.url });
          row.appendChild(rt);
        }
        const rm = document.createElement('button');
        rm.className = 'btn bad'; rm.textContent = '✕'; rm.title = 'Remove from list';
        rm.onclick = () => send('remove_download', { id: d.id, db_id: d.db_id || 0 });
        row.appendChild(rm);
      }
      list.appendChild(row);
    }
    root.appendChild(list);
    const act = document.createElement('div');
    act.className = 'act-row';
    const bAll = document.createElement('button');
    bAll.className = 'btn primary';
    bAll.textContent = 'kajo://downloads';
    bAll.onclick = () => send('open_kajo_page', { page: 'kajo://downloads' });
    const bDir = document.createElement('button');
    bDir.className = 'btn';
    bDir.textContent = '📁 Folder';
    bDir.onclick = () => send('open_download_folder', { path: '' });
    const bClr = document.createElement('button');
    bClr.className = 'btn';
    bClr.textContent = 'Clear Done';
    bClr.disabled = !dls.some(d => d.complete || d.canceled);
    bClr.onclick = () => send('clear_finished_downloads');
    const bSet = document.createElement('button');
    bSet.className = 'btn';
    bSet.textContent = '⚙';
    bSet.title = 'Download Settings';
    bSet.onclick = () => send('open_settings');
    act.append(bAll, bDir, bClr, bSet);
    root.appendChild(act);
  } else if (mode === 'bookmark') {
    const bm = s.active_bookmark || {};
    root.appendChild(renderHeader('★ BOOKMARK PAGE'));
    const body = document.createElement('div');
    body.className = 'form-body';

    const tLbl = document.createElement('div');
    tLbl.className = 'form-lbl';
    tLbl.textContent = 'Title';
    const tInp = document.createElement('input');
    tInp.id = 'bmTitle';
    tInp.className = 'form-inp';
    tInp.value = bm.title || s.active_title || s.active_url || '';

    const fLbl = document.createElement('div');
    fLbl.className = 'form-lbl';
    fLbl.textContent = 'Folder';
    const fInp = document.createElement('input');
    fInp.id = 'bmFolder';
    fInp.className = 'form-inp';
    fInp.setAttribute('list', 'bmFoldersList');
    fInp.placeholder = 'Optional folder (e.g. Work, Reading)';
    fInp.value = bm.folder || '';
    const dl = document.createElement('datalist');
    dl.id = 'bmFoldersList';
    for (const fl of (s.bookmark_folders || [])) {
      const opt = document.createElement('option');
      opt.value = fl;
      dl.appendChild(opt);
    }

    const save = () => send('save_bookmark', {
      uuid: bm.uuid || '',
      title: tInp.value.trim() || s.active_url || '',
      folder: fInp.value.trim()
    });
    for (const inp of [tInp, fInp]) {
      inp.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') { e.preventDefault(); save(); }
        else if (e.key === 'Escape') { e.preventDefault(); send('close_overlay'); }
      });
    }

    body.append(tLbl, tInp, fLbl, fInp, dl);
    root.appendChild(body);

    const act = document.createElement('div');
    act.className = 'act-row';
    const bSave = document.createElement('button');
    bSave.className = 'btn primary';
    bSave.textContent = 'Save Bookmark';
    bSave.onclick = save;
    const bDel = document.createElement('button');
    bDel.className = 'btn bad';
    bDel.textContent = 'Remove';
    bDel.disabled = !bm.uuid;
    bDel.onclick = () => send('delete_bookmark', { uuid: bm.uuid || '' });
    act.append(bSave, bDel);
    root.appendChild(act);
    setTimeout(() => { tInp.focus(); tInp.select(); }, 10);
  } else if (mode === 'new_group') {
    root.appendChild(renderHeader('▤ ASSIGN TAB GROUP'));
    const body = document.createElement('div');
    body.className = 'form-body';
    const gLbl = document.createElement('div');
    gLbl.className = 'form-lbl';
    gLbl.textContent = 'Group Name';
    const gInp = document.createElement('input');
    gInp.id = 'grpNameInp';
    gInp.className = 'form-inp';
    gInp.placeholder = 'e.g. WORK, RESEARCH, MEDIA';
    const applyGrp = (val) => send('set_tab_group', { tab_id: 0, group: val });
    gInp.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); if (gInp.value.trim()) applyGrp(gInp.value.trim()); }
      else if (e.key === 'Escape') { e.preventDefault(); send('close_overlay'); }
    });
    body.append(gLbl, gInp);
    root.appendChild(body);
    const act = document.createElement('div');
    act.className = 'act-row';
    const bSet = document.createElement('button');
    bSet.className = 'btn primary';
    bSet.textContent = 'Assign Group';
    bSet.onclick = () => { if (gInp.value.trim()) applyGrp(gInp.value.trim()); };
    const bClear = document.createElement('button');
    bClear.className = 'btn';
    bClear.textContent = 'Ungroup';
    bClear.onclick = () => applyGrp('');
    act.append(bSet, bClear);
    root.appendChild(act);
    setTimeout(() => { gInp.focus(); gInp.select(); }, 10);
  } else if (mode === 'install_app') {
    const d = s.install_draft || {};
    root.appendChild(renderHeader(d.already_installed ? '⊞ MANAGE WEB APP' : '⊞ INSTALL WEB APP'));
    const body = document.createElement('div');
    body.className = 'form-body';
    const mkField = (id, label, val, ph) => {
      const lbl = document.createElement('div');
      lbl.className = 'form-lbl';
      lbl.textContent = label;
      const inp = document.createElement('input');
      inp.id = id;
      inp.className = 'form-inp';
      inp.value = val || '';
      inp.placeholder = ph || '';
      inp.addEventListener('input', () => { inp.dataset.dirty = '1'; });
      body.append(lbl, inp);
      return inp;
    };
    const nameInp = mkField('appNameInp', 'Application Name', d.name || s.active_title || s.active_host, 'e.g. Apple Music');
    const urlInp = mkField('appUrlInp', 'Start URL', d.start_url || s.active_url, 'https://...');
    const scopeInp = mkField('appScopeInp', 'App Scope Prefix', d.scope || '', 'https://example.com/');

    const thLbl = document.createElement('div');
    thLbl.className = 'form-lbl';
    thLbl.textContent = 'Window Accent Color (#rrggbb)';
    const thRow = document.createElement('div');
    thRow.style.cssText = 'display:flex;gap:6px;align-items:center;';
    const sw = document.createElement('span');
    sw.id = 'appThemeSwatch';
    sw.style.cssText = 'width:26px;height:26px;border:1px solid var(--metro-border-strong);display:inline-block;flex-shrink:0;';
    sw.style.background = d.theme_color || '#0078d4';
    const thInp = document.createElement('input');
    thInp.id = 'appThemeInp';
    thInp.className = 'form-inp';
    thInp.style.flex = '1';
    thInp.value = d.theme_color || '#0078d4';
    thInp.placeholder = '#0078d4';
    thInp.addEventListener('input', () => {
      thInp.dataset.dirty = '1';
      if (/^#[0-9a-fA-F]{6}$/.test(thInp.value.trim())) sw.style.background = thInp.value.trim();
    });
    thRow.append(sw, thInp);
    body.append(thLbl, thRow);

    const iconInp = mkField('appIconInp', 'Icon URL (optional — monogram generated if empty)', d.icon_url || '', 'https://.../icon.png');
    root.appendChild(body);

    const submit = () => send('install_webapp', {
      name: nameInp.value.trim() || s.active_host || 'Web App',
      start_url: urlInp.value.trim() || s.active_url || '',
      scope: scopeInp.value.trim(),
      theme_color: thInp.value.trim() || '#0078d4',
      icon_url: iconInp.value.trim()
    });
    for (const inp of [nameInp, urlInp, scopeInp, thInp, iconInp]) {
      inp.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') { e.preventDefault(); submit(); }
        else if (e.key === 'Escape') { e.preventDefault(); send('close_overlay'); }
      });
    }

    const act = document.createElement('div');
    act.className = 'act-row';
    const bSave = document.createElement('button');
    bSave.className = 'btn primary';
    bSave.textContent = d.already_installed ? 'Update & Launch' : 'Install App';
    bSave.onclick = submit;
    act.appendChild(bSave);
    if (d.already_installed && d.existing_id) {
      const bLaunch = document.createElement('button');
      bLaunch.className = 'btn';
      bLaunch.textContent = 'Launch';
      bLaunch.onclick = () => send('launch_webapp', { id: d.existing_id });
      const bDel = document.createElement('button');
      bDel.className = 'btn bad';
      bDel.textContent = 'Uninstall';
      bDel.onclick = () => send('uninstall_webapp', { id: d.existing_id });
      act.append(bLaunch, bDel);
    }
    const bCancel = document.createElement('button');
    bCancel.className = 'btn';
    bCancel.textContent = 'Cancel';
    bCancel.onclick = () => send('close_overlay');
    act.appendChild(bCancel);
    root.appendChild(act);
    setTimeout(() => { nameInp.focus(); nameInp.select(); }, 10);
  } else if (mode === 'profiles') {
    root.appendChild(renderHeader('● PROFILES & PRIVATE MODE'));
    const list = document.createElement('div');
    list.className = 'list';
    for (const p of (s.profiles || [])) {
      const row = document.createElement('div');
      row.className = 'item' + (p.active ? ' sel' : '');
      if (editingProfileId === p.id) {
        const rinp = document.createElement('input');
        rinp.className = 'form-inp prof-rename-inp';
        rinp.style.cssText = 'flex:1;padding:3px 6px;';
        rinp.value = p.name || '';
        const commitRename = () => {
          const v = rinp.value.trim();
          editingProfileId = '';
          forceOverlayRender = true;
          if (v) send('rename_profile', { id: p.id, name: v });
          else window.__kajoApply(curState);
        };
        rinp.addEventListener('keydown', (e) => {
          e.stopPropagation();
          if (e.key === 'Enter') { e.preventDefault(); commitRename(); }
          else if (e.key === 'Escape') {
            e.preventDefault();
            editingProfileId = '';
            forceOverlayRender = true;
            window.__kajoApply(curState);
          }
        });
        const bOk = document.createElement('button');
        bOk.className = 'btn primary';
        bOk.textContent = '✓';
        bOk.onclick = (e) => { e.stopPropagation(); commitRename(); };
        const bCancel = document.createElement('button');
        bCancel.className = 'btn';
        bCancel.textContent = '✕';
        bCancel.onclick = (e) => {
          e.stopPropagation();
          editingProfileId = '';
          forceOverlayRender = true;
          window.__kajoApply(curState);
        };
        row.append(rinp, bOk, bCancel);
        setTimeout(() => { rinp.focus(); rinp.select(); }, 10);
      } else {
        const badge = document.createElement('span');
        badge.className = 'badge' + (p.active ? ' accent' : '');
        badge.textContent = p.active ? 'CURRENT' : 'LAUNCH';
        row.append(makeMainBox((p.icon || '') + ' ' + (p.name || ''), 'Profile ID: ' + (p.id || '')), badge);
        const bEdit = document.createElement('button');
        bEdit.className = 'btn';
        bEdit.textContent = '✎';
        bEdit.title = 'Rename Profile';
        bEdit.onclick = (e) => {
          e.stopPropagation();
          confirmDeleteProfileId = '';
          editingProfileId = p.id;
          forceOverlayRender = true;
          window.__kajoApply(curState);
        };
        row.appendChild(bEdit);
        if (p.id !== 'default' && !p.active) {
          const bDel = document.createElement('button');
          bDel.className = 'btn bad';
          bDel.textContent = (confirmDeleteProfileId === p.id) ? 'DEL?' : '🗑';
          bDel.title = 'Delete Profile';
          bDel.onclick = (e) => {
            e.stopPropagation();
            if (confirmDeleteProfileId === p.id) {
              confirmDeleteProfileId = '';
              forceOverlayRender = true;
              send('delete_profile', { id: p.id });
            } else {
              confirmDeleteProfileId = p.id;
              forceOverlayRender = true;
              window.__kajoApply(curState);
            }
          };
          row.appendChild(bDel);
        }
        row.onclick = () => { if (!p.active) send('launch_profile', { id: p.id, private_mode: false }); };
      }
      list.appendChild(row);
    }
    root.appendChild(list);
    const act = document.createElement('div');
    act.className = 'act-row';
    const bPriv = document.createElement('button');
    bPriv.className = 'btn primary';
    bPriv.textContent = '🕶 Open Private Window';
    bPriv.onclick = () => send('launch_profile', { id: s.profile_id || 'default', private_mode: true });
    const inp = document.createElement('input');
    inp.id = 'newProfileInp';
    inp.placeholder = 'New profile name...';
    inp.style.cssText = 'flex:1;padding:4px 8px;background:var(--metro-surface-1);border:1px solid var(--metro-border-strong);';
    const bAdd = document.createElement('button');
    bAdd.className = 'btn';
    bAdd.textContent = '+ Create';
    const doCreate = () => {
      if (inp.value.trim()) send('create_profile', { name: inp.value.trim() });
    };
    bAdd.onclick = doCreate;
    inp.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); doCreate(); }
    });
    act.append(bPriv, inp, bAdd);
    root.appendChild(act);
  } else if (mode === 'jsdialog') {
    const dlg = s.active_js_dialog || {};
    renderedModalKey = 'jsdialog:' + (dlg.req_id || 0);
    const kind = dlg.kind || 'alert';
    const titleText = kind === 'beforeunload'
      ? (dlg.is_reload ? '⚠ RELOAD SITE?' : '⚠ LEAVE SITE?')
      : (kind === 'prompt' ? '✎ SITE PROMPT' : (kind === 'confirm' ? '? SITE CONFIRMATION' : 'ℹ SITE MESSAGE'));
    root.appendChild(renderHeader(titleText));
    const form = document.createElement('div');
    form.className = 'form';
    form.style.cssText = 'flex:1;overflow:auto;display:flex;flex-direction:column;gap:8px;';
    if (dlg.origin) {
      const orig = document.createElement('div');
      orig.className = 'form-lbl';
      orig.textContent = dlg.origin;
      form.appendChild(orig);
    }
    const msgEl = document.createElement('div');
    msgEl.style.cssText = 'white-space:pre-wrap;word-break:break-word;color:var(--metro-fg);font-size:var(--metro-font-size);line-height:1.45;user-select:text;';
    if (kind === 'beforeunload') {
      msgEl.textContent = dlg.message || 'Changes you made may not be saved.';
    } else {
      msgEl.textContent = dlg.message || '';
    }
    form.appendChild(msgEl);

    let pInp = null;
    if (kind === 'prompt') {
      pInp = document.createElement('input');
      pInp.className = 'form-inp';
      pInp.value = dlg.default_prompt || '';
      pInp.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') {
          e.preventDefault();
          send('jsdialog_respond', { req_id: dlg.req_id || 0, accept: true, input: pInp.value });
        } else if (e.key === 'Escape') {
          e.preventDefault();
          send('jsdialog_respond', { req_id: dlg.req_id || 0, accept: false, input: '' });
        }
      });
      form.appendChild(pInp);
    }
    root.appendChild(form);

    const act = document.createElement('div');
    act.className = 'act-row';
    act.style.justifyContent = 'flex-end';
    if (kind === 'alert') {
      const bOk = document.createElement('button');
      bOk.className = 'btn primary';
      bOk.textContent = 'OK';
      bOk.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id || 0, accept: true, input: '' });
      act.appendChild(bOk);
      setTimeout(() => bOk.focus(), 10);
    } else if (kind === 'beforeunload') {
      const bStay = document.createElement('button');
      bStay.className = 'btn primary';
      bStay.textContent = 'Stay';
      bStay.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id || 0, accept: false, input: '' });
      const bLeave = document.createElement('button');
      bLeave.className = 'btn bad';
      bLeave.textContent = dlg.is_reload ? 'Reload' : 'Leave';
      bLeave.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id || 0, accept: true, input: '' });
      act.append(bStay, bLeave);
      setTimeout(() => bStay.focus(), 10);
    } else {
      const bCancel = document.createElement('button');
      bCancel.className = 'btn';
      bCancel.textContent = 'Cancel';
      bCancel.onclick = () => send('jsdialog_respond', { req_id: dlg.req_id || 0, accept: false, input: '' });
      const bOk = document.createElement('button');
      bOk.className = 'btn primary';
      bOk.textContent = 'OK';
      bOk.onclick = () => send('jsdialog_respond', {
        req_id: dlg.req_id || 0,
        accept: true,
        input: pInp ? pInp.value : ''
      });
      act.append(bCancel, bOk);
      setTimeout(() => { if (pInp) { pInp.focus(); pInp.select(); } else bOk.focus(); }, 10);
    }
    root.appendChild(act);
  } else if (mode === 'auth') {
    const a = s.active_auth_dialog || {};
    renderedModalKey = 'auth:' + (a.req_id || 0);
    const title = a.is_proxy ? '🔒 PROXY AUTHENTICATION' : '🔒 SIGN IN REQUIRED';
    root.appendChild(renderHeader(title));
    const form = document.createElement('div');
    form.className = 'form';
    form.style.cssText = 'flex:1;overflow:auto;display:flex;flex-direction:column;gap:8px;';
    const hostTxt = document.createElement('div');
    hostTxt.className = 'form-lbl';
    hostTxt.textContent = (a.host || '') + (a.port > 0 ? (':' + a.port) : '') +
      (a.scheme ? (' · ' + a.scheme.toUpperCase()) : '');
    form.appendChild(hostTxt);
    if (a.realm) {
      const rl = document.createElement('div');
      rl.className = 'item-sub';
      rl.style.whiteSpace = 'normal';
      rl.textContent = 'Realm: ' + a.realm;
      form.appendChild(rl);
    }
    const uLbl = document.createElement('div');
    uLbl.className = 'form-lbl'; uLbl.textContent = 'Username';
    const uInp = document.createElement('input');
    uInp.id = 'authUserInp';
    uInp.className = 'form-inp'; uInp.autocomplete = 'username';
    const pLbl = document.createElement('div');
    pLbl.className = 'form-lbl'; pLbl.textContent = 'Password';
    const pInp = document.createElement('input');
    pInp.className = 'form-inp'; pInp.type = 'password'; pInp.autocomplete = 'current-password';
    const doSubmit = () => {
      const u = uInp.value;
      const p = pInp.value;
      pInp.value = '';
      send('auth_respond', { req_id: a.req_id || 0, accept: true, username: u, password: p });
    };
    const doCancel = () => {
      pInp.value = '';
      send('auth_respond', { req_id: a.req_id || 0, accept: false, username: '', password: '' });
    };
    [uInp, pInp].forEach((el) => el.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') { e.preventDefault(); doSubmit(); }
      else if (e.key === 'Escape') { e.preventDefault(); doCancel(); }
    }));
    form.append(uLbl, uInp, pLbl, pInp);
    root.appendChild(form);
    const act = document.createElement('div');
    act.className = 'act-row';
    act.style.justifyContent = 'flex-end';
    const bCancel = document.createElement('button');
    bCancel.className = 'btn'; bCancel.textContent = 'Cancel'; bCancel.onclick = doCancel;
    const bOk = document.createElement('button');
    bOk.className = 'btn primary'; bOk.textContent = 'Sign In'; bOk.onclick = doSubmit;
    act.append(bCancel, bOk);
    root.appendChild(act);
    setTimeout(() => uInp.focus(), 10);
  } else if (mode === 'certerror') {
    const c = s.active_cert_error || {};
    renderedModalKey = 'certerror:' + (c.req_id || 0);
    root.appendChild(renderHeader('⚠ CERTIFICATE WARNING'));
    const form = document.createElement('div');
    form.className = 'form';
    form.style.cssText = 'flex:1;overflow:auto;display:flex;flex-direction:column;gap:8px;border-left:4px solid var(--metro-urgent);';
    const hEl = document.createElement('div');
    hEl.className = 'item-title';
    hEl.textContent = 'Connection to ' + (c.host || 'site') + ' is not private';
    const errEl = document.createElement('div');
    errEl.style.cssText = 'color:var(--metro-urgent-text);font-size:var(--metro-sub-size);word-break:break-word;';
    errEl.textContent = c.error_label || ('SSL error ' + (c.error_code || ''));
    const urlEl = document.createElement('div');
    urlEl.className = 'item-sub';
    urlEl.style.cssText = 'white-space:normal;word-break:break-all;';
    urlEl.textContent = c.url || '';
    form.append(hEl, errEl, urlEl);
    root.appendChild(form);
    const act = document.createElement('div');
    act.className = 'act-row';
    act.style.justifyContent = 'flex-end';
    const bProc = document.createElement('button');
    bProc.className = 'btn bad';
    bProc.textContent = 'Proceed Unsafe (Session)';
    bProc.onclick = () => send('certerror_respond', { req_id: c.req_id || 0, proceed: true });
    const bBack = document.createElement('button');
    bBack.className = 'btn primary';
    bBack.textContent = 'Go Back (Safe)';
    bBack.onclick = () => send('certerror_respond', { req_id: c.req_id || 0, proceed: false });
    act.append(bProc, bBack);
    root.appendChild(act);
    setTimeout(() => bBack.focus(), 10);
  } else if (mode === 'ext_proto') {
    const p = s.active_ext_proto || {};
    renderedModalKey = 'ext_proto:' + (p.req_id || 0);
    root.appendChild(renderHeader('↗ OPEN EXTERNAL APPLICATION'));
    const form = document.createElement('div');
    form.className = 'form';
    form.style.cssText = 'flex:1;overflow:auto;display:flex;flex-direction:column;gap:8px;';
    const msg = document.createElement('div');
    msg.className = 'item-title';
    msg.textContent = 'Open link with external "' + (p.scheme || '') + ':" handler?';
    const urlEl = document.createElement('div');
    urlEl.className = 'item-sub';
    urlEl.style.cssText = 'white-space:normal;word-break:break-all;user-select:text;';
    urlEl.textContent = p.url || '';
    form.append(msg, urlEl);
    root.appendChild(form);
    const act = document.createElement('div');
    act.className = 'act-row';
    act.style.justifyContent = 'flex-end';
    const bCancel = document.createElement('button');
    bCancel.className = 'btn'; bCancel.textContent = 'Cancel';
    bCancel.onclick = () => send('ext_proto_respond', { req_id: p.req_id || 0, allow: false });
    const bOpen = document.createElement('button');
    bOpen.className = 'btn primary'; bOpen.textContent = 'Open Application';
    bOpen.onclick = () => send('ext_proto_respond', { req_id: p.req_id || 0, allow: true });
    act.append(bCancel, bOpen);
    root.appendChild(act);
    setTimeout(() => bOpen.focus(), 10);
  }
};

document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') {
    e.preventDefault();
    if (curState && curState.overlay_mode === 'jsdialog') {
      const dlg = curState.active_js_dialog || {};
      send('jsdialog_respond', { req_id: dlg.req_id || 0, accept: dlg.kind === 'alert', input: '' });
    } else if (curState && curState.overlay_mode === 'auth') {
      const a = curState.active_auth_dialog || {};
      send('auth_respond', { req_id: a.req_id || 0, accept: false, username: '', password: '' });
    } else if (curState && curState.overlay_mode === 'certerror') {
      const c = curState.active_cert_error || {};
      send('certerror_respond', { req_id: c.req_id || 0, proceed: false });
    } else if (curState && curState.overlay_mode === 'ext_proto') {
      const p = curState.active_ext_proto || {};
      send('ext_proto_respond', { req_id: p.req_id || 0, allow: false });
    } else {
      send('close_overlay');
    }
  }
});

send('get_state').then((s) => {
  if (s) window.__kajoApply(s);
  send('overlay_ready', { role: 'overlay' });
});
</script>
</body>
</html>
)KAJO";


}  // namespace kajo_web
