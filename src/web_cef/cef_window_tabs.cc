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

void KajoBrowserWindow::AttachTabView(uint64_t tab_id,
                                      const std::string& target,
                                      bool foreground,
                                      bool from_activate) {
  std::string preserved_favicon;
  TabColorSchemeOverride preserved_scheme = TabColorSchemeOverride::AUTO;
  if (auto it = tabs_.find(tab_id); it != tabs_.end()) {
    preserved_favicon = it->second.favicon_url;
    preserved_scheme = it->second.color_scheme_override;
  }
  if (preserved_favicon.empty() && model_) {
    if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
      if (t->favicon_url) preserved_favicon = t->favicon_url;
    }
  }
  TabEntry entry;
  entry.id = tab_id;
  entry.favicon_url = preserved_favicon;
  entry.color_scheme_override = preserved_scheme;
  entry.client = new CefTabClient(tab_id, adblock_, this);
  entry.client->SetHttpsOnly(https_only_);
  entry.client->SetCookiePolicy(cookie_policy_);
  entry.client->SetNativeThirdPartyCookieControls(native_tp_cookie_controls_);
  entry.client->SetDevToolsEnabled(developer_extras_);
  entry.client->SetDownloadDir(download_dir_);
  entry.client->SetUserScripts(user_scripts_enabled_, user_scripts_);
  tabs_[tab_id] = entry;

  CefBrowserSettings bs = MakeContentBrowserSettings();
  CefRefPtr<CefBrowserView> view = CefBrowserView::CreateBrowserView(
      entry.client, target, bs, nullptr, request_context_, bv_delegate_);

  tabs_[tab_id].view = view;
  content_panel_->AddChildView(view);
  view->SetVisible(false);
  if (!tabs_[tab_id].browser && view && view->GetBrowser()) {
    tabs_[tab_id].browser = view->GetBrowser();
  }

  if (!from_activate) {
    if (foreground || tabs_.size() == 1) {
      ActivateTab(tab_id);
    } else {
      if (content_panel_) content_panel_->Layout();
      PushStateToChrome();
    }
  }
}

uint64_t KajoBrowserWindow::OpenNewTab(const std::string& url,
                                       bool foreground,
                                       const std::string& group) {
  const std::string target = url.empty() ? DefaultNewTabUrl() : url;
  KajoWebTabMeta* meta = web_model_add_tab_ex(
      model_, target.c_str(), "Loading...",
      group.empty() ? nullptr : group.c_str(), FALSE, foreground, g_get_monotonic_time());
  if (!meta) return 0;
  AttachTabView(meta->id, target, foreground);
  ScheduleIdleSuspendTimer();
  return meta->id;
}

uint64_t KajoBrowserWindow::OpenNewTabAfter(uint64_t parent_tab_id,
                                            const std::string& url,
                                            bool foreground,
                                            const std::string& group) {
  const std::string target = url.empty() ? DefaultNewTabUrl() : url;
  uint64_t anchor_id = parent_tab_id;
  if (parent_tab_id != 0 && parent_tab_id == child_chain_parent_id_ &&
      child_chain_last_id_ != 0 && web_model_find_tab(model_, child_chain_last_id_) != nullptr) {
    anchor_id = child_chain_last_id_;
  }
  KajoWebTabMeta* meta = web_model_add_tab_after(
      model_, anchor_id, target.c_str(), "Loading...",
      group.empty() ? nullptr : group.c_str(), FALSE, foreground, g_get_monotonic_time());
  if (!meta) return 0;
  AttachTabView(meta->id, target, foreground);
  if (!foreground && parent_tab_id != 0) {
    child_chain_parent_id_ = parent_tab_id;
    child_chain_last_id_ = meta->id;
  }
  ScheduleIdleSuspendTimer();
  return meta->id;
}

void KajoBrowserWindow::ShowTopbarToast(const std::string& msg) {
  if (closing_ || !topbar_browser_ || !topbar_browser_->GetMainFrame() || msg.empty()) return;
  const std::string js =
      "window.__kajoToast && window.__kajoToast(\"" + JsonEscape(msg) + "\");";
  topbar_browser_->GetMainFrame()->ExecuteJavaScript(
      js, topbar_browser_->GetMainFrame()->GetURL(), 0);
}

void KajoBrowserWindow::AppendMediaViewUnique(TabEntry* e, ChromeMediaView mv) {
  if (!e || e->media.size() >= 64) return;
  for (auto& existing : e->media) {
    if (existing.uri == mv.uri &&
        existing.rep_id == mv.rep_id &&
        existing.ytdlp_format_id == mv.ytdlp_format_id) {
      if (mv.size_bytes > 0 && existing.size_bytes <= 0) existing.size_bytes = mv.size_bytes;
      if (mv.has_drm) existing.has_drm = true;
      if (existing.headers.empty() && !mv.headers.empty()) existing.headers = mv.headers;
      if (existing.referer.empty() && !mv.referer.empty()) existing.referer = mv.referer;
      return;
    }
  }
  e->media.push_back(std::move(mv));
}

