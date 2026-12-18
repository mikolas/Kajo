#include "web_cef/cef_adblock.h"
#include "web_cef/cef_site_util.h"

#include <glib.h>
#include <glib/gstdio.h>

#include <cstring>
#include <string>

using kajo_web::CefAdblockEngine;
using kajo_web::ResourceTypeMask;

static void test_adblock_rules_and_blocking(void) {
  CefAdblockEngine engine;
  std::string rules =
      "! Comment line\n"
      "[Adblock Plus 2.0]\n"
      "||track3p.example^$third-party\n"
      "||ads.example.com^$script\n"
      "@@||ads.example.com/allowed.js$script\n"
      "0.0.0.0 tracker.evil.org\n"
      "127.0.0.1 telemetry.bad.io\n"
      "||banner.site.org^$domain=news.org|~trusted.news.org\n"
      "/adserver/pixel.gif$image\n"
      "youtube.com###player-ads\n"
      "###global-sponsored-banner\n";

  engine.SetEnabled(true);
  engine.LoadAdditionalRulesText(rules);

  /* Baseline rule blocks doubleclick */
  g_assert_true(engine.ShouldBlock("https://ad.doubleclick.net/pagead/view.js",
                                   "https://example.org/article",
                                   ResourceTypeMask::RT_SCRIPT));

  /* $third-party rule blocks third-party but skips first-party */
  g_assert_true(engine.ShouldBlock("https://cdn.track3p.example/ad.js",
                                   "https://example.org/article",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://cdn.track3p.example/static.js",
                                    "https://track3p.example/",
                                    ResourceTypeMask::RT_SCRIPT));

  /* $script resource type filter & exception rule */
  g_assert_true(engine.ShouldBlock("https://ads.example.com/banner.js",
                                   "https://site.org/",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://ads.example.com/banner.js",
                                    "https://site.org/",
                                    ResourceTypeMask::RT_IMAGE));
  g_assert_false(engine.ShouldBlock("https://ads.example.com/allowed.js",
                                    "https://site.org/",
                                    ResourceTypeMask::RT_SCRIPT));

  /* Hosts file entries */
  g_assert_true(engine.ShouldBlock("https://tracker.evil.org/collect",
                                   "https://site.org/",
                                   ResourceTypeMask::RT_XHR));
  g_assert_true(engine.ShouldBlock("https://telemetry.bad.io/ping",
                                   "https://site.org/",
                                   ResourceTypeMask::RT_XHR));

  /* $domain inclusion & negation */
  g_assert_true(engine.ShouldBlock("https://banner.site.org/a.js",
                                   "https://news.org/front",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://banner.site.org/a.js",
                                    "https://trusted.news.org/front",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://banner.site.org/a.js",
                                    "https://other.org/front",
                                    ResourceTypeMask::RT_SCRIPT));

  /* Path rule */
  g_assert_true(engine.ShouldBlock("https://cdn.example.net/adserver/pixel.gif",
                                   "https://example.net/",
                                   ResourceTypeMask::RT_IMAGE));

  /* Main frame navigation is never blocked directly */
  g_assert_false(engine.ShouldBlock("https://doubleclick.net/",
                                    "https://example.org/",
                                    ResourceTypeMask::RT_MAIN_FRAME));

  /* Internal schemes never blocked */
  g_assert_false(engine.ShouldBlock("kajo://newtab",
                                    "kajo://newtab",
                                    ResourceTypeMask::RT_ANY));
  g_assert_false(engine.ShouldBlock("kajo-chrome://ui/topbar.html",
                                    "kajo-chrome://ui/topbar.html",
                                    ResourceTypeMask::RT_ANY));

  /* Multi-part TLD $third-party boundary */
  g_assert_true(engine.ShouldBlock("https://cdn.track3p.example/ad.js",
                                   "https://bbc.co.uk/",
                                   ResourceTypeMask::RT_SCRIPT));
  engine.LoadAdditionalRulesText("||evil.co.uk^$third-party\n");
  g_assert_true(engine.ShouldBlock("https://ads.evil.co.uk/ad.js",
                                   "https://www.bbc.co.uk/news",
                                   ResourceTypeMask::RT_SCRIPT));

  /* WildcardMatch backtrack when first match lacks trailing separator */
  engine.LoadAdditionalRulesText("/ad^$script\n");
  g_assert_true(engine.ShouldBlock("https://site.com/admin/ad/x.js",
                                   "https://site.com/",
                                   ResourceTypeMask::RT_SCRIPT));

  /* Unknown modifiers (e.g. $elemhide, $denyallow=) must be rejected, not stripped */
  engine.LoadAdditionalRulesText(
      "@@||ads.example.com^$elemhide\n"
      "||site-deny.example^$denyallow=allowed.example\n"
      "||example.com/ad.js\n");
  g_assert_true(engine.ShouldBlock("https://ads.example.com/blocked.js",
                                   "https://site.org/",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://site-deny.example/ok.js",
                                    "https://allowed.example/",
                                    ResourceTypeMask::RT_SCRIPT));

  /* Literal '$' inside URL path should not be eaten as options */
  engine.LoadAdditionalRulesText("||cdn.example.net/v1/$cash/track.js\n");
  g_assert_true(engine.ShouldBlock("https://cdn.example.net/v1/$cash/track.js",
                                   "https://example.net/",
                                   ResourceTypeMask::RT_SCRIPT));
}

