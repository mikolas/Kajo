#include "web_cef/cef_adblock.h"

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
  return g_test_run();
}
