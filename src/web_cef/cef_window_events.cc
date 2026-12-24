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

bool KajoBrowserWindow::OnAccelerator(CefRefPtr<CefWindow> window, int command_id) {
  switch (command_id) {
    case ACCEL_NEW_TAB:
      OpenNewTab(DefaultNewTabUrl(), true);
      return true;
    case ACCEL_CLOSE_TAB:
      if (model_ && model_->active_id) CloseTab(model_->active_id);
      return true;
    case ACCEL_REOPEN_TAB:
      ReopenClosedTab();
      return true;
    case ACCEL_FOCUS_OMNIBAR:
      FocusOmnibar();
      return true;
    case ACCEL_PALETTE:
      ToggleOverlay("palette");
      return true;
    case ACCEL_FIND:
      ToggleOverlay("find");
      return true;
    case ACCEL_RELOAD:
      ReloadActiveTab(false);
      return true;
    case ACCEL_HARD_RELOAD:
      ReloadActiveTab(true);
      return true;
    case ACCEL_TOGGLE_RAIL:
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
      return true;
    case ACCEL_TOGGLE_TOPBAR:
      topbar_mode_ = (topbar_mode_ == KAJO_WEB_TOPBAR_ALWAYS)
                         ? KAJO_WEB_TOPBAR_AUTOHIDE
                         : KAJO_WEB_TOPBAR_ALWAYS;
      topbar_hover_open_ = false;
      ++topbar_hover_gen_;
      PersistTopbarMode(topbar_mode_);
      RebuildLayout();
      PushStateImmediate();
      return true;
    case ACCEL_BOOKMARK:
      OpenBookmarkPopover();
      return true;
    case ACCEL_MUTE_TAB:
      if (model_ && model_->active_id) {
        if (KajoWebTabMeta* t = web_model_find_tab(model_, model_->active_id)) {
          t->muted = !t->muted;
          if (TabEntry* e = FindEntry(t->id)) {
            if (e->browser && e->browser->GetHost()) {
              e->browser->GetHost()->SetAudioMuted(t->muted);
            }
          }
          PushStateImmediate();
        }
      }
      return true;
    case ACCEL_DOWNLOADS:
      ToggleOverlay("downloads");
      return true;
    case ACCEL_MEDIA:
      ToggleOverlay("media");
      return true;
    case ACCEL_PROFILES:
      ToggleOverlay("profiles");
      return true;
    case ACCEL_PRIVATE_WINDOW: {
      const char* argv[] = {cfg_.exe_path.c_str(), "--private", nullptr};
      kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
      return true;
    }
    case ACCEL_SETTINGS: {
      const char* argv[] = {"kajo-settings", "--page", "web", nullptr};
      kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
      return true;
    }
    case ACCEL_FULLSCREEN:
      user_fullscreen_ = !user_fullscreen_;
      if (window_) {
        window_->SetFullscreen(IsFullscreen());
      }
      ApplyDraggableRegions();
      RebuildLayout();
      UpdateOverlayBounds();
      return true;
    case ACCEL_DEVTOOLS:
      if (!developer_extras_) return true;
      if (TabEntry* e = ActiveEntry()) {
        if (e->browser && e->browser->GetHost()) {
          CefWindowInfo wi;
          CefBrowserSettings bs;
          e->browser->GetHost()->ShowDevTools(wi, nullptr, bs, CefPoint());
        }
      }
      return true;
    case ACCEL_VIEW_SOURCE:
      if (KajoWebTabMeta* act = web_model_get_active(model_)) {
        const std::string url = act->uri ? act->uri : "";
        if ((url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0 ||
             url.rfind("file://", 0) == 0) &&
            url.rfind("view-source:", 0) != 0) {
          const std::string grp = act->group ? act->group : "";
          OpenNewTabAfter(act->id, "view-source:" + url, true, grp);
        }
      }
      return true;
    case ACCEL_PRINT:
      PrintActiveTab();
      return true;
    case ACCEL_QUIT:
      if (window_) window_->Close();
      return true;
    default:
      return false;
  }
}