static void test_adblock_cosmetic_and_allowlist(void) {
  g_autofree gchar* tmp_dir = g_dir_make_tmp("kajo-web-cef-test-XXXXXX", nullptr);
  g_assert_nonnull(tmp_dir);

  CefAdblockEngine engine;
  engine.SetEnabled(true);
  engine.SetDirectories(tmp_dir, tmp_dir);
  engine.LoadAdditionalRulesText(
      "youtube.com##.ytd-ad-slot-renderer\n"
      "example.org##.ad-box\n"
      "###universal-ad-box\n");

  std::string yt_css = engine.GetCosmeticCssForHost("www.youtube.com");
  g_assert_nonnull(strstr(yt_css.c_str(), ".ytd-ad-slot-renderer{display:none!important;}"));
  g_assert_nonnull(strstr(yt_css.c_str(), "#universal-ad-box{display:none!important;}"));
  g_assert_null(strstr(yt_css.c_str(), ".ad-box"));

  /* Unsupported extended procedural CSS is rejected cleanly */
  engine.LoadAdditionalRulesText(
      "youtube.com##div:matches-css(opacity:0)\n"
      "youtube.com##span:min-text-length(5)\n"
      "youtube.com##bad{injected}\n");
  std::string yt_css2 = engine.GetCosmeticCssForHost("www.youtube.com");
  g_assert_null(strstr(yt_css2.c_str(), "matches-css"));
  g_assert_null(strstr(yt_css2.c_str(), "min-text-length"));
  g_assert_null(strstr(yt_css2.c_str(), "injected"));

  /* Per-host pause persists across ReloadFromDisk */
  g_assert_false(engine.IsHostPaused("https://www.youtube.com/watch?v=123"));
  bool paused = engine.ToggleHostPaused("https://www.youtube.com/watch?v=123");
  g_assert_true(paused);
  g_assert_true(engine.IsHostPaused("https://www.youtube.com/watch?v=123"));
  g_assert_false(engine.ShouldBlock("https://googleads.g.doubleclick.net/pagead/id",
                                    "https://www.youtube.com/watch?v=123",
                                    ResourceTypeMask::RT_XHR));
  g_assert_true(engine.GetCosmeticCssForHost("www.youtube.com").empty());

  CefAdblockEngine reloaded;
  reloaded.SetEnabled(true);
  reloaded.SetDirectories(tmp_dir, tmp_dir);
  reloaded.ReloadFromDisk();
  g_assert_true(reloaded.IsHostPaused("https://m.youtube.com/"));
  g_assert_cmpuint(reloaded.GetPausedHostCount(), >=, 1);
  g_assert_cmpuint(reloaded.GetPausedHosts().size(), >=, 1);
  g_assert_cmpuint(reloaded.GetRuleCountForList("easylist"), ==, 0);
  g_assert_true(reloaded.HasMissingOrStaleLists(24));

  g_assert_true(reloaded.WriteListFileOnly("easylist", "||adtest.invalid^\n||banner.invalid^\n"));
  reloaded.ReloadFromDisk();
  g_assert_cmpuint(reloaded.GetRuleCountForList("easylist"), ==, 2);
  g_assert_cmpuint(reloaded.GetBaselineRuleCount(), >, 0);
  g_assert_true(reloaded.ShouldBlock("https://adtest.invalid/x.js",
                                     "https://example.com/",
                                     ResourceTypeMask::RT_SCRIPT));

  /* Clean temp files */
  g_autofree gchar* ab_dir = g_build_filename(tmp_dir, "adblock", nullptr);
  g_autofree gchar* el_file = g_build_filename(ab_dir, "easylist.txt", nullptr);
  g_unlink(el_file);
  g_rmdir(ab_dir);
  g_autofree gchar* allow_path = g_build_filename(tmp_dir, "adblock-allowlist.txt", nullptr);
  g_unlink(allow_path);
  g_rmdir(tmp_dir);
}

