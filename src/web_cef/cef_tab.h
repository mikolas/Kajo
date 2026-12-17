#ifndef KAJO_WEB_CEF_TAB_H
#define KAJO_WEB_CEF_TAB_H

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "include/cef_client.h"
#include "include/cef_context_menu_handler.h"
#include "include/cef_display_handler.h"
#include "include/cef_download_handler.h"
#include "include/cef_find_handler.h"
#include "include/cef_focus_handler.h"
#include "include/cef_jsdialog_handler.h"
#include "include/cef_keyboard_handler.h"
#include "include/cef_life_span_handler.h"
#include "include/cef_load_handler.h"
#include "include/cef_permission_handler.h"
#include "include/cef_print_handler.h"
#include "include/cef_request_handler.h"
#include "include/cef_resource_request_handler.h"
#include "web_cef/cef_adblock.h"
#include "web_cef/cef_chrome_ui.h"
#include "web_cef/cef_prefs_helper.h"
#include "web_cef/cef_webapps.h"

namespace kajo_web {

enum KajoContextCommand {
  KAJO_CTX_OPEN_LINK_TAB = 1,
  KAJO_CTX_COPY_LINK_URL = 2,
  KAJO_CTX_SAVE_LINK_AS = 3,
  KAJO_CTX_OPEN_IMAGE_TAB = 4,
  KAJO_CTX_SAVE_IMAGE_AS = 5,
  KAJO_CTX_COPY_IMAGE = 6,
  KAJO_CTX_COPY_IMAGE_URL = 7,
  KAJO_CTX_OPEN_MEDIA_TAB = 8,
  KAJO_CTX_SAVE_MEDIA_AS = 9,
  KAJO_CTX_COPY_MEDIA_URL = 10,
  KAJO_CTX_PLAY_IN_PLAYER = 11,
  KAJO_CTX_VIEW_SOURCE = 12,
  KAJO_CTX_PRINT = 13,
};

struct TabMediaCapture {
  std::string kind; /* "HLS", "DASH", "VIMEO", "VIDEO", "AUDIO" */
  std::string uri;
  std::string mime;
  std::string manifest_body;
  std::string referer;
  std::string origin;
  std::string user_agent;
  std::string suggested_filename;
  std::map<std::string, std::string> headers;
  int64_t size_bytes = 0;
};

class TabCallbacks {
public:
  virtual ~TabCallbacks() = default;

