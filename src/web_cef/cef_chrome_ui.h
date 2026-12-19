#ifndef KAJO_WEB_CEF_CHROME_UI_H
#define KAJO_WEB_CEF_CHROME_UI_H

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "include/cef_menu_model.h"
#include "include/cef_scheme.h"

namespace kajo_web {

template <typename T>
inline std::shared_ptr<const std::vector<T>> EmptySharedVec() {
  static const auto kEmpty = std::make_shared<const std::vector<T>>();
  return kEmpty;
}

struct ChromeContextMenuItem {
  std::string type; /* "command", "check", "radio", "separator", "submenu" */
  int command_id = 0;
  std::string label;
  std::string accel;
  bool enabled = true;
  bool checked = false;
  std::vector<ChromeContextMenuItem> children;
};

struct ChromeTabView {
  uint64_t id = 0;
  std::string title;
  std::string url;
  std::string domain;
  std::string group;
  std::string favicon_url;
  bool pinned = false;
  bool active = false;
  bool loading = false;
  bool audible = false;
  bool muted = false;
  bool suspended = false;
  int64_t blocked_count = 0;
};

struct ChromeDownloadView {
  uint32_t id = 0;
  int64_t db_id = 0;
  std::string filename;
  std::string url;
  std::string full_path;
  int percent = 0;
  int64_t received_bytes = 0;
  int64_t total_bytes = 0;
  int64_t current_speed = 0;
  int64_t updated_at_ms = 0;
  bool in_progress = false;
  bool complete = false;
  bool canceled = false;
  bool paused = false;
  std::string error_message;
};

struct ChromeMediaView {
  std::string kind;
  std::string label;
  std::string uri;
  std::string mime_type;
  std::string referer;
  std::string origin;
  std::string user_agent;
  std::string audio_uri;
  std::string subtitle_uri;
  std::string audio_lang;
  std::string codecs;
  std::string group_id;
  std::string rep_id;
  std::string suggested_filename;
  std::map<std::string, std::string> headers;
  int64_t size_bytes = 0;
  int width = 0;
  int height = 0;
  int64_t bandwidth = 0;
  double duration_sec = 0.0;
  bool has_drm = false;
  bool is_audio_only = false;
  std::string source = "sniff";
  std::string ytdlp_format_id;
};

struct ChromeBookmarkView {
  std::string uuid;
  std::string title;
  std::string url;
  std::string folder;
};

struct ChromeHistoryView {
  std::string title;
  std::string url;
  int visit_count = 0;
  int64_t last_visit_ms = 0;
};

struct ChromeProfileView {
  std::string id;
  std::string name;
  std::string icon;
  std::string accent_color;
  bool active = false;
};

struct ChromeSuggestionView {
  std::string kind; /* "tab", "bookmark", "history", "search", "command" */
  std::string label;
  std::string sublabel;
  std::string action;
  std::string payload;
  uint64_t tab_id = 0;
};

struct ChromeFilterListView {
  std::string id;
  std::string name;
  std::string url;
  bool enabled = true;
  size_t rule_count = 0;
};

struct ChromePermissionView {
  uint64_t req_id = 0;
  std::string origin;
  std::string label;
  std::string perm_key;
};

struct ChromeJsDialogView {
  uint64_t req_id = 0;
  std::string kind; /* "alert", "confirm", "prompt", "beforeunload" */
  std::string origin;
  std::string message;
  std::string default_prompt;
  bool is_reload = false;
};

struct ChromeAuthDialogView {
  uint64_t req_id = 0;
  bool is_proxy = false;
  std::string host;
  int port = 0;
  std::string realm;
  std::string scheme;
};

struct ChromeCertErrorView {
  uint64_t req_id = 0;
  int error_code = 0;
  std::string error_label;
  std::string host;
  std::string url;
};

struct ChromeExtProtocolView {
  uint64_t req_id = 0;
  std::string scheme;
  std::string url;
};

struct ChromeUnresponsiveView {
  uint64_t tab_id = 0;
  std::string title;
  std::string url;
};

struct ChromeSavedPermissionView {
  std::string origin;
  std::string perm_key;
  std::string label;
  bool allow = false;
};

struct ChromeWebAppView {
  std::string id;
  std::string name;
  std::string start_url;
  std::string scope;
  std::string theme_color;
  std::string icon_url;
  std::string icon_path;
  std::string desktop_id;
  std::string wayland_app_id;
  int64_t last_launched_epoch = 0;
};

struct ChromeInstallAppDraft {
  std::string name;
  std::string start_url;
  std::string scope;
  std::string theme_color;
  std::string icon_url;
  std::string manifest_url;
  bool already_installed = false;
  std::string existing_id;
};

struct ChromeStateSnapshot {
  /* Window & layout state */
  bool private_mode = false;
  bool is_maximized = false;
  int rail_mode = 2; /* 0=autohide, 1=compact, 2=pinned */
  int rail_side = 0; /* 0=left, 1=right */
  bool rail_hover_open = false;
  int rail_width_px = 240;
  int topbar_mode = 0; /* 0=always, 1=autohide */
  bool topbar_hover_open = false;
  bool profile_border_accent = true;
  bool show_tab_domains = true;
  bool ac_visible = false;
  int ac_selected_idx = -1;
  int closed_tab_count = 0;
  std::string overlay_mode; /* "", "palette", "find", "adblock", "media", "downloads", "profiles", "bookmark" */

