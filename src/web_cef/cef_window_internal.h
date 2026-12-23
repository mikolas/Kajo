#ifndef KAJO_WEB_CEF_WINDOW_INTERNAL_H
#define KAJO_WEB_CEF_WINDOW_INTERNAL_H

#include "web_cef/cef_window.h"

#include <glib.h>

#include <cctype>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "include/cef_task.h"
#include "include/cef_urlrequest.h"
#include "web_cef/cef_site_util.h"

namespace kajo_web {

enum ChromeRole {
  ROLE_TOPBAR = 1,
  ROLE_RAIL = 2,
  ROLE_OVERLAY = 3,
  ROLE_AC = 4,
  ROLE_INFOBAR = 5,
  ROLE_CTXMENU = 6,
};

enum WindowAccelId {
  ACCEL_NEW_TAB = 1001,
  ACCEL_CLOSE_TAB,
  ACCEL_REOPEN_TAB,
  ACCEL_FOCUS_OMNIBAR,
  ACCEL_PALETTE,
  ACCEL_FIND,
  ACCEL_RELOAD,
  ACCEL_HARD_RELOAD,
  ACCEL_TOGGLE_RAIL,
  ACCEL_TOGGLE_TOPBAR,
  ACCEL_BOOKMARK,
  ACCEL_MUTE_TAB,
  ACCEL_DOWNLOADS,
  ACCEL_PROFILES,
  ACCEL_PRIVATE_WINDOW,
  ACCEL_SETTINGS,
  ACCEL_FULLSCREEN,
  ACCEL_DEVTOOLS,
  ACCEL_VIEW_SOURCE,
  ACCEL_MEDIA,
  ACCEL_PRINT,
  ACCEL_QUIT,
};

inline std::string ExtractUrlPathKey(const std::string& url) {
  const size_t q = url.find_first_of("?#");
  return (q == std::string::npos) ? url : url.substr(0, q);
}

inline std::string FormatByteSizeShort(int64_t b) {
  if (b <= 0) return "";
  char buf[32];
  if (b >= 1073741824LL) {
    g_snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(b) / 1073741824.0);
  } else if (b >= 1048576LL) {
    g_snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / 1048576.0);
  } else if (b >= 1024LL) {
    g_snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(b) / 1024.0);
  } else {
    g_snprintf(buf, sizeof(buf), "%" G_GINT64_FORMAT " B", b);
  }
  return std::string(buf);
}