  virtual void OnTabBrowserCreated(uint64_t tab_id, CefRefPtr<CefBrowser> browser) = 0;
  virtual void OnTabBrowserClosing(uint64_t tab_id) = 0;
  virtual void OnTabAddressChanged(uint64_t tab_id, const std::string& url) = 0;
  virtual void OnTabTitleChanged(uint64_t tab_id, const std::string& title) = 0;
  virtual void OnTabFaviconChanged(uint64_t tab_id, const std::string& favicon_url) = 0;
  virtual void OnTabLoadingChanged(uint64_t tab_id, bool loading, bool can_back, bool can_forward) = 0;
  virtual void OnTabFullscreenChanged(uint64_t tab_id, bool fullscreen) = 0;
  virtual void OnTabAudioStateChanged(uint64_t tab_id, bool audible) = 0;
  virtual void OnTabOpenUrl(uint64_t from_tab_id, const std::string& url, bool foreground) = 0;
  virtual bool OnTabBeforeBrowseAction(uint64_t tab_id,
                                       const std::string& url,
                                       const std::string& prev_url,
                                       bool user_gesture) = 0;
  virtual void OnTabRequestClose(uint64_t tab_id) = 0;
  virtual void OnTabMediaDetected(uint64_t /*tab_id*/,
                                  const std::string& /*kind*/,
                                  const std::string& /*uri*/,
                                  const std::string& /*mime*/,
                                  int64_t /*size_bytes*/,
                                  const std::string& /*referer*/,
                                  const std::string& /*user_agent*/) {}
  virtual void OnTabBlockedChanged(uint64_t tab_id) = 0;
  virtual void OnTabFindResult(uint64_t tab_id, int count, int active_ordinal, bool final_update) = 0;
  virtual bool OnTabShortcut(uint64_t tab_id, const CefKeyEvent& event) = 0;
  virtual bool OnTabPostKeyShortcut(uint64_t /*tab_id*/, const CefKeyEvent& /*event*/) {
    return false;
  }
  virtual bool OnTabSetFocus(uint64_t /*tab_id*/, CefFocusHandler::FocusSource /*source*/) {
    return false;
  }
  virtual void OnTabGotFocus(uint64_t tab_id) = 0;
  virtual std::string GetSuggestedDownloadPath(const std::string& suggested_name, bool* out_ask) = 0;
  virtual void OnTabDownloadUpdated(uint64_t tab_id,
                                    const ChromeDownloadView& dl,
                                    CefRefPtr<CefDownloadItemCallback> callback) = 0;
  virtual bool OnTabContextCommand(uint64_t tab_id, int command_id, const std::string& target_url) = 0;
  virtual void OnTabCrashed(uint64_t tab_id,
                            int status,
                            int error_code,
                            const std::string& error_string) = 0;
  virtual bool OnTabMediaPermissionRequest(uint64_t tab_id,
                                           const std::string& origin,
                                           uint32_t perms,
                                           CefRefPtr<CefMediaAccessCallback> callback) = 0;
  virtual bool OnTabPermissionPrompt(uint64_t tab_id,
                                     uint64_t prompt_id,
                                     const std::string& origin,
                                     uint32_t perms,
                                     CefRefPtr<CefPermissionPromptCallback> callback) = 0;
  virtual void OnTabPermissionDismiss(uint64_t tab_id, uint64_t prompt_id) = 0;