bool KajoBrowserWindow::OnTabShortcut(uint64_t /*tab_id*/, const CefKeyEvent& event) {
  if (event.type != KEYEVENT_RAWKEYDOWN) return false;
  const bool ctrl = (event.modifiers & EVENTFLAG_CONTROL_DOWN) != 0;
  const bool shift = (event.modifiers & EVENTFLAG_SHIFT_DOWN) != 0;
  const bool alt = (event.modifiers & EVENTFLAG_ALT_DOWN) != 0;
  const int vk = event.windows_key_code;

  /* Pre-key browser-reserved shortcuts (match ClassifyTabShortcutPhase::kPreKeyReserved). */
  if (ctrl && !alt) {
    if (vk == 'T') return OnAccelerator(window_, shift ? ACCEL_REOPEN_TAB : ACCEL_NEW_TAB);
    if (vk == 'W' && !shift) return OnAccelerator(window_, ACCEL_CLOSE_TAB);
    if (vk == 'Q' && !shift) return OnAccelerator(window_, ACCEL_QUIT);
    if (vk == 'L' && !shift) return OnAccelerator(window_, ACCEL_FOCUS_OMNIBAR);
    if (vk == 'U' && shift) return OnAccelerator(window_, ACCEL_TOGGLE_TOPBAR);
    if (vk == 'N' && shift) return OnAccelerator(window_, ACCEL_PRIVATE_WINDOW);
    if (vk == 0xBC /*VK_OEM_COMMA*/ && !shift) return OnAccelerator(window_, ACCEL_SETTINGS);
    if (vk == 0x09 /*VK_TAB*/) {
      if (model_) {
        guint64 next_id = web_model_cycle_visual(model_, !shift);
        if (next_id) {
          ActivateTab(next_id);
          PeekRailTemporarily(1200);
        }
      }
      return true;
    }
  }
  if (alt && !ctrl && !shift) {
    if (vk == 'D') return OnAccelerator(window_, ACCEL_FOCUS_OMNIBAR);
    if (vk >= '1' && vk <= '9' && model_ && model_->tabs->len > 0) {
      guint idx = (vk == '9') ? (model_->tabs->len - 1) : static_cast<guint>(vk - '1');
      if (idx < model_->tabs->len) {
        const auto* t = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, idx));
        if (t) {
          ActivateTab(t->id);
          PeekRailTemporarily(1200);
        }
      }
      return true;
    }
  }
  if (!ctrl && !alt && !shift) {
    if (vk == 0x70 /*F1*/) return OnAccelerator(window_, ACCEL_PALETTE);
    if (vk == 0x7A /*F11*/) return OnAccelerator(window_, ACCEL_FULLSCREEN);
    if (vk == 0x7B /*F12*/) return OnAccelerator(window_, ACCEL_DEVTOOLS);
  }
  if (vk == 0x1B /*ESC*/) {
    if (ctxmenu_open_) {
      DismissContextMenu(true);
      return true;
    }
    if (ac_visible_) {
      HideAutocomplete();
      return true;
    }
    if (rail_hold_count_ > 0) {
      rail_hold_count_ = 0;
      if (rail_browser_ && rail_browser_->GetMainFrame()) {
        rail_browser_->GetMainFrame()->ExecuteJavaScript(
            "window.__kajoCloseCtxMenu && window.__kajoCloseCtxMenu();", "", 0);
      }
      return true;
    }
    if (!overlay_mode_.empty()) {
      CloseOverlay();
      return true;
    }
    if (rail_hover_open_ &&
        (rail_mode_ == KAJO_WEB_RAIL_AUTOHIDE || rail_mode_ == KAJO_WEB_RAIL_COMPACT)) {
      rail_hover_open_ = false;
      ++rail_hover_gen_;
      ApplyRailSizing();
      PushStateImmediate();
      return true;
    }
    if (topbar_hover_open_ && topbar_mode_ == KAJO_WEB_TOPBAR_AUTOHIDE) {
      topbar_hover_open_ = false;
      topbar_focused_ = false;
      ++topbar_hover_gen_;
      ApplyTopbarSizing();
      PushStateImmediate();
      return true;
    }
    if (user_fullscreen_) {
      return OnAccelerator(window_, ACCEL_FULLSCREEN);
    }
  }
  return false;
}

bool KajoBrowserWindow::OnTabPostKeyShortcut(uint64_t /*tab_id*/, const CefKeyEvent& event) {
  if (event.type != KEYEVENT_RAWKEYDOWN) return false;
  const bool ctrl = (event.modifiers & EVENTFLAG_CONTROL_DOWN) != 0;
  const bool shift = (event.modifiers & EVENTFLAG_SHIFT_DOWN) != 0;
  const bool alt = (event.modifiers & EVENTFLAG_ALT_DOWN) != 0;
  const int vk = event.windows_key_code;

  /* Post-key fallback shortcuts (page gets first crack via preventDefault). */
  if (ctrl && !alt) {
    if (vk == 'K' && !shift) return OnAccelerator(window_, ACCEL_PALETTE);
    if (vk == 'F' && !shift) return OnAccelerator(window_, ACCEL_FIND);
    if (vk == 'R') return OnAccelerator(window_, shift ? ACCEL_HARD_RELOAD : ACCEL_RELOAD);
    if (vk == 0x74 /*Ctrl+F5*/ && !shift) return OnAccelerator(window_, ACCEL_HARD_RELOAD);
    if (vk == 'B' && !shift) return OnAccelerator(window_, ACCEL_TOGGLE_RAIL);
    if (vk == 'U' && !shift) return OnAccelerator(window_, ACCEL_VIEW_SOURCE);
    if (vk == 'D' && !shift) return OnAccelerator(window_, ACCEL_BOOKMARK);
    if (vk == 'M') return OnAccelerator(window_, shift ? ACCEL_PROFILES : ACCEL_MUTE_TAB);
    if (vk == 'J' && !shift) return OnAccelerator(window_, ACCEL_DOWNLOADS);
    if (vk == 'V' && shift) return OnAccelerator(window_, ACCEL_MEDIA);
    if (vk == 'P' && !shift) return OnAccelerator(window_, ACCEL_PRINT);
    if (const ZoomShortcutAction zact = ClassifyZoomShortcutKey(
            vk, static_cast<int>(event.character), static_cast<int>(event.unmodified_character));
        zact != ZoomShortcutAction::kNone) {
      if (TabEntry* e = ActiveEntry()) {
        if (e->browser && e->browser->GetHost()) {
          double cur = e->browser->GetHost()->GetZoomLevel();
          if (zact == ZoomShortcutAction::kZoomReset) cur = DefaultZoomLevel();
          else if (zact == ZoomShortcutAction::kZoomIn) cur = std::min(5.0, cur + 0.5);
          else cur = std::max(-5.0, cur - 0.5);
          e->browser->GetHost()->SetZoomLevel(cur);
          PushStateImmediate();
        }
      }
      return true;
    }
  }
  if (alt && !ctrl && !shift) {
    if (vk == 0x25 /*LEFT*/ || vk == 0x27 /*RIGHT*/) {
      if (TabEntry* e = ActiveEntry()) {
        if (e->browser) {
          if (vk == 0x25) e->browser->GoBack();
          else e->browser->GoForward();
        }
      }
      return true;
    }
  }
  if (!ctrl && !alt && !shift && vk == 0x74 /*F5*/) {
    return OnAccelerator(window_, ACCEL_RELOAD);
  }
  return false;
}

