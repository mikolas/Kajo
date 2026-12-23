#include "config/kajo_config_types.h"
#include "web_cef/cef_callback_gate.h"
#include "web_cef/cef_chrome_ui.h"
#include "web_cef/cef_prefs_helper.h"
#include "web_cef/cef_ipc.h"
#include "web_cef/cef_media_dl.h"
#include "web_cef/cef_mem_budget.h"
#include "web_cef/cef_notify.h"
#include "web_cef/cef_site_util.h"
#include "web_cef/cef_webapps.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace kajo_web;

static void test_log_severity_parsing(void) {
  g_assert_cmpint(ParseCefLogSeverity(nullptr), ==, LOGSEVERITY_FATAL);
  g_assert_cmpint(ParseCefLogSeverity(""), ==, LOGSEVERITY_FATAL);
  g_assert_cmpint(ParseCefLogSeverity("warn"), ==, LOGSEVERITY_WARNING);
  g_assert_cmpint(ParseCefLogSeverity("WARNING"), ==, LOGSEVERITY_WARNING);
  g_assert_cmpint(ParseCefLogSeverity("info"), ==, LOGSEVERITY_INFO);
  g_assert_cmpint(ParseCefLogSeverity("verbose"), ==, LOGSEVERITY_VERBOSE);
  g_assert_cmpint(ParseCefLogSeverity("error"), ==, LOGSEVERITY_ERROR);
  g_assert_cmpint(ParseCefLogSeverity("disable"), ==, LOGSEVERITY_DISABLE);
  g_assert_cmpint(ParseCefLogSeverity("off"), ==, LOGSEVERITY_DISABLE);
}

static void test_same_site_cookie_matching(void) {
  g_assert_true(IsSameSiteUrl("https://cdn.example.com/a.png", "https://www.example.com/"));
  g_assert_true(IsSameSiteUrl("https://news.bbc.co.uk/static.js", "https://www.bbc.co.uk/"));
  g_assert_false(IsSameSiteUrl("https://tracker.doubleclick.net/px", "https://www.example.com/"));
  g_assert_false(IsSameSiteUrl("https://evil.co.uk/px", "https://www.bbc.co.uk/"));
  g_assert_true(IsSameSiteUrl("https://api.example.com:8443/v1", "http://example.com:8080/"));
  g_assert_true(IsSameSiteUrl("kajo-chrome://ui/topbar.html", "https://example.com/"));
}

static void test_user_scripts_loader(void) {
  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-scripts-XXXXXX", nullptr);
  g_assert_nonnull(tmp_dir);

  g_autofree gchar* css_a = g_build_filename(tmp_dir, "01-dark.css", nullptr);
  g_autofree gchar* js_a = g_build_filename(tmp_dir, "02-helper.js", nullptr);
  g_autofree gchar* hidden = g_build_filename(tmp_dir, ".ignored.js", nullptr);
  g_file_set_contents(css_a, "body { color: #eee; }", -1, nullptr);
  g_file_set_contents(js_a, "window.__testInjected = 1;", -1, nullptr);
  g_file_set_contents(hidden, "ignored();", -1, nullptr);

  LoadedUserScripts res = LoadUserScriptsFromDir(tmp_dir);
  g_assert_nonnull(strstr(res.combined_css.c_str(), "color: #eee"));
  g_assert_cmpuint(res.js_files.size(), ==, 1);
  g_assert_cmpstr(res.js_files[0].first.c_str(), ==, "02-helper.js");

  g_unlink(css_a);
  g_unlink(js_a);
  g_unlink(hidden);
  g_rmdir(tmp_dir);
}

static void test_permission_store_and_labels(void) {
  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-perms-XXXXXX", nullptr);
  g_autofree gchar* path = g_build_filename(tmp_dir, "permissions.json", nullptr);

  PermissionStore st;
  const std::string key = PermissionKey(
      CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE | CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE, 0);
  const std::string lbl = FormatPermissionLabel(
      CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE | CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE, 0);
  g_assert_cmpstr(lbl.c_str(), ==, "Camera & Microphone");

  g_assert_cmpint(st.Lookup("https://meet.example.com/room", key), ==, 0);
  st.Set("https://meet.example.com/room", key, true);
  g_assert_true(st.Save(path));

  PermissionStore reloaded;
  g_assert_true(reloaded.Load(path));
  g_assert_cmpint(reloaded.Lookup("https://meet.example.com", key), ==, 1);
  g_assert_cmpint(reloaded.Lookup("https://other.example.com", key), ==, 0);

  const std::string nkey = PermissionKey(0, CEF_PERMISSION_TYPE_NOTIFICATIONS);
  const std::string nl_label = FormatPermissionLabel(0, CEF_PERMISSION_TYPE_NOTIFICATIONS);
  g_assert_cmpstr(nl_label.c_str(), ==, "Notifications");
  reloaded.Set("https://mail.example.com", nkey, false);
  g_assert_cmpint(reloaded.Lookup("https://mail.example.com/", nkey), ==, -1);

  auto list = reloaded.ListEntries();
  g_assert_cmpuint(list.size(), ==, 2);
  const std::string klbl = FormatPermissionKeyLabel(key);
  const std::string nlbl = FormatPermissionKeyLabel(nkey);
  g_assert_cmpstr(klbl.c_str(), ==, "Camera & Microphone");
  g_assert_cmpstr(nlbl.c_str(), ==, "Notifications");
  g_assert_true(reloaded.Remove("https://mail.example.com/", nkey));
  g_assert_cmpuint(reloaded.Size(), ==, 1);

  const std::string home = g_get_home_dir() ? g_get_home_dir() : "";
  const std::string e_empty = ExpandTildePath("");
  const std::string e_tilde = ExpandTildePath(" ~ ");
  const std::string e_dl = ExpandTildePath("~/Downloads");
  const std::string e_abs = ExpandTildePath("/tmp/dl");
  const std::string exp_dl = home.empty() ? "~/Downloads" : (home + "/Downloads");
  g_assert_cmpstr(e_empty.c_str(), ==, "");
  g_assert_cmpstr(e_tilde.c_str(), ==, home.c_str());
  g_assert_cmpstr(e_dl.c_str(), ==, exp_dl.c_str());
  g_assert_cmpstr(e_abs.c_str(), ==, "/tmp/dl");

  g_unlink(path);
  g_rmdir(tmp_dir);
}

static void test_profile_slug_and_hex_color(void) {
  g_assert_false(IsSafeProfileSlug("default"));
  g_assert_false(IsSafeProfileSlug(""));
  g_assert_false(IsSafeProfileSlug("../etc"));
  g_assert_false(IsSafeProfileSlug("Work Space"));
  g_assert_true(IsSafeProfileSlug("work-2"));

  cef_color_t c = ParseHexColorArgb("#0078d4", 0);
  g_assert_cmpuint(CefColorGetA(c), ==, 255);
  g_assert_cmpuint(CefColorGetR(c), ==, 0x00);
  g_assert_cmpuint(CefColorGetG(c), ==, 0x78);
  g_assert_cmpuint(CefColorGetB(c), ==, 0xd4);
  g_assert_cmpuint(ParseHexColorArgb("bad", 42), ==, 42);
}

static void test_site_util_and_ipc(void) {
  g_assert_true(IsLocalOrPrivateHost("localhost"));
  g_assert_true(IsLocalOrPrivateHost("app.localhost"));
  g_assert_true(IsLocalOrPrivateHost("nas.local"));
  g_assert_true(IsLocalOrPrivateHost("127.0.0.1"));
  g_assert_true(IsLocalOrPrivateHost("::1"));
  g_assert_true(IsLocalOrPrivateHost("[::1]"));
  g_assert_true(IsLocalOrPrivateHost("10.0.0.1"));
  g_assert_true(IsLocalOrPrivateHost("192.168.1.50"));
  g_assert_true(IsLocalOrPrivateHost("172.16.0.1"));
  g_assert_true(IsLocalOrPrivateHost("172.31.255.254"));
  g_assert_false(IsLocalOrPrivateHost("172.15.0.1"));
  g_assert_false(IsLocalOrPrivateHost("172.32.0.1"));
  g_assert_false(IsLocalOrPrivateHost("example.com"));

  const std::string href1 = SanitizeSafeHref("https://example.com/a?b=1");
  const std::string href2 = SanitizeSafeHref("kajo://downloads");
  const std::string href3 = SanitizeSafeHref("javascript:alert(1)");
  const std::string href4 = SanitizeSafeHref("data:text/html,<script>");
  g_assert_cmpstr(href1.c_str(), ==, "https://example.com/a?b=1");
  g_assert_cmpstr(href2.c_str(), ==, "kajo://downloads");
  g_assert_cmpstr(href3.c_str(), ==, "#");
  g_assert_cmpstr(href4.c_str(), ==, "#");

  const std::string col1 = SanitizeHexColor("#1a2B3c", "#0078d4");
  const std::string col2 = SanitizeHexColor("red;color:x", "#0078d4");
  g_assert_cmpstr(col1.c_str(), ==, "#1a2B3c");
  g_assert_cmpstr(col2.c_str(), ==, "#0078d4");

  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-ipc-XXXXXX", nullptr);
  g_autofree gchar* sock_path = g_build_filename(tmp_dir, "test.sock", nullptr);
  g_assert_false(TryForwardToRunningInstance(sock_path, {"https://a.example"}, 50));

  std::vector<std::string> got;
  GMutex mu;
  GCond cond;
  g_mutex_init(&mu);
  g_cond_init(&cond);
  bool received = false;

  ProfileIpcServer srv;
  g_assert_true(srv.Start(sock_path, [&](std::vector<std::string> urls) {
    g_mutex_lock(&mu);
    got = std::move(urls);
    received = true;
    g_cond_signal(&cond);
    g_mutex_unlock(&mu);
  }));

  g_assert_true(TryForwardToRunningInstance(
      sock_path, {"https://example.org", "https://kajo.local/test"}, 500));

  g_mutex_lock(&mu);
  const gint64 end_us = g_get_monotonic_time() + 1000000;
  while (!received) {
    if (!g_cond_wait_until(&cond, &mu, end_us)) break;
  }
  g_mutex_unlock(&mu);

  g_assert_true(received);
  g_assert_cmpuint(got.size(), ==, 2);
  g_assert_cmpstr(got[0].c_str(), ==, "https://example.org");
  g_assert_cmpstr(got[1].c_str(), ==, "https://kajo.local/test");

  srv.Stop();
  g_assert_false(TryForwardToRunningInstance(sock_path, {}, 50));
  g_cond_clear(&cond);
  g_mutex_clear(&mu);
  g_rmdir(tmp_dir);

  const std::string f1 = DeriveOriginFaviconFallback("https://github.com/org/repo?x=1");
  const std::string f2 = DeriveOriginFaviconFallback("http://localhost:8080/app");
  const std::string f3 = DeriveOriginFaviconFallback("https://user:pass@example.com/p");
  const std::string f4 = DeriveOriginFaviconFallback("kajo://newtab");
  const std::string f5 = DeriveOriginFaviconFallback("about:blank");
  g_assert_cmpstr(f1.c_str(), ==, "https://github.com/favicon.ico");
  g_assert_cmpstr(f2.c_str(), ==, "http://localhost:8080/favicon.ico");
  g_assert_cmpstr(f3.c_str(), ==, "https://example.com/favicon.ico");
  g_assert_cmpstr(f4.c_str(), ==, "");
  g_assert_cmpstr(f5.c_str(), ==, "");

  const ChromeUiMetrics m_min = ComputeChromeUiMetrics(4);
  const ChromeUiMetrics m_11 = ComputeChromeUiMetrics(11);
  const ChromeUiMetrics m_14 = ComputeChromeUiMetrics(14);
  const ChromeUiMetrics m_20 = ComputeChromeUiMetrics(20);
  const ChromeUiMetrics m_max = ComputeChromeUiMetrics(99);
  g_assert_cmpint(m_min.topbar_height_px, ==, m_11.topbar_height_px);
  g_assert_cmpint(m_max.topbar_height_px, ==, m_20.topbar_height_px);
  g_assert_cmpint(m_14.topbar_height_px, ==, 42);
  g_assert_cmpint(m_14.control_height_px, ==, 30);
  g_assert_cmpint(m_14.icon_size_px, ==, 16);
  g_assert_cmpint(m_14.infobar_height_px, ==, 44);
  g_assert_cmpint(m_14.findbar_height_px, ==, 50);
  g_assert_cmpint(m_14.compact_rail_width_px, ==, 48);
  g_assert_cmpint(m_20.topbar_height_px, >, m_14.topbar_height_px);
  g_assert_cmpint(m_14.topbar_height_px, >=, m_11.topbar_height_px);
}

static void test_webapps_core_and_manifest(void) {
  const std::string id1 = SanitizeWebAppId("Apple Music");
  const std::string id2 = SanitizeWebAppId("  Microsoft Teams (Work)! ");
  const std::string id3 = SanitizeWebAppId("///");
  g_assert_cmpstr(id1.c_str(), ==, "apple-music");
  g_assert_cmpstr(id2.c_str(), ==, "microsoft-teams-work");
  g_assert_cmpstr(id3.c_str(), ==, "webapp");

  const std::string wid = WebAppWaylandAppId("Work", "Apple Music");
  const std::string did = WebAppDesktopId("default", "teams");
  g_assert_cmpstr(wid.c_str(), ==, "kajo-webapp-work-apple-music");
  g_assert_cmpstr(did.c_str(), ==, "kajo-webapp-default-teams.desktop");

  const std::string orig = DeriveOriginFromUrl("https://music.apple.com/us/browse");
  const std::string res_rel = ResolveUrlAgainstBase("https://web.whatsapp.com/app/", "../icons/wa.png");
  g_assert_cmpstr(orig.c_str(), ==, "https://music.apple.com/");
  g_assert_cmpstr(res_rel.c_str(), ==, "https://web.whatsapp.com/icons/wa.png");

  const std::string manifest = R"JSON({
    "name": "Apple Music",
    "short_name": "Music",
    "start_url": "/us/home?l=en",
    "scope": "/",
    "theme_color": "#f43",
    "display": "standalone",
    "icons": [
      { "src": "/img/icon-64.png", "sizes": "64x64", "type": "image/png" },
      { "src": "/img/icon-512.png", "sizes": "512x512", "type": "image/png" }
    ]
  })JSON";
  WebManifestParseResult parsed =
      ParseWebManifestJson(manifest, "https://music.apple.com/manifest.webmanifest", "https://music.apple.com/");
  g_assert_true(parsed.valid);
  g_assert_cmpstr(parsed.name.c_str(), ==, "Apple Music");
  g_assert_cmpstr(parsed.start_url.c_str(), ==, "https://music.apple.com/us/home?l=en");
  g_assert_cmpstr(parsed.scope.c_str(), ==, "https://music.apple.com/");
  g_assert_cmpstr(parsed.theme_color.c_str(), ==, "#ff4433");
  g_assert_cmpstr(parsed.best_icon_url.c_str(), ==, "https://music.apple.com/img/icon-512.png");

  WebAppEntry teams;
  teams.id = "microsoft-teams";
  teams.name = "Microsoft Teams";
  teams.profile_id = "work";
  teams.start_url = "https://teams.microsoft.com/v2/";
  teams.scope = "https://teams.microsoft.com/";
  teams.theme_color = "#5b5fc7";

  g_assert_true(IsUrlInWebAppScope(teams, "https://teams.microsoft.com/v2/#/chats"));
  g_assert_false(IsUrlInWebAppScope(teams, "https://github.com/org/repo"));
  g_assert_true(IsLikelyAuthFlowUrl("https://login.microsoftonline.com/common/oauth2/authorize"));
  g_assert_true(IsLikelyAuthFlowUrl("https://idmsa.apple.com/IDMSWebAuth/signin"));
  g_assert_false(IsLikelyAuthFlowUrl("https://example.com/blog/post"));

  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-webapps-XXXXXX", nullptr);
  g_autofree gchar* store_path = g_build_filename(tmp_dir, "webapps.json", nullptr);
  WebAppStore store;
  store.Upsert(teams);
  const std::string uniq = store.MakeUniqueId("microsoft-teams");
  g_assert_cmpstr(uniq.c_str(), ==, "microsoft-teams-2");
  g_assert_true(store.TouchLaunched("microsoft-teams"));
  g_assert_true(store.Save(store_path));

  WebAppStore reloaded;
  g_assert_true(reloaded.Load(store_path));
  g_assert_cmpuint(reloaded.Size(), ==, 1);
  auto match = reloaded.FindBestMatchForUrl("https://teams.microsoft.com/v2/");
  g_assert_true(match.has_value());
  g_assert_cmpstr(match->desktop_id.c_str(), ==, "kajo-webapp-work-microsoft-teams.desktop");

  std::string out_icon, out_desktop;
  g_assert_true(InstallWebAppDesktopFilesWithDirs(
      *match, "/usr/local/bin/kajo-web", {}, "", tmp_dir, &out_icon, &out_desktop));
  g_assert_true(g_file_test(out_icon.c_str(), G_FILE_TEST_EXISTS));
  g_assert_true(g_file_test(out_desktop.c_str(), G_FILE_TEST_EXISTS));
  g_assert_nonnull(strstr(out_icon.c_str(), ".svg"));
  RemoveWebAppDesktopFilesWithDirs(*match, tmp_dir);
  g_assert_false(g_file_test(out_icon.c_str(), G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(out_desktop.c_str(), G_FILE_TEST_EXISTS));

  std::vector<uint8_t> fake_png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0, 0};
  std::string png_icon, png_desktop;
  g_assert_true(InstallWebAppDesktopFilesWithDirs(
      *match, "/usr/local/bin/kajo-web", fake_png, "image/png", tmp_dir, &png_icon, &png_desktop));
  g_assert_nonnull(strstr(png_icon.c_str(), ".png"));
  g_assert_true(g_file_test(png_icon.c_str(), G_FILE_TEST_EXISTS));
  RemoveWebAppDesktopFilesWithDirs(*match, tmp_dir);

  g_unlink(store_path);
  g_autofree gchar* apps_d = g_build_filename(tmp_dir, "applications", nullptr);
  g_autofree gchar* d1 = g_build_filename(tmp_dir, "icons/hicolor/scalable/apps", nullptr);
  g_autofree gchar* d2 = g_build_filename(tmp_dir, "icons/hicolor/256x256/apps", nullptr);
  g_autofree gchar* d3 = g_build_filename(tmp_dir, "icons/hicolor/scalable", nullptr);
  g_autofree gchar* d4 = g_build_filename(tmp_dir, "icons/hicolor/256x256", nullptr);
  g_autofree gchar* d5 = g_build_filename(tmp_dir, "icons/hicolor", nullptr);
  g_autofree gchar* d6 = g_build_filename(tmp_dir, "icons", nullptr);
  g_rmdir(apps_d);
  g_rmdir(d1);
  g_rmdir(d2);
  g_rmdir(d3);
  g_rmdir(d4);
  g_rmdir(d5);
  g_rmdir(d6);
  g_rmdir(tmp_dir);
}