void KajoBrowserWindow::StartDownloadForMediaView(const ChromeMediaView& mv,
                                                  const std::string& title,
                                                  const std::string& fallback_referer) {
  if (closing_ || !media_dl_ || mv.uri.empty()) return;
  if (mv.has_drm) {
    ShowTopbarToast("DRM-protected stream cannot be downloaded");
    return;
  }

  const std::string effective_ua = !mv.user_agent.empty() ? mv.user_agent : cfg_.user_agent;
  std::string referer = !mv.referer.empty() ? mv.referer : fallback_referer;
  auto has_origin_hdr = [](const std::map<std::string, std::string>& hdrs) {
    for (const auto& kv : hdrs) {
      if (g_ascii_strcasecmp(kv.first.c_str(), "origin") == 0 && !kv.second.empty()) {
        return true;
      }
    }
    return false;
  };
  auto headers = mv.headers;
  if (!mv.origin.empty() && !has_origin_hdr(headers)) {
    headers["Origin"] = mv.origin;
  } else if (!referer.empty() && !has_origin_hdr(headers)) {
    g_autoptr(GUri) ref_uri = g_uri_parse(referer.c_str(), G_URI_FLAGS_NONE, nullptr);
    if (ref_uri) {
      const char* scheme = g_uri_get_scheme(ref_uri);
      const char* host = g_uri_get_host(ref_uri);
      const int port = g_uri_get_port(ref_uri);
      if (scheme && scheme[0] && host && host[0]) {
        std::string origin = std::string(scheme) + "://" + host;
        const bool is_default_port =
            port <= 0 ||
            (g_ascii_strcasecmp(scheme, "https") == 0 && port == 443) ||
            (g_ascii_strcasecmp(scheme, "http") == 0 && port == 80);
        if (!is_default_port) {
          origin += ":" + std::to_string(port);
        }
        headers["Origin"] = origin;
      }
    }
  }

  MediaFetchStreamFn fetcher = CreateCefMediaFetcher(
      request_context_, std::move(headers), referer, effective_ua, mv.uri);

  const bool is_stream = (mv.kind == "HLS" || mv.kind == "DASH" ||
                          mv.uri.find(".m3u8") != std::string::npos ||
                          mv.uri.find(".mpd") != std::string::npos);
  if (is_stream) {
    if (!ffmpeg_available_) {
      ShowTopbarToast("ffmpeg not installed");
      return;
    }
    ProxiedStreamRequest req;
    req.video_uri = mv.uri;
    req.audio_uri = mv.audio_uri;
    req.subtitle_uri = mv.subtitle_uri;
    req.kind = (mv.kind == "DASH" || mv.uri.find(".mpd") != std::string::npos) ? "DASH" : "HLS";
    req.dash_rep_id = mv.rep_id;
    req.suggested_title = title;
    req.download_dir = download_dir_;
    req.duration_sec = mv.duration_sec;
    req.audio_only = mv.is_audio_only;
    media_dl_->StartProxiedStream(req, std::move(fetcher));
    ShowTopbarToast("Saving stream via Chromium proxy + ffmpeg...");
  } else {
    ProgressiveDownloadRequest req;
    req.uri = mv.uri;
    req.suggested_title = title;
    req.suggested_filename = mv.suggested_filename;
    req.mime_type = mv.mime_type;
    req.download_dir = download_dir_;
    req.expected_size = mv.size_bytes;
    media_dl_->StartProgressiveDownload(req, std::move(fetcher));
    ShowTopbarToast("Downloading media...");
  }
}

void KajoBrowserWindow::StartStreamDownload(const std::string& uri,
                                            const std::string& title,
                                            const std::string& referer,
                                            const std::string& user_agent) {
  if (closing_ || !media_dl_ || uri.empty()) return;
  ChromeMediaView mv;
  mv.kind = (uri.find(".mpd") != std::string::npos)
                ? "DASH"
                : ((uri.find(".m3u8") != std::string::npos) ? "HLS" : "VIDEO");
  mv.uri = uri;
  mv.referer = referer;
  mv.user_agent = user_agent;
  if (TabEntry* e = ActiveEntry()) {
    for (const auto& existing : e->media) {
      if (existing.uri == uri || StripUrlFragment(existing.uri) == StripUrlFragment(uri)) {
        mv = existing;
        break;
      }
    }
  }
  std::string fb_ref;
  if (KajoWebTabMeta* act = web_model_get_active(model_)) {
    if (act->uri) fb_ref = act->uri;
  }
  StartDownloadForMediaView(mv, title, fb_ref);
}

void KajoBrowserWindow::StartYtDlpProbeForTab(uint64_t tab_id) {
  if (closing_ || !media_dl_ || !yt_dlp_available_) return;
  KajoWebTabMeta* t = web_model_find_tab(model_, tab_id);
  TabEntry* e = FindEntry(tab_id);
  if (!t || !e || !t->uri || e->ytdlp_probing) return;

  const std::string page_url = t->uri;
  if (page_url.rfind("http://", 0) != 0 && page_url.rfind("https://", 0) != 0) return;

  e->ytdlp_probing = true;
  e->ytdlp_probe_error.clear();
  e->last_probe_url = StripUrlFragment(page_url);
  PushStateImmediate();

  CefRefPtr<KajoBrowserWindow> self(this);
  const std::string ua = cfg_.user_agent;
  ExportNetscapeCookiesAsync(
      request_context_, page_url,
      [self, tab_id, page_url, ua](std::string cookie_file) {
        if (self->closing_ || !self->media_dl_) {
          if (!cookie_file.empty()) g_unlink(cookie_file.c_str());
          return;
        }
        self->media_dl_->ProbeYtDlpAsync(
            page_url, ua, page_url, cookie_file,
            [self, tab_id, page_url](bool ok, std::string title,
                                     std::vector<YtDlpFormatOption> formats, std::string err) {
              CefPostTask(TID_UI, new UiTask(
                  [self, tab_id, page_url, ok, title = std::move(title),
                   formats = std::move(formats), err = std::move(err)]() {
                    if (self->closing_) return;
                    TabEntry* te = self->FindEntry(tab_id);
                    if (!te) return;
                    te->ytdlp_probing = false;
                    if (!ok) {
                      te->ytdlp_probe_error = err;
                      self->PushStateImmediate();
                      return;
                    }
                    te->ytdlp_probe_error.clear();
                    te->media.erase(
                        std::remove_if(te->media.begin(), te->media.end(),
                                       [](const ChromeMediaView& m) { return m.source == "ytdlp"; }),
                        te->media.end());
                    for (const auto& f : formats) {
                      ChromeMediaView mv;
                      mv.kind = f.audio_only ? "AUDIO" : "VIDEO";
                      mv.label = (!title.empty() ? (title + " — " + f.label) : f.label);
                      mv.uri = "ytdlp://" + f.format_id + "#" + page_url;
                      mv.mime_type = f.ext;
                      mv.width = f.width;
                      mv.height = f.height;
                      mv.bandwidth = f.bandwidth;
                      mv.size_bytes = f.filesize;
                      mv.duration_sec = f.duration_sec;
                      mv.is_audio_only = f.audio_only;
                      mv.source = "ytdlp";
                      mv.ytdlp_format_id = f.format_id;
                      self->AppendMediaViewUnique(te, std::move(mv));
                    }
                    self->PushStateImmediate();
                  }));
            });
      });
}