  /* Optional hooks for WebApp navigation, native auth popups, Web Notifications & PWA probing. */
  virtual bool OnTabRunContextMenu(
      uint64_t /*tab_id*/,
      int /*x*/,
      int /*y*/,
      const std::vector<ChromeContextMenuItem>& /*items*/,
      CefRefPtr<CefRunContextMenuCallback> /*callback*/) {
    return false;
  }
  virtual void OnTabContextMenuDismissed(uint64_t /*tab_id*/) {}
  virtual bool OnTabShouldInterceptNavigation(uint64_t /*tab_id*/,
                                            const std::string& /*url*/,
                                            bool /*is_redirect*/,
                                            bool /*user_gesture*/) {
    return false;
  }
  virtual void OnTabWebNotifyShow(uint64_t /*tab_id*/,
                                    const std::string& /*origin*/,
                                    const std::string& /*title*/,
                                    const std::string& /*body*/,
                                    const std::string& /*tag*/,
                                    const std::string& /*js_notif_id*/) {}
  virtual void OnTabWebNotifyClose(uint64_t /*tab_id*/,
                                     const std::string& /*js_notif_id*/) {}
  virtual void OnTabWebNotifyRequestPerm(uint64_t /*tab_id*/,
                                           const std::string& /*origin*/,
                                           int /*req_id*/) {}
  virtual std::string QueryTabWebNotifyPermission(uint64_t /*tab_id*/,
                                                  const std::string& /*origin*/) {
    return "default";
  }
  virtual void OnTabWebAppProbeResult(uint64_t /*tab_id*/,
                                      const std::string& /*page_url*/,
                                      const std::string& /*manifest_url*/,
                                      const std::string& /*icon_url*/,
                                      const std::string& /*title*/,
                                      const std::string& /*theme_color*/) {}
  virtual void OnTabMediaCaptured(uint64_t /*tab_id*/, const TabMediaCapture& /*cap*/) {}
  virtual void OnTabMainNavigation(uint64_t /*tab_id*/, const std::string& /*url*/) {}
  virtual void OnTabFormDirtyChanged(uint64_t /*tab_id*/, bool /*dirty*/) {}
  virtual bool OnTabJsDialog(uint64_t /*tab_id*/,
                             const std::string& /*origin_url*/,
                             CefJSDialogHandler::JSDialogType /*dialog_type*/,
                             const std::string& /*message_text*/,
                             const std::string& /*default_prompt_text*/,
                             CefRefPtr<CefJSDialogCallback> /*callback*/,
                             bool* /*suppress_message*/) {
    return false;
  }
  virtual bool OnTabBeforeUnloadDialog(uint64_t /*tab_id*/,
                                       const std::string& /*message_text*/,
                                       bool /*is_reload*/,
                                       CefRefPtr<CefJSDialogCallback> /*callback*/) {
    return false;
  }
  virtual void OnTabResetJsDialogs(uint64_t /*tab_id*/) {}
  virtual bool OnTabRenderUnresponsive(uint64_t /*tab_id*/,
                                       CefRefPtr<CefUnresponsiveProcessCallback> /*callback*/) {
    return false;
  }
  virtual void OnTabRenderResponsive(uint64_t /*tab_id*/) {}
  virtual bool OnTabAuthRequired(uint64_t /*tab_id*/,
                                 bool /*is_proxy*/,
                                 const std::string& /*origin_url*/,
                                 const std::string& /*host*/,
                                 int /*port*/,
                                 const std::string& /*realm*/,
                                 const std::string& /*scheme*/,
                                 CefRefPtr<CefAuthCallback> /*callback*/) {
    return false;
  }
  virtual bool OnTabCertificateError(uint64_t /*tab_id*/,
                                     int /*error_code*/,
                                     const std::string& /*request_url*/,
                                     CefRefPtr<CefCallback> /*callback*/) {
    return false;
  }
  virtual void OnTabExternalProtocol(uint64_t /*tab_id*/,
                                     const std::string& /*scheme*/,
                                     const std::string& /*url*/) {}
  virtual void OnTabPrintPdfSaved(uint64_t /*tab_id*/, const std::string& /*pdf_path*/) {}
};

/* Per-tab CefClient handling blocking, media sniffing, popups, downloads, and events. */
class CefTabClient : public CefClient,
                     public CefLifeSpanHandler,
                     public CefLoadHandler,
                     public CefDisplayHandler,
                     public CefRequestHandler,
                     public CefResourceRequestHandler,
                     public CefCookieAccessFilter,
                     public CefPermissionHandler,
                     public CefDownloadHandler,
                     public CefFindHandler,
                     public CefKeyboardHandler,
                     public CefContextMenuHandler,
                     public CefFocusHandler,
                     public CefJSDialogHandler,
                     public CefPrintHandler {
public:
  CefTabClient(uint64_t tab_id,
               std::shared_ptr<CefAdblockEngine> adblock,
               TabCallbacks* callbacks);

  void DetachCallbacks();
  void SetHttpsOnly(bool https_only);
  void SetCookiePolicy(int cookie_policy);
  void SetNativeThirdPartyCookieControls(bool enabled);
  void SetDevToolsEnabled(bool enabled);
  void SetDownloadDir(const std::string& dir);
  void SetPopupPolicy(PopupPolicySnapshot policy);
  void SetUserScripts(bool enabled, std::shared_ptr<const LoadedUserScripts> scripts);
  void RefreshCosmeticInjection(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame);

  /* CefClient */
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
  CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
  CefRefPtr<CefFindHandler> GetFindHandler() override { return this; }
  CefRefPtr<CefKeyboardHandler> GetKeyboardHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
  CefRefPtr<CefFocusHandler> GetFocusHandler() override { return this; }
  CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
  CefRefPtr<CefPrintHandler> GetPrintHandler() override { return this; }
  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser,
                                CefRefPtr<CefFrame> frame,
                                CefProcessId source_process,
                                CefRefPtr<CefProcessMessage> message) override;