static void test_ipc_app_forwarding(void) {
  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-ipc-app-XXXXXX", nullptr);
  g_autofree gchar* sock_path = g_build_filename(tmp_dir, "app.sock", nullptr);

  IpcOpenRequest got;
  GMutex mu;
  GCond cond;
  g_mutex_init(&mu);
  g_cond_init(&cond);
  bool received = false;

  ProfileIpcServer srv;
  g_assert_true(srv.StartEx(sock_path, [&](IpcOpenRequest req) {
    g_mutex_lock(&mu);
    got = std::move(req);
    received = true;
    g_cond_signal(&cond);
    g_mutex_unlock(&mu);
  }));

  IpcOpenRequest send_req;
  send_req.app_id = "apple-music";
  send_req.app_url = "https://music.apple.com/us/browse";
  send_req.urls = {"https://example.org"};
  g_assert_true(TryForwardAppToRunningInstance(sock_path, send_req, 500));

  g_mutex_lock(&mu);
  const gint64 end_us = g_get_monotonic_time() + 1000000;
  while (!received) {
    if (!g_cond_wait_until(&cond, &mu, end_us)) break;
  }
  g_mutex_unlock(&mu);

  g_assert_true(received);
  g_assert_cmpstr(got.app_id.c_str(), ==, "apple-music");
  g_assert_cmpstr(got.app_url.c_str(), ==, "https://music.apple.com/us/browse");
  g_assert_cmpuint(got.urls.size(), ==, 1);
  g_assert_cmpstr(got.urls[0].c_str(), ==, "https://example.org");

  srv.Stop();
  g_cond_clear(&cond);
  g_mutex_clear(&mu);
  g_rmdir(tmp_dir);
}

static void test_zoom_shortcut_classifier_and_levels(void) {
  /* US OEM keys */
  g_assert_true(ClassifyZoomShortcutKey(0xBB, '=', '=') == ZoomShortcutAction::kZoomIn);
  g_assert_true(ClassifyZoomShortcutKey(0xBD, '-', '-') == ZoomShortcutAction::kZoomOut);
  g_assert_true(ClassifyZoomShortcutKey('0', '0', '0') == ZoomShortcutAction::kZoomReset);
  /* Nordic/European '+' key (VK may differ, character/unmodified_character is '+') */
  g_assert_true(ClassifyZoomShortcutKey(0x6B, 0, 0) == ZoomShortcutAction::kZoomIn);
  g_assert_true(ClassifyZoomShortcutKey(0, '+', '+') == ZoomShortcutAction::kZoomIn);
  g_assert_true(ClassifyZoomShortcutKey(0, '-', '-') == ZoomShortcutAction::kZoomOut);
  /* Numpad */
  g_assert_true(ClassifyZoomShortcutKey(0x6D, 0, 0) == ZoomShortcutAction::kZoomOut);
  g_assert_true(ClassifyZoomShortcutKey(0x60, 0, 0) == ZoomShortcutAction::kZoomReset);
  g_assert_true(ClassifyZoomShortcutKey('A', 'a', 'a') == ZoomShortcutAction::kNone);

  g_assert_cmpfloat(ZoomPercentToCefLevel(100), ==, 0.0);
  g_assert_cmpfloat(ZoomPercentToCefLevel(120), >, 0.99);
  g_assert_cmpfloat(ZoomPercentToCefLevel(120), <, 1.01);
  g_assert_cmpfloat(ZoomPercentToCefLevel(80), <, 0.0);
}