void KajoBrowserWindow::ActivateTab(uint64_t tab_id) {
  const uint64_t prev_active = model_ ? model_->active_id : 0;
  if (!model_ || !web_model_activate(model_, tab_id, g_get_monotonic_time())) return;
  if (prev_active != tab_id) {
    if (ctxmenu_open_) DismissContextMenu(false);
    if (ac_visible_) HideAutocomplete();
    if (topbar_focused_) {
      topbar_focused_ = false;
      if (topbar_browser_ && topbar_browser_->GetMainFrame()) {
        topbar_browser_->GetMainFrame()->ExecuteJavaScript(
            "window.__kajoBlurOmnibar && window.__kajoBlurOmnibar();", "", 0);
      }
    }
    child_chain_parent_id_ = 0;
    child_chain_last_id_ = 0;
  }
  KajoWebTabMeta* target_meta = web_model_find_tab(model_, tab_id);
  TabEntry* existing = FindEntry(tab_id);
  if (target_meta && (target_meta->suspended || !existing || !existing->view)) {
    target_meta->suspended = FALSE;
    AttachTabView(tab_id, target_meta->uri ? target_meta->uri : DefaultNewTabUrl(),
                  false, /*from_activate=*/true);
  }
  for (auto& kv : tabs_) {
    const bool is_act = (kv.first == tab_id);
    if (kv.second.view) kv.second.view->SetVisible(is_act);
    if (is_act && kv.second.view && kv.second.browser && kv.second.browser->GetHost() &&
        overlay_mode_.empty() && !ctxmenu_open_ && !topbar_focused_) {
      FocusBrowserView(kv.second.view, kv.second.browser);
    }
  }
  if (target_meta) target_meta->suspended = FALSE;
  if (content_panel_) content_panel_->Layout();
  if (window_) window_->Layout();
  SyncJsDialogOverlay();
  UpdateOverlayBounds();
  ScheduleIdleSuspendTimer();
  PushStateImmediate();
}

void KajoBrowserWindow::DestroyTabView(CefRefPtr<CefBrowserView> view,
                                       CefRefPtr<CefBrowser> browser,
                                       CefRefPtr<CefTabClient> client) {
  if (client) client->DetachCallbacks();
  if (content_panel_ && view) {
    content_panel_->RemoveChildView(view);
  }
  ReapDetachedBrowserView(std::move(view), std::move(browser), closing_);
}

void KajoBrowserWindow::CloseTab(uint64_t tab_id) {
  if (!model_ || closing_) return;
  if (tab_id == child_chain_parent_id_ || tab_id == child_chain_last_id_) {
    child_chain_parent_id_ = 0;
    child_chain_last_id_ = 0;
  }
  const bool was_active = (model_->active_id == tab_id);
  if (ctxmenu_open_ && ctxmenu_tab_id_ == tab_id) {
    DismissContextMenu(false);
  }
  CancelPermissionsForTab(tab_id);
  CancelTabModalsForTab(tab_id, true);
  ClearUnresponsiveForTab(tab_id);
  reload_after_terminate_tabs_.erase(tab_id);
  if (adblock_) adblock_->RemoveTabBlockedCount(static_cast<int>(tab_id));
  auto it = tabs_.find(tab_id);
  if (it != tabs_.end()) {
    CefRefPtr<CefBrowserView> v = it->second.view;
    CefRefPtr<CefBrowser> b = it->second.browser;
    CefRefPtr<CefTabClient> c = it->second.client;
    tabs_.erase(it);
    DestroyTabView(std::move(v), std::move(b), std::move(c));
  }

  web_model_close_tab(model_, tab_id);
  if (model_->tabs->len == 0) {
    OpenNewTab(DefaultNewTabUrl(), true);
  } else if (was_active) {
    ActivateTab(model_->active_id);
  }
  PersistSession();
  ScheduleIdleSuspendTimer();
  PushStateToChrome();
}

void KajoBrowserWindow::OnTabRequestClose(uint64_t tab_id) {
  if (!closing_) CloseTab(tab_id);
}

void KajoBrowserWindow::ReopenClosedTab() {
  if (!model_) return;
  KajoWebTabMeta* reopened = web_model_reopen_closed(model_, g_get_monotonic_time());
  if (!reopened) return;
  const std::string uri = reopened->uri ? reopened->uri : DefaultNewTabUrl();
  AttachTabView(reopened->id, uri, true);
  PersistSession();
  ScheduleIdleSuspendTimer();
  PushStateToChrome();
}

void KajoBrowserWindow::DuplicateTab(uint64_t tab_id) {
  if (!model_) return;
  KajoWebTabMeta* src = web_model_find_tab(model_, tab_id);
  if (!src) return;
  const std::string uri = src->uri ? src->uri : DefaultNewTabUrl();
  const std::string grp = src->group ? src->group : "";
  std::string fav = src->favicon_url ? src->favicon_url : "";
  TabColorSchemeOverride src_scheme = TabColorSchemeOverride::AUTO;
  if (TabEntry* se = FindEntry(tab_id)) {
    if (fav.empty()) fav = se->favicon_url;
    src_scheme = se->color_scheme_override;
  }
  const uint64_t new_id = OpenNewTabAfter(tab_id, uri, true, grp);
  if (new_id) {
    if (!fav.empty()) {
      web_model_set_tab_favicon(model_, new_id, fav.c_str());
      if (TabEntry* ne = FindEntry(new_id)) ne->favicon_url = fav;
    }
    if (src_scheme != TabColorSchemeOverride::AUTO) {
      if (TabEntry* ne = FindEntry(new_id)) {
        ne->color_scheme_override = src_scheme;
      }
      ApplyTabColorScheme(new_id, false);
      PushStateToChrome();
    }
  }
  PersistSession();
}

bool KajoBrowserWindow::HasGrantedNotificationsForTab(const KajoWebTabMeta* t) {
  if (!t || !t->uri ||
      (!g_str_has_prefix(t->uri, "http://") && !g_str_has_prefix(t->uri, "https://"))) {
    return false;
  }
  const std::string origin = DeriveOriginFromUrl(t->uri);
  return !origin.empty() && QueryTabWebNotifyPermission(t->id, origin) == "granted";
}