static void test_adblock_tab_counters(void) {
  CefAdblockEngine engine;
  engine.RecordBlockedForTab(101);
  engine.RecordBlockedForTab(101);
  engine.RecordBlockedForTab(202);

  g_assert_cmpint(engine.GetBlockedCountForTab(101), ==, 2);
  g_assert_cmpint(engine.GetBlockedCountForTab(202), ==, 1);
  g_assert_cmpint(engine.GetTotalBlockedCount(), ==, 3);

  engine.ResetTabBlockedCount(101);
  g_assert_cmpint(engine.GetBlockedCountForTab(101), ==, 0);
  g_assert_cmpint(engine.GetTotalBlockedCount(), ==, 3);

  engine.RecordBlockedForTab(101);
  engine.RemoveTabBlockedCount(101);
  g_assert_cmpint(engine.GetBlockedCountForTab(101), ==, 0);
}

static void test_adblock_token_index_and_exceptions(void) {
  CefAdblockEngine engine;
  engine.SetEnabled(true);
  engine.LoadAdditionalRulesText(
      "*trackwildcard*\n"
      "/metrics_v2/collect.js$script\n"
      "@@/metrics_v2/collect.js$domain=trusted.example.org\n"
      "@@||safe-host.example^\n"
      "||blocked-host.example^\n"
      "@@||blocked-host.example/health.json\n");

  /* Fallback wildcard rule without interior delimiter token still blocks */
  g_assert_true(engine.ShouldBlock("https://cdn.site.org/foo_trackwildcard_bar.js",
                                   "https://site.org/",
                                   ResourceTypeMask::RT_SCRIPT));
  /* Token-indexed generic rule blocks */
  g_assert_true(engine.ShouldBlock("https://cdn.site.org/metrics_v2/collect.js",
                                   "https://other.org/",
                                   ResourceTypeMask::RT_SCRIPT));
  /* Non-domain @@ exception overrides token-indexed generic block for matching domain */
  g_assert_false(engine.ShouldBlock("https://cdn.site.org/metrics_v2/collect.js",
                                    "https://trusted.example.org/app",
                                    ResourceTypeMask::RT_SCRIPT));
  /* Domain-anchored exception overrides domain block */
  g_assert_true(engine.ShouldBlock("https://blocked-host.example/ad.js",
                                   "https://site.org/",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://blocked-host.example/health.json",
                                    "https://site.org/",
                                    ResourceTypeMask::RT_XHR));
}

static void test_adblock_compact_footprint_and_cosmetic_cap(void) {
  CefAdblockEngine engine;
  engine.SetEnabled(true);
  std::string bulk;
  bulk.reserve(256 * 1024);
  for (int i = 0; i < 600; ++i) {
    bulk += "###global-ad-" + std::to_string(i) + "\n";
  }
  bulk += "example.org##.site-specific-ad\n";
  for (int i = 0; i < 2000; ++i) {
    bulk += "||tracker-" + std::to_string(i) + ".example.net^\n";
    /* Intentional duplicates to verify deduplication in Finalize() */
    bulk += "||tracker-" + std::to_string(i % 100) + ".example.net^\n";
  }
  engine.LoadAdditionalRulesText(bulk);

  g_assert_true(engine.ShouldBlock("https://sub.tracker-1999.example.net/x.js",
                                   "https://example.org/",
                                   ResourceTypeMask::RT_SCRIPT));
  /* Arena footprint for ~2,400 rules must stay compact (< 256 KB) */
  g_assert_cmpuint(engine.GetSnapshotMemoryBytes(), >, 0);
  g_assert_cmpuint(engine.GetSnapshotMemoryBytes(), <, 256U * 1024U);

  /* Domain-specific rule is always preserved; global cosmetic injection is capped at <= 250 */
  const std::string css = engine.GetCosmeticCssForHost("example.org");
  g_assert_nonnull(strstr(css.c_str(), ".site-specific-ad{display:none!important;}"));
  size_t line_count = 0;
  for (char c : css) {
    if (c == '\n') ++line_count;
  }
  g_assert_cmpuint(line_count, <=, 251);
  g_assert_cmpuint(line_count, >=, 200);
}

