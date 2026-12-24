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

KajoBrowserWindow::KajoBrowserWindow(BrowserHostCoordinator* coordinator,
                                     const LaunchConfig& cfg,
                                     std::shared_ptr<CefAdblockEngine> adblock,
                                     std::shared_ptr<ChromeStateStore> store,
                                     CefRefPtr<CefRequestContext> request_context)
    : coord_(coordinator),
      cfg_(cfg),
      adblock_(std::move(adblock)),
      store_(std::move(store)),
      request_context_(std::move(request_context)) {
  CefMessageRouterConfig rc;
  router_ = CefMessageRouterBrowserSide::Create(rc);
  router_->AddHandler(this, true);
  InitBackend();
}

KajoBrowserWindow::~KajoBrowserWindow() {
  closing_ = true;
  overlay_reaper_.CancelAll();
  ++push_gen_;
  ++blocked_push_gen_;
  ++rail_hover_gen_;
  ++topbar_hover_gen_;
  ++suspend_timer_gen_;
  DismissContextMenu(false);
  for (auto& req : pending_permissions_) {
    ResolvePermissionReq(req, false, false);
  }
  pending_permissions_.clear();
  for (auto& dlg : pending_js_dialogs_) {
    if (dlg.cb) dlg.cb->Continue(dlg.kind == "beforeunload", "");
  }
  pending_js_dialogs_.clear();
  for (auto& req : pending_auth_reqs_) {
    if (req.cb) req.cb->Cancel();
  }
  pending_auth_reqs_.clear();
  for (auto& ce : pending_cert_errors_) {
    if (ce.cb) ce.cb->Cancel();
  }
  pending_cert_errors_.clear();
  pending_ext_protos_.clear();
  unresponsive_tabs_.clear();
  reload_after_terminate_tabs_.clear();
  if (callback_gate_) {
    callback_gate_->Detach();
  }
  if (media_dl_) {
    media_dl_->CancelAll();
    media_dl_.reset();
  }
  if (model_) web_model_free(model_);
  if (storage_) web_storage_free(storage_);
  if (profiles_) web_profile_registry_free(profiles_);
}

void KajoBrowserWindow::InitBackend() {
  model_ = web_model_new();
  storage_ = web_storage_new(cfg_.data_dir.c_str());
  ffmpeg_available_ = IsFfmpegAvailable();
  yt_dlp_available_ = IsYtDlpAvailable();
  callback_gate_ = std::make_shared<WindowCallbackGate>(this);
  std::shared_ptr<WindowCallbackGate> gate = callback_gate_;
  media_dl_ = std::make_unique<MediaDownloadManager>(
      [gate](const ChromeDownloadView& dl) {
        if (!gate || !gate->alive.load(std::memory_order_acquire)) return;
        CefPostTask(TID_UI, new UiTask([gate, dl]() {
          CEF_REQUIRE_UI_THREAD();
          if (KajoBrowserWindow* self = gate->GetIfAlive()) {
            if (!self->closing_) {
              self->OnTabDownloadUpdated(0, dl, nullptr);
            }
          }
        }));
      });

  profiles_ = web_profile_registry_new();
  g_autofree gchar* reg_path = g_build_filename(
      g_get_user_data_dir(), "kajo", "web", "profiles.toml", nullptr);
  web_profile_registry_load(profiles_, reg_path);

  if (KajoWebProfileInfo* p = web_profile_registry_find(profiles_, cfg_.profile_id.c_str())) {
    profile_name_ = p->name ? p->name : "DEFAULT";
    profile_icon_ = p->icon ? p->icon : "🌐";
    profile_accent_ = SanitizeHexColor(p->accent_color ? p->accent_color : "#0078d4", "#0078d4");
  }

  ReloadThemeAndConfig();
  ApplyColorSchemeToContext();
  ApplyWebRtcPolicyToContext();
  ApplyCookiePolicyToContext();
  ApplySpellcheckToContext();
  ReloadUserScripts();
  if (adblock_ && !adblock_custom_rules_path_.empty()) {
    adblock_->ReloadFromDisk(adblock_custom_rules_path_);
  }
  if (!cfg_.private_mode && storage_) {
    if (GPtrArray* saved_dls = web_storage_list_downloads(storage_, 100)) {
      for (guint i = 0; i < saved_dls->len; ++i) {
        const auto* r = static_cast<const KajoWebDownloadRecord*>(g_ptr_array_index(saved_dls, i));
        ChromeDownloadView dv;
        dv.id = 0;
        dv.db_id = r->id;
        dv.url = r->url ? r->url : "";
        dv.filename = r->filename ? r->filename : "";
        dv.full_path = r->full_path ? r->full_path : "";
        dv.received_bytes = r->received_bytes;
        dv.total_bytes = r->total_bytes;
        dv.updated_at_ms = r->updated_at_ms;
        const std::string st = r->state ? r->state : "complete";
        dv.complete = (st == "complete");
        dv.canceled = (st == "canceled");
        dv.percent = dv.complete
                         ? 100
                         : (dv.total_bytes > 0
                                ? static_cast<int>((dv.received_bytes * 100) / dv.total_bytes)
                                : 0);
        downloads_.push_back(std::move(dv));
      }
      g_ptr_array_unref(saved_dls);
      TrimRetainedDownloads(&downloads_);
      InvalidateDownloadsSnapshot();
    }
  }
  RefreshStorageCache();
}

void KajoBrowserWindow::OnConfigStoreChanged() {
  if (closing_) return;
  const std::string prev_custom_rules = adblock_custom_rules_path_;
  const bool prev_us_enabled = user_scripts_enabled_;
  const int prev_memory_limit_mb = memory_limit_mb_;
  ReloadThemeAndConfig();
  ApplyColorSchemeToContext();
  ApplyWebRtcPolicyToContext();
  ApplyCookiePolicyToContext();
  ApplySpellcheckToContext();
  UpdateWindowBorderColor();
  if (user_scripts_enabled_ != prev_us_enabled || (user_scripts_enabled_ && !user_scripts_)) {
    ReloadUserScripts();
  }
  if (adblock_ && adblock_custom_rules_path_ != prev_custom_rules) {
    std::shared_ptr<WindowCallbackGate> gate = callback_gate_;
    std::shared_ptr<CefAdblockEngine> eng = adblock_;
    std::string custom_path = adblock_custom_rules_path_;
    CefPostTask(TID_FILE_USER_VISIBLE, new UiTask([gate, eng, custom_path]() {
      eng->ReloadFromDisk(custom_path);
      if (!gate || !gate->alive.load(std::memory_order_acquire)) return;
      CefPostTask(TID_UI, new UiTask([gate]() {
        CEF_REQUIRE_UI_THREAD();
        if (KajoBrowserWindow* self = gate->GetIfAlive()) {
          if (!self->closing_) self->PushStateImmediate();
        }
      }));
    }));
  }
  for (auto& kv : tabs_) {
    if (kv.second.client) {
      kv.second.client->SetHttpsOnly(https_only_);
      kv.second.client->SetCookiePolicy(cookie_policy_);
      kv.second.client->SetNativeThirdPartyCookieControls(native_tp_cookie_controls_);
      kv.second.client->SetDevToolsEnabled(developer_extras_);
      kv.second.client->SetDownloadDir(download_dir_);
      kv.second.client->SetUserScripts(user_scripts_enabled_, user_scripts_);
    }
  }
  ScheduleIdleSuspendTimer();
  if (memory_limit_mb_ < prev_memory_limit_mb) {
    EnsureRssMonitorState(/*force_immediate=*/true);
  }
  RebuildLayout();
  PushStateImmediate(/*force_overlays=*/true);
}