bool KajoBrowserWindow::OnTabSetFocus(uint64_t tab_id, CefFocusHandler::FocusSource source) {
  if (closing_) return true;
  if (model_ && tab_id != model_->active_id) {
    return true;
  }
  if (source == FOCUS_SOURCE_NAVIGATION &&
      (topbar_focused_ || ac_visible_ || !overlay_mode_.empty() || ctxmenu_open_)) {
    return true;
  }
  return false;
}

void KajoBrowserWindow::OnTabGotFocus(uint64_t tab_id) {
  if (model_ && tab_id != model_->active_id) return;
  window_active_ = true;
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    t->last_active_us = g_get_monotonic_time();
  }
  if (ctxmenu_open_) DismissContextMenu(false);
  HideAutocomplete();
  if (!overlay_mode_.empty() && overlay_mode_ != "find" && !IsModalOverlayMode(overlay_mode_)) {
    CloseOverlay();
  }
  if (rail_hover_open_ && rail_hold_count_ == 0 &&
      (rail_mode_ == KAJO_WEB_RAIL_AUTOHIDE || rail_mode_ == KAJO_WEB_RAIL_COMPACT)) {
    rail_hover_open_ = false;
    ++rail_hover_gen_;
    ApplyRailSizing();
    PushStateImmediate();
  }
  if (topbar_focused_) {
    topbar_focused_ = false;
    if (topbar_browser_ && topbar_browser_->GetMainFrame()) {
      topbar_browser_->GetMainFrame()->ExecuteJavaScript(
          "window.__kajoBlurOmnibar && window.__kajoBlurOmnibar();", "", 0);
    }
  }
  if (topbar_hover_open_ && topbar_mode_ == KAJO_WEB_TOPBAR_AUTOHIDE) {
    topbar_hover_open_ = false;
    topbar_focused_ = false;
    ++topbar_hover_gen_;
    ApplyTopbarSizing();
    PushStateImmediate();
  }
}

void KajoBrowserWindow::OnTabBrowserCreated(uint64_t tab_id, CefRefPtr<CefBrowser> browser) {
  if (TabEntry* e = FindEntry(tab_id)) {
    e->browser = browser;
    const bool is_active = (model_ && model_->active_id == tab_id);
    if (e->view) {
      e->view->SetVisible(is_active);
    }
    if (content_panel_) content_panel_->Layout();
    if (browser && browser->GetHost()) {
      if (default_zoom_pct_ != 100) {
        browser->GetHost()->SetZoomLevel(DefaultZoomLevel());
      }
      if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
        if (t->muted) browser->GetHost()->SetAudioMuted(true);
      }
      if (e->color_scheme_override != TabColorSchemeOverride::AUTO) {
        ApplyTabColorScheme(tab_id, false);
      }
      if (is_active && e->view && window_active_ &&
          overlay_mode_.empty() && !ctxmenu_open_ && !topbar_focused_) {
        FocusBrowserView(e->view, browser);
      }
    }
  }
}

void KajoBrowserWindow::OnTabBrowserClosing(uint64_t tab_id) {
  if (TabEntry* e = FindEntry(tab_id)) e->browser = nullptr;
}

void KajoBrowserWindow::ReloadActiveTab(bool ignore_cache) {
  TabEntry* e = ActiveEntry();
  if (!e || !e->browser) return;
  if (CefRefPtr<CefFrame> mf = e->browser->GetMainFrame()) {
    const std::string frame_url = mf->GetURL().ToString();
    if (frame_url.rfind("kajo://error", 0) == 0 ||
        frame_url.rfind("kajo://crashed", 0) == 0) {
      KajoWebTabMeta* t = web_model_find_tab(model_, e->id);
      const std::string target =
          (t && t->uri && strncmp(t->uri, "kajo://error", 12) != 0 &&
           strncmp(t->uri, "kajo://crashed", 14) != 0)
              ? t->uri
              : DefaultNewTabUrl();
      mf->LoadURL(target);
      return;
    }
  }
  if (ignore_cache) e->browser->ReloadIgnoreCache();
  else e->browser->Reload();
}

