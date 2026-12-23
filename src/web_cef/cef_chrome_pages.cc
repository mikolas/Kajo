#include "web_cef/cef_chrome_ui.h"
#include "web_cef/cef_chrome_ui_internal.h"
#include "web_cef/cef_prefs_helper.h"
#include "web_cef/cef_site_util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>

namespace kajo_web {

static std::string UrlEncodeQuery(const std::string& v) {
  std::string out;
  out.reserve(v.size() + 8);
  for (unsigned char c : v) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      char hex[4];
      snprintf(hex, sizeof(hex), "%%%02X", c);
      out += hex;
    }
  }
  return out;
}

static std::string FormatBytes(int64_t bytes) {
  if (bytes <= 0) return "0 B";
  char buf[64];
  if (bytes >= 1024LL * 1024 * 1024) {
    snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
  } else if (bytes >= 1024LL * 1024) {
    snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024LL) {
    snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    snprintf(buf, sizeof(buf), "%lld B", static_cast<long long>(bytes));
  }
  return buf;
}

static std::string BuildKajoShellPage(const ChromeStateSnapshot& s,
                                      const std::string& active_nav,
                                      const std::string& title,
                                      const std::string& body_html) {
  std::string accent = s.private_mode ? "#b4009e" :
                       (!s.profile_accent.empty() ? s.profile_accent : s.accent_color);
  accent = SanitizeHexColor(accent, "#0078d4");
  const std::string font = s.ui_font_family.empty() ? "Fira Code" : s.ui_font_family;
  std::ostringstream h;
  h << "<!doctype html><html><head><meta charset='utf-8'><title>" << HtmlEscape(title)
    << "</title><style>"
    << ":root{--accent:" << accent << ";--bg0:#101010;--bg1:#141414;--bg2:#181818;--bg3:#1a1a1a;--hover:#222222;--b:#2b2b2b;--b-strong:#333333;--fg:#ffffff;--dim:#888888;--ok:#10893e;--warn:#ff8c00;--err:#e81123;"
    << "--font:\"" << JsonEscape(font) << "\",\"Fira Code\",monospace;"
    << "--fs:" << s.ui_font_size_px << "px;"
    << "--fs-head:" << s.heading_size_px << "px;"
    << "--fs-sub:" << s.sub_size_px << "px;"
    << "--fs-badge:" << s.badge_size_px << "px;}"
    << "*{box-sizing:border-box;border-radius:0;}"
    << "html,body{margin:0;padding:0;background:var(--bg1);color:var(--fg);font-family:var(--font);font-size:var(--fs);}"
    << ".nav{display:flex;gap:4px;padding:10px 24px;background:var(--bg2);border-bottom:1px solid var(--b);align-items:center;flex-wrap:wrap;}"
    << ".brand{color:var(--accent);font-weight:700;letter-spacing:1.2px;margin-right:16px;font-size:var(--fs-head);}"
    << ".nav a{color:var(--dim);text-decoration:none;padding:5px 10px;border:1px solid transparent;font-size:var(--fs-sub);}"
    << ".nav a:hover{color:var(--fg);background:var(--hover);border-color:var(--b);}"
    << ".nav a.act{color:var(--fg);border-color:var(--accent);background:var(--bg3);}"
    << ".wrap{max-width:1040px;margin:0 auto;padding:24px;}"
    << "h1{margin:0 0 16px 0;font-size:calc(var(--fs-head) + 5px);letter-spacing:0.8px;text-transform:uppercase;border-left:4px solid var(--accent);padding-left:10px;}"
    << "h2{margin:20px 0 10px 0;font-size:var(--fs-head);color:var(--dim);letter-spacing:0.8px;text-transform:uppercase;}"
    << ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(220px,1fr));gap:10px;}"
    << ".card{background:var(--bg2);border:1px solid var(--b);padding:12px;display:block;color:inherit;text-decoration:none;}"
    << ".card:hover{border-color:var(--accent);background:var(--hover);}"
    << ".k{font-size:calc(var(--fs) + 6px);font-weight:700;color:#fff;}"
    << ".lbl{font-size:var(--fs-badge);color:var(--dim);margin-top:4px;text-transform:uppercase;}"
    << "table{width:100%;border-collapse:collapse;background:var(--bg2);border:1px solid var(--b);}"
    << "th,td{padding:8px 10px;border-bottom:1px solid var(--b);text-align:left;vertical-align:middle;}"
    << "th{background:var(--bg0);color:var(--dim);font-size:var(--fs-badge);text-transform:uppercase;}"
    << ".btn{display:inline-block;padding:6px 12px;background:var(--bg3);border:1px solid var(--b-strong);color:var(--fg);text-decoration:none;cursor:pointer;font-family:inherit;font-size:var(--fs-sub);}"
    << ".btn:hover{background:var(--hover);border-color:var(--accent);}"
    << ".btn.pri{background:var(--accent);border-color:var(--accent);}"
    << ".btn.bad:hover{background:var(--err);border-color:var(--err);}"
    << "input[type=text]{padding:7px 10px;background:#121212;border:1px solid var(--b-strong);color:var(--fg);font-family:inherit;font-size:var(--fs);}"
    << "input[type=text]:focus{border-color:var(--accent);outline:none;}"
    << "</style></head><body>"
    << "<div class='nav'><span class='brand'>❖ KAJO // WEB</span>"
    << "<a href='kajo://newtab' class='" << (active_nav == "newtab" ? "act" : "") << "'>NEWTAB</a>"
    << "<a href='kajo://bookmarks' class='" << (active_nav == "bookmarks" ? "act" : "") << "'>BOOKMARKS</a>"
    << "<a href='kajo://history' class='" << (active_nav == "history" ? "act" : "") << "'>HISTORY</a>"
    << "<a href='kajo://adblock' class='" << (active_nav == "adblock" ? "act" : "") << "'>ADBLOCK</a>"
    << "<a href='kajo://permissions' class='" << (active_nav == "permissions" ? "act" : "") << "'>PERMISSIONS</a>"
    << "<a href='kajo://apps' class='" << (active_nav == "apps" ? "act" : "") << "'>APPS</a>"
    << "<a href='kajo://downloads' class='" << (active_nav == "downloads" ? "act" : "") << "'>DOWNLOADS</a>"
    << "<a href='kajo://gpu' class='" << (active_nav == "gpu" ? "act" : "") << "'>GPU &amp; VA-API</a>"
    << "<a href='kajo://about' class='" << (active_nav == "about" ? "act" : "") << "'>ABOUT</a>"
    << "</div><div class='wrap'>" << body_html << "</div></body></html>";
  return h.str();
}