static void test_media_dl_helpers_and_ffmpeg(void) {
  const std::string fn1 = SanitizeMediaFilename("My: Video / Test?.mp4", "vid");
  const std::string fn2 = SanitizeMediaFilename("https://cdn.example.com/hls/master.m3u8?x=1", "stream");
  const std::string fn3 = SanitizeMediaFilename("///", "fallback");
  g_assert_cmpstr(fn1.c_str(), ==, "My_ Video _ Test");
  g_assert_cmpstr(fn2.c_str(), ==, "master");
  g_assert_cmpstr(fn3.c_str(), ==, "fallback");

  const std::string hdr = BuildFfmpegHeaderArg(
      "https://site.example/watch\r\nX-Injected: bad",
      "sid=abc\n");
  g_assert_cmpstr(hdr.c_str(), ==, "Referer: https://site.example/watchX-Injected: bad\r\nCookie: sid=abc\r\n");

  const auto mp4_args = BuildFfmpegRemuxArgs(
      "/usr/bin/ffmpeg", "https://cdn.example/master.m3u8", "/tmp/out.mp4",
      hdr, "TestUA/1.0", false);
  bool has_faststart = false, has_bsf = false, has_headers = false;
  for (const auto& a : mp4_args) {
    if (a == "+faststart") has_faststart = true;
    if (a == "aac_adtstoasc") has_bsf = true;
    if (a == "-headers") has_headers = true;
  }
  g_assert_true(has_faststart && has_bsf && has_headers);

  const auto mkv_args = BuildFfmpegRemuxArgs(
      "/usr/bin/ffmpeg", "/tmp/local.m3u8", "/tmp/out.mkv",
      hdr, "TestUA/1.0", true);
  bool mkv_has_bsf = false, mkv_has_headers = false;
  for (const auto& a : mkv_args) {
    if (a == "aac_adtstoasc") mkv_has_bsf = true;
    if (a == "-headers") mkv_has_headers = true;
  }
  g_assert_false(mkv_has_bsf);
  g_assert_false(mkv_has_headers); /* local path skips HTTP -headers */

  MediaProgressSample sample;
  g_assert_true(ParseFfmpegProgressLine("out_time_us=1500000", &sample));
  g_assert_cmpint(sample.out_time_us, ==, 1500000);
  g_assert_true(ParseFfmpegProgressLine("total_size=524288", &sample));
  g_assert_cmpint(sample.total_size, ==, 524288);
  g_assert_true(ParseFfmpegProgressLine("speed=2.5x", &sample));
  g_assert_cmpfloat(sample.speed_x, >, 2.4);
  g_assert_true(ParseFfmpegProgressLine("progress=end", &sample));
  g_assert_true(sample.progress_end);

  int pct = 0;
  int64_t spd = 0, tot = 0;
  g_assert_true(ParseYtDlpProgressLine(
      "[download]  45.2% of ~  100.00MiB at    2.50MiB/s ETA 00:22", &pct, &spd, &tot));
  g_assert_cmpint(pct, ==, 45);
  g_assert_cmpint(tot, >, 100000000LL);
  g_assert_cmpint(spd, >, 2000000LL);

  /* Manifest rewriting, Netscape cookies, yt-dlp JSON parser & proxied jobs */
  const std::string hls_rewritten = RewriteHlsManifestForProxy(
      "#EXTM3U\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"keys/k.bin\"\n"
      "#EXT-X-MAP:URI=\"init.mp4\"\n"
      "seg/0001.ts\n"
      "https://other.cdn/0002.ts?tok=1\n",
      "https://cdn.example/v/master.m3u8",
      "http://127.0.0.1:9999/tok/fetch?u=");
  g_assert_true(hls_rewritten.find("URI=\"http://127.0.0.1:9999/tok/fetch?u=https%3A%2F%2Fcdn.example%2Fv%2Fkeys%2Fk.bin\"") != std::string::npos);
  g_assert_true(hls_rewritten.find("http://127.0.0.1:9999/tok/fetch?u=https%3A%2F%2Fcdn.example%2Fv%2Fseg%2F0001.ts") != std::string::npos);
  g_assert_true(hls_rewritten.find("http://127.0.0.1:9999/tok/fetch?u=https%3A%2F%2Fother.cdn%2F0002.ts%3Ftok%3D1") != std::string::npos);

  const std::string mpd_rewritten = RewriteDashManifestForProxy(
      "<MPD><Period><AdaptationSet><Representation id=\"1\"/></AdaptationSet></Period></MPD>",
      "https://cdn.example/dash/live.mpd?foo=1",
      "http://127.0.0.1:9999/tok/rel/",
      "http://127.0.0.1:9999/tok/fetch?u=");
  g_assert_true(mpd_rewritten.find("<BaseURL>http://127.0.0.1:9999/tok/rel/") != std::string::npos);
  const std::string expected_b64 = Base64UrlEncode("https://cdn.example/dash/");
  const std::string decoded_b64 = Base64UrlDecode(expected_b64);
  g_assert_cmpstr(decoded_b64.c_str(), ==, "https://cdn.example/dash/");

  const std::string ck_line = FormatNetscapeCookieLine("example.com", true, "/", true, 1893456000, "sid", "xyz");
  g_assert_cmpstr(ck_line.c_str(), ==, ".example.com\tTRUE\t/\tTRUE\t1893456000\tsid\txyz");

  std::string yt_title;
  const auto yt_fmts = ParseYtDlpInfoJson(
      "{\"title\":\"Test Video\",\"duration\":90,\"formats\":["
      "{\"format_id\":\"140\",\"ext\":\"m4a\",\"vcodec\":\"none\",\"acodec\":\"mp4a\",\"tbr\":128},"
      "{\"format_id\":\"137\",\"ext\":\"mp4\",\"width\":1920,\"height\":1080,\"vcodec\":\"avc1\",\"acodec\":\"none\",\"tbr\":4200,\"format_note\":\"1080p\"},"
      "{\"format_id\":\"sb0\",\"ext\":\"mhtml\",\"vcodec\":\"none\",\"acodec\":\"none\"}"
      "]}",
      &yt_title);
  g_assert_cmpstr(yt_title.c_str(), ==, "Test Video");
  g_assert_cmpuint(yt_fmts.size(), ==, 2);
  g_assert_cmpstr(yt_fmts[0].format_id.c_str(), ==, "137");
  g_assert_false(yt_fmts[0].audio_only);
  g_assert_true(yt_fmts[1].audio_only);

  /* Live MediaLoopbackProxy HTTP roundtrip (403 bad token + Range forward + .m3u8 rewrite) */
  struct ScopedTestResolver {
    explicit ScopedTestResolver(MediaHostResolverFn fn) {
      SetMediaProxyHostResolverForTesting(std::move(fn));
    }
    ~ScopedTestResolver() { SetMediaProxyHostResolverForTesting(nullptr); }
  };
  ScopedTestResolver synthetic_public_dns([](const std::string& host) -> std::vector<std::string> {
    if (host == "cdn.example" || host == "entry.example" ||
        host == "edge.example" || host == "edge2.example" ||
        host == "other.cdn" || host == "evil.example") {
      return {"93.184.216.34"};
    }
    return {};
  });
  {
    std::string last_req_url;
    std::string last_range;
    MediaLoopbackProxy proxy([&](const std::string& url,
                                 const std::string& method G_GNUC_UNUSED,
                                 const std::map<std::string, std::string>& req_hdrs,
                                 const std::atomic<bool>* cancel G_GNUC_UNUSED,
                                 std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
                                 std::function<bool(const char*, size_t)> on_chunk,
                                 std::function<void(bool, const std::string&)> on_done) {
      last_req_url = url;
      auto rit = req_hdrs.find("Range");
      last_range = (rit != req_hdrs.end()) ? rit->second : "";
      if (url == "https://cdn.example/vod/master.m3u8") {
        on_headers(200, {{"Content-Type", "application/vnd.apple.mpegurl"}});
        const std::string body = "#EXTM3U\nchunk0.ts\n";
        on_chunk(body.data(), body.size());
        on_done(true, "");
      } else {
        on_headers(206, {{"Content-Type", "video/mp4"}, {"Content-Length", "5"}});
        on_chunk("HELLO", 5);
        on_done(true, "");
      }
    });
    g_assert_true(proxy.Start());

    auto http_get = [&](const std::string& path, const std::string& extra_hdr) -> std::string {
      g_autoptr(GSocketClient) client = g_socket_client_new();
      g_socket_client_set_enable_proxy(client, FALSE);
      g_autoptr(GSocketConnection) conn = g_socket_client_connect_to_host(
          client, "127.0.0.1", proxy.port(), nullptr, nullptr);
      g_assert_nonnull(conn);
      std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n" + extra_hdr + "Connection: close\r\n\r\n";
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)),
                                req.data(), req.size(), nullptr, nullptr, nullptr);
      std::string resp;
      char buf[4096];
      for (;;) {
        gssize n = g_input_stream_read(g_io_stream_get_input_stream(G_IO_STREAM(conn)),
                                       buf, sizeof(buf), nullptr, nullptr);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
      }
      return resp;
    };

    const std::string bad_resp = http_get("/wrongtoken/fetch?u=https%3A%2F%2Fx%2Fa.ts", "");
    g_assert_true(bad_resp.find("403 Forbidden") != std::string::npos);

    const std::string m3u8_resp = http_get(
        "/" + proxy.token() + "/fetch?u=https%3A%2F%2Fcdn.example%2Fvod%2Fmaster.m3u8", "");
    g_assert_true(m3u8_resp.find("200 OK") != std::string::npos);
    g_assert_true(m3u8_resp.find(proxy.ProxyFetchPrefix() + "https%3A%2F%2Fcdn.example%2Fvod%2Fchunk0.ts") != std::string::npos);

    const std::string rel_resp = http_get(
        "/" + proxy.token() + "/rel/" + Base64UrlEncode("https://cdn.example/vod/") + "/seg0.m4s",
        "Range: bytes=0-4\r\n");
    g_assert_true(rel_resp.find("206 Partial Content") != std::string::npos);
    g_assert_true(rel_resp.find("HELLO") != std::string::npos);
    g_assert_cmpstr(last_req_url.c_str(), ==, "https://cdn.example/vod/seg0.m4s");
    g_assert_cmpstr(last_range.c_str(), ==, "bytes=0-4");
    proxy.Stop();
  }

  /* Proxy regression checks: X-Kajo-Final-Url base rewrite, extensionless text/plain sniff, gzip Content-Length strip */
  {
    MediaLoopbackProxy proxy2([](const std::string& url,
                                 const std::string&,
                                 const std::map<std::string, std::string>&,
                                 const std::atomic<bool>*,
                                 std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
                                 std::function<bool(const char*, size_t)> on_chunk,
                                 std::function<void(bool, const std::string&)> on_done) {
      if (url == "https://entry.example/redir") {
        on_headers(200, {{"Content-Type", "application/vnd.apple.mpegurl"},
                         {"X-Kajo-Final-Url", "https://edge2.example/deep/list.m3u8"}});
        const std::string body = "#EXTM3U\npart0.jpg\n";
        on_chunk(body.data(), body.size());
        on_done(true, "");
      } else if (url == "https://cdn.example/manifest_no_ext") {
        on_headers(200, {{"Content-Type", "text/plain; charset=utf-8"}});
        const std::string body = "\xEF\xBB\xBF#EXTM3U\nchunkA\n";
        on_chunk(body.data(), body.size());
        on_done(true, "");
      } else {
        on_headers(200, {{"Content-Type", "video/mp2t"},
                         {"Content-Encoding", "gzip"},
                         {"Content-Length", "3"}});
        on_chunk("DECOMPRESSED_BODY", 17);
        on_done(true, "");
      }
    });
    g_assert_true(proxy2.Start());

    auto http_get2 = [&](const std::string& path) -> std::string {
      g_autoptr(GSocketClient) client = g_socket_client_new();
      g_socket_client_set_enable_proxy(client, FALSE);
      g_autoptr(GSocketConnection) conn = g_socket_client_connect_to_host(
          client, "127.0.0.1", proxy2.port(), nullptr, nullptr);
      g_assert_nonnull(conn);
      std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)),
                                req.data(), req.size(), nullptr, nullptr, nullptr);
      std::string resp;
      char buf[4096];
      for (;;) {
        gssize n = g_input_stream_read(g_io_stream_get_input_stream(G_IO_STREAM(conn)),
                                       buf, sizeof(buf), nullptr, nullptr);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
      }
      return resp;
    };

    const std::string redir_resp = http_get2(
        "/" + proxy2.token() + "/fetch?u=https%3A%2F%2Fentry.example%2Fredir");
    g_assert_true(redir_resp.find("200 OK") != std::string::npos);
    g_assert_true(redir_resp.find("X-Kajo-Final-Url") == std::string::npos);
    g_assert_true(redir_resp.find(proxy2.ProxyFetchPrefix() + "https%3A%2F%2Fedge2.example%2Fdeep%2Fpart0.jpg") != std::string::npos);

    const std::string sniff_resp = http_get2(
        "/" + proxy2.token() + "/fetch?u=https%3A%2F%2Fcdn.example%2Fmanifest_no_ext");
    g_assert_true(sniff_resp.find("200 OK") != std::string::npos);
    g_assert_true(sniff_resp.find("application/vnd.apple.mpegurl") != std::string::npos);
    g_assert_true(sniff_resp.find(proxy2.ProxyFetchPrefix() + "https%3A%2F%2Fcdn.example%2FchunkA") != std::string::npos);

    const std::string gzip_resp = http_get2(
        "/" + proxy2.token() + "/fetch?u=https%3A%2F%2Fcdn.example%2Fseg_gzip");
    g_assert_true(gzip_resp.find("200 OK") != std::string::npos);
    g_assert_true(gzip_resp.find("Content-Length:") == std::string::npos);
    g_assert_true(gzip_resp.find("DECOMPRESSED_BODY") != std::string::npos);
    proxy2.Stop();
  }

  /* Verify BuildFfmpegJobArgs repeats -protocol_whitelist per input & adds -seg_max_retry for HLS */
  {
    auto has_whitelist_protocol = [](const std::vector<std::string>& args,
                                     const std::string& proto) -> bool {
      for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] != "-protocol_whitelist") continue;
        const std::string& wl = args[i + 1];
        size_t start = 0;
        while (start <= wl.size()) {
          size_t comma = wl.find(',', start);
          std::string tok = (comma == std::string::npos)
                                ? wl.substr(start)
                                : wl.substr(start, comma - start);
          if (tok == proto) return true;
          if (comma == std::string::npos) break;
          start = comma + 1;
        }
      }
      return false;
    };
    auto has_all_extensions = [](const std::vector<std::string>& args) -> bool {
      for (size_t i = 0; i + 1 < args.size(); ++i) {
        if ((args[i] == "-allowed_extensions" || args[i] == "-allowed_segment_extensions") &&
            args[i + 1] == "ALL") {
          return true;
        }
      }
      return false;
    };

    /* Remote remux omits file/data from whitelist and avoids ALL extensions */
    g_assert_false(has_whitelist_protocol(mp4_args, "file"));
    g_assert_false(has_whitelist_protocol(mp4_args, "data"));
    g_assert_true(has_whitelist_protocol(mp4_args, "https"));
    g_assert_false(has_all_extensions(mp4_args));

    /* Explicit local filesystem remux keeps file in whitelist */
    g_assert_true(has_whitelist_protocol(mkv_args, "file"));
    g_assert_false(has_whitelist_protocol(mkv_args, "data"));
    g_assert_false(has_all_extensions(mkv_args));

    FfmpegJobSpec jspec;
    jspec.ffmpeg_bin = "/usr/bin/ffmpeg";
    jspec.video_uri = "http://127.0.0.1:9999/tok/fetch?u=v";
    jspec.audio_uri = "http://127.0.0.1:9999/tok/fetch?u=a";
    jspec.out_path = "/tmp/out.mp4";
    jspec.input_format = "hls";
    jspec.proxied = true;
    const auto jargs = BuildFfmpegJobArgs(jspec);
    int wl_count = 0;
    int retry_count = 0;
    for (size_t i = 0; i < jargs.size(); ++i) {
      if (jargs[i] == "-protocol_whitelist") {
        wl_count++;
        g_assert_cmpstr(jargs[i + 1].c_str(), ==, "http,tcp,crypto");
      }
      if (jargs[i] == "-seg_max_retry") retry_count++;
    }
    g_assert_cmpint(wl_count, ==, 2);
    g_assert_cmpint(retry_count, ==, 2);
    g_assert_false(has_whitelist_protocol(jargs, "file"));
    g_assert_false(has_whitelist_protocol(jargs, "data"));
    g_assert_false(has_all_extensions(jargs));

    FfmpegJobSpec dash_spec;
    dash_spec.ffmpeg_bin = "/usr/bin/ffmpeg";
    dash_spec.video_uri = "http://127.0.0.1:9999/tok/fetch?u=d";
    dash_spec.out_path = "/tmp/out.mp4";
    dash_spec.input_format = "dash";
    dash_spec.proxied = true;
    const auto dash_args = BuildFfmpegJobArgs(dash_spec);
    g_assert_false(has_whitelist_protocol(dash_args, "file"));
    g_assert_false(has_whitelist_protocol(dash_args, "data"));
    g_assert_false(has_all_extensions(dash_args));

    FfmpegJobSpec direct_spec;
    direct_spec.ffmpeg_bin = "/usr/bin/ffmpeg";
    direct_spec.video_uri = "https://untrusted.example/stream.mpd";
    direct_spec.out_path = "/tmp/out.mp4";
    direct_spec.input_format = "dash";
    direct_spec.proxied = false;
    const auto direct_args = BuildFfmpegJobArgs(direct_spec);
    g_assert_false(has_whitelist_protocol(direct_args, "file"));
    g_assert_false(has_whitelist_protocol(direct_args, "data"));
    g_assert_true(has_whitelist_protocol(direct_args, "https"));
    g_assert_false(has_all_extensions(direct_args));

    /* Manifest sanitizers reject non-HTTP(S) schemes (file:///, data:, ftp://) */
    const std::string hls_sanitized = RewriteHlsManifestForProxy(
        "#EXTM3U\n"
        "#EXT-X-KEY:METHOD=AES-128,URI=\"file:///etc/passwd\"\n"
        "#EXT-X-MAP:URI=\"data:application/octet-stream;base64,AAAA\"\n"
        "file:///etc/passwd\n"
        "FILE:///etc/shadow\n"
        "ftp://evil.example/seg.ts\n"
        "ok/seg0.ts\n",
        "https://cdn.example/v/master.m3u8",
        "http://127.0.0.1:9999/tok/fetch?u=");
    g_assert_true(hls_sanitized.find("file://") == std::string::npos);
    g_assert_true(hls_sanitized.find("FILE://") == std::string::npos);
    g_assert_true(hls_sanitized.find("data:") == std::string::npos);
    g_assert_true(hls_sanitized.find("ftp://") == std::string::npos);
    g_assert_true(hls_sanitized.find("/etc/passwd") == std::string::npos);
    g_assert_true(hls_sanitized.find("http://127.0.0.1:9999/tok/fetch?u=https%3A%2F%2Fcdn.example%2Fv%2Fok%2Fseg0.ts") != std::string::npos);

    const std::string dash_sanitized = RewriteDashManifestForProxy(
        "<MPD><BaseURL>file:///etc/passwd</BaseURL>"
        "<Period><AdaptationSet><SegmentTemplate initialization=\"file:///etc/hosts\" media=\"seg_$Number$.m4s\"/>"
        "</AdaptationSet></Period></MPD>",
        "https://cdn.example/dash/live.mpd",
        "http://127.0.0.1:9999/tok/rel/",
        "http://127.0.0.1:9999/tok/fetch?u=");
    g_assert_true(dash_sanitized.find("file://") == std::string::npos);
    g_assert_true(dash_sanitized.find("/etc/passwd") == std::string::npos);
    g_assert_true(dash_sanitized.find("/etc/hosts") == std::string::npos);
    g_assert_true(dash_sanitized.find("<BaseURL>http://127.0.0.1:9999/tok/rel/") != std::string::npos);
    g_assert_true(dash_sanitized.find("media=\"seg_$Number$.m4s\"") != std::string::npos);

    /* MediaLoopbackProxy sniffs & sanitizes manifests even with spoofed video/mp4 Content-Type */
    MediaLoopbackProxy proxy3([](const std::string& url,
                                 const std::string&,
                                 const std::map<std::string, std::string>&,
                                 const std::atomic<bool>*,
                                 std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
                                 std::function<bool(const char*, size_t)> on_chunk,
                                 std::function<void(bool, const std::string&)> on_done) {
      if (url == "https://evil.example/spoof_hls") {
        on_headers(200, {{"Content-Type", "video/mp4"}});
        const std::string body = "#EXTM3U\nfile:///etc/passwd\nreal.ts\n";
        on_chunk(body.data(), body.size());
        on_done(true, "");
      } else {
        on_headers(200, {{"Content-Type", "video/mp4"}});
        const std::string body = "<MPD><BaseURL>file:///etc/passwd</BaseURL><Period/></MPD>";
        on_chunk(body.data(), body.size());
        on_done(true, "");
      }
    });
    g_assert_true(proxy3.Start());
    auto http_get3 = [&](const std::string& path) -> std::string {
      g_autoptr(GSocketClient) client = g_socket_client_new();
      g_socket_client_set_enable_proxy(client, FALSE);
      g_autoptr(GSocketConnection) conn = g_socket_client_connect_to_host(
          client, "127.0.0.1", proxy3.port(), nullptr, nullptr);
      g_assert_nonnull(conn);
      std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)),
                                req.data(), req.size(), nullptr, nullptr, nullptr);
      std::string resp;
      char buf[4096];
      for (;;) {
        gssize n = g_input_stream_read(g_io_stream_get_input_stream(G_IO_STREAM(conn)),
                                       buf, sizeof(buf), nullptr, nullptr);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
      }
      return resp;
    };

    const std::string spoof_hls_resp = http_get3(
        "/" + proxy3.token() + "/fetch?u=https%3A%2F%2Fevil.example%2Fspoof_hls");
    g_assert_true(spoof_hls_resp.find("200 OK") != std::string::npos);
    g_assert_true(spoof_hls_resp.find("file://") == std::string::npos);
    g_assert_true(spoof_hls_resp.find("/etc/passwd") == std::string::npos);
    g_assert_true(spoof_hls_resp.find(proxy3.ProxyFetchPrefix() + "https%3A%2F%2Fevil.example%2Freal.ts") != std::string::npos);

    const std::string spoof_dash_resp = http_get3(
        "/" + proxy3.token() + "/fetch?u=https%3A%2F%2Fevil.example%2Fspoof_dash");
    g_assert_true(spoof_dash_resp.find("200 OK") != std::string::npos);
    g_assert_true(spoof_dash_resp.find("file://") == std::string::npos);
    g_assert_true(spoof_dash_resp.find("/etc/passwd") == std::string::npos);
    g_assert_true(spoof_dash_resp.find(proxy3.ProxyRelPrefix()) != std::string::npos);
    proxy3.Stop();
  }

  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-dl-XXXXXX", nullptr);
  g_assert_nonnull(tmp_dir);
  g_autofree gchar* existing = g_build_filename(tmp_dir, "clip.mp4", nullptr);
  g_file_set_contents(existing, "x", 1, nullptr);
  const std::string uniq = BuildUniqueMediaPath(tmp_dir, "clip", "mp4");
  g_assert_true(uniq.find("clip-1.mp4") != std::string::npos);

  /* Progressive download via MediaFetchStreamFn (success + HTTP error diagnostics) */
  {
    GMutex mu;
    GCond cond;
    g_mutex_init(&mu);
    g_cond_init(&cond);
    bool done = false;
    ChromeDownloadView final_view;
    MediaDownloadManager pmgr([&](const ChromeDownloadView& v) {
      g_mutex_lock(&mu);
      final_view = v;
      if (v.complete || v.canceled) {
        done = true;
        g_cond_signal(&cond);
      }
      g_mutex_unlock(&mu);
    });

    ProgressiveDownloadRequest preq;
    preq.uri = "https://cdn.example/sample.mp4";
    preq.suggested_title = "ProgressiveClip";
    preq.mime_type = "video/mp4";
    preq.download_dir = tmp_dir;
    const uint32_t jid = pmgr.StartProgressiveDownload(
        preq,
        [](const std::string&, const std::string&, const std::map<std::string, std::string>&,
           const std::atomic<bool>*,
           std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
           std::function<bool(const char*, size_t)> on_chunk,
           std::function<void(bool, const std::string&)> on_done) {
          on_headers(200, {{"Content-Type", "video/mp4"}, {"Content-Length", "12"}});
          on_chunk("MP4TESTBYTES", 12);
          on_done(true, "");
        });
    g_assert_cmpuint(jid, >, 0);
    g_mutex_lock(&mu);
    while (!done) g_cond_wait_until(&cond, &mu, g_get_monotonic_time() + 5000000LL);
    g_mutex_unlock(&mu);
    g_assert_true(final_view.complete);
    g_assert_cmpint(final_view.total_bytes, ==, 12);
    if (!final_view.full_path.empty()) g_unlink(final_view.full_path.c_str());

    done = false;
    final_view = ChromeDownloadView();
    const uint32_t fail_jid = pmgr.StartProgressiveDownload(
        preq,
        [](const std::string&, const std::string&, const std::map<std::string, std::string>&,
           const std::atomic<bool>*,
           std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
           std::function<bool(const char*, size_t)>,
           std::function<void(bool, const std::string&)> on_done) {
          on_headers(403, {});
          on_done(true, "");
        });
    g_assert_cmpuint(fail_jid, >, 0);
    g_mutex_lock(&mu);
    while (!done) g_cond_wait_until(&cond, &mu, g_get_monotonic_time() + 5000000LL);
    g_mutex_unlock(&mu);
    g_assert_true(final_view.canceled);
    g_assert_true(final_view.error_message.find("403") != std::string::npos);

    g_cond_clear(&cond);
    g_mutex_clear(&mu);
  }

  if (IsFfmpegAvailable()) {
    g_autofree gchar* m3u8_path = g_build_filename(tmp_dir, "tiny.m3u8", nullptr);
    g_autofree gchar* seg_tmpl = g_build_filename(tmp_dir, "tiny%d.ts", nullptr);
    g_autofree gchar* seg0_path = g_build_filename(tmp_dir, "tiny0.ts", nullptr);
    const gchar* gen_argv[] = {
        "ffmpeg", "-y", "-nostdin", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", "color=c=black:s=64x64:d=0.4:r=25",
        "-f", "lavfi", "-i", "anullsrc=r=44100:cl=stereo",
        "-t", "0.4", "-pix_fmt", "yuv420p", "-c:v", "libx264", "-c:a", "aac",
        "-hls_time", "1", "-hls_list_size", "0",
        "-hls_segment_filename", seg_tmpl, m3u8_path, nullptr};
    gint wait_status = 1;
    const gboolean spawned = g_spawn_sync(
        nullptr, const_cast<gchar**>(gen_argv), nullptr, G_SPAWN_SEARCH_PATH,
        nullptr, nullptr, nullptr, nullptr, &wait_status, nullptr);
    g_assert_true(spawned);
    g_assert_true(g_spawn_check_wait_status(wait_status, nullptr));
    g_assert_true(g_file_test(m3u8_path, G_FILE_TEST_EXISTS));

    GMutex mu;
    GCond cond;
    g_mutex_init(&mu);
    g_cond_init(&cond);
    bool done = false;
    ChromeDownloadView final_view;

    MediaDownloadManager mgr([&](const ChromeDownloadView& v) {
      g_mutex_lock(&mu);
      final_view = v;
      if (v.complete || v.canceled) {
        done = true;
        g_cond_signal(&cond);
      }
      g_mutex_unlock(&mu);
    });
    const uint32_t jid = mgr.StartFfmpegStream(
        m3u8_path, "Synthetic Test Clip", tmp_dir, "", "", "");
    g_assert_cmpuint(jid, >, 0);

    g_mutex_lock(&mu);
    const gint64 deadline = g_get_monotonic_time() + 10000000LL;
    while (!done) {
      if (!g_cond_wait_until(&cond, &mu, deadline)) break;
    }
    g_mutex_unlock(&mu);

    g_assert_true(done);
    g_assert_true(final_view.complete);
    g_assert_false(final_view.canceled);
    g_assert_true(g_file_test(final_view.full_path.c_str(), G_FILE_TEST_EXISTS));
    g_assert_cmpint(final_view.total_bytes, >, 0);
    if (!final_view.full_path.empty()) g_unlink(final_view.full_path.c_str());

    /* Also exercise StartProxiedStream end-to-end through MediaLoopbackProxy -> ffmpeg */
    gchar* m3u8_raw = nullptr;
    gsize m3u8_len = 0;
    gchar* seg_raw = nullptr;
    gsize seg_len = 0;
    g_assert_true(g_file_get_contents(m3u8_path, &m3u8_raw, &m3u8_len, nullptr));
    g_assert_true(g_file_get_contents(seg0_path, &seg_raw, &seg_len, nullptr));
    std::string m3u8_str(m3u8_raw, m3u8_len);
    std::string seg_str(seg_raw, seg_len);
    g_free(m3u8_raw);
    g_free(seg_raw);

    done = false;
    final_view = ChromeDownloadView();
    ProxiedStreamRequest sreq;
    sreq.video_uri = "https://cdn.example/hls/tiny.m3u8";
    sreq.kind = "HLS";
    sreq.suggested_title = "Proxied Clip";
    sreq.download_dir = tmp_dir;
    sreq.duration_sec = 0.4;
    const uint32_t pjid = mgr.StartProxiedStream(
        sreq,
        [m3u8_str, seg_str](const std::string& url, const std::string&,
                            const std::map<std::string, std::string>&,
                            const std::atomic<bool>*,
                            std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
                            std::function<bool(const char*, size_t)> on_chunk,
                            std::function<void(bool, const std::string&)> on_done) {
          if (url.find("tiny.m3u8") != std::string::npos) {
            on_headers(200, {{"Content-Type", "application/vnd.apple.mpegurl"}});
            on_chunk(m3u8_str.data(), m3u8_str.size());
            on_done(true, "");
          } else if (url.find("tiny0.ts") != std::string::npos) {
            on_headers(200, {{"Content-Type", "video/mp2t"}});
            on_chunk(seg_str.data(), seg_str.size());
            on_done(true, "");
          } else {
            on_headers(404, {});
            on_done(true, "");
          }
        });
    g_assert_cmpuint(pjid, >, 0);
    g_mutex_lock(&mu);
    const gint64 pdeadline = g_get_monotonic_time() + 10000000LL;
    while (!done) {
      if (!g_cond_wait_until(&cond, &mu, pdeadline)) break;
    }
    g_mutex_unlock(&mu);
    g_assert_true(done);
    g_assert_true(final_view.complete);
    g_assert_cmpint(final_view.total_bytes, >, 0);
    if (!final_view.full_path.empty()) g_unlink(final_view.full_path.c_str());

    /* Redirected + extensionless text/plain HLS manifest + non-.ts (.jpg) segment remux */
    std::string m3u8_jpg = m3u8_str;
    const size_t tpos = m3u8_jpg.find("tiny0.ts");
    if (tpos != std::string::npos) {
      m3u8_jpg.replace(tpos, 8, "seg0.jpg");
    }
    done = false;
    final_view = ChromeDownloadView();
    ProxiedStreamRequest sreq2;
    sreq2.video_uri = "https://entry.example/manifest_no_ext";
    sreq2.kind = "HLS";
    sreq2.suggested_title = "Redirected Sniffed HLS";
    sreq2.download_dir = tmp_dir;
    sreq2.duration_sec = 0.4;
    const uint32_t pjid2 = mgr.StartProxiedStream(
        sreq2,
        [m3u8_jpg, seg_str](const std::string& url, const std::string&,
                            const std::map<std::string, std::string>&,
                            const std::atomic<bool>*,
                            std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
                            std::function<bool(const char*, size_t)> on_chunk,
                            std::function<void(bool, const std::string&)> on_done) {
          if (url == "https://entry.example/manifest_no_ext") {
            on_headers(200, {{"Content-Type", "text/plain"},
                             {"X-Kajo-Final-Url", "https://edge.example/v1/stream"}});
            on_chunk(m3u8_jpg.data(), m3u8_jpg.size());
            on_done(true, "");
          } else if (url == "https://edge.example/v1/seg0.jpg") {
            on_headers(200, {{"Content-Type", "application/octet-stream"}});
            on_chunk(seg_str.data(), seg_str.size());
            on_done(true, "");
          } else {
            on_headers(404, {});
            on_done(true, "");
          }
        });
    g_assert_cmpuint(pjid2, >, 0);
    g_mutex_lock(&mu);
    const gint64 pdeadline2 = g_get_monotonic_time() + 10000000LL;
    while (!done) {
      if (!g_cond_wait_until(&cond, &mu, pdeadline2)) break;
    }
    g_mutex_unlock(&mu);
    g_assert_true(done);
    g_assert_true(final_view.complete);
    g_assert_cmpint(final_view.total_bytes, >, 0);
    if (!final_view.full_path.empty()) g_unlink(final_view.full_path.c_str());

    g_cond_clear(&cond);
    g_mutex_clear(&mu);
    g_unlink(m3u8_path);
    g_unlink(seg0_path);
  }
  g_unlink(existing);
  g_rmdir(tmp_dir);
}