void KajoBrowserWindow::RefreshStorageCache() {
  std::vector<ChromeBookmarkView> bookmarks;
  std::vector<ChromeHistoryView> recent_history;
  if (storage_) {
    if (GPtrArray* bms = web_storage_list_bookmarks(storage_, FALSE)) {
      bookmarks.reserve(bms->len);
      for (guint i = 0; i < bms->len; ++i) {
        const auto* b = static_cast<const KajoWebBookmark*>(g_ptr_array_index(bms, i));
        bookmarks.push_back({b->uuid ? b->uuid : "", b->title ? b->title : "",
                             b->uri ? b->uri : "", b->folder ? b->folder : ""});
      }
      g_ptr_array_unref(bms);
    }
    if (GPtrArray* hist = web_storage_search_history(storage_, "", 25)) {
      recent_history.reserve(hist->len);
      for (guint i = 0; i < hist->len; ++i) {
        const auto* h = static_cast<const KajoWebHistoryEntry*>(g_ptr_array_index(hist, i));
        recent_history.push_back({h->title ? h->title : "", h->uri ? h->uri : "",
                                  h->visit_count, h->last_visit_ms});
      }
      g_ptr_array_unref(hist);
    }
  }
  BookmarkCacheIndex idx = BuildBookmarkCacheIndex(std::move(bookmarks));
  cached_bookmarks_ = std::move(idx.bookmarks);
  cached_bookmark_folders_ = std::move(idx.folders);
  cached_bookmark_uris_ = std::move(idx.uri_to_index);
  cached_recent_history_ =
      std::make_shared<const std::vector<ChromeHistoryView>>(std::move(recent_history));
}

CefBrowserSettings KajoBrowserWindow::MakeContentBrowserSettings() const {
  CefBrowserSettings bs;
  bs.background_color = ContentBrowserDefaultBackgroundColor();
  bs.default_font_size = default_font_size_px_;
  bs.default_fixed_font_size = mono_font_size_px_;
  bs.minimum_font_size = min_font_size_px_;
  bs.webgl = enable_webgl_ ? STATE_ENABLED : STATE_DISABLED;
  return bs;
}

void KajoBrowserWindow::ReloadThemeAndConfig() {
  KajoConfigStore* cs = kajo_config_store_get_default();
  if (!cs) return;

  if (const KajoThemeCfg* t = kajo_config_store_acquire_theme(cs)) {
    accent_color_ = SanitizeHexColor(t->accent_color ? t->accent_color : "#0078d4", "#0078d4");
    ui_font_family_ = t->ui_font_family ? t->ui_font_family : "Fira Code";
    ui_font_size_px_ = CLAMP(t->ui_font_size_px, 11, 20);
    heading_size_px_ = CLAMP(t->font_heading_size_px, 10, 18);
    sub_size_px_ = CLAMP(t->font_subtitle_size_px, 10, 18);
    badge_size_px_ = CLAMP(t->font_badge_size_px, 9, 16);
    kajo_theme_is_light_ = IsLightSurfaceHex(t->surface_base ? t->surface_base : "#141414");
    kajo_theme_cfg_unref(t);
  }

  if (const KajoWebCfg* w = kajo_config_store_acquire_web(cs)) {
    rail_mode_ = w->rail_mode;
    rail_side_ = w->rail_side;
    rail_width_px_ = CLAMP(w->rail_width_px, 180, 360);
    rail_reveal_delay_ms_ = CLAMP(w->rail_reveal_delay_ms, 0, 300);
    rail_hide_delay_ms_ = CLAMP(w->rail_hide_delay_ms, 50, 1000);
    topbar_mode_ = w->top_bar_mode;
    profile_border_accent_ = (w->profile_border_accent != FALSE);
    show_tab_domains_ = w->show_tab_domains;
    newtab_mode_ = w->new_tab_page;
    newtab_custom_url_ = w->new_tab_custom_url ? w->new_tab_custom_url : "";
    restore_session_ = w->restore_session;
    search_engine_ = w->search_engine;
    search_custom_url_ = w->search_custom_url ? w->search_custom_url : "";
    default_zoom_pct_ = CLAMP(w->default_zoom_pct, 50, 200);
    default_font_size_px_ = CLAMP(w->default_font_size_px, 10, 32);
    mono_font_size_px_ = CLAMP(w->mono_font_size_px, 10, 28);
    min_font_size_px_ = CLAMP(w->min_font_size_px, 0, 24);
    suspend_idle_min_ = (w->suspend_idle_min <= 0) ? 0 : CLAMP(w->suspend_idle_min, 5, 240);
    memory_limit_mb_ = (w->memory_limit_mb <= 0) ? 0 : CLAMP(w->memory_limit_mb, 512, 16384);
    color_scheme_ = w->color_scheme;
    cookie_policy_ = w->cookie_policy;
    user_scripts_enabled_ = (w->user_scripts_enabled != FALSE);
    enable_webgl_ = (w->enable_webgl != FALSE);
    enable_webrtc_ = (w->enable_webrtc != FALSE);
    https_only_ = (w->https_only != FALSE);
    ask_download_location_ = (w->ask_download_location != FALSE);
    downloads_auto_open_ = (w->downloads_auto_open != FALSE);
    developer_extras_ = (w->developer_extras != FALSE);
    show_picker_on_startup_ = (w->show_picker_on_startup != FALSE);
    adblock_auto_sync_ = (w->adblock_auto_sync != FALSE);
    const std::string custom_dl = w->download_dir ? ExpandTildePath(w->download_dir) : "";
    if (!custom_dl.empty()) {
      download_dir_ = custom_dl;
    } else if (const gchar* dl = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD)) {
      download_dir_ = dl;
    } else {
      download_dir_ = g_get_home_dir();
    }
    if (adblock_) {
      adblock_->SetEnabled(w->adblock_enabled);
      adblock_custom_rules_path_ =
          w->adblock_custom_rules_path ? ExpandTildePath(w->adblock_custom_rules_path) : "";
    }
    kajo_web_cfg_unref(w);
  }
}

void KajoBrowserWindow::PersistRailMode(int mode) {
  if (auto* cs = kajo_config_store_get_default()) {
    kajo_config_store_update_web(
        cs,
        [](KajoWebCfg* draft, gpointer ud) {
          draft->rail_mode = static_cast<KajoWebRailMode>(GPOINTER_TO_INT(ud));
        },
        GINT_TO_POINTER(mode),
        nullptr);
  }
}

void KajoBrowserWindow::PersistTopbarMode(int mode) {
  if (auto* cs = kajo_config_store_get_default()) {
    kajo_config_store_update_web(
        cs,
        [](KajoWebCfg* draft, gpointer ud) {
          draft->top_bar_mode = static_cast<KajoWebTopBarMode>(GPOINTER_TO_INT(ud));
        },
        GINT_TO_POINTER(mode),
        nullptr);
  }
}

void KajoBrowserWindow::UpdateWindowBorderColor() {
  if (!window_) return;
  if (IsFullscreen()) {
    window_->SetBackgroundColor(CefColorSetARGB(255, 0, 0, 0));
    return;
  }
  if (profile_border_accent_) {
    const std::string& hex = cfg_.private_mode ? std::string("#b4009e")
                                               : (!profile_accent_.empty() ? profile_accent_ : accent_color_);
    window_->SetBackgroundColor(ParseHexColorArgb(hex, CefColorSetARGB(255, 0x00, 0x78, 0xd4)));
  } else {
    window_->SetBackgroundColor(CefColorSetARGB(255, 0x2b, 0x2b, 0x2b));
  }
}