  /* CefLifeSpanHandler */
  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
  bool DoClose(CefRefPtr<CefBrowser> browser) override;
  void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;
  bool OnBeforePopup(CefRefPtr<CefBrowser> browser,
                     CefRefPtr<CefFrame> frame,
                     int popup_id,
                     const CefString& target_url,
                     const CefString& target_frame_name,
                     cef_window_open_disposition_t target_disposition,
                     bool user_gesture,
                     const CefPopupFeatures& popupFeatures,
                     CefWindowInfo& windowInfo,
                     CefRefPtr<CefClient>& client,
                     CefBrowserSettings& settings,
                     CefRefPtr<CefDictionaryValue>& extra_info,
                     bool* no_javascript_access) override;

  /* CefLoadHandler */
  void OnLoadingStateChange(CefRefPtr<CefBrowser> browser,
                            bool isLoading,
                            bool canGoBack,
                            bool canGoForward) override;
  void OnLoadStart(CefRefPtr<CefBrowser> browser,
                   CefRefPtr<CefFrame> frame,
                   TransitionType transition_type) override;
  void OnLoadEnd(CefRefPtr<CefBrowser> browser,
                 CefRefPtr<CefFrame> frame,
                 int httpStatusCode) override;
  void OnLoadError(CefRefPtr<CefBrowser> browser,
                   CefRefPtr<CefFrame> frame,
                   ErrorCode errorCode,
                   const CefString& errorText,
                   const CefString& failedUrl) override;

  /* CefDisplayHandler */
  void OnAddressChange(CefRefPtr<CefBrowser> browser,
                       CefRefPtr<CefFrame> frame,
                       const CefString& url) override;
  void OnTitleChange(CefRefPtr<CefBrowser> browser,
                     const CefString& title) override;
  void OnFaviconURLChange(CefRefPtr<CefBrowser> browser,
                          const std::vector<CefString>& icon_urls) override;
  void OnFullscreenModeChange(CefRefPtr<CefBrowser> browser,
                              bool fullscreen) override;