inline std::string ToLowerCopy(const std::string& s) {
  std::string out = s;
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

inline bool ContainsInsensitive(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return true;
  return ToLowerCopy(hay).find(ToLowerCopy(needle)) != std::string::npos;
}

inline std::string GetQueryParam(const std::string& query, const std::string& key) {
  if (query.empty()) return "";
  std::string k = key + "=";
  size_t pos = 0;
  while (pos < query.size()) {
    size_t amp = query.find('&', pos);
    std::string pair = (amp == std::string::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
    if (pair.rfind(k, 0) == 0) {
      std::string val = pair.substr(k.size());
      for (char& c : val) {
        if (c == '+') c = ' ';
      }
      g_autofree gchar* unescaped = g_uri_unescape_string(val.c_str(), nullptr);
      return unescaped ? std::string(unescaped) : val;
    }
    if (amp == std::string::npos) break;
    pos = amp + 1;
  }
  return "";
}

class UiTask : public CefTask {
public:
  explicit UiTask(std::function<void()> fn) : fn_(std::move(fn)) {}
  void Execute() override {
    if (fn_) fn_();
  }

private:
  std::function<void()> fn_;
  IMPLEMENT_REFCOUNTING(UiTask);
};

class ChromeViewClient : public CefClient,
                         public CefLifeSpanHandler,
                         public CefDragHandler,
                         public CefKeyboardHandler,
                         public CefRequestHandler,
                         public CefContextMenuHandler,
                         public CefFocusHandler {
public:
  ChromeViewClient(KajoBrowserWindow* owner, ChromeRole role)
      : owner_(owner), role_(role) {}

  void Detach() { owner_ = nullptr; }

  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefDragHandler> GetDragHandler() override { return this; }
  CefRefPtr<CefKeyboardHandler> GetKeyboardHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
  CefRefPtr<CefFocusHandler> GetFocusHandler() override { return this; }

  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override {
    if (owner_) owner_->OnChromeBrowserCreated(role_, browser);
  }

  void OnBeforeClose(CefRefPtr<CefBrowser> browser) override {
    if (owner_ && owner_->router()) owner_->router()->OnBeforeClose(browser);
  }

  void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser,
                                 TerminationStatus status,
                                 int error_code,
                                 const CefString& error_string) override {
    if (owner_ && owner_->router()) owner_->router()->OnRenderProcessTerminated(browser);
  }

  bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser,
                      CefRefPtr<CefFrame> frame,
                      CefRefPtr<CefRequest> request,
                      bool user_gesture,
                      bool is_redirect) override {
    if (owner_ && owner_->router()) owner_->router()->OnBeforeBrowse(browser, frame);
    return false;
  }

  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser,
                                CefRefPtr<CefFrame> frame,
                                CefProcessId source_process,
                                CefRefPtr<CefProcessMessage> message) override {
    if (owner_ && owner_->router()) {
      return owner_->router()->OnProcessMessageReceived(browser, frame, source_process, message);
    }
    return false;
  }

  void OnDraggableRegionsChanged(CefRefPtr<CefBrowser> browser,
                                 CefRefPtr<CefFrame> frame,
                                 const std::vector<CefDraggableRegion>& regions) override {
    if (owner_ && role_ == ROLE_TOPBAR) {
      owner_->OnChromeDraggableRegions(regions);
    }
  }

  bool OnPreKeyEvent(CefRefPtr<CefBrowser> /*browser*/,
                     const CefKeyEvent& event,
                     CefEventHandle /*os_event*/,
                     bool* is_keyboard_shortcut) override {
    if (event.type == KEYEVENT_RAWKEYDOWN) {
      const bool ctrl = (event.modifiers & EVENTFLAG_CONTROL_DOWN) != 0;
      const bool shift = (event.modifiers & EVENTFLAG_SHIFT_DOWN) != 0;
      const bool alt = (event.modifiers & EVENTFLAG_ALT_DOWN) != 0;
      const ShortcutDispatchPhase phase = ClassifyTabShortcutPhase(
          event.windows_key_code, ctrl, shift, alt,
          static_cast<int>(event.character),
          static_cast<int>(event.unmodified_character));
      if (phase == ShortcutDispatchPhase::kPostKeyFallback) {
        if (is_keyboard_shortcut) *is_keyboard_shortcut = true;
        return false;
      }
    }
    if (owner_ && owner_->OnChromeShortcut(event)) {
      return true;
    }
    return false;
  }

  bool OnKeyEvent(CefRefPtr<CefBrowser> /*browser*/,
                  const CefKeyEvent& event,
                  CefEventHandle /*os_event*/) override {
    if (owner_ && owner_->OnChromePostKeyShortcut(event)) {
      return true;
    }
    return false;
  }

  void OnBeforeContextMenu(CefRefPtr<CefBrowser> /*browser*/,
                           CefRefPtr<CefFrame> /*frame*/,
                           CefRefPtr<CefContextMenuParams> params,
                           CefRefPtr<CefMenuModel> model) override {
    if (!model) return;
    if (role_ == ROLE_CTXMENU || !params || !params->IsEditable()) {
      model->Clear();
    }
  }

  bool RunContextMenu(CefRefPtr<CefBrowser> /*browser*/,
                      CefRefPtr<CefFrame> /*frame*/,
                      CefRefPtr<CefContextMenuParams> params,
                      CefRefPtr<CefMenuModel> model,
                      CefRefPtr<CefRunContextMenuCallback> callback) override {
    if (role_ == ROLE_CTXMENU) {
      if (callback) callback->Cancel();
      return true;
    }
    if (owner_ && params && params->IsEditable()) {
      const std::vector<ChromeContextMenuItem> items = SnapshotCefMenuModel(model);
      if (items.empty()) {
        if (callback) callback->Cancel();
        return true;
      }
      return owner_->OpenChromeContextMenu(
          role_, params->GetXCoord(), params->GetYCoord(), items, callback);
    }
    return false;
  }

  void OnContextMenuDismissed(CefRefPtr<CefBrowser> /*browser*/,
                              CefRefPtr<CefFrame> /*frame*/) override {
    if (owner_) owner_->OnChromeContextMenuDismissed(role_);
  }

  bool OnSetFocus(CefRefPtr<CefBrowser> /*browser*/, FocusSource source) override {
    if (role_ == ROLE_AC) return true;
    if (source == FOCUS_SOURCE_NAVIGATION) return true;
    return false;
  }

  void OnGotFocus(CefRefPtr<CefBrowser> /*browser*/) override {
    if (owner_ && role_ != ROLE_CTXMENU) {
      owner_->OnChromeViewGotFocus(role_);
    }
  }