void KajoBrowserWindow::ApplyColorSchemeToContext() {
  if (!request_context_) return;
  const cef_color_variant_t variant =
      ResolveWebColorSchemeVariant(color_scheme_, kajo_theme_is_light_);
  const cef_color_t tint = ParseHexColorArgb(
      cfg_.private_mode ? "#b4009e" : profile_accent_,
      CefColorSetARGB(255, 0x00, 0x78, 0xd4));
  request_context_->SetChromeColorScheme(variant, tint);
}

void KajoBrowserWindow::ApplyTabColorScheme(uint64_t tab_id, bool force_clear_auto) {
  TabEntry* e = FindEntry(tab_id);
  if (!e) return;
  if (e->color_scheme_override == TabColorSchemeOverride::AUTO && !force_clear_auto) {
    return;
  }
  CefRefPtr<CefBrowser> browser =
      e->browser ? e->browser : (e->view ? e->view->GetBrowser() : nullptr);
  if (!browser || !browser->GetHost()) return;

  CefRefPtr<CefDictionaryValue> feat = CefDictionaryValue::Create();
  feat->SetString("name", "prefers-color-scheme");
  feat->SetString("value", TabColorSchemeEmulatedMediaValue(e->color_scheme_override));
  CefRefPtr<CefListValue> features = CefListValue::Create();
  features->SetDictionary(0, feat);
  CefRefPtr<CefDictionaryValue> params = CefDictionaryValue::Create();
  params->SetList("features", features);
  browser->GetHost()->ExecuteDevToolsMethod(0, "Emulation.setEmulatedMedia", params);
}

void KajoBrowserWindow::CycleActiveTabColorScheme() {
  TabEntry* e = ActiveEntry();
  if (!e) return;
  if (model_) {
    KajoWebTabMeta* t = web_model_find_tab(model_, e->id);
    const std::string uri = (t && t->uri) ? t->uri : "";
    if (uri.rfind("http://", 0) != 0 &&
        uri.rfind("https://", 0) != 0 &&
        uri.rfind("file://", 0) != 0) {
      return;
    }
  }
  const bool default_is_dark =
      (ResolveWebColorSchemeVariant(color_scheme_, kajo_theme_is_light_) == CEF_COLOR_VARIANT_DARK);
  e->color_scheme_override =
      NextTabColorSchemeOverride(e->color_scheme_override, default_is_dark);
  ApplyTabColorScheme(e->id, /*force_clear_auto=*/true);
  ShowTopbarToast(std::string("TAB THEME: ") +
                  TabColorSchemeOverrideLabel(e->color_scheme_override));
  PushStateImmediate();
}

void KajoBrowserWindow::ApplyWebRtcPolicyToContext() {
  if (!request_context_) return;
  const char* policy = enable_webrtc_ ? "default" : "disable_non_proxied_udp";
  if (request_context_->CanSetPreference("webrtc.ip_handling_policy")) {
    CefRefPtr<CefValue> val = CefValue::Create();
    val->SetString(policy);
    CefString err;
    if (!request_context_->SetPreference("webrtc.ip_handling_policy", val, err)) {
      g_warning("kajo-web: failed to set webrtc.ip_handling_policy: %s",
                err.ToString().c_str());
    }
  }
}

void KajoBrowserWindow::ApplyCookiePolicyToContext() {
  native_tp_cookie_controls_ = false;
  if (!request_context_) return;
  /* Chromium content_settings::CookieControlsMode:
   *   0 = kOff (allow all), 1 = kBlockThirdParty (uses real PSL, CHIPS,
   *   Storage Access API, and Related Website Sets). */
  const int mode = (cookie_policy_ == KAJO_WEB_COOKIES_ALWAYS) ? 0 : 1;
  if (request_context_->CanSetPreference("profile.cookie_controls_mode")) {
    CefRefPtr<CefValue> val = CefValue::Create();
    val->SetInt(mode);
    CefString err;
    if (request_context_->SetPreference("profile.cookie_controls_mode", val, err)) {
      native_tp_cookie_controls_ = true;
      g_debug("kajo-web: native profile.cookie_controls_mode=%d active", mode);
    } else {
      g_warning("kajo-web: failed to set profile.cookie_controls_mode: %s",
                err.ToString().c_str());
    }
  }
}

void KajoBrowserWindow::ApplySpellcheckToContext() {
  if (!request_context_) return;
  if (request_context_->CanSetPreference("browser.enable_spellchecking")) {
    CefRefPtr<CefValue> val = CefValue::Create();
    val->SetBool(true);
    CefString err;
    if (!request_context_->SetPreference("browser.enable_spellchecking", val, err)) {
      g_debug("kajo-web: failed to set browser.enable_spellchecking: %s",
              err.ToString().c_str());
    }
  }
}

void KajoBrowserWindow::ReloadUserScripts() {
  if (!user_scripts_enabled_) {
    user_scripts_.reset();
    return;
  }
  const gchar* cfg_dir = nullptr;
  if (auto* cs = kajo_config_store_get_default()) {
    cfg_dir = kajo_config_store_get_config_dir(cs);
  }
  g_autofree gchar* fallback_dir = g_build_filename(g_get_user_config_dir(), "kajo", nullptr);
  const gchar* base = cfg_dir ? cfg_dir : fallback_dir;
  g_autofree gchar* scripts_dir = g_build_filename(base, "web", "scripts", nullptr);
  LoadedUserScripts loaded = LoadUserScriptsFromDir(scripts_dir ? scripts_dir : "");
  user_scripts_ = std::make_shared<LoadedUserScripts>(std::move(loaded));
}

std::string KajoBrowserWindow::DefaultNewTabUrl() const {
  if (newtab_mode_ == KAJO_WEB_NEWTAB_BLANK) return "about:blank";
  if (newtab_mode_ == KAJO_WEB_NEWTAB_CUSTOM && !newtab_custom_url_.empty()) {
    return newtab_custom_url_;
  }
  return "kajo://newtab";
}

void KajoBrowserWindow::ShowWindow() {
  CEF_REQUIRE_UI_THREAD();
  if (config_sub_id_ == 0) {
    if (KajoConfigStore* cs = kajo_config_store_get_default()) {
      auto* gate_holder = new std::shared_ptr<WindowCallbackGate>(callback_gate_);
      config_sub_id_ = kajo_config_store_subscribe(
          cs,
          static_cast<KajoConfigDomain>(KAJO_CONFIG_DOMAIN_WEB | KAJO_CONFIG_DOMAIN_THEME),
          [](KajoConfigStore*, KajoConfigDomain, gpointer ud) {
            auto* gp = static_cast<std::shared_ptr<WindowCallbackGate>*>(ud);
            if (!gp || !(*gp) || !(*gp)->alive.load(std::memory_order_acquire)) return;
            std::shared_ptr<WindowCallbackGate> gate = *gp;
            CefPostTask(TID_UI, new UiTask([gate]() {
              CEF_REQUIRE_UI_THREAD();
              if (KajoBrowserWindow* w = gate->GetIfAlive()) {
                w->OnConfigStoreChanged();
              }
            }));
          },
          gate_holder,
          [](gpointer ud) {
            delete static_cast<std::shared_ptr<WindowCallbackGate>*>(ud);
          });
    }
  }
  PushStateImmediate();
  window_ = CefWindow::CreateTopLevelWindow(this);
  if (!window_ && config_sub_id_) {
    if (auto* cs = kajo_config_store_get_default()) {
      kajo_config_store_unsubscribe(cs, config_sub_id_);
    }
    config_sub_id_ = 0;
  }
}

