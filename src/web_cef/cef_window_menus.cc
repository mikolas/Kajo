#include "web_cef/cef_window.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <strings.h>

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

void KajoBrowserWindow::UpdateContextMenuBounds(int menu_w, int menu_h) {
  if (!window_ || !ctxmenu_ctrl_ || !ctxmenu_open_) return;
  CefRect wb = window_->GetBounds();
  if (wb.width < 100 || wb.height < 100) return;
  const int max_allowed_w = std::max(160, std::min(360, wb.width - 12));
  ctxmenu_w_ = std::clamp(menu_w, 160, max_allowed_w);
  ctxmenu_h_ = std::max(32, menu_h);
  const ContextMenuBounds b = ComputeContextMenuBounds(
      ctxmenu_anchor_x_, ctxmenu_anchor_y_, ctxmenu_w_, ctxmenu_h_, wb.width, wb.height, 6);
  const int clamped_h = std::min(ctxmenu_h_, b.max_h);
  ctxmenu_ctrl_->SetBounds(CefRect(b.x, b.y, ctxmenu_w_, clamped_h));
  if (ctxmenu_host_) ctxmenu_host_->Layout();
  ctxmenu_ctrl_->SetVisible(ctxmenu_ready_);
}

void KajoBrowserWindow::OnChromeViewGotFocus(int role) {
  if (role != ROLE_CTXMENU && ctxmenu_open_) {
    DismissContextMenu(false);
  }
  if (role == ROLE_AC) {
    if (topbar_focused_ && topbar_view_) {
      FocusBrowserView(topbar_view_, topbar_browser_);
    }
    return;
  }
  if (role == ROLE_RAIL || role == ROLE_OVERLAY) {
    if (ac_visible_) HideAutocomplete();
    if (topbar_focused_) {
      topbar_focused_ = false;
      if (topbar_browser_ && topbar_browser_->GetMainFrame()) {
        topbar_browser_->GetMainFrame()->ExecuteJavaScript(
            "window.__kajoBlurOmnibar && window.__kajoBlurOmnibar();", "", 0);
      }
    }
  }
}

bool KajoBrowserWindow::OpenContextMenuCommon(
    CefRefPtr<CefView> source_view,
    uint64_t tab_id,
    int source_role,
    int x,
    int y,
    const std::vector<ChromeContextMenuItem>& items,
    CefRefPtr<CefRunContextMenuCallback> callback) {
  if (!window_ || !ctxmenu_ctrl_ || !ctxmenu_host_ || closing_ || items.empty()) {
    return false;
  }
  CefRect wb = window_->GetBounds();
  if (wb.width < 100 || wb.height < 100) return false;
  if (ctxmenu_open_ || ctxmenu_cb_) {
    DismissContextMenu(false);
  }
  if (!EnsureCtxMenuView()) return false;

  CefPoint pt(x, y);
  if (source_view) source_view->ConvertPointToWindow(pt);

  ctxmenu_cb_ = std::move(callback);
  ctxmenu_open_ = true;
  ++ctxmenu_seq_;
  ctxmenu_anchor_x_ = pt.x;
  ctxmenu_anchor_y_ = pt.y;
  ctxmenu_tab_id_ = tab_id;
  ctxmenu_source_role_ = source_role;

  const ContextMenuSize sz = EstimateContextMenuSize(items, sub_size_px_, false);
  const std::string eff_accent =
      cfg_.private_mode ? std::string("#b4009e")
                        : (!profile_accent_.empty() ? profile_accent_ : accent_color_);
  const std::string payload = SerializeContextMenuPayloadJson(
      ctxmenu_seq_, items, eff_accent, ui_font_family_,
      ui_font_size_px_, sub_size_px_, badge_size_px_);

  if (ctxmenu_ready_ && ctxmenu_browser_ && ctxmenu_browser_->GetMainFrame()) {
    pending_ctxmenu_payload_.clear();
    pending_ctxmenu_seq_ = 0;
    UpdateContextMenuBounds(sz.width, sz.height);
    if (ctxmenu_view_) FocusBrowserView(ctxmenu_view_, ctxmenu_browser_);
    CefRefPtr<CefFrame> mf = ctxmenu_browser_->GetMainFrame();
    const std::string js = "window.__kajoOpenCtxMenu && window.__kajoOpenCtxMenu(" + payload + ");";
    mf->ExecuteJavaScript(js, mf->GetURL(), 0);
  } else {
    pending_ctxmenu_payload_ = payload;
    pending_ctxmenu_seq_ = ctxmenu_seq_;
    UpdateContextMenuBounds(sz.width, sz.height);
  }
  return true;
}

void KajoBrowserWindow::RestoreContextMenuFocus(uint64_t tab_id, int source_role) {
  if (closing_ || !window_) return;
  if (source_role != 0) {
    if (source_role == ROLE_TOPBAR && topbar_view_) FocusBrowserView(topbar_view_, topbar_browser_);
    else if (source_role == ROLE_RAIL && rail_view_) FocusBrowserView(rail_view_, rail_browser_);
    else if (source_role == ROLE_OVERLAY && overlay_view_) FocusBrowserView(overlay_view_, overlay_browser_);
    else if (source_role == ROLE_INFOBAR && infobar_view_) FocusBrowserView(infobar_view_, infobar_browser_);
    else if (source_role == ROLE_AC && ac_view_) FocusBrowserView(ac_view_, ac_browser_);
    return;
  }
  if (tab_id != 0) {
    if (TabEntry* e = FindEntry(tab_id)) {
      if (e->view && e->view->IsVisible()) FocusBrowserView(e->view, e->browser);
      return;
    }
  }
  if (TabEntry* e = ActiveEntry()) {
    if (e->view) FocusBrowserView(e->view, e->browser);
  }
}

void KajoBrowserWindow::DismissContextMenu(bool restore_focus) {
  CefRefPtr<CefRunContextMenuCallback> cb = std::move(ctxmenu_cb_);
  ctxmenu_cb_ = nullptr;
  const bool was_open = ctxmenu_open_;
  const uint64_t tab_id = ctxmenu_tab_id_;
  const int source_role = ctxmenu_source_role_;
  if (was_open) ++ctxmenu_seq_;
  ctxmenu_open_ = false;
  ctxmenu_tab_id_ = 0;
  ctxmenu_source_role_ = 0;
  pending_ctxmenu_payload_.clear();
  pending_ctxmenu_seq_ = 0;

  if (was_open && ctxmenu_browser_) {
    if (CefRefPtr<CefFrame> mf = ctxmenu_browser_->GetMainFrame()) {
      mf->ExecuteJavaScript("window.__kajoClearCtxMenu && window.__kajoClearCtxMenu();",
                            mf->GetURL(), 0);
    }
  }
  if (ctxmenu_ctrl_) ctxmenu_ctrl_->SetVisible(false);
  if (ctxmenu_view_) ScheduleOverlayReap(ROLE_CTXMENU);
  if (was_open && restore_focus) {
    RestoreContextMenuFocus(tab_id, source_role);
  }
  if (was_open && source_role == ROLE_TOPBAR && topbar_browser_ && topbar_browser_->GetMainFrame()) {
    const std::string js = restore_focus
        ? "window.__kajoOmniCtxState && window.__kajoOmniCtxState(false, true);"
        : "window.__kajoOmniCtxState && window.__kajoOmniCtxState(false, false);";
    topbar_browser_->GetMainFrame()->ExecuteJavaScript(js, "", 0);
  }
  if (cb) cb->Cancel();
}