  /* Theme tokens */
  std::string accent_color = "#0078d4";
  std::string profile_accent = "#0078d4";
  std::string profile_id = "default";
  std::string profile_name = "DEFAULT";
  std::string profile_icon = "🌐";
  std::string ui_font_family = "Fira Code";
  int ui_font_size_px = 14;
  int heading_size_px = 13;
  int sub_size_px = 12;
  int badge_size_px = 11;
  int topbar_height_px = 42;
  int control_height_px = 30;
  int icon_size_px = 16;

  /* Active tab */
  uint64_t active_tab_id = 0;
  std::string active_url = "kajo://newtab";
  std::string active_title = "New Tab";
  std::string active_host;
  bool can_go_back = false;
  bool can_go_forward = false;
  bool is_loading = false;
  bool is_bookmarked = false;
  int active_tab_color_scheme = 0; /* 0=auto, 1=light, 2=dark */
  bool default_color_scheme_dark = true;
  int zoom_pct = 100;
  int default_zoom_pct = 100;

  /* Adblock & HW accel telemetry */
  bool adblock_enabled = true;
  bool host_paused = false;
  int64_t tab_blocked = 0;
  int64_t total_blocked = 0;
  size_t baseline_rules = 0;
  size_t adblock_rules = 0;
  size_t paused_hosts = 0;
  bool filter_update_busy = false;
  std::string filter_update_status;
  bool hw_accel_enabled = true;
  bool widevine_available = false;
  bool ffmpeg_available = false;
  bool yt_dlp_available = false;
  bool ytdlp_probing = false;
  std::string ytdlp_probe_error;
  std::string widevine_path;
  std::string user_agent;

  /* Find state */
  std::string find_query;
  int find_active = 0;
  int find_count = 0;
  bool find_match_case = false;