bool KajoBrowserWindow::SuspendTab(uint64_t tab_id, bool manual, bool under_pressure) {
  if (!model_ || closing_) return false;
  KajoWebTabMeta* t = web_model_find_tab(model_, tab_id);
  if (!t || t->suspended || t->capture_active || t->download_active || t->form_dirty) {
    return false;
  }
  if (t->id == model_->active_id) {
    return false;
  }
  if (!manual) {
    if (t->audible || HasGrantedNotificationsForTab(t)) {
      return false;
    }
    if (under_pressure) {
      const gint64 now = g_get_monotonic_time();
      if (!web_model_can_suspend_under_pressure(model_, t, TRUE) ||
          (now - t->last_active_us) < kRssEvictMinIdleUs) {
        return false;
      }
    } else if (!web_model_can_suspend(model_, t, suspend_idle_min_, g_get_monotonic_time())) {
      return false;
    }
  }
  CancelPermissionsForTab(tab_id);
  CancelTabModalsForTab(tab_id, true);
  ClearUnresponsiveForTab(tab_id);
  reload_after_terminate_tabs_.erase(tab_id);
  if (auto it = tabs_.find(tab_id); it != tabs_.end()) {
    CefRefPtr<CefBrowserView> v = it->second.view;
    CefRefPtr<CefBrowser> b = it->second.browser;
    CefRefPtr<CefTabClient> c = it->second.client;
    it->second.client = nullptr;
    it->second.view = nullptr;
    it->second.browser = nullptr;
    it->second.can_go_back = false;
    it->second.can_go_forward = false;
    it->second.media.clear();
    DestroyTabView(std::move(v), std::move(b), std::move(c));
  }
  t->suspended = TRUE;
  t->loading = FALSE;
  t->audible = FALSE;
  t->form_dirty = FALSE;
  return true;
}

void KajoBrowserWindow::SweepIdleTabs() {
  if (!model_ || closing_ || suspend_idle_min_ <= 0) return;
  const gint64 now = g_get_monotonic_time();
  if (window_active_) {
    if (KajoWebTabMeta* act = web_model_get_active(model_)) {
      act->last_active_us = now;
    }
  }
  std::vector<uint64_t> to_suspend;
  for (guint i = 0; i < model_->tabs->len; ++i) {
    const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
    if (web_model_can_suspend(model_, t, suspend_idle_min_, now) &&
        !HasGrantedNotificationsForTab(t)) {
      to_suspend.push_back(t->id);
    }
  }
  bool any = false;
  for (uint64_t tid : to_suspend) {
    if (SuspendTab(tid, false, false)) any = true;
  }
  if (any) PushStateToChrome();
}

bool KajoBrowserWindow::HasPressureEligibleBackgroundTab() {
  if (!model_ || closing_) return false;
  for (guint i = 0; i < model_->tabs->len; ++i) {
    const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
    if (web_model_can_suspend_under_pressure(model_, t, TRUE) &&
        !HasGrantedNotificationsForTab(t)) {
      return true;
    }
  }
  return false;
}

std::optional<uint64_t> KajoBrowserWindow::PickPressureEvictionVictim() {
  if (!model_ || closing_) return std::nullopt;
  const gint64 now = g_get_monotonic_time();
  std::vector<PressureTabCandidate> candidates;
  candidates.reserve(model_->tabs->len);
  for (guint i = 0; i < model_->tabs->len; ++i) {
    const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
    if (web_model_can_suspend_under_pressure(model_, t, TRUE) &&
        !HasGrantedNotificationsForTab(t)) {
      candidates.push_back({t->id, t->last_active_us, t->pinned != FALSE});
    }
  }
  return SelectPressureVictim(candidates, now, kRssEvictMinIdleUs);
}

void KajoBrowserWindow::ScheduleRssMonitorTimer(int64_t delay_ms) {
  if (closing_) return;
  const uint64_t gen = ++rss_timer_gen_;
  rss_timer_armed_ = true;
  CefRefPtr<KajoBrowserWindow> self(this);
  auto run_fn = [self, gen]() {
    if (self->closing_ || self->rss_timer_gen_ != gen) return;
    self->RunRssBudgetCheck(gen);
  };
  if (delay_ms <= 0) {
    CefPostTask(TID_UI, new UiTask(std::move(run_fn)));
  } else {
    CefPostDelayedTask(TID_UI, new UiTask(std::move(run_fn)), delay_ms);
  }
}

void KajoBrowserWindow::EnsureRssMonitorState(bool force_immediate) {
  if (closing_) return;
  if (memory_limit_mb_ <= 0 || !HasPressureEligibleBackgroundTab()) {
    ++rss_timer_gen_;
    rss_timer_armed_ = false;
    rss_budget_.Reset();
    return;
  }
  if (force_immediate) {
    ScheduleRssMonitorTimer(0);
  } else if (!rss_timer_armed_) {
    ScheduleRssMonitorTimer(kRssPollIntervalMs);
  }
}

void KajoBrowserWindow::RunRssBudgetCheck(uint64_t gen) {
  if (closing_ || rss_timer_gen_ != gen) return;
  if (memory_limit_mb_ <= 0 || !HasPressureEligibleBackgroundTab()) {
    rss_timer_armed_ = false;
    rss_budget_.Reset();
    return;
  }
  const pid_t root_pid = getpid();
  std::shared_ptr<WindowCallbackGate> gate = callback_gate_;
  CefPostTask(TID_FILE_USER_VISIBLE, new UiTask([gate, gen, root_pid]() {
    if (!gate || !gate->alive.load(std::memory_order_acquire)) return;
    const uint64_t rss_bytes = MeasureProcessTreeRssBytes(root_pid);
    if (!gate->alive.load(std::memory_order_acquire)) return;
    CefPostTask(TID_UI, new UiTask([gate, gen, rss_bytes]() {
      CEF_REQUIRE_UI_THREAD();
      if (KajoBrowserWindow* self = gate->GetIfAlive()) {
        self->HandleRssMeasurement(gen, rss_bytes);
      }
    }));
  }));
}