void KajoBrowserWindow::OnWindowCreated(CefRefPtr<CefWindow> window) {
  window_ = window;
  window_->SetTitle(cfg_.private_mode ? "Kajo Web (Private)" : "Kajo Web");
  UpdateWindowBorderColor();

  bv_delegate_ = new KajoBrowserViewDelegate(this);
  panel_delegate_ = new KajoPanelDelegate(this);
  CefBrowserSettings bs;
  bs.background_color = CefColorSetARGB(255, 0x14, 0x14, 0x14);
  CefBrowserSettings trans_bs;
  trans_bs.background_color = CefColorSetARGB(0, 0, 0, 0);

  CefRefPtr<CefClient> top_c(new ChromeViewClient(this, ROLE_TOPBAR));
  CefRefPtr<CefClient> rail_c(new ChromeViewClient(this, ROLE_RAIL));
  chrome_clients_ = {top_c, rail_c};

  topbar_view_ = CefBrowserView::CreateBrowserView(
      top_c, "kajo-chrome://ui/topbar.html", bs, nullptr, request_context_, bv_delegate_);
  rail_view_ = CefBrowserView::CreateBrowserView(
      rail_c, "kajo-chrome://ui/rail.html", trans_bs, nullptr, request_context_, bv_delegate_);

  auto make_overlay_host = [this]() -> CefRefPtr<CefPanel> {
    CefRefPtr<CefPanel> host = CefPanel::CreatePanel(panel_delegate_);
    if (host) {
      host->SetToFillLayout();
      host->SetBackgroundColor(CefColorSetARGB(255, 0x14, 0x14, 0x14));
    }
    return host;
  };
  infobar_host_ = make_overlay_host();
  ac_host_ = make_overlay_host();
  overlay_host_ = make_overlay_host();
  ctxmenu_host_ = make_overlay_host();

  body_panel_ = CefPanel::CreatePanel(nullptr);
  rail_spacer_ = CefPanel::CreatePanel(panel_delegate_);
  rail_spacer_->SetBackgroundColor(CefColorSetARGB(255, 0x14, 0x14, 0x14));
  content_panel_ = CefPanel::CreatePanel(nullptr);
  content_panel_->SetToFillLayout();
  content_panel_->SetBackgroundColor(CefColorSetARGB(255, 0x14, 0x14, 0x14));

  RebuildLayout();
  rail_ctrl_ = window_->AddOverlayView(rail_view_, CEF_DOCKING_MODE_CUSTOM, false);
  infobar_ctrl_ = window_->AddOverlayView(infobar_host_, CEF_DOCKING_MODE_CUSTOM, false);
  if (infobar_ctrl_) infobar_ctrl_->SetVisible(false);
  ac_ctrl_ = window_->AddOverlayView(ac_host_, CEF_DOCKING_MODE_CUSTOM, false);
  if (ac_ctrl_) ac_ctrl_->SetVisible(false);
  overlay_ctrl_ = window_->AddOverlayView(overlay_host_, CEF_DOCKING_MODE_CUSTOM, true);
  if (overlay_ctrl_) overlay_ctrl_->SetVisible(false);
  ctxmenu_ctrl_ = window_->AddOverlayView(ctxmenu_host_, CEF_DOCKING_MODE_CUSTOM, true);
  if (ctxmenu_ctrl_) ctxmenu_ctrl_->SetVisible(false);

  /* Register ONLY browser-reserved shortcuts as top-level window accelerators.
   * Web-app-overridable shortcuts (Ctrl+B, Ctrl+K, Ctrl+U, Ctrl+F, Ctrl+D,
   * Ctrl+R, Ctrl+M, Ctrl+J, Ctrl+Shift+V, Ctrl+P, zoom, Alt+Left/Right, F5)
   * are dispatched in OnKeyEvent after the page has had a chance to handle them. */
  window_->SetAccelerator(ACCEL_NEW_TAB, 'T', false, true, false, false);
  window_->SetAccelerator(ACCEL_REOPEN_TAB, 'T', true, true, false, false);
  window_->SetAccelerator(ACCEL_CLOSE_TAB, 'W', false, true, false, false);
  window_->SetAccelerator(ACCEL_QUIT, 'Q', false, true, false, false);
  window_->SetAccelerator(ACCEL_FOCUS_OMNIBAR, 'L', false, true, false, false);
  window_->SetAccelerator(ACCEL_FOCUS_OMNIBAR, 'D', false, false, true, false);
  window_->SetAccelerator(ACCEL_TOGGLE_TOPBAR, 'U', true, true, false, false);
  window_->SetAccelerator(ACCEL_PRIVATE_WINDOW, 'N', true, true, false, false);
  window_->SetAccelerator(ACCEL_SETTINGS, 0xBC /*VK_OEM_COMMA*/, false, true, false, false);
  window_->SetAccelerator(ACCEL_PALETTE, 0x70 /*F1*/, false, false, false, false);
  window_->SetAccelerator(ACCEL_FULLSCREEN, 0x7A /*F11*/, false, false, false, false);
  window_->SetAccelerator(ACCEL_DEVTOOLS, 0x7B /*F12*/, false, false, false, false);

  window_->Show();
  UpdateOverlayBounds();

  /* Open CLI URLs (lazy-loading background URLs as suspended), saved session, or default New Tab */
  if (!cfg_.initial_urls.empty()) {
    std::vector<std::string> targets;
    targets.reserve(cfg_.initial_urls.size());
    for (const std::string& raw : cfg_.initial_urls) {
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
    if (targets.empty()) {
      OpenNewTab(DefaultNewTabUrl(), true);
    } else {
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
      PushStateToChrome();
    }
  } else if (!cfg_.private_mode && restore_session_ && storage_) {
    KajoWebModel* saved = web_model_new();
    if (web_storage_load_session(storage_, saved) && saved->tabs->len > 0) {
      const gint64 now = g_get_monotonic_time();
      uint64_t target_saved_id = saved->active_id;
      if (target_saved_id == 0) {
        target_saved_id = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(saved->tabs, 0))->id;
      }
      uint64_t target_active = 0;
      for (guint i = 0; i < saved->tabs->len; ++i) {
        const auto* st = static_cast<const KajoWebTabMeta*>(g_ptr_array_index(saved->tabs, i));
        const bool is_active = (st->id == target_saved_id);
        const std::string uri = st->uri ? st->uri : DefaultNewTabUrl();
        const std::string title = (st->title && st->title[0]) ? st->title : uri;
        KajoWebTabMeta* tm = web_model_add_tab_ex(
            model_, uri.c_str(), title.c_str(),
            st->group, st->pinned, is_active, now);
        if (tm) {
          if (st->favicon_url && st->favicon_url[0] != '\0') {
            web_model_set_tab_favicon(model_, tm->id, st->favicon_url);
          }
          if (is_active) {
            AttachTabView(tm->id, uri, true);
            target_active = tm->id;
          } else {
            tm->suspended = TRUE;
          }
        }
      }
      if (!target_active && model_->tabs->len > 0) {
        auto* first = static_cast<KajoWebTabMeta*>(g_ptr_array_index(model_->tabs, 0));
        first->suspended = FALSE;
        AttachTabView(first->id, first->uri ? first->uri : DefaultNewTabUrl(), true);
        target_active = first->id;
      }
      if (target_active) ActivateTab(target_active);
      PushStateToChrome();
    } else {
      OpenNewTab(DefaultNewTabUrl(), true);
    }
    web_model_free(saved);
  } else {
    OpenNewTab(DefaultNewTabUrl(), true);
  }
  ScheduleIdleSuspendTimer();

  if (cfg_.auto_adblock_sync && adblock_auto_sync_ && adblock_ && adblock_->IsEnabled() &&
      adblock_->HasMissingOrStaleLists(24)) {
    CefRefPtr<KajoBrowserWindow> self(this);
    CefPostDelayedTask(TID_UI, new UiTask([self]() {
      if (!self->closing_) self->StartFilterListUpdates();
    }), 400);
  }

  if (show_picker_on_startup_ && !cfg_.private_mode && !cfg_.explicit_profile &&
      cfg_.initial_urls.empty() && profiles_ && profiles_->profiles &&
      profiles_->profiles->len > 1) {
    CefRefPtr<KajoBrowserWindow> self(this);
    CefPostDelayedTask(TID_UI, new UiTask([self]() {
      if (!self->closing_) self->ToggleOverlay("profiles");
    }), 120);
  }
}