  /* Collections */
  std::vector<ChromeTabView> tabs;
  std::vector<std::string> collapsed_groups;
  bool downloads_unseen_complete = false;
  std::string download_dir;
  std::string downloads_filter;
  std::string downloads_search_query;
  std::shared_ptr<const std::vector<ChromeDownloadView>> downloads =
      EmptySharedVec<ChromeDownloadView>();
  std::vector<ChromeMediaView> media_streams;
  std::shared_ptr<const std::vector<ChromeBookmarkView>> bookmarks =
      EmptySharedVec<ChromeBookmarkView>();
  ChromeBookmarkView active_bookmark;
  std::shared_ptr<const std::vector<std::string>> bookmark_folders =
      EmptySharedVec<std::string>();
  ChromePermissionView active_permission;
  ChromeJsDialogView active_js_dialog;
  ChromeAuthDialogView active_auth_dialog;
  ChromeCertErrorView active_cert_error;
  ChromeExtProtocolView active_ext_proto;
  ChromeUnresponsiveView active_unresponsive;
  std::shared_ptr<const std::vector<ChromeSavedPermissionView>> saved_permissions =
      EmptySharedVec<ChromeSavedPermissionView>();
  ChromeInstallAppDraft install_draft;
  std::shared_ptr<const std::vector<ChromeWebAppView>> webapps =
      EmptySharedVec<ChromeWebAppView>();
  std::shared_ptr<const std::vector<ChromeHistoryView>> recent_history =
      EmptySharedVec<ChromeHistoryView>();
  std::vector<ChromeHistoryView> history_query_results;
  std::string history_search_query;
  std::vector<ChromeProfileView> profiles;
  std::vector<ChromeSuggestionView> autocomplete;
  std::vector<ChromeSuggestionView> palette_results;
  std::vector<std::string> allowlist_hosts;
  std::vector<ChromeFilterListView> filter_lists;
};

enum class ChromeJsonScope {
  FULL = 0,
  TOPBAR = 1,
  RAIL = 2,
  INFOBAR = 3,
  AC = 4,
  OVERLAY = 5,
  DOWNLOADS = 6,
};

/* Precomputed immutable bookmark collections + O(1) URI lookup index. */
struct BookmarkCacheIndex {
  std::shared_ptr<const std::vector<ChromeBookmarkView>> bookmarks =
      EmptySharedVec<ChromeBookmarkView>();
  std::shared_ptr<const std::vector<std::string>> folders =
      EmptySharedVec<std::string>();
  std::unordered_map<std::string, size_t> uri_to_index;
};

BookmarkCacheIndex BuildBookmarkCacheIndex(std::vector<ChromeBookmarkView> bookmarks);

/* Attaches shared bookmark collections and resolves active_url in O(1). */
void ApplyBookmarkIndexToSnapshot(const BookmarkCacheIndex& index,
                                  ChromeStateSnapshot* snapshot);

/* Populates snapshot->bookmarks, bookmark_folders, is_bookmarked, and
 * active_bookmark from an in-memory bookmark list without touching SQLite. */
void ApplyBookmarkCacheToSnapshot(const std::vector<ChromeBookmarkView>& cached_bookmarks,
                                  ChromeStateSnapshot* snapshot);

constexpr size_t kMaxRetainedFinishedDownloads = 100;

/* Keeps all in_progress downloads and caps finished (complete/canceled)
 * entries at |max_finished|, preserving newest-first order. */
void TrimRetainedDownloads(std::vector<ChromeDownloadView>* downloads,
                           size_t max_finished = kMaxRetainedFinishedDownloads);

/* Serializes |snapshot| for |scope| directly without copying ChromeStateSnapshot. */
std::string SerializeSnapshotJson(const ChromeStateSnapshot& snapshot,
                                  ChromeJsonScope scope = ChromeJsonScope::FULL);

/* Thread-safe store shared between TID_UI (writers) and TID_IO (scheme readers). */
class ChromeStateStore {
public:
  void Update(const ChromeStateSnapshot& snapshot);
  void Update(std::shared_ptr<const ChromeStateSnapshot> snapshot);
  ChromeStateSnapshot Snapshot() const;
  std::shared_ptr<const ChromeStateSnapshot> SnapshotPtr() const;
  std::string SnapshotJson(ChromeJsonScope scope = ChromeJsonScope::FULL) const;
  std::string RenderThemeCss() const;
  bool RenderKajoPage(const std::string& url,
                      std::string* out_body,
                      std::string* out_mime) const;
  bool RenderChromeAsset(const std::string& url,
                         std::string* out_body,
                         std::string* out_mime) const;

private:
  mutable std::mutex mu_;
  std::shared_ptr<const ChromeStateSnapshot> state_ = std::make_shared<ChromeStateSnapshot>();
};

std::string JsonEscape(const std::string& s);
std::string HtmlEscape(const std::string& s);

struct ContextMenuSize {
  int width = 224;
  int height = 36;
};

std::vector<ChromeContextMenuItem> SnapshotCefMenuModel(CefRefPtr<CefMenuModel> model,
                                                        int depth = 0);
ContextMenuSize EstimateContextMenuSize(const std::vector<ChromeContextMenuItem>& items,
                                          int sub_size_px,
                                          bool has_back_header = false);
std::string SerializeContextMenuPayloadJson(
    uint64_t seq,
    const std::vector<ChromeContextMenuItem>& items,
    const std::string& accent,
    const std::string& font_family,
    int font_size_px,
    int sub_size_px,
    int badge_size_px);

/* Registers kajo-chrome:// and kajo:// scheme handlers on a request context. */
void RegisterKajoSchemeHandlers(CefRefPtr<CefRequestContext> ctx,
                                std::shared_ptr<ChromeStateStore> store);

/* Builds custom scheme privileges for CefApp::OnRegisterCustomSchemes. */
void RegisterKajoCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar);

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_CHROME_UI_H