void KajoBrowserWindow::CompleteContextMenu(int command_id, cef_event_flags_t event_flags) {
  CefRefPtr<CefRunContextMenuCallback> cb = std::move(ctxmenu_cb_);
  ctxmenu_cb_ = nullptr;
  const uint64_t tab_id = ctxmenu_tab_id_;
  const int source_role = ctxmenu_source_role_;
  ++ctxmenu_seq_;
  ctxmenu_open_ = false;
  ctxmenu_tab_id_ = 0;
  ctxmenu_source_role_ = 0;
  pending_ctxmenu_payload_.clear();
  pending_ctxmenu_seq_ = 0;

  if (ctxmenu_browser_) {
    if (CefRefPtr<CefFrame> mf = ctxmenu_browser_->GetMainFrame()) {
      mf->ExecuteJavaScript("window.__kajoClearCtxMenu && window.__kajoClearCtxMenu();",
                            mf->GetURL(), 0);
    }
  }
  if (ctxmenu_ctrl_) ctxmenu_ctrl_->SetVisible(false);
  if (ctxmenu_view_) ScheduleOverlayReap(ROLE_CTXMENU);
  RestoreContextMenuFocus(tab_id, source_role);
  if (source_role == ROLE_TOPBAR && topbar_browser_ && topbar_browser_->GetMainFrame()) {
    topbar_browser_->GetMainFrame()->ExecuteJavaScript(
        "window.__kajoOmniCtxState && window.__kajoOmniCtxState(false, true);", "", 0);
  }
  if (cb) cb->Continue(command_id, event_flags);
}

bool KajoBrowserWindow::OpenChromeContextMenu(
    int role,
    int x,
    int y,
    const std::vector<ChromeContextMenuItem>& items,
    CefRefPtr<CefRunContextMenuCallback> callback) {
  CefRefPtr<CefView> src;
  if (role == ROLE_TOPBAR) src = topbar_view_;
  else if (role == ROLE_RAIL) src = rail_view_;
  else if (role == ROLE_OVERLAY) src = overlay_view_;
  else if (role == ROLE_INFOBAR) src = infobar_view_;
  else if (role == ROLE_AC) src = ac_view_;
  if (!src) return false;
  return OpenContextMenuCommon(src, 0, role, x, y, items, std::move(callback));
}

void KajoBrowserWindow::OnChromeContextMenuDismissed(int role) {
  if (!ctxmenu_open_ || ctxmenu_source_role_ != role) return;
  ctxmenu_cb_ = nullptr;
  ++ctxmenu_seq_;
  ctxmenu_open_ = false;
  ctxmenu_tab_id_ = 0;
  ctxmenu_source_role_ = 0;
  pending_ctxmenu_payload_.clear();
  pending_ctxmenu_seq_ = 0;
  if (ctxmenu_browser_) {
    if (CefRefPtr<CefFrame> mf = ctxmenu_browser_->GetMainFrame()) {
      mf->ExecuteJavaScript("window.__kajoClearCtxMenu && window.__kajoClearCtxMenu();",
                            mf->GetURL(), 0);
    }
  }
  if (ctxmenu_ctrl_) ctxmenu_ctrl_->SetVisible(false);
  if (ctxmenu_view_) ScheduleOverlayReap(ROLE_CTXMENU);
  if (role == ROLE_TOPBAR && topbar_browser_ && topbar_browser_->GetMainFrame()) {
    topbar_browser_->GetMainFrame()->ExecuteJavaScript(
        "window.__kajoOmniCtxState && window.__kajoOmniCtxState(false, false);", "", 0);
  }
}

bool KajoBrowserWindow::OnTabRunContextMenu(
    uint64_t tab_id,
    int x,
    int y,
    const std::vector<ChromeContextMenuItem>& items,
    CefRefPtr<CefRunContextMenuCallback> callback) {
  TabEntry* e = FindEntry(tab_id);
  if (!e || !e->view || !e->view->IsVisible()) return false;
  return OpenContextMenuCommon(e->view, tab_id, 0, x, y, items, std::move(callback));
}

void KajoBrowserWindow::OnTabContextMenuDismissed(uint64_t tab_id) {
  if (!ctxmenu_open_ || ctxmenu_source_role_ != 0 || ctxmenu_tab_id_ != tab_id) return;
  ctxmenu_cb_ = nullptr;
  ++ctxmenu_seq_;
  ctxmenu_open_ = false;
  ctxmenu_tab_id_ = 0;
  ctxmenu_source_role_ = 0;
  pending_ctxmenu_payload_.clear();
  pending_ctxmenu_seq_ = 0;
  if (ctxmenu_browser_) {
    if (CefRefPtr<CefFrame> mf = ctxmenu_browser_->GetMainFrame()) {
      mf->ExecuteJavaScript("window.__kajoClearCtxMenu && window.__kajoClearCtxMenu();",
                            mf->GetURL(), 0);
    }
  }
  if (ctxmenu_ctrl_) ctxmenu_ctrl_->SetVisible(false);
  if (ctxmenu_view_) ScheduleOverlayReap(ROLE_CTXMENU);
}