  /* CefRequestHandler */
  bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser,
                      CefRefPtr<CefFrame> frame,
                      CefRefPtr<CefRequest> request,
                      bool user_gesture,
                      bool is_redirect) override;
  bool OnOpenURLFromTab(CefRefPtr<CefBrowser> browser,
                        CefRefPtr<CefFrame> frame,
                        const CefString& target_url,
                        cef_window_open_disposition_t target_disposition,
                        bool user_gesture) override;
  CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(
      CefRefPtr<CefBrowser> browser,
      CefRefPtr<CefFrame> frame,
      CefRefPtr<CefRequest> request,
      bool is_navigation,
      bool is_download,
      const CefString& request_initiator,
      bool& disable_default_handling) override;
  bool GetAuthCredentials(CefRefPtr<CefBrowser> browser,
                          const CefString& origin_url,
                          bool isProxy,
                          const CefString& host,
                          int port,
                          const CefString& realm,
                          const CefString& scheme,
                          CefRefPtr<CefAuthCallback> callback) override;
  bool OnCertificateError(CefRefPtr<CefBrowser> browser,
                          cef_errorcode_t cert_error,
                          const CefString& request_url,
                          CefRefPtr<CefSSLInfo> ssl_info,
                          CefRefPtr<CefCallback> callback) override;
  bool OnRenderProcessUnresponsive(
      CefRefPtr<CefBrowser> browser,
      CefRefPtr<CefUnresponsiveProcessCallback> callback) override;
  void OnRenderProcessResponsive(CefRefPtr<CefBrowser> browser) override;
  void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser,
                                 TerminationStatus status,
                                 int error_code,
                                 const CefString& error_string) override;

  /* CefResourceRequestHandler (TID_IO) */
  CefRefPtr<CefCookieAccessFilter> GetCookieAccessFilter(
      CefRefPtr<CefBrowser> browser,
      CefRefPtr<CefFrame> frame,
      CefRefPtr<CefRequest> request) override;
  ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser> browser,
                                   CefRefPtr<CefFrame> frame,
                                   CefRefPtr<CefRequest> request,
                                   CefRefPtr<CefCallback> callback) override;
  bool OnResourceResponse(CefRefPtr<CefBrowser> browser,
                          CefRefPtr<CefFrame> frame,
                          CefRefPtr<CefRequest> request,
                          CefRefPtr<CefResponse> response) override;
  CefRefPtr<CefResponseFilter> GetResourceResponseFilter(
      CefRefPtr<CefBrowser> browser,
      CefRefPtr<CefFrame> frame,
      CefRefPtr<CefRequest> request,
      CefRefPtr<CefResponse> response) override;
  void OnResourceLoadComplete(CefRefPtr<CefBrowser> browser,
                              CefRefPtr<CefFrame> frame,
                              CefRefPtr<CefRequest> request,
                              CefRefPtr<CefResponse> response,
                              URLRequestStatus status,
                              int64_t received_content_length) override;
  void OnProtocolExecution(CefRefPtr<CefBrowser> browser,
                           CefRefPtr<CefFrame> frame,
                           CefRefPtr<CefRequest> request,
                           bool& allow_os_execution) override;

  /* CefCookieAccessFilter (TID_IO) */
  bool CanSendCookie(CefRefPtr<CefBrowser> browser,
                     CefRefPtr<CefFrame> frame,
                     CefRefPtr<CefRequest> request,
                     const CefCookie& cookie) override;
  bool CanSaveCookie(CefRefPtr<CefBrowser> browser,
                     CefRefPtr<CefFrame> frame,
                     CefRefPtr<CefRequest> request,
                     CefRefPtr<CefResponse> response,
                     const CefCookie& cookie) override;

  /* CefPermissionHandler (TID_UI) */
  bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> browser,
                                      CefRefPtr<CefFrame> frame,
                                      const CefString& requesting_origin,
                                      uint32_t requested_permissions,
                                      CefRefPtr<CefMediaAccessCallback> callback) override;
  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser> browser,
                              uint64_t prompt_id,
                              const CefString& requesting_origin,
                              uint32_t requested_permissions,
                              CefRefPtr<CefPermissionPromptCallback> callback) override;
  void OnDismissPermissionPrompt(CefRefPtr<CefBrowser> browser,
                                 uint64_t prompt_id,
                                 cef_permission_request_result_t result) override;

  /* CefDownloadHandler */
  bool OnBeforeDownload(CefRefPtr<CefBrowser> browser,
                        CefRefPtr<CefDownloadItem> download_item,
                        const CefString& suggested_name,
                        CefRefPtr<CefBeforeDownloadCallback> callback) override;
  void OnDownloadUpdated(CefRefPtr<CefBrowser> browser,
                         CefRefPtr<CefDownloadItem> download_item,
                         CefRefPtr<CefDownloadItemCallback> callback) override;

  /* CefFindHandler */
  void OnFindResult(CefRefPtr<CefBrowser> browser,
                    int identifier,
                    int count,
                    const CefRect& selectionRect,
                    int activeMatchOrdinal,
                    bool finalUpdate) override;

  /* CefKeyboardHandler */
  bool OnPreKeyEvent(CefRefPtr<CefBrowser> browser,
                     const CefKeyEvent& event,
                     CefEventHandle os_event,
                     bool* is_keyboard_shortcut) override;
  bool OnKeyEvent(CefRefPtr<CefBrowser> browser,
                  const CefKeyEvent& event,
                  CefEventHandle os_event) override;

  /* CefContextMenuHandler */
  void OnBeforeContextMenu(CefRefPtr<CefBrowser> browser,
                           CefRefPtr<CefFrame> frame,
                           CefRefPtr<CefContextMenuParams> params,
                           CefRefPtr<CefMenuModel> model) override;
  bool RunContextMenu(CefRefPtr<CefBrowser> browser,
                      CefRefPtr<CefFrame> frame,
                      CefRefPtr<CefContextMenuParams> params,
                      CefRefPtr<CefMenuModel> model,
                      CefRefPtr<CefRunContextMenuCallback> callback) override;
  bool OnContextMenuCommand(CefRefPtr<CefBrowser> browser,
                            CefRefPtr<CefFrame> frame,
                            CefRefPtr<CefContextMenuParams> params,
                            int command_id,
                            EventFlags event_flags) override;
  void OnContextMenuDismissed(CefRefPtr<CefBrowser> browser,
                              CefRefPtr<CefFrame> frame) override;

  /* CefFocusHandler */
  bool OnSetFocus(CefRefPtr<CefBrowser> browser, FocusSource source) override;
  void OnGotFocus(CefRefPtr<CefBrowser> browser) override;

  /* CefJSDialogHandler */
  bool OnJSDialog(CefRefPtr<CefBrowser> browser,
                  const CefString& origin_url,
                  JSDialogType dialog_type,
                  const CefString& message_text,
                  const CefString& default_prompt_text,
                  CefRefPtr<CefJSDialogCallback> callback,
                  bool& suppress_message) override;
  bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser> browser,
                            const CefString& message_text,
                            bool is_reload,
                            CefRefPtr<CefJSDialogCallback> callback) override;
  void OnResetDialogState(CefRefPtr<CefBrowser> browser) override;

  /* CefPrintHandler (TID_UI) */
  void OnPrintStart(CefRefPtr<CefBrowser> browser) override;
  void OnPrintSettings(CefRefPtr<CefBrowser> browser,
                       CefRefPtr<CefPrintSettings> settings,
                       bool get_defaults) override;
  bool OnPrintDialog(CefRefPtr<CefBrowser> browser,
                     bool has_selection,
                     CefRefPtr<CefPrintDialogCallback> callback) override;
  bool OnPrintJob(CefRefPtr<CefBrowser> browser,
                  const CefString& document_name,
                  const CefString& pdf_file_path,
                  CefRefPtr<CefPrintJobCallback> callback) override;
  void OnPrintReset(CefRefPtr<CefBrowser> browser) override;
  CefSize GetPdfPaperSize(CefRefPtr<CefBrowser> browser,
                          int device_units_per_inch) override;

