#include "web_cef/cef_chrome_ui.h"
#include "web_cef/cef_chrome_ui_internal.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

#include "include/wrapper/cef_helpers.h"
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

std::vector<ChromeContextMenuItem> SnapshotCefMenuModel(CefRefPtr<CefMenuModel> model,
                                                        int depth) {
  std::vector<ChromeContextMenuItem> out;
  if (!model || depth >= 4) return out;
  const size_t count = model->GetCount();
  for (size_t i = 0; i < count; ++i) {
    if (!model->IsVisibleAt(i)) continue;
    const cef_menu_item_type_t mtype = model->GetTypeAt(i);
    if (mtype == MENUITEMTYPE_NONE) continue;
    if (mtype == MENUITEMTYPE_SEPARATOR) {
      if (out.empty() || out.back().type == "separator") continue;
      ChromeContextMenuItem sep;
      sep.type = "separator";
      out.push_back(std::move(sep));
      continue;
    }

    ChromeContextMenuItem item;
    item.command_id = model->GetCommandIdAt(i);
    item.label = StripMenuMnemonic(model->GetLabelAt(i).ToString());
    item.enabled = model->IsEnabledAt(i);
    if (model->HasAcceleratorAt(i)) {
      int key_code = 0;
      bool shift = false;
      bool ctrl = false;
      bool alt = false;
      if (model->GetAcceleratorAt(i, key_code, shift, ctrl, alt)) {
        item.accel = FormatMenuAccelerator(key_code, shift, ctrl, alt);
      }
    }

    switch (mtype) {
      case MENUITEMTYPE_COMMAND:
        item.type = "command";
        break;
      case MENUITEMTYPE_CHECK:
        item.type = "check";
        item.checked = model->IsCheckedAt(i);
        break;
      case MENUITEMTYPE_RADIO:
        item.type = "radio";
        item.checked = model->IsCheckedAt(i);
        break;
      case MENUITEMTYPE_SUBMENU:
        item.type = "submenu";
        item.children = SnapshotCefMenuModel(model->GetSubMenuAt(i), depth + 1);
        if (item.children.empty()) continue;
        break;
      default:
        continue;
    }
    out.push_back(std::move(item));
  }
  while (!out.empty() && out.back().type == "separator") {
    out.pop_back();
  }
  return out;
}

ContextMenuSize EstimateContextMenuSize(const std::vector<ChromeContextMenuItem>& items,
                                          int sub_size_px,
                                          bool has_back_header) {
  size_t item_count = 0;
  size_t sep_count = 0;
  size_t max_chars = has_back_header ? 14 : 0;
  for (const auto& it : items) {
    if (it.type == "separator") {
      ++sep_count;
    } else {
      ++item_count;
      size_t chars = it.label.size();
      if (!it.accel.empty()) chars += it.accel.size() + 3;
      if (it.type == "submenu") chars += 3;
      max_chars = std::max(max_chars, chars);
    }
  }
  const ContextMenuDimensions d =
      EstimateContextMenuDimensions(item_count, sep_count, max_chars, sub_size_px, has_back_header);
  return {d.width, d.height};
}

static void AppendContextMenuItemsJson(std::ostringstream& o,
                                       const std::vector<ChromeContextMenuItem>& items) {
  o << "[";
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& it = items[i];
    if (i) o << ",";
    o << "{\"type\":\"" << JsonEscape(it.type) << "\""
      << ",\"id\":" << it.command_id
      << ",\"label\":\"" << JsonEscape(it.label) << "\""
      << ",\"accel\":\"" << JsonEscape(it.accel) << "\""
      << ",\"enabled\":" << (it.enabled ? "true" : "false")
      << ",\"checked\":" << (it.checked ? "true" : "false")
      << ",\"children\":";
    AppendContextMenuItemsJson(o, it.children);
    o << "}";
  }
  o << "]";
}

std::string SerializeContextMenuPayloadJson(
    uint64_t seq,
    const std::vector<ChromeContextMenuItem>& items,
    const std::string& accent,
    const std::string& font_family,
    int font_size_px,
    int sub_size_px,
    int badge_size_px) {
  std::ostringstream o;
  o << "{\"seq\":" << seq
    << ",\"accent\":\"" << JsonEscape(SanitizeHexColor(accent, "#0078d4")) << "\""
    << ",\"font\":\"" << JsonEscape(font_family.empty() ? "Fira Code" : font_family) << "\""
    << ",\"font_size\":" << std::clamp(font_size_px, 11, 20)
    << ",\"sub_size\":" << std::clamp(sub_size_px, 10, 18)
    << ",\"badge_size\":" << std::clamp(badge_size_px, 9, 16)
    << ",\"items\":";
  AppendContextMenuItemsJson(o, items);
  o << "}";
  return o.str();
}