bool KajoBrowserWindow::OnTabContextCommand(uint64_t tab_id,
                                            int command_id,
                                            const std::string& target_url) {
  std::string grp;
  if (KajoWebTabMeta* src = web_model_find_tab(model_, tab_id)) {
    if (src->group) grp = src->group;
  }
  TabEntry* e = FindEntry(tab_id);
  CefRefPtr<CefBrowser> b = e ? e->browser : nullptr;

  switch (command_id) {
    case KAJO_CTX_OPEN_LINK_TAB:
      if (target_url.empty()) return false;
      OpenNewTabAfter(tab_id, target_url, false, grp);
      return true;
    case KAJO_CTX_OPEN_IMAGE_TAB:
    case KAJO_CTX_OPEN_MEDIA_TAB:
      if (target_url.empty()) return false;
      OpenNewTabAfter(tab_id, target_url, true, grp);
      return true;
    case KAJO_CTX_COPY_LINK_URL:
    case KAJO_CTX_COPY_IMAGE_URL:
    case KAJO_CTX_COPY_MEDIA_URL:
      if (target_url.empty() || !b) return false;
      clipboard_auto_allow_until_us_ = g_get_monotonic_time() + 2000000;
      if (e && e->view) e->view->RequestFocus();
      CopyTextViaBrowser(b, target_url);
      ShowTopbarToast(command_id == KAJO_CTX_COPY_LINK_URL
                          ? "Copied link"
                          : (command_id == KAJO_CTX_COPY_IMAGE_URL ? "Copied image URL"
                                                                  : "Copied media URL"));
      return true;
    case KAJO_CTX_COPY_IMAGE: {
      if (target_url.empty() || !b) return false;
      clipboard_auto_allow_until_us_ = g_get_monotonic_time() + 4000000;
      if (e && e->view) e->view->RequestFocus();
      ShowTopbarToast("Copying image...");
      CefRefPtr<KajoBrowserWindow> self(this);
      CopyImageViaBrowser(b, request_context_, target_url, [self](bool ok) {
        if (!self->closing_) {
          self->ShowTopbarToast(ok ? "Copied image" : "Copy image failed");
        }
      });
      return true;
    }
    case KAJO_CTX_SAVE_LINK_AS:
    case KAJO_CTX_SAVE_IMAGE_AS:
    case KAJO_CTX_SAVE_MEDIA_AS:
      if (target_url.empty() || !b || !b->GetHost()) return false;
      if (target_url.find(".m3u8") != std::string::npos ||
          target_url.find(".mpd") != std::string::npos) {
        std::string title;
        if (KajoWebTabMeta* src = web_model_find_tab(model_, tab_id)) {
          if (src->title && src->title[0] != '\0') title = src->title;
        }
        StartStreamDownload(target_url, title, "", "");
        ShowTopbarToast(ffmpeg_available_ ? "Saving stream via ffmpeg..." : "ffmpeg not found");
        return true;
      }
      force_ask_next_download_ = true;
      b->GetHost()->StartDownload(target_url);
      return true;
    case KAJO_CTX_PLAY_IN_PLAYER:
      if (target_url.rfind("http://", 0) == 0 || target_url.rfind("https://", 0) == 0 ||
          target_url.rfind("file://", 0) == 0) {
        const char* argv[] = {"kajo-player", "--", target_url.c_str(), nullptr};
        kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
        return true;
      }
      return false;
    case KAJO_CTX_VIEW_SOURCE:
      if (target_url.empty() || target_url.rfind("view-source:", 0) == 0) return false;
      OpenNewTabAfter(tab_id, "view-source:" + target_url, true, grp);
      return true;
    case KAJO_CTX_PRINT:
      PrintActiveTab();
      return true;
    default:
      return false;
  }
}

void KajoBrowserWindow::OnTabCrashed(uint64_t tab_id,
                                     int status,
                                     int error_code,
                                     const std::string& error_string) {
  if (closing_ || !model_) return;
  CancelTabModalsForTab(tab_id, false);
  ClearUnresponsiveForTab(tab_id);
  KajoWebTabMeta* t = web_model_find_tab(model_, tab_id);
  if (!t || t->suspended) {
    reload_after_terminate_tabs_.erase(tab_id);
    return;
  }
  t->loading = FALSE;
  t->audible = FALSE;
  t->form_dirty = FALSE;
  t->capture_active = FALSE;
  ScheduleIdleSuspendTimer();

  if (reload_after_terminate_tabs_.erase(tab_id) > 0) {
    const std::string target =
        (t->uri && strncmp(t->uri, "kajo://crashed", 14) != 0) ? t->uri : DefaultNewTabUrl();
    CefRefPtr<KajoBrowserWindow> self(this);
    CefPostTask(TID_UI, new UiTask([self, tab_id, target]() {
      if (self->closing_) return;
      if (TabEntry* e = self->FindEntry(tab_id)) {
        if (e->browser && e->browser->GetMainFrame()) {
          e->browser->GetMainFrame()->LoadURL(target);
        }
      }
      self->PushStateImmediate();
    }));
    return;
  }

  const char* reason_base = (status == TS_PROCESS_CRASHED)
                                ? "Renderer crashed"
                                : (status == TS_PROCESS_WAS_KILLED ? "Renderer killed / OOM"
                                                                   : "Renderer terminated");
  std::string reason = std::string(reason_base) + " (code " + std::to_string(error_code) + ")";
  if (!error_string.empty()) reason += ": " + error_string;
  g_autofree gchar* esc_reason = g_uri_escape_string(reason.c_str(), nullptr, TRUE);
  g_autofree gchar* esc_url = g_uri_escape_string(t->uri ? t->uri : "", nullptr, TRUE);
  std::string crash_url = std::string("kajo://crashed?reason=") +
                          (esc_reason ? esc_reason : "") + "&url=" + (esc_url ? esc_url : "");

  CefRefPtr<KajoBrowserWindow> self(this);
  CefPostTask(TID_UI, new UiTask([self, tab_id, crash_url]() {
    if (self->closing_) return;
    if (TabEntry* e = self->FindEntry(tab_id)) {
      if (e->browser && e->browser->GetMainFrame()) {
        e->browser->GetMainFrame()->LoadURL(crash_url);
      }
    }
    self->PushStateImmediate();
  }));
}

bool KajoBrowserWindow::OnTabMediaPermissionRequest(
    uint64_t tab_id,
    const std::string& origin,
    uint32_t perms,
    CefRefPtr<CefMediaAccessCallback> callback) {
  if (!callback || closing_) return false;
  const std::string key = PermissionKey(perms, 0);
  const int decision = (coord_ && coord_->SharedPermissions() && !cfg_.private_mode)
                           ? coord_->SharedPermissions()->Lookup(origin, key)
                           : 0;
  if (decision == 1) {
    callback->Continue(perms);
    if (model_) {
      if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
        if (!t->capture_active) {
          t->capture_active = TRUE;
          ScheduleIdleSuspendTimer();
        }
      }
    }
    return true;
  }
  if (decision == -1) {
    callback->Cancel();
    return true;
  }
  PendingPermissionReq req;
  req.req_id = next_perm_req_id_++;
  req.tab_id = tab_id;
  req.origin = NormalizeOrigin(origin);
  req.label = FormatPermissionLabel(perms, 0);
  req.perm_key = key;
  req.media_perms = perms;
  req.media_cb = callback;
  pending_permissions_.push_back(std::move(req));
  UpdateOverlayBounds();
  PushStateImmediate();
  return true;
}

