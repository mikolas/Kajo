#include "web_cef/cef_window.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>

#include "common/spawn_detached.h"
#include "compositor/compositor.h"
#include "config/kajo_config_store.h"
#include "include/cef_app.h"
#include "include/cef_cookie.h"
#include "include/cef_request.h"
#include "include/cef_task.h"
#include "include/cef_urlrequest.h"
#include "include/wrapper/cef_helpers.h"
#include "web/web_media_sniff_core.h"
#include "web/web_sync_merge.h"
#include "web_cef/cef_clipboard.h"
#include "web_cef/cef_host_coord.h"
#include "web_cef/cef_media_net.h"
#include "web_cef/cef_site_util.h"

#include "web_cef/cef_window_internal.h"

namespace kajo_web {

KajoBrowserWindow::TabEntry* KajoBrowserWindow::FindEntry(uint64_t tab_id) {
  auto it = tabs_.find(tab_id);
  return (it == tabs_.end()) ? nullptr : &it->second;
}

KajoBrowserWindow::TabEntry* KajoBrowserWindow::ActiveEntry() {
  return model_ ? FindEntry(model_->active_id) : nullptr;
}

void KajoBrowserWindow::PersistSession() {
  if (!cfg_.private_mode && storage_ && model_) {
    web_storage_save_session(storage_, model_);
  }
}

void KajoBrowserWindow::PushStateToChrome() {
  if (closing_ || push_pending_) return;
  push_pending_ = true;
  const uint64_t gen = ++push_gen_;
  CefRefPtr<KajoBrowserWindow> self(this);
  CefPostDelayedTask(TID_UI, new UiTask([self, gen]() {
    if (!self->closing_ && self->push_gen_ == gen) {
      self->push_pending_ = false;
      self->PushStateImmediate();
    }
  }), 30);
}

void KajoBrowserWindow::ScheduleBlockedBadgePush() {
  if (closing_ || blocked_push_pending_) return;
  blocked_push_pending_ = true;
  const uint64_t gen = ++blocked_push_gen_;
  CefRefPtr<KajoBrowserWindow> self(this);
  CefPostDelayedTask(TID_UI, new UiTask([self, gen]() {
    if (self->closing_ || self->blocked_push_gen_ != gen) return;
    self->blocked_push_pending_ = false;
    if (!self->window_active_ || !self->adblock_ || !self->model_ ||
        !self->topbar_browser_ || !self->topbar_browser_->GetMainFrame()) {
      return;
    }
    const int64_t tab_blocked =
        self->adblock_->GetBlockedCountForTab(static_cast<int>(self->model_->active_id));
    const int64_t total_blocked = self->adblock_->GetTotalBlockedCount();
    const std::string js = "window.__kajoSetBlocked && window.__kajoSetBlocked(" +
                           std::to_string(tab_blocked) + "," +
                           std::to_string(total_blocked) + ");";
    self->topbar_browser_->GetMainFrame()->ExecuteJavaScript(
        js, self->topbar_browser_->GetMainFrame()->GetURL(), 0);
  }), 300);
}

void KajoBrowserWindow::PushStateImmediate(bool force_overlays) {
  if (!store_ || !model_ || closing_) return;
  auto sp = std::make_shared<ChromeStateSnapshot>();
  ChromeStateSnapshot& s = *sp;
  s.private_mode = cfg_.private_mode;
  s.is_maximized = window_ ? window_->IsMaximized() : false;
  s.rail_mode = rail_mode_;
  s.rail_side = rail_side_;
  s.rail_hover_open = rail_hover_open_;
  s.rail_width_px = rail_width_px_;
  s.topbar_mode = topbar_mode_;
  s.topbar_hover_open = topbar_hover_open_ || topbar_focused_ || ac_visible_ || !overlay_mode_.empty();
  s.profile_border_accent = profile_border_accent_;
  s.show_tab_domains = show_tab_domains_;
  s.ac_visible = ac_visible_;
  s.ac_selected_idx = ac_selected_idx_;
  s.closed_tab_count = (model_ && model_->closed_stack) ? static_cast<int>(model_->closed_stack->len) : 0;
  s.overlay_mode = overlay_mode_;
  s.accent_color = accent_color_;
  s.profile_accent = profile_accent_;
  s.profile_id = cfg_.profile_id;
  s.profile_name = profile_name_;
  s.profile_icon = profile_icon_;
  const ChromeUiMetrics metrics = ComputeChromeUiMetrics(ui_font_size_px_);
  s.ui_font_family = ui_font_family_;
  s.ui_font_size_px = ui_font_size_px_;
  s.heading_size_px = heading_size_px_;
  s.sub_size_px = sub_size_px_;
  s.badge_size_px = badge_size_px_;
  s.topbar_height_px = metrics.topbar_height_px;
  s.control_height_px = metrics.control_height_px;
  s.icon_size_px = metrics.icon_size_px;
  s.hw_accel_enabled = cfg_.hw_accel_enabled;
  s.widevine_available = cfg_.widevine_available;
  s.ffmpeg_available = ffmpeg_available_;
  s.yt_dlp_available = yt_dlp_available_;
  s.widevine_path = cfg_.widevine_path;
  s.user_agent = cfg_.user_agent;
  s.find_query = find_query_;
  s.find_active = find_active_;
  s.find_count = find_count_;
  s.find_match_case = find_match_case_;
  s.filter_update_busy = filter_update_busy_;
  s.filter_update_status = filter_update_status_;

  KajoWebTabMeta* act = web_model_get_active(model_);
  TabEntry* act_e = ActiveEntry();
  if (act) {
    s.active_tab_id = act->id;
    s.active_url = act->uri ? act->uri : "";
    s.active_title = act->title ? act->title : "";
    g_autofree gchar* host = web_model_extract_host(s.active_url.c_str());
    s.active_host = host ? host : "";
    s.is_loading = act->loading;
  }
  s.default_color_scheme_dark =
      (ResolveWebColorSchemeVariant(color_scheme_, kajo_theme_is_light_) == CEF_COLOR_VARIANT_DARK);
  if (act_e) {
    s.can_go_back = act_e->can_go_back;
    s.can_go_forward = act_e->can_go_forward;
    s.media_streams = act_e->media;
    s.ytdlp_probing = act_e->ytdlp_probing;
    s.ytdlp_probe_error = act_e->ytdlp_probe_error;
    s.default_zoom_pct = default_zoom_pct_;
    s.active_tab_color_scheme = static_cast<int>(act_e->color_scheme_override);
    if (act_e->browser && act_e->browser->GetHost()) {
      double zl = act_e->browser->GetHost()->GetZoomLevel();
      s.zoom_pct = static_cast<int>(100.0 * pow(1.2, zl) + 0.5);
    }
  } else {
    s.default_zoom_pct = default_zoom_pct_;
  }

  if (adblock_) {
    s.adblock_enabled = adblock_->IsEnabled();
    s.host_paused = !s.active_url.empty() && adblock_->IsHostPaused(s.active_url);
    s.tab_blocked = adblock_->GetBlockedCountForTab(static_cast<int>(s.active_tab_id));
    s.total_blocked = adblock_->GetTotalBlockedCount();
    s.baseline_rules = adblock_->GetBaselineRuleCount();
    s.adblock_rules = adblock_->GetRuleCount();
    s.paused_hosts = adblock_->GetPausedHostCount();
    s.allowlist_hosts = adblock_->GetPausedHosts();
    for (const auto& sp : GetDefaultFilterListSpecs()) {
      ChromeFilterListView fl;
      fl.id = sp.slug;
      fl.name = sp.title;
      fl.url = sp.url;
      fl.rule_count = adblock_->GetRuleCountForList(sp.slug);
      fl.enabled = (fl.rule_count > 0);
      s.filter_lists.push_back(fl);
    }
  }

  for (guint i = 0; i < model_->tabs->len; ++i) {
    const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
    ChromeTabView tv;
    tv.id = t->id;
    tv.title = t->title ? t->title : "";
    tv.url = t->uri ? t->uri : "";
    g_autofree gchar* dom = web_model_extract_host(tv.url.c_str());
    tv.domain = dom ? dom : "";
    tv.group = t->group ? t->group : "";
    if (TabEntry* e = FindEntry(t->id); e && !e->favicon_url.empty()) {
      tv.favicon_url = e->favicon_url;
    } else if (t->favicon_url && t->favicon_url[0] != '\0') {
      tv.favicon_url = t->favicon_url;
    } else {
      tv.favicon_url = DeriveOriginFaviconFallback(tv.url);
    }
    tv.pinned = t->pinned;
    tv.active = (t->id == model_->active_id);
    tv.loading = t->loading;
    tv.audible = t->audible;
    tv.muted = t->muted;
    tv.suspended = t->suspended;
    tv.blocked_count = adblock_ ? adblock_->GetBlockedCountForTab(static_cast<int>(t->id)) : 0;
    s.tabs.push_back(tv);
  }

  if (model_->collapsed_grps) {
    GHashTableIter it;
    gpointer k = nullptr, v = nullptr;
    g_hash_table_iter_init(&it, model_->collapsed_grps);
    while (g_hash_table_iter_next(&it, &k, &v)) {
      if (k) s.collapsed_groups.emplace_back(static_cast<const char*>(k));
    }
  }

  if (profiles_ && profiles_->profiles) {
    for (guint i = 0; i < profiles_->profiles->len; ++i) {
      const auto* p = static_cast<const KajoWebProfileInfo*>(g_ptr_array_index(profiles_->profiles, i));
      ChromeProfileView pv;
      pv.id = p->id ? p->id : "default";
      pv.name = p->name ? p->name : "DEFAULT";
      pv.icon = p->icon ? p->icon : "🌐";
      pv.accent_color = p->accent_color ? p->accent_color : "#0078d4";
      pv.active = (pv.id == cfg_.profile_id);
      s.profiles.push_back(pv);
    }
  }

  s.bookmarks = cached_bookmarks_ ? cached_bookmarks_ : EmptySharedVec<ChromeBookmarkView>();
  s.bookmark_folders =
      cached_bookmark_folders_ ? cached_bookmark_folders_ : EmptySharedVec<std::string>();
  s.is_bookmarked = false;
  s.active_bookmark = ChromeBookmarkView{};
  if (!s.active_url.empty() && cached_bookmarks_) {
    const auto bm_it = cached_bookmark_uris_.find(s.active_url);
    if (bm_it != cached_bookmark_uris_.end() && bm_it->second < cached_bookmarks_->size()) {
      s.is_bookmarked = true;
      s.active_bookmark = (*cached_bookmarks_)[bm_it->second];
    }
  }
  if (!pending_permissions_.empty()) {
    const auto& p = pending_permissions_.front();
    s.active_permission = {p.req_id, p.origin, p.label, p.perm_key};
  }
  if (const PendingJsDialog* dlg = ActiveTabJsDialog()) {
    s.active_js_dialog.req_id = dlg->req_id;
    s.active_js_dialog.kind = dlg->kind;
    s.active_js_dialog.origin = dlg->origin;
    s.active_js_dialog.message = dlg->message;
    s.active_js_dialog.default_prompt = dlg->default_prompt;
    s.active_js_dialog.is_reload = dlg->is_reload;
  }
  if (const PendingAuthReq* auth = ActiveTabAuthReq()) {
    s.active_auth_dialog.req_id = auth->req_id;
    s.active_auth_dialog.is_proxy = auth->is_proxy;
    s.active_auth_dialog.host = auth->host;
    s.active_auth_dialog.port = auth->port;
    s.active_auth_dialog.realm = auth->realm;
    s.active_auth_dialog.scheme = auth->scheme;
  }
  if (const PendingCertError* ce = ActiveTabCertError()) {
    s.active_cert_error.req_id = ce->req_id;
    s.active_cert_error.error_code = ce->error_code;
    s.active_cert_error.error_label = ce->error_label;
    s.active_cert_error.host = ce->host;
    s.active_cert_error.url = ce->url;
  }
  if (const PendingExtProtocol* ep = ActiveTabExtProtocol()) {
    s.active_ext_proto.req_id = ep->req_id;
    s.active_ext_proto.scheme = ep->scheme;
    s.active_ext_proto.url = ep->url;
  }
  if (act && unresponsive_tabs_.count(act->id) > 0) {
    s.active_unresponsive.tab_id = act->id;
    s.active_unresponsive.title = act->title ? act->title : "";
    s.active_unresponsive.url = act->uri ? act->uri : "";
  }
  s.recent_history =
      cached_recent_history_ ? cached_recent_history_ : EmptySharedVec<ChromeHistoryView>();
  if (storage_ && !history_query_.empty()) {
    s.history_search_query = history_query_;
    s.history_query_results = history_results_;
  }

  s.downloads_unseen_complete = downloads_unseen_complete_;
  s.download_dir = download_dir_;
  s.downloads_filter = downloads_filter_;
  s.downloads_search_query = downloads_search_query_;
  if (!cached_downloads_snapshot_) {
    cached_downloads_snapshot_ =
        std::make_shared<const std::vector<ChromeDownloadView>>(downloads_);
  }
  s.downloads = cached_downloads_snapshot_;
  if (coord_ && coord_->SharedPermissions()) {
    const uint64_t perm_ver = coord_->SharedPermissions()->Version();
    if (!cached_saved_permissions_ || cached_permissions_version_ != perm_ver) {
      auto perms = std::make_shared<std::vector<ChromeSavedPermissionView>>();
      for (const auto& pe : coord_->SharedPermissions()->ListEntries()) {
        perms->push_back(
            {pe.origin, pe.perm_key, FormatPermissionKeyLabel(pe.perm_key), pe.allow});
      }
      cached_saved_permissions_ = std::move(perms);
      cached_permissions_version_ = perm_ver;
    }
    s.saved_permissions = cached_saved_permissions_;
  }
  s.install_draft = install_draft_;
  if (coord_ && coord_->AppStore()) {
    if (auto match = coord_->AppStore()->FindBestMatchForUrl(s.active_url)) {
      s.install_draft.already_installed = true;
      s.install_draft.existing_id = match->id;
      if (s.install_draft.name.empty()) s.install_draft.name = match->name;
    } else {
      s.install_draft.already_installed = false;
      s.install_draft.existing_id.clear();
    }
    const uint64_t app_ver = coord_->AppStore()->Version();
    if (!cached_webapps_ || cached_webapps_version_ != app_ver) {
      auto apps = std::make_shared<std::vector<ChromeWebAppView>>();
      for (const auto& wa : coord_->AppStore()->List()) {
        ChromeWebAppView wv;
        wv.id = wa.id;
        wv.name = wa.name;
        wv.start_url = wa.start_url;
        wv.scope = wa.scope;
        wv.theme_color = wa.theme_color;
        wv.icon_url = wa.icon_url;
        wv.icon_path = wa.icon_path;
        wv.desktop_id = wa.desktop_id;
        wv.wayland_app_id = wa.wayland_app_id;
        wv.last_launched_epoch = wa.last_launched_epoch;
        apps->push_back(std::move(wv));
      }
      cached_webapps_ = std::move(apps);
      cached_webapps_version_ = app_ver;
    }
    s.webapps = cached_webapps_;
  }
  s.autocomplete = ac_results_;
  s.palette_results = palette_results_;

  std::shared_ptr<const ChromeStateSnapshot> published = std::move(sp);
  store_->Update(published);

  if (force_overlays) {
    last_infobar_json_.clear();
    last_overlay_json_.clear();
    last_ac_json_.clear();
    last_downloads_json_.clear();
  }

  const bool inf_vis = HasInfobarContent();
  const bool ov_vis = !overlay_mode_.empty() && (!IsFullscreen() || IsModalOverlayMode(overlay_mode_));
  const bool ac_vis = ac_visible_ && !IsFullscreen();

  auto push_js = [](CefRefPtr<CefBrowser> b, const std::string& js) {
    if (b && b->GetMainFrame()) {
      b->GetMainFrame()->ExecuteJavaScript(js, b->GetMainFrame()->GetURL(), 0);
    }
  };

  if (topbar_browser_ && topbar_browser_->GetMainFrame()) {
    const std::string top_json = SerializeSnapshotJson(*published, ChromeJsonScope::TOPBAR);
    if (top_json != last_topbar_json_) {
      last_topbar_json_ = top_json;
      push_js(topbar_browser_, "window.__kajoApply && window.__kajoApply(" + top_json + ");");
    }
  }
  if (rail_browser_ && rail_browser_->GetMainFrame()) {
    const std::string rail_json = SerializeSnapshotJson(*published, ChromeJsonScope::RAIL);
    if (rail_json != last_rail_json_) {
      last_rail_json_ = rail_json;
      push_js(rail_browser_, "window.__kajoApply && window.__kajoApply(" + rail_json + ");");
    }
  }

  const bool push_inf = inf_vis || last_infobar_visible_ || (force_overlays && infobar_browser_);
  if (push_inf && infobar_browser_ && infobar_browser_->GetMainFrame()) {
    const std::string inf_json = SerializeSnapshotJson(*published, ChromeJsonScope::INFOBAR);
    if (inf_json != last_infobar_json_) {
      last_infobar_json_ = inf_json;
      push_js(infobar_browser_, "window.__kajoApply && window.__kajoApply(" + inf_json + ");");
    }
  }

  const bool push_ov = ov_vis || last_overlay_visible_ || (force_overlays && overlay_browser_);
  if (push_ov && overlay_browser_ && overlay_browser_->GetMainFrame()) {
    const std::string ov_json = SerializeSnapshotJson(*published, ChromeJsonScope::OVERLAY);
    if (ov_json != last_overlay_json_) {
      last_overlay_json_ = ov_json;
      push_js(overlay_browser_, "window.__kajoApply && window.__kajoApply(" + ov_json + ");");
    }
  }

  const bool push_ac = ac_vis || last_ac_visible_ || (force_overlays && ac_browser_);
  if (push_ac && ac_browser_ && ac_browser_->GetMainFrame()) {
    const std::string ac_json = SerializeSnapshotJson(*published, ChromeJsonScope::AC);
    if (ac_json != last_ac_json_) {
      last_ac_json_ = ac_json;
      push_js(ac_browser_, "window.__kajoApply && window.__kajoApply(" + ac_json + ");");
    }
  }

  std::vector<std::pair<uint64_t, CefRefPtr<CefBrowser>>> dl_tabs;
  for (const auto& kv : tabs_) {
    KajoWebTabMeta* tm = web_model_find_tab(model_, kv.first);
    if (tm && tm->uri && strncmp(tm->uri, "kajo://downloads", 16) == 0 &&
        kv.second.browser && kv.second.browser->GetMainFrame()) {
      dl_tabs.emplace_back(kv.first, kv.second.browser);
    }
  }
  if (dl_tabs.empty()) {
    last_downloads_json_.clear();
    last_downloads_tab_ids_.clear();
  } else {
    const std::string dl_json = SerializeSnapshotJson(*published, ChromeJsonScope::DOWNLOADS);
    const bool dl_changed = (dl_json != last_downloads_json_);
    std::string dl_js;
    std::unordered_set<uint64_t> current_dl_ids;
    current_dl_ids.reserve(dl_tabs.size());
    for (const auto& entry : dl_tabs) {
      current_dl_ids.insert(entry.first);
      const bool is_new_tab = (last_downloads_tab_ids_.find(entry.first) == last_downloads_tab_ids_.end());
      if (dl_changed || is_new_tab) {
        if (dl_js.empty()) {
          dl_js = "window.__kajoDlUpdate && window.__kajoDlUpdate(" + dl_json + ");";
        }
        push_js(entry.second, dl_js);
      }
    }
    if (dl_changed) {
      last_downloads_json_ = dl_json;
    }
    last_downloads_tab_ids_ = std::move(current_dl_ids);
  }

  last_infobar_visible_ = inf_vis;
  last_overlay_visible_ = ov_vis;
  last_ac_visible_ = ac_vis;
}

double KajoBrowserWindow::DefaultZoomLevel() const {
  if (default_zoom_pct_ == 100) return 0.0;
  return log(default_zoom_pct_ / 100.0) / log(1.2);
}

bool KajoBrowserWindow::IsKnownDownloadPath(const std::string& path) const {
  if (path.empty() || path[0] != '/') return false;
  for (const auto& d : downloads_) {
    if (!d.full_path.empty() && d.full_path == path) return true;
  }
  return false;
}

void KajoBrowserWindow::RemoveDownload(uint32_t did, int64_t db_id, bool cancel_active) {
  if (did != 0) {
    dismissed_downloads_.insert(did);
    if (cancel_active && media_dl_ && media_dl_->HasJob(did)) {
      media_dl_->Cancel(did);
    }
    auto cb_it = download_callbacks_.find(did);
    if (cb_it != download_callbacks_.end()) {
      if (cancel_active && cb_it->second) cb_it->second->Cancel();
      download_callbacks_.erase(cb_it);
    }
    active_download_tabs_.erase(did);
  }
  downloads_.erase(
      std::remove_if(downloads_.begin(), downloads_.end(),
                     [did, db_id](const ChromeDownloadView& d) {
                       if (did != 0 && d.id == did) return true;
                       if (db_id > 0 && d.db_id == db_id) return true;
                       return false;
                     }),
      downloads_.end());
  InvalidateDownloadsSnapshot();
  if (model_) {
    std::set<uint64_t> busy_tabs;
    for (const auto& kv : active_download_tabs_) busy_tabs.insert(kv.second);
    bool dl_state_changed = false;
    for (guint i = 0; i < model_->tabs->len; ++i) {
      auto* t = static_cast<KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
      const gboolean next = busy_tabs.count(t->id) ? TRUE : FALSE;
      if (t->download_active != next) {
        t->download_active = next;
        dl_state_changed = true;
      }
    }
    if (dl_state_changed) ScheduleIdleSuspendTimer();
  }
  if (db_id > 0 && storage_ && !cfg_.private_mode) {
    web_storage_delete_download(storage_, db_id);
  }
}

void KajoBrowserWindow::HandleExternalOpen(const std::vector<std::string>& urls) {
  if (closing_) return;
  std::vector<std::string> targets;
  targets.reserve(urls.size());
  for (const std::string& raw : urls) {
    if (raw.empty()) continue;
    if (raw.rfind("chrome://", 0) == 0 || raw.rfind("devtools://", 0) == 0) {
      targets.push_back(raw);
    } else {
      g_autofree gchar* resolved = web_model_resolve_input(
          raw.c_str(),
          static_cast<KajoWebSearchEngine>(search_engine_),
          search_custom_url_.empty() ? nullptr : search_custom_url_.c_str());
      targets.push_back(resolved ? std::string(resolved) : raw);
    }
  }
  if (!targets.empty()) {
    const gint64 now = g_get_monotonic_time();
    for (size_t i = 0; i < targets.size(); ++i) {
      const bool is_fg = (i + 1 == targets.size());
      const std::string& target = targets[i];
      KajoWebTabMeta* tm = web_model_add_tab_ex(
          model_, target.c_str(), is_fg ? "Loading..." : target.c_str(),
          nullptr, FALSE, is_fg, now);
      if (tm) {
        if (is_fg) {
          AttachTabView(tm->id, target, true);
        } else {
          tm->suspended = TRUE;
        }
      }
    }
    PersistSession();
    ScheduleIdleSuspendTimer();
    PushStateToChrome();
  }
  if (window_) window_->Activate();
}

bool KajoBrowserWindow::OnQuery(CefRefPtr<CefBrowser> browser,
                                CefRefPtr<CefFrame> frame,
                                int64_t query_id,
                                const CefString& request,
                                bool persistent,
                                CefRefPtr<Callback> callback) {
  if (!frame || frame->GetURL().ToString().rfind("kajo-chrome://", 0) != 0) {
    return false;
  }

  g_autoptr(JsonParser) parser = json_parser_new();
  const std::string req_str = request.ToString();
  if (!json_parser_load_from_data(parser, req_str.c_str(), static_cast<gssize>(req_str.size()), nullptr)) {
    callback->Failure(-1, "invalid json");
    return true;
  }
  JsonNode* root = json_parser_get_root(parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
    callback->Failure(-1, "expected object");
    return true;
  }
  JsonObject* obj = json_node_get_object(root);
  const gchar* cmd_c = json_object_has_member(obj, "cmd") ? json_object_get_string_member(obj, "cmd") : "";
  std::string cmd = cmd_c ? cmd_c : "";

  auto get_str = [&](const char* k) -> std::string {
    if (!json_object_has_member(obj, k)) return "";
    const gchar* v = json_object_get_string_member(obj, k);
    return v ? v : "";
  };
  auto get_bool = [&](const char* k) -> bool {
    return json_object_has_member(obj, k) && json_object_get_boolean_member(obj, k);
  };
  auto get_int = [&](const char* k) -> int64_t {
    return json_object_has_member(obj, k) ? json_object_get_int_member(obj, k) : 0;
  };

  if (cmd == "get_state") {
    callback->Success(store_->SnapshotJson());
    return true;
  }
  window_active_ = true;
  if (cmd == "back") {
    if (TabEntry* e = ActiveEntry()) { if (e->browser) e->browser->GoBack(); }
  } else if (cmd == "forward") {
    if (TabEntry* e = ActiveEntry()) { if (e->browser) e->browser->GoForward(); }
  } else if (cmd == "reload_or_stop") {
    if (TabEntry* e = ActiveEntry()) {
      if (e->browser) {
        if (e->browser->IsLoading()) e->browser->StopLoad();
        else ReloadActiveTab(false);
      }
    }
  } else if (cmd == "navigate") {
    NavigateActive(get_str("input"));
  } else if (cmd == "new_tab") {
    OpenNewTab(DefaultNewTabUrl(), true);
  } else if (cmd == "activate_tab") {
    ActivateTab(static_cast<uint64_t>(get_int("tab_id")));
  } else if (cmd == "close_tab") {
    CloseTab(static_cast<uint64_t>(get_int("tab_id")));
  } else if (cmd == "reopen_tab") {
    ReopenClosedTab();
  } else if (cmd == "duplicate_tab") {
    DuplicateTab(static_cast<uint64_t>(get_int("tab_id")));
  } else if (cmd == "suspend_tab") {
    if (SuspendTab(static_cast<uint64_t>(get_int("tab_id")), true)) {
      ScheduleIdleSuspendTimer();
      PushStateImmediate();
    }
  } else if (cmd == "suspend_inactive_tabs") {
    if (model_) {
      std::vector<uint64_t> ids;
      for (guint i = 0; i < model_->tabs->len; ++i) {
        ids.push_back(static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i))->id);
      }
      bool any = false;
      for (uint64_t tid : ids) {
        if (SuspendTab(tid, true)) any = true;
      }
      if (any) {
        ScheduleIdleSuspendTimer();
        PushStateImmediate();
      }
    }
  } else if (cmd == "close_other_tabs") {
    uint64_t keep_id = static_cast<uint64_t>(get_int("tab_id"));
    if (model_ && keep_id) {
      std::vector<uint64_t> others;
      for (guint i = 0; i < model_->tabs->len; ++i) {
        uint64_t tid = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i))->id;
        if (tid != keep_id) others.push_back(tid);
      }
      for (uint64_t tid : others) CloseTab(tid);
    }
  } else if (cmd == "set_tab_group") {
    uint64_t tid = static_cast<uint64_t>(get_int("tab_id"));
    if (tid == 0) tid = group_prompt_tab_id_;
    const std::string grp = get_str("group");
    if (KajoWebTabMeta* t = web_model_find_tab(model_, tid)) {
      g_free(t->group);
      t->group = grp.empty() ? nullptr : g_strdup(grp.c_str());
      PersistSession();
      PushStateImmediate();
    }
    if (overlay_mode_ == "new_group") CloseOverlay();
  } else if (cmd == "open_group_prompt") {
    group_prompt_tab_id_ = static_cast<uint64_t>(get_int("tab_id"));
    if (group_prompt_tab_id_) ToggleOverlay("new_group");
  } else if (cmd == "move_tab") {
    uint64_t tid = static_cast<uint64_t>(get_int("tab_id"));
    uint64_t target_id = static_cast<uint64_t>(get_int("target_id"));
    const bool after = get_bool("after");
    const std::string grp = get_str("group");
    KajoWebTabMeta* src = web_model_find_tab(model_, tid);
    KajoWebTabMeta* dst = web_model_find_tab(model_, target_id);
    if (model_ && src && dst && tid != target_id) {
      if (!src->pinned && !dst->pinned) {
        g_free(src->group);
        src->group = grp.empty() ? nullptr : g_strdup(grp.c_str());
      }
      int src_idx = -1, dst_idx = -1;
      for (guint i = 0; i < model_->tabs->len; ++i) {
        auto* cand = static_cast<KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
        if (cand->id == tid) src_idx = static_cast<int>(i);
        if (cand->id == target_id) dst_idx = static_cast<int>(i);
      }
      if (src_idx >= 0 && dst_idx >= 0) {
        int ti = dst_idx;
        if (src_idx < dst_idx) ti = after ? dst_idx : (dst_idx - 1);
        else ti = after ? (dst_idx + 1) : dst_idx;
        ti = std::max(0, ti);
        web_model_move_tab(model_, tid, static_cast<guint>(ti));
        PersistSession();
        PushStateImmediate();
      }
    }
  } else if (cmd == "toggle_pin") {
    uint64_t tid = static_cast<uint64_t>(get_int("tab_id"));
    if (KajoWebTabMeta* t = web_model_find_tab(model_, tid)) {
      web_model_set_pinned(model_, tid, !t->pinned);
      PersistSession();
      ScheduleIdleSuspendTimer();
      PushStateImmediate();
    }
  } else if (cmd == "toggle_mute") {
    uint64_t tid = static_cast<uint64_t>(get_int("tab_id"));
    if (KajoWebTabMeta* t = web_model_find_tab(model_, tid)) {
      t->muted = !t->muted;
      if (TabEntry* e = FindEntry(tid)) {
        if (e->browser && e->browser->GetHost()) e->browser->GetHost()->SetAudioMuted(t->muted);
      }
      PushStateImmediate();
    }
  } else if (cmd == "toggle_group") {
    const std::string g = get_str("group");
    if (!g.empty()) {
      bool cur = web_model_is_group_collapsed(model_, g.c_str());
      web_model_set_group_collapsed(model_, g.c_str(), !cur);
      PushStateToChrome();
    }
  } else if (cmd == "rail_hold") {
    const bool hold = get_bool("hold");
    if (hold) ++rail_hold_count_;
    else if (rail_hold_count_ > 0) --rail_hold_count_;
  } else if (cmd == "toggle_rail") {
    if (rail_mode_ == KAJO_WEB_RAIL_PINNED) {
      rail_mode_ = KAJO_WEB_RAIL_COMPACT;
      rail_hover_open_ = false;
      ++rail_hover_gen_;
      PersistRailMode(rail_mode_);
    } else {
      rail_hover_open_ = !rail_hover_open_;
      ++rail_hover_gen_;
    }
    ApplyRailSizing();
    PushStateImmediate();
  } else if (cmd == "cycle_rail_mode") {
    rail_mode_ = (rail_mode_ + 1) % 3;
    rail_hover_open_ = false;
    ++rail_hover_gen_;
    PersistRailMode(rail_mode_);
    ApplyRailSizing();
    PushStateImmediate();
  } else if (cmd == "rail_hover") {
    if (rail_mode_ == KAJO_WEB_RAIL_AUTOHIDE || rail_mode_ == KAJO_WEB_RAIL_COMPACT) {
      const bool inside = get_bool("inside");
      const uint64_t gen = ++rail_hover_gen_;
      const int delay_ms = inside ? rail_reveal_delay_ms_ : rail_hide_delay_ms_;
      CefRefPtr<KajoBrowserWindow> self(this);
      CefPostDelayedTask(TID_UI, new UiTask([self, gen, inside]() {
        if (self->closing_ || self->rail_hover_gen_ != gen) return;
        if (self->rail_mode_ != KAJO_WEB_RAIL_AUTOHIDE &&
            self->rail_mode_ != KAJO_WEB_RAIL_COMPACT) {
          return;
        }
        if (!inside && self->rail_hold_count_ > 0) return;
        if (self->rail_hover_open_ != inside) {
          self->rail_hover_open_ = inside;
          self->ApplyRailSizing();
          self->PushStateImmediate();
        }
      }), delay_ms);
    }
  } else if (cmd == "topbar_hover") {
    if (topbar_mode_ == KAJO_WEB_TOPBAR_AUTOHIDE) {
      const bool inside = get_bool("inside");
      const uint64_t gen = ++topbar_hover_gen_;
      const int delay_ms = inside ? std::min(rail_reveal_delay_ms_, 60) : rail_hide_delay_ms_;
      CefRefPtr<KajoBrowserWindow> self(this);
      CefPostDelayedTask(TID_UI, new UiTask([self, gen, inside]() {
        if (self->closing_ || self->topbar_hover_gen_ != gen) return;
        if (self->topbar_mode_ != KAJO_WEB_TOPBAR_AUTOHIDE) return;
        if (!inside && (self->topbar_focused_ || self->ac_visible_ || !self->overlay_mode_.empty())) return;
        if (self->topbar_hover_open_ != inside) {
          self->topbar_hover_open_ = inside;
          self->ApplyTopbarSizing();
          self->PushStateImmediate();
        }
      }), delay_ms);
    }
  } else if (cmd == "topbar_focus") {
    topbar_focused_ = get_bool("focused");
    if (topbar_focused_) {
      if (topbar_mode_ == KAJO_WEB_TOPBAR_AUTOHIDE) {
        topbar_hover_open_ = true;
        ++topbar_hover_gen_;
      }
    } else if (!ac_visible_ && ac_view_) {
      ScheduleOverlayReap(ROLE_AC);
    }
    ApplyTopbarSizing();
    PushStateImmediate();
  } else if (cmd == "toggle_bookmark") {
    OpenBookmarkPopover();
  } else if (cmd == "cycle_tab_theme") {
    CycleActiveTabColorScheme();
  } else if (cmd == "save_bookmark") {
    KajoWebTabMeta* t = web_model_get_active(model_);
    if (t && t->uri && storage_) {
      std::string uuid = get_str("uuid");
      if (uuid.empty()) {
        g_autofree gchar* found_uuid = nullptr;
        if (web_storage_is_bookmarked(storage_, t->uri, &found_uuid) && found_uuid) {
          uuid = found_uuid;
        } else {
          g_autofree gchar* new_u = g_uuid_string_random();
          uuid = new_u ? new_u : "";
        }
      }
      const std::string title = get_str("title");
      const std::string folder = get_str("folder");
      KajoWebBookmark* bm = web_bookmark_new(
          uuid.c_str(), title.empty() ? t->uri : title.c_str(),
          t->uri, folder.c_str(), g_get_real_time() / 1000, FALSE);
      web_storage_upsert_bookmark(storage_, bm);
      web_bookmark_free(bm);
      RefreshStorageCache();
    }
    CloseOverlay();
  } else if (cmd == "delete_bookmark") {
    const std::string uuid = get_str("uuid");
    if (!uuid.empty() && storage_) {
      web_storage_delete_bookmark(storage_, uuid.c_str());
      RefreshStorageCache();
    }
    CloseOverlay();
  } else if (cmd == "perm_respond") {
    RespondActivePermission(static_cast<uint64_t>(get_int("req_id")), get_str("decision"));
  } else if (cmd == "jsdialog_respond") {
    RespondJsDialog(static_cast<uint64_t>(get_int("req_id")), get_bool("accept"), get_str("input"));
  } else if (cmd == "auth_respond") {
    std::string pass = get_str("password");
    RespondAuthReq(static_cast<uint64_t>(get_int("req_id")),
                   get_bool("accept"),
                   get_str("username"),
                   std::move(pass));
  } else if (cmd == "certerror_respond") {
    RespondCertError(static_cast<uint64_t>(get_int("req_id")), get_bool("proceed"));
  } else if (cmd == "ext_proto_respond") {
    RespondExtProtocol(static_cast<uint64_t>(get_int("req_id")), get_bool("allow"));
  } else if (cmd == "unresponsive_respond") {
    RespondUnresponsiveTab(static_cast<uint64_t>(get_int("tab_id")), get_str("action"));
  } else if (cmd == "toggle_overlay") {
    ToggleOverlay(get_str("mode"));
  } else if (cmd == "close_overlay") {
    CloseOverlay();
  } else if (cmd == "close_overlay_if_mode") {
    if (overlay_mode_ == get_str("mode")) CloseOverlay();
  } else if (cmd == "focus_content") {
    if (TabEntry* e = ActiveEntry()) {
      if (e->view) FocusBrowserView(e->view, e->browser);
    }
  } else if (cmd == "ac_query") {
    BuildAutocomplete(get_str("query"));
  } else if (cmd == "ac_step") {
    if (!ac_results_.empty()) {
      const int n = static_cast<int>(ac_results_.size());
      const int delta = static_cast<int>(get_int("delta"));
      if (delta != 0) {
        if (ac_selected_idx_ < 0) {
          ac_selected_idx_ = (delta > 0) ? 0 : (n - 1);
        } else {
          ac_selected_idx_ = (ac_selected_idx_ + delta + n) % n;
        }
      } else {
        int idx = static_cast<int>(get_int("index"));
        ac_selected_idx_ = std::clamp(idx, -1, n - 1);
      }
      PushStateImmediate();
    }
  } else if (cmd == "ac_accept") {
    int idx = static_cast<int>(get_int("index"));
    if (idx >= 0 && idx < static_cast<int>(ac_results_.size())) {
      const auto it = ac_results_[static_cast<size_t>(idx)];
      HideAutocomplete();
      if (it.action == "activate_tab") ActivateTab(it.tab_id);
      else if (it.action == "navigate") NavigateActive(it.payload);
    }
  } else if (cmd == "ac_close") {
    HideAutocomplete();
  } else if (cmd == "overlay_ready") {
    const std::string role = get_str("role");
    if (role == "perm") {
      if (!infobar_browser_ && infobar_view_) infobar_browser_ = browser;
      infobar_ready_ = true;
      last_infobar_json_.clear();
      if (HasInfobarContent()) {
        PushStateImmediate();
        UpdateOverlayBounds();
      } else if (infobar_view_) {
        if (infobar_ctrl_) infobar_ctrl_->SetVisible(false);
        ScheduleOverlayReap(ROLE_INFOBAR);
      }
    } else if (role == "ac") {
      if (!ac_browser_ && ac_view_) ac_browser_ = browser;
      ac_ready_ = true;
      last_ac_json_.clear();
      if (ac_visible_ && !IsFullscreen()) {
        PushStateImmediate();
        UpdateOverlayBounds();
      } else if (!topbar_focused_ && ac_view_) {
        if (ac_ctrl_) ac_ctrl_->SetVisible(false);
        ScheduleOverlayReap(ROLE_AC);
      }
    } else if (role == "overlay") {
      if (!overlay_browser_ && overlay_view_) overlay_browser_ = browser;
      overlay_ready_ = true;
      last_overlay_json_.clear();
      if (!overlay_mode_.empty() && (!IsFullscreen() || IsModalOverlayMode(overlay_mode_))) {
        PushStateImmediate();
        UpdateOverlayBounds();
        if (overlay_view_ && overlay_browser_) {
          FocusBrowserView(overlay_view_, overlay_browser_);
          if (auto f = overlay_browser_->GetMainFrame()) {
            f->ExecuteJavaScript(
                "window.__kajoOverlayFocus && window.__kajoOverlayFocus();", f->GetURL(), 0);
          }
        }
      } else if (overlay_view_) {
        if (overlay_ctrl_) overlay_ctrl_->SetVisible(false);
        ScheduleOverlayReap(ROLE_OVERLAY);
      }
    }
  } else if (cmd == "ctx_ready") {
    if (!ctxmenu_browser_ && ctxmenu_view_) ctxmenu_browser_ = browser;
    ctxmenu_ready_ = true;
    if (ctxmenu_open_ && pending_ctxmenu_seq_ == ctxmenu_seq_ &&
        !pending_ctxmenu_payload_.empty() && ctxmenu_browser_ &&
        ctxmenu_browser_->GetMainFrame()) {
      const std::string payload = std::move(pending_ctxmenu_payload_);
      pending_ctxmenu_payload_.clear();
      pending_ctxmenu_seq_ = 0;
      UpdateContextMenuBounds(ctxmenu_w_, ctxmenu_h_);
      if (ctxmenu_view_) FocusBrowserView(ctxmenu_view_, ctxmenu_browser_);
      CefRefPtr<CefFrame> mf = ctxmenu_browser_->GetMainFrame();
      const std::string js =
          "window.__kajoOpenCtxMenu && window.__kajoOpenCtxMenu(" + payload + ");";
      mf->ExecuteJavaScript(js, mf->GetURL(), 0);
    } else if (!ctxmenu_open_) {
      pending_ctxmenu_payload_.clear();
      pending_ctxmenu_seq_ = 0;
      if (ctxmenu_ctrl_) ctxmenu_ctrl_->SetVisible(false);
      if (ctxmenu_view_) ScheduleOverlayReap(ROLE_CTXMENU);
    }
  } else if (cmd == "ctx_resize") {
    const uint64_t seq = static_cast<uint64_t>(get_int("seq"));
    const int w = static_cast<int>(get_int("w"));
    const int h = static_cast<int>(get_int("h"));
    if (ctxmenu_open_ && (seq == 0 || seq == ctxmenu_seq_)) {
      UpdateContextMenuBounds(w, h);
    }
  } else if (cmd == "ctx_cancel") {
    const uint64_t seq = static_cast<uint64_t>(get_int("seq"));
    if (seq == 0 || seq == ctxmenu_seq_) {
      DismissContextMenu(true);
    }
  } else if (cmd == "ctx_select") {
    const uint64_t seq = static_cast<uint64_t>(get_int("seq"));
    if (seq == 0 || seq == ctxmenu_seq_) {
      uint32_t flags = EVENTFLAG_NONE;
      if (get_bool("shift")) flags |= EVENTFLAG_SHIFT_DOWN;
      if (get_bool("ctrl")) flags |= EVENTFLAG_CONTROL_DOWN;
      if (get_bool("alt")) flags |= EVENTFLAG_ALT_DOWN;
      if (get_bool("middle")) flags |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
      CompleteContextMenu(static_cast<int>(get_int("command_id")),
                          static_cast<cef_event_flags_t>(flags));
    }
  } else if (cmd == "palette_query") {
    BuildPalette(get_str("query"));
    PushStateImmediate();
  } else if (cmd == "overlay_step") {
    if (overlay_browser_ && overlay_browser_->GetMainFrame()) {
      std::string js = "window.__kajoOverlayStep && window.__kajoOverlayStep(" +
                       std::to_string(get_int("delta")) + ");";
      overlay_browser_->GetMainFrame()->ExecuteJavaScript(js, "", 0);
    }
  } else if (cmd == "run_suggestion") {
    const std::string act = get_str("action");
    const std::string pay = get_str("payload");
    uint64_t tid = static_cast<uint64_t>(get_int("tab_id"));
    HideAutocomplete();
    CloseOverlay();
    if (act == "activate_tab") ActivateTab(tid);
    else if (act == "navigate") NavigateActive(pay);
    else if (act == "new_tab") OpenNewTab(DefaultNewTabUrl(), true);
    else if (act == "close_active_tab") OnAccelerator(window_, ACCEL_CLOSE_TAB);
    else if (act == "reopen_tab") OnAccelerator(window_, ACCEL_REOPEN_TAB);
    else if (act == "duplicate_active_tab") { if (model_ && model_->active_id) DuplicateTab(model_->active_id); }
    else if (act == "focus_omnibar") OnAccelerator(window_, ACCEL_FOCUS_OMNIBAR);
    else if (act == "hard_reload") OnAccelerator(window_, ACCEL_HARD_RELOAD);
    else if (act == "mute_active_tab") OnAccelerator(window_, ACCEL_MUTE_TAB);
    else if (act == "pin_active_tab") {
      if (model_ && model_->active_id) {
        if (KajoWebTabMeta* t = web_model_find_tab(model_, model_->active_id)) {
          web_model_set_pinned(model_, t->id, !t->pinned);
          PersistSession();
          ScheduleIdleSuspendTimer();
          PushStateImmediate();
        }
      }
    } else if (act == "suspend_inactive_tabs") {
      if (model_) {
        std::vector<uint64_t> ids;
        for (guint i = 0; i < model_->tabs->len; ++i) {
          ids.push_back(static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i))->id);
        }
        bool any = false;
        for (uint64_t id : ids) { if (SuspendTab(id, true)) any = true; }
        if (any) {
          ScheduleIdleSuspendTimer();
          PushStateImmediate();
        }
      }
    } else if (act == "toggle_topbar_mode") {
      OnAccelerator(window_, ACCEL_TOGGLE_TOPBAR);
    } else if (act == "open_bookmark_popover") {
      OpenBookmarkPopover();
    } else if (act == "cycle_tab_theme") {
      CycleActiveTabColorScheme();
    } else if (act == "open_find") {
      ToggleOverlay("find");
    } else if (act == "view_source") {
      OnAccelerator(window_, ACCEL_VIEW_SOURCE);
    } else if (act == "print_active_tab") {
      OnAccelerator(window_, ACCEL_PRINT);
    } else if (act == "open_downloads_overlay") {
      ToggleOverlay("downloads");
    } else if (act == "open_media_overlay") {
      ToggleOverlay("media");
    } else if (act == "open_profiles_overlay") {
      ToggleOverlay("profiles");
    } else if (act == "toggle_rail") {
      OnAccelerator(window_, ACCEL_TOGGLE_RAIL);
    } else if (act == "cycle_rail_mode") {
      rail_mode_ = (rail_mode_ + 1) % 3;
      rail_hover_open_ = false;
      ++rail_hover_gen_;
      PersistRailMode(rail_mode_);
      ApplyRailSizing();
      PushStateImmediate();
    } else if (act == "open_kajo_page") {
      NavigateActive(pay);
    } else if (act == "open_install_app") {
      OpenInstallAppOverlay();
    } else if (act == "open_settings") {
      OnAccelerator(window_, ACCEL_SETTINGS);
    } else if (act == "toggle_float") {
      niri_toggle_window_floating();
    } else if (act == "launch_private") {
      OnAccelerator(window_, ACCEL_PRIVATE_WINDOW);
    } else if (act == "close_window") {
      OnAccelerator(window_, ACCEL_QUIT);
    }
  } else if (cmd == "find_query") {
    find_query_ = get_str("query");
    if (TabEntry* e = ActiveEntry()) {
      if (e->browser && e->browser->GetHost()) {
        if (find_query_.empty()) e->browser->GetHost()->StopFinding(true);
        else e->browser->GetHost()->Find(find_query_, true, find_match_case_, false);
      }
    }
    PushStateToChrome();
  } else if (cmd == "find_step") {
    if (TabEntry* e = ActiveEntry()) {
      if (e->browser && e->browser->GetHost() && !find_query_.empty()) {
        e->browser->GetHost()->Find(find_query_, get_bool("forward"), find_match_case_, true);
      }
    }
  } else if (cmd == "find_toggle_case") {
    find_match_case_ = !find_match_case_;
    if (TabEntry* e = ActiveEntry()) {
      if (e->browser && e->browser->GetHost() && !find_query_.empty()) {
        e->browser->GetHost()->Find(find_query_, true, find_match_case_, false);
      }
    }
    PushStateImmediate();
  } else if (cmd == "toggle_host_adblock") {
    if (KajoWebTabMeta* t = web_model_get_active(model_)) {
      if (t->uri && adblock_) {
        adblock_->ToggleHostPaused(t->uri);
        if (TabEntry* e = ActiveEntry()) {
          if (e->browser) e->client->RefreshCosmeticInjection(e->browser, e->browser->GetMainFrame());
        }
        PushStateImmediate();
      }
    }
  } else if (cmd == "update_filter_lists") {
    StartFilterListUpdates();
  } else if (cmd == "open_kajo_page") {
    NavigateActive(get_str("page"));
  } else if (cmd == "play_in_kajo_player") {
    const std::string uri = get_str("uri");
    if (uri.rfind("http://", 0) == 0 || uri.rfind("https://", 0) == 0 ||
        uri.rfind("file://", 0) == 0) {
      const char* argv[] = {"kajo-player", "--", uri.c_str(), nullptr};
      kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
    }
  } else if (cmd == "download_media_uri") {
    const std::string uri = get_str("uri");
    const std::string req_fid = get_str("ytdlp_format_id");
    const bool req_audio_only = get_bool("audio_only");
    if (!uri.empty()) {
      ChromeMediaView matched;
      bool found = false;
      if (TabEntry* e = ActiveEntry()) {
        for (const auto& mv : e->media) {
          if (mv.uri == uri && (req_fid.empty() || mv.ytdlp_format_id == req_fid)) {
            matched = mv;
            found = true;
            break;
          }
        }
      }
      std::string title;
      std::string page_url;
      if (KajoWebTabMeta* act = web_model_get_active(model_)) {
        if (act->title && act->title[0] != '\0') title = act->title;
        if (act->uri && act->uri[0] != '\0') page_url = act->uri;
      }
      if (!found) {
        matched.uri = uri;
        matched.ytdlp_format_id = req_fid;
        matched.is_audio_only = req_audio_only;
        if (uri.rfind("ytdlp://", 0) == 0) matched.source = "ytdlp";
        else if (uri.find(".mpd") != std::string::npos) matched.kind = "DASH";
        else if (uri.find(".m3u8") != std::string::npos) matched.kind = "HLS";
        else matched.kind = "VIDEO";
      }

      if (matched.source == "ytdlp") {
        if (media_dl_ && yt_dlp_available_ &&
            (page_url.rfind("http://", 0) == 0 || page_url.rfind("https://", 0) == 0)) {
          const std::string dl_dir = download_dir_;
          const std::string ua = cfg_.user_agent;
          const std::string fid = matched.ytdlp_format_id;
          const bool ao = matched.is_audio_only;
          CefRefPtr<KajoBrowserWindow> self(this);
          ExportNetscapeCookiesAsync(
              request_context_, page_url,
              [self, page_url, title, dl_dir, ua, fid, ao](std::string cookie_file) {
                if (self->closing_ || !self->media_dl_) {
                  if (!cookie_file.empty()) g_unlink(cookie_file.c_str());
                  return;
                }
                self->media_dl_->StartYtDlp(page_url, title, dl_dir, ua, page_url, cookie_file, fid, ao);
              });
          ShowTopbarToast("Downloading via yt-dlp...");
          if (overlay_mode_ == "media") ToggleOverlay("downloads");
        }
      } else {
        const bool needs_ffmpeg = (matched.kind == "HLS" || matched.kind == "DASH");
        StartDownloadForMediaView(matched, title, page_url);
        if (!matched.has_drm && (!needs_ffmpeg || ffmpeg_available_) && overlay_mode_ == "media") {
          ToggleOverlay("downloads");
        }
      }
    }
  } else if (cmd == "probe_page_ytdlp") {
    if (KajoWebTabMeta* act = web_model_get_active(model_)) {
      StartYtDlpProbeForTab(act->id);
    }
  } else if (cmd == "download_page_ytdlp") {
    KajoWebTabMeta* act = web_model_get_active(model_);
    if (act && act->uri && media_dl_ && yt_dlp_available_) {
      const std::string page_url = act->uri;
      if (page_url.rfind("http://", 0) == 0 || page_url.rfind("https://", 0) == 0) {
        const std::string title = (act->title && act->title[0]) ? act->title : "video";
        const std::string dl_dir = download_dir_;
        const std::string ua = cfg_.user_agent;
        CefRefPtr<KajoBrowserWindow> self(this);
        ExportNetscapeCookiesAsync(
            request_context_, page_url,
            [self, page_url, title, dl_dir, ua](std::string cookie_file) {
              if (self->closing_ || !self->media_dl_) {
                if (!cookie_file.empty()) g_unlink(cookie_file.c_str());
                return;
              }
              self->media_dl_->StartYtDlp(page_url, title, dl_dir, ua, page_url, cookie_file);
            });
        ShowTopbarToast("Downloading via yt-dlp...");
        if (overlay_mode_ == "media") ToggleOverlay("downloads");
      }
    }
  } else if (cmd == "clear_tab_media") {
    if (TabEntry* e = ActiveEntry()) {
      e->media.clear();
      e->ytdlp_probe_error.clear();
      PushStateImmediate();
    }
  } else if (cmd == "pause_download") {
    uint32_t did = static_cast<uint32_t>(get_int("id"));
    auto it = download_callbacks_.find(did);
    if (it != download_callbacks_.end() && it->second) {
      it->second->Pause();
      for (auto& d : downloads_) {
        if (d.id == did) { d.paused = true; break; }
      }
      InvalidateDownloadsSnapshot();
      PushStateImmediate();
    }
  } else if (cmd == "resume_download") {
    uint32_t did = static_cast<uint32_t>(get_int("id"));
    auto it = download_callbacks_.find(did);
    if (it != download_callbacks_.end() && it->second) {
      it->second->Resume();
      for (auto& d : downloads_) {
        if (d.id == did) { d.paused = false; break; }
      }
      InvalidateDownloadsSnapshot();
      PushStateImmediate();
    }
  } else if (cmd == "cancel_download") {
    uint32_t did = static_cast<uint32_t>(get_int("id"));
    if (media_dl_ && media_dl_->HasJob(did)) {
      media_dl_->Cancel(did);
    } else {
      auto it = download_callbacks_.find(did);
      if (it != download_callbacks_.end() && it->second) {
        it->second->Cancel();
      }
    }
  } else if (cmd == "open_download_file") {
    const std::string path = get_str("path");
    if (IsKnownDownloadPath(path) && g_file_test(path.c_str(), G_FILE_TEST_EXISTS)) {
      g_autofree gchar* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
      g_autoptr(GError) err = nullptr;
      if (!uri || !g_app_info_launch_default_for_uri(uri, nullptr, &err)) {
        const char* argv[] = {"xdg-open", path.c_str(), nullptr};
        kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
      }
    }
  } else if (cmd == "open_download_folder") {
    const std::string path = get_str("path");
    g_autofree gchar* dir = nullptr;
    if (path.empty()) {
      dir = g_strdup(download_dir_.c_str());
    } else if (IsKnownDownloadPath(path)) {
      dir = g_path_get_dirname(path.c_str());
    }
    if (dir && dir[0] != '\0') {
      const char* argv[] = {"kajo-files", "--", dir, nullptr};
      kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
    }
  } else if (cmd == "retry_download") {
    const std::string url = get_str("url");
    if (!url.empty()) {
      if (TabEntry* e = ActiveEntry()) {
        if (e->browser && e->browser->GetHost()) e->browser->GetHost()->StartDownload(url);
      }
    }
  } else if (cmd == "remove_download") {
    uint32_t did = static_cast<uint32_t>(get_int("id"));
    int64_t db_id = get_int("db_id");
    RemoveDownload(did, db_id, true);
    PushStateImmediate();
  } else if (cmd == "clear_finished_downloads") {
    downloads_.erase(
        std::remove_if(downloads_.begin(), downloads_.end(),
                       [](const ChromeDownloadView& d) { return d.complete || d.canceled; }),
        downloads_.end());
    InvalidateDownloadsSnapshot();
    if (storage_ && !cfg_.private_mode) {
      web_storage_clear_downloads(storage_);
    }
    PushStateImmediate();
  } else if (cmd == "launch_profile") {
    const std::string pid = get_str("id");
    const bool priv = get_bool("private_mode");
    if (!priv && !pid.empty() && profiles_) {
      g_free(profiles_->last_profile_id);
      profiles_->last_profile_id = g_strdup(pid.c_str());
      g_autofree gchar* reg_dir = g_build_filename(
          g_get_user_data_dir(), "kajo", "web", nullptr);
      g_autofree gchar* reg_path = g_build_filename(reg_dir, "profiles.toml", nullptr);
      g_mkdir_with_parents(reg_dir, 0700);
      web_profile_registry_save(profiles_, reg_path, nullptr);
    }
    std::vector<const char*> argv = {cfg_.exe_path.c_str()};
    if (!pid.empty()) { argv.push_back("--profile"); argv.push_back(pid.c_str()); }
    if (priv) argv.push_back("--private");
    argv.push_back(nullptr);
    kajo_spawn_detached_argv(nullptr, argv.data(), nullptr, nullptr);
    CloseOverlay();
  } else if (cmd == "create_profile") {
    const std::string name = get_str("name");
    if (!name.empty() && profiles_) {
      web_profile_registry_add(profiles_, name.c_str(), "🌐", accent_color_.c_str());
      g_autofree gchar* reg_path = g_build_filename(
          g_get_user_data_dir(), "kajo", "web", "profiles.toml", nullptr);
      web_profile_registry_save(profiles_, reg_path, nullptr);
      PushStateImmediate();
    }
  } else if (cmd == "rename_profile") {
    const std::string pid = get_str("id");
    const std::string name = get_str("name");
    if (!pid.empty() && !name.empty() && profiles_) {
      if (KajoWebProfileInfo* p = web_profile_registry_find(profiles_, pid.c_str())) {
        g_free(p->name);
        p->name = g_utf8_strup(name.c_str(), -1);
        g_autofree gchar* reg_path = g_build_filename(
            g_get_user_data_dir(), "kajo", "web", "profiles.toml", nullptr);
        web_profile_registry_save(profiles_, reg_path, nullptr);
        if (pid == cfg_.profile_id && p->name) profile_name_ = p->name;
        PushStateImmediate();
      }
    }
  } else if (cmd == "delete_profile") {
    const std::string pid = get_str("id");
    if (IsSafeProfileSlug(pid) && pid != cfg_.profile_id && profiles_ &&
        !IsProfileInstanceRunning(pid)) {
      if (web_profile_registry_remove(profiles_, pid.c_str())) {
        g_autofree gchar* reg_path = g_build_filename(
            g_get_user_data_dir(), "kajo", "web", "profiles.toml", nullptr);
        web_profile_registry_save(profiles_, reg_path, nullptr);
        g_autofree gchar* pdata = g_build_filename(
            g_get_user_data_dir(), "kajo", "web-cef", pid.c_str(), nullptr);
        g_autofree gchar* pcache = g_build_filename(
            g_get_user_cache_dir(), "kajo", "web-cef", pid.c_str(), nullptr);
        std::string pdata_s = pdata ? pdata : "";
        std::string pcache_s = pcache ? pcache : "";
        CefPostTask(TID_FILE_USER_VISIBLE, new UiTask([pdata_s, pcache_s]() {
          std::error_code ec;
          if (!pdata_s.empty()) std::filesystem::remove_all(pdata_s, ec);
          if (!pcache_s.empty()) std::filesystem::remove_all(pcache_s, ec);
        }));
        PushStateImmediate();
      }
    }
  } else if (cmd == "zoom_reset") {
    if (TabEntry* e = ActiveEntry()) {
      if (e->browser && e->browser->GetHost()) {
        e->browser->GetHost()->SetZoomLevel(DefaultZoomLevel());
      }
      PushStateImmediate();
    }
  } else if (cmd == "open_install_app") {
    OpenInstallAppOverlay();
  } else if (cmd == "install_webapp") {
    const std::string existing_id =
        (install_draft_.already_installed && !install_draft_.existing_id.empty())
            ? install_draft_.existing_id
            : "";
    StartWebAppInstall(get_str("name"),
                       get_str("start_url"),
                       get_str("scope"),
                       get_str("theme_color"),
                       get_str("icon_url"),
                       existing_id,
                       true);
  } else if (cmd == "launch_webapp") {
    const std::string app_id = get_str("id");
    CloseOverlay();
    if (coord_ && !app_id.empty()) coord_->OpenOrFocusWebApp(app_id);
  } else if (cmd == "uninstall_webapp") {
    const std::string app_id = get_str("id");
    CloseOverlay();
    if (coord_ && !app_id.empty()) {
      coord_->UninstallWebApp(app_id);
      PushStateImmediate();
    }
  } else if (cmd == "open_settings") {
    const char* argv[] = {"kajo-settings", "--page", "web", nullptr};
    kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
  } else if (cmd == "toggle_float") {
    niri_toggle_window_floating();
  } else if (cmd == "close_window") {
    if (window_) window_->Close();
  }

  callback->Success("{}");
  return true;
}

}  // namespace kajo_web