void KajoBrowserWindow::HandleRssMeasurement(uint64_t gen, uint64_t rss_bytes) {
  if (closing_ || rss_timer_gen_ != gen) return;
  rss_timer_armed_ = false;

  const bool has_eligible = HasPressureEligibleBackgroundTab();
  const RssBudgetDecision decision =
      rss_budget_.Evaluate(rss_bytes, memory_limit_mb_, has_eligible);
  if (decision == RssBudgetDecision::kStop) {
    return;
  }
  if (decision == RssBudgetDecision::kEvictAndCooldown) {
    bool evicted = false;
    if (auto victim = PickPressureEvictionVictim()) {
      if (SuspendTab(*victim, false, true)) {
        PushStateToChrome();
        evicted = true;
      }
    }
    if (HasPressureEligibleBackgroundTab()) {
      ScheduleRssMonitorTimer(evicted ? kRssEvictCooldownMs : kRssPollIntervalMs);
    } else {
      rss_budget_.Reset();
    }
    ScheduleIdleSuspendTimer();
    return;
  }
  if (HasPressureEligibleBackgroundTab()) {
    ScheduleRssMonitorTimer(kRssPollIntervalMs);
  }
}

void KajoBrowserWindow::ScheduleIdleSuspendTimer() {
  if (closing_) return;
  const uint64_t gen = ++suspend_timer_gen_;

  if (model_ && suspend_idle_min_ > 0) {
    std::vector<int64_t> eligible_last_active_us;
    eligible_last_active_us.reserve(model_->tabs->len);
    for (guint i = 0; i < model_->tabs->len; ++i) {
      const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
      if (web_model_is_suspend_eligible(model_, t, FALSE) &&
          !HasGrantedNotificationsForTab(t)) {
        eligible_last_active_us.push_back(t->last_active_us);
      }
    }
    if (auto delay_ms = ComputeNextIdleDelayMs(
            eligible_last_active_us, suspend_idle_min_, g_get_monotonic_time())) {
      CefRefPtr<KajoBrowserWindow> self(this);
      auto task_fn = [self, gen]() {
        if (self->closing_ || self->suspend_timer_gen_ != gen) return;
        self->SweepIdleTabs();
        self->ScheduleIdleSuspendTimer();
      };
      if (*delay_ms <= 0) {
        CefPostTask(TID_UI, new UiTask(std::move(task_fn)));
      } else {
        CefPostDelayedTask(TID_UI, new UiTask(std::move(task_fn)), *delay_ms);
      }
    }
  }

  EnsureRssMonitorState(/*force_immediate=*/false);
}

void KajoBrowserWindow::PeekRailTemporarily(int duration_ms) {
  if (rail_mode_ != KAJO_WEB_RAIL_AUTOHIDE || closing_) return;
  if (!rail_hover_open_) {
    rail_hover_open_ = true;
    ApplyRailSizing();
    PushStateImmediate();
  }
  const uint64_t gen = ++rail_hover_gen_;
  CefRefPtr<KajoBrowserWindow> self(this);
  CefPostDelayedTask(TID_UI, new UiTask([self, gen]() {
    if (self->closing_ || self->rail_hover_gen_ != gen) return;
    if (self->rail_mode_ == KAJO_WEB_RAIL_AUTOHIDE &&
        self->rail_hover_open_ && self->rail_hold_count_ == 0) {
      self->rail_hover_open_ = false;
      self->ApplyRailSizing();
      self->PushStateImmediate();
    }
  }), duration_ms);
}

void KajoBrowserWindow::FocusOmnibar() {
  if (ctxmenu_open_) DismissContextMenu(false);
  if (topbar_mode_ == KAJO_WEB_TOPBAR_AUTOHIDE && !topbar_hover_open_) {
    topbar_hover_open_ = true;
    ++topbar_hover_gen_;
  }
  topbar_focused_ = true;
  ApplyTopbarSizing();
  PushStateImmediate();
  if (topbar_view_ && topbar_browser_ && topbar_browser_->GetMainFrame()) {
    FocusBrowserView(topbar_view_, topbar_browser_);
    std::string active_url;
    if (KajoWebTabMeta* act = web_model_get_active(model_)) {
      if (act->uri) active_url = act->uri;
    }
    topbar_browser_->GetMainFrame()->ExecuteJavaScript(
        "window.__kajoFocusOmnibar && window.__kajoFocusOmnibar(\"" +
            JsonEscape(active_url) + "\");",
        "", 0);
  }
}

void KajoBrowserWindow::OpenBookmarkPopover() {
  KajoWebTabMeta* t = web_model_get_active(model_);
  if (!t || !t->uri || !storage_) return;
  g_autofree gchar* existing_uuid = nullptr;
  if (!web_storage_is_bookmarked(storage_, t->uri, &existing_uuid)) {
    g_autofree gchar* uuid = g_uuid_string_random();
    KajoWebBookmark* bm = web_bookmark_new(
        uuid, (t->title && t->title[0]) ? t->title : t->uri,
        t->uri, "", g_get_real_time() / 1000, FALSE);
    web_storage_upsert_bookmark(storage_, bm);
    web_bookmark_free(bm);
    RefreshStorageCache();
  }
  if (topbar_mode_ == KAJO_WEB_TOPBAR_AUTOHIDE && !topbar_hover_open_) {
    topbar_hover_open_ = true;
    ApplyTopbarSizing();
  }
  if (overlay_mode_ == "bookmark") {
    CloseOverlay();
  } else {
    ToggleOverlay("bookmark");
  }
}

void KajoBrowserWindow::ResolvePermissionReq(PendingPermissionReq& req, bool allow, bool persist) {
  if (persist && !cfg_.private_mode && !req.origin.empty() && !req.perm_key.empty() &&
      coord_ && coord_->SharedPermissions()) {
    coord_->SharedPermissions()->Set(req.origin, req.perm_key, allow);
    coord_->SaveSharedPermissions();
  }
  if (req.media_cb) {
    if (allow) {
      req.media_cb->Continue(req.media_perms);
      if (model_) {
        if (KajoWebTabMeta* t = web_model_find_tab(model_, req.tab_id)) {
          t->capture_active = TRUE;
        }
      }
    } else {
      req.media_cb->Cancel();
    }
    req.media_cb = nullptr;
    ScheduleIdleSuspendTimer();
  }
  if (req.prompt_cb) {
    req.prompt_cb->Continue(allow ? CEF_PERMISSION_RESULT_ACCEPT : CEF_PERMISSION_RESULT_DENY);
    req.prompt_cb = nullptr;
  }
  if (req.notify_js_req_id >= 0) {
    if (allow && !persist && coord_) {
      coord_->GrantSessionNotification(req.notify_origin);
    }
    DeliverNotifyPermResult(req.tab_id, req.notify_js_req_id, req.notify_origin,
                            allow ? "granted" : "denied");
    req.notify_js_req_id = -1;
    ScheduleIdleSuspendTimer();
  }
}