bool KajoBrowserWindow::OnTabPermissionPrompt(
    uint64_t tab_id,
    uint64_t prompt_id,
    const std::string& origin,
    uint32_t perms,
    CefRefPtr<CefPermissionPromptCallback> callback) {
  if (!callback || closing_) return false;
  if ((perms & CEF_PERMISSION_TYPE_CLIPBOARD) != 0 &&
      g_get_monotonic_time() <= clipboard_auto_allow_until_us_) {
    callback->Continue(CEF_PERMISSION_RESULT_ACCEPT);
    return true;
  }
  const std::string key = PermissionKey(0, perms);
  const int decision = (coord_ && coord_->SharedPermissions() && !cfg_.private_mode)
                           ? coord_->SharedPermissions()->Lookup(origin, key)
                           : 0;
  if (decision == 1) {
    callback->Continue(CEF_PERMISSION_RESULT_ACCEPT);
    return true;
  }
  if (decision == -1) {
    callback->Continue(CEF_PERMISSION_RESULT_DENY);
    return true;
  }
  PendingPermissionReq req;
  req.req_id = next_perm_req_id_++;
  req.tab_id = tab_id;
  req.prompt_id = prompt_id;
  req.origin = NormalizeOrigin(origin);
  req.label = FormatPermissionLabel(0, perms);
  req.perm_key = key;
  req.prompt_cb = callback;
  pending_permissions_.push_back(std::move(req));
  UpdateOverlayBounds();
  PushStateImmediate();
  return true;
}

void KajoBrowserWindow::OnTabPermissionDismiss(uint64_t tab_id, uint64_t prompt_id) {
  bool removed = false;
  for (auto it = pending_permissions_.begin(); it != pending_permissions_.end();) {
    if (it->tab_id == tab_id && it->prompt_id == prompt_id) {
      it = pending_permissions_.erase(it);
      removed = true;
    } else {
      ++it;
    }
  }
  if (removed) {
    UpdateOverlayBounds();
    PushStateImmediate();
  }
}

void KajoBrowserWindow::FocusAndActivate() {
  CEF_REQUIRE_UI_THREAD();
  if (window_) {
    window_->Show();
    window_->Activate();
  }
}

void KajoBrowserWindow::FocusTabById(uint64_t tab_id) {
  CEF_REQUIRE_UI_THREAD();
  if (closing_) return;
  if (tab_id && web_model_find_tab(model_, tab_id)) {
    ActivateTab(tab_id);
  }
  FocusAndActivate();
}

void KajoBrowserWindow::DispatchNotificationEvent(int browser_id,
                                                    uint64_t tab_id,
                                                    const std::string& js_notif_id,
                                                    const std::string& event_type) {
  CEF_REQUIRE_UI_THREAD();
  if (closing_ || js_notif_id.empty()) return;
  CefRefPtr<CefBrowser> target_browser;
  if (TabEntry* e = FindEntry(tab_id)) {
    target_browser = e->browser;
  }
  if (!target_browser && browser_id > 0) {
    for (const auto& kv : tabs_) {
      if (kv.second.browser && kv.second.browser->GetIdentifier() == browser_id) {
        target_browser = kv.second.browser;
        break;
      }
    }
  }
  if (target_browser && target_browser->GetMainFrame()) {
    CefRefPtr<CefProcessMessage> msg = CefProcessMessage::Create("kajo-notify-event");
    CefRefPtr<CefListValue> args = msg->GetArgumentList();
    args->SetString(0, js_notif_id);
    args->SetString(1, event_type);
    target_browser->GetMainFrame()->SendProcessMessage(PID_RENDERER, msg);
  }
}

void KajoBrowserWindow::RefreshWebAppsState() {
  CEF_REQUIRE_UI_THREAD();
  if (!closing_) PushStateImmediate();
}

void KajoBrowserWindow::DeliverNotifyPermResult(uint64_t tab_id,
                                                int js_req_id,
                                                const std::string& origin,
                                                const std::string& perm) {
  TabEntry* e = FindEntry(tab_id);
  if (!e || !e->browser || !e->browser->GetMainFrame()) return;
  CefRefPtr<CefProcessMessage> msg = CefProcessMessage::Create("kajo-notify-perm-result");
  CefRefPtr<CefListValue> args = msg->GetArgumentList();
  args->SetInt(0, js_req_id);
  args->SetString(1, origin);
  args->SetString(2, perm);
  e->browser->GetMainFrame()->SendProcessMessage(PID_RENDERER, msg);
}

void KajoBrowserWindow::OnTabWebNotifyShow(uint64_t tab_id,
                                             const std::string& origin,
                                             const std::string& title,
                                             const std::string& body,
                                             const std::string& tag,
                                             const std::string& js_notif_id) {
  if (!coord_ || !coord_->Notifications() || closing_) return;
  const std::string key = PermissionKey(0, CEF_PERMISSION_TYPE_NOTIFICATIONS);
  int decision = (coord_->SharedPermissions() && !cfg_.private_mode)
                     ? coord_->SharedPermissions()->Lookup(origin, key)
                     : 0;
  if (decision == 0 && coord_->HasSessionNotificationGrant(origin)) decision = 1;
  if (decision != 1) return;

  TabEntry* e = FindEntry(tab_id);
  WebNotificationRequest req;
  req.origin = NormalizeOrigin(origin);
  req.title = title;
  req.body = body;
  req.tag = tag;
  req.app_name = "Kajo Web";
  req.desktop_entry = "org.kajo.Web";
  req.icon_path = "org.kajo.Web";
  req.browser_id = (e && e->browser) ? e->browser->GetIdentifier() : 0;
  req.tab_id = tab_id;
  req.js_notif_id = js_notif_id;
  coord_->Notifications()->SendNotification(std::move(req));
}

void KajoBrowserWindow::OnTabWebNotifyClose(uint64_t /*tab_id*/,
                                              const std::string& js_notif_id) {
  if (coord_ && coord_->Notifications()) {
    coord_->Notifications()->CloseByJsId(js_notif_id);
  }
}

void KajoBrowserWindow::OnTabWebNotifyRequestPerm(uint64_t tab_id,
                                                    const std::string& origin,
                                                    int req_id) {
  if (closing_) return;
  const std::string norm = NormalizeOrigin(origin);
  const std::string key = PermissionKey(0, CEF_PERMISSION_TYPE_NOTIFICATIONS);
  int decision = (coord_ && coord_->SharedPermissions() && !cfg_.private_mode)
                     ? coord_->SharedPermissions()->Lookup(norm, key)
                     : 0;
  if (decision == 0 && coord_->HasSessionNotificationGrant(norm)) decision = 1;
  if (decision == 1) {
    DeliverNotifyPermResult(tab_id, req_id, norm, "granted");
    return;
  }
  if (decision == -1) {
    DeliverNotifyPermResult(tab_id, req_id, norm, "denied");
    return;
  }
  PendingPermissionReq req;
  req.req_id = next_perm_req_id_++;
  req.tab_id = tab_id;
  req.origin = norm;
  req.label = FormatPermissionLabel(0, CEF_PERMISSION_TYPE_NOTIFICATIONS);
  req.perm_key = key;
  req.notify_js_req_id = req_id;
  req.notify_origin = norm;
  pending_permissions_.push_back(std::move(req));
  UpdateOverlayBounds();
  PushStateImmediate();
}

