#ifndef KAJO_WEB_CEF_WINDOW_H
#define KAJO_WEB_CEF_WINDOW_H

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "include/cef_browser.h"
#include "include/cef_client.h"
#include "include/cef_drag_handler.h"
#include "include/cef_keyboard_handler.h"
#include "include/cef_life_span_handler.h"
#include "include/cef_request_context.h"
#include "include/cef_urlrequest.h"
#include "include/views/cef_box_layout.h"
#include "include/views/cef_browser_view.h"
#include "include/views/cef_browser_view_delegate.h"
#include "include/views/cef_fill_layout.h"
#include "include/views/cef_overlay_controller.h"
#include "include/views/cef_panel.h"
#include "include/views/cef_panel_delegate.h"
#include "include/views/cef_window.h"
#include "include/views/cef_window_delegate.h"
#include "include/wrapper/cef_message_router.h"
#include "web/web_model.h"
#include "web/web_storage.h"
#include "web_cef/cef_adblock.h"
#include "web_cef/cef_callback_gate.h"
#include "web_cef/cef_chrome_ui.h"
#include "web_cef/cef_ipc.h"
#include "web_cef/cef_media_dl.h"
#include "web_cef/cef_mem_budget.h"
#include "web_cef/cef_overlay_reaper.h"
#include "web_cef/cef_prefs_helper.h"
#include "web_cef/cef_tab.h"
#include "web_cef/cef_webapps.h"