void KajoBrowserWindow::RespondActivePermission(uint64_t req_id, const std::string& decision) {
  for (auto it = pending_permissions_.begin(); it != pending_permissions_.end(); ++it) {
    if (it->req_id == req_id) {
      PendingPermissionReq req = std::move(*it);
      pending_permissions_.erase(it);
      if (decision == "once") ResolvePermissionReq(req, true, false);
      else if (decision == "always") ResolvePermissionReq(req, true, true);
      else if (decision == "deny") ResolvePermissionReq(req, false, true);
      else ResolvePermissionReq(req, false, false);
      break;
    }
  }
  UpdateOverlayBounds();
  PushStateImmediate();
}

void KajoBrowserWindow::CancelPermissionsForTab(uint64_t tab_id) {
  bool removed = false;
  for (auto it = pending_permissions_.begin(); it != pending_permissions_.end();) {
    if (it->tab_id == tab_id) {
      PendingPermissionReq req = std::move(*it);
      it = pending_permissions_.erase(it);
      ResolvePermissionReq(req, false, false);
      removed = true;
    } else {
      ++it;
    }
  }
  if (removed) UpdateOverlayBounds();
}

void KajoBrowserWindow::NavigateActive(const std::string& raw_input) {
  if (raw_input.empty()) return;
  if (KajoWebTabMeta* act = web_model_get_active(model_)) {
    act->last_active_us = g_get_monotonic_time();
  }
  std::string target;
  if (raw_input.rfind("chrome://", 0) == 0 ||
      raw_input.rfind("devtools://", 0) == 0 ||
      raw_input.rfind("view-source:", 0) == 0) {
    target = raw_input;
  } else {
    g_autofree gchar* resolved = web_model_resolve_input(
        raw_input.c_str(),
        static_cast<KajoWebSearchEngine>(search_engine_),
        search_custom_url_.empty() ? nullptr : search_custom_url_.c_str());
    target = resolved ? resolved : raw_input;
  }
  HideAutocomplete();
  CloseOverlay();
  if (TabEntry* e = ActiveEntry()) {
    if (e->browser && e->browser->GetMainFrame()) {
      e->browser->GetMainFrame()->LoadURL(target);
      if (e->view) FocusBrowserView(e->view, e->browser);
    }
  }
}

void KajoBrowserWindow::ToggleActiveBookmark() {
  KajoWebTabMeta* t = web_model_get_active(model_);
  if (!t || !t->uri || !storage_) return;
  g_autofree gchar* existing_uuid = nullptr;
  if (web_storage_is_bookmarked(storage_, t->uri, &existing_uuid) && existing_uuid) {
    web_storage_delete_bookmark(storage_, existing_uuid);
  } else {
    g_autofree gchar* uuid = g_uuid_string_random();
    KajoWebBookmark* bm = web_bookmark_new(
        uuid, (t->title && t->title[0]) ? t->title : t->uri,
        t->uri, "", g_get_real_time() / 1000, FALSE);
    web_storage_upsert_bookmark(storage_, bm);
    web_bookmark_free(bm);
  }
  RefreshStorageCache();
  PushStateImmediate();
}

void KajoBrowserWindow::ToggleOverlay(const std::string& mode) {
  HideAutocomplete();
  if (ctxmenu_open_) DismissContextMenu(false);
  if (overlay_mode_ == mode) {
    CloseOverlay();
    return;
  }
  overlay_mode_ = mode;
  if (mode == "palette") BuildPalette("");
  if (mode == "downloads") downloads_unseen_complete_ = false;
  UpdateOverlayBounds();
  PushStateImmediate();
  if (overlay_ready_ && overlay_view_ && overlay_browser_) {
    FocusBrowserView(overlay_view_, overlay_browser_);
    if (auto f = overlay_browser_->GetMainFrame()) {
      f->ExecuteJavaScript("window.__kajoOverlayFocus && window.__kajoOverlayFocus();", f->GetURL(), 0);
    }
  }
}

void KajoBrowserWindow::CloseOverlay() {
  if (overlay_mode_.empty()) return;
  if (overlay_mode_ == "jsdialog") {
    if (const PendingJsDialog* active_dlg = ActiveTabJsDialog()) {
      RespondJsDialog(active_dlg->req_id, active_dlg->kind == "alert", "");
      return;
    }
  } else if (overlay_mode_ == "auth") {
    if (const PendingAuthReq* active_auth = ActiveTabAuthReq()) {
      RespondAuthReq(active_auth->req_id, false, "", "");
      return;
    }
  } else if (overlay_mode_ == "certerror") {
    if (const PendingCertError* active_ce = ActiveTabCertError()) {
      RespondCertError(active_ce->req_id, false);
      return;
    }
  } else if (overlay_mode_ == "ext_proto") {
    if (const PendingExtProtocol* active_ep = ActiveTabExtProtocol()) {
      RespondExtProtocol(active_ep->req_id, false);
      return;
    }
  }
  if (overlay_mode_ == "find") {
    if (TabEntry* e = ActiveEntry()) {
      if (e->browser && e->browser->GetHost()) e->browser->GetHost()->StopFinding(true);
    }
    find_count_ = 0;
    find_active_ = 0;
  }
  overlay_mode_.clear();
  if (overlay_ctrl_) overlay_ctrl_->SetVisible(false);
  if (overlay_view_) ScheduleOverlayReap(ROLE_OVERLAY);
  if (TabEntry* e = ActiveEntry()) {
    if (e->view) FocusBrowserView(e->view, e->browser);
  }
  PushStateToChrome();
}

void KajoBrowserWindow::HideAutocomplete() {
  if (!ac_visible_ && ac_results_.empty()) return;
  ac_visible_ = false;
  ac_selected_idx_ = -1;
  ac_results_.clear();
  if (ac_ctrl_) ac_ctrl_->SetVisible(false);
  if (ac_view_ && !topbar_focused_) ScheduleOverlayReap(ROLE_AC);
  PushStateToChrome();
}