std::string KajoBrowserWindow::QueryTabWebNotifyPermission(uint64_t /*tab_id*/,
                                                           const std::string& origin) {
  if (!coord_) return "default";
  if (coord_->HasSessionNotificationGrant(origin)) return "granted";
  if (!coord_->SharedPermissions() || cfg_.private_mode) return "default";
  const int d = coord_->SharedPermissions()->Lookup(
      origin, PermissionKey(0, CEF_PERMISSION_TYPE_NOTIFICATIONS));
  if (d == 1) return "granted";
  if (d == -1) return "denied";
  return "default";
}

void KajoBrowserWindow::OpenInstallAppOverlay() {
  if (closing_) return;
  KajoWebTabMeta* t = web_model_get_active(model_);
  if (!t || !t->uri) return;
  const std::string url = t->uri;
  if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return;

  install_draft_ = ChromeInstallAppDraft{};
  install_draft_.start_url = url;
  install_draft_.scope = DeriveOriginFromUrl(url);
  g_autofree gchar* host = web_model_extract_host(url.c_str());
  install_draft_.name = (t->title && t->title[0] != '\0')
                            ? t->title
                            : (host ? host : "Web App");
  install_draft_.theme_color = SanitizeHexColor(accent_color_, "#0078d4");
  install_draft_.icon_url = (t->favicon_url && t->favicon_url[0] != '\0')
                                ? t->favicon_url
                                : DeriveOriginFaviconFallback(url);

  if (coord_ && coord_->AppStore()) {
    if (auto existing = coord_->AppStore()->FindBestMatchForUrl(url)) {
      install_draft_.already_installed = true;
      install_draft_.existing_id = existing->id;
      install_draft_.name = existing->name;
      install_draft_.start_url = existing->start_url;
      install_draft_.scope = existing->scope;
      install_draft_.theme_color = existing->theme_color;
      if (!existing->icon_url.empty()) install_draft_.icon_url = existing->icon_url;
    }
  }

  ToggleOverlay("install_app");

  if (TabEntry* e = FindEntry(t->id)) {
    if (e->browser && e->browser->GetMainFrame()) {
      CefRefPtr<CefProcessMessage> msg = CefProcessMessage::Create("kajo-probe-webapp");
      e->browser->GetMainFrame()->SendProcessMessage(PID_RENDERER, msg);
    }
  }
}

void KajoBrowserWindow::OnTabWebAppProbeResult(uint64_t tab_id,
                                               const std::string& page_url,
                                               const std::string& manifest_url,
                                               const std::string& icon_url,
                                               const std::string& title,
                                               const std::string& theme_color) {
  if (closing_ || overlay_mode_ != "install_app") return;
  KajoWebTabMeta* active = web_model_get_active(model_);
  if (!active || active->id != tab_id) return;

  if (!install_draft_.already_installed) {
    if (!title.empty()) install_draft_.name = title;
    if (!theme_color.empty()) {
      install_draft_.theme_color = SanitizeHexColor(theme_color, install_draft_.theme_color.c_str());
    }
    if (!icon_url.empty()) install_draft_.icon_url = icon_url;
  }
  install_draft_.manifest_url = manifest_url;
  PushStateImmediate();

  if (manifest_url.empty() || !request_context_ ||
      (manifest_url.rfind("http://", 0) != 0 && manifest_url.rfind("https://", 0) != 0)) {
    return;
  }

  CefRefPtr<KajoBrowserWindow> self(this);
  std::string m_url = manifest_url;
  std::string p_url = page_url;
  CefRefPtr<CefRequest> req = CefRequest::Create();
  req->SetURL(manifest_url);
  req->SetMethod("GET");
  auto r = CefURLRequest::Create(
      req,
      new WebAssetFetchClient([self, m_url, p_url](bool ok,
                                                   int /*status*/,
                                                   const std::string& /*mime*/,
                                                   std::vector<uint8_t> body) {
        if (!ok || body.empty() || self->closing_ || self->overlay_mode_ != "install_app") return;
        std::string json_text(reinterpret_cast<const char*>(body.data()), body.size());
        WebManifestParseResult parsed = ParseWebManifestJson(json_text, m_url, p_url);
        if (!parsed.valid) return;
        if (!self->install_draft_.already_installed) {
          if (!parsed.name.empty()) self->install_draft_.name = parsed.name;
          if (!parsed.start_url.empty()) self->install_draft_.start_url = parsed.start_url;
          if (!parsed.scope.empty()) self->install_draft_.scope = parsed.scope;
          if (!parsed.theme_color.empty()) self->install_draft_.theme_color = parsed.theme_color;
          if (!parsed.best_icon_url.empty()) self->install_draft_.icon_url = parsed.best_icon_url;
          self->PushStateImmediate();
        }
      }),
      request_context_);
  if (r) active_filter_reqs_.push_back(r);
}

void KajoBrowserWindow::StartWebAppInstall(std::string name,
                                             std::string start_url,
                                             std::string scope,
                                             std::string theme_color,
                                             std::string icon_url,
                                             std::string existing_id,
                                             bool launch_after) {
  if (closing_ || !coord_ || !coord_->AppStore()) return;
  if (start_url.empty()) return;
  if (start_url.rfind("http://", 0) != 0 && start_url.rfind("https://", 0) != 0) {
    start_url = "https://" + start_url;
  }
  if (scope.empty()) scope = DeriveOriginFromUrl(start_url);
  if (name.empty()) {
    g_autofree gchar* host = web_model_extract_host(start_url.c_str());
    name = host ? host : "Web App";
  }

  WebAppEntry entry;
  entry.profile_id = cfg_.profile_id.empty() ? "default" : cfg_.profile_id;
  if (!existing_id.empty()) {
    entry.id = existing_id;
    if (auto cur = coord_->AppStore()->FindById(existing_id)) {
      entry.created_epoch = cur->created_epoch;
    }
  } else {
    entry.id = coord_->AppStore()->MakeUniqueId(SanitizeWebAppId(name));
  }
  entry.name = std::move(name);
  entry.start_url = std::move(start_url);
  entry.scope = std::move(scope);
  entry.theme_color = SanitizeHexColor(theme_color, "#0078d4");
  entry.icon_url = icon_url.empty() ? DeriveOriginFaviconFallback(entry.start_url) : icon_url;
  entry.desktop_id = WebAppDesktopId(entry.profile_id, entry.id);
  entry.wayland_app_id = WebAppWaylandAppId(entry.profile_id, entry.id);

  auto finish_install = [self = CefRefPtr<KajoBrowserWindow>(this), entry, launch_after](
                            const std::vector<uint8_t>& icon_bytes,
                            const std::string& mime) mutable {
    if (self->closing_ || !self->coord_ || !self->coord_->AppStore()) return;
    std::string out_icon, out_desktop;
    InstallWebAppDesktopFiles(entry, self->coord_->Config().exe_path, icon_bytes, mime,
                              &out_icon, &out_desktop);
    entry.icon_path = out_icon;
    self->coord_->AppStore()->Upsert(entry);
    self->coord_->AppStore()->Save(self->coord_->WebAppsFilePath());
    self->coord_->NotifyWebAppsChanged();
    self->CloseOverlay();
    if (launch_after) {
      self->coord_->OpenOrFocusWebApp(entry.id);
    }
  };

  if (!entry.icon_url.empty() && request_context_ &&
      (entry.icon_url.rfind("http://", 0) == 0 || entry.icon_url.rfind("https://", 0) == 0)) {
    CefRefPtr<CefRequest> req = CefRequest::Create();
    req->SetURL(entry.icon_url);
    req->SetMethod("GET");
    auto r = CefURLRequest::Create(
        req,
        new WebAssetFetchClient([finish_install](bool ok,
                                                 int /*status*/,
                                                 const std::string& mime,
                                                 std::vector<uint8_t> body) mutable {
          if (ok && !body.empty()) finish_install(body, mime);
          else finish_install({}, "");
        }),
        request_context_);
    if (r) {
      active_filter_reqs_.push_back(r);
      return;
    }
  }
  finish_install({}, "");
}