int KajoBrowserWindow::CurrentDockedRailWidth() const {
  if (IsFullscreen()) return 0;
  if (rail_mode_ == KAJO_WEB_RAIL_PINNED) return rail_width_px_;
  if (rail_mode_ == KAJO_WEB_RAIL_COMPACT) {
    return ComputeChromeUiMetrics(ui_font_size_px_).compact_rail_width_px;
  }
  return 0;
}

int KajoBrowserWindow::CurrentRailOverlayWidth() const {
  if (IsFullscreen()) return 0;
  if (rail_mode_ == KAJO_WEB_RAIL_PINNED) return rail_width_px_;
  if (rail_mode_ == KAJO_WEB_RAIL_COMPACT) {
    return rail_hover_open_ ? rail_width_px_ : ComputeChromeUiMetrics(ui_font_size_px_).compact_rail_width_px;
  }
  return rail_hover_open_ ? rail_width_px_ : 8;
}

int KajoBrowserWindow::CurrentTopbarHeight() const {
  if (IsFullscreen()) return 0;
  if (topbar_mode_ == KAJO_WEB_TOPBAR_ALWAYS ||
      topbar_hover_open_ || topbar_focused_ || ac_visible_ || !overlay_mode_.empty()) {
    return ComputeChromeUiMetrics(ui_font_size_px_).topbar_height_px;
  }
  return 6;
}

CefSize KajoBrowserWindow::GetPreferredChromeViewSize(CefRefPtr<CefView> view) const {
  if (!view) return CefSize();
  if (topbar_view_ && view->IsSame(topbar_view_)) {
    const int h = CurrentTopbarHeight();
    return h > 0 ? CefSize(100, h) : CefSize(1, 1);
  }
  if (rail_spacer_ && view->IsSame(rail_spacer_)) {
    const int w = CurrentDockedRailWidth();
    return w > 0 ? CefSize(w, 100) : CefSize(1, 1);
  }
  if (rail_view_ && view->IsSame(rail_view_)) {
    const int w = CurrentRailOverlayWidth();
    return w > 0 ? CefSize(w, 100) : CefSize(1, 1);
  }
  if ((infobar_view_ && view->IsSame(infobar_view_)) ||
      (infobar_host_ && view->IsSame(infobar_host_))) {
    return CefSize(100, ComputeChromeUiMetrics(ui_font_size_px_).infobar_height_px);
  }
  if ((overlay_view_ && view->IsSame(overlay_view_)) ||
      (overlay_host_ && view->IsSame(overlay_host_))) {
    return CefSize(100, 100);
  }
  if ((ctxmenu_view_ && view->IsSame(ctxmenu_view_)) ||
      (ctxmenu_host_ && view->IsSame(ctxmenu_host_))) {
    return CefSize(100, 100);
  }
  return CefSize(100, 100);
}

void KajoBrowserWindow::RebuildLayout() {
  if (!window_ || !topbar_view_ || !body_panel_ || !rail_spacer_ || !content_panel_) return;

  if (!layout_built_) {
    CefBoxLayoutSettings vset;
    vset.horizontal = 0;
    vset.main_axis_alignment = CEF_AXIS_ALIGNMENT_START;
    vset.cross_axis_alignment = CEF_AXIS_ALIGNMENT_STRETCH;
    vset.inside_border_insets = {1, 1, 1, 1};
    CefRefPtr<CefBoxLayout> vlayout = window_->SetToBoxLayout(vset);
    window_->AddChildView(topbar_view_);
    vlayout->SetFlexForView(topbar_view_, 0);
    window_->AddChildView(body_panel_);
    vlayout->SetFlexForView(body_panel_, 1);

    CefBoxLayoutSettings hset;
    hset.horizontal = 1;
    hset.main_axis_alignment = CEF_AXIS_ALIGNMENT_START;
    hset.cross_axis_alignment = CEF_AXIS_ALIGNMENT_STRETCH;
    CefRefPtr<CefBoxLayout> hlayout = body_panel_->SetToBoxLayout(hset);
    if (rail_side_ == KAJO_WEB_SIDE_RIGHT) {
      body_panel_->AddChildView(content_panel_);
      body_panel_->AddChildView(rail_spacer_);
    } else {
      body_panel_->AddChildView(rail_spacer_);
      body_panel_->AddChildView(content_panel_);
    }
    hlayout->SetFlexForView(rail_spacer_, 0);
    hlayout->SetFlexForView(content_panel_, 1);
    layout_built_ = true;
  }

  UpdateWindowBorderColor();
  if (rail_side_ == KAJO_WEB_SIDE_RIGHT) {
    body_panel_->ReorderChildView(content_panel_, 0);
    body_panel_->ReorderChildView(rail_spacer_, 1);
  } else {
    body_panel_->ReorderChildView(rail_spacer_, 0);
    body_panel_->ReorderChildView(content_panel_, 1);
  }

  ApplyTopbarSizing();
  ApplyRailSizing();
  window_->Layout();
}

void KajoBrowserWindow::ApplyTopbarSizing() {
  if (!topbar_view_ || !window_) return;
  topbar_view_->SetVisible(!IsFullscreen());
  topbar_view_->InvalidateLayout();
  window_->Layout();
  ApplyDraggableRegions();
  UpdateOverlayBounds();
}

void KajoBrowserWindow::ApplyRailSizing() {
  if (!rail_spacer_ || !window_) return;
  const int w = CurrentDockedRailWidth();
  rail_spacer_->SetVisible(!IsFullscreen() && w > 0);
  rail_spacer_->InvalidateLayout();
  body_panel_->Layout();
  window_->Layout();
  UpdateOverlayBounds();
}

bool KajoBrowserWindow::EnsureInfobarView() {
  overlay_reaper_.Cancel(ROLE_INFOBAR);
  if (infobar_view_) return true;
  if (closing_ || !window_ || !infobar_host_ || !bv_delegate_) return false;
  CefBrowserSettings bs;
  bs.background_color = CefColorSetARGB(255, 0x14, 0x14, 0x14);
  infobar_client_ = new ChromeViewClient(this, ROLE_INFOBAR);
  infobar_ready_ = false;
  infobar_browser_ = nullptr;
  infobar_view_ = CefBrowserView::CreateBrowserView(
      infobar_client_, "kajo-chrome://ui/perm.html", bs, nullptr, request_context_, bv_delegate_);
  if (!infobar_view_) {
    static_cast<ChromeViewClient*>(infobar_client_.get())->Detach();
    infobar_client_ = nullptr;
    return false;
  }
  infobar_host_->AddChildView(infobar_view_);
  infobar_host_->Layout();
  return true;
}