void ChromeStateStore::Update(const ChromeStateSnapshot& snapshot) {
  std::lock_guard<std::mutex> lock(mu_);
  state_ = snapshot;
}

ChromeStateSnapshot ChromeStateStore::Snapshot() const {
  std::lock_guard<std::mutex> lock(mu_);
  return state_;
}

std::string ChromeStateStore::RenderThemeCss() const {
  ChromeStateSnapshot s = Snapshot();
  std::string accent = s.private_mode ? "#b146c2" :
                       (!s.profile_accent.empty() ? s.profile_accent : s.accent_color);
  accent = SanitizeHexColor(accent, "#0078d4");
  const std::string theme_accent = SanitizeHexColor(s.accent_color, "#0078d4");
  std::string font = s.ui_font_family.empty() ? "Fira Code" : s.ui_font_family;

  std::ostringstream css;
  css << ":root {\n"
      << "  --metro-accent: " << accent << ";\n"
      << "  --metro-theme-accent: " << theme_accent << ";\n"
      << "  --metro-surface-0: #111111;\n"
      << "  --metro-surface-1: #141414;\n"
      << "  --metro-surface-2: #181818;\n"
      << "  --metro-surface-3: #1a1a1a;\n"
      << "  --metro-surface-4: #222222;\n"
      << "  --metro-border: #2b2b2b;\n"
      << "  --metro-border-strong: #3c3c3c;\n"
      << "  --metro-fg: #ececec;\n"
      << "  --metro-fg-dim: #9a9a9a;\n"
      << "  --metro-success: #2ea043;\n"
      << "  --metro-warning: #d97706;\n"
      << "  --metro-urgent: #e81123;\n"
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
      << "  background: var(--metro-surface-1);\n"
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
      << "::-webkit-scrollbar-thumb { background: #333333; }\n"
      << "::-webkit-scrollbar-thumb:hover { background: var(--metro-accent); }\n";
  return css.str();
}