static void test_adblock_cosmetic_exceptions(void) {
  CefAdblockEngine engine;
  engine.SetEnabled(true);
  engine.LoadAdditionalRulesText(
      "###cookie-modal\n"
      "example.com##.promo-banner\n"
      "example.com#@##cookie-modal\n"
      "app.example.com#@#.promo-banner\n");

  const std::string other_css = engine.GetCosmeticCssForHost("other.org");
  g_assert_nonnull(strstr(other_css.c_str(), "#cookie-modal{display:none!important;}"));

  const std::string root_css = engine.GetCosmeticCssForHost("example.com");
  g_assert_null(strstr(root_css.c_str(), "#cookie-modal{display:none!important;}"));
  g_assert_nonnull(strstr(root_css.c_str(), ".promo-banner{display:none!important;}"));

  const std::string sub_css = engine.GetCosmeticCssForHost("app.example.com");
  g_assert_null(strstr(sub_css.c_str(), "#cookie-modal{display:none!important;}"));
  g_assert_null(strstr(sub_css.c_str(), ".promo-banner{display:none!important;}"));
}

static void test_adblock_site_exceptions_badfilter_and_types(void) {
  CefAdblockEngine engine;
  engine.SetEnabled(true);
  engine.LoadAdditionalRulesText(
      "||bad-tracker.example^\n"
      "||bad-tracker.example^$badfilter\n"
      "||ads.example/beacon$ping\n"
      "||ads.example/ws$websocket\n"
      "||ads.example/swf$object\n"
      "||ads.example/cancelled.js$script\n"
      "||ads.example/cancelled.js$script,badfilter\n"
      "||still-blocked.example^\n"
      "###global-ad-banner\n"
      "elemhide.test##.domain-ad\n"
      "generichide.test##.domain-ad\n"
      "docexc.test##.domain-ad\n"
      "@@||docexc.test^$document\n"
      "@@||elemhide.test^$elemhide\n"
      "@@||generichide.test^$generichide\n");

  /* $badfilter cancels both domain-only and parameterized rules. */
  g_assert_false(engine.ShouldBlock("https://bad-tracker.example/x.js",
                                    "https://news.test/",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://ads.example/cancelled.js",
                                    "https://news.test/",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_true(engine.ShouldBlock("https://still-blocked.example/a.js",
                                   "https://news.test/",
                                   ResourceTypeMask::RT_SCRIPT));

  /* $ping, $websocket, $object resource types match accurately. */
  g_assert_true(engine.ShouldBlock("https://ads.example/beacon",
                                   "https://news.test/",
                                   ResourceTypeMask::RT_PING));
  g_assert_false(engine.ShouldBlock("https://ads.example/beacon",
                                    "https://news.test/",
                                    ResourceTypeMask::RT_XHR));
  g_assert_true(engine.ShouldBlock("https://ads.example/ws",
                                   "https://news.test/",
                                   ResourceTypeMask::RT_WEBSOCKET));
  g_assert_true(engine.ShouldBlock("https://ads.example/swf",
                                   "https://news.test/",
                                   ResourceTypeMask::RT_OBJECT));

  /* @@||docexc.test^$document disables both network blocking and cosmetic hiding. */
  g_assert_false(engine.ShouldBlock("https://still-blocked.example/a.js",
                                    "https://sub.docexc.test/app",
                                    ResourceTypeMask::RT_SCRIPT));
  const std::string doc_css = engine.GetCosmeticCssForHost("sub.docexc.test");
  g_assert_cmpstr(doc_css.c_str(), ==, "");

  /* @@||elemhide.test^$elemhide disables all cosmetic hiding, keeps network blocking. */
  g_assert_true(engine.ShouldBlock("https://still-blocked.example/a.js",
                                   "https://elemhide.test/",
                                   ResourceTypeMask::RT_SCRIPT));
  const std::string eh_css = engine.GetCosmeticCssForHost("elemhide.test");
  g_assert_cmpstr(eh_css.c_str(), ==, "");

  /* @@||generichide.test^$generichide skips global rules but keeps domain-specific rules. */
  const std::string gh_css = engine.GetCosmeticCssForHost("generichide.test");
  g_assert_null(strstr(gh_css.c_str(), "#global-ad-banner"));
  g_assert_nonnull(strstr(gh_css.c_str(), ".domain-ad{display:none!important;}"));
}

static void test_adblock_indexed_fallbacks_and_multidomain(void) {
  CefAdblockEngine engine;
  engine.SetEnabled(true);
  engine.LoadAdditionalRulesText(
      /* Boundary tokens (start/end of pattern, rejected by ExtractBestInteriorToken) */
      "adbanner.js$script\n"
      "/adslot_top.js$script\n"
      /* Wildcard-adjacent patterns */
      "*wildtrack_px*$image\n"
      "/promo*banner*$script\n"
      /* Multi-domain $domain= block with negation */
      "/sponsored/feed.js$domain=alpha.example|beta.example|~vip.alpha.example\n"
      /* Multi-domain $domain= exception */
      "@@/sponsored/feed.js$domain=beta.example|gamma.example\n"
      /* Non-|| exceptions: token-indexed, 4-gram-indexed, and short-literal fallback */
      "||blocked-exc.example^\n"
      "@@/allow_tok_path/ok.js$script\n"
      "@@*allow_gram4_wild*\n"
      "@@/ok^$script\n"
      /* Short literal block rule (< 4-byte literal segment) stays in residual fallback */
      "/ad^$script\n"
      /* $badfilter cancelling a 4-gram rule and a non-|| exception */
      "*cancelled_gram4*\n"
      "*cancelled_gram4*$badfilter\n"
      "@@*cancelled_exc_gram4*\n"
      "@@*cancelled_exc_gram4*$badfilter\n");

  /* Boundary token rules */
  g_assert_true(engine.ShouldBlock("https://cdn.site.example/js/adbanner.js",
                                   "https://site.example/",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_true(engine.ShouldBlock("https://cdn.site.example/adslot_top.js",
                                   "https://site.example/",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://cdn.site.example/adslot_top.js",
                                    "https://site.example/",
                                    ResourceTypeMask::RT_IMAGE));

  /* Wildcard-adjacent rules */
  g_assert_true(engine.ShouldBlock("https://img.site.example/x_wildtrack_px_1.gif",
                                   "https://site.example/",
                                   ResourceTypeMask::RT_IMAGE));
  g_assert_true(engine.ShouldBlock("https://cdn.site.example/promo_hero_banner_v2.js",
                                   "https://site.example/",
                                   ResourceTypeMask::RT_SCRIPT));

  /* Multi-domain $domain= block & negation & multi-domain exception */
  g_assert_true(engine.ShouldBlock("https://cdn.other.example/sponsored/feed.js",
                                   "https://news.alpha.example/home",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://cdn.other.example/sponsored/feed.js",
                                    "https://vip.alpha.example/home",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://cdn.other.example/sponsored/feed.js",
                                    "https://sub.beta.example/home",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://cdn.other.example/sponsored/feed.js",
                                    "https://unrelated.example/home",
                                    ResourceTypeMask::RT_SCRIPT));

  /* Non-|| exceptions across token, 4-gram, and short-literal fallback */
  g_assert_true(engine.ShouldBlock("https://blocked-exc.example/ad.js",
                                   "https://site.example/",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://blocked-exc.example/allow_tok_path/ok.js",
                                    "https://site.example/",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://blocked-exc.example/x_allow_gram4_wild_y.js",
                                    "https://site.example/",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://blocked-exc.example/ok/file.js",
                                    "https://site.example/",
                                    ResourceTypeMask::RT_SCRIPT));

  /* Short literal pattern /ad^ still matches via residual fallback */
  g_assert_true(engine.ShouldBlock("https://clean.example/admin/ad/load.js",
                                   "https://clean.example/",
                                   ResourceTypeMask::RT_SCRIPT));
  g_assert_false(engine.ShouldBlock("https://clean.example/admin/load.js",
                                    "https://clean.example/",
                                    ResourceTypeMask::RT_SCRIPT));

  /* $badfilter cancels 4-gram block and 4-gram exception */
  g_assert_false(engine.ShouldBlock("https://clean.example/x_cancelled_gram4_y.js",
                                    "https://clean.example/",
                                    ResourceTypeMask::RT_SCRIPT));
  g_assert_true(engine.ShouldBlock("https://blocked-exc.example/x_cancelled_exc_gram4_y.js",
                                   "https://site.example/",
                                   ResourceTypeMask::RT_SCRIPT));
}

static void test_adblock_oversized_urls_and_site_util(void) {
  CefAdblockEngine engine;
  engine.SetEnabled(true);
  engine.LoadAdditionalRulesText(
      "*tail_tracker_999*\n"
      "||longhost-block.example^\n"
      "@@*tail_allow_888*\n");

  /* Oversized URL (> 1024 bytes) triggers heap fallback without truncating the tail */
  std::string long_path(1300, 'a');
  std::string long_blocked_url =
      "https://CDN.EXAMPLE.ORG/" + long_path + "/tail_tracker_999.js";
  g_assert_true(engine.ShouldBlock(long_blocked_url,
                                   "https://example.org/",
                                   ResourceTypeMask::RT_SCRIPT));

  std::string long_excepted_url =
      "https://longhost-block.example/" + long_path + "/tail_allow_888.js";
  g_assert_false(engine.ShouldBlock(long_excepted_url,
                                    "https://example.org/",
                                    ResourceTypeMask::RT_SCRIPT));

  /* Oversized first-party host (> 256 bytes) triggers fp_host heap fallback */
  std::string long_fp_host;
  for (int i = 0; i < 40; ++i) long_fp_host += "sublabel.";
  long_fp_host += "example.org";
  g_assert_cmpuint(long_fp_host.size(), >, 256);
  g_assert_true(engine.ShouldBlock("https://longhost-block.example/ad.js",
                                   "https://" + long_fp_host + "/page",
                                   ResourceTypeMask::RT_SCRIPT));

  /* Zero-allocation RegistrableSiteHost & IsSameSiteHost edge cases */
  g_assert_true(kajo_web::IsSameSiteHost("", "example.com"));
  g_assert_true(kajo_web::IsSameSiteHost("example.com", ""));
  g_assert_true(kajo_web::IsSameSiteHost("WWW.EXAMPLE.COM.", "api.example.com"));
  g_assert_false(kajo_web::IsSameSiteHost("example.com", "other.com"));
  g_assert_true(kajo_web::IsSameSiteHost("127.0.0.1", "127.0.0.1"));
  g_assert_false(kajo_web::IsSameSiteHost("127.0.0.1", "127.0.0.2"));
  g_assert_true(kajo_web::IsSameSiteHost("[::1]", "[::1]"));
  g_assert_false(kajo_web::IsSameSiteHost("[::1]", "[::2]"));
  const std::string reg_ip = kajo_web::RegistrableSiteHost("192.168.1.1.");
  const std::string reg_v6 = kajo_web::RegistrableSiteHost("[::1]");
  const std::string reg_local = kajo_web::RegistrableSiteHost("LOCALHOST.");
  g_assert_cmpstr(reg_ip.c_str(), ==, "192.168.1.1");
  g_assert_cmpstr(reg_v6.c_str(), ==, "[::1]");
  g_assert_cmpstr(reg_local.c_str(), ==, "localhost");

  /* All 21 multi-part TLDs */
  static constexpr const char *kMultiTlds[21] = {
      "co.uk", "org.uk", "ac.uk", "gov.uk",
      "com.au", "net.au", "org.au",
      "co.jp", "ne.jp", "or.jp",
      "com.br", "co.nz", "co.za", "co.kr",
      "com.cn", "com.tw", "com.hk",
      "co.in", "com.mx", "com.tr", "com.sg",
  };
  for (const char *tld : kMultiTlds) {
    const std::string a = std::string("WWW.SiteA.") + tld + ".";
    const std::string b = std::string("cdn.sitea.") + tld;
    const std::string c = std::string("cdn.siteb.") + tld;
    const std::string expected = std::string("sitea.") + tld;
    const std::string actual = kajo_web::RegistrableSiteHost(a);
    g_assert_cmpstr(actual.c_str(), ==, expected.c_str());
    g_assert_true(kajo_web::IsSameSiteHost(a, b));
    g_assert_false(kajo_web::IsSameSiteHost(a, c));
  }
}

static void test_adblock_fallback_regression_and_memory_cap(void) {
  kajo_web::FilterSnapshot snap;
  const std::string indexed_rules =
      "adbanner.js$script\n"
      "*wildtrackpx*\n"
      "/promo*banner*$script\n"
      "/sponsored/feed.js$domain=alpha.example|beta.example\n"
      "@@/sponsored/feed.js$domain=beta.example|gamma.example\n"
      "@@/metrics_v2/collect.js$script\n"
      "@@*allowgram4wild*\n"
      "@@allowboundary.js\n";
  CefAdblockEngine::ParseFilterTextInto(indexed_rules, snap);
  snap.Finalize();

  /* Every 4-byte-literal pattern must be indexed, leaving both fallback vectors empty. */
  g_assert_true(snap.generic_fallback.empty());
  g_assert_true(snap.exc_fallback.empty());
  g_assert_false(snap.generic_gram4_index.empty());
  g_assert_cmpuint(snap.generic_gram4_bits.size(), ==, 256U);
  g_assert_false(snap.exc_token_index.empty());
  g_assert_false(snap.exc_gram4_index.empty());
  g_assert_cmpuint(snap.exc_gram4_bits.size(), ==, 256U);
  g_assert_cmpuint(snap.domain_rule_index.size(), ==, 2U);
  g_assert_cmpuint(snap.exc_domain_rule_index.size(), ==, 2U);

  /* Short-literal patterns (< 4-byte literal segment) remain in residual fallback. */
  CefAdblockEngine::ParseFilterTextInto("/ad^$script\n@@/ok^$script\n", snap);
  snap.Finalize();
  g_assert_cmpuint(snap.generic_fallback.size(), ==, 1U);
  g_assert_cmpuint(snap.exc_fallback.size(), ==, 1U);

  /* Snapshot memory stays under 256 KB for ~2,400 mixed rules including 4-gram indices. */
  CefAdblockEngine engine;
  std::string bulk;
  bulk.reserve(256 * 1024);
  for (int i = 0; i < 1800; ++i) {
    bulk += "||tracker-" + std::to_string(i) + ".example.net^\n";
  }
  for (int i = 0; i < 300; ++i) {
    bulk += "*promo_slot_" + std::to_string(i) + "*\n";
  }
  for (int i = 0; i < 300; ++i) {
    bulk += "@@*allow_slot_" + std::to_string(i) + "*\n";
  }
  engine.LoadAdditionalRulesText(bulk);
  g_assert_cmpuint(engine.GetSnapshotMemoryBytes(), >, 0);
  g_assert_cmpuint(engine.GetSnapshotMemoryBytes(), <, 256U * 1024U);
}

int main(int argc, char** argv) {
  g_test_init(&argc, &argv, nullptr);
  g_test_add_func("/web_cef/adblock/rules_and_blocking", test_adblock_rules_and_blocking);
  g_test_add_func("/web_cef/adblock/cosmetic_and_allowlist", test_adblock_cosmetic_and_allowlist);
  g_test_add_func("/web_cef/adblock/tab_counters", test_adblock_tab_counters);
  g_test_add_func("/web_cef/adblock/token_index_and_exceptions", test_adblock_token_index_and_exceptions);
  g_test_add_func("/web_cef/adblock/compact_footprint_and_cosmetic_cap",
                  test_adblock_compact_footprint_and_cosmetic_cap);
  g_test_add_func("/web_cef/adblock/cosmetic_exceptions", test_adblock_cosmetic_exceptions);
  g_test_add_func("/web_cef/adblock/site_exc_badfilter_types",
                  test_adblock_site_exceptions_badfilter_and_types);
  g_test_add_func("/web_cef/adblock/indexed_fallbacks_and_multidomain",
                  test_adblock_indexed_fallbacks_and_multidomain);
  g_test_add_func("/web_cef/adblock/oversized_urls_and_site_util",
                  test_adblock_oversized_urls_and_site_util);
  g_test_add_func("/web_cef/adblock/fallback_regression_and_memory_cap",
                  test_adblock_fallback_regression_and_memory_cap);
  return g_test_run();
}