bool KajoBrowserWindow::EnsureAcView() {
  overlay_reaper_.Cancel(ROLE_AC);
  if (ac_view_) return true;
  if (closing_ || !window_ || !ac_host_ || !bv_delegate_) return false;
  CefBrowserSettings bs;
  bs.background_color = CefColorSetARGB(255, 0x14, 0x14, 0x14);
  ac_client_ = new ChromeViewClient(this, ROLE_AC);
  ac_ready_ = false;
  ac_browser_ = nullptr;
  ac_view_ = CefBrowserView::CreateBrowserView(
      ac_client_, "kajo-chrome://ui/ac.html", bs, nullptr, request_context_, bv_delegate_);
  if (!ac_view_) {
    static_cast<ChromeViewClient*>(ac_client_.get())->Detach();
    ac_client_ = nullptr;
    return false;
  }
  ac_view_->SetFocusable(false);
  ac_host_->AddChildView(ac_view_);
  ac_host_->Layout();
  return true;
}

bool KajoBrowserWindow::EnsureOverlayView() {
  overlay_reaper_.Cancel(ROLE_OVERLAY);
  if (overlay_view_) return true;
  if (closing_ || !window_ || !overlay_host_ || !bv_delegate_) return false;
  CefBrowserSettings bs;
  bs.background_color = CefColorSetARGB(255, 0x14, 0x14, 0x14);
  overlay_client_ = new ChromeViewClient(this, ROLE_OVERLAY);
  overlay_ready_ = false;
  overlay_browser_ = nullptr;
  overlay_view_ = CefBrowserView::CreateBrowserView(
      overlay_client_, "kajo-chrome://ui/overlay.html", bs, nullptr, request_context_, bv_delegate_);
  if (!overlay_view_) {
    static_cast<ChromeViewClient*>(overlay_client_.get())->Detach();
    overlay_client_ = nullptr;
    return false;
  }
  overlay_host_->AddChildView(overlay_view_);
  overlay_host_->Layout();
  return true;
}

bool KajoBrowserWindow::EnsureCtxMenuView() {
  overlay_reaper_.Cancel(ROLE_CTXMENU);
  if (ctxmenu_view_) return true;
  if (closing_ || !window_ || !ctxmenu_host_ || !bv_delegate_) return false;
  CefBrowserSettings bs;
  bs.background_color = CefColorSetARGB(255, 0x14, 0x14, 0x14);
  ctxmenu_client_ = new ChromeViewClient(this, ROLE_CTXMENU);
  ctxmenu_ready_ = false;
  ctxmenu_browser_ = nullptr;
  ctxmenu_view_ = CefBrowserView::CreateBrowserView(
      ctxmenu_client_, "kajo-chrome://ui/ctxmenu.html", bs, nullptr, request_context_, bv_delegate_);
  if (!ctxmenu_view_) {
    static_cast<ChromeViewClient*>(ctxmenu_client_.get())->Detach();
    ctxmenu_client_ = nullptr;
    return false;
  }
  ctxmenu_host_->AddChildView(ctxmenu_view_);
  ctxmenu_host_->Layout();
  return true;
}

void KajoBrowserWindow::ScheduleOverlayReap(int role) {
  if (closing_) return;
  CefRefPtr<KajoBrowserWindow> self(this);
  overlay_reaper_.Schedule(role, kOverlayIdleGraceMs, [self, role]() {
    if (!self->closing_) self->ReapOverlay(role);
  });
}

void KajoBrowserWindow::ReapOverlay(int role) {
  if (closing_) return;
  CefRefPtr<CefPanel> host;
  CefRefPtr<CefBrowserView> view;
  CefRefPtr<CefBrowser> browser;
  CefRefPtr<CefClient> client;

  if (role == ROLE_INFOBAR) {
    if (HasInfobarContent()) return;
    if (!infobar_view_) return;
    host = infobar_host_;
    view = std::move(infobar_view_);
    browser = std::move(infobar_browser_);
    client = std::move(infobar_client_);
    infobar_ready_ = false;
    last_infobar_json_.clear();
    if (infobar_ctrl_) infobar_ctrl_->SetVisible(false);
  } else if (role == ROLE_AC) {
    if (ac_visible_ || topbar_focused_) return;
    if (!ac_view_) return;
    host = ac_host_;
    view = std::move(ac_view_);
    browser = std::move(ac_browser_);
    client = std::move(ac_client_);
    ac_ready_ = false;
    last_ac_json_.clear();
    if (ac_ctrl_) ac_ctrl_->SetVisible(false);
  } else if (role == ROLE_OVERLAY) {
    if (!overlay_mode_.empty() && (!IsFullscreen() || IsModalOverlayMode(overlay_mode_))) return;
    if (!overlay_view_) return;
    host = overlay_host_;
    view = std::move(overlay_view_);
    browser = std::move(overlay_browser_);
    client = std::move(overlay_client_);
    overlay_ready_ = false;
    last_overlay_json_.clear();
    if (overlay_ctrl_) overlay_ctrl_->SetVisible(false);
  } else if (role == ROLE_CTXMENU) {
    if (ctxmenu_open_ || ctxmenu_cb_) return;
    if (!ctxmenu_view_) return;
    host = ctxmenu_host_;
    view = std::move(ctxmenu_view_);
    browser = std::move(ctxmenu_browser_);
    client = std::move(ctxmenu_client_);
    ctxmenu_ready_ = false;
    pending_ctxmenu_payload_.clear();
    pending_ctxmenu_seq_ = 0;
    if (ctxmenu_ctrl_) ctxmenu_ctrl_->SetVisible(false);
  } else {
    return;
  }

  if (client) {
    static_cast<ChromeViewClient*>(client.get())->Detach();
  }
  if (!browser && view) browser = view->GetBrowser();
  if (browser && router_) {
    router_->OnBeforeClose(browser);
  }
  if (host && view) {
    host->RemoveChildView(view);
  }
  ReapDetachedBrowserView(std::move(view), std::move(browser), closing_);
}