bool KajoBrowserWindow::HasInfobarContent() const {
  if (!pending_permissions_.empty()) return true;
  if (model_ && model_->active_id && unresponsive_tabs_.count(model_->active_id) > 0) {
    return true;
  }
  return false;
}

bool KajoBrowserWindow::IsModalOverlayMode(const std::string& mode) {
  return mode == "jsdialog" || mode == "auth" || mode == "certerror" || mode == "ext_proto";
}

const KajoBrowserWindow::PendingJsDialog* KajoBrowserWindow::ActiveTabJsDialog() const {
  if (!model_ || !model_->active_id) return nullptr;
  for (const auto& dlg : pending_js_dialogs_) {
    if (dlg.tab_id == model_->active_id) return &dlg;
  }
  return nullptr;
}

const KajoBrowserWindow::PendingAuthReq* KajoBrowserWindow::ActiveTabAuthReq() const {
  if (!model_ || !model_->active_id) return nullptr;
  for (const auto& req : pending_auth_reqs_) {
    if (req.tab_id == model_->active_id) return &req;
  }
  return nullptr;
}

const KajoBrowserWindow::PendingCertError* KajoBrowserWindow::ActiveTabCertError() const {
  if (!model_ || !model_->active_id) return nullptr;
  for (const auto& ce : pending_cert_errors_) {
    if (ce.tab_id == model_->active_id) return &ce;
  }
  return nullptr;
}

const KajoBrowserWindow::PendingExtProtocol* KajoBrowserWindow::ActiveTabExtProtocol() const {
  if (!model_ || !model_->active_id) return nullptr;
  for (const auto& ep : pending_ext_protos_) {
    if (ep.tab_id == model_->active_id) return &ep;
  }
  return nullptr;
}

void KajoBrowserWindow::SyncJsDialogOverlay() {
  if (closing_) return;
  std::string desired_modal;
  if (ActiveTabJsDialog()) {
    desired_modal = "jsdialog";
  } else if (ActiveTabAuthReq()) {
    desired_modal = "auth";
  } else if (ActiveTabCertError()) {
    desired_modal = "certerror";
  } else if (ActiveTabExtProtocol()) {
    desired_modal = "ext_proto";
  }

  if (!desired_modal.empty()) {
    HideAutocomplete();
    if (ctxmenu_open_) DismissContextMenu(false);
    overlay_mode_ = desired_modal;
    UpdateOverlayBounds();
    PushStateImmediate();
    if (overlay_ready_ && overlay_view_) {
      FocusBrowserView(overlay_view_, overlay_browser_);
    }
  } else if (IsModalOverlayMode(overlay_mode_)) {
    overlay_mode_.clear();
    if (overlay_ctrl_) overlay_ctrl_->SetVisible(false);
    if (overlay_view_) ScheduleOverlayReap(ROLE_OVERLAY);
    if (TabEntry* e = ActiveEntry()) {
      if (e->view && e->view->IsVisible()) FocusBrowserView(e->view, e->browser);
    }
    PushStateImmediate();
  }
}

void KajoBrowserWindow::RespondJsDialog(uint64_t req_id, bool accept, const std::string& input) {
  PendingJsDialog found;
  bool matched = false;
  for (auto it = pending_js_dialogs_.begin(); it != pending_js_dialogs_.end(); ++it) {
    if ((req_id != 0 && it->req_id == req_id) ||
        (req_id == 0 && model_ && it->tab_id == model_->active_id)) {
      found = std::move(*it);
      pending_js_dialogs_.erase(it);
      matched = true;
      break;
    }
  }
  SyncJsDialogOverlay();
  if (matched && found.cb) {
    found.cb->Continue(accept, input);
  }
}

void KajoBrowserWindow::RespondAuthReq(uint64_t req_id,
                                       bool accept,
                                       const std::string& user,
                                       std::string pass) {
  PendingAuthReq found;
  bool matched = false;
  for (auto it = pending_auth_reqs_.begin(); it != pending_auth_reqs_.end(); ++it) {
    if ((req_id != 0 && it->req_id == req_id) ||
        (req_id == 0 && model_ && it->tab_id == model_->active_id)) {
      found = std::move(*it);
      pending_auth_reqs_.erase(it);
      matched = true;
      break;
    }
  }
  SyncJsDialogOverlay();
  if (matched && found.cb) {
    if (accept) {
      found.cb->Continue(user, pass);
    } else {
      found.cb->Cancel();
    }
  }
  if (!pass.empty()) {
    explicit_bzero(pass.data(), pass.size());
  }
}

void KajoBrowserWindow::RespondCertError(uint64_t req_id, bool proceed) {
  PendingCertError found;
  bool matched = false;
  for (auto it = pending_cert_errors_.begin(); it != pending_cert_errors_.end(); ++it) {
    if ((req_id != 0 && it->req_id == req_id) ||
        (req_id == 0 && model_ && it->tab_id == model_->active_id)) {
      found = std::move(*it);
      pending_cert_errors_.erase(it);
      matched = true;
      break;
    }
  }
  std::vector<CefRefPtr<CefCallback>> extra_continue;
  if (matched && proceed && !found.host.empty()) {
    allowed_cert_hosts_.insert(found.host);
    /* Also allow any queued subresource cert errors for the same host. */
    for (auto it = pending_cert_errors_.begin(); it != pending_cert_errors_.end();) {
      if (it->host == found.host) {
        if (it->cb) extra_continue.push_back(std::move(it->cb));
        it = pending_cert_errors_.erase(it);
      } else {
        ++it;
      }
    }
  }
  SyncJsDialogOverlay();
  if (matched && found.cb) {
    if (proceed) found.cb->Continue();
    else found.cb->Cancel();
  }
  for (auto& cb : extra_continue) {
    if (cb) cb->Continue();
  }
}