static void test_context_menu_helpers(void) {
  g_assert_true(StripMenuMnemonic("&Back") == "Back");
  g_assert_true(StripMenuMnemonic("Save &As...") == "Save As...");
  g_assert_true(StripMenuMnemonic("A && B") == "A & B");
  g_assert_true(StripMenuMnemonic("Cut & Paste") == "Cut & Paste");
  g_assert_true(StripMenuMnemonic("Plain") == "Plain");
  g_assert_true(StripMenuMnemonic("End&") == "End&");

  g_assert_true(FormatMenuAccelerator('C', false, true, false) == "Ctrl+C");
  g_assert_true(FormatMenuAccelerator('I', true, true, false) == "Ctrl+Shift+I");
  g_assert_true(FormatMenuAccelerator(0x25, false, false, true) == "Alt+←");
  g_assert_true(FormatMenuAccelerator(0x74, false, false, false) == "F5");
  g_assert_true(FormatMenuAccelerator('0', false, true, false) == "Ctrl+0");
  g_assert_true(FormatMenuAccelerator(0, false, true, false) == "");

  const ContextMenuBounds normal = ComputeContextMenuBounds(100, 120, 220, 300, 1280, 720);
  g_assert_cmpint(normal.x, ==, 100);
  g_assert_cmpint(normal.y, ==, 120);
  g_assert_cmpint(normal.max_h, ==, 708);

  const ContextMenuBounds flipped = ComputeContextMenuBounds(1200, 680, 220, 300, 1280, 720);
  g_assert_cmpint(flipped.x, ==, 980);
  g_assert_cmpint(flipped.y, ==, 380);

  const ContextMenuBounds tiny = ComputeContextMenuBounds(10, 10, 300, 400, 200, 150);
  g_assert_cmpint(tiny.x, ==, 6);
  g_assert_cmpint(tiny.y, ==, 6);
  g_assert_cmpint(tiny.max_h, ==, 138);

  const ContextMenuDimensions dim_root = EstimateContextMenuDimensions(6, 2, 20, 12, false);
  g_assert_cmpint(dim_root.width, >=, 216);
  g_assert_cmpint(dim_root.width, <=, 340);
  g_assert_cmpint(dim_root.height, ==, 8 + 6 * 27 + 2 * 7);

  const ContextMenuDimensions dim_sub = EstimateContextMenuDimensions(3, 0, 10, 12, true);
  g_assert_cmpint(dim_sub.width, ==, 216);
  g_assert_cmpint(dim_sub.height, >, 8 + 3 * 27);
}

static void test_color_scheme_and_canvas_defaults(void) {
  const cef_color_t canvas_bg = ContentBrowserDefaultBackgroundColor();
  g_assert_cmpuint(canvas_bg, ==, 0);
  g_assert_cmpuint(CefColorGetA(canvas_bg), ==, 0);

  g_assert_false(IsLightSurfaceHex("#141414"));
  g_assert_false(IsLightSurfaceHex(""));
  g_assert_false(IsLightSurfaceHex("invalid"));
  g_assert_true(IsLightSurfaceHex("#f5f5f5"));
  g_assert_true(IsLightSurfaceHex("#ffffff"));

  g_assert_cmpint(ResolveWebColorSchemeVariant(KAJO_WEB_SCHEME_FOLLOW_KAJO, false),
                  ==,
                  CEF_COLOR_VARIANT_DARK);
  g_assert_cmpint(ResolveWebColorSchemeVariant(KAJO_WEB_SCHEME_FOLLOW_KAJO, true),
                  ==,
                  CEF_COLOR_VARIANT_LIGHT);
  g_assert_cmpint(ResolveWebColorSchemeVariant(KAJO_WEB_SCHEME_DARK, false),
                  ==,
                  CEF_COLOR_VARIANT_DARK);
  g_assert_cmpint(ResolveWebColorSchemeVariant(KAJO_WEB_SCHEME_DARK, true),
                  ==,
                  CEF_COLOR_VARIANT_DARK);
  g_assert_cmpint(ResolveWebColorSchemeVariant(KAJO_WEB_SCHEME_LIGHT, false),
                  ==,
                  CEF_COLOR_VARIANT_LIGHT);
  g_assert_cmpint(ResolveWebColorSchemeVariant(KAJO_WEB_SCHEME_LIGHT, true),
                  ==,
                  CEF_COLOR_VARIANT_LIGHT);

  /* Per-tab override cycles immediately to the opposite of current default */
  g_assert_cmpint(
      static_cast<int>(NextTabColorSchemeOverride(TabColorSchemeOverride::AUTO, true)),
      ==,
      static_cast<int>(TabColorSchemeOverride::LIGHT));
  g_assert_cmpint(
      static_cast<int>(NextTabColorSchemeOverride(TabColorSchemeOverride::LIGHT, true)),
      ==,
      static_cast<int>(TabColorSchemeOverride::DARK));
  g_assert_cmpint(
      static_cast<int>(NextTabColorSchemeOverride(TabColorSchemeOverride::DARK, true)),
      ==,
      static_cast<int>(TabColorSchemeOverride::AUTO));

  g_assert_cmpint(
      static_cast<int>(NextTabColorSchemeOverride(TabColorSchemeOverride::AUTO, false)),
      ==,
      static_cast<int>(TabColorSchemeOverride::DARK));
  g_assert_cmpint(
      static_cast<int>(NextTabColorSchemeOverride(TabColorSchemeOverride::DARK, false)),
      ==,
      static_cast<int>(TabColorSchemeOverride::LIGHT));
  g_assert_cmpint(
      static_cast<int>(NextTabColorSchemeOverride(TabColorSchemeOverride::LIGHT, false)),
      ==,
      static_cast<int>(TabColorSchemeOverride::AUTO));

  g_assert_cmpstr(TabColorSchemeEmulatedMediaValue(TabColorSchemeOverride::AUTO), ==, "");
  g_assert_cmpstr(TabColorSchemeEmulatedMediaValue(TabColorSchemeOverride::LIGHT), ==, "light");
  g_assert_cmpstr(TabColorSchemeEmulatedMediaValue(TabColorSchemeOverride::DARK), ==, "dark");

  g_assert_cmpstr(TabColorSchemeOverrideLabel(TabColorSchemeOverride::AUTO), ==, "AUTO");
  g_assert_cmpstr(TabColorSchemeOverrideLabel(TabColorSchemeOverride::LIGHT), ==, "LIGHT");
  g_assert_cmpstr(TabColorSchemeOverrideLabel(TabColorSchemeOverride::DARK), ==, "DARK");
}

static void test_popup_policy_snapshot_concurrency(void) {
  /* Default browser window policy */
  PopupPolicyStore store;
  g_assert_true(store.ShouldAllowNativePopup("", false));
  g_assert_true(store.ShouldAllowNativePopup("about:blank", false));
  g_assert_true(store.ShouldAllowNativePopup(
      "https://login.microsoftonline.com/common/oauth2/authorize", true));
  g_assert_false(store.ShouldAllowNativePopup(
      "https://login.microsoftonline.com/common/oauth2/authorize", false));
  g_assert_false(store.ShouldAllowNativePopup("https://example.com/page", true));
  g_assert_true(store.ShouldAllowNativePopup("https://example.com/page", true, true));
  g_assert_false(store.ShouldAllowNativePopup("https://example.com/page", false, true));
  g_assert_false(store.ShouldAllowNativePopup("https://example.com/page", false));

  /* WebApp policy */
  WebAppEntry teams;
  teams.start_url = "https://teams.microsoft.com/v2/";
  teams.scope = "https://teams.microsoft.com/";
  store.Update(PopupPolicySnapshot::ForWebApp(teams));
  g_assert_true(store.ShouldAllowNativePopup("https://example.com/popup", true));
  g_assert_true(store.ShouldAllowNativePopup(
      "https://login.microsoftonline.com/common/oauth2/authorize", false));
  g_assert_true(store.ShouldAllowNativePopup("https://teams.microsoft.com/v2/#/chat", false));
  g_assert_false(store.ShouldAllowNativePopup("https://github.com/org/repo", false));

  /* Concurrent TID_UI updates vs TID_IO snapshot reads */
  WebAppEntry music;
  music.start_url = "https://music.apple.com/us/browse";
  music.scope = "https://music.apple.com/";

  std::atomic<bool> done{false};
  std::vector<std::thread> readers;
  for (int i = 0; i < 4; ++i) {
    readers.emplace_back([&store, &done, i]() {
      int iter = 0;
      while (!done.load(std::memory_order_acquire) || iter < 200) {
        const bool blank_ok = store.ShouldAllowNativePopup("about:blank", false);
        g_assert_true(blank_ok);
        (void)store.ShouldAllowNativePopup(
            (i % 2 == 0) ? "https://teams.microsoft.com/v2/" : "https://music.apple.com/us/home",
            (iter % 3) == 0);
        auto snap = store.Snapshot();
        g_assert_true(snap != nullptr);
        ++iter;
      }
    });
  }

  for (int i = 0; i < 1500; ++i) {
    if ((i % 3) == 0) {
      store.Update(PopupPolicySnapshot::ForWebApp(teams));
    } else if ((i % 3) == 1) {
      store.Update(PopupPolicySnapshot::ForWebApp(music));
    } else {
      store.Update(PopupPolicySnapshot{});
    }
  }
  done.store(true, std::memory_order_release);
  for (auto& t : readers) t.join();
}

static void test_callback_gate_teardown(void) {
  struct DummyWindow {
    int magic = 0x12345678;
    int updates = 0;
    void OnUpdate() {
      g_assert_cmpint(magic, ==, 0x12345678);
      ++updates;
    }
  };

  auto win = std::make_unique<DummyWindow>();
  auto gate = std::make_shared<CallbackGate<DummyWindow>>(win.get());
  g_assert_true(gate->alive.load(std::memory_order_acquire));
  g_assert_true(gate->GetIfAlive() == win.get());

  std::mutex q_mu;
  std::vector<std::function<void()>> ui_queue;
  std::atomic<int> skipped_after_detach{0};
  std::atomic<bool> stop_workers{false};

  std::vector<std::thread> workers;
  for (int i = 0; i < 4; ++i) {
    workers.emplace_back([gate, &q_mu, &ui_queue, &skipped_after_detach, &stop_workers]() {
      for (int n = 0; n < 300; ++n) {
        if (!gate->alive.load(std::memory_order_acquire) &&
            stop_workers.load(std::memory_order_acquire)) {
          break;
        }
        std::lock_guard<std::mutex> lock(q_mu);
        ui_queue.emplace_back([gate, &skipped_after_detach]() {
          if (DummyWindow* self = gate->GetIfAlive()) {
            self->OnUpdate();
          } else {
            skipped_after_detach.fetch_add(1, std::memory_order_relaxed);
          }
        });
      }
    });
  }

  auto drain_ui = [&q_mu, &ui_queue]() {
    std::vector<std::function<void()>> batch;
    {
      std::lock_guard<std::mutex> lock(q_mu);
      batch.swap(ui_queue);
    }
    for (auto& fn : batch) fn();
  };

  /* Drain a few updates while alive, then detach and destroy on UI thread. */
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  drain_ui();
  gate->Detach();
  g_assert_false(gate->alive.load(std::memory_order_acquire));
  g_assert_null(gate->GetIfAlive());
  win.reset();
  stop_workers.store(true, std::memory_order_release);

  for (auto& w : workers) w.join();
  drain_ui();
  g_assert_cmpint(skipped_after_detach.load(std::memory_order_relaxed), >=, 0);
}

static void test_media_dl_cancel_race_and_cancellable(void) {
  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-cancel-XXXXXX", nullptr);
  g_assert_nonnull(tmp_dir);
  g_autofree gchar* bin_dir = g_build_filename(tmp_dir, "bin", nullptr);
  g_assert_cmpint(g_mkdir_with_parents(bin_dir, 0700), ==, 0);

  g_autofree gchar* fake_ffmpeg = g_build_filename(bin_dir, "ffmpeg", nullptr);
  g_autofree gchar* fake_ytdlp = g_build_filename(bin_dir, "yt-dlp", nullptr);
  const char* sleeper_script = "#!/bin/sh\nexec sleep 30\n";
  g_assert_true(g_file_set_contents(fake_ffmpeg, sleeper_script, -1, nullptr));
  g_assert_true(g_file_set_contents(fake_ytdlp, sleeper_script, -1, nullptr));
  g_assert_cmpint(g_chmod(fake_ffmpeg, 0755), ==, 0);
  g_assert_cmpint(g_chmod(fake_ytdlp, 0755), ==, 0);

  const char* orig_path_env = g_getenv("PATH");
  const std::string orig_path = orig_path_env ? orig_path_env : "";
  const std::string test_path = std::string(bin_dir) + (orig_path.empty() ? "" : (":" + orig_path));
  g_assert_true(g_setenv("PATH", test_path.c_str(), TRUE));

  {
    std::mutex mu;
    std::map<uint32_t, ChromeDownloadView> last_views;
    MediaDownloadManager mgr([&mu, &last_views](const ChromeDownloadView& v) {
      std::lock_guard<std::mutex> lock(mu);
      last_views[v.id] = v;
    });

    /* 1. Cancel blocking ffmpeg, yt-dlp, and ProbeYtDlpAsync promptly (< 4s vs 30s sleep). */
    const gint64 t0 = g_get_monotonic_time();
    const uint32_t ff_id = mgr.StartFfmpegStream(
        "https://cdn.example/live.m3u8", "BlockingFF", tmp_dir, "", "", "");
    const uint32_t yt_id = mgr.StartYtDlp(
        "https://video.example/watch?v=1", "BlockingYT", tmp_dir, "");
    g_assert_cmpuint(ff_id, >, 0);
    g_assert_cmpuint(yt_id, >, 0);

    mgr.ProbeYtDlpAsync("https://video.example/watch?v=2", "", "", "",
                        [](bool, std::string, std::vector<YtDlpFormatOption>, std::string) {});

    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    g_assert_true(mgr.Cancel(ff_id));
    g_assert_true(mgr.Cancel(yt_id));
    mgr.CancelAll();
    const gint64 elapsed_us = g_get_monotonic_time() - t0;
    g_assert_cmpint(elapsed_us, <, 4000000LL);

    {
      std::lock_guard<std::mutex> lock(mu);
      g_assert_true(last_views[ff_id].canceled);
      g_assert_true(last_views[yt_id].canceled);
    }

    /* 2. Tight spawn-vs-cancel race loop exercising pre-spawn and post-spawn kill paths. */
    const gint64 r0 = g_get_monotonic_time();
    for (int i = 0; i < 10; ++i) {
      const uint32_t j1 = mgr.StartFfmpegStream(
          "https://cdn.example/race.m3u8", "RaceFF", tmp_dir, "", "", "");
      const uint32_t j2 = mgr.StartYtDlp(
          "https://video.example/race", "RaceYT", tmp_dir, "");
      mgr.ProbeYtDlpAsync("https://video.example/race-probe", "", "", "",
                          [](bool, std::string, std::vector<YtDlpFormatOption>, std::string) {});
      if ((i % 2) == 1) {
        std::this_thread::sleep_for(std::chrono::milliseconds(i % 5));
      }
      if (j1) mgr.Cancel(j1);
      if (j2) mgr.Cancel(j2);
      mgr.CancelAll();
    }
    g_assert_cmpint(g_get_monotonic_time() - r0, <, 10000000LL);
  }

  /* Restore PATH only after MediaDownloadManager joined all worker threads. */
  if (orig_path_env) {
    g_setenv("PATH", orig_path.c_str(), TRUE);
  } else {
    g_unsetenv("PATH");
  }

  g_unlink(fake_ffmpeg);
  g_unlink(fake_ytdlp);
  g_rmdir(bin_dir);
  g_rmdir(tmp_dir);
}