void KajoBrowserWindow::UpdateOverlayBounds() {
  if (!window_) return;
  CefRect wb = window_->GetBounds();
  if (wb.width < 200 || wb.height < 120) return;
  const int b = 1;
  const int inner_w = std::max(1, wb.width - 2 * b);
  const int top_h = CurrentTopbarHeight();

  if (rail_ctrl_) {
    const int w = CurrentRailOverlayWidth();
    if (IsFullscreen() || w <= 0) {
      rail_ctrl_->SetVisible(false);
    } else {
      const int y = b + top_h;
      const int h = std::max(0, wb.height - b - y);
      const int x = (rail_side_ == KAJO_WEB_SIDE_RIGHT) ? std::max(b, wb.width - b - w) : b;
      rail_ctrl_->SetBounds(CefRect(x, y, w, h));
      rail_ctrl_->SetVisible(true);
    }
  }

  if (infobar_ctrl_) {
    if (!HasInfobarContent()) {
      infobar_ctrl_->SetVisible(false);
      if (infobar_view_) ScheduleOverlayReap(ROLE_INFOBAR);
    } else if (EnsureInfobarView()) {
      const int rw = CurrentDockedRailWidth();
      const int x = b + (rail_side_ == KAJO_WEB_SIDE_LEFT ? rw : 0);
      const int w = std::max(240, inner_w - rw);
      const int y = b + top_h;
      infobar_ctrl_->SetBounds(CefRect(x, y, w, ComputeChromeUiMetrics(ui_font_size_px_).infobar_height_px));
      if (infobar_host_) infobar_host_->Layout();
      infobar_ctrl_->SetVisible(infobar_ready_);
    }
  }

  if (ac_ctrl_) {
    if (!ac_visible_ || IsFullscreen()) {
      ac_ctrl_->SetVisible(false);
      if (ac_view_ && !topbar_focused_) ScheduleOverlayReap(ROLE_AC);
    } else if (EnsureAcView()) {
      int rw = CurrentDockedRailWidth();
      int x = b + (rail_side_ == KAJO_WEB_SIDE_LEFT ? rw : 0) + 120;
      int w = std::clamp(inner_w - rw - 240, 320, 740);
      int h = std::min(340, wb.height - 60);
      ac_ctrl_->SetBounds(CefRect(std::max(b + 12, std::min(x, wb.width - b - w - 12)), b + top_h + 1, w, h));
      if (ac_host_) ac_host_->Layout();
      ac_ctrl_->SetVisible(ac_ready_);
    }
  }

  if (overlay_ctrl_) {
    if (overlay_mode_.empty() || (IsFullscreen() && !IsModalOverlayMode(overlay_mode_))) {
      overlay_ctrl_->SetVisible(false);
      if (overlay_view_) ScheduleOverlayReap(ROLE_OVERLAY);
    } else if (EnsureOverlayView()) {
      CefRect ob;
      if (overlay_mode_ == "find") {
        ob = CefRect(std::max(b + 12, wb.width - b - 392),
                     b + top_h + 6,
                     380,
                     ComputeChromeUiMetrics(ui_font_size_px_).findbar_height_px);
      } else if (overlay_mode_ == "bookmark") {
        int w = std::min(380, wb.width - 24);
        ob = CefRect(std::max(b + 12, wb.width - b - w - 160), b + top_h + 1, w, 246);
      } else if (overlay_mode_ == "new_group") {
        int w = std::min(360, wb.width - 24);
        ob = CefRect((wb.width - w) / 2, b + top_h + 64, w, 170);
      } else if (overlay_mode_ == "jsdialog") {
        int w = std::min(460, wb.width - 24);
        int h = std::min(240, wb.height - 80);
        ob = CefRect((wb.width - w) / 2, b + top_h + 64, w, h);
      } else if (overlay_mode_ == "auth") {
        int w = std::min(440, wb.width - 24);
        int h = std::min(290, wb.height - 80);
        ob = CefRect((wb.width - w) / 2, b + top_h + 64, w, h);
      } else if (overlay_mode_ == "certerror") {
        int w = std::min(500, wb.width - 24);
        int h = std::min(250, wb.height - 80);
        ob = CefRect((wb.width - w) / 2, b + top_h + 64, w, h);
      } else if (overlay_mode_ == "ext_proto") {
        int w = std::min(460, wb.width - 24);
        int h = std::min(220, wb.height - 80);
        ob = CefRect((wb.width - w) / 2, b + top_h + 64, w, h);
      } else if (overlay_mode_ == "install_app") {
        int w = std::min(460, wb.width - 24);
        int h = std::min(420, wb.height - 60);
        ob = CefRect((wb.width - w) / 2, b + top_h + 18, w, h);
      } else if (overlay_mode_ == "palette") {
        int w = std::clamp(wb.width - 80, 360, 680);
        int h = std::min(440, wb.height - 100);
        ob = CefRect((wb.width - w) / 2, b + top_h + 38, w, h);
      } else {
        int w = std::min(440, wb.width - 24);
        int h = std::min(420, wb.height - 60);
        ob = CefRect(std::max(b + 12, wb.width - b - w - 12), b + top_h + 1, w, h);
      }
      overlay_ctrl_->SetBounds(ob);
      if (overlay_host_) overlay_host_->Layout();
      overlay_ctrl_->SetVisible(overlay_ready_);
    }
  }

  if (ctxmenu_ctrl_) {
    if (!ctxmenu_open_) {
      ctxmenu_ctrl_->SetVisible(false);
    } else if (ctxmenu_ready_) {
      UpdateContextMenuBounds(ctxmenu_w_, ctxmenu_h_);
    }
  }
}

void KajoBrowserWindow::OnWindowBoundsChanged(CefRefPtr<CefWindow> window,
                                              const CefRect& new_bounds) {
  if (ctxmenu_open_) DismissContextMenu(false);
  if (window_) window_->Layout();
  UpdateOverlayBounds();
}

CefRect KajoBrowserWindow::GetInitialBounds(CefRefPtr<CefWindow> window) {
  return CefRect(0, 0, 1440, 900);
}

bool KajoBrowserWindow::GetLinuxWindowProperties(CefRefPtr<CefWindow> window,
                                                 CefLinuxWindowProperties& properties) {
  CefString(&properties.wayland_app_id) = "org.kajo.Web";
  CefString(&properties.wm_class_class) = "org.kajo.Web";
  CefString(&properties.wm_class_name) = "kajo-web";
  return true;
}

bool KajoBrowserWindow::CanClose(CefRefPtr<CefWindow> window) {
  return true;
}

void KajoBrowserWindow::OnWindowClosing(CefRefPtr<CefWindow> window) {
  closing_ = true;
  overlay_reaper_.CancelAll();
  ++push_gen_;
  ++blocked_push_gen_;
  ++rail_hover_gen_;
  ++topbar_hover_gen_;
  ++suspend_timer_gen_;
  ++rss_timer_gen_;
  rss_timer_armed_ = false;
  rss_budget_.Reset();
  DismissContextMenu(false);
  for (auto& req : pending_permissions_) {
    ResolvePermissionReq(req, false, false);
  }
  pending_permissions_.clear();
  for (auto& dlg : pending_js_dialogs_) {
    if (dlg.cb) dlg.cb->Continue(dlg.kind == "beforeunload", "");
  }
  pending_js_dialogs_.clear();
  for (auto& req : pending_auth_reqs_) {
    if (req.cb) req.cb->Cancel();
  }
  pending_auth_reqs_.clear();
  for (auto& ce : pending_cert_errors_) {
    if (ce.cb) ce.cb->Cancel();
  }
  pending_cert_errors_.clear();
  pending_ext_protos_.clear();
  unresponsive_tabs_.clear();
  reload_after_terminate_tabs_.clear();
  if (config_sub_id_) {
    if (auto* cs = kajo_config_store_get_default()) {
      kajo_config_store_unsubscribe(cs, config_sub_id_);
    }
    config_sub_id_ = 0;
  }
  for (auto& req : active_filter_reqs_) {
    if (req) req->Cancel();
  }
  active_filter_reqs_.clear();
  PersistSession();
  if (request_context_) {
    if (CefRefPtr<CefCookieManager> cm = request_context_->GetCookieManager(nullptr)) {
      cm->FlushStore(nullptr);
    }
  }
  for (auto& cc : chrome_clients_) {
    if (cc) static_cast<ChromeViewClient*>(cc.get())->Detach();
  }
  chrome_clients_.clear();
  auto detach_overlay_client = [](CefRefPtr<CefClient>& c) {
    if (c) {
      static_cast<ChromeViewClient*>(c.get())->Detach();
      c = nullptr;
    }
  };
  detach_overlay_client(infobar_client_);
  detach_overlay_client(overlay_client_);
  detach_overlay_client(ctxmenu_client_);
  detach_overlay_client(ac_client_);
  if (bv_delegate_) {
    static_cast<KajoBrowserViewDelegate*>(bv_delegate_.get())->Detach();
    bv_delegate_ = nullptr;
  }
  if (panel_delegate_) {
    static_cast<KajoPanelDelegate*>(panel_delegate_.get())->Detach();
    panel_delegate_ = nullptr;
  }
  auto close_router_browser = [this](CefRefPtr<CefBrowserView>& v, CefRefPtr<CefBrowser>& b) {
    if (!router_) return;
    CefRefPtr<CefBrowser> target = b ? b : (v ? v->GetBrowser() : nullptr);
    if (target) router_->OnBeforeClose(target);
  };
  close_router_browser(topbar_view_, topbar_browser_);
  close_router_browser(rail_view_, rail_browser_);
  close_router_browser(infobar_view_, infobar_browser_);
  close_router_browser(overlay_view_, overlay_browser_);
  close_router_browser(ctxmenu_view_, ctxmenu_browser_);
  close_router_browser(ac_view_, ac_browser_);
  for (auto& kv : tabs_) {
    if (kv.second.client) kv.second.client->DetachCallbacks();
  }
  download_callbacks_.clear();
  if (callback_gate_) {
    callback_gate_->Detach();
  }
  if (media_dl_) {
    media_dl_->CancelAll();
    media_dl_.reset();
  }
  if (router_) router_->RemoveHandler(this);
}