private:
  KajoBrowserWindow* owner_;
  ChromeRole role_;
  IMPLEMENT_REFCOUNTING(ChromeViewClient);
};

class KajoBrowserViewDelegate : public CefBrowserViewDelegate {
public:
  explicit KajoBrowserViewDelegate(KajoBrowserWindow* owner) : owner_(owner) {}

  void Detach() { owner_ = nullptr; }

  cef_runtime_style_t GetBrowserRuntimeStyle() override {
    return CEF_RUNTIME_STYLE_ALLOY;
  }

  CefSize GetPreferredSize(CefRefPtr<CefView> view) override {
    if (owner_) return owner_->GetPreferredChromeViewSize(view);
    return CefSize();
  }

  bool OnPopupBrowserViewCreated(CefRefPtr<CefBrowserView> browser_view,
                                 CefRefPtr<CefBrowserView> popup_browser_view,
                                 bool is_devtools) override {
    /* Let DevTools or explicit opener popups open in their own window */
    return false;
  }

private:
  KajoBrowserWindow* owner_;
  IMPLEMENT_REFCOUNTING(KajoBrowserViewDelegate);
};

class KajoPanelDelegate : public CefPanelDelegate {
public:
  explicit KajoPanelDelegate(KajoBrowserWindow* owner) : owner_(owner) {}

  void Detach() { owner_ = nullptr; }

  CefSize GetPreferredSize(CefRefPtr<CefView> view) override {
    if (owner_) return owner_->GetPreferredChromeViewSize(view);
    return CefSize();
  }

private:
  KajoBrowserWindow* owner_;
  IMPLEMENT_REFCOUNTING(KajoPanelDelegate);
};

class FilterDownloadClient : public CefURLRequestClient {
public:
  FilterDownloadClient(CefRefPtr<KajoBrowserWindow> win, std::string id)
      : win_(std::move(win)), id_(std::move(id)) {}

  void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
    const int status = (request && request->GetResponse())
                           ? request->GetResponse()->GetStatus()
                           : 0;
    const bool ok = request && request->GetRequestStatus() == UR_SUCCESS && status == 200;
    win_->HandleFilterListDownloadComplete(id_, ok, status, body_);
  }

  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadData(CefRefPtr<CefURLRequest>, const void* data, size_t len) override {
    if (data && len > 0 && body_.size() < 32U * 1024U * 1024U) {
      body_.append(static_cast<const char*>(data), len);
    }
  }
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&,
                          const CefString&, CefRefPtr<CefAuthCallback>) override {
    return false;
  }

private:
  CefRefPtr<KajoBrowserWindow> win_;
  std::string id_;
  std::string body_;
  IMPLEMENT_REFCOUNTING(FilterDownloadClient);
};

class WebAssetFetchClient : public CefURLRequestClient {
public:
  using DoneCb = std::function<void(bool ok,
                                    int http_status,
                                    const std::string& content_type,
                                    std::vector<uint8_t> body)>;

  explicit WebAssetFetchClient(DoneCb cb) : cb_(std::move(cb)) {}

  void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
    const int status = (request && request->GetResponse())
                           ? request->GetResponse()->GetStatus()
                           : 0;
    const std::string mime = (request && request->GetResponse())
                                 ? request->GetResponse()->GetMimeType().ToString()
                                 : "";
    const bool ok = request && request->GetRequestStatus() == UR_SUCCESS && status >= 200 && status < 300;
    if (cb_) cb_(ok, status, mime, std::move(body_));
    cb_ = nullptr;
  }

  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadData(CefRefPtr<CefURLRequest>, const void* data, size_t len) override {
    if (data && len > 0 && body_.size() + len <= 4U * 1024U * 1024U) {
      const auto* p = static_cast<const uint8_t*>(data);
      body_.insert(body_.end(), p, p + len);
    }
  }
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&,
                          const CefString&, CefRefPtr<CefAuthCallback>) override {
    return false;
  }

private:
  DoneCb cb_;
  std::vector<uint8_t> body_;
  IMPLEMENT_REFCOUNTING(WebAssetFetchClient);
};

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_WINDOW_INTERNAL_H