void KajoBrowserWindow::BuildAutocomplete(const std::string& query) {
  ac_query_ = query;
  ac_selected_idx_ = -1;
  ac_results_.clear();
  if (query.empty()) {
    HideAutocomplete();
    return;
  }
  /* Open tabs matching */
  for (guint i = 0; model_ && i < model_->tabs->len && ac_results_.size() < 4; ++i) {
    const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
    if (ContainsInsensitive(t->title ? t->title : "", query) ||
        ContainsInsensitive(t->uri ? t->uri : "", query)) {
      ChromeSuggestionView s;
      s.kind = "tab";
      s.label = t->title ? t->title : "";
      s.sublabel = t->uri ? t->uri : "";
      s.action = "activate_tab";
      s.tab_id = t->id;
      ac_results_.push_back(s);
    }
  }
  /* History + Bookmarks via SQLite */
  if (storage_) {
    GPtrArray* bms = web_storage_list_bookmarks(storage_, FALSE);
    for (guint i = 0; bms && i < bms->len && ac_results_.size() < 7; ++i) {
      const auto* b = static_cast<const KajoWebBookmark*>(g_ptr_array_index(bms, i));
      if (ContainsInsensitive(b->title ? b->title : "", query) ||
          ContainsInsensitive(b->uri ? b->uri : "", query)) {
        ChromeSuggestionView s;
        s.kind = "bookmark";
        s.label = b->title ? b->title : b->uri;
        s.sublabel = b->uri ? b->uri : "";
        s.action = "navigate";
        s.payload = s.sublabel;
        ac_results_.push_back(s);
      }
    }
    if (bms) g_ptr_array_unref(bms);

    GPtrArray* hist = web_storage_search_history(storage_, query.c_str(), 6);
    for (guint i = 0; hist && i < hist->len && ac_results_.size() < 10; ++i) {
      const auto* h = static_cast<const KajoWebHistoryEntry*>(g_ptr_array_index(hist, i));
      ChromeSuggestionView s;
      s.kind = "history";
      s.label = (h->title && h->title[0]) ? h->title : (h->uri ? h->uri : "");
      s.sublabel = h->uri ? h->uri : "";
      s.action = "navigate";
      s.payload = s.sublabel;
      ac_results_.push_back(s);
    }
    if (hist) g_ptr_array_unref(hist);
  }
  /* Fallback explicit search/navigate entry */
  ChromeSuggestionView direct;
  direct.kind = "search";
  direct.label = "Go / Search: " + query;
  direct.sublabel = "Press Enter to navigate";
  direct.action = "navigate";
  direct.payload = query;
  ac_results_.push_back(direct);

  ac_visible_ = true;
  UpdateOverlayBounds();
  PushStateImmediate();
}

void KajoBrowserWindow::BuildPalette(const std::string& query) {
  palette_query_ = query;
  palette_results_.clear();

  struct BuiltinCmd { const char* label; const char* sub; const char* act; const char* pay; };
  const BuiltinCmd cmds[] = {
      {"New Tab", "Ctrl+T", "new_tab", ""},
      {"Close Active Tab", "Ctrl+W", "close_active_tab", ""},
      {"Reopen Closed Tab", "Ctrl+Shift+T", "reopen_tab", ""},
      {"Duplicate Active Tab", "Tab Action", "duplicate_active_tab", ""},
      {"Focus Omnibar", "Ctrl+L · Alt+D", "focus_omnibar", ""},
      {"Hard Reload Active Tab", "Ctrl+Shift+R", "hard_reload", ""},
      {"Mute / Unmute Active Tab", "Ctrl+M", "mute_active_tab", ""},
      {"Pin / Unpin Active Tab", "Tab Action", "pin_active_tab", ""},
      {"Suspend Inactive Tabs Now", "Memory Saver", "suspend_inactive_tabs", ""},
      {"Toggle Vertical Tab Rail", "Ctrl+B", "toggle_rail", ""},
      {"Cycle Rail Mode (Compact/Pinned/Autohide)", "Layout", "cycle_rail_mode", ""},
      {"Toggle Top Bar Autohide (Zen Mode)", "Ctrl+Shift+U", "toggle_topbar_mode", ""},
      {"Bookmark Page", "Ctrl+D", "open_bookmark_popover", ""},
      {"Cycle Active Tab Theme (Auto / Light / Dark)", "prefers-color-scheme", "cycle_tab_theme", ""},
      {"Find in Page", "Ctrl+F", "open_find", ""},
      {"Print / Save as PDF", "Ctrl+P", "print_active_tab", ""},
      {"View Page Source", "Ctrl+U", "view_source", ""},
      {"Open Downloads Overlay", "Ctrl+J", "open_downloads_overlay", ""},
      {"Open Video & Media Downloader", "Ctrl+Shift+V", "open_media_overlay", ""},
      {"Open Profiles & Private Switcher", "Ctrl+Shift+M", "open_profiles_overlay", ""},
      {"Open Adblock Dashboard", "kajo://adblock", "open_kajo_page", "kajo://adblock"},
      {"Open GPU & VA-API Diagnostics", "kajo://gpu", "open_kajo_page", "kajo://gpu"},
      {"Open Bookmarks Manager", "kajo://bookmarks", "open_kajo_page", "kajo://bookmarks"},
      {"Open History Manager", "kajo://history", "open_kajo_page", "kajo://history"},
      {"Open Downloads Manager", "kajo://downloads", "open_kajo_page", "kajo://downloads"},
      {"Open Site Permissions", "kajo://permissions", "open_kajo_page", "kajo://permissions"},
      {"Install Site as Web App", "Chromeless Window", "open_install_app", ""},
      {"Manage Web Apps", "kajo://apps", "open_kajo_page", "kajo://apps"},
      {"Open Web Settings", "Ctrl+, · kajo-settings", "open_settings", ""},
      {"Toggle Niri Float / Tile", "Compositor", "toggle_float", ""},
      {"Open Private Window", "Ctrl+Shift+N", "launch_private", ""},
  };
  for (const auto& c : cmds) {
    if (ContainsInsensitive(c.label, query) || ContainsInsensitive(c.sub, query)) {
      ChromeSuggestionView v;
      v.kind = "command";
      v.label = c.label;
      v.sublabel = c.sub;
      v.action = c.act;
      v.payload = c.pay;
      palette_results_.push_back(v);
    }
  }
  for (guint i = 0; model_ && i < model_->tabs->len; ++i) {
    const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, i));
    if (ContainsInsensitive(t->title ? t->title : "", query) ||
        ContainsInsensitive(t->uri ? t->uri : "", query)) {
      ChromeSuggestionView v;
      v.kind = "tab";
      v.label = t->title ? t->title : "Tab";
      v.sublabel = t->uri ? t->uri : "";
      v.action = "activate_tab";
      v.tab_id = t->id;
      palette_results_.push_back(v);
    }
  }
}