std::string ChromeStateStore::SnapshotJson(ChromeJsonScope scope) const {
  ChromeStateSnapshot s = Snapshot();
  std::ostringstream o;
  o << "{";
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
  o << "\"icon_size_px\":" << s.icon_size_px << ",";

  if (scope == ChromeJsonScope::RAIL) {
    o << "\"rail_mode\":" << s.rail_mode << ",";
    o << "\"rail_side\":" << s.rail_side << ",";
    o << "\"rail_hover_open\":" << (s.rail_hover_open ? "true" : "false") << ",";
    o << "\"rail_width_px\":" << s.rail_width_px << ",";
    o << "\"show_tab_domains\":" << (s.show_tab_domains ? "true" : "false") << ",";
    o << "\"closed_tab_count\":" << s.closed_tab_count << ",";
    o << "\"tabs\":[";
    for (size_t i = 0; i < s.tabs.size(); ++i) {
      const auto& t = s.tabs[i];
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
    o << "],\"collapsed_groups\":[";
    for (size_t i = 0; i < s.collapsed_groups.size(); ++i) {
      if (i) o << ",";
      o << "\"" << JsonEscape(s.collapsed_groups[i]) << "\"";
    }
    o << "]}";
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
  o << "\"install_draft\":{"
    << "\"name\":\"" << JsonEscape(s.install_draft.name) << "\""
    << ",\"already_installed\":" << (s.install_draft.already_installed ? "true" : "false");

  if (scope == ChromeJsonScope::TOPBAR) {
    o << "},\"ac_count\":" << s.autocomplete.size() << ",\"media_streams\":[";
    for (size_t i = 0; i < s.media_streams.size(); ++i) {
      if (i) o << ",";
      o << "{}";
    }
    o << "],\"downloads\":[";
    for (size_t i = 0; i < s.downloads.size(); ++i) {
      const auto& d = s.downloads[i];
      if (i) o << ",";
      o << "{\"in_progress\":" << (d.in_progress ? "true" : "false")
        << ",\"percent\":" << d.percent << "}";
    }
    o << "]}";
    return o.str();
  }

  o << ",\"start_url\":\"" << JsonEscape(s.install_draft.start_url) << "\""
    << ",\"scope\":\"" << JsonEscape(s.install_draft.scope) << "\""
    << ",\"theme_color\":\"" << JsonEscape(s.install_draft.theme_color) << "\""
    << ",\"icon_url\":\"" << JsonEscape(s.install_draft.icon_url) << "\""
    << ",\"manifest_url\":\"" << JsonEscape(s.install_draft.manifest_url) << "\""
    << ",\"existing_id\":\"" << JsonEscape(s.install_draft.existing_id) << "\"},";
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

  o << "\"tabs\":[";
  for (size_t i = 0; i < s.tabs.size(); ++i) {
    const auto& t = s.tabs[i];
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
  o << "],";

  o << "\"collapsed_groups\":[";
  for (size_t i = 0; i < s.collapsed_groups.size(); ++i) {
    if (i) o << ",";
    o << "\"" << JsonEscape(s.collapsed_groups[i]) << "\"";
  }
  o << "],";

  o << "\"download_dir\":\"" << JsonEscape(s.download_dir) << "\",";
  o << "\"downloads_filter\":\"" << JsonEscape(s.downloads_filter) << "\",";
  o << "\"downloads_search_query\":\"" << JsonEscape(s.downloads_search_query) << "\",";
  o << "\"downloads\":[";
  for (size_t i = 0; i < s.downloads.size(); ++i) {
    const auto& d = s.downloads[i];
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
  o << "],";

  o << "\"media_streams\":[";
  for (size_t i = 0; i < s.media_streams.size(); ++i) {
    const auto& m = s.media_streams[i];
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
  o << "],";

  o << "\"profiles\":[";
  for (size_t i = 0; i < s.profiles.size(); ++i) {
    const auto& p = s.profiles[i];
    if (i) o << ",";
    o << "{\"id\":\"" << JsonEscape(p.id) << "\""
      << ",\"name\":\"" << JsonEscape(p.name) << "\""
      << ",\"icon\":\"" << JsonEscape(p.icon) << "\""
      << ",\"accent_color\":\"" << JsonEscape(p.accent_color) << "\""
      << ",\"active\":" << (p.active ? "true" : "false") << "}";
  }
  o << "],";

  o << "\"autocomplete\":[";
  for (size_t i = 0; i < s.autocomplete.size(); ++i) {
    const auto& a = s.autocomplete[i];
    if (i) o << ",";
    o << "{\"kind\":\"" << JsonEscape(a.kind) << "\""
      << ",\"label\":\"" << JsonEscape(a.label) << "\""
      << ",\"sublabel\":\"" << JsonEscape(a.sublabel) << "\""
      << ",\"action\":\"" << JsonEscape(a.action) << "\""
      << ",\"payload\":\"" << JsonEscape(a.payload) << "\""
      << ",\"tab_id\":" << a.tab_id << "}";
  }
  o << "],";

  o << "\"palette_results\":[";
  for (size_t i = 0; i < s.palette_results.size(); ++i) {
    const auto& p = s.palette_results[i];
    if (i) o << ",";
    o << "{\"kind\":\"" << JsonEscape(p.kind) << "\""
      << ",\"label\":\"" << JsonEscape(p.label) << "\""
      << ",\"sublabel\":\"" << JsonEscape(p.sublabel) << "\""
      << ",\"action\":\"" << JsonEscape(p.action) << "\""
      << ",\"payload\":\"" << JsonEscape(p.payload) << "\""
      << ",\"tab_id\":" << p.tab_id << "}";
  }
  o << "],";

  o << "\"filter_lists\":[";
  for (size_t i = 0; i < s.filter_lists.size(); ++i) {
    const auto& f = s.filter_lists[i];
    if (i) o << ",";
    o << "{\"id\":\"" << JsonEscape(f.id) << "\""
      << ",\"name\":\"" << JsonEscape(f.name) << "\""
      << ",\"enabled\":" << (f.enabled ? "true" : "false")
      << ",\"rule_count\":" << f.rule_count << "}";
  }
  o << "],";

  o << "\"active_bookmark\":{"
    << "\"uuid\":\"" << JsonEscape(s.active_bookmark.uuid) << "\""
    << ",\"title\":\"" << JsonEscape(s.active_bookmark.title) << "\""
    << ",\"url\":\"" << JsonEscape(s.active_bookmark.url) << "\""
    << ",\"folder\":\"" << JsonEscape(s.active_bookmark.folder) << "\"},";

  o << "\"bookmark_folders\":[";
  for (size_t i = 0; i < s.bookmark_folders.size(); ++i) {
    if (i) o << ",";
    o << "\"" << JsonEscape(s.bookmark_folders[i]) << "\"";
  }
  o << "],";

  o << "\"active_permission\":{"
    << "\"req_id\":" << s.active_permission.req_id
    << ",\"origin\":\"" << JsonEscape(s.active_permission.origin) << "\""
    << ",\"label\":\"" << JsonEscape(s.active_permission.label) << "\""
    << ",\"perm_key\":\"" << JsonEscape(s.active_permission.perm_key) << "\"},";

  o << "\"active_js_dialog\":{"
    << "\"req_id\":" << s.active_js_dialog.req_id
    << ",\"kind\":\"" << JsonEscape(s.active_js_dialog.kind) << "\""
    << ",\"origin\":\"" << JsonEscape(s.active_js_dialog.origin) << "\""
    << ",\"message\":\"" << JsonEscape(s.active_js_dialog.message) << "\""
    << ",\"default_prompt\":\"" << JsonEscape(s.active_js_dialog.default_prompt) << "\""
    << ",\"is_reload\":" << (s.active_js_dialog.is_reload ? "true" : "false") << "},";

  o << "\"active_auth_dialog\":{"
    << "\"req_id\":" << s.active_auth_dialog.req_id
    << ",\"is_proxy\":" << (s.active_auth_dialog.is_proxy ? "true" : "false")
    << ",\"host\":\"" << JsonEscape(s.active_auth_dialog.host) << "\""
    << ",\"port\":" << s.active_auth_dialog.port
    << ",\"realm\":\"" << JsonEscape(s.active_auth_dialog.realm) << "\""
    << ",\"scheme\":\"" << JsonEscape(s.active_auth_dialog.scheme) << "\"},";

  o << "\"active_cert_error\":{"
    << "\"req_id\":" << s.active_cert_error.req_id
    << ",\"error_code\":" << s.active_cert_error.error_code
    << ",\"error_label\":\"" << JsonEscape(s.active_cert_error.error_label) << "\""
    << ",\"host\":\"" << JsonEscape(s.active_cert_error.host) << "\""
    << ",\"url\":\"" << JsonEscape(s.active_cert_error.url) << "\"},";

  o << "\"active_ext_proto\":{"
    << "\"req_id\":" << s.active_ext_proto.req_id
    << ",\"scheme\":\"" << JsonEscape(s.active_ext_proto.scheme) << "\""
    << ",\"url\":\"" << JsonEscape(s.active_ext_proto.url) << "\"},";

  o << "\"active_unresponsive\":{"
    << "\"tab_id\":" << s.active_unresponsive.tab_id
    << ",\"title\":\"" << JsonEscape(s.active_unresponsive.title) << "\""
    << ",\"url\":\"" << JsonEscape(s.active_unresponsive.url) << "\"},";

  o << "\"saved_permissions\":[";
  for (size_t i = 0; i < s.saved_permissions.size(); ++i) {
    const auto& sp = s.saved_permissions[i];
    if (i) o << ",";
    o << "{\"origin\":\"" << JsonEscape(sp.origin) << "\""
      << ",\"perm_key\":\"" << JsonEscape(sp.perm_key) << "\""
      << ",\"label\":\"" << JsonEscape(sp.label) << "\""
      << ",\"allow\":" << (sp.allow ? "true" : "false") << "}";
  }
  o << "],";

  o << "\"webapps\":[";
  for (size_t i = 0; i < s.webapps.size(); ++i) {
    const auto& wa = s.webapps[i];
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

bool ChromeStateStore::RenderChromeAsset(const std::string& url,
                                         std::string* out_body,
                                         std::string* out_mime) const {
  std::string path, query;
  ExtractPathAndQuery(url, &path, &query);
  if (path == "ui/theme.css") {
    *out_mime = "text/css";
    *out_body = RenderThemeCss();
    return true;
  }
  if (path == "ui/topbar.html") {
    *out_mime = "text/html";
    *out_body = kTopbarHtml;
    return true;
  }
  if (path == "ui/rail.html") {
    *out_mime = "text/html";
    *out_body = kRailHtml;
    return true;
  }
  if (path == "ui/perm.html") {
    *out_mime = "text/html";
    *out_body = kPermHtml;
    return true;
  }
  if (path == "ui/ac.html") {
    *out_mime = "text/html";
    *out_body = kAcHtml;
    return true;
  }
  if (path == "ui/overlay.html") {
    *out_mime = "text/html";
    *out_body = kOverlayHtml;
    return true;
  }
  if (path == "ui/ctxmenu.html") {
    *out_mime = "text/html";
    *out_body = kCtxMenuHtml;
    return true;
  }
  if (path == "ui/state.json") {
    *out_mime = "application/json";
    *out_body = SnapshotJson();
    return true;
  }
  return false;
}

class MemoryResourceHandler : public CefResourceHandler {
public:
  MemoryResourceHandler(std::shared_ptr<ChromeStateStore> store, bool is_chrome_ui)
      : store_(std::move(store)), is_chrome_ui_(is_chrome_ui) {}

  bool Open(CefRefPtr<CefRequest> request,
            bool& handle_request,
            CefRefPtr<CefCallback> callback) override {
    handle_request = true;
    const std::string url = request->GetURL().ToString();
    if (!store_) {
      status_code_ = 503;
      mime_ = "text/plain";
      data_ = "Unavailable";
      offset_ = 0;
      return true;
    }
    bool ok = is_chrome_ui_
                  ? store_->RenderChromeAsset(url, &data_, &mime_)
                  : store_->RenderKajoPage(url, &data_, &mime_);
    if (!ok) {
      status_code_ = 404;
      mime_ = "text/plain";
      data_ = "Not found: " + url;
    } else {
      status_code_ = 200;
    }
    offset_ = 0;
    return true;
  }

  void GetResponseHeaders(CefRefPtr<CefResponse> response,
                          int64_t& response_length,
                          CefString& redirectUrl) override {
    response->SetStatus(status_code_);
    response->SetMimeType(mime_);
    response->SetCharset("utf-8");
    CefResponse::HeaderMap hdrs;
    hdrs.emplace("Cache-Control", "no-store");
    hdrs.emplace("X-Content-Type-Options", "nosniff");
    if (is_chrome_ui_) {
      hdrs.emplace("Content-Security-Policy",
                   "default-src 'self' 'unsafe-inline'; "
                   "img-src * data: blob:; "
                   "style-src 'self' 'unsafe-inline'; "
                   "script-src 'self' 'unsafe-inline';");
    } else {
      hdrs.emplace("Content-Security-Policy",
                   "default-src 'none'; "
                   "style-src 'unsafe-inline'; "
                   "script-src 'unsafe-inline'; "
                   "img-src data:; "
                   "form-action kajo:;");
    }
    response->SetHeaderMap(hdrs);
    response_length = static_cast<int64_t>(data_.size());
  }

  bool Read(void* data_out,
            int bytes_to_read,
            int& bytes_read,
            CefRefPtr<CefResourceReadCallback> callback) override {
    if (offset_ >= data_.size()) {
      bytes_read = 0;
      return false;
    }
    size_t avail = data_.size() - offset_;
    size_t take = std::min(avail, static_cast<size_t>(bytes_to_read));
    memcpy(data_out, data_.data() + offset_, take);
    offset_ += take;
    bytes_read = static_cast<int>(take);
    return true;
  }

  void Cancel() override {}

private:
  std::shared_ptr<ChromeStateStore> store_;
  bool is_chrome_ui_;
  std::string data_;
  std::string mime_ = "text/html";
  int status_code_ = 200;
  size_t offset_ = 0;

  IMPLEMENT_REFCOUNTING(MemoryResourceHandler);
};

class KajoSchemeHandlerFactory : public CefSchemeHandlerFactory {
public:
  KajoSchemeHandlerFactory(std::shared_ptr<ChromeStateStore> store, bool is_chrome_ui)
      : store_(std::move(store)), is_chrome_ui_(is_chrome_ui) {}

  CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser> browser,
                                       CefRefPtr<CefFrame> frame,
                                       const CefString& scheme_name,
                                       CefRefPtr<CefRequest> request) override {
    return new MemoryResourceHandler(store_, is_chrome_ui_);
  }

private:
  std::shared_ptr<ChromeStateStore> store_;
  bool is_chrome_ui_;

  IMPLEMENT_REFCOUNTING(KajoSchemeHandlerFactory);
};

void RegisterKajoSchemeHandlers(CefRefPtr<CefRequestContext> ctx,
                                std::shared_ptr<ChromeStateStore> store) {
  if (!ctx || !store) return;
  ctx->RegisterSchemeHandlerFactory("kajo-chrome", "", new KajoSchemeHandlerFactory(store, true));
  ctx->RegisterSchemeHandlerFactory("kajo", "", new KajoSchemeHandlerFactory(store, false));
}

void RegisterKajoCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) {
  registrar->AddCustomScheme(
      "kajo-chrome",
      CEF_SCHEME_OPTION_STANDARD |
      CEF_SCHEME_OPTION_SECURE |
      CEF_SCHEME_OPTION_CORS_ENABLED |
      CEF_SCHEME_OPTION_FETCH_ENABLED |
      CEF_SCHEME_OPTION_DISPLAY_ISOLATED);
  registrar->AddCustomScheme(
      "kajo",
      CEF_SCHEME_OPTION_STANDARD |
      CEF_SCHEME_OPTION_SECURE |
      CEF_SCHEME_OPTION_DISPLAY_ISOLATED);
}

}  // namespace kajo_web