bool ChromeStateStore::RenderKajoPage(const std::string& url,
                                      std::string* out_body,
                                      std::string* out_mime) const {
  const auto sp = SnapshotPtr();
  static const ChromeStateSnapshot kEmpty;
  static const std::vector<ChromeBookmarkView> kEmptyBookmarks;
  static const std::vector<ChromeHistoryView> kEmptyHistory;
  static const std::vector<ChromeDownloadView> kEmptyDownloads;
  static const std::vector<ChromeSavedPermissionView> kEmptySavedPerms;
  static const std::vector<ChromeWebAppView> kEmptyWebApps;
  const ChromeStateSnapshot& s = sp ? *sp : kEmpty;
  const auto& bookmarks = s.bookmarks ? *s.bookmarks : kEmptyBookmarks;
  const auto& recent_history = s.recent_history ? *s.recent_history : kEmptyHistory;
  const auto& downloads = s.downloads ? *s.downloads : kEmptyDownloads;
  const auto& saved_permissions = s.saved_permissions ? *s.saved_permissions : kEmptySavedPerms;
  const auto& webapps = s.webapps ? *s.webapps : kEmptyWebApps;
  std::string page, query;
  ExtractPathAndQuery(url, &page, &query);
  if (page.empty()) page = "newtab";
  *out_mime = "text/html";

  if (page == "newtab") {
    std::ostringstream b;
    b << "<h1>" << (s.private_mode ? "PRIVATE SESSION" : "KAJO WORKBENCH") << "</h1>"
      << "<form action='kajo://newtab' method='get' style='display:flex;gap:6px;margin-bottom:18px;'>"
      << "<input type='hidden' name='action' value='search'>"
      << "<input type='text' name='q' placeholder='Search the web or open URL...' style='flex:1;' autofocus>"
      << "<button class='btn pri' type='submit'>GO</button></form>"
      << "<div class='grid' style='margin-bottom:18px;'>"
      << "<div class='card'><div class='k'>" << s.total_blocked << "</div><div class='lbl'>TRACKERS BLOCKED</div></div>"
      << "<div class='card'><div class='k'>" << s.adblock_rules << "</div><div class='lbl'>ACTIVE FILTER RULES</div></div>"
      << "<div class='card'><div class='k'>" << bookmarks.size() << "</div><div class='lbl'>BOOKMARKS</div></div>"
      << "<div class='card'><div class='k'>" << (s.hw_accel_enabled ? "VA-API" : "CPU") << "</div><div class='lbl'>VIDEO ENGINE</div></div>"
      << "</div><h2>PINNED BOOKMARKS</h2><div class='grid'>";
    size_t count = std::min<size_t>(bookmarks.size(), 8);
    for (size_t i = 0; i < count; ++i) {
      const auto& bm = bookmarks[i];
      b << "<a class='card' href='" << HtmlEscape(SanitizeSafeHref(bm.url)) << "'><div>"
        << HtmlEscape(bm.title.empty() ? bm.url : bm.title)
        << "</div><div class='lbl'>" << HtmlEscape(bm.url) << "</div></a>";
    }
    if (count == 0) {
      b << "<div class='card'><div class='lbl'>No bookmarks yet — press Ctrl+D or ☆ to save a page</div></div>";
    }
    b << "</div><h2>RECENT VISITS</h2><table><tr><th>Title</th><th>URL</th><th>Visits</th></tr>";
    size_t hcnt = std::min<size_t>(recent_history.size(), 8);
    for (size_t i = 0; i < hcnt; ++i) {
      const auto& he = recent_history[i];
      b << "<tr><td><a style='color:#fff;text-decoration:none;' href='" << HtmlEscape(SanitizeSafeHref(he.url)) << "'>"
        << HtmlEscape(he.title.empty() ? he.url : he.title) << "</a></td><td style='color:var(--dim);'>"
        << HtmlEscape(he.url) << "</td><td>" << he.visit_count << "</td></tr>";
    }
    b << "</table>";
    *out_body = BuildKajoShellPage(s, "newtab", "Kajo — New Tab", b.str());
    return true;
  }

  if (page == "bookmarks") {
    std::ostringstream b;
    b << "<h1>BOOKMARKS (" << bookmarks.size() << ")</h1>"
      << "<table><tr><th>Title</th><th>Folder</th><th>URL</th><th>Actions</th></tr>";
    for (const auto& bm : bookmarks) {
      b << "<tr><td><a style='color:#fff;' href='" << HtmlEscape(SanitizeSafeHref(bm.url)) << "'>"
        << HtmlEscape(bm.title) << "</a></td><td>" << HtmlEscape(bm.folder) << "</td><td style='color:var(--dim);'>"
        << HtmlEscape(bm.url) << "</td><td><a class='btn bad' href='kajo://bookmarks?action=delete&uuid="
        << UrlEncodeQuery(bm.uuid) << "'>DELETE</a></td></tr>";
    }
    b << "</table>";
    *out_body = BuildKajoShellPage(s, "bookmarks", "Kajo — Bookmarks", b.str());
    return true;
  }

  if (page == "history") {
    const auto& list = s.history_search_query.empty() ? recent_history : s.history_query_results;
    std::ostringstream b;
    b << "<h1>HISTORY</h1>"
      << "<div style='display:flex;gap:8px;margin-bottom:14px;'>"
      << "<form action='kajo://history' method='get' style='display:flex;gap:6px;flex:1;'>"
      << "<input type='hidden' name='action' value='search'>"
      << "<input type='text' name='q' value='" << HtmlEscape(s.history_search_query) << "' placeholder='Filter history...' style='flex:1;'>"
      << "<button class='btn pri' type='submit'>SEARCH</button></form>"
      << "<a class='btn bad' href='kajo://history?action=clear'>CLEAR ALL HISTORY</a></div>"
      << "<table><tr><th>Title</th><th>URL</th><th>Visits</th><th>Remove</th></tr>";
    for (const auto& he : list) {
      b << "<tr><td><a style='color:#fff;' href='" << HtmlEscape(SanitizeSafeHref(he.url)) << "'>"
        << HtmlEscape(he.title.empty() ? he.url : he.title) << "</a></td><td style='color:var(--dim);'>"
        << HtmlEscape(he.url) << "</td><td>" << he.visit_count << "</td><td>"
        << "<a class='btn bad' href='kajo://history?action=delete&uri=" << UrlEncodeQuery(he.url) << "'>×</a></td></tr>";
    }
    b << "</table>";
    *out_body = BuildKajoShellPage(s, "history", "Kajo — History", b.str());
    return true;
  }

  if (page == "adblock") {
    std::ostringstream b;
    b << "<h1>ADBLOCK &amp; COSMETIC ENGINE</h1>"
      << "<div style='display:flex;gap:8px;margin-bottom:16px;'>"
      << "<a class='btn " << (s.adblock_enabled ? "pri" : "") << "' href='kajo://adblock?action=toggle_global'>"
      << (s.adblock_enabled ? "ENGINE: ENABLED (CLICK TO DISABLE)" : "ENGINE: DISABLED (CLICK TO ENABLE)") << "</a>"
      << "<a class='btn' href='kajo://adblock?action=update_lists'>"
      << (s.filter_update_busy ? "UPDATING LISTS..." : "UPDATE FILTER LISTS NOW") << "</a></div>";
    if (!s.filter_update_status.empty()) {
      b << "<div class='card' style='margin-bottom:14px;'>STATUS: " << HtmlEscape(s.filter_update_status) << "</div>";
    }
    b << "<div class='grid' style='margin-bottom:16px;'>"
      << "<div class='card'><div class='k'>" << s.adblock_rules << "</div><div class='lbl'>TOTAL RULES LOADED</div></div>"
      << "<div class='card'><div class='k'>" << s.total_blocked << "</div><div class='lbl'>SESSION REQUESTS BLOCKED</div></div>"
      << "<div class='card'><div class='k'>" << s.allowlist_hosts.size() << "</div><div class='lbl'>PAUSED HOSTS</div></div></div>"
      << "<h2>FILTER LISTS</h2><table><tr><th>List</th><th>Rules</th><th>State</th></tr>"
      << "<tr><td>Built-in Baseline (Ads &amp; YouTube Telemetry)<br><span style='color:var(--dim);font-size:var(--fs-badge);'>bundled offline fallback</span></td><td>"
      << s.baseline_rules << "</td><td>ACTIVE</td></tr>";
    for (const auto& fl : s.filter_lists) {
      const char* state_lbl = (fl.rule_count > 0)
                                  ? "LOADED"
                                  : (s.filter_update_busy ? "DOWNLOADING..." : "NOT LOADED (0)");
      b << "<tr><td>" << HtmlEscape(fl.name) << "<br><span style='color:var(--dim);font-size:var(--fs-badge);'>"
        << HtmlEscape(fl.url) << "</span></td><td>" << fl.rule_count << "</td><td>"
        << state_lbl << "</td></tr>";
    }
    b << "</table><h2>PAUSED / ALLOWLISTED HOSTS</h2><table><tr><th>Host</th><th>Action</th></tr>";
    for (const auto& h : s.allowlist_hosts) {
      b << "<tr><td>" << HtmlEscape(h) << "</td><td><a class='btn' href='kajo://adblock?action=unpause&host="
        << UrlEncodeQuery(h) << "'>RESUME BLOCKING</a></td></tr>";
    }
    if (s.allowlist_hosts.empty()) {
      b << "<tr><td colspan='2' style='color:var(--dim);'>No paused hosts</td></tr>";
    }
    b << "</table>";
    *out_body = BuildKajoShellPage(s, "adblock", "Kajo — Adblock", b.str());
    return true;
  }

  if (page == "downloads") {
    auto contains_ci = [](const std::string& hay, const std::string& needle) -> bool {
      if (needle.empty()) return true;
      auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
      std::string hl(hay.size(), '\0'), nl(needle.size(), '\0');
      std::transform(hay.begin(), hay.end(), hl.begin(), lower);
      std::transform(needle.begin(), needle.end(), nl.begin(), lower);
      return hl.find(nl) != std::string::npos;
    };
    size_t active_cnt = 0, done_cnt = 0;
    for (const auto& d : downloads) {
      if (d.in_progress) ++active_cnt;
      else if (d.complete) ++done_cnt;
    }
    std::ostringstream b;
    b << "<h1>DOWNLOADS</h1>"
      << "<div class='grid' style='margin-bottom:14px;'>"
      << "<div class='card'><div id='dlStatTotal' class='k'>" << downloads.size() << "</div><div class='lbl'>TOTAL ITEMS</div></div>"
      << "<div class='card'><div id='dlStatActive' class='k'>" << active_cnt << "</div><div class='lbl'>ACTIVE TRANSFERS</div></div>"
      << "<div class='card'><div id='dlStatDone' class='k'>" << done_cnt << "</div><div class='lbl'>COMPLETED</div></div>"
      << "<div class='card'><div class='k' style='font-size:var(--fs-head);word-break:break-all;'>"
      << HtmlEscape(s.download_dir.empty() ? "~/Downloads" : s.download_dir) << "</div><div class='lbl'>SAVE DIRECTORY</div></div>"
      << "</div>"
      << "<div style='display:flex;gap:8px;margin-bottom:14px;flex-wrap:wrap;align-items:center;'>"
      << "<form action='kajo://downloads' method='get' style='display:flex;gap:6px;flex:1;min-width:220px;'>"
      << "<input type='hidden' name='action' value='search'>"
      << "<input type='text' name='q' value='" << HtmlEscape(s.downloads_search_query) << "' placeholder='Filter downloads by file or URL...' style='flex:1;'>"
      << "<button class='btn pri' type='submit'>FILTER</button></form>"
      << "<a class='btn " << (s.downloads_filter.empty() ? "pri" : "") << "' href='kajo://downloads?action=filter&f=all'>ALL</a>"
      << "<a class='btn " << (s.downloads_filter == "active" ? "pri" : "") << "' href='kajo://downloads?action=filter&f=active'>ACTIVE</a>"
      << "<a class='btn " << (s.downloads_filter == "completed" ? "pri" : "") << "' href='kajo://downloads?action=filter&f=completed'>COMPLETED</a>"
      << "<a class='btn' href='kajo://downloads?action=open_folder'>📁 OPEN FOLDER</a>"
      << "<a class='btn bad' href='kajo://downloads?action=clear_done'>CLEAR FINISHED</a>"
      << "</div>"
      << "<div style='border:1px solid var(--b);background:var(--bg2);'>"
      << "<table style='border:none;'><thead><tr><th>File</th><th>Progress</th><th>Size / Speed</th><th>Actions</th></tr></thead>"
      << "<tbody id='dlBody'>";
    size_t shown = 0;
    for (const auto& d : downloads) {
      if (s.downloads_filter == "active" && !d.in_progress) continue;
      if (s.downloads_filter == "completed" && !d.complete) continue;
      if (!s.downloads_search_query.empty() &&
          !contains_ci(d.filename, s.downloads_search_query) &&
          !contains_ci(d.url, s.downloads_search_query)) {
        continue;
      }
      ++shown;
      const int pct = d.complete ? 100 : std::clamp(d.percent, 0, 100);
      const char* bar_col = d.complete ? "var(--ok)" : (d.canceled ? "var(--err)" : (d.paused ? "var(--warn)" : "var(--accent)"));
      const std::string st_txt = d.complete ? "DONE" : (d.canceled ? "CANCELED" : (d.paused ? "PAUSED" : (d.percent >= 0 ? std::to_string(d.percent) + "%" : "ACTIVE")));
      b << "<tr>"
        << "<td><div style='color:#fff;font-weight:600;'>" << HtmlEscape(d.filename.empty() ? "download" : d.filename)
        << "</div><div style='color:var(--dim);font-size:var(--fs-badge);word-break:break-all;'>"
        << HtmlEscape(d.full_path.empty() ? d.url : d.full_path) << "</div></td>"
        << "<td style='min-width:150px;'><div>" << st_txt << "</div>"
        << "<div style='height:4px;background:var(--bg0);border:1px solid var(--b);margin-top:4px;'>"
        << "<div style='height:100%;width:" << pct << "%;background:" << bar_col << ";'></div></div></td>"
        << "<td>" << FormatBytes(d.received_bytes)
        << (d.total_bytes > 0 ? (" / " + FormatBytes(d.total_bytes)) : "")
        << (d.in_progress && !d.paused && d.current_speed > 0 ? ("<div style='color:var(--dim);font-size:var(--fs-badge);'>" + FormatBytes(d.current_speed) + "/s</div>") : "")
        << "</td><td style='white-space:nowrap;'>";
      if (d.in_progress) {
        if (d.paused) {
          b << "<a class='btn pri' href='kajo://downloads?action=resume&id=" << d.id << "'>▶ RESUME</a> ";
        } else {
          b << "<a class='btn' href='kajo://downloads?action=pause&id=" << d.id << "'>⏸ PAUSE</a> ";
        }
        b << "<a class='btn bad' href='kajo://downloads?action=cancel&id=" << d.id << "'>✕ CANCEL</a>";
      } else if (d.complete) {
        b << "<a class='btn pri' href='kajo://downloads?action=open_file&path=" << UrlEncodeQuery(d.full_path) << "'>OPEN</a> "
          << "<a class='btn' href='kajo://downloads?action=open_folder&path=" << UrlEncodeQuery(d.full_path) << "'>📁</a> "
          << "<a class='btn bad' href='kajo://downloads?action=remove&id=" << d.id << "&db_id=" << d.db_id << "'>×</a>";
      } else {
        if (!d.url.empty()) {
          b << "<a class='btn pri' href='kajo://downloads?action=retry&url=" << UrlEncodeQuery(d.url) << "'>↻ RETRY</a> ";
        }
        b << "<a class='btn bad' href='kajo://downloads?action=remove&id=" << d.id << "&db_id=" << d.db_id << "'>×</a>";
      }
      b << "</td></tr>";
    }
    if (shown == 0) {
      b << "<tr><td colspan='4' style='color:var(--dim);padding:16px;'>No matching downloads</td></tr>";
    }
    b << "</tbody></table></div>"
      << "<script>"
      << "window.__kajoDlUpdate = (s) => {"
      << "  const dls = s.downloads || [];"
      << "  const tEl = document.getElementById('dlStatTotal');"
      << "  const aEl = document.getElementById('dlStatActive');"
      << "  const cEl = document.getElementById('dlStatDone');"
      << "  if (tEl) tEl.textContent = String(dls.length);"
      << "  if (aEl) aEl.textContent = String(dls.filter(d => d.in_progress).length);"
      << "  if (cEl) cEl.textContent = String(dls.filter(d => d.complete).length);"
      << "  const tb = document.getElementById('dlBody'); if (!tb) return;"
      << "  const fmt = (b) => { if (!b || b <= 0) return '0 B'; if (b >= 1073741824) return (b/1073741824).toFixed(2)+' GB'; if (b >= 1048576) return (b/1048576).toFixed(1)+' MB'; if (b >= 1024) return (b/1024).toFixed(1)+' KB'; return b+' B'; };"
      << "  const f = s.downloads_filter || ''; const q = (s.downloads_search_query || '').toLowerCase();"
      << "  const vis = dls.filter(d => (!f || (f==='active' && d.in_progress) || (f==='completed' && d.complete)) && (!q || (d.filename||'').toLowerCase().includes(q) || (d.url||'').toLowerCase().includes(q)));"
      << "  tb.innerHTML = '';"
      << "  if (!vis.length) { const tr = document.createElement('tr'); const td = document.createElement('td'); td.colSpan = 4; td.style.cssText = 'color:var(--dim);padding:16px;'; td.textContent = 'No matching downloads'; tr.appendChild(td); tb.appendChild(tr); return; }"
      << "  for (const d of vis) {"
      << "    const tr = document.createElement('tr');"
      << "    const td1 = document.createElement('td');"
      << "    const fn = document.createElement('div'); fn.style.cssText = 'color:#fff;font-weight:600;'; fn.textContent = d.filename || 'download';"
      << "    const fp = document.createElement('div'); fp.style.cssText = 'color:var(--dim);font-size:var(--fs-badge);word-break:break-all;'; fp.textContent = d.full_path || d.url || '';"
      << "    td1.append(fn, fp);"
      << "    const td2 = document.createElement('td'); td2.style.minWidth = '150px';"
      << "    const st = d.complete ? 'DONE' : (d.canceled ? (d.error ? ('FAILED · ' + d.error) : 'CANCELED') : (d.paused ? 'PAUSED' : (d.percent >= 0 ? d.percent + '%' : 'ACTIVE')));"
      << "    const stDiv = document.createElement('div'); stDiv.textContent = st;"
      << "    const pb = document.createElement('div'); pb.style.cssText = 'height:4px;background:var(--bg0);border:1px solid var(--b);margin-top:4px;';"
      << "    const pbf = document.createElement('div'); const pct = d.complete ? 100 : Math.max(0, Math.min(100, d.percent || 0));"
      << "    pbf.style.cssText = 'height:100%;width:' + pct + '%;background:' + (d.complete ? 'var(--ok)' : (d.canceled ? 'var(--err)' : (d.paused ? 'var(--warn)' : 'var(--accent)'))) + ';';"
      << "    pb.appendChild(pbf); td2.append(stDiv, pb);"
      << "    const td3 = document.createElement('td'); td3.textContent = fmt(d.received) + (d.total > 0 ? (' / ' + fmt(d.total)) : '');"
      << "    if (d.in_progress && !d.paused && d.speed > 0) { const sp = document.createElement('div'); sp.style.cssText = 'color:var(--dim);font-size:var(--fs-badge);'; sp.textContent = fmt(d.speed) + '/s'; td3.appendChild(sp); }"
      << "    const td4 = document.createElement('td'); td4.style.whiteSpace = 'nowrap';"
      << "    const mkA = (cls, txt, href) => { const a = document.createElement('a'); a.className = 'btn ' + cls; a.textContent = txt; a.href = href; a.style.marginRight = '4px'; return a; };"
      << "    if (d.in_progress) { td4.appendChild(d.paused ? mkA('pri','▶ RESUME','kajo://downloads?action=resume&id='+d.id) : mkA('','⏸ PAUSE','kajo://downloads?action=pause&id='+d.id)); td4.appendChild(mkA('bad','✕ CANCEL','kajo://downloads?action=cancel&id='+d.id)); }"
      << "    else if (d.complete) { td4.appendChild(mkA('pri','OPEN','kajo://downloads?action=open_file&path='+encodeURIComponent(d.full_path||''))); td4.appendChild(mkA('','📁','kajo://downloads?action=open_folder&path='+encodeURIComponent(d.full_path||''))); td4.appendChild(mkA('bad','×','kajo://downloads?action=remove&id='+d.id+'&db_id='+(d.db_id||0))); }"
      << "    else { if (d.url) td4.appendChild(mkA('pri','↻ RETRY','kajo://downloads?action=retry&url='+encodeURIComponent(d.url))); td4.appendChild(mkA('bad','×','kajo://downloads?action=remove&id='+d.id+'&db_id='+(d.db_id||0))); }"
      << "    tr.append(td1, td2, td3, td4); tb.appendChild(tr);"
      << "  }"
      << "};"
      << "</script>";
    *out_body = BuildKajoShellPage(s, "downloads", "Kajo — Downloads", b.str());
    return true;
  }

  if (page == "permissions") {
    std::ostringstream b;
    b << "<h1>SITE PERMISSIONS (" << saved_permissions.size() << ")</h1>"
      << "<div style='margin-bottom:14px;display:flex;gap:8px;align-items:center;'>"
      << "<a class='btn bad' href='kajo://permissions?action=clear_all'>CLEAR ALL PERMISSIONS</a>"
      << "<span style='color:var(--dim);font-size:var(--fs-sub);'>Stored in current profile permissions.json (private sessions never persist)</span>"
      << "</div>"
      << "<table><tr><th>Origin</th><th>Capability</th><th>Decision</th><th>Action</th></tr>";
    for (const auto& sp_item : saved_permissions) {
      b << "<tr><td style='color:#fff;'>" << HtmlEscape(sp_item.origin) << "</td>"
        << "<td>" << HtmlEscape(sp_item.label) << "</td>"
        << "<td style='color:" << (sp_item.allow ? "var(--ok)" : "var(--err)") << ";font-weight:700;'>"
        << (sp_item.allow ? "ALLOW" : "DENY") << "</td>"
        << "<td><a class='btn bad' href='kajo://permissions?action=revoke&origin="
        << UrlEncodeQuery(sp_item.origin) << "&key=" << UrlEncodeQuery(sp_item.perm_key) << "'>REVOKE</a></td></tr>";
    }
    if (saved_permissions.empty()) {
      b << "<tr><td colspan='4' style='color:var(--dim);padding:16px;'>No saved site permission grants or denials</td></tr>";
    }
    b << "</table>";
    *out_body = BuildKajoShellPage(s, "permissions", "Kajo — Permissions", b.str());
    return true;
  }

  if (page == "apps") {
    std::ostringstream b;
    b << "<h1>INSTALLED WEB APPS (" << webapps.size() << ")</h1>"
      << "<p style='color:var(--dim);font-size:var(--fs-sub);margin:0 0 14px 0;'>"
      << "Web Apps share this profile's cookies, login sessions, adblock &amp; permissions while running in dedicated chromeless Wayland windows and registering into ~/.local/share/applications/."
      << "</p>"
      << "<form action='kajo://apps' method='get' class='card' style='display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-bottom:18px;'>"
      << "<input type='hidden' name='action' value='install'>"
      << "<input type='text' name='url' placeholder='App URL (e.g. https://music.apple.com)' style='flex:2;min-width:240px;' required>"
      << "<input type='text' name='name' placeholder='App Name (optional)' style='flex:1;min-width:140px;'>"
      << "<input type='text' name='theme_color' placeholder='#0078d4' value='#0078d4' style='width:96px;'>"
      << "<button class='btn pri' type='submit'>⊞ INSTALL WEB APP</button></form>"
      << "<table><tr><th>App</th><th>Start URL &amp; Scope</th><th>Accent</th><th>Desktop ID</th><th>Actions</th></tr>";
    for (const auto& wa : webapps) {
      b << "<tr>"
        << "<td style='color:#fff;font-weight:700;'>" << HtmlEscape(wa.name) << "</td>"
        << "<td style='word-break:break-all;'><div><a href='" << HtmlEscape(wa.start_url)
        << "'>" << HtmlEscape(wa.start_url) << "</a></div>"
        << "<div style='color:var(--dim);font-size:var(--fs-badge);'>Scope: "
        << HtmlEscape(wa.scope) << "</div></td>"
        << "<td><span style='display:inline-block;width:12px;height:12px;vertical-align:middle;margin-right:6px;background:"
        << HtmlEscape(SanitizeHexColor(wa.theme_color, "#0078d4")) << ";'></span>"
        << HtmlEscape(wa.theme_color) << "</td>"
        << "<td style='color:var(--dim);font-size:var(--fs-badge);'>"
        << HtmlEscape(wa.wayland_app_id) << "</td>"
        << "<td style='white-space:nowrap;'>"
        << "<a class='btn pri' href='kajo://apps?action=launch&id="
        << UrlEncodeQuery(wa.id) << "'>▶ LAUNCH</a> "
        << "<a class='btn bad' href='kajo://apps?action=uninstall&id="
        << UrlEncodeQuery(wa.id) << "'>✕ UNINSTALL</a></td></tr>";
    }
    if (webapps.empty()) {
      b << "<tr><td colspan='5' style='color:var(--dim);padding:16px;'>"
        << "No Web Apps installed in this profile yet. Click ⊞ in the address bar on any site or use the form above."
        << "</td></tr>";
    }
    b << "</table>";
    *out_body = BuildKajoShellPage(s, "apps", "Kajo — Web Apps", b.str());
    return true;
  }

  if (page == "crashed") {
    auto get_q = [&](const char* k) -> std::string {
      std::string key = std::string(k) + "=";
      size_t pos = 0;
      while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string pair = (amp == std::string::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        if (pair.rfind(key, 0) == 0) {
          std::string raw = pair.substr(key.size());
          std::string dec;
          for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '+') dec.push_back(' ');
            else if (raw[i] == '%' && i + 2 < raw.size()) {
              char hex[3] = {raw[i + 1], raw[i + 2], 0};
              char* endp = nullptr;
              long v = strtol(hex, &endp, 16);
              if (endp == hex + 2) {
                dec.push_back(static_cast<char>(v));
                i += 2;
                continue;
              }
            } else {
              dec.push_back(raw[i]);
            }
          }
          return dec;
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
      }
      return "";
    };
    const std::string reason = get_q("reason");
    const std::string crashed_url = get_q("url");
    std::ostringstream b;
    b << "<div class='card' style='border-left:4px solid var(--err);padding:20px;'>"
      << "<h1 style='border-left-color:var(--err);'>TAB RENDERER TERMINATED</h1>"
      << "<p style='color:var(--dim);margin:8px 0;'>Reason: <strong style='color:#fff;'>"
      << HtmlEscape(reason.empty() ? "Renderer exited unexpectedly" : reason) << "</strong></p>"
      << "<p style='color:var(--dim);word-break:break-all;margin:8px 0 18px 0;'>URL: "
      << HtmlEscape(crashed_url.empty() ? s.active_url : crashed_url) << "</p>"
      << "<div style='display:flex;gap:8px;'>"
      << "<a class='btn pri' href='kajo://crashed?action=reload'>↻ RELOAD TAB</a>"
      << "<a class='btn bad' href='kajo://crashed?action=close'>CLOSE TAB</a>"
      << "</div></div>";
    *out_body = BuildKajoShellPage(s, "", "Kajo — Tab Crashed", b.str());
    return true;
  }

  if (page == "error") {
    auto get_q = [&query](const std::string& key) -> std::string {
      const std::string k = key + "=";
      size_t pos = 0;
      while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string pair =
            (amp == std::string::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        if (pair.rfind(k, 0) == 0) {
          std::string raw = pair.substr(k.size());
          std::string dec;
          for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '+') dec.push_back(' ');
            else if (raw[i] == '%' && i + 2 < raw.size()) {
              char hex[3] = {raw[i + 1], raw[i + 2], 0};
              char* endp = nullptr;
              long v = strtol(hex, &endp, 16);
              if (endp == hex + 2) {
                dec.push_back(static_cast<char>(v));
                i += 2;
                continue;
              }
            } else {
              dec.push_back(raw[i]);
            }
          }
          return dec;
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
      }
      return "";
    };
    const std::string code = get_q("code");
    const std::string err_txt = get_q("text");
    const std::string failed_url = get_q("url");
    const std::string display_url = failed_url.empty() ? s.active_url : failed_url;
    std::ostringstream b;
    b << "<div class='card' style='border-left:4px solid var(--err);padding:20px;'>"
      << "<h1 style='border-left-color:var(--err);'>PAGE FAILED TO LOAD</h1>"
      << "<p style='color:var(--dim);margin:8px 0;'>Error "
      << HtmlEscape(code.empty() ? "unknown" : code)
      << ": <strong style='color:#fff;'>"
      << HtmlEscape(err_txt.empty() ? "Navigation failed" : err_txt) << "</strong></p>"
      << "<p style='color:var(--dim);word-break:break-all;margin:8px 0 18px 0;'>URL: "
      << HtmlEscape(display_url) << "</p>"
      << "<div style='display:flex;gap:8px;'>"
      << "<a class='btn pri' href='kajo://error?action=reload'>↻ RETRY</a>"
      << "</div></div>";
    *out_body = BuildKajoShellPage(s, "", "Kajo — Navigation Error", b.str());
    return true;
  }

  if (page == "gpu") {
    std::ostringstream b;
    b << "<h1>GPU &amp; HARDWARE VIDEO PIPELINE</h1>"
      << "<div style='margin-bottom:16px;'><a class='btn pri' href='kajo://gpu?action=open_chrome_gpu'>OPEN RAW CHROME://GPU DIAGNOSTICS</a></div>"
      << "<table><tr><th>Subsystem</th><th>Configured State</th></tr>"
      << "<tr><td>Video Hardware Acceleration</td><td>" << (s.hw_accel_enabled ? "VA-API Zero-Copy (GL/EGL ANGLE · Vulkan Disabled)" : "Disabled (Software Compositing)") << "</td></tr>"
      << "<tr><td>Widevine CDM Hint</td><td>" << (s.widevine_available ? HtmlEscape(s.widevine_path) : "Not found on system") << "</td></tr>"
      << "<tr><td>Native Wayland Ozone</td><td>Active (CEF Views Alloy Frameless Window)</td></tr>"
      << "<tr><td>User Agent</td><td style='color:var(--dim);'>" << HtmlEscape(s.user_agent) << "</td></tr>"
      << "</table>";
    *out_body = BuildKajoShellPage(s, "gpu", "Kajo — GPU & VA-API", b.str());
    return true;
  }

  /* Default: kajo://about */
  std::ostringstream b;
  b << "<h1>ABOUT KAJO WEB</h1>"
    << "<table><tr><th>Component</th><th>Details</th></tr>"
    << "<tr><td>Application</td><td>kajo-web (Aero+Metro Chromium/CEF Alloy Views + Native Wayland)</td></tr>"
    << "<tr><td>Profile</td><td>" << HtmlEscape(s.profile_icon + " " + s.profile_name) << (s.private_mode ? " (Private)" : "") << "</td></tr>"
    << "<tr><td>Adblocker</td><td>IO-thread native ABP + Hosts + Cosmetic + YouTube Skip (" << s.adblock_rules << " rules)</td></tr>"
    << "<tr><td>DRM / Media</td><td>" << (s.widevine_available ? "Widevine CDM detected" : "Widevine CDM absent") << " + kajo-player handoff</td></tr>"
    << "</table>";
  *out_body = BuildKajoShellPage(s, "about", "Kajo — About", b.str());
  return true;
}

}  // namespace kajo_web