void KajoBrowserWindow::OnWindowDestroyed(CefRefPtr<CefWindow> window) {
  overlay_reaper_.CancelAll();
  window_ = nullptr;
  body_panel_ = nullptr;
  rail_spacer_ = nullptr;
  content_panel_ = nullptr;
  infobar_host_ = nullptr;
  overlay_host_ = nullptr;
  ctxmenu_host_ = nullptr;
  ac_host_ = nullptr;
  topbar_view_ = nullptr;
  rail_view_ = nullptr;
  infobar_view_ = nullptr;
  overlay_view_ = nullptr;
  ctxmenu_view_ = nullptr;
  ac_view_ = nullptr;
  rail_ctrl_ = nullptr;
  infobar_ctrl_ = nullptr;
  overlay_ctrl_ = nullptr;
  ctxmenu_ctrl_ = nullptr;
  ac_ctrl_ = nullptr;
  topbar_browser_ = nullptr;
  rail_browser_ = nullptr;
  infobar_browser_ = nullptr;
  overlay_browser_ = nullptr;
  ctxmenu_browser_ = nullptr;
  ac_browser_ = nullptr;
  infobar_client_ = nullptr;
  overlay_client_ = nullptr;
  ctxmenu_client_ = nullptr;
  ac_client_ = nullptr;
  ctxmenu_cb_ = nullptr;
  infobar_ready_ = false;
  overlay_ready_ = false;
  ac_ready_ = false;
  ctxmenu_open_ = false;
  ctxmenu_ready_ = false;
  pending_ctxmenu_payload_.clear();
  pending_ctxmenu_seq_ = 0;
  chrome_clients_.clear();
  active_filter_reqs_.clear();
  download_callbacks_.clear();
  pending_permissions_.clear();
  pending_js_dialogs_.clear();
  unresponsive_tabs_.clear();
  reload_after_terminate_tabs_.clear();
  tabs_.clear();
  router_ = nullptr;
  request_context_ = nullptr;
  if (coord_) coord_->OnMainWindowDestroyed();
}

void KajoBrowserWindow::OnWindowActivationChanged(CefRefPtr<CefWindow> window, bool active) {
  if (closing_) return;
  const gint64 now = g_get_monotonic_time();
  if (!active) {
    DismissContextMenu(false);
    window_active_ = false;
    if (KajoWebTabMeta* act = web_model_get_active(model_)) {
      act->last_active_us = now;
    }
    return;
  }
  window_active_ = true;
  if (KajoWebTabMeta* act = web_model_get_active(model_)) {
    if (act->suspended) {
      ActivateTab(act->id);
    } else {
      act->last_active_us = now;
      PushStateToChrome();
    }
  }
}

void KajoBrowserWindow::OnChromeBrowserCreated(int role, CefRefPtr<CefBrowser> browser) {
  if (closing_) return;
  if (role == ROLE_TOPBAR) {
    topbar_browser_ = browser;
    last_topbar_json_.clear();
  } else if (role == ROLE_RAIL) {
    rail_browser_ = browser;
    last_rail_json_.clear();
  } else if (role == ROLE_INFOBAR) {
    if (!infobar_view_) return;
    infobar_browser_ = browser;
    last_infobar_json_.clear();
  } else if (role == ROLE_OVERLAY) {
    if (!overlay_view_) return;
    overlay_browser_ = browser;
    last_overlay_json_.clear();
  } else if (role == ROLE_CTXMENU) {
    if (!ctxmenu_view_) return;
    ctxmenu_browser_ = browser;
    return;
  } else if (role == ROLE_AC) {
    if (!ac_view_) return;
    ac_browser_ = browser;
    last_ac_json_.clear();
  }
  PushStateImmediate();
}

void KajoBrowserWindow::ApplyDraggableRegions() {
  if (!window_ || !topbar_view_) return;
  if (IsFullscreen() ||
      (topbar_mode_ == KAJO_WEB_TOPBAR_AUTOHIDE && !topbar_hover_open_ && !topbar_focused_ &&
       !ac_visible_ && overlay_mode_.empty())) {
    window_->SetDraggableRegions({});
    return;
  }
  if (cached_topbar_drag_regions_.empty()) return;
  std::vector<CefDraggableRegion> mapped;
  mapped.reserve(cached_topbar_drag_regions_.size());
  for (const auto& r : cached_topbar_drag_regions_) {
    CefDraggableRegion out = r;
    CefPoint pt(r.bounds.x, r.bounds.y);
    if (topbar_view_->ConvertPointToWindow(pt)) {
      out.bounds.x = pt.x;
      out.bounds.y = pt.y;
    }
    mapped.push_back(out);
  }
  window_->SetDraggableRegions(mapped);
}

void KajoBrowserWindow::OnChromeDraggableRegions(const std::vector<CefDraggableRegion>& regions) {
  cached_topbar_drag_regions_ = regions;
  ApplyDraggableRegions();
}

void KajoBrowserWindow::FocusBrowserView(CefRefPtr<CefBrowserView> target_view,
                                         CefRefPtr<CefBrowser> target_browser) {
  if (closing_ || !target_view) return;
  CefRefPtr<CefBrowser> tb = target_browser ? target_browser : target_view->GetBrowser();
  auto unfocus_other = [&](CefRefPtr<CefBrowser> other) {
    if (!other || !other->GetHost()) return;
    if (tb && other->IsSame(tb)) return;
    other->GetHost()->SetFocus(false);
  };
  unfocus_other(topbar_browser_);
  unfocus_other(rail_browser_);
  unfocus_other(overlay_browser_);
  unfocus_other(ctxmenu_browser_);
  unfocus_other(infobar_browser_);
  unfocus_other(ac_browser_);
  if (TabEntry* e = ActiveEntry()) {
    unfocus_other(e->browser ? e->browser : (e->view ? e->view->GetBrowser() : nullptr));
  }
  target_view->RequestFocus();
  if (tb && tb->GetHost()) {
    tb->GetHost()->SetFocus(true);
  }
}

bool KajoBrowserWindow::OnChromeShortcut(const CefKeyEvent& event) {
  if (ctxmenu_open_ && event.type == KEYEVENT_RAWKEYDOWN && event.windows_key_code == 0x1B) {
    DismissContextMenu(true);
    return true;
  }
  return OnTabShortcut(model_ ? model_->active_id : 0, event);
}

bool KajoBrowserWindow::OnChromePostKeyShortcut(const CefKeyEvent& event) {
  return OnTabPostKeyShortcut(model_ ? model_->active_id : 0, event);
}

}  // namespace kajo_web