void KajoBrowserWindow::OnTabAddressChanged(uint64_t tab_id, const std::string& url) {
  if (!model_) return;
  if (url.rfind("kajo://crashed", 0) == 0 || url.rfind("kajo://error", 0) == 0) return;
  if (url.rfind("kajo://downloads", 0) == 0) {
    downloads_unseen_complete_ = false;
  }
  bool host_changed = false;
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    g_autofree gchar* old_host = t->uri ? web_model_extract_host(t->uri) : nullptr;
    g_autofree gchar* new_host = web_model_extract_host(url.c_str());
    host_changed = (g_strcmp0(old_host, new_host) != 0);
    g_free(t->uri);
    t->uri = g_strdup(url.c_str());
    if (host_changed) {
      web_model_set_tab_favicon(model_, tab_id, nullptr);
    }
  }
  if (TabEntry* e = FindEntry(tab_id)) {
    const std::string new_path_key = ExtractUrlPathKey(url);
    const std::string new_probe_url = StripUrlFragment(url);
    const bool path_changed = (!e->last_media_path_key.empty() && e->last_media_path_key != new_path_key);
    if (host_changed || path_changed) {
      e->media.clear();
      e->ytdlp_probing = false;
      e->ytdlp_probe_error.clear();
    } else if (!e->last_probe_url.empty() && e->last_probe_url != new_probe_url) {
      e->media.erase(
          std::remove_if(e->media.begin(), e->media.end(),
                         [](const ChromeMediaView& m) { return m.source == "ytdlp"; }),
          e->media.end());
      e->ytdlp_probe_error.clear();
    }
    e->last_media_path_key = new_path_key;
    e->last_probe_url = new_probe_url;
    e->last_recorded_visit_uri.clear();
    if (host_changed) e->favicon_url.clear();
    if (e->color_scheme_override != TabColorSchemeOverride::AUTO) {
      ApplyTabColorScheme(tab_id, false);
    }
  }
  PersistSession();
  ScheduleIdleSuspendTimer();
  PushStateToChrome();
}

void KajoBrowserWindow::OnTabTitleChanged(uint64_t tab_id, const std::string& title) {
  if (!model_) return;
  bool changed = false;
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    TabEntry* e = FindEntry(tab_id);
    const bool same_title = (g_strcmp0(t->title, title.c_str()) == 0);
    const bool is_http = t->uri &&
                         (strncmp(t->uri, "http://", 7) == 0 || strncmp(t->uri, "https://", 8) == 0);
    const bool visit_recorded = !is_http || cfg_.private_mode || !storage_ ||
                                (e && e->last_recorded_visit_uri == t->uri);
    if (same_title && visit_recorded) return;

    if (!same_title) {
      g_free(t->title);
      t->title = g_strdup(title.c_str());
      changed = true;
    }
    if (!cfg_.private_mode && storage_ && is_http) {
      const std::string cur_uri = t->uri;
      if (e && e->last_recorded_visit_uri != cur_uri) {
        web_storage_record_visit(storage_, t->uri, title.c_str());
        e->last_recorded_visit_uri = cur_uri;
        RefreshStorageCache();
        changed = true;
      } else if (!same_title) {
        web_storage_update_title(storage_, t->uri, title.c_str());
      }
    }
  }
  if (changed) PushStateToChrome();
}

void KajoBrowserWindow::OnTabFaviconChanged(uint64_t tab_id, const std::string& favicon_url) {
  bool changed = false;
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    const char* cur = t->favicon_url ? t->favicon_url : "";
    if (g_strcmp0(cur, favicon_url.c_str()) != 0) {
      web_model_set_tab_favicon(model_, tab_id, favicon_url.c_str());
      changed = true;
    }
  }
  if (TabEntry* e = FindEntry(tab_id)) {
    if (e->favicon_url != favicon_url) {
      e->favicon_url = favicon_url;
      changed = true;
    }
  }
  if (changed) {
    if (!cfg_.private_mode) PersistSession();
    PushStateToChrome();
  }
}

void KajoBrowserWindow::OnTabLoadingChanged(uint64_t tab_id,
                                            bool loading,
                                            bool can_back,
                                            bool can_forward) {
  bool changed = false;
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    const gboolean new_loading = loading ? TRUE : FALSE;
    if (t->loading != new_loading) {
      t->loading = new_loading;
      changed = true;
    }
  }
  if (TabEntry* e = FindEntry(tab_id)) {
    if (e->can_go_back != can_back || e->can_go_forward != can_forward) {
      e->can_go_back = can_back;
      e->can_go_forward = can_forward;
      if (model_ && tab_id == model_->active_id) changed = true;
    }
  }
  if (changed) PushStateToChrome();
}