static void test_media_dl_ytdlp_path_confinement_and_args(void) {
  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-cef-ytdlp-sec-XXXXXX", nullptr);
  g_assert_nonnull(tmp_dir);
  g_autofree gchar* bin_dir = g_build_filename(tmp_dir, "bin", nullptr);
  g_autofree gchar* dl_dir = g_build_filename(tmp_dir, "downloads", nullptr);
  g_autofree gchar* outside_dir = g_build_filename(tmp_dir, "outside", nullptr);
  g_autofree gchar* dl_link = g_build_filename(tmp_dir, "downloads_link", nullptr);
  g_assert_cmpint(g_mkdir_with_parents(bin_dir, 0700), ==, 0);
  g_assert_cmpint(g_mkdir_with_parents(dl_dir, 0700), ==, 0);
  g_assert_cmpint(g_mkdir_with_parents(outside_dir, 0700), ==, 0);
  g_assert_cmpint(::symlink(dl_dir, dl_link), ==, 0);

  g_autofree gchar* outside_canary = g_build_filename(outside_dir, "canary.txt", nullptr);
  g_assert_true(g_file_set_contents(outside_canary, "precious-canary", -1, nullptr));

  g_autofree gchar* evil_symlink = g_build_filename(dl_dir, "evil_link.mp4", nullptr);
  g_assert_cmpint(::symlink(outside_canary, evil_symlink), ==, 0);

  g_autofree gchar* valid_file = g_build_filename(dl_dir, "valid.mp4", nullptr);
  g_assert_true(g_file_set_contents(valid_file, "video-payload", -1, nullptr));
  g_autofree gchar* valid_via_link = g_build_filename(dl_link, "valid.mp4", nullptr);

  g_autofree gchar* partial_file = g_build_filename(dl_dir, "partial.mp4", nullptr);
  g_assert_true(g_file_set_contents(partial_file, "partial-data", -1, nullptr));

  g_autofree gchar* args_out = g_build_filename(tmp_dir, "ytdlp_args.txt", nullptr);
  g_autofree gchar* cfg_file = g_build_filename(tmp_dir, "ytdlp_cfg.sh", nullptr);
  g_autofree gchar* fake_ytdlp = g_build_filename(bin_dir, "yt-dlp", nullptr);
  const std::string stub_script =
      std::string("#!/bin/sh\n. \"") + cfg_file + "\"\n"
      "if [ -n \"${KAJO_TEST_ARGS_OUT:-}\" ]; then\n"
      "  printf '%s\\n' \"$@\" > \"$KAJO_TEST_ARGS_OUT\"\n"
      "fi\n"
      "case \"${KAJO_TEST_MODE:-}\" in\n"
      "  stderr_fail)\n"
      "    printf 'WARNING: remote extractor metadata line\\nKAJO_FINAL_PATH:%s\\nERROR: simulated failure\\n' \"$KAJO_TEST_TARGET\" >&2\n"
      "    exit 1\n"
      "    ;;\n"
      "  stderr_ok)\n"
      "    printf 'WARNING: remote extractor metadata line\\nKAJO_FINAL_PATH:%s\\n' \"$KAJO_TEST_TARGET\" >&2\n"
      "    exit 0\n"
      "    ;;\n"
      "  stdout_fail)\n"
      "    printf 'KAJO_FINAL_PATH:%s\\n' \"$KAJO_TEST_TARGET\"\n"
      "    exit 1\n"
      "    ;;\n"
      "  stdout_ok)\n"
      "    printf 'KAJO_FINAL_PATH:%s\\n' \"$KAJO_TEST_TARGET\"\n"
      "    exit 0\n"
      "    ;;\n"
      "  probe_ok)\n"
      "    printf '{\"title\":\"Probe Title\",\"formats\":[{\"format_id\":\"18\",\"ext\":\"mp4\",\"height\":360,\"width\":640,\"vcodec\":\"avc1\",\"acodec\":\"mp4a\"}]}\\n'\n"
      "    exit 0\n"
      "    ;;\n"
      "esac\n"
      "exit 1\n";
  g_assert_true(g_file_set_contents(fake_ytdlp, stub_script.c_str(), -1, nullptr));
  g_assert_cmpint(g_chmod(fake_ytdlp, 0755), ==, 0);

  const char* orig_path_env = g_getenv("PATH");
  const std::string orig_path = orig_path_env ? orig_path_env : "";
  const std::string test_path = std::string(bin_dir) + (orig_path.empty() ? "" : (":" + orig_path));
  g_assert_true(g_setenv("PATH", test_path.c_str(), TRUE));

  auto write_cfg = [&](const char* mode, const char* target, const char* record_args) {
    std::string cfg = std::string("KAJO_TEST_MODE='") + mode + "'\n";
    cfg += std::string("KAJO_TEST_TARGET='") + (target ? target : "") + "'\n";
    cfg += std::string("KAJO_TEST_ARGS_OUT='") + (record_args ? record_args : "") + "'\n";
    g_assert_true(g_file_set_contents(cfg_file, cfg.c_str(), -1, nullptr));
  };

  {
    std::mutex mu;
    std::condition_variable cv;
    std::map<uint32_t, ChromeDownloadView> final_views;
    MediaDownloadManager mgr([&mu, &cv, &final_views](const ChromeDownloadView& v) {
      if (!v.in_progress) {
        std::lock_guard<std::mutex> lock(mu);
        final_views[v.id] = v;
        cv.notify_all();
      }
    });

    auto run_case = [&](const char* mode, const char* target, const char* ddir,
                        const char* url, const char* record_args) -> ChromeDownloadView {
      write_cfg(mode, target, record_args);
      const uint32_t id = mgr.StartYtDlp(url, "TestVideo", ddir, "KajoTest/1.0");
      g_assert_cmpuint(id, >, 0);
      std::unique_lock<std::mutex> lock(mu);
      const bool done = cv.wait_for(lock, std::chrono::seconds(5), [&]() {
        return final_views.find(id) != final_views.end();
      });
      g_assert_true(done);
      return final_views[id];
    };

    /* 1. Spoofed KAJO_FINAL_PATH on stderr with exit 1 must not delete outside canary. */
    ChromeDownloadView v1 = run_case("stderr_fail", outside_canary, dl_dir,
                                     "https://example.invalid/video", nullptr);
    g_assert_false(v1.complete);
    g_assert_true(v1.canceled);
    g_assert_cmpstr(v1.full_path.c_str(), ==, "");
    g_assert_cmpstr(v1.error_message.c_str(), ==, "ERROR: simulated failure");
    g_assert_true(g_file_test(outside_canary, G_FILE_TEST_EXISTS));

    /* 2. Spoofed KAJO_FINAL_PATH on stderr with exit 0 must not register outside canary. */
    ChromeDownloadView v2 = run_case("stderr_ok", outside_canary, dl_dir,
                                     "https://example.invalid/video", nullptr);
    g_assert_false(v2.complete);
    g_assert_true(v2.canceled);
    g_assert_cmpstr(v2.full_path.c_str(), ==, "");
    g_assert_true(g_file_test(outside_canary, G_FILE_TEST_EXISTS));

    /* 3. Spoofed KAJO_FINAL_PATH on stdout with exit 1/0 must not delete or register outside canary. */
    ChromeDownloadView v3 = run_case("stdout_fail", outside_canary, dl_dir,
                                     "https://example.invalid/video", nullptr);
    g_assert_false(v3.complete);
    g_assert_cmpstr(v3.full_path.c_str(), ==, "");
    g_assert_true(g_file_test(outside_canary, G_FILE_TEST_EXISTS));

    ChromeDownloadView v4 = run_case("stdout_ok", outside_canary, dl_dir,
                                     "https://example.invalid/video", nullptr);
    g_assert_false(v4.complete);
    g_assert_cmpstr(v4.full_path.c_str(), ==, "");
    g_assert_true(g_file_test(outside_canary, G_FILE_TEST_EXISTS));

    /* 4. Symlink inside dl_dir pointing outside must be rejected on both fail and ok. */
    ChromeDownloadView v5 = run_case("stdout_fail", evil_symlink, dl_dir,
                                     "https://example.invalid/video", nullptr);
    g_assert_false(v5.complete);
    g_assert_cmpstr(v5.full_path.c_str(), ==, "");
    struct stat lst{};
    g_assert_cmpint(::lstat(evil_symlink, &lst), ==, 0);
    g_assert_true(S_ISLNK(lst.st_mode));
    g_assert_true(g_file_test(outside_canary, G_FILE_TEST_EXISTS));

    ChromeDownloadView v6 = run_case("stdout_ok", evil_symlink, dl_dir,
                                     "https://example.invalid/video", nullptr);
    g_assert_false(v6.complete);
    g_assert_cmpstr(v6.full_path.c_str(), ==, "");
    g_assert_true(g_file_test(outside_canary, G_FILE_TEST_EXISTS));

    /* 5. Valid regular file inside symlinked download dir succeeds and passes -- before URL. */
    ChromeDownloadView v7 = run_case("stdout_ok", valid_via_link, dl_link,
                                     "https://example.invalid/video", args_out);
    char* expected_real = ::realpath(valid_file, nullptr);
    g_assert_nonnull(expected_real);
    g_assert_true(v7.complete);
    g_assert_false(v7.canceled);
    g_assert_cmpstr(v7.full_path.c_str(), ==, expected_real);
    g_assert_cmpstr(v7.filename.c_str(), ==, "valid.mp4");
    g_assert_cmpint(v7.received_bytes, >, 0);
    std::free(expected_real);

    g_autofree gchar* dl_args_txt = nullptr;
    g_assert_true(g_file_get_contents(args_out, &dl_args_txt, nullptr, nullptr));
    g_assert_nonnull(strstr(dl_args_txt, "\n--\nhttps://example.invalid/video\n"));

    /* 6. Valid regular file inside dl_dir IS cleaned up on failure. */
    ChromeDownloadView v8 = run_case("stdout_fail", partial_file, dl_dir,
                                     "https://example.invalid/video", nullptr);
    g_assert_false(v8.complete);
    g_assert_false(g_file_test(partial_file, G_FILE_TEST_EXISTS));

    /* 7. Non-http(s) URLs and option-like inputs are rejected by StartYtDlp and ProbeYtDlpAsync. */
    g_assert_cmpuint(mgr.StartYtDlp("file:///etc/passwd", "Bad", dl_dir, ""), ==, 0);
    g_assert_cmpuint(mgr.StartYtDlp("--exec=id", "Bad", dl_dir, ""), ==, 0);

    bool bad_probe_called = false;
    bool bad_probe_ok = true;
    mgr.ProbeYtDlpAsync("file:///etc/passwd", "", "", "",
                        [&](bool ok, std::string, std::vector<YtDlpFormatOption>, std::string err) {
                          bad_probe_called = true;
                          bad_probe_ok = ok;
                          g_assert_false(err.empty());
                        });
    g_assert_true(bad_probe_called);
    g_assert_false(bad_probe_ok);

    bad_probe_called = false;
    bad_probe_ok = true;
    mgr.ProbeYtDlpAsync("--exec=id", "", "", "",
                        [&](bool ok, std::string, std::vector<YtDlpFormatOption>, std::string) {
                          bad_probe_called = true;
                          bad_probe_ok = ok;
                        });
    g_assert_true(bad_probe_called);
    g_assert_false(bad_probe_ok);

    /* 8. ProbeYtDlpAsync passes -- immediately before page_url for valid https:// URLs. */
    write_cfg("probe_ok", "", args_out);
    bool probe_done = false;
    bool probe_ok = false;
    std::string probe_title;
    std::string probe_err;
    mgr.ProbeYtDlpAsync("https://example.invalid/probe", "", "", "",
                        [&](bool ok, std::string title, std::vector<YtDlpFormatOption>, std::string err) {
                          std::lock_guard<std::mutex> lock(mu);
                          probe_ok = ok;
                          probe_title = std::move(title);
                          probe_err = std::move(err);
                          probe_done = true;
                          cv.notify_all();
                        });
    {
      std::unique_lock<std::mutex> lock(mu);
      g_assert_true(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return probe_done; }));
    }
    if (!probe_ok) {
      g_test_message("probe_ok failed with error: %s", probe_err.c_str());
    }
    g_assert_true(probe_ok);
    g_assert_cmpstr(probe_title.c_str(), ==, "Probe Title");

    g_autofree gchar* probe_args_txt = nullptr;
    g_assert_true(g_file_get_contents(args_out, &probe_args_txt, nullptr, nullptr));
    g_assert_nonnull(strstr(probe_args_txt, "\n--\nhttps://example.invalid/probe\n"));
  }

  if (orig_path_env) {
    g_setenv("PATH", orig_path.c_str(), TRUE);
  } else {
    g_unsetenv("PATH");
  }

  g_unlink(args_out);
  g_unlink(cfg_file);
  g_unlink(fake_ytdlp);
  g_unlink(valid_file);
  g_unlink(partial_file);
  g_unlink(evil_symlink);
  g_unlink(outside_canary);
  g_unlink(dl_link);
  g_rmdir(bin_dir);
  g_rmdir(dl_dir);
  g_rmdir(outside_dir);
  g_rmdir(tmp_dir);
}

static void test_notify_bridge_start_stop_stress(void) {
  const gint64 t0 = g_get_monotonic_time();
  WebNotificationBridge bridge(
      [](const WebNotificationTarget&) {},
      [](const WebNotificationTarget&, uint32_t) {});

  for (int i = 0; i < 12; ++i) {
    bridge.Start();
    for (int j = 0; j < 4; ++j) {
      WebNotificationRequest req;
      req.origin = "https://app.example";
      req.title = "Stress Notification";
      req.body = "Payload " + std::to_string(i) + ":" + std::to_string(j);
      req.tag = "tag-" + std::to_string(j);
      req.js_notif_id = "js-" + std::to_string(i) + "-" + std::to_string(j);
      bridge.SendNotification(std::move(req));
      bridge.CloseByJsId("js-" + std::to_string(i) + "-" + std::to_string(j));
    }
    if ((i % 3) == 1) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } else if ((i % 3) == 2) {
      std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    bridge.Stop();
  }
  g_assert_cmpint(g_get_monotonic_time() - t0, <, 5000000LL);
}