private:
  TabCallbacks* GetCallbacks();
  void PushNotifyPermissionSync(CefRefPtr<CefBrowser> browser, const std::string& url);

  uint64_t tab_id_;
  std::shared_ptr<CefAdblockEngine> adblock_;
  std::mutex cb_mu_;
  std::mutex url_mu_;
  std::mutex scripts_mu_;
  std::mutex media_mu_;
  PopupPolicyStore popup_policy_;
  TabCallbacks* callbacks_;
  std::atomic<bool> detached_{false};
  std::atomic<bool> https_only_{false};
  std::atomic<int> cookie_policy_{0};
  std::atomic<bool> native_tp_cookie_controls_{false};
  std::atomic<bool> devtools_enabled_{true};
  std::atomic<bool> page_has_manifest_{false};
  bool user_scripts_enabled_ = false;
  std::shared_ptr<const LoadedUserScripts> user_scripts_;
  std::string last_top_url_;
  std::string download_dir_;

  struct CapturedReqHeaders {
    int64_t ts_us = 0;
    std::string referer;
    std::string origin;
    std::string user_agent;
    std::map<std::string, std::string> headers;
  };
  std::map<uint64_t, CapturedReqHeaders> req_headers_;
  std::map<uint64_t, CefRefPtr<CefResponseFilter>> active_filters_;

  IMPLEMENT_REFCOUNTING(CefTabClient);
};

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_TAB_H