void KajoBrowserWindow::OnTabFullscreenChanged(uint64_t tab_id, bool fullscreen) {
  if (model_ && tab_id == model_->active_id) {
    html_fullscreen_ = fullscreen;
    if (window_) {
      window_->SetFullscreen(IsFullscreen());
    }
    ApplyDraggableRegions();
    RebuildLayout();
    UpdateOverlayBounds();
  }
}

void KajoBrowserWindow::OnTabAudioStateChanged(uint64_t tab_id, bool audible) {
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    const gboolean next = audible ? TRUE : FALSE;
    if (t->audible != next) {
      t->audible = next;
      ScheduleIdleSuspendTimer();
      PushStateToChrome();
    }
  }
}

void KajoBrowserWindow::OnTabOpenUrl(uint64_t from_tab_id, const std::string& url, bool foreground) {
  std::string grp;
  if (KajoWebTabMeta* src = web_model_find_tab(model_, from_tab_id)) {
    if (src->group) grp = src->group;
  }
  OpenNewTabAfter(from_tab_id, url, foreground, grp);
}

bool KajoBrowserWindow::OnTabBeforeBrowseAction(uint64_t tab_id,
                                                const std::string& url,
                                                const std::string& prev_url,
                                                bool user_gesture) {
  size_t qpos = url.find('?');
  if (qpos == std::string::npos) return false;
  std::string base = url.substr(0, qpos);
  while (!base.empty() && base.back() == '/') base.pop_back();
  const std::string query = url.substr(qpos + 1);
  const std::string act = GetQueryParam(query, "action");
  if (act.empty()) return false;

  /* Require the initiating frame to already be on the matching kajo:// page so
   * untrusted websites cannot trigger privileged kajo:// action URLs via CSRF. */
  const bool from_same_kajo_page = (prev_url.rfind(base, 0) == 0);
  if (!from_same_kajo_page) {
    g_warning("kajo-web: blocked cross-origin action '%s' on %s from '%s'",
              act.c_str(), base.c_str(), prev_url.c_str());
    return true;
  }
  const bool is_read_filter = (act == "search" || act == "filter");
  if (!is_read_filter && !user_gesture) {
    g_warning("kajo-web: blocked non-gesture action '%s' on %s",
              act.c_str(), base.c_str());
    return true;
  }

  if (base == "kajo://newtab" && act == "search") {
    const std::string q = GetQueryParam(query, "q");
    if (!q.empty()) {
      NavigateActive(q);
      return true;
    }
  } else if (base == "kajo://bookmarks" && act == "delete" && storage_) {
    const std::string uuid = GetQueryParam(query, "uuid");
    if (!uuid.empty()) {
      web_storage_delete_bookmark(storage_, uuid.c_str());
      RefreshStorageCache();
    }
  } else if (base == "kajo://history" && storage_) {
    if (act == "clear") {
      web_storage_clear_history(storage_);
      history_query_.clear();
      history_results_.clear();
      RefreshStorageCache();
    } else if (act == "delete") {
      const std::string uri = GetQueryParam(query, "uri");
      if (!uri.empty()) {
        web_storage_delete_history_uri(storage_, uri.c_str());
        RefreshStorageCache();
      }
    } else if (act == "search") {
      history_query_ = GetQueryParam(query, "q");
      history_results_.clear();
      GPtrArray* res = web_storage_search_history(storage_, history_query_.c_str(), 100);
      for (guint i = 0; res && i < res->len; ++i) {
        const auto* h = static_cast<const KajoWebHistoryEntry*>(g_ptr_array_index(res, i));
        history_results_.push_back({h->title ? h->title : "", h->uri ? h->uri : "",
                                    h->visit_count, h->last_visit_ms});
      }
      if (res) g_ptr_array_unref(res);
    }
  } else if (base == "kajo://adblock" && adblock_) {
    if (act == "toggle_global") {
      const bool next_enabled = !adblock_->IsEnabled();
      adblock_->SetEnabled(next_enabled);
      if (auto* cs = kajo_config_store_get_default()) {
        kajo_config_store_update_web(
            cs,
            [](KajoWebCfg* draft, gpointer ud) {
              draft->adblock_enabled = GPOINTER_TO_INT(ud) ? TRUE : FALSE;
            },
            GINT_TO_POINTER(next_enabled ? 1 : 0),
            nullptr);
      }
    } else if (act == "unpause") {
      const std::string h = GetQueryParam(query, "host");
      if (!h.empty()) adblock_->ToggleHostPaused("https://" + h + "/");
    } else if (act == "update_lists") {
      StartFilterListUpdates();
    }
  } else if (base == "kajo://downloads") {
    if (act == "clear_done") {
      downloads_.erase(
          std::remove_if(downloads_.begin(), downloads_.end(),
                         [](const ChromeDownloadView& d) { return d.complete || d.canceled; }),
          downloads_.end());
      InvalidateDownloadsSnapshot();
      if (storage_ && !cfg_.private_mode) web_storage_clear_downloads(storage_);
    } else if (act == "filter") {
      const std::string f = GetQueryParam(query, "f");
      downloads_filter_ = (f == "active" || f == "completed") ? f : "";
    } else if (act == "search") {
      downloads_search_query_ = GetQueryParam(query, "q");
    } else if (act == "open_folder") {
      const std::string p = GetQueryParam(query, "path");
      g_autofree gchar* dir = nullptr;
      if (p.empty()) {
        dir = g_strdup(download_dir_.c_str());
      } else if (IsKnownDownloadPath(p)) {
        dir = g_path_get_dirname(p.c_str());
      }
      if (dir && dir[0] != '\0') {
        const char* argv[] = {"kajo-files", "--", dir, nullptr};
        kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
      }
    } else if (act == "open_file") {
      const std::string p = GetQueryParam(query, "path");
      if (IsKnownDownloadPath(p) && g_file_test(p.c_str(), G_FILE_TEST_EXISTS)) {
        g_autofree gchar* uri = g_filename_to_uri(p.c_str(), nullptr, nullptr);
        g_autoptr(GError) err = nullptr;
        if (!uri || !g_app_info_launch_default_for_uri(uri, nullptr, &err)) {
          const char* argv[] = {"xdg-open", p.c_str(), nullptr};
          kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
        }
      }
    } else if (act == "pause") {
      const uint32_t did = static_cast<uint32_t>(std::strtoul(GetQueryParam(query, "id").c_str(), nullptr, 10));
      if (auto it = download_callbacks_.find(did); it != download_callbacks_.end() && it->second) {
        it->second->Pause();
        for (auto& d : downloads_) { if (d.id == did) { d.paused = true; break; } }
        InvalidateDownloadsSnapshot();
      }
    } else if (act == "resume") {
      const uint32_t did = static_cast<uint32_t>(std::strtoul(GetQueryParam(query, "id").c_str(), nullptr, 10));
      if (auto it = download_callbacks_.find(did); it != download_callbacks_.end() && it->second) {
        it->second->Resume();
        for (auto& d : downloads_) { if (d.id == did) { d.paused = false; break; } }
        InvalidateDownloadsSnapshot();
      }
    } else if (act == "cancel") {
      const uint32_t did = static_cast<uint32_t>(std::strtoul(GetQueryParam(query, "id").c_str(), nullptr, 10));
      if (auto it = download_callbacks_.find(did); it != download_callbacks_.end() && it->second) {
        it->second->Cancel();
      }
    } else if (act == "retry") {
      const std::string target_url = GetQueryParam(query, "url");
      if (!target_url.empty()) {
        if (TabEntry* e = ActiveEntry()) {
          if (e->browser && e->browser->GetHost()) e->browser->GetHost()->StartDownload(target_url);
        }
      }
    } else if (act == "remove") {
      const uint32_t did = static_cast<uint32_t>(std::strtoul(GetQueryParam(query, "id").c_str(), nullptr, 10));
      const int64_t db_id = std::strtoll(GetQueryParam(query, "db_id").c_str(), nullptr, 10);
      RemoveDownload(did, db_id, true);
    }
  } else if (base == "kajo://permissions") {
    if (coord_ && coord_->SharedPermissions()) {
      if (act == "revoke") {
        const std::string orig = GetQueryParam(query, "origin");
        const std::string key = GetQueryParam(query, "key");
        if (!orig.empty() && !key.empty() && coord_->SharedPermissions()->Remove(orig, key)) {
          coord_->SaveSharedPermissions();
        }
      } else if (act == "clear_all") {
        coord_->SharedPermissions()->Clear();
        coord_->SaveSharedPermissions();
      }
    }
  } else if (base == "kajo://apps") {
    if (act == "launch" && coord_) {
      const std::string id = GetQueryParam(query, "id");
      if (!id.empty()) {
        CefPostTask(TID_UI, new UiTask([self = CefRefPtr<KajoBrowserWindow>(this), id]() {
          if (!self->closing_ && self->coord_) self->coord_->OpenOrFocusWebApp(id);
        }));
      }
    } else if (act == "uninstall" && coord_) {
      const std::string id = GetQueryParam(query, "id");
      if (!id.empty()) {
        coord_->UninstallWebApp(id);
      }
    } else if (act == "install" && coord_) {
      std::string url = GetQueryParam(query, "url");
      std::string name = GetQueryParam(query, "name");
      std::string theme = GetQueryParam(query, "theme_color");
      if (!url.empty()) {
        CefPostTask(TID_UI, new UiTask([self = CefRefPtr<KajoBrowserWindow>(this),
                                        url,
                                        name,
                                        theme]() {
          if (self->closing_) return;
          g_autofree gchar* host = web_model_extract_host(url.c_str());
          const std::string resolved_name = !name.empty() ? name : (host ? std::string(host) : "Web App");
          self->StartWebAppInstall(resolved_name,
                                   url,
                                   DeriveOriginFromUrl(url),
                                   SanitizeHexColor(theme, "#0078d4"),
                                   DeriveOriginFaviconFallback(url),
                                   "",
                                   true);
        }));
      }
    }
  } else if (base == "kajo://crashed" || base == "kajo://error") {
    if (act == "close") {
      CefRefPtr<KajoBrowserWindow> self(this);
      CefPostTask(TID_UI, new UiTask([self, tab_id]() {
        if (!self->closing_) self->CloseTab(tab_id);
      }));
      return true;
    }
    if (act == "reload") {
      KajoWebTabMeta* t = web_model_find_tab(model_, tab_id);
      std::string target =
          (t && t->uri && strncmp(t->uri, "kajo://crashed", 14) != 0 &&
           strncmp(t->uri, "kajo://error", 12) != 0)
              ? t->uri
              : DefaultNewTabUrl();
      CefRefPtr<KajoBrowserWindow> self(this);
      CefPostTask(TID_UI, new UiTask([self, tab_id, target]() {
        if (self->closing_) return;
        if (TabEntry* e = self->FindEntry(tab_id)) {
          if (e->browser && e->browser->GetMainFrame()) {
            e->browser->GetMainFrame()->LoadURL(target);
          }
        }
      }));
      return true;
    }
  } else if (base == "kajo://gpu" && act == "open_chrome_gpu") {
    CefRefPtr<KajoBrowserWindow> self(this);
    CefPostTask(TID_UI, new UiTask([self, tab_id]() {
      if (self->closing_) return;
      if (TabEntry* e = self->FindEntry(tab_id)) {
        if (e->browser && e->browser->GetMainFrame()) {
          e->browser->GetMainFrame()->LoadURL("chrome://gpu");
        }
      }
    }));
    return true;
  }

  PushStateImmediate();
  CefRefPtr<KajoBrowserWindow> self(this);
  CefPostTask(TID_UI, new UiTask([self, tab_id, base]() {
    if (self->closing_) return;
    if (TabEntry* e = self->FindEntry(tab_id)) {
      if (e->browser && e->browser->GetMainFrame()) {
        e->browser->GetMainFrame()->LoadURL(base);
      }
    }
  }));
  return true;
}