void KajoBrowserWindow::RespondExtProtocol(uint64_t req_id, bool allow) {
  PendingExtProtocol found;
  bool matched = false;
  for (auto it = pending_ext_protos_.begin(); it != pending_ext_protos_.end(); ++it) {
    if ((req_id != 0 && it->req_id == req_id) ||
        (req_id == 0 && model_ && it->tab_id == model_->active_id)) {
      found = std::move(*it);
      pending_ext_protos_.erase(it);
      matched = true;
      break;
    }
  }
  SyncJsDialogOverlay();
  if (matched && allow && IsSafeExternalProtocolScheme(found.url)) {
    g_autoptr(GError) err = nullptr;
    if (!g_app_info_launch_default_for_uri(found.url.c_str(), nullptr, &err)) {
      const char* argv[] = {"xdg-open", found.url.c_str(), nullptr};
      kajo_spawn_detached_argv(nullptr, argv, nullptr, nullptr);
    }
  }
}

void KajoBrowserWindow::CancelJsDialogsForTab(uint64_t tab_id, bool invoke_callbacks) {
  std::vector<PendingJsDialog> removed;
  for (auto it = pending_js_dialogs_.begin(); it != pending_js_dialogs_.end();) {
    if (it->tab_id == tab_id) {
      removed.push_back(std::move(*it));
      it = pending_js_dialogs_.erase(it);
    } else {
      ++it;
    }
  }
  if (!removed.empty()) {
    SyncJsDialogOverlay();
    if (invoke_callbacks) {
      for (auto& dlg : removed) {
        if (dlg.cb) dlg.cb->Continue(dlg.kind == "beforeunload", "");
      }
    }
  }
}

void KajoBrowserWindow::CancelTabModalsForTab(uint64_t tab_id, bool invoke_callbacks) {
  CancelJsDialogsForTab(tab_id, invoke_callbacks);
  std::vector<PendingAuthReq> removed_auth;
  for (auto it = pending_auth_reqs_.begin(); it != pending_auth_reqs_.end();) {
    if (it->tab_id == tab_id) {
      removed_auth.push_back(std::move(*it));
      it = pending_auth_reqs_.erase(it);
    } else {
      ++it;
    }
  }
  std::vector<PendingCertError> removed_cert;
  for (auto it = pending_cert_errors_.begin(); it != pending_cert_errors_.end();) {
    if (it->tab_id == tab_id) {
      removed_cert.push_back(std::move(*it));
      it = pending_cert_errors_.erase(it);
    } else {
      ++it;
    }
  }
  bool removed_ext = false;
  for (auto it = pending_ext_protos_.begin(); it != pending_ext_protos_.end();) {
    if (it->tab_id == tab_id) {
      it = pending_ext_protos_.erase(it);
      removed_ext = true;
    } else {
      ++it;
    }
  }
  if (!removed_auth.empty() || !removed_cert.empty() || removed_ext) {
    SyncJsDialogOverlay();
    for (auto& a : removed_auth) {
      if (a.cb) a.cb->Cancel();
    }
    for (auto& c : removed_cert) {
      if (c.cb) c.cb->Cancel();
    }
  }
}

void KajoBrowserWindow::ClearUnresponsiveForTab(uint64_t tab_id) {
  if (unresponsive_tabs_.erase(tab_id) > 0) {
    UpdateOverlayBounds();
    PushStateImmediate();
  }
}

void KajoBrowserWindow::RespondUnresponsiveTab(uint64_t tab_id, const std::string& action) {
  if (closing_) return;
  auto it = unresponsive_tabs_.find(tab_id);
  CefRefPtr<CefUnresponsiveProcessCallback> cb;
  if (it != unresponsive_tabs_.end()) {
    cb = std::move(it->second);
    unresponsive_tabs_.erase(it);
  }
  if (action == "close") {
    if (cb) cb->Terminate();
    CloseTab(tab_id);
    return;
  }
  if (action == "reload") {
    reload_after_terminate_tabs_.insert(tab_id);
    UpdateOverlayBounds();
    PushStateImmediate();
    if (cb) {
      cb->Terminate();
    } else if (TabEntry* e = FindEntry(tab_id)) {
      reload_after_terminate_tabs_.erase(tab_id);
      if (e->browser) e->browser->ReloadIgnoreCache();
    }
    return;
  }
  if (cb) cb->Wait();
  UpdateOverlayBounds();
  PushStateImmediate();
}

bool KajoBrowserWindow::OnTabJsDialog(uint64_t tab_id,
                                      const std::string& origin_url,
                                      CefJSDialogHandler::JSDialogType dialog_type,
                                      const std::string& message_text,
                                      const std::string& default_prompt_text,
                                      CefRefPtr<CefJSDialogCallback> callback,
                                      bool* suppress_message) {
  if (closing_ || !callback || !FindEntry(tab_id)) {
    if (suppress_message) *suppress_message = true;
    return false;
  }
  PendingJsDialog dlg;
  dlg.req_id = next_js_dialog_req_id_++;
  dlg.tab_id = tab_id;
  if (dialog_type == JSDIALOGTYPE_CONFIRM) dlg.kind = "confirm";
  else if (dialog_type == JSDIALOGTYPE_PROMPT) dlg.kind = "prompt";
  else dlg.kind = "alert";
  dlg.origin = NormalizeOrigin(origin_url);
  dlg.message = message_text;
  dlg.default_prompt = default_prompt_text;
  dlg.cb = std::move(callback);
  pending_js_dialogs_.push_back(std::move(dlg));
  SyncJsDialogOverlay();
  return true;
}

bool KajoBrowserWindow::OnTabBeforeUnloadDialog(uint64_t tab_id,
                                                const std::string& message_text,
                                                bool is_reload,
                                                CefRefPtr<CefJSDialogCallback> callback) {
  if (closing_ || !callback || !FindEntry(tab_id)) {
    if (callback) callback->Continue(true, "");
    return true;
  }
  PendingJsDialog dlg;
  dlg.req_id = next_js_dialog_req_id_++;
  dlg.tab_id = tab_id;
  dlg.kind = "beforeunload";
  if (KajoWebTabMeta* t = web_model_find_tab(model_, tab_id)) {
    if (t->uri) dlg.origin = NormalizeOrigin(t->uri);
  }
  dlg.message = message_text;
  dlg.is_reload = is_reload;
  dlg.cb = std::move(callback);
  pending_js_dialogs_.push_back(std::move(dlg));
  SyncJsDialogOverlay();
  return true;
}

