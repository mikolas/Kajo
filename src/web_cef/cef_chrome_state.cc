#include "web_cef/cef_chrome_ui.h"
#include "web_cef/cef_chrome_ui_internal.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <sstream>

#include "web_cef/cef_site_util.h"

namespace kajo_web {

std::string JsonEscape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

std::string HtmlEscape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

void ExtractPathAndQuery(const std::string& url,
                         std::string* out_host_or_path,
                         std::string* out_query) {
  out_host_or_path->clear();
  out_query->clear();
  size_t sep = url.find("://");
  std::string rest = (sep != std::string::npos) ? url.substr(sep + 3) : url;
  size_t q = rest.find('?');
  if (q != std::string::npos) {
    *out_query = rest.substr(q + 1);
    rest = rest.substr(0, q);
  }
  size_t hash = rest.find('#');
  if (hash != std::string::npos) {
    rest = rest.substr(0, hash);
  }
  while (!rest.empty() && rest.back() == '/') {
    rest.pop_back();
  }
  *out_host_or_path = rest;
}

BookmarkCacheIndex BuildBookmarkCacheIndex(std::vector<ChromeBookmarkView> bookmarks) {
  BookmarkCacheIndex out;
  std::set<std::string> folders;
  out.uri_to_index.reserve(bookmarks.size());
  for (size_t i = 0; i < bookmarks.size(); ++i) {
    const auto& bm = bookmarks[i];
    if (!bm.folder.empty()) folders.insert(bm.folder);
    if (!bm.url.empty()) out.uri_to_index[bm.url] = i;
  }
  out.bookmarks = std::make_shared<const std::vector<ChromeBookmarkView>>(std::move(bookmarks));
  out.folders = std::make_shared<const std::vector<std::string>>(folders.begin(), folders.end());
  return out;
}

void ApplyBookmarkIndexToSnapshot(const BookmarkCacheIndex& index,
                                  ChromeStateSnapshot* snapshot) {
  if (!snapshot) return;
  snapshot->bookmarks = index.bookmarks ? index.bookmarks : EmptySharedVec<ChromeBookmarkView>();
  snapshot->bookmark_folders = index.folders ? index.folders : EmptySharedVec<std::string>();
  snapshot->is_bookmarked = false;
  snapshot->active_bookmark = ChromeBookmarkView{};
  if (!snapshot->active_url.empty() && index.bookmarks) {
    const auto it = index.uri_to_index.find(snapshot->active_url);
    if (it != index.uri_to_index.end() && it->second < index.bookmarks->size()) {
      snapshot->is_bookmarked = true;
      snapshot->active_bookmark = (*index.bookmarks)[it->second];
    }
  }
}

void ApplyBookmarkCacheToSnapshot(const std::vector<ChromeBookmarkView>& cached_bookmarks,
                                  ChromeStateSnapshot* snapshot) {
  if (!snapshot) return;
  ApplyBookmarkIndexToSnapshot(BuildBookmarkCacheIndex(cached_bookmarks), snapshot);
}

void TrimRetainedDownloads(std::vector<ChromeDownloadView>* downloads,
                           size_t max_finished) {
  if (!downloads) return;
  size_t finished_kept = 0;
  downloads->erase(
      std::remove_if(downloads->begin(), downloads->end(),
                     [&finished_kept, max_finished](const ChromeDownloadView& d) {
                       if (d.in_progress) return false;
                       if (finished_kept < max_finished) {
                         ++finished_kept;
                         return false;
                       }
                       return true;
                     }),
      downloads->end());
}

void ChromeStateStore::Update(const ChromeStateSnapshot& snapshot) {
  Update(std::make_shared<ChromeStateSnapshot>(snapshot));
}

void ChromeStateStore::Update(std::shared_ptr<const ChromeStateSnapshot> snapshot) {
  if (!snapshot) {
    snapshot = std::make_shared<ChromeStateSnapshot>();
  }
  std::lock_guard<std::mutex> lock(mu_);
  state_ = std::move(snapshot);
}

std::shared_ptr<const ChromeStateSnapshot> ChromeStateStore::SnapshotPtr() const {
  std::lock_guard<std::mutex> lock(mu_);
  return state_;
}

ChromeStateSnapshot ChromeStateStore::Snapshot() const {
  const auto sp = SnapshotPtr();
  return sp ? *sp : ChromeStateSnapshot{};
}

std::string ChromeStateStore::RenderThemeCss() const {
  const auto sp = SnapshotPtr();
  static const ChromeStateSnapshot kEmpty;
  const ChromeStateSnapshot& s = sp ? *sp : kEmpty;
  std::string accent = s.private_mode ? "#b4009e" :
                       (!s.profile_accent.empty() ? s.profile_accent : s.accent_color);
  accent = SanitizeHexColor(accent, "#0078d4");
  const std::string theme_accent = SanitizeHexColor(s.accent_color, "#0078d4");
  std::string font = s.ui_font_family.empty() ? "Fira Code" : s.ui_font_family;

  std::ostringstream css;
  css << ":root {\n"
      << "  --metro-accent: " << accent << ";\n"
      << "  --metro-theme-accent: " << theme_accent << ";\n"
      << "  --metro-surface-0: #101010;\n"
      << "  --metro-surface-1: #121212;\n"
      << "  --metro-surface-bg: #141414;\n"
      << "  --metro-surface-2: #161616;\n"
      << "  --metro-surface-3: #181818;\n"
      << "  --metro-surface-4: #1a1a1a;\n"
      << "  --metro-surface-hover: #222222;\n"
      << "  --metro-surface-active: #282828;\n"
      << "  --metro-border-subtle: #242424;\n"
      << "  --metro-border: #2b2b2b;\n"
      << "  --metro-border-strong: #333333;\n"
      << "  --metro-fg-primary: #ffffff;\n"
      << "  --metro-fg-bright: #f0f0f0;\n"
      << "  --metro-fg-soft: #e0e0e0;\n"
      << "  --metro-fg-secondary: #a0a0a0;\n"
      << "  --metro-fg: #ffffff;\n"
      << "  --metro-fg-dim: #888888;\n"
      << "  --metro-success: #10893e;\n"
      << "  --metro-success-text: #73c991;\n"
      << "  --metro-warning: #ff8c00;\n"
      << "  --metro-urgent: #e81123;\n"
      << "  --metro-urgent-text: #ff6b6b;\n"
      << "  --metro-telemetry: #00d8f0;\n"
      << "  --metro-magenta: #b4009e;\n"
      << "  --metro-font: \"" << JsonEscape(font) << "\", \"Fira Code\", monospace;\n"
      << "  --metro-font-size: " << s.ui_font_size_px << "px;\n"
      << "  --metro-heading-size: " << s.heading_size_px << "px;\n"
      << "  --metro-sub-size: " << s.sub_size_px << "px;\n"
      << "  --metro-badge-size: " << s.badge_size_px << "px;\n"
      << "  --metro-topbar-h: " << s.topbar_height_px << "px;\n"
      << "  --metro-ctrl-h: " << s.control_height_px << "px;\n"
      << "  --metro-icon-size: " << s.icon_size_px << "px;\n"
      << "}\n"
      << "* { box-sizing: border-box; border-radius: 0 !important; }\n"
      << "html, body {\n"
      << "  margin: 0; padding: 0;\n"
      << "  background: var(--metro-surface-bg);\n"
      << "  color: var(--metro-fg);\n"
      << "  font-family: var(--metro-font);\n"
      << "  font-size: var(--metro-font-size);\n"
      << "  font-variant-numeric: tabular-nums;\n"
      << "  user-select: none;\n"
      << "}\n"
      << "button, input, select {\n"
      << "  font-family: inherit;\n"
      << "  font-size: inherit;\n"
      << "  color: var(--metro-fg);\n"
      << "  border-radius: 0;\n"
      << "  outline: none;\n"
      << "}\n"
      << "::-webkit-scrollbar { width: 6px; height: 6px; }\n"
      << "::-webkit-scrollbar-track { background: var(--metro-surface-0); }\n"
      << "::-webkit-scrollbar-thumb { background: var(--metro-border-strong); }\n"
      << "::-webkit-scrollbar-thumb:hover { background: var(--metro-accent); }\n";
  return css.str();
}

namespace {

void AppendThemeTokensJson(std::ostringstream& o, const ChromeStateSnapshot& s) {
  o << "\"private_mode\":" << (s.private_mode ? "true" : "false") << ",";
  o << "\"accent_color\":\"" << JsonEscape(SanitizeHexColor(s.accent_color, "#0078d4")) << "\",";
  o << "\"profile_accent\":\"" << JsonEscape(SanitizeHexColor(s.profile_accent, "#0078d4")) << "\",";
  o << "\"ui_font_family\":\"" << JsonEscape(s.ui_font_family) << "\",";
  o << "\"ui_font_size_px\":" << s.ui_font_size_px << ",";
  o << "\"heading_size_px\":" << s.heading_size_px << ",";
  o << "\"sub_size_px\":" << s.sub_size_px << ",";
  o << "\"badge_size_px\":" << s.badge_size_px << ",";
  o << "\"topbar_height_px\":" << s.topbar_height_px << ",";
  o << "\"control_height_px\":" << s.control_height_px << ",";
  o << "\"icon_size_px\":" << s.icon_size_px;
}

void AppendDownloadsArrayJson(std::ostringstream& o,
                              const std::vector<ChromeDownloadView>& downloads) {
  o << "[";
  for (size_t i = 0; i < downloads.size(); ++i) {
    const auto& d = downloads[i];
    if (i) o << ",";
    o << "{\"id\":" << d.id
      << ",\"db_id\":" << d.db_id
      << ",\"filename\":\"" << JsonEscape(d.filename) << "\""
      << ",\"url\":\"" << JsonEscape(d.url) << "\""
      << ",\"full_path\":\"" << JsonEscape(d.full_path) << "\""
      << ",\"percent\":" << d.percent
      << ",\"received\":" << d.received_bytes
      << ",\"total\":" << d.total_bytes
      << ",\"speed\":" << d.current_speed
      << ",\"updated_at_ms\":" << d.updated_at_ms
      << ",\"in_progress\":" << (d.in_progress ? "true" : "false")
      << ",\"complete\":" << (d.complete ? "true" : "false")
      << ",\"canceled\":" << (d.canceled ? "true" : "false")
      << ",\"paused\":" << (d.paused ? "true" : "false")
      << ",\"error\":\"" << JsonEscape(d.error_message) << "\"}";
  }
  o << "]";
}

void AppendMediaStreamsArrayJson(std::ostringstream& o,
                                 const std::vector<ChromeMediaView>& media_streams) {
  o << "[";
  for (size_t i = 0; i < media_streams.size(); ++i) {
    const auto& m = media_streams[i];
    if (i) o << ",";
    o << "{\"kind\":\"" << JsonEscape(m.kind) << "\""
      << ",\"label\":\"" << JsonEscape(m.label) << "\""
      << ",\"uri\":\"" << JsonEscape(m.uri) << "\""
      << ",\"mime_type\":\"" << JsonEscape(m.mime_type) << "\""
      << ",\"size_bytes\":" << m.size_bytes
      << ",\"width\":" << m.width
      << ",\"height\":" << m.height
      << ",\"bandwidth\":" << m.bandwidth
      << ",\"duration_sec\":" << m.duration_sec
      << ",\"has_drm\":" << (m.has_drm ? "true" : "false")
      << ",\"is_audio_only\":" << (m.is_audio_only ? "true" : "false")
      << ",\"has_audio_track\":" << (!m.audio_uri.empty() ? "true" : "false")
      << ",\"audio_lang\":\"" << JsonEscape(m.audio_lang) << "\""
      << ",\"codecs\":\"" << JsonEscape(m.codecs) << "\""
      << ",\"group_id\":\"" << JsonEscape(m.group_id) << "\""
      << ",\"source\":\"" << JsonEscape(m.source) << "\""
      << ",\"ytdlp_format_id\":\"" << JsonEscape(m.ytdlp_format_id) << "\"}";
  }
  o << "]";
}

void AppendProfilesArrayJson(std::ostringstream& o,
                             const std::vector<ChromeProfileView>& profiles) {
  o << "[";
  for (size_t i = 0; i < profiles.size(); ++i) {
    const auto& p = profiles[i];
    if (i) o << ",";
    o << "{\"id\":\"" << JsonEscape(p.id) << "\""
      << ",\"name\":\"" << JsonEscape(p.name) << "\""
      << ",\"icon\":\"" << JsonEscape(p.icon) << "\""
      << ",\"accent_color\":\"" << JsonEscape(p.accent_color) << "\""
      << ",\"active\":" << (p.active ? "true" : "false") << "}";
  }
  o << "]";
}

void AppendSuggestionsArrayJson(std::ostringstream& o,
                                const std::vector<ChromeSuggestionView>& items) {
  o << "[";
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& it = items[i];
    if (i) o << ",";
    o << "{\"kind\":\"" << JsonEscape(it.kind) << "\""
      << ",\"label\":\"" << JsonEscape(it.label) << "\""
      << ",\"sublabel\":\"" << JsonEscape(it.sublabel) << "\""
      << ",\"action\":\"" << JsonEscape(it.action) << "\""
      << ",\"payload\":\"" << JsonEscape(it.payload) << "\""
      << ",\"tab_id\":" << it.tab_id << "}";
  }
  o << "]";
}

void AppendFilterListsArrayJson(std::ostringstream& o,
                                const std::vector<ChromeFilterListView>& filter_lists) {
  o << "[";
  for (size_t i = 0; i < filter_lists.size(); ++i) {
    const auto& f = filter_lists[i];
    if (i) o << ",";
    o << "{\"id\":\"" << JsonEscape(f.id) << "\""
      << ",\"name\":\"" << JsonEscape(f.name) << "\""
      << ",\"enabled\":" << (f.enabled ? "true" : "false")
      << ",\"rule_count\":" << f.rule_count << "}";
  }
  o << "]";
}

void AppendActiveBookmarkJson(std::ostringstream& o, const ChromeBookmarkView& bm) {
  o << "{\"uuid\":\"" << JsonEscape(bm.uuid) << "\""
    << ",\"title\":\"" << JsonEscape(bm.title) << "\""
    << ",\"url\":\"" << JsonEscape(bm.url) << "\""
    << ",\"folder\":\"" << JsonEscape(bm.folder) << "\"}";
}

void AppendStringArrayJson(std::ostringstream& o, const std::vector<std::string>& items) {
  o << "[";
  for (size_t i = 0; i < items.size(); ++i) {
    if (i) o << ",";
    o << "\"" << JsonEscape(items[i]) << "\"";
  }
  o << "]";
}

void AppendInstallDraftFullJson(std::ostringstream& o, const ChromeInstallAppDraft& d) {
  o << "{\"name\":\"" << JsonEscape(d.name) << "\""
    << ",\"already_installed\":" << (d.already_installed ? "true" : "false")
    << ",\"start_url\":\"" << JsonEscape(d.start_url) << "\""
    << ",\"scope\":\"" << JsonEscape(d.scope) << "\""
    << ",\"theme_color\":\"" << JsonEscape(d.theme_color) << "\""
    << ",\"icon_url\":\"" << JsonEscape(d.icon_url) << "\""
    << ",\"manifest_url\":\"" << JsonEscape(d.manifest_url) << "\""
    << ",\"existing_id\":\"" << JsonEscape(d.existing_id) << "\"}";
}

void AppendActivePermissionJson(std::ostringstream& o, const ChromePermissionView& p) {
  o << "{\"req_id\":" << p.req_id
    << ",\"origin\":\"" << JsonEscape(p.origin) << "\""
    << ",\"label\":\"" << JsonEscape(p.label) << "\""
    << ",\"perm_key\":\"" << JsonEscape(p.perm_key) << "\"}";
}

void AppendActiveJsDialogJson(std::ostringstream& o, const ChromeJsDialogView& d) {
  o << "{\"req_id\":" << d.req_id
    << ",\"kind\":\"" << JsonEscape(d.kind) << "\""
    << ",\"origin\":\"" << JsonEscape(d.origin) << "\""
    << ",\"message\":\"" << JsonEscape(d.message) << "\""
    << ",\"default_prompt\":\"" << JsonEscape(d.default_prompt) << "\""
    << ",\"is_reload\":" << (d.is_reload ? "true" : "false") << "}";
}

void AppendActiveAuthDialogJson(std::ostringstream& o, const ChromeAuthDialogView& a) {
  o << "{\"req_id\":" << a.req_id
    << ",\"is_proxy\":" << (a.is_proxy ? "true" : "false")
    << ",\"host\":\"" << JsonEscape(a.host) << "\""
    << ",\"port\":" << a.port
    << ",\"realm\":\"" << JsonEscape(a.realm) << "\""
    << ",\"scheme\":\"" << JsonEscape(a.scheme) << "\"}";
}

void AppendActiveCertErrorJson(std::ostringstream& o, const ChromeCertErrorView& c) {
  o << "{\"req_id\":" << c.req_id
    << ",\"error_code\":" << c.error_code
    << ",\"error_label\":\"" << JsonEscape(c.error_label) << "\""
    << ",\"host\":\"" << JsonEscape(c.host) << "\""
    << ",\"url\":\"" << JsonEscape(c.url) << "\"}";
}

void AppendActiveExtProtoJson(std::ostringstream& o, const ChromeExtProtocolView& p) {
  o << "{\"req_id\":" << p.req_id
    << ",\"scheme\":\"" << JsonEscape(p.scheme) << "\""
    << ",\"url\":\"" << JsonEscape(p.url) << "\"}";
}

void AppendActiveUnresponsiveJson(std::ostringstream& o, const ChromeUnresponsiveView& u) {
  o << "{\"tab_id\":" << u.tab_id
    << ",\"title\":\"" << JsonEscape(u.title) << "\""
    << ",\"url\":\"" << JsonEscape(u.url) << "\"}";
}

void AppendTabsArrayJson(std::ostringstream& o, const std::vector<ChromeTabView>& tabs) {
  o << "[";
  for (size_t i = 0; i < tabs.size(); ++i) {
    const auto& t = tabs[i];
    if (i) o << ",";
    o << "{\"id\":" << t.id
      << ",\"title\":\"" << JsonEscape(t.title) << "\""
      << ",\"url\":\"" << JsonEscape(t.url) << "\""
      << ",\"domain\":\"" << JsonEscape(t.domain) << "\""
      << ",\"group\":\"" << JsonEscape(t.group) << "\""
      << ",\"favicon_url\":\"" << JsonEscape(t.favicon_url) << "\""
      << ",\"pinned\":" << (t.pinned ? "true" : "false")
      << ",\"active\":" << (t.active ? "true" : "false")
      << ",\"loading\":" << (t.loading ? "true" : "false")
      << ",\"audible\":" << (t.audible ? "true" : "false")
      << ",\"muted\":" << (t.muted ? "true" : "false")
      << ",\"suspended\":" << (t.suspended ? "true" : "false")
      << ",\"blocked\":" << t.blocked_count << "}";
  }
  o << "]";
}

}  // namespace