void KajoBrowserWindow::OnTabMainNavigation(uint64_t tab_id, const std::string& url) {
  if (model_) {
    if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
      if (t->form_dirty || t->capture_active) {
        t->form_dirty = FALSE;
        t->capture_active = FALSE;
        ScheduleIdleSuspendTimer();
      }
    }
  }
  if (TabEntry* e = FindEntry(tab_id)) {
    e->media.clear();
    e->ytdlp_probing = false;
    e->ytdlp_probe_error.clear();
    e->last_media_path_key = ExtractUrlPathKey(url);
    e->last_probe_url = StripUrlFragment(url);
    PushStateToChrome();
  }
}

void KajoBrowserWindow::OnTabFormDirtyChanged(uint64_t tab_id, bool dirty) {
  if (!model_ || closing_) return;
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    const gboolean next = dirty ? TRUE : FALSE;
    if (t->form_dirty != next) {
      t->form_dirty = next;
      ScheduleIdleSuspendTimer();
    }
  }
}

void KajoBrowserWindow::OnTabMediaCaptured(uint64_t tab_id, const TabMediaCapture& cap) {
  TabEntry* e = FindEntry(tab_id);
  if (!e || closing_) return;

  if (!cap.manifest_body.empty()) {
    GPtrArray* parsed = nullptr;
    if (cap.kind == "VIMEO") {
      parsed = web_media_parse_vimeo_config(cap.manifest_body.c_str(), cap.uri.c_str());
    } else if (cap.kind == "DASH") {
      parsed = web_media_parse_dash_mpd(cap.manifest_body.c_str(), cap.uri.c_str());
    } else {
      parsed = web_media_parse_hls_master(cap.manifest_body.c_str(), cap.uri.c_str());
    }

    if (parsed && parsed->len > 0) {
      for (guint i = 0; i < parsed->len; ++i) {
        const auto* s = static_cast<const KajoWebMediaStream*>(g_ptr_array_index(parsed, i));
        if (!s || !s->uri || !s->uri[0]) continue;
        ChromeMediaView mv;
        if (s->kind == KAJO_MEDIA_HLS) mv.kind = "HLS";
        else if (s->kind == KAJO_MEDIA_DASH) mv.kind = "DASH";
        else mv.kind = s->is_audio_only ? "AUDIO" : "VIDEO";
        mv.uri = s->uri;
        mv.label = s->label ? s->label : mv.uri;
        mv.mime_type = s->mime_type ? s->mime_type : cap.mime;
        mv.size_bytes = s->size_bytes;
        mv.width = s->width;
        mv.height = s->height;
        mv.bandwidth = s->bandwidth;
        mv.duration_sec = s->duration_sec;
        mv.has_drm = (s->has_drm != FALSE);
        mv.is_audio_only = (s->is_audio_only != FALSE);
        if (s->audio_uri) mv.audio_uri = s->audio_uri;
        if (s->subtitle_uri) mv.subtitle_uri = s->subtitle_uri;
        if (s->audio_lang) mv.audio_lang = s->audio_lang;
        if (s->codecs) mv.codecs = s->codecs;
        if (s->group_id) mv.group_id = s->group_id;
        if (s->rep_id) mv.rep_id = s->rep_id;
        mv.referer = cap.referer;
        mv.origin = cap.origin;
        mv.user_agent = cap.user_agent;
        mv.headers = cap.headers;
        mv.source = "sniff";
        AppendMediaViewUnique(e, std::move(mv));
      }
      g_ptr_array_unref(parsed);
      PushStateToChrome();
      return;
    }
    if (parsed) g_ptr_array_unref(parsed);
    if (cap.kind == "VIMEO") return;
  }

  ChromeMediaView mv;
  mv.kind = cap.kind.empty() ? "VIDEO" : cap.kind;
  mv.uri = cap.uri;
  mv.mime_type = cap.mime;
  mv.referer = cap.referer;
  mv.origin = cap.origin;
  mv.user_agent = cap.user_agent;
  mv.suggested_filename = cap.suggested_filename;
  mv.headers = cap.headers;
  mv.size_bytes = cap.size_bytes;
  mv.is_audio_only = (mv.kind == "AUDIO");
  mv.source = "sniff";

  std::string name = cap.suggested_filename;
  if (name.empty()) {
    size_t slash = cap.uri.find_last_of('/');
    name = (slash != std::string::npos) ? cap.uri.substr(slash + 1) : cap.uri;
    size_t q = name.find_first_of("?#");
    if (q != std::string::npos) name = name.substr(0, q);
  }
  const std::string sz_str = FormatByteSizeShort(cap.size_bytes);
  mv.label = mv.kind + (name.empty() ? "" : (" · " + name)) + (sz_str.empty() ? "" : (" (" + sz_str + ")"));
  AppendMediaViewUnique(e, std::move(mv));
  PushStateToChrome();
}