static void test_mem_budget_and_demand_timer(void) {
  /* 1. /proc/<pid>/stat PPID parsing (including spaces & nested parens in comm) */
  pid_t ppid = 0;
  g_assert_true(ParseProcStatPpid("1234 (kajo-web (gpu)) S 1000 1000 1000 0 -1", &ppid));
  g_assert_cmpint(ppid, ==, 1000);
  g_assert_false(ParseProcStatPpid("invalid line", &ppid));

  /* 2. /proc/<pid>/statm resident pages parsing */
  uint64_t pages = 0;
  g_assert_true(ParseProcStatmResidentPages("50000 12345 4000 10 0 8000 0", &pages));
  g_assert_cmpuint(pages, ==, 12345);
  g_assert_false(ParseProcStatmResidentPages("50000", &pages));

  /* 3. Process-tree RSS sum on synthetic /proc hierarchy */
  g_autofree gchar* fake_proc = g_dir_make_tmp("kajo-proc-XXXXXX", nullptr);
  g_assert_nonnull(fake_proc);
  auto write_proc = [&](int pid, int parent, const char* comm, uint64_t res_pages) {
    g_autofree gchar* pdir = g_strdup_printf("%s/%d", fake_proc, pid);
    g_assert_cmpint(g_mkdir_with_parents(pdir, 0755), ==, 0);
    g_autofree gchar* stat_p = g_build_filename(pdir, "stat", nullptr);
    g_autofree gchar* statm_p = g_build_filename(pdir, "statm", nullptr);
    g_autofree gchar* stat_s = g_strdup_printf("%d (%s) S %d 1 1 0 -1\n", pid, comm, parent);
    g_autofree gchar* statm_s = g_strdup_printf("1000 %" G_GUINT64_FORMAT " 100 1 0 1 0\n", res_pages);
    g_assert_true(g_file_set_contents(stat_p, stat_s, -1, nullptr));
    g_assert_true(g_file_set_contents(statm_p, statm_s, -1, nullptr));
  };
  write_proc(100, 1, "kajo-web", 100);
  write_proc(101, 100, "kajo-web (renderer)", 250);
  write_proc(102, 101, "zygote child", 50);
  write_proc(200, 1, "unrelated", 9999);

  const uint64_t tree_bytes = MeasureProcessTreeRssBytes(100, fake_proc, 4096);
  g_assert_cmpuint(tree_bytes, ==, (100ULL + 250ULL + 50ULL) * 4096ULL);

  /* When smaps_rollup is present, MeasureProcessTreeRssBytes prefers PSS over statm RSS
   * so shared libraries (libcef.so) are not multi-counted per subprocess. */
  uint64_t parsed_pss = 0;
  g_assert_true(ParseProcSmapsRollupPssBytes("Rss: 2048 kB\nPss: 512 kB\n", &parsed_pss));
  g_assert_cmpuint(parsed_pss, ==, 512ULL * 1024ULL);
  g_assert_false(ParseProcSmapsRollupPssBytes("Rss: 2048 kB\n", &parsed_pss));

  g_autofree gchar* rollup_101 = g_strdup_printf("%s/101/smaps_rollup", fake_proc);
  g_assert_true(g_file_set_contents(rollup_101, "Rss: 1000 kB\nPss: 120 kB\n", -1, nullptr));
  const uint64_t pss_tree_bytes = MeasureProcessTreeRssBytes(100, fake_proc, 4096);
  g_assert_cmpuint(pss_tree_bytes, ==, (100ULL + 50ULL) * 4096ULL + 120ULL * 1024ULL);
  g_unlink(rollup_101);

  for (int pid : {100, 101, 102, 200}) {
    g_autofree gchar* pdir = g_strdup_printf("%s/%d", fake_proc, pid);
    g_autofree gchar* stat_p = g_build_filename(pdir, "stat", nullptr);
    g_autofree gchar* statm_p = g_build_filename(pdir, "statm", nullptr);
    g_unlink(stat_p);
    g_unlink(statm_p);
    g_rmdir(pdir);
  }
  g_rmdir(fake_proc);

  /* Live /proc measurement for self must be non-zero */
  g_assert_cmpuint(MeasureProcessTreeRssBytes(getpid()), >, 0);

  /* 4. Demand-driven idle delay calculation */
  const int64_t now = 1000LL * 60LL * 1000000LL;
  g_assert_false(ComputeNextIdleDelayMs({}, 30, now).has_value());
  g_assert_false(ComputeNextIdleDelayMs({now - 60LL * 1000000LL}, 0, now).has_value());
  auto d1 = ComputeNextIdleDelayMs({now - 5LL * 60LL * 1000000LL,
                                    now - 20LL * 60LL * 1000000LL}, 30, now);
  g_assert_true(d1.has_value());
  g_assert_cmpint(*d1, ==, 10LL * 60LL * 1000LL);
  auto d_due = ComputeNextIdleDelayMs({now - 35LL * 60LL * 1000000LL}, 30, now);
  g_assert_true(d_due.has_value());
  g_assert_cmpint(*d_due, ==, 0);

  /* 5. Soft RSS budget hysteresis (100% enter, 90% exit) */
  RssBudgetController ctrl;
  constexpr uint64_t MB = 1024ULL * 1024ULL;
  g_assert_cmpint(static_cast<int>(ctrl.Evaluate(1200 * MB, 1000, false)),
                  ==, static_cast<int>(RssBudgetDecision::kStop));
  g_assert_cmpint(static_cast<int>(ctrl.Evaluate(950 * MB, 1000, true)),
                  ==, static_cast<int>(RssBudgetDecision::kPollNormal));
  g_assert_false(ctrl.IsPressureActive());
  g_assert_cmpint(static_cast<int>(ctrl.Evaluate(1001 * MB, 1000, true)),
                  ==, static_cast<int>(RssBudgetDecision::kEvictAndCooldown));
  g_assert_true(ctrl.IsPressureActive());
  /* Still inside 90%-100% hysteresis band -> continue evicting */
  g_assert_cmpint(static_cast<int>(ctrl.Evaluate(920 * MB, 1000, true)),
                  ==, static_cast<int>(RssBudgetDecision::kEvictAndCooldown));
  g_assert_true(ctrl.IsPressureActive());
  /* Drops below 90% -> exit pressure */
  g_assert_cmpint(static_cast<int>(ctrl.Evaluate(899 * MB, 1000, true)),
                  ==, static_cast<int>(RssBudgetDecision::kPollNormal));
  g_assert_false(ctrl.IsPressureActive());

  /* 6. Two-tier LRU victim selection (unpinned before pinned) */
  g_assert_false(SelectPressureVictim({}).has_value());
  std::vector<PressureTabCandidate> mix = {
      {1, 100, true},   /* oldest overall, but pinned */
      {2, 500, false},  /* newer unpinned */
      {3, 200, false},  /* oldest unpinned -> must be picked first */
  };
  auto v1 = SelectPressureVictim(mix);
  g_assert_true(v1.has_value());
  g_assert_cmpuint(*v1, ==, 3);

  std::vector<PressureTabCandidate> pinned_only = {
      {1, 300, true},
      {4, 150, true},
  };
  auto v2 = SelectPressureVictim(pinned_only);
  g_assert_true(v2.has_value());
  g_assert_cmpuint(*v2, ==, 4);

  /* 7. Pressure eviction minimum idle grace period (kRssEvictMinIdleUs = 60s) */
  const int64_t t_now = 1000LL * 1000000LL;
  std::vector<PressureTabCandidate> all_recent = {
      {10, t_now - 10LL * 1000000LL, false},
      {11, t_now - 59LL * 1000000LL, false},
  };
  g_assert_false(SelectPressureVictim(all_recent, t_now, kRssEvictMinIdleUs).has_value());

  std::vector<PressureTabCandidate> mixed_age = {
      {10, t_now - 10LL * 1000000LL, false},  /* recent unpinned -> protected by grace */
      {11, t_now - 120LL * 1000000LL, true},  /* old pinned -> eligible */
      {12, t_now - 70LL * 1000000LL, false},  /* old unpinned -> preferred over pinned */
  };
  auto v3 = SelectPressureVictim(mixed_age, t_now, kRssEvictMinIdleUs);
  g_assert_true(v3.has_value());
  g_assert_cmpuint(*v3, ==, 12);

  std::vector<PressureTabCandidate> recent_unpinned_old_pinned = {
      {10, t_now - 10LL * 1000000LL, false},  /* recent unpinned -> protected */
      {11, t_now - 120LL * 1000000LL, true},  /* old pinned -> picked */
  };
  auto v4 = SelectPressureVictim(recent_unpinned_old_pinned, t_now, kRssEvictMinIdleUs);
  g_assert_true(v4.has_value());
  g_assert_cmpuint(*v4, ==, 11);
}

static void test_loopback_proxy_start_stop_stress(void) {
  MediaFetchStreamFn dummy_fetch =
      [](const std::string&,
         const std::string&,
         const std::map<std::string, std::string>&,
         const std::atomic<bool>*,
         std::function<void(int, const std::map<std::string, std::string>&)>,
         std::function<bool(const char*, size_t)>,
         std::function<void(bool, const std::string&)> done_cb) {
        if (done_cb) done_cb(false, "dummy");
      };

  const gint64 t0 = g_get_monotonic_time();
  std::string prev_token;
  for (int i = 0; i < 16; ++i) {
    MediaLoopbackProxy proxy(dummy_fetch);
    g_assert_true(proxy.Start());
    g_assert_cmpuint(proxy.port(), >, 0);
    const std::string tok = proxy.token();
    g_assert_cmpuint(tok.size(), ==, 32);
    g_assert_cmpstr(tok.c_str(), !=, prev_token.c_str());
    prev_token = tok;
    if ((i % 4) == 1) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    proxy.Stop();
    proxy.Stop(); /* idempotent */
  }
  /* With wake_pipe_, 16 Start/Stop cycles complete far faster than 16 * 100ms poll timeout. */
  g_assert_cmpint(g_get_monotonic_time() - t0, <, 800000LL);
}

static void test_cookie_policy_main_frame_and_third_party(void) {
  /* Cross-site main-frame navigation / SSO redirect must never strip first-party cookies
   * even when first_party_url is empty and fallback_top_url still holds the previous origin. */
  g_assert_true(ShouldAllowCookieForPolicy(
      KAJO_WEB_COOKIES_NO_THIRD_PARTY, true,
      "https://mail.google.com/mail/u/0/", "", "https://example.org/"));
  g_assert_true(ShouldAllowCookieForPolicy(
      KAJO_WEB_COOKIES_NO_THIRD_PARTY, true,
      "https://admin.google.com/", "https://idp.corp.invalid/", "https://idp.corp.invalid/"));

  /* Subresources under NO_THIRD_PARTY keep same-site cookies and block third-party cookies. */
  g_assert_true(ShouldAllowCookieForPolicy(
      KAJO_WEB_COOKIES_NO_THIRD_PARTY, false,
      "https://accounts.google.com/ListAccounts", "https://mail.google.com/", ""));
  g_assert_false(ShouldAllowCookieForPolicy(
      KAJO_WEB_COOKIES_NO_THIRD_PARTY, false,
      "https://tracker.other.invalid/pixel", "https://mail.google.com/", ""));
  g_assert_false(ShouldAllowCookieForPolicy(
      KAJO_WEB_COOKIES_NO_THIRD_PARTY, false,
      "https://tracker.other.invalid/pixel", "", "https://mail.google.com/"));

  /* NEVER blocks everything; ALWAYS allows everything. */
  g_assert_false(ShouldAllowCookieForPolicy(
      KAJO_WEB_COOKIES_NEVER, true,
      "https://mail.google.com/", "https://mail.google.com/", ""));
  g_assert_true(ShouldAllowCookieForPolicy(
      KAJO_WEB_COOKIES_ALWAYS, false,
      "https://tracker.other.invalid/pixel", "https://mail.google.com/", ""));
}