void KajoBrowserWindow::OnTabResetJsDialogs(uint64_t tab_id) {
  CancelJsDialogsForTab(tab_id, false);
}

bool KajoBrowserWindow::OnTabRenderUnresponsive(
    uint64_t tab_id,
    CefRefPtr<CefUnresponsiveProcessCallback> callback) {
  if (closing_ || !FindEntry(tab_id)) {
    if (callback) callback->Terminate();
    return true;
  }
  unresponsive_tabs_[tab_id] = std::move(callback);
  UpdateOverlayBounds();
  PushStateImmediate();
  return true;
}

void KajoBrowserWindow::OnTabRenderResponsive(uint64_t tab_id) {
  ClearUnresponsiveForTab(tab_id);
}

bool KajoBrowserWindow::OnTabAuthRequired(uint64_t tab_id,
                                          bool is_proxy,
                                          const std::string& origin_url,
                                          const std::string& host,
                                          int port,
                                          const std::string& realm,
                                          const std::string& scheme,
                                          CefRefPtr<CefAuthCallback> callback) {
  if (closing_ || !callback || !FindEntry(tab_id)) return false;
  PendingAuthReq req;
  req.req_id = next_auth_req_id_++;
  req.tab_id = tab_id;
  req.is_proxy = is_proxy;
  req.origin_url = origin_url;
  req.host = host;
  req.port = port;
  req.realm = realm;
  req.scheme = scheme;
  req.cb = std::move(callback);
  pending_auth_reqs_.push_back(std::move(req));
  SyncJsDialogOverlay();
  return true;
}

bool KajoBrowserWindow::OnTabCertificateError(uint64_t tab_id,
                                              int error_code,
                                              const std::string& request_url,
                                              CefRefPtr<CefCallback> callback) {
  if (closing_ || !callback || !FindEntry(tab_id)) return false;
  std::string host = CefAdblockEngine::ExtractHost(request_url);
  if (!host.empty() && allowed_cert_hosts_.count(host) > 0) {
    callback->Continue();
    return true;
  }
  PendingCertError ce;
  ce.req_id = next_cert_err_req_id_++;
  ce.tab_id = tab_id;
  ce.error_code = error_code;
  ce.error_label = FormatCertErrorLabel(error_code);
  ce.host = host;
  ce.url = request_url;
  ce.cb = std::move(callback);
  pending_cert_errors_.push_back(std::move(ce));
  SyncJsDialogOverlay();
  return true;
}

void KajoBrowserWindow::OnTabExternalProtocol(uint64_t tab_id,
                                              const std::string& scheme,
                                              const std::string& url) {
  if (closing_ || !FindEntry(tab_id) || !IsSafeExternalProtocolScheme(url)) return;
  for (const auto& existing : pending_ext_protos_) {
    if (existing.tab_id == tab_id && existing.url == url) return;
  }
  PendingExtProtocol ep;
  ep.req_id = next_ext_proto_req_id_++;
  ep.tab_id = tab_id;
  ep.scheme = scheme;
  ep.url = url;
  pending_ext_protos_.push_back(std::move(ep));
  SyncJsDialogOverlay();
}

void KajoBrowserWindow::RecordPrintedPdfDownload(const std::string& pdf_path) {
  if (pdf_path.empty()) return;
  std::error_code ec;
  const int64_t sz = std::filesystem::exists(pdf_path, ec)
                         ? static_cast<int64_t>(std::filesystem::file_size(pdf_path, ec))
                         : 0;
  const std::string fn = std::filesystem::path(pdf_path).filename().string();
  ChromeDownloadView dv;
  dv.id = 0;
  dv.url = "file://" + pdf_path;
  dv.filename = fn;
  dv.full_path = pdf_path;
  dv.percent = 100;
  dv.received_bytes = sz;
  dv.total_bytes = sz;
  dv.updated_at_ms = g_get_real_time() / 1000;
  dv.complete = true;
  if (!cfg_.private_mode && storage_) {
    dv.db_id = web_storage_record_download(
        storage_, dv.url.c_str(), dv.filename.c_str(), dv.full_path.c_str(),
        dv.received_bytes, dv.total_bytes, "complete");
  }
  downloads_.insert(downloads_.begin(), dv);
  TrimRetainedDownloads(&downloads_);
  InvalidateDownloadsSnapshot();
  downloads_unseen_complete_ = true;
  ShowTopbarToast("Saved PDF: " + fn);
  PushStateImmediate();
}

void KajoBrowserWindow::OnTabPrintPdfSaved(uint64_t /*tab_id*/, const std::string& pdf_path) {
  if (closing_) return;
  RecordPrintedPdfDownload(pdf_path);
}

void KajoBrowserWindow::PrintActiveTab() {
  if (closing_) return;
  TabEntry* e = ActiveEntry();
  if (!e || !e->browser || !e->browser->GetHost()) return;
  std::string title = "page";
  if (KajoWebTabMeta* t = web_model_find_tab(model_, e->id)) {
    if (t->title && t->title[0] != '\0') title = t->title;
  }
  std::string dir = download_dir_;
  if (dir.empty()) {
    const char* dl = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    dir = dl ? std::string(dl) : (std::string(g_get_home_dir()) + "/Downloads");
  }
  g_mkdir_with_parents(dir.c_str(), 0755);
  std::filesystem::path dest = std::filesystem::path(dir) / SanitizePdfFilename(title);
  std::error_code ec;
  if (std::filesystem::exists(dest, ec)) {
    const std::string stem = dest.stem().string();
    for (int i = 1; i <= 999; ++i) {
      std::filesystem::path cand =
          std::filesystem::path(dir) / (stem + "-" + std::to_string(i) + ".pdf");
      if (!std::filesystem::exists(cand, ec)) {
        dest = cand;
        break;
      }
    }
  }

  class PdfSaveCallback : public CefPdfPrintCallback {
  public:
    explicit PdfSaveCallback(std::shared_ptr<WindowCallbackGate> gate) : gate_(std::move(gate)) {}
    void OnPdfPrintFinished(const CefString& path, bool ok) override {
      CEF_REQUIRE_UI_THREAD();
      if (!gate_) return;
      if (KajoBrowserWindow* win = gate_->GetIfAlive()) {
        if (ok) win->RecordPrintedPdfDownload(path.ToString());
        else win->ShowTopbarToast("PDF print failed");
      }
    }

  private:
    std::shared_ptr<WindowCallbackGate> gate_;
    IMPLEMENT_REFCOUNTING(PdfSaveCallback);
  };

  CefPdfPrintSettings settings;
  settings.print_background = 1;
  settings.prefer_css_page_size = 1;
  settings.paper_width = 8.27;
  settings.paper_height = 11.69;
  ShowTopbarToast("Printing to PDF...");
  e->browser->GetHost()->PrintToPDF(dest.string(), settings, new PdfSaveCallback(callback_gate_));
}

}  // namespace kajo_web