void KajoBrowserWindow::OnTabBlockedChanged(uint64_t tab_id) {
  if (closing_ || !model_) return;
  if (overlay_mode_ == "adblock") {
    PushStateToChrome();
    return;
  }
  if (!window_active_ || tab_id != model_->active_id) return;
  ScheduleBlockedBadgePush();
}

void KajoBrowserWindow::OnTabFindResult(uint64_t tab_id,
                                        int count,
                                        int active_ordinal,
                                        bool final_update) {
  if (model_ && tab_id == model_->active_id) {
    find_count_ = count;
    find_active_ = active_ordinal;
    PushStateImmediate();
  }
}

std::string KajoBrowserWindow::GetSuggestedDownloadPath(const std::string& suggested_name,
                                                        bool* out_ask) {
  const bool ask = ask_download_location_ || force_ask_next_download_;
  force_ask_next_download_ = false;
  if (out_ask) *out_ask = ask;
  g_mkdir_with_parents(download_dir_.c_str(), 0755);
  std::string base = suggested_name.empty() ? "download" : suggested_name;
  g_autofree gchar* full = g_build_filename(download_dir_.c_str(), base.c_str(), nullptr);
  return full ? std::string(full) : base;
}

void KajoBrowserWindow::OnTabDownloadUpdated(uint64_t tab_id,
                                             const ChromeDownloadView& dl,
                                             CefRefPtr<CefDownloadItemCallback> callback) {
  if (dl.id != 0 && dismissed_downloads_.count(dl.id)) {
    if (dl.complete || dl.canceled) {
      dismissed_downloads_.erase(dl.id);
    } else if (callback) {
      callback->Cancel();
    }
    return;
  }
  if (dl.complete || dl.canceled) {
    download_callbacks_.erase(dl.id);
    active_download_tabs_.erase(dl.id);
  } else {
    if (callback) download_callbacks_[dl.id] = callback;
    active_download_tabs_[dl.id] = tab_id;
  }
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
  bool found = false;
  bool became_complete = false;
  ChromeDownloadView* target_ptr = nullptr;
  for (auto& existing : downloads_) {
    if (existing.id != 0 && existing.id == dl.id) {
      const int64_t prev_db_id = existing.db_id;
      const bool prev_complete = existing.complete;
      existing = dl;
      existing.db_id = prev_db_id;
      if (!prev_complete && existing.complete) became_complete = true;
      target_ptr = &existing;
      found = true;
      break;
    }
  }
  if (!found) {
    downloads_.insert(downloads_.begin(), dl);
    target_ptr = &downloads_.front();
    if (target_ptr->complete) became_complete = true;
  }
  if (target_ptr && (target_ptr->complete || target_ptr->canceled) &&
      target_ptr->db_id == 0 && storage_ && !cfg_.private_mode && !target_ptr->filename.empty()) {
    target_ptr->db_id = web_storage_record_download(
        storage_, target_ptr->url.c_str(), target_ptr->filename.c_str(),
        target_ptr->full_path.c_str(), target_ptr->received_bytes,
        target_ptr->total_bytes, target_ptr->complete ? "complete" : "canceled");
  }
  TrimRetainedDownloads(&downloads_);
  InvalidateDownloadsSnapshot();
  if (!found && dl.in_progress && downloads_auto_open_ && overlay_mode_ != "downloads") {
    ToggleOverlay("downloads");
  } else if (became_complete && overlay_mode_ != "downloads") {
    downloads_unseen_complete_ = true;
  }
  PushStateToChrome();
}

}  // namespace kajo_web