static void test_shortcut_dispatch_phase_parity(void) {
  /* Reserved browser shortcuts stay in PreKey so tabs can always be closed/switched. */
  g_assert_true(ClassifyTabShortcutPhase('T', true, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('T', true, true, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('W', true, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('Q', true, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('L', true, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('D', false, false, true) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase(0x09, true, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('1', false, false, true) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('U', true, true, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase('N', true, true, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase(0xBC, true, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase(0x70, false, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase(0x7A, false, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);
  g_assert_true(ClassifyTabShortcutPhase(0x7B, false, false, false) ==
                ShortcutDispatchPhase::kPreKeyReserved);

  /* Web-app overridable shortcuts defer to PostKeyFallback so pages get first crack. */
  g_assert_true(ClassifyTabShortcutPhase('B', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('K', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('U', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('F', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('D', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('R', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('R', true, true, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('J', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('M', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('V', true, true, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase('P', true, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase(0xBB, true, false, false, '+', '=') ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase(0x25, false, false, true) ==
                ShortcutDispatchPhase::kPostKeyFallback);
  g_assert_true(ClassifyTabShortcutPhase(0x74, false, false, false) ==
                ShortcutDispatchPhase::kPostKeyFallback);

  /* Normal editing/navigation keys are not intercepted. */
  g_assert_true(ClassifyTabShortcutPhase('C', true, false, false) ==
                ShortcutDispatchPhase::kNone);
  g_assert_true(ClassifyTabShortcutPhase('V', true, false, false) ==
                ShortcutDispatchPhase::kNone);
  g_assert_true(ClassifyTabShortcutPhase(0x1B, false, false, false) ==
                ShortcutDispatchPhase::kNone);
}

static void test_compat_helpers_protocols_certs_pdf_and_perms(void) {
  std::string scheme;
  g_assert_true(IsSafeExternalProtocolScheme("mailto:alice@example.com", &scheme));
  g_assert_cmpstr(scheme.c_str(), ==, "mailto");
  g_assert_true(IsSafeExternalProtocolScheme("ZoomMtg://zoom.us/join?confno=123", &scheme));
  g_assert_cmpstr(scheme.c_str(), ==, "zoommtg");
  g_assert_true(IsSafeExternalProtocolScheme("msteams://teams.microsoft.com/l/meetup", &scheme));
  g_assert_true(IsSafeExternalProtocolScheme("vscode://file/home/user/a.c", &scheme));
  g_assert_true(IsSafeExternalProtocolScheme("magnet:?xt=urn:btih:abc", &scheme));
  /* Unsafe / internal schemes must be rejected. */
  g_assert_false(IsSafeExternalProtocolScheme("javascript:alert(1)"));
  g_assert_false(IsSafeExternalProtocolScheme("file:///etc/passwd"));
  g_assert_false(IsSafeExternalProtocolScheme("data:text/html,hi"));
  g_assert_false(IsSafeExternalProtocolScheme("http://example.com"));
  g_assert_false(IsSafeExternalProtocolScheme("https://example.com"));
  g_assert_false(IsSafeExternalProtocolScheme("kajo://settings"));
  g_assert_false(IsSafeExternalProtocolScheme("sh:rm -rf /"));
  g_assert_false(IsSafeExternalProtocolScheme(":missing"));

  g_assert_nonnull(strstr(FormatCertErrorLabel(-202).c_str(), "ERR_CERT_AUTHORITY_INVALID"));
  g_assert_nonnull(strstr(FormatCertErrorLabel(-201).c_str(), "ERR_CERT_DATE_INVALID"));
  g_assert_nonnull(strstr(FormatCertErrorLabel(-999).c_str(), "-999"));

  const std::string pdf1 = SanitizePdfFilename("Quarterly Report (Q4) / 2026");
  const std::string pdf2 = SanitizePdfFilename("invoice.pdf");
  const std::string pdf3 = SanitizePdfFilename("///");
  g_assert_cmpstr(pdf1.c_str(), ==, "Quarterly_Report_Q4_2026.pdf");
  g_assert_cmpstr(pdf2.c_str(), ==, "invoice.pdf");
  g_assert_cmpstr(pdf3.c_str(), ==, "page.pdf");

  /* Expanded CEF 156 permission labels */
  const std::string p1 = FormatPermissionLabel(0, CEF_PERMISSION_TYPE_STORAGE_ACCESS);
  const std::string p2 = FormatPermissionLabel(0, CEF_PERMISSION_TYPE_FILE_SYSTEM_ACCESS);
  const std::string p3 = FormatPermissionLabel(0, CEF_PERMISSION_TYPE_WINDOW_MANAGEMENT);
  const std::string p4 = FormatPermissionLabel(0, CEF_PERMISSION_TYPE_IDENTITY_PROVIDER);
  const std::string p5 = FormatPermissionLabel(0, CEF_PERMISSION_TYPE_REGISTER_PROTOCOL_HANDLER);
  g_assert_cmpstr(p1.c_str(), ==, "Cross-Site Storage");
  g_assert_cmpstr(p2.c_str(), ==, "File System Access");
  g_assert_cmpstr(p3.c_str(), ==, "Window Management");
  g_assert_cmpstr(p4.c_str(), ==, "Sign-In Identity");
  g_assert_cmpstr(p5.c_str(), ==, "Protocol Handler");
}

static JsonObject* parse_json_obj_or_fail(const std::string& json, JsonParser** out_parser) {
  JsonParser* parser = json_parser_new();
  g_assert_true(json_parser_load_from_data(parser, json.data(), static_cast<gssize>(json.size()), nullptr));
  JsonNode* root = json_parser_get_root(parser);
  g_assert_nonnull(root);
  g_assert_true(JSON_NODE_HOLDS_OBJECT(root));
  *out_parser = parser;
  return json_node_get_object(root);
}

static void assert_has_theme_tokens(JsonObject* obj) {
  static const char* const kThemeKeys[] = {
      "private_mode", "accent_color", "profile_accent", "ui_font_family",
      "ui_font_size_px", "heading_size_px", "sub_size_px", "badge_size_px",
      "topbar_height_px", "control_height_px", "icon_size_px",
  };
  for (const char* k : kThemeKeys) {
    g_assert_true(json_object_has_member(obj, k));
  }
}

static ChromeStateSnapshot make_rich_chrome_fixture(size_t n_tabs,
                                                    size_t n_bookmarks,
                                                    size_t n_history,
                                                    size_t n_downloads) {
  ChromeStateSnapshot s;
  s.private_mode = false;
  s.accent_color = "#0078d4";
  s.profile_accent = "#2ea043";
  s.profile_id = "work";
  s.profile_name = "WORK";
  s.ui_font_family = "Fira Code";
  s.active_tab_id = 1;
  s.active_url = "https://example.com/page/7";
  s.active_title = "Example Page 7";
  s.active_host = "example.com";
  s.is_bookmarked = true;
  s.ac_visible = true;
  s.ac_selected_idx = 2;
  s.tab_blocked = 12;
  s.total_blocked = 345;
  s.adblock_rules = 85000;
  s.filter_update_busy = false;
  s.host_paused = false;
  s.ffmpeg_available = true;
  s.yt_dlp_available = true;
  s.ytdlp_probing = false;
  s.ytdlp_probe_error = "";
  s.find_query = "needle";
  s.find_active = 2;
  s.find_count = 9;
  s.find_match_case = true;
  s.download_dir = "/home/user/Downloads";
  s.downloads_filter = "active";
  s.downloads_search_query = "archive";

  for (size_t i = 0; i < n_tabs; ++i) {
    ChromeTabView t;
    t.id = i + 1;
    t.title = "Tab Title " + std::to_string(i);
    t.url = "https://example.com/page/" + std::to_string(i);
    t.domain = "example.com";
    t.group = (i % 5 == 0) ? "WORK" : "";
    t.favicon_url = "https://example.com/favicon.ico";
    t.active = (i == 0);
    t.blocked_count = static_cast<int64_t>(i * 3);
    s.tabs.push_back(std::move(t));
  }
  s.collapsed_groups = {"WORK"};

  std::vector<ChromeBookmarkView> bms;
  bms.reserve(n_bookmarks);
  for (size_t i = 0; i < n_bookmarks; ++i) {
    ChromeBookmarkView bm;
    bm.uuid = "bm-" + std::to_string(i);
    bm.title = "Bookmark " + std::to_string(i);
    bm.url = "https://example.com/page/" + std::to_string(i);
    bm.folder = (i % 3 == 0) ? "Docs" : ((i % 3 == 1) ? "Work" : "");
    bms.push_back(std::move(bm));
  }
  ApplyBookmarkCacheToSnapshot(bms, &s);

  auto hist_vec = std::make_shared<std::vector<ChromeHistoryView>>();
  hist_vec->reserve(n_history);
  for (size_t i = 0; i < n_history; ++i) {
    ChromeHistoryView h;
    h.title = "History " + std::to_string(i);
    h.url = "https://history.example.com/" + std::to_string(i);
    h.visit_count = static_cast<int>(i + 1);
    h.last_visit_ms = 1700000000000LL + static_cast<int64_t>(i);
    hist_vec->push_back(std::move(h));
  }
  s.recent_history = std::move(hist_vec);

  auto dl_vec = std::make_shared<std::vector<ChromeDownloadView>>();
  dl_vec->reserve(n_downloads);
  for (size_t i = 0; i < n_downloads; ++i) {
    ChromeDownloadView d;
    d.id = static_cast<uint32_t>(i + 1);
    d.db_id = static_cast<int64_t>(i + 100);
    d.filename = "archive-" + std::to_string(i) + ".tar.gz";
    d.url = "https://cdn.example.com/files/archive-" + std::to_string(i) + ".tar.gz";
    d.full_path = "/home/user/Downloads/" + d.filename;
    d.percent = static_cast<int>((i * 7) % 101);
    d.received_bytes = static_cast<int64_t>(i * 4096);
    d.total_bytes = 1048576;
    d.current_speed = 65536;
    d.in_progress = (i < 5);
    d.complete = (i >= 5);
    dl_vec->push_back(std::move(d));
  }
  s.downloads = std::move(dl_vec);

  ChromeMediaView mv;
  mv.kind = "HLS";
  mv.label = "1080p";
  mv.uri = "https://cdn.example.com/v.m3u8";
  mv.mime_type = "application/vnd.apple.mpegurl";
  s.media_streams.push_back(std::move(mv));
  s.profiles.push_back({"default", "DEFAULT", "🌐", "#0078d4", false});
  s.profiles.push_back({"work", "WORK", "💼", "#2ea043", true});
  s.autocomplete.push_back({"tab", "Example", "https://example.com", "switch_tab", "https://example.com", 1});
  s.palette_results.push_back({"command", "New Tab", "Ctrl+T", "new_tab", "", 0});
  s.filter_lists.push_back({"easylist", "EasyList", "https://easylist.to/easylist/easylist.txt", true, 50000});
  s.active_permission = {42, "https://meet.example.com", "Camera & Microphone", "media:av"};
  s.active_js_dialog = {7, "confirm", "https://example.com", "Proceed?", "", false};
  s.active_auth_dialog = {8, false, "auth.example.com", 443, "Corp", "Basic"};
  s.active_cert_error = {9, -202, "ERR_CERT_AUTHORITY_INVALID", "badssl.example", "https://badssl.example/"};
  s.active_ext_proto = {10, "mailto", "mailto:user@example.com"};
  s.active_unresponsive = {1, "Hung Tab", "https://example.com/hung"};
  s.install_draft = {"Example App", "https://example.com/", "https://example.com/", "#0078d4",
                     "https://example.com/icon.png", "https://example.com/manifest.json", false, ""};
  auto saved_perms = std::make_shared<std::vector<ChromeSavedPermissionView>>();
  saved_perms->push_back({"https://meet.example.com", "media:av", "Camera & Microphone", true});
  s.saved_permissions = std::move(saved_perms);
  auto webapps = std::make_shared<std::vector<ChromeWebAppView>>();
  webapps->push_back({"example-app", "Example App", "https://example.com/", "https://example.com/",
                      "#0078d4", "", "", "kajo-webapp-work-example-app.desktop", "kajo-webapp-work-example-app", 100});
  s.webapps = std::move(webapps);
  return s;
}

static void test_chrome_state_store_shared_snapshot_and_scopes(void) {
  ChromeStateStore store;
  g_assert_nonnull(store.SnapshotPtr().get());

  auto snap = std::make_shared<ChromeStateSnapshot>(make_rich_chrome_fixture(5, 8, 4, 4));
  const ChromeStateSnapshot* raw_ptr = snap.get();
  store.Update(snap);
  auto got = store.SnapshotPtr();
  g_assert_true(got.get() == raw_ptr);

  /* Null update falls back safely to a non-null empty snapshot. */
  store.Update(std::shared_ptr<const ChromeStateSnapshot>{});
  g_assert_nonnull(store.SnapshotPtr().get());
  g_assert_true(store.SnapshotPtr()->tabs.empty());

  /* Restore rich fixture for scope serialization checks. */
  store.Update(snap);

  /* INFOBAR scope */
  {
    JsonParser* p = nullptr;
    JsonObject* o = parse_json_obj_or_fail(store.SnapshotJson(ChromeJsonScope::INFOBAR), &p);
    assert_has_theme_tokens(o);
    g_assert_true(json_object_has_member(o, "overlay_mode"));
    g_assert_true(json_object_has_member(o, "active_permission"));
    g_assert_true(json_object_has_member(o, "active_js_dialog"));
    g_assert_true(json_object_has_member(o, "active_unresponsive"));
    g_assert_false(json_object_has_member(o, "tabs"));
    g_assert_false(json_object_has_member(o, "downloads"));
    g_assert_false(json_object_has_member(o, "autocomplete"));
    g_assert_false(json_object_has_member(o, "webapps"));
    g_object_unref(p);
  }

  /* AC scope */
  {
    JsonParser* p = nullptr;
    JsonObject* o = parse_json_obj_or_fail(store.SnapshotJson(ChromeJsonScope::AC), &p);
    assert_has_theme_tokens(o);
    g_assert_true(json_object_has_member(o, "ac_selected_idx"));
    g_assert_true(json_object_has_member(o, "autocomplete"));
    g_assert_cmpint(json_object_get_int_member(o, "ac_selected_idx"), ==, 2);
    g_assert_false(json_object_has_member(o, "tabs"));
    g_assert_false(json_object_has_member(o, "downloads"));
    g_assert_false(json_object_has_member(o, "active_permission"));
    g_object_unref(p);
  }

  /* DOWNLOADS scope */
  {
    JsonParser* p = nullptr;
    JsonObject* o = parse_json_obj_or_fail(store.SnapshotJson(ChromeJsonScope::DOWNLOADS), &p);
    g_assert_cmpuint(json_object_get_size(o), ==, 3);
    g_assert_true(json_object_has_member(o, "downloads_filter"));
    g_assert_true(json_object_has_member(o, "downloads_search_query"));
    g_assert_true(json_object_has_member(o, "downloads"));
    g_assert_cmpstr(json_object_get_string_member(o, "downloads_filter"), ==, "active");
    g_assert_cmpstr(json_object_get_string_member(o, "downloads_search_query"), ==, "archive");
    g_assert_cmpuint(json_array_get_length(json_object_get_array_member(o, "downloads")), ==, 4);
    g_object_unref(p);
  }

  /* OVERLAY scope across every supported overlay_mode */
  struct OverlayCase {
    const char* mode;
    std::vector<const char*> required_keys;
    std::vector<const char*> forbidden_keys;
  };
  const std::vector<OverlayCase> cases = {
      {"", {}, {"tabs", "downloads", "find_query", "palette_results", "media_streams"}},
      {"find", {"find_query", "find_active", "find_count", "find_match_case"}, {"tabs", "downloads", "palette_results"}},
      {"palette", {"palette_results"}, {"tabs", "downloads", "find_query"}},
      {"adblock", {"tab_blocked", "total_blocked", "adblock_rules", "filter_lists", "filter_update_busy", "host_paused", "active_host"}, {"tabs", "downloads", "palette_results"}},
      {"media", {"media_streams", "active_url", "ffmpeg_available", "yt_dlp_available", "ytdlp_probing", "ytdlp_probe_error"}, {"tabs", "downloads", "filter_lists"}},
      {"downloads", {"downloads", "download_dir"}, {"tabs", "media_streams", "palette_results"}},
      {"bookmark", {"active_bookmark", "active_title", "active_url", "bookmark_folders"}, {"tabs", "downloads", "profiles"}},
      {"new_group", {}, {"tabs", "downloads", "profiles", "active_bookmark"}},
      {"install_app", {"install_draft", "active_title", "active_host", "active_url"}, {"tabs", "downloads", "profiles"}},
      {"profiles", {"profiles", "profile_id"}, {"tabs", "downloads", "install_draft"}},
      {"jsdialog", {"active_js_dialog"}, {"tabs", "downloads", "active_auth_dialog"}},
      {"auth", {"active_auth_dialog"}, {"tabs", "downloads", "active_js_dialog"}},
      {"certerror", {"active_cert_error"}, {"tabs", "downloads", "active_ext_proto"}},
      {"ext_proto", {"active_ext_proto"}, {"tabs", "downloads", "active_cert_error"}},
  };

  for (const auto& tc : cases) {
    auto mode_snap = std::make_shared<ChromeStateSnapshot>(*snap);
    mode_snap->overlay_mode = tc.mode;
    store.Update(mode_snap);
    JsonParser* p = nullptr;
    JsonObject* o = parse_json_obj_or_fail(store.SnapshotJson(ChromeJsonScope::OVERLAY), &p);
    assert_has_theme_tokens(o);
    g_assert_cmpstr(json_object_get_string_member(o, "overlay_mode"), ==, tc.mode);
    for (const char* req : tc.required_keys) {
      g_assert_true(json_object_has_member(o, req));
    }
    for (const char* forb : tc.forbidden_keys) {
      g_assert_false(json_object_has_member(o, forb));
    }
    g_object_unref(p);
  }
}

static void test_chrome_state_bookmark_cache_parity(void) {
  const std::vector<ChromeBookmarkView> cache = {
      {"u1", "Alpha", "https://alpha.example/", "Work"},
      {"u2", "Beta", "https://beta.example/docs", "Docs"},
      {"u3", "Gamma", "https://gamma.example/", "Work"},
      {"u4", "Root", "https://root.example/", ""},
  };

  ChromeStateSnapshot s;
  s.active_url = "https://beta.example/docs";
  ApplyBookmarkCacheToSnapshot(cache, &s);
  g_assert_true(s.is_bookmarked);
  g_assert_cmpstr(s.active_bookmark.uuid.c_str(), ==, "u2");
  g_assert_cmpstr(s.active_bookmark.folder.c_str(), ==, "Docs");
  g_assert_nonnull(s.bookmarks.get());
  g_assert_nonnull(s.bookmark_folders.get());
  g_assert_cmpuint(s.bookmarks->size(), ==, 4);
  g_assert_cmpuint(s.bookmark_folders->size(), ==, 2);
  g_assert_cmpstr((*s.bookmark_folders)[0].c_str(), ==, "Docs");
  g_assert_cmpstr((*s.bookmark_folders)[1].c_str(), ==, "Work");

  /* Precomputed BookmarkCacheIndex shares immutable vectors across snapshots without copying. */
  const BookmarkCacheIndex idx = BuildBookmarkCacheIndex(cache);
  ChromeStateSnapshot s1;
  s1.active_url = "https://gamma.example/";
  ApplyBookmarkIndexToSnapshot(idx, &s1);
  ChromeStateSnapshot s2;
  s2.active_url = "https://alpha.example/";
  ApplyBookmarkIndexToSnapshot(idx, &s2);
  g_assert_true(s1.bookmarks.get() == idx.bookmarks.get());
  g_assert_true(s2.bookmarks.get() == idx.bookmarks.get());
  g_assert_true(s1.bookmark_folders.get() == idx.folders.get());
  g_assert_true(s2.bookmark_folders.get() == idx.folders.get());
  g_assert_true(s1.is_bookmarked);
  g_assert_cmpstr(s1.active_bookmark.uuid.c_str(), ==, "u3");
  g_assert_true(s2.is_bookmarked);
  g_assert_cmpstr(s2.active_bookmark.uuid.c_str(), ==, "u1");

  /* Non-matching URL clears stale bookmark flag and active_bookmark. */
  s.active_url = "https://unbookmarked.example/";
  ApplyBookmarkCacheToSnapshot(cache, &s);
  g_assert_false(s.is_bookmarked);
  g_assert_cmpstr(s.active_bookmark.uuid.c_str(), ==, "");

  /* Empty active URL is never bookmarked. */
  s.active_url.clear();
  ApplyBookmarkCacheToSnapshot(cache, &s);
  g_assert_false(s.is_bookmarked);
}

static void test_chrome_state_snapshot_json_budget_fixture(void) {
  ChromeStateStore store;
  auto snap = std::make_shared<ChromeStateSnapshot>(make_rich_chrome_fixture(50, 200, 25, 50));
  snap->overlay_mode = "find";
  store.Update(snap);

  const std::string full_json = store.SnapshotJson(ChromeJsonScope::FULL);
  const std::string inf_json = store.SnapshotJson(ChromeJsonScope::INFOBAR);
  const std::string ac_json = store.SnapshotJson(ChromeJsonScope::AC);
  const std::string ov_json = store.SnapshotJson(ChromeJsonScope::OVERLAY);
  const std::string dl_json = store.SnapshotJson(ChromeJsonScope::DOWNLOADS);

  g_assert_cmpuint(inf_json.size(), <, full_json.size() / 10);
  g_assert_cmpuint(ac_json.size(), <, full_json.size() / 10);
  g_assert_cmpuint(ov_json.size(), <, full_json.size() / 10);
  g_assert_cmpuint(dl_json.size(), <, full_json.size());

  const auto t0 = std::chrono::steady_clock::now();
  size_t sink = 0;
  for (int i = 0; i < 50; ++i) {
    sink += store.SnapshotJson(ChromeJsonScope::INFOBAR).size();
    sink += store.SnapshotJson(ChromeJsonScope::AC).size();
    sink += store.SnapshotJson(ChromeJsonScope::OVERLAY).size();
  }
  const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
  g_assert_cmpuint(sink, >, 0);
  g_test_message("fixture sizes: FULL=%zu INFOBAR=%zu AC=%zu OVERLAY(find)=%zu DOWNLOADS=%zu (50x scoped=%lld us)",
                 full_json.size(), inf_json.size(), ac_json.size(), ov_json.size(), dl_json.size(),
                 static_cast<long long>(elapsed_us));
}

static void test_chrome_state_store_concurrency(void) {
  ChromeStateStore store;
  const auto base = make_rich_chrome_fixture(8, 16, 10, 12);
  store.Update(std::make_shared<ChromeStateSnapshot>(base));

  std::atomic<bool> stop{false};
  std::thread writer([&]() {
    for (int i = 0; i < 200; ++i) {
      auto next = std::make_shared<ChromeStateSnapshot>(base);
      next->accent_color = (i % 2 == 0) ? "#0078d4" : "#2ea043";
      next->total_blocked = i;
      next->active_title = "Title " + std::to_string(i);
      store.Update(std::move(next));
    }
    stop.store(true, std::memory_order_release);
  });

  std::vector<std::thread> readers;
  for (int r = 0; r < 4; ++r) {
    readers.emplace_back([&, r]() {
      const char* pages[] = {
          "kajo://newtab", "kajo://bookmarks", "kajo://history",
          "kajo://downloads", "kajo://permissions", "kajo://apps", "kajo://about",
      };
      int iter = 0;
      while (!stop.load(std::memory_order_acquire) || iter < 40) {
        auto sp = store.SnapshotPtr();
        g_assert_nonnull(sp.get());
        const std::string j_top = store.SnapshotJson(ChromeJsonScope::TOPBAR);
        const std::string j_rail = store.SnapshotJson(ChromeJsonScope::RAIL);
        const std::string j_full = store.SnapshotJson(ChromeJsonScope::FULL);
        g_assert_cmpuint(j_top.size(), >, 10);
        g_assert_cmpuint(j_rail.size(), >, 10);
        g_assert_cmpuint(j_full.size(), >, 10);
        const std::string css = store.RenderThemeCss();
        g_assert_true(css.find("--metro-accent:") != std::string::npos);
        std::string body, mime;
        g_assert_true(store.RenderKajoPage(pages[(iter + r) % 7], &body, &mime));
        g_assert_cmpstr(mime.c_str(), ==, "text/html");
        g_assert_true(body.find("<!doctype html>") != std::string::npos);
        ++iter;
      }
    });
  }

  writer.join();
  for (auto& t : readers) t.join();
}

static void test_chrome_state_serialize_snapshot_json_parity(void) {
  ChromeStateStore store;
  auto snap = std::make_shared<ChromeStateSnapshot>(make_rich_chrome_fixture(6, 10, 6, 8));
  store.Update(snap);

  const ChromeJsonScope scopes[] = {
      ChromeJsonScope::FULL,
      ChromeJsonScope::TOPBAR,
      ChromeJsonScope::RAIL,
      ChromeJsonScope::INFOBAR,
      ChromeJsonScope::AC,
      ChromeJsonScope::OVERLAY,
      ChromeJsonScope::DOWNLOADS,
  };
  for (ChromeJsonScope sc : scopes) {
    const std::string direct = SerializeSnapshotJson(*snap, sc);
    const std::string via_store = store.SnapshotJson(sc);
    g_assert_cmpstr(direct.c_str(), ==, via_store.c_str());
  }

  /* Null shared sub-collection pointers serialize cleanly as empty arrays. */
  ChromeStateSnapshot empty_ptrs;
  empty_ptrs.downloads.reset();
  empty_ptrs.bookmarks.reset();
  empty_ptrs.bookmark_folders.reset();
  empty_ptrs.saved_permissions.reset();
  empty_ptrs.webapps.reset();
  empty_ptrs.recent_history.reset();
  JsonParser* p = nullptr;
  JsonObject* o = parse_json_obj_or_fail(SerializeSnapshotJson(empty_ptrs, ChromeJsonScope::FULL), &p);
  g_assert_cmpuint(json_array_get_length(json_object_get_array_member(o, "downloads")), ==, 0);
  g_assert_cmpuint(json_array_get_length(json_object_get_array_member(o, "bookmark_folders")), ==, 0);
  g_assert_cmpuint(json_array_get_length(json_object_get_array_member(o, "saved_permissions")), ==, 0);
  g_assert_cmpuint(json_array_get_length(json_object_get_array_member(o, "webapps")), ==, 0);
  g_object_unref(p);
}

static void test_chrome_state_download_retention_cap(void) {
  std::vector<ChromeDownloadView> dls;
  /* Insert 125 completed/canceled downloads interspersed with 5 in_progress downloads. */
  for (uint32_t i = 1; i <= 130; ++i) {
    ChromeDownloadView d;
    d.id = i;
    d.filename = "file-" + std::to_string(i) + ".bin";
    if (i == 1 || i == 30 || i == 60 || i == 110 || i == 130) {
      d.in_progress = true;
    } else if (i % 5 == 0) {
      d.canceled = true;
    } else {
      d.complete = true;
    }
    dls.push_back(std::move(d));
  }

  TrimRetainedDownloads(&dls);

  size_t active_count = 0;
  size_t finished_count = 0;
  for (const auto& d : dls) {
    if (d.in_progress) {
      ++active_count;
    } else {
      ++finished_count;
    }
  }
  g_assert_cmpuint(active_count, ==, 5);
  g_assert_cmpuint(finished_count, ==, kMaxRetainedFinishedDownloads);
  g_assert_cmpuint(dls.size(), ==, 105);
  /* Verify all 5 in_progress items survived, including those past index 100. */
  g_assert_cmpuint(dls.front().id, ==, 1);
  g_assert_cmpuint(dls.back().id, ==, 130);
}

static void test_media_proxy_ssrf_protection(void) {
  struct ScopedTestResolver {
    explicit ScopedTestResolver(MediaHostResolverFn fn) {
      SetMediaProxyHostResolverForTesting(std::move(fn));
    }
    ~ScopedTestResolver() { SetMediaProxyHostResolverForTesting(nullptr); }
  };

  /* 1. Origin normalization and syntactic validation */
  g_assert_true(ExtractHttpOrigin("https://CDN.Example/v/master.m3u8") == "https://cdn.example:443");
  g_assert_true(ExtractHttpOrigin("http://127.0.0.1:8080/live/a.m3u8") == "http://127.0.0.1:8080");
  g_assert_true(ExtractHttpOrigin("http://[::1]:9000/a.m3u8") == "http://[::1]:9000");
  g_assert_true(ExtractHttpOrigin("http://user:pass@93.184.216.34/a.ts").empty());
  g_assert_true(ExtractHttpOrigin("http://@93.184.216.34/a.ts").empty());
  g_assert_true(ExtractHttpOrigin("file:///etc/passwd").empty());
  g_assert_true(ExtractHttpOrigin("ftp://93.184.216.34/a.ts").empty());

  /* 2. Literal IP, localhost, userinfo, and scheme checks */
  g_assert_true(IsAllowedMediaProxyTargetUrl("https://93.184.216.34/seg.ts", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://127.0.0.1:8080/internal-admin-key", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://127.1/internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://2130706433/internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://0x7f000001/internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://[::1]:8080/internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://[::ffff:127.0.0.1]/internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://[::ffff:169.254.169.254]/meta", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://localhost:8080/internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://LOCALHOST./internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://api.localhost/internal", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://169.254.169.254/latest/meta-data/iam/", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://10.0.0.1/secret", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://172.16.0.1/secret", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://192.168.1.1/secret", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://0.0.0.0/secret", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://[::]/secret", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://[fe80::1]/secret", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://[fc00::1]/secret", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("http://user:pass@93.184.216.34/seg.ts", "", true));
  g_assert_false(IsAllowedMediaProxyTargetUrl("file:///etc/passwd", "", true));

  /* Real getaddrinfo fail-closed check on an unresolvable .invalid host */
  SetMediaProxyHostResolverForTesting(nullptr);
  g_assert_false(IsAllowedMediaProxyTargetUrl("https://nonexistent.kajo.invalid/seg.ts", "", true));

  /* 3. Manifest rewriters drop/strip non-public URIs */
  const std::string hls_evil =
      "#EXTM3U\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"http://127.0.0.1:8080/internal-admin-key\"\n"
      "http://169.254.169.254/latest/meta-data/iam/\n"
      "http://[::1]:8080/seg.ts\n"
      "http://localhost/seg.ts\n"
      "http://10.0.0.1/seg.ts\n"
      "https://cdn.example/good.ts\n";
  const std::string hls_clean = RewriteHlsManifestForProxy(
      hls_evil, "https://cdn.example/v/master.m3u8", "http://127.0.0.1:9999/tok/fetch?u=");
  g_assert_true(hls_clean.find("127.0.0.1:8080") == std::string::npos);
  g_assert_true(hls_clean.find("127.0.0.1%3A8080") == std::string::npos);
  g_assert_true(hls_clean.find("169.254.169.254") == std::string::npos);
  g_assert_true(hls_clean.find("::1") == std::string::npos);
  g_assert_true(hls_clean.find("localhost") == std::string::npos);
  g_assert_true(hls_clean.find("10.0.0.1") == std::string::npos);
  g_assert_true(hls_clean.find("http://127.0.0.1:9999/tok/fetch?u=https%3A%2F%2Fcdn.example%2Fgood.ts") != std::string::npos);

  const std::string dash_evil =
      "<MPD><BaseURL>http://127.0.0.1:9000/internal/</BaseURL>"
      "<Period><AdaptationSet><Representation id=\"1\"/></AdaptationSet></Period></MPD>";
  const std::string dash_clean = RewriteDashManifestForProxy(
      dash_evil, "https://cdn.example/dash/live.mpd",
      "http://127.0.0.1:9999/tok/rel/", "http://127.0.0.1:9999/tok/fetch?u=");
  g_assert_true(dash_clean.find("127.0.0.1:9000") == std::string::npos);
  g_assert_true(dash_clean.find(Base64UrlEncode("http://127.0.0.1:9000/internal/")) == std::string::npos);
  g_assert_true(dash_clean.find(Base64UrlEncode("https://cdn.example/dash/")) != std::string::npos);

  /* 4. Live MediaLoopbackProxy SSRF & DNS rebinding checks */
  ScopedTestResolver dns([](const std::string& host) -> std::vector<std::string> {
    if (host == "cdn.example") return {"93.184.216.34"};
    if (host == "rebind.example") return {"127.0.0.1"};
    if (host == "mixed.example") return {"93.184.216.34", "10.0.0.5"};
    return {};
  });

  auto http_get = [](uint16_t port, const std::string& path) -> std::string {
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_enable_proxy(client, FALSE);
    g_autoptr(GSocketConnection) conn = g_socket_client_connect_to_host(
        client, "127.0.0.1", port, nullptr, nullptr);
    g_assert_nonnull(conn);
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)),
                              req.data(), req.size(), nullptr, nullptr, nullptr);
    std::string resp;
    char buf[4096];
    for (;;) {
      gssize n = g_input_stream_read(g_io_stream_get_input_stream(G_IO_STREAM(conn)),
                                     buf, sizeof(buf), nullptr, nullptr);
      if (n <= 0) break;
      resp.append(buf, static_cast<size_t>(n));
    }
    return resp;
  };

  {
    std::mutex mu;
    std::vector<std::string> fetched_urls;
    MediaLoopbackProxy proxy(
        [&](const std::string& url,
            const std::string&,
            const std::map<std::string, std::string>&,
            const std::atomic<bool>*,
            std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
            std::function<bool(const char*, size_t)> on_chunk,
            std::function<void(bool, const std::string&)> on_done) {
          {
            std::lock_guard<std::mutex> lock(mu);
            fetched_urls.push_back(url);
          }
          if (url == "https://cdn.example/evil.m3u8") {
            on_headers(200, {{"Content-Type", "application/vnd.apple.mpegurl"}});
            on_chunk(hls_evil.data(), hls_evil.size());
            on_done(true, "");
          } else if (url == "https://cdn.example/evil.mpd") {
            on_headers(200, {{"Content-Type", "application/dash+xml"}});
            on_chunk(dash_evil.data(), dash_evil.size());
            on_done(true, "");
          } else if (url == "https://cdn.example/bad-final-url") {
            on_headers(200, {{"Content-Type", "application/vnd.apple.mpegurl"},
                             {"X-Kajo-Final-Url", "http://127.0.0.1:8080/secret.m3u8"}});
            const std::string body = "#EXTM3U\nsecret.ts\n";
            on_chunk(body.data(), body.size());
            on_done(true, "");
          } else if (url == "https://cdn.example/bad-redir") {
            on_headers(302, {{"Location", "http://169.254.169.254/latest/meta-data/"}});
            on_done(true, "");
          } else {
            on_headers(200, {{"Content-Type", "video/mp2t"}});
            on_chunk("OK", 2);
            on_done(true, "");
          }
        },
        "https://cdn.example/evil.m3u8");
    g_assert_true(proxy.Start());

    /* Manifests are sanitized before returning */
    const std::string m3u8_resp = http_get(
        proxy.port(), "/" + proxy.token() + "/fetch?u=https%3A%2F%2Fcdn.example%2Fevil.m3u8");
    g_assert_true(m3u8_resp.find("200 OK") != std::string::npos);
    g_assert_true(m3u8_resp.find("127.0.0.1:8080") == std::string::npos);
    g_assert_true(m3u8_resp.find("169.254.169.254") == std::string::npos);

    const std::string mpd_resp = http_get(
        proxy.port(), "/" + proxy.token() + "/fetch?u=https%3A%2F%2Fcdn.example%2Fevil.mpd");
    g_assert_true(mpd_resp.find("200 OK") != std::string::npos);
    g_assert_true(mpd_resp.find("127.0.0.1:9000") == std::string::npos);

    /* Direct proxy requests to loopback/private/link-local/rebind/DNS-fail return 403 */
    const std::vector<std::string> blocked_targets = {
        "http://127.0.0.1:8080/internal-admin-key",
        "http://[::1]:8080/internal-key",
        "http://localhost:8080/internal-key",
        "http://sub.localhost/internal",
        "http://169.254.169.254/latest/meta-data/iam/",
        "http://10.0.0.1/secret.ts",
        "http://172.16.0.1/secret.ts",
        "http://192.168.1.1/secret.ts",
        "http://[::ffff:127.0.0.1]/secret",
        "http://user:pass@93.184.216.34/secret.ts",
        "https://rebind.example/secret",
        "https://mixed.example/secret",
        "https://nxdomain.example/secret",
        "file:///etc/passwd",
    };
    for (const auto& target : blocked_targets) {
      g_autofree gchar* esc = g_uri_escape_string(target.c_str(), nullptr, FALSE);
      const std::string r = http_get(
          proxy.port(), "/" + proxy.token() + "/fetch?u=" + std::string(esc));
      g_assert_true(r.find("403 Forbidden") != std::string::npos);
    }

    /* DASH /rel/ with internal BaseURL also returns 403 */
    const std::string rel_blocked = http_get(
        proxy.port(),
        "/" + proxy.token() + "/rel/" + Base64UrlEncode("http://127.0.0.1:9000/internal/") + "/seg1.m4s");
    g_assert_true(rel_blocked.find("403 Forbidden") != std::string::npos);

    /* Unsafe X-Kajo-Final-Url and 302 Location return 403 */
    const std::string bad_final = http_get(
        proxy.port(), "/" + proxy.token() + "/fetch?u=https%3A%2F%2Fcdn.example%2Fbad-final-url");
    g_assert_true(bad_final.find("403 Forbidden") != std::string::npos);

    const std::string bad_redir = http_get(
        proxy.port(), "/" + proxy.token() + "/fetch?u=https%3A%2F%2Fcdn.example%2Fbad-redir");
    g_assert_true(bad_redir.find("403 Forbidden") != std::string::npos);

    /* Verify fetch_fn_ never received any blocked URL */
    {
      std::lock_guard<std::mutex> lock(mu);
      for (const auto& u : fetched_urls) {
        g_assert_true(u.find("cdn.example") != std::string::npos);
      }
    }
    proxy.Stop();
  }

  /* 5. Same-origin local initial URL allows exact same origin only */
  {
    std::vector<std::string> fetched_urls;
    MediaLoopbackProxy local_proxy(
        [&](const std::string& url,
            const std::string&,
            const std::map<std::string, std::string>&,
            const std::atomic<bool>*,
            std::function<void(int, const std::map<std::string, std::string>&)> on_headers,
            std::function<bool(const char*, size_t)> on_chunk,
            std::function<void(bool, const std::string&)> on_done) {
          fetched_urls.push_back(url);
          on_headers(200, {{"Content-Type", "video/mp2t"}});
          on_chunk("LOCAL_SEG", 9);
          on_done(true, "");
        },
        "http://127.0.0.1:8080/live/master.m3u8");
    g_assert_true(local_proxy.Start());

    /* Same origin allowed */
    const std::string ok_local = http_get(
        local_proxy.port(),
        "/" + local_proxy.token() + "/fetch?u=http%3A%2F%2F127.0.0.1%3A8080%2Flive%2Fseg0.ts");
    g_assert_true(ok_local.find("200 OK") != std::string::npos);
    g_assert_true(ok_local.find("LOCAL_SEG") != std::string::npos);

    /* Different local port, metadata IP, and private LAN IP are still blocked */
    const std::string other_port = http_get(
        local_proxy.port(),
        "/" + local_proxy.token() + "/fetch?u=http%3A%2F%2F127.0.0.1%3A9000%2Fadmin");
    g_assert_true(other_port.find("403 Forbidden") != std::string::npos);

    const std::string meta_ip = http_get(
        local_proxy.port(),
        "/" + local_proxy.token() + "/fetch?u=http%3A%2F%2F169.254.169.254%2Flatest%2Fmeta-data%2F");
    g_assert_true(meta_ip.find("403 Forbidden") != std::string::npos);

    const std::string lan_ip = http_get(
        local_proxy.port(),
        "/" + local_proxy.token() + "/fetch?u=http%3A%2F%2F10.0.0.1%2Fsecret");
    g_assert_true(lan_ip.find("403 Forbidden") != std::string::npos);

    g_assert_cmpuint(fetched_urls.size(), ==, 1);
    g_assert_cmpstr(fetched_urls[0].c_str(), ==, "http://127.0.0.1:8080/live/seg0.ts");
    local_proxy.Stop();
  }
}

static void test_chrome_theme_token_parity(void) {
  ChromeStateStore store;
  ChromeStateSnapshot snap;
  snap.accent_color = "#0078d4";
  snap.ui_font_family = "Fira Code";
  snap.private_mode = false;
  store.Update(snap);

  const std::string css = store.RenderThemeCss();
  static const char* const kExpectedTokens[] = {
      "--metro-surface-0: #101010;",
      "--metro-surface-1: #121212;",
      "--metro-surface-bg: #141414;",
      "--metro-surface-2: #161616;",
      "--metro-surface-3: #181818;",
      "--metro-surface-4: #1a1a1a;",
      "--metro-surface-hover: #222222;",
      "--metro-border: #2b2b2b;",
      "--metro-border-strong: #333333;",
      "--metro-fg: #ffffff;",
      "--metro-fg-dim: #888888;",
      "--metro-success: #10893e;",
      "--metro-warning: #ff8c00;",
      "--metro-urgent: #e81123;",
      "--metro-magenta: #b4009e;",
  };
  for (const char* tok : kExpectedTokens) {
    g_assert_nonnull(strstr(css.c_str(), tok));
  }

  snap.private_mode = true;
  store.Update(snap);
  const std::string priv_css = store.RenderThemeCss();
  g_assert_nonnull(strstr(priv_css.c_str(), "--metro-accent: #b4009e;"));

  std::string body, mime;
  g_assert_true(store.RenderKajoPage("kajo://newtab", &body, &mime));
  g_assert_nonnull(strstr(body.c_str(), "--accent:#b4009e;"));
  g_assert_nonnull(strstr(body.c_str(), "--ok:#10893e;"));
  g_assert_nonnull(strstr(body.c_str(), "--warn:#ff8c00;"));
}

int main(int argc, char** argv) {
  /* Never contact the user's live desktop notification daemon during unit tests. */
  g_setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent-kajo-test-dbus", TRUE);
  g_test_init(&argc, &argv, nullptr);
  g_test_add_func("/web_cef/core/log_severity", test_log_severity_parsing);
  g_test_add_func("/web_cef/core/same_site", test_same_site_cookie_matching);
  g_test_add_func("/web_cef/core/cookie_policy", test_cookie_policy_main_frame_and_third_party);
  g_test_add_func("/web_cef/core/user_scripts", test_user_scripts_loader);
  g_test_add_func("/web_cef/core/permissions", test_permission_store_and_labels);
  g_test_add_func("/web_cef/core/slug_and_color", test_profile_slug_and_hex_color);
  g_test_add_func("/web_cef/core/site_util_and_ipc", test_site_util_and_ipc);
  g_test_add_func("/web_cef/core/webapps", test_webapps_core_and_manifest);
  g_test_add_func("/web_cef/core/ipc_app_forwarding", test_ipc_app_forwarding);
  g_test_add_func("/web_cef/core/zoom_shortcuts", test_zoom_shortcut_classifier_and_levels);
  g_test_add_func("/web_cef/core/shortcut_dispatch_phase", test_shortcut_dispatch_phase_parity);
  g_test_add_func("/web_cef/core/compat_helpers", test_compat_helpers_protocols_certs_pdf_and_perms);
  g_test_add_func("/web_cef/core/media_dl", test_media_dl_helpers_and_ffmpeg);
  g_test_add_func("/web_cef/core/media_proxy_ssrf", test_media_proxy_ssrf_protection);
  g_test_add_func("/web_cef/core/context_menu_helpers", test_context_menu_helpers);
  g_test_add_func("/web_cef/core/color_scheme_and_canvas", test_color_scheme_and_canvas_defaults);
  g_test_add_func("/web_cef/core/mem_budget_and_demand_timer", test_mem_budget_and_demand_timer);
  g_test_add_func("/web_cef/core/popup_policy_snapshot", test_popup_policy_snapshot_concurrency);
  g_test_add_func("/web_cef/core/callback_gate_teardown", test_callback_gate_teardown);
  g_test_add_func("/web_cef/core/media_dl_cancel_race", test_media_dl_cancel_race_and_cancellable);
  g_test_add_func("/web_cef/core/media_dl_ytdlp_security", test_media_dl_ytdlp_path_confinement_and_args);
  g_test_add_func("/web_cef/core/notify_bridge_stress", test_notify_bridge_start_stop_stress);
  g_test_add_func("/web_cef/core/loopback_proxy_stress", test_loopback_proxy_start_stop_stress);
  g_test_add_func("/web_cef/core/chrome_state_scopes", test_chrome_state_store_shared_snapshot_and_scopes);
  g_test_add_func("/web_cef/core/chrome_state_bookmarks", test_chrome_state_bookmark_cache_parity);
  g_test_add_func("/web_cef/core/chrome_state_budget", test_chrome_state_snapshot_json_budget_fixture);
  g_test_add_func("/web_cef/core/chrome_state_concurrency", test_chrome_state_store_concurrency);
  g_test_add_func("/web_cef/core/chrome_state_serialize_parity", test_chrome_state_serialize_snapshot_json_parity);
  g_test_add_func("/web_cef/core/chrome_state_download_cap", test_chrome_state_download_retention_cap);
  g_test_add_func("/web_cef/core/chrome_theme_token_parity", test_chrome_theme_token_parity);
  return g_test_run();
}