void KajoBrowserWindow::StartFilterListUpdates() {
  if (filter_update_busy_ || !adblock_ || closing_) return;
  const auto specs = GetDefaultFilterListSpecs();
  filter_update_busy_ = true;
  filter_updates_pending_ = specs.size();
  filter_updates_ok_ = 0;
  filter_updates_failed_ = 0;
  filter_update_status_ = "Downloading filter lists (0/" + std::to_string(specs.size()) + ")...";
  active_filter_reqs_.clear();
  PushStateToChrome();

  for (const auto& spec : specs) {
    CefRefPtr<CefRequest> req = CefRequest::Create();
    req->SetURL(spec.url);
    req->SetMethod("GET");
    auto r = CefURLRequest::Create(req, new FilterDownloadClient(this, spec.slug), request_context_);
    if (r) active_filter_reqs_.push_back(r);
  }
}

void KajoBrowserWindow::HandleFilterListDownloadComplete(const std::string& id,
                                                       bool ok,
                                                       int http_status,
                                                       const std::string& body) {
  if (closing_) return;
  if (ok && !body.empty() && adblock_) {
    std::shared_ptr<WindowCallbackGate> gate = callback_gate_;
    std::shared_ptr<CefAdblockEngine> eng = adblock_;
    std::string body_copy = body;
    CefPostTask(TID_FILE_USER_VISIBLE, new UiTask([gate, eng, id, body_copy, http_status]() {
      const bool wrote = eng ? eng->WriteListFileOnly(id, body_copy) : false;
      if (!gate || !gate->alive.load(std::memory_order_acquire)) return;
      CefPostTask(TID_UI, new UiTask([gate, id, wrote, http_status]() {
        CEF_REQUIRE_UI_THREAD();
        if (KajoBrowserWindow* self = gate->GetIfAlive()) {
          self->FinishFilterListWriteOnUi(id, wrote, http_status);
        }
      }));
    }));
    return;
  }
  FinishFilterListWriteOnUi(id, false, http_status);
}

void KajoBrowserWindow::FinishFilterListWriteOnUi(const std::string& id,
                                                  bool wrote_ok,
                                                  int http_status) {
  if (closing_) return;
  if (wrote_ok) {
    ++filter_updates_ok_;
  } else {
    ++filter_updates_failed_;
    if (http_status > 0) {
      filter_update_status_ = "List '" + id + "' HTTP " + std::to_string(http_status);
    }
  }
  if (filter_updates_pending_ > 0) --filter_updates_pending_;
  if (filter_updates_pending_ == 0) {
    active_filter_reqs_.clear();
    filter_update_status_ = "Compiling filter lists...";
    PushStateToChrome();
    std::shared_ptr<WindowCallbackGate> gate = callback_gate_;
    std::shared_ptr<CefAdblockEngine> eng = adblock_;
    std::string custom_path = adblock_custom_rules_path_;
    size_t ok_cnt = filter_updates_ok_;
    size_t fail_cnt = filter_updates_failed_;
    CefPostTask(TID_FILE_USER_VISIBLE, new UiTask([gate, eng, custom_path, ok_cnt, fail_cnt]() {
      if (eng) eng->ReloadFromDisk(custom_path);
      if (!gate || !gate->alive.load(std::memory_order_acquire)) return;
      CefPostTask(TID_UI, new UiTask([gate, ok_cnt, fail_cnt]() {
        CEF_REQUIRE_UI_THREAD();
        if (KajoBrowserWindow* self = gate->GetIfAlive()) {
          if (!self->closing_) self->FinishFilterListReloadOnUi(ok_cnt, fail_cnt);
        }
      }));
    }));
  } else {
    filter_update_status_ = "Downloading filter lists (" +
                            std::to_string(filter_updates_ok_ + filter_updates_failed_) + "/" +
                            std::to_string(filter_updates_ok_ + filter_updates_failed_ + filter_updates_pending_) + ")...";
    PushStateToChrome();
  }
}

void KajoBrowserWindow::FinishFilterListReloadOnUi(size_t ok_count, size_t fail_count) {
  filter_update_busy_ = false;
  const size_t total_rules = adblock_ ? adblock_->GetRuleCount() : 0;
  if (fail_count > 0 && ok_count == 0) {
    filter_update_status_ = "Update failed (" + std::to_string(fail_count) + " lists failed; " +
                            std::to_string(total_rules) + " baseline rules active)";
  } else if (fail_count > 0) {
    filter_update_status_ = "Updated " + std::to_string(ok_count) + " lists (" +
                            std::to_string(fail_count) + " failed) · " +
                            std::to_string(total_rules) + " rules";
  } else {
    filter_update_status_ = "Updated all " + std::to_string(ok_count) + " lists · " +
                            std::to_string(total_rules) + " rules";
  }
  PushStateImmediate();

  /* Reload any open internal adblock/newtab tab so live rule counts show up cleanly */
  for (auto& kv : tabs_) {
    KajoWebTabMeta* t = web_model_find_tab(model_, kv.first);
    if (t && t->uri &&
        (strncmp(t->uri, "kajo://adblock", 14) == 0 ||
         strncmp(t->uri, "kajo://newtab", 13) == 0)) {
      CefRefPtr<CefBrowser> b = kv.second.browser
                                    ? kv.second.browser
                                    : (kv.second.view ? kv.second.view->GetBrowser() : nullptr);
      if (b) b->ReloadIgnoreCache();
    }
  }
}

}  // namespace kajo_web