namespace kajo_web {

class BrowserHostCoordinator;

struct LaunchConfig {
  std::string exe_path;
  std::string profile_id = "default";
  bool explicit_profile = false;
  bool private_mode = false;
  bool hw_accel_enabled = true;
  bool auto_adblock_sync = true;
  bool widevine_available = false;
  std::string widevine_path;
  std::string user_agent;
  std::string data_dir;
  std::string cache_dir;
  std::string app_id;
  std::string app_url;
  std::vector<std::string> initial_urls;
};

/* Primary Alloy Views window hosting Aero+Metro chrome + multi-tab browsers. */
class KajoBrowserWindow : public CefWindowDelegate,
                          public CefMessageRouterBrowserSide::Handler,
                          public TabCallbacks {
public:
  KajoBrowserWindow(BrowserHostCoordinator* coordinator,
                    const LaunchConfig& cfg,
                    std::shared_ptr<CefAdblockEngine> adblock,
                    std::shared_ptr<ChromeStateStore> store,
                    CefRefPtr<CefRequestContext> request_context);
  ~KajoBrowserWindow() override;

  void ShowWindow();
  void FocusAndActivate();
  void HandleExternalOpen(const std::vector<std::string>& urls);
  void FocusTabById(uint64_t tab_id);
  void DispatchNotificationEvent(int browser_id,
                                 uint64_t tab_id,
                                 const std::string& js_notif_id,
                                 const std::string& event_type);
  void RefreshWebAppsState();

  /* Called by chrome view clients for draggable regions & key shortcuts */
  void OnChromeBrowserCreated(int role, CefRefPtr<CefBrowser> browser);
  void OnChromeDraggableRegions(const std::vector<CefDraggableRegion>& regions);
  bool OnChromeShortcut(const CefKeyEvent& event);
  bool OnChromePostKeyShortcut(const CefKeyEvent& event);
  bool OpenChromeContextMenu(int role,
                             int x,
                             int y,
                             const std::vector<ChromeContextMenuItem>& items,
                             CefRefPtr<CefRunContextMenuCallback> callback);
  void OnChromeContextMenuDismissed(int role);
  void OnChromeViewGotFocus(int role);
  CefSize GetPreferredChromeViewSize(CefRefPtr<CefView> view) const;
  int CurrentDockedRailWidth() const;
  int CurrentRailOverlayWidth() const;
  int CurrentTopbarHeight() const;
  void HandleFilterListDownloadComplete(const std::string& id,
                                        bool ok,
                                        int http_status,
                                        const std::string& body);
  void OnConfigStoreChanged();

  /* CefWindowDelegate */
  void OnWindowCreated(CefRefPtr<CefWindow> window) override;
  void OnWindowClosing(CefRefPtr<CefWindow> window) override;
  void OnWindowDestroyed(CefRefPtr<CefWindow> window) override;
  void OnWindowActivationChanged(CefRefPtr<CefWindow> window, bool active) override;
  void OnWindowBoundsChanged(CefRefPtr<CefWindow> window,
                             const CefRect& new_bounds) override;
  CefRect GetInitialBounds(CefRefPtr<CefWindow> window) override;
  bool IsFrameless(CefRefPtr<CefWindow> window) override { return true; }
  bool CanClose(CefRefPtr<CefWindow> window) override;
  bool OnAccelerator(CefRefPtr<CefWindow> window, int command_id) override;
  cef_runtime_style_t GetWindowRuntimeStyle() override { return CEF_RUNTIME_STYLE_ALLOY; }
  bool GetLinuxWindowProperties(CefRefPtr<CefWindow> window,
                                CefLinuxWindowProperties& properties) override;

  /* CefMessageRouterBrowserSide::Handler */
  bool OnQuery(CefRefPtr<CefBrowser> browser,
               CefRefPtr<CefFrame> frame,
               int64_t query_id,
               const CefString& request,
               bool persistent,
               CefRefPtr<Callback> callback) override;

  /* TabCallbacks */
  void OnTabBrowserCreated(uint64_t tab_id, CefRefPtr<CefBrowser> browser) override;
  void OnTabBrowserClosing(uint64_t tab_id) override;
  void OnTabAddressChanged(uint64_t tab_id, const std::string& url) override;
  void OnTabTitleChanged(uint64_t tab_id, const std::string& title) override;
  void OnTabFaviconChanged(uint64_t tab_id, const std::string& favicon_url) override;
  void OnTabLoadingChanged(uint64_t tab_id, bool loading, bool can_back, bool can_forward) override;
  void OnTabFullscreenChanged(uint64_t tab_id, bool fullscreen) override;
  void OnTabAudioStateChanged(uint64_t tab_id, bool audible) override;
  void OnTabOpenUrl(uint64_t from_tab_id, const std::string& url, bool foreground) override;
  bool OnTabBeforeBrowseAction(uint64_t tab_id,
                               const std::string& url,
                               const std::string& prev_url,
                               bool user_gesture) override;
  void OnTabRequestClose(uint64_t tab_id) override;
  void OnTabMediaCaptured(uint64_t tab_id, const TabMediaCapture& cap) override;
  void OnTabMainNavigation(uint64_t tab_id, const std::string& url) override;
  void OnTabFormDirtyChanged(uint64_t tab_id, bool dirty) override;
  void OnTabBlockedChanged(uint64_t tab_id) override;
  void OnTabFindResult(uint64_t tab_id, int count, int active_ordinal, bool final_update) override;
  bool OnTabShortcut(uint64_t tab_id, const CefKeyEvent& event) override;
  bool OnTabPostKeyShortcut(uint64_t tab_id, const CefKeyEvent& event) override;
  bool OnTabSetFocus(uint64_t tab_id, CefFocusHandler::FocusSource source) override;
  void OnTabGotFocus(uint64_t tab_id) override;
  std::string GetSuggestedDownloadPath(const std::string& suggested_name, bool* out_ask) override;
  void OnTabDownloadUpdated(uint64_t tab_id,
                            const ChromeDownloadView& dl,
                            CefRefPtr<CefDownloadItemCallback> callback) override;
  bool OnTabContextCommand(uint64_t tab_id, int command_id, const std::string& target_url) override;
  bool OnTabRunContextMenu(uint64_t tab_id,
                           int x,
                           int y,
                           const std::vector<ChromeContextMenuItem>& items,
                           CefRefPtr<CefRunContextMenuCallback> callback) override;
  void OnTabContextMenuDismissed(uint64_t tab_id) override;
  void OnTabCrashed(uint64_t tab_id,
                    int status,
                    int error_code,
                    const std::string& error_string) override;
  bool OnTabMediaPermissionRequest(uint64_t tab_id,
                                   const std::string& origin,
                                   uint32_t perms,
                                   CefRefPtr<CefMediaAccessCallback> callback) override;
  bool OnTabPermissionPrompt(uint64_t tab_id,
                             uint64_t prompt_id,
                             const std::string& origin,
                             uint32_t perms,
                             CefRefPtr<CefPermissionPromptCallback> callback) override;
  void OnTabPermissionDismiss(uint64_t tab_id, uint64_t prompt_id) override;
  void OnTabWebNotifyShow(uint64_t tab_id,
                            const std::string& origin,
                            const std::string& title,
                            const std::string& body,
                            const std::string& tag,
                            const std::string& js_notif_id) override;
  void OnTabWebNotifyClose(uint64_t tab_id,
                             const std::string& js_notif_id) override;
  void OnTabWebNotifyRequestPerm(uint64_t tab_id,
                                   const std::string& origin,
                                   int req_id) override;
  std::string QueryTabWebNotifyPermission(uint64_t tab_id,
                                          const std::string& origin) override;
  void OnTabWebAppProbeResult(uint64_t tab_id,
                              const std::string& page_url,
                              const std::string& manifest_url,
                              const std::string& icon_url,
                              const std::string& title,
                              const std::string& theme_color) override;
  bool OnTabJsDialog(uint64_t tab_id,
                     const std::string& origin_url,
                     CefJSDialogHandler::JSDialogType dialog_type,
                     const std::string& message_text,
                     const std::string& default_prompt_text,
                     CefRefPtr<CefJSDialogCallback> callback,
                     bool* suppress_message) override;
  bool OnTabBeforeUnloadDialog(uint64_t tab_id,
                               const std::string& message_text,
                               bool is_reload,
                               CefRefPtr<CefJSDialogCallback> callback) override;
  void OnTabResetJsDialogs(uint64_t tab_id) override;
  bool OnTabRenderUnresponsive(uint64_t tab_id,
                               CefRefPtr<CefUnresponsiveProcessCallback> callback) override;
  void OnTabRenderResponsive(uint64_t tab_id) override;
  bool OnTabAuthRequired(uint64_t tab_id,
                         bool is_proxy,
                         const std::string& origin_url,
                         const std::string& host,
                         int port,
                         const std::string& realm,
                         const std::string& scheme,
                         CefRefPtr<CefAuthCallback> callback) override;
  bool OnTabCertificateError(uint64_t tab_id,
                             int error_code,
                             const std::string& request_url,
                             CefRefPtr<CefCallback> callback) override;
  void OnTabExternalProtocol(uint64_t tab_id,
                             const std::string& scheme,
                             const std::string& url) override;
  void OnTabPrintPdfSaved(uint64_t tab_id, const std::string& pdf_path) override;

  CefRefPtr<CefMessageRouterBrowserSide> router() const { return router_; }

private:
  struct PendingPermissionReq {
    uint64_t req_id = 0;
    uint64_t tab_id = 0;
    uint64_t prompt_id = 0;
    std::string origin;
    std::string label;
    std::string perm_key;
    uint32_t media_perms = 0;
    CefRefPtr<CefMediaAccessCallback> media_cb;
    CefRefPtr<CefPermissionPromptCallback> prompt_cb;
    int notify_js_req_id = -1;
    std::string notify_origin;
  };

  struct PendingJsDialog {
    uint64_t req_id = 0;
    uint64_t tab_id = 0;
    std::string kind;
    std::string origin;
    std::string message;
    std::string default_prompt;
    bool is_reload = false;
    CefRefPtr<CefJSDialogCallback> cb;
  };

  struct PendingAuthReq {
    uint64_t req_id = 0;
    uint64_t tab_id = 0;
    bool is_proxy = false;
    std::string origin_url;
    std::string host;
    int port = 0;
    std::string realm;
    std::string scheme;
    CefRefPtr<CefAuthCallback> cb;
  };

  struct PendingCertError {
    uint64_t req_id = 0;
    uint64_t tab_id = 0;
    int error_code = 0;
    std::string error_label;
    std::string host;
    std::string url;
    CefRefPtr<CefCallback> cb;
  };

  struct PendingExtProtocol {
    uint64_t req_id = 0;
    uint64_t tab_id = 0;
    std::string scheme;
    std::string url;
  };

  struct TabEntry {
    uint64_t id = 0;
    CefRefPtr<CefTabClient> client;
    CefRefPtr<CefBrowserView> view;
    CefRefPtr<CefBrowser> browser;
    std::string favicon_url;
    std::string last_recorded_visit_uri;
    bool can_go_back = false;
    bool can_go_forward = false;
    int find_identifier = 0;
    TabColorSchemeOverride color_scheme_override = TabColorSchemeOverride::AUTO;
    std::vector<ChromeMediaView> media;
    bool ytdlp_probing = false;
    std::string ytdlp_probe_error;
    std::string last_media_path_key;
    std::string last_probe_url;
  };

  void InitBackend();
  void ReloadThemeAndConfig();
  void PersistRailMode(int mode);
  void PersistTopbarMode(int mode);
  void UpdateWindowBorderColor();
  void ApplyColorSchemeToContext();
  void ApplyTabColorScheme(uint64_t tab_id, bool force_clear_auto = false);
  void CycleActiveTabColorScheme();
  void ApplyWebRtcPolicyToContext();
  void ApplyCookiePolicyToContext();
  void ApplySpellcheckToContext();
  void ReloadUserScripts();
  void RebuildLayout();
  void ApplyRailSizing();
  void ApplyTopbarSizing();
  void UpdateOverlayBounds();
  bool EnsureInfobarView();
  bool EnsureAcView();
  bool EnsureOverlayView();
  bool EnsureCtxMenuView();
  void ScheduleOverlayReap(int role);
  void ReapOverlay(int role);
  uint64_t OpenNewTab(const std::string& url, bool foreground, const std::string& group = "");
  uint64_t OpenNewTabAfter(uint64_t parent_tab_id,
                           const std::string& url,
                           bool foreground,
                           const std::string& group = "");
  void ShowTopbarToast(const std::string& msg);
  void StartStreamDownload(const std::string& uri,
                           const std::string& title,
                           const std::string& referer,
                           const std::string& user_agent);
  void AppendMediaViewUnique(TabEntry* e, ChromeMediaView mv);
  void StartDownloadForMediaView(const ChromeMediaView& mv,
                                 const std::string& title,
                                 const std::string& fallback_referer);
  void StartYtDlpProbeForTab(uint64_t tab_id);
  void AttachTabView(uint64_t tab_id,
                     const std::string& target,
                     bool foreground,
                     bool from_activate = false);
  void ActivateTab(uint64_t tab_id);
  void CloseTab(uint64_t tab_id);
  void ReopenClosedTab();
  void DuplicateTab(uint64_t tab_id);
  void DestroyTabView(CefRefPtr<CefBrowserView> view,
                      CefRefPtr<CefBrowser> browser,
                      CefRefPtr<CefTabClient> client);
  bool HasGrantedNotificationsForTab(const KajoWebTabMeta* t);
  bool SuspendTab(uint64_t tab_id, bool manual = false, bool under_pressure = false);
  void SweepIdleTabs();
  void ScheduleIdleSuspendTimer();
  void ScheduleRssMonitorTimer(int64_t delay_ms);
  void EnsureRssMonitorState(bool force_immediate = false);
  void RunRssBudgetCheck(uint64_t gen);
  void HandleRssMeasurement(uint64_t gen, uint64_t rss_bytes);
  bool HasPressureEligibleBackgroundTab();
  std::optional<uint64_t> PickPressureEvictionVictim();
  void PeekRailTemporarily(int duration_ms);
  void FocusBrowserView(CefRefPtr<CefBrowserView> target_view,
                        CefRefPtr<CefBrowser> target_browser = nullptr);
  void FocusOmnibar();
  void OpenBookmarkPopover();
  void RespondActivePermission(uint64_t req_id, const std::string& decision);
  void ResolvePermissionReq(PendingPermissionReq& req, bool allow, bool persist);
  void CancelPermissionsForTab(uint64_t tab_id);
  bool HasInfobarContent() const;
  static bool IsModalOverlayMode(const std::string& mode);
  const PendingJsDialog* ActiveTabJsDialog() const;
  const PendingAuthReq* ActiveTabAuthReq() const;
  const PendingCertError* ActiveTabCertError() const;
  const PendingExtProtocol* ActiveTabExtProtocol() const;
  void SyncJsDialogOverlay();
  void RespondJsDialog(uint64_t req_id, bool accept, const std::string& input);
  void RespondAuthReq(uint64_t req_id, bool accept, const std::string& user, std::string pass);
  void RespondCertError(uint64_t req_id, bool proceed);
  void RespondExtProtocol(uint64_t req_id, bool allow);
  void CancelJsDialogsForTab(uint64_t tab_id, bool invoke_callbacks);
  void CancelTabModalsForTab(uint64_t tab_id, bool invoke_callbacks);
  void ClearUnresponsiveForTab(uint64_t tab_id);
  void RespondUnresponsiveTab(uint64_t tab_id, const std::string& action);
  void PrintActiveTab();
  void RecordPrintedPdfDownload(const std::string& pdf_path);
  void NavigateActive(const std::string& raw_input);
  void ReloadActiveTab(bool ignore_cache);
  void ToggleActiveBookmark();
  void ToggleOverlay(const std::string& mode);
  void CloseOverlay();
  bool OpenContextMenuCommon(CefRefPtr<CefView> source_view,
                             uint64_t tab_id,
                             int source_role,
                             int x,
                             int y,
                             const std::vector<ChromeContextMenuItem>& items,
                             CefRefPtr<CefRunContextMenuCallback> callback);
  void DismissContextMenu(bool restore_focus);
  void CompleteContextMenu(int command_id, cef_event_flags_t event_flags);
  void RestoreContextMenuFocus(uint64_t tab_id, int source_role);
  void UpdateContextMenuBounds(int menu_w, int menu_h);
  void HideAutocomplete();
  void BuildAutocomplete(const std::string& query);
  void BuildPalette(const std::string& query);
  void StartFilterListUpdates();
  void FinishFilterListReloadOnUi(size_t ok_count, size_t fail_count);
  void RefreshStorageCache();
  void InvalidateDownloadsSnapshot() { cached_downloads_snapshot_.reset(); }
  void PushStateToChrome();
  void PushStateImmediate(bool force_overlays = false);
  void ScheduleBlockedBadgePush();
  void PersistSession();
  CefBrowserSettings MakeContentBrowserSettings() const;
  std::string DefaultNewTabUrl() const;
  bool IsFullscreen() const { return user_fullscreen_ || html_fullscreen_; }
  double DefaultZoomLevel() const;
  bool IsKnownDownloadPath(const std::string& path) const;
  void RemoveDownload(uint32_t did, int64_t db_id, bool cancel_active);
  void ApplyDraggableRegions();
  void FinishFilterListWriteOnUi(const std::string& id, bool wrote_ok, int http_status);
  void OpenInstallAppOverlay();
  void StartWebAppInstall(std::string name,
                          std::string start_url,
                          std::string scope,
                          std::string theme_color,
                          std::string icon_url,
                          std::string existing_id,
                          bool launch_after);
  void DeliverNotifyPermResult(uint64_t tab_id,
                               int js_req_id,
                               const std::string& origin,
                               const std::string& perm);
  TabEntry* FindEntry(uint64_t tab_id);
  TabEntry* ActiveEntry();

  BrowserHostCoordinator* coord_;
  LaunchConfig cfg_;
  std::shared_ptr<CefAdblockEngine> adblock_;
  std::shared_ptr<ChromeStateStore> store_;
  CefRefPtr<CefRequestContext> request_context_;

  KajoWebModel* model_ = nullptr;
  KajoWebStorage* storage_ = nullptr;
  KajoWebProfileRegistry* profiles_ = nullptr;
  guint config_sub_id_ = 0;

  CefRefPtr<CefWindow> window_;
  CefRefPtr<CefPanel> body_panel_;
  CefRefPtr<CefPanel> rail_spacer_;
  CefRefPtr<CefPanel> content_panel_;
  CefRefPtr<CefPanel> infobar_host_;
  CefRefPtr<CefPanel> overlay_host_;
  CefRefPtr<CefPanel> ctxmenu_host_;
  CefRefPtr<CefPanel> ac_host_;
  CefRefPtr<CefBrowserView> topbar_view_;
  CefRefPtr<CefBrowserView> rail_view_;
  CefRefPtr<CefBrowserView> infobar_view_;
  CefRefPtr<CefBrowserView> overlay_view_;
  CefRefPtr<CefBrowserView> ctxmenu_view_;
  CefRefPtr<CefBrowserView> ac_view_;
  CefRefPtr<CefOverlayController> rail_ctrl_;
  CefRefPtr<CefOverlayController> infobar_ctrl_;
  CefRefPtr<CefOverlayController> overlay_ctrl_;
  CefRefPtr<CefOverlayController> ctxmenu_ctrl_;
  CefRefPtr<CefOverlayController> ac_ctrl_;
  CefRefPtr<CefBrowser> topbar_browser_;
  CefRefPtr<CefBrowser> rail_browser_;
  CefRefPtr<CefBrowser> infobar_browser_;
  CefRefPtr<CefBrowser> overlay_browser_;
  CefRefPtr<CefBrowser> ctxmenu_browser_;
  CefRefPtr<CefBrowser> ac_browser_;
  CefRefPtr<CefClient> infobar_client_;
  CefRefPtr<CefClient> overlay_client_;
  CefRefPtr<CefClient> ctxmenu_client_;
  CefRefPtr<CefClient> ac_client_;
  CefRefPtr<CefRunContextMenuCallback> ctxmenu_cb_;
  bool infobar_ready_ = false;
  bool overlay_ready_ = false;
  bool ac_ready_ = false;
  bool ctxmenu_ready_ = false;
  bool ctxmenu_open_ = false;
  uint64_t ctxmenu_seq_ = 0;
  std::string pending_ctxmenu_payload_;
  uint64_t pending_ctxmenu_seq_ = 0;
  int ctxmenu_anchor_x_ = 0;
  int ctxmenu_anchor_y_ = 0;
  int ctxmenu_w_ = 224;
  int ctxmenu_h_ = 120;
  IdleOverlayReaper overlay_reaper_;
  std::string last_topbar_json_;
  std::string last_rail_json_;
  std::string last_infobar_json_;
  std::string last_overlay_json_;
  std::string last_ac_json_;
  std::string last_downloads_json_;
  std::unordered_set<uint64_t> last_downloads_tab_ids_;
  uint64_t ctxmenu_tab_id_ = 0;
  int ctxmenu_source_role_ = 0;
  CefRefPtr<CefMessageRouterBrowserSide> router_;

  std::map<uint64_t, TabEntry> tabs_;
  std::map<uint32_t, uint64_t> active_download_tabs_;
  std::vector<ChromeDownloadView> downloads_;
  std::shared_ptr<const std::vector<ChromeDownloadView>> cached_downloads_snapshot_;
  std::map<uint32_t, CefRefPtr<CefDownloadItemCallback>> download_callbacks_;
  std::unordered_set<uint32_t> dismissed_downloads_;
  std::vector<CefDraggableRegion> cached_topbar_drag_regions_;
  std::vector<PendingPermissionReq> pending_permissions_;
  uint64_t next_perm_req_id_ = 1;
  std::vector<PendingJsDialog> pending_js_dialogs_;
  uint64_t next_js_dialog_req_id_ = 1;
  std::vector<PendingAuthReq> pending_auth_reqs_;
  uint64_t next_auth_req_id_ = 1;
  std::vector<PendingCertError> pending_cert_errors_;
  uint64_t next_cert_err_req_id_ = 1;
  std::unordered_set<std::string> allowed_cert_hosts_;
  std::vector<PendingExtProtocol> pending_ext_protos_;
  uint64_t next_ext_proto_req_id_ = 1;
  std::map<uint64_t, CefRefPtr<CefUnresponsiveProcessCallback>> unresponsive_tabs_;
  std::unordered_set<uint64_t> reload_after_terminate_tabs_;
  ChromeInstallAppDraft install_draft_;
  std::shared_ptr<const LoadedUserScripts> user_scripts_;
  using WindowCallbackGate = CallbackGate<KajoBrowserWindow>;

  std::vector<CefRefPtr<CefClient>> chrome_clients_;
  std::vector<CefRefPtr<CefURLRequest>> active_filter_reqs_;
  std::shared_ptr<WindowCallbackGate> callback_gate_;
  std::unique_ptr<MediaDownloadManager> media_dl_;
  bool ffmpeg_available_ = false;
  bool yt_dlp_available_ = false;
  bool force_ask_next_download_ = false;
  int64_t clipboard_auto_allow_until_us_ = 0;
  uint64_t child_chain_parent_id_ = 0;
  uint64_t child_chain_last_id_ = 0;
  CefRefPtr<CefBrowserViewDelegate> bv_delegate_;
  CefRefPtr<CefPanelDelegate> panel_delegate_;

  int rail_mode_ = 2;
  int rail_side_ = 0;
  int rail_width_px_ = 240;
  int rail_reveal_delay_ms_ = 80;
  int rail_hide_delay_ms_ = 220;
  int topbar_mode_ = 0;
  bool topbar_hover_open_ = false;
  bool topbar_focused_ = false;
  bool profile_border_accent_ = true;
  bool show_tab_domains_ = true;
  bool rail_hover_open_ = false;
  int rail_hold_count_ = 0;
  uint64_t group_prompt_tab_id_ = 0;
  bool user_fullscreen_ = false;
  bool html_fullscreen_ = false;
  bool kajo_theme_is_light_ = false;
  bool layout_built_ = false;
  bool ac_visible_ = false;
  bool last_infobar_visible_ = false;
  bool last_overlay_visible_ = false;
  bool last_ac_visible_ = false;
  int ac_selected_idx_ = -1;
  std::string overlay_mode_;
  std::string find_query_;
  int find_active_ = 0;
  int find_count_ = 0;
  bool find_match_case_ = false;
  std::string ac_query_;
  std::string palette_query_;
  std::string history_query_;
  std::vector<ChromeSuggestionView> ac_results_;
  std::vector<ChromeSuggestionView> palette_results_;
  std::shared_ptr<const std::vector<ChromeBookmarkView>> cached_bookmarks_ =
      EmptySharedVec<ChromeBookmarkView>();
  std::shared_ptr<const std::vector<std::string>> cached_bookmark_folders_ =
      EmptySharedVec<std::string>();
  std::unordered_map<std::string, size_t> cached_bookmark_uris_;
  std::shared_ptr<const std::vector<ChromeHistoryView>> cached_recent_history_ =
      EmptySharedVec<ChromeHistoryView>();
  std::shared_ptr<const std::vector<ChromeSavedPermissionView>> cached_saved_permissions_;
  uint64_t cached_permissions_version_ = 0;
  std::shared_ptr<const std::vector<ChromeWebAppView>> cached_webapps_;
  uint64_t cached_webapps_version_ = 0;
  std::vector<ChromeHistoryView> history_results_;

  bool filter_update_busy_ = false;
  size_t filter_updates_pending_ = 0;
  size_t filter_updates_ok_ = 0;
  size_t filter_updates_failed_ = 0;
  std::string filter_update_status_;

  std::string accent_color_ = "#0078d4";
  std::string profile_accent_ = "#0078d4";
  std::string profile_name_ = "DEFAULT";
  std::string profile_icon_ = "🌐";
  std::string ui_font_family_ = "Fira Code";
  int ui_font_size_px_ = 14;
  int heading_size_px_ = 13;
  int sub_size_px_ = 12;
  int badge_size_px_ = 11;
  int newtab_mode_ = 0;
  std::string newtab_custom_url_;
  int search_engine_ = 0;
  std::string search_custom_url_;
  int default_zoom_pct_ = 100;
  int default_font_size_px_ = 16;
  int mono_font_size_px_ = 13;
  int min_font_size_px_ = 9;
  int suspend_idle_min_ = 30;
  int memory_limit_mb_ = 0;
  int color_scheme_ = 0;
  int cookie_policy_ = 0;
  bool native_tp_cookie_controls_ = false;
  bool user_scripts_enabled_ = false;
  bool enable_webgl_ = true;
  bool enable_webrtc_ = true;
  bool window_active_ = true;
  bool https_only_ = false;
  std::string download_dir_;
  bool ask_download_location_ = false;
  bool downloads_auto_open_ = false;
  bool downloads_unseen_complete_ = false;
  std::string downloads_filter_;
  std::string downloads_search_query_;
  bool developer_extras_ = true;
  bool show_picker_on_startup_ = true;
  bool adblock_auto_sync_ = true;
  bool restore_session_ = true;
  std::string adblock_custom_rules_path_;

  uint64_t push_gen_ = 0;
  bool push_pending_ = false;
  uint64_t blocked_push_gen_ = 0;
  bool blocked_push_pending_ = false;
  uint64_t rail_hover_gen_ = 0;
  uint64_t topbar_hover_gen_ = 0;
  uint64_t suspend_timer_gen_ = 0;
  uint64_t rss_timer_gen_ = 0;
  bool rss_timer_armed_ = false;
  RssBudgetController rss_budget_;
  bool closing_ = false;

  IMPLEMENT_REFCOUNTING(KajoBrowserWindow);
};

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_WINDOW_H