std::string SerializeSnapshotJson(const ChromeStateSnapshot& s, ChromeJsonScope scope) {
  static const std::vector<ChromeDownloadView> kEmptyDownloads;
  static const std::vector<std::string> kEmptyStrings;
  static const std::vector<ChromeSavedPermissionView> kEmptySavedPerms;
  static const std::vector<ChromeWebAppView> kEmptyWebApps;
  const auto& downloads = s.downloads ? *s.downloads : kEmptyDownloads;
  const auto& bookmark_folders = s.bookmark_folders ? *s.bookmark_folders : kEmptyStrings;
  const auto& saved_permissions = s.saved_permissions ? *s.saved_permissions : kEmptySavedPerms;
  const auto& webapps = s.webapps ? *s.webapps : kEmptyWebApps;
  std::ostringstream o;

  if (scope == ChromeJsonScope::DOWNLOADS) {
    o << "{\"downloads_filter\":\"" << JsonEscape(s.downloads_filter) << "\","
      << "\"downloads_search_query\":\"" << JsonEscape(s.downloads_search_query) << "\","
      << "\"downloads\":";
    AppendDownloadsArrayJson(o, downloads);
    o << "}";
    return o.str();
  }

  o << "{";
  AppendThemeTokensJson(o, s);

  if (scope == ChromeJsonScope::INFOBAR) {
    o << ",\"overlay_mode\":\"" << JsonEscape(s.overlay_mode) << "\""
      << ",\"active_permission\":";
    AppendActivePermissionJson(o, s.active_permission);
    o << ",\"active_js_dialog\":";
    AppendActiveJsDialogJson(o, s.active_js_dialog);
    o << ",\"active_unresponsive\":";
    AppendActiveUnresponsiveJson(o, s.active_unresponsive);
    o << "}";
    return o.str();
  }

  if (scope == ChromeJsonScope::AC) {
    o << ",\"ac_selected_idx\":" << s.ac_selected_idx
      << ",\"autocomplete\":";
    AppendSuggestionsArrayJson(o, s.autocomplete);
    o << "}";
    return o.str();
  }

  if (scope == ChromeJsonScope::OVERLAY) {
    o << ",\"overlay_mode\":\"" << JsonEscape(s.overlay_mode) << "\"";
    const std::string& mode = s.overlay_mode;
    if (mode == "find") {
      o << ",\"find_query\":\"" << JsonEscape(s.find_query) << "\""
        << ",\"find_active\":" << s.find_active
        << ",\"find_count\":" << s.find_count
        << ",\"find_match_case\":" << (s.find_match_case ? "true" : "false");
    } else if (mode == "palette") {
      o << ",\"palette_results\":";
      AppendSuggestionsArrayJson(o, s.palette_results);
    } else if (mode == "adblock") {
      o << ",\"tab_blocked\":" << s.tab_blocked
        << ",\"total_blocked\":" << s.total_blocked
        << ",\"adblock_rules\":" << s.adblock_rules
        << ",\"filter_update_busy\":" << (s.filter_update_busy ? "true" : "false")
        << ",\"host_paused\":" << (s.host_paused ? "true" : "false")
        << ",\"active_host\":\"" << JsonEscape(s.active_host) << "\""
        << ",\"filter_lists\":";
      AppendFilterListsArrayJson(o, s.filter_lists);
    } else if (mode == "media") {
      o << ",\"active_url\":\"" << JsonEscape(s.active_url) << "\""
        << ",\"ffmpeg_available\":" << (s.ffmpeg_available ? "true" : "false")
        << ",\"yt_dlp_available\":" << (s.yt_dlp_available ? "true" : "false")
        << ",\"ytdlp_probing\":" << (s.ytdlp_probing ? "true" : "false")
        << ",\"ytdlp_probe_error\":\"" << JsonEscape(s.ytdlp_probe_error) << "\""
        << ",\"media_streams\":";
      AppendMediaStreamsArrayJson(o, s.media_streams);
    } else if (mode == "downloads") {
      o << ",\"download_dir\":\"" << JsonEscape(s.download_dir) << "\""
        << ",\"downloads\":";
      AppendDownloadsArrayJson(o, downloads);
    } else if (mode == "bookmark") {
      o << ",\"active_title\":\"" << JsonEscape(s.active_title) << "\""
        << ",\"active_url\":\"" << JsonEscape(s.active_url) << "\""
        << ",\"active_bookmark\":";
      AppendActiveBookmarkJson(o, s.active_bookmark);
      o << ",\"bookmark_folders\":";
      AppendStringArrayJson(o, bookmark_folders);
    } else if (mode == "install_app") {
      o << ",\"active_title\":\"" << JsonEscape(s.active_title) << "\""
        << ",\"active_host\":\"" << JsonEscape(s.active_host) << "\""
        << ",\"active_url\":\"" << JsonEscape(s.active_url) << "\""
        << ",\"install_draft\":";
      AppendInstallDraftFullJson(o, s.install_draft);
    } else if (mode == "profiles") {
      o << ",\"profile_id\":\"" << JsonEscape(s.profile_id) << "\""
        << ",\"profiles\":";
      AppendProfilesArrayJson(o, s.profiles);
    } else if (mode == "jsdialog") {
      o << ",\"active_js_dialog\":";
      AppendActiveJsDialogJson(o, s.active_js_dialog);
    } else if (mode == "auth") {
      o << ",\"active_auth_dialog\":";
      AppendActiveAuthDialogJson(o, s.active_auth_dialog);
    } else if (mode == "certerror") {
      o << ",\"active_cert_error\":";
      AppendActiveCertErrorJson(o, s.active_cert_error);
    } else if (mode == "ext_proto") {
      o << ",\"active_ext_proto\":";
      AppendActiveExtProtoJson(o, s.active_ext_proto);
    }
    o << "}";
    return o.str();
  }

  o << ",";

  if (scope == ChromeJsonScope::RAIL) {
    o << "\"rail_mode\":" << s.rail_mode << ",";
    o << "\"rail_side\":" << s.rail_side << ",";
    o << "\"rail_hover_open\":" << (s.rail_hover_open ? "true" : "false") << ",";
    o << "\"rail_width_px\":" << s.rail_width_px << ",";
    o << "\"show_tab_domains\":" << (s.show_tab_domains ? "true" : "false") << ",";
    o << "\"closed_tab_count\":" << s.closed_tab_count << ",";
    o << "\"tabs\":";
    AppendTabsArrayJson(o, s.tabs);
    o << ",\"collapsed_groups\":";
    AppendStringArrayJson(o, s.collapsed_groups);
    o << "}";
    return o.str();
  }

  o << "\"is_maximized\":" << (s.is_maximized ? "true" : "false") << ",";
  o << "\"rail_mode\":" << s.rail_mode << ",";
  o << "\"rail_side\":" << s.rail_side << ",";
  o << "\"rail_hover_open\":" << (s.rail_hover_open ? "true" : "false") << ",";
  o << "\"rail_width_px\":" << s.rail_width_px << ",";
  o << "\"topbar_mode\":" << s.topbar_mode << ",";
  o << "\"topbar_hover_open\":" << (s.topbar_hover_open ? "true" : "false") << ",";
  o << "\"profile_border_accent\":" << (s.profile_border_accent ? "true" : "false") << ",";
  o << "\"show_tab_domains\":" << (s.show_tab_domains ? "true" : "false") << ",";
  o << "\"ac_visible\":" << (s.ac_visible ? "true" : "false") << ",";
  o << "\"ac_selected_idx\":" << s.ac_selected_idx << ",";
  o << "\"closed_tab_count\":" << s.closed_tab_count << ",";
  o << "\"overlay_mode\":\"" << JsonEscape(s.overlay_mode) << "\",";
  o << "\"profile_id\":\"" << JsonEscape(s.profile_id) << "\",";
  o << "\"profile_name\":\"" << JsonEscape(s.profile_name) << "\",";
  o << "\"profile_icon\":\"" << JsonEscape(s.profile_icon) << "\",";
  o << "\"active_tab_id\":" << s.active_tab_id << ",";
  o << "\"active_url\":\"" << JsonEscape(s.active_url) << "\",";
  o << "\"active_title\":\"" << JsonEscape(s.active_title) << "\",";
  o << "\"active_host\":\"" << JsonEscape(s.active_host) << "\",";
  o << "\"can_go_back\":" << (s.can_go_back ? "true" : "false") << ",";
  o << "\"can_go_forward\":" << (s.can_go_forward ? "true" : "false") << ",";
  o << "\"is_loading\":" << (s.is_loading ? "true" : "false") << ",";
  o << "\"is_bookmarked\":" << (s.is_bookmarked ? "true" : "false") << ",";
  o << "\"active_tab_color_scheme\":" << s.active_tab_color_scheme << ",";
  o << "\"default_color_scheme_dark\":" << (s.default_color_scheme_dark ? "true" : "false") << ",";
  o << "\"zoom_pct\":" << s.zoom_pct << ",";
  o << "\"default_zoom_pct\":" << s.default_zoom_pct << ",";
  o << "\"adblock_enabled\":" << (s.adblock_enabled ? "true" : "false") << ",";
  o << "\"host_paused\":" << (s.host_paused ? "true" : "false") << ",";
  o << "\"tab_blocked\":" << s.tab_blocked << ",";
  o << "\"total_blocked\":" << s.total_blocked << ",";
  o << "\"hw_accel_enabled\":" << (s.hw_accel_enabled ? "true" : "false") << ",";
  o << "\"downloads_unseen_complete\":" << (s.downloads_unseen_complete ? "true" : "false") << ",";

  if (scope == ChromeJsonScope::TOPBAR) {
    o << "\"install_draft\":{"
      << "\"name\":\"" << JsonEscape(s.install_draft.name) << "\""
      << ",\"already_installed\":" << (s.install_draft.already_installed ? "true" : "false")
      << "},\"ac_count\":" << s.autocomplete.size() << ",\"media_streams\":[";
    for (size_t i = 0; i < s.media_streams.size(); ++i) {
      if (i) o << ",";
      o << "{}";
    }
    o << "],\"downloads\":[";
    for (size_t i = 0; i < downloads.size(); ++i) {
      const auto& d = downloads[i];
      if (i) o << ",";
      o << "{\"in_progress\":" << (d.in_progress ? "true" : "false")
        << ",\"percent\":" << d.percent << "}";
    }
    o << "]}";
    return o.str();
  }

  o << "\"install_draft\":";
  AppendInstallDraftFullJson(o, s.install_draft);
  o << ",";
  o << "\"baseline_rules\":" << s.baseline_rules << ",";
  o << "\"adblock_rules\":" << s.adblock_rules << ",";
  o << "\"paused_hosts\":" << s.paused_hosts << ",";
  o << "\"filter_update_busy\":" << (s.filter_update_busy ? "true" : "false") << ",";
  o << "\"filter_update_status\":\"" << JsonEscape(s.filter_update_status) << "\",";
  o << "\"ffmpeg_available\":" << (s.ffmpeg_available ? "true" : "false") << ",";
  o << "\"yt_dlp_available\":" << (s.yt_dlp_available ? "true" : "false") << ",";
  o << "\"ytdlp_probing\":" << (s.ytdlp_probing ? "true" : "false") << ",";
  o << "\"ytdlp_probe_error\":\"" << JsonEscape(s.ytdlp_probe_error) << "\",";
  o << "\"find_query\":\"" << JsonEscape(s.find_query) << "\",";
  o << "\"find_active\":" << s.find_active << ",";
  o << "\"find_count\":" << s.find_count << ",";
  o << "\"find_match_case\":" << (s.find_match_case ? "true" : "false") << ",";

  o << "\"tabs\":";
  AppendTabsArrayJson(o, s.tabs);
  o << ",";

  o << "\"collapsed_groups\":";
  AppendStringArrayJson(o, s.collapsed_groups);
  o << ",";

  o << "\"download_dir\":\"" << JsonEscape(s.download_dir) << "\",";
  o << "\"downloads_filter\":\"" << JsonEscape(s.downloads_filter) << "\",";
  o << "\"downloads_search_query\":\"" << JsonEscape(s.downloads_search_query) << "\",";
  o << "\"downloads\":";
  AppendDownloadsArrayJson(o, downloads);
  o << ",";

  o << "\"media_streams\":";
  AppendMediaStreamsArrayJson(o, s.media_streams);
  o << ",";

  o << "\"profiles\":";
  AppendProfilesArrayJson(o, s.profiles);
  o << ",";

  o << "\"autocomplete\":";
  AppendSuggestionsArrayJson(o, s.autocomplete);
  o << ",";

  o << "\"palette_results\":";
  AppendSuggestionsArrayJson(o, s.palette_results);
  o << ",";

  o << "\"filter_lists\":";
  AppendFilterListsArrayJson(o, s.filter_lists);
  o << ",";

  o << "\"active_bookmark\":";
  AppendActiveBookmarkJson(o, s.active_bookmark);
  o << ",";

  o << "\"bookmark_folders\":";
  AppendStringArrayJson(o, bookmark_folders);
  o << ",";

  o << "\"active_permission\":";
  AppendActivePermissionJson(o, s.active_permission);
  o << ",";

  o << "\"active_js_dialog\":";
  AppendActiveJsDialogJson(o, s.active_js_dialog);
  o << ",";

  o << "\"active_auth_dialog\":";
  AppendActiveAuthDialogJson(o, s.active_auth_dialog);
  o << ",";

  o << "\"active_cert_error\":";
  AppendActiveCertErrorJson(o, s.active_cert_error);
  o << ",";

  o << "\"active_ext_proto\":";
  AppendActiveExtProtoJson(o, s.active_ext_proto);
  o << ",";

  o << "\"active_unresponsive\":";
  AppendActiveUnresponsiveJson(o, s.active_unresponsive);
  o << ",";

  o << "\"saved_permissions\":[";
  for (size_t i = 0; i < saved_permissions.size(); ++i) {
    const auto& sp_item = saved_permissions[i];
    if (i) o << ",";
    o << "{\"origin\":\"" << JsonEscape(sp_item.origin) << "\""
      << ",\"perm_key\":\"" << JsonEscape(sp_item.perm_key) << "\""
      << ",\"label\":\"" << JsonEscape(sp_item.label) << "\""
      << ",\"allow\":" << (sp_item.allow ? "true" : "false") << "}";
  }
  o << "],";

  o << "\"webapps\":[";
  for (size_t i = 0; i < webapps.size(); ++i) {
    const auto& wa = webapps[i];
    if (i) o << ",";
    o << "{\"id\":\"" << JsonEscape(wa.id) << "\""
      << ",\"name\":\"" << JsonEscape(wa.name) << "\""
      << ",\"start_url\":\"" << JsonEscape(wa.start_url) << "\""
      << ",\"scope\":\"" << JsonEscape(wa.scope) << "\""
      << ",\"theme_color\":\"" << JsonEscape(wa.theme_color) << "\""
      << ",\"icon_url\":\"" << JsonEscape(wa.icon_url) << "\""
      << ",\"icon_path\":\"" << JsonEscape(wa.icon_path) << "\""
      << ",\"desktop_id\":\"" << JsonEscape(wa.desktop_id) << "\""
      << ",\"wayland_app_id\":\"" << JsonEscape(wa.wayland_app_id) << "\""
      << ",\"last_launched_epoch\":" << wa.last_launched_epoch << "}";
  }
  o << "]";

  o << "}";
  return o.str();
}

std::string ChromeStateStore::SnapshotJson(ChromeJsonScope scope) const {
  const auto sp = SnapshotPtr();
  static const ChromeStateSnapshot kEmpty;
  return SerializeSnapshotJson(sp ? *sp : kEmpty, scope);
}

}  // namespace kajo_web
