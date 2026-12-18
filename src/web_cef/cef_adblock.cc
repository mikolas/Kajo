#include "cef_adblock.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

#ifdef __GLIBC__
#include <malloc.h>
#endif

#include "web_cef/cef_site_util.h"

namespace fs = std::filesystem;

namespace kajo_web {
namespace {

constexpr size_t kMaxGlobalCosmeticStored = 400;
constexpr size_t kMaxGlobalCosmeticInjected = 250;
constexpr size_t kMaxDomainCosmeticInjected = 128;
constexpr size_t kGram4BitsetWords = 256; // 256 * 8 = 2048 bytes (2 KiB, 16384 bits)
constexpr size_t kUrlStackBufSize = 1024;
constexpr size_t kHostStackBufSize = 256;

const char *kBuiltinBaselineRules = R"ABP(
! Kajo Web baseline ad & telemetry filters (active before external lists sync)
||doubleclick.net^
||googlesyndication.com^
||googleadservices.com^
||adservice.google.com^
||adservice.google.fi^
||pagead2.googlesyndication.com^
||tpc.googlesyndication.com^
||google-analytics.com^
||googletagmanager.com^
||connect.facebook.net/signals/$third-party
||scorecardresearch.com^
||amazon-adsystem.com^
||adnxs.com^
||taboola.com^
||outbrain.com^
||criteo.com^
||rubiconproject.com^
||pubmatic.com^
||openx.net^
||casalemedia.com^
||youtube.com/pagead/
||youtube.com/api/stats/ads
||youtube.com/get_midroll_info
||youtube.com/ptracking
||youtube.com/api/stats/qoe?adformat=$xhr
youtube.com##ytd-ad-slot-renderer
youtube.com##ytd-display-ad-renderer
youtube.com##ytd-promoted-sparkles-web-renderer
youtube.com##ytd-companion-slot-renderer
youtube.com###player-ads
youtube.com###masthead-ad
youtube.com##.ytp-ad-overlay-container
)ABP";

std::string ToLowerAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char c : sv) {
    out.push_back(ToLowerAsciiChar(c));
  }
  return out;
}

void CopyLowerAscii(std::string_view src, char *dst) {
  for (size_t i = 0; i < src.size(); ++i) {
    dst[i] = ToLowerAsciiChar(static_cast<unsigned char>(src[i]));
  }
}

std::string_view TrimAsciiView(std::string_view sv) {
  size_t a = 0;
  while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a])))
    ++a;
  size_t b = sv.size();
  while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1])))
    --b;
  return sv.substr(a, b - a);
}

bool SplitHostAndRestViews(std::string_view url, std::string_view &out_host,
                           std::string_view &out_rest) {
  auto pos = url.find("://");
  if (pos == std::string_view::npos)
    return false;
  std::string_view scheme = url.substr(0, pos);
  if (!EqualsIgnoreCaseAscii(scheme, "http") &&
      !EqualsIgnoreCaseAscii(scheme, "https") &&
      !EqualsIgnoreCaseAscii(scheme, "ws") &&
      !EqualsIgnoreCaseAscii(scheme, "wss")) {
    return false;
  }
  std::string_view after = url.substr(pos + 3);
  auto slash = after.find('/');
  auto q = after.find('?');
  auto end_auth = std::min(slash == std::string_view::npos ? after.size() : slash,
                           q == std::string_view::npos ? after.size() : q);
  std::string_view auth = after.substr(0, end_auth);
  if (auto at = auth.rfind('@'); at != std::string_view::npos)
    auth = auth.substr(at + 1);
  if (!auth.empty() && auth.front() == '[') {
    auto close = auth.find(']');
    if (close != std::string_view::npos)
      auth = auth.substr(0, close + 1);
  } else if (auto colon = auth.rfind(':'); colon != std::string_view::npos) {
    auth = auth.substr(0, colon);
  }
  while (!auth.empty() && auth.back() == '.')
    auth.remove_suffix(1);
  if (auth.empty())
    return false;
  out_host = auth;
  out_rest = end_auth < after.size() ? after.substr(end_auth) : std::string_view("/");
  return true;
}

bool HostMatchesOrSubdomain(std::string_view host, std::string_view target) {
  if (host == target)
    return true;
  if (host.size() <= target.size() + 1)
    return false;
  size_t off = host.size() - target.size();
  return host[off - 1] == '.' && host.compare(off, target.size(), target) == 0;
}

bool HasDomainInSortedStrings(std::string_view host,
                              const std::vector<std::string> &sorted_hosts) {
  if (host.empty() || sorted_hosts.empty())
    return false;
  auto contains = [&](std::string_view key) -> bool {
    auto it = std::lower_bound(
        sorted_hosts.begin(), sorted_hosts.end(), key,
        [](const std::string &s, std::string_view k) {
          return std::string_view(s) < k;
        });
    return it != sorted_hosts.end() && std::string_view(*it) == key;
  };
  if (contains(host))
    return true;
  size_t pos = 0;
  while ((pos = host.find('.', pos)) != std::string_view::npos) {
    ++pos;
    if (pos < host.size() && contains(host.substr(pos)))
      return true;
  }
  return false;
}

bool HasDomainInSortedSpans(std::string_view host,
                            const FilterSnapshot &snap,
                            const std::vector<StrSpan> &sorted_spans) {
  if (host.empty() || sorted_spans.empty())
    return false;
  auto contains = [&](std::string_view key) -> bool {
    auto it = std::lower_bound(
        sorted_spans.begin(), sorted_spans.end(), key,
        [&](StrSpan sp, std::string_view k) { return snap.View(sp) < k; });
    return it != sorted_spans.end() && snap.View(*it) == key;
  };
  if (contains(host))
    return true;
  size_t pos = 0;
  while ((pos = host.find('.', pos)) != std::string_view::npos) {
    ++pos;
    if (pos < host.size() && host.find('.', pos) != std::string_view::npos &&
        contains(host.substr(pos))) {
      return true;
    }
  }
  return false;
}

template <typename Fn>
bool ForEachIndexedMatch(const FilterSnapshot &snap,
                         const std::vector<KeyedIdx> &index,
                         std::string_view key,
                         Fn &&fn) {
  if (index.empty() || key.empty())
    return false;
  auto it = std::lower_bound(
      index.begin(), index.end(), key,
      [&](const KeyedIdx &entry, std::string_view k) {
        return snap.View(entry.key) < k;
      });
  for (; it != index.end() && snap.View(it->key) == key; ++it) {
    if (fn(it->idx))
      return true;
  }
  return false;
}

bool IsSameSite(std::string_view a, std::string_view b) {
  return IsSameSiteHost(a, b);
}

inline uint32_t PackGram4(const char *p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

inline uint32_t Gram4BitIndex1(uint32_t gram) {
  return (gram * 2654435761u) >> 18;
}

inline uint32_t Gram4BitIndex2(uint32_t gram) {
  return ((gram ^ (gram >> 16)) * 2246822519u) >> 18;
}

inline uint32_t HashToken32(std::string_view sv) {
  uint32_t h = 2166136261u;
  for (unsigned char c : sv) {
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

bool IsCommonGram4(std::string_view g) {
  static constexpr std::string_view kCommon4[] = {
      "http", "ttps", "ttp:", "tp:/", "p://", "://w", "www.", ".com",
      ".net", ".org", ".php", ".htm", "html", "cdn.", "img.", "api.",
      "app.", "web.", ".js?", "/js/", ".gif", ".png", ".jpg", ".css",
  };
  for (std::string_view c : kCommon4) {
    if (g == c)
      return true;
  }
  return false;
}

bool ExtractBestGram4(std::string_view pat, uint32_t &out_gram) {
  bool found = false;
  int best_score = std::numeric_limits<int>::min();
  size_t i = 0;
  while (i < pat.size()) {
    while (i < pat.size() && (pat[i] == '*' || pat[i] == '^'))
      ++i;
    const size_t seg_start = i;
    while (i < pat.size() && pat[i] != '*' && pat[i] != '^')
      ++i;
    if (i - seg_start < 4)
      continue;
    for (size_t j = seg_start; j + 4 <= i; ++j) {
      std::string_view g = pat.substr(j, 4);
      int score = 0;
      for (unsigned char c : g) {
        if (c >= '0' && c <= '9')
          score += 4;
        else if (c >= 'a' && c <= 'z')
          score += 3;
        else if (c == '_' || c == '-' || c == '=' || c == '?' || c == '&')
          score += 2;
        else
          score += 1;
      }
      if (IsCommonGram4(g))
        score -= 20;
      if (!found || score > best_score) {
        best_score = score;
        out_gram = PackGram4(g.data());
        found = true;
      }
    }
  }
  return found;
}

bool IsPlainDomainString(std::string_view sv) {
  if (sv.empty() || sv.size() > 253)
    return false;
  for (unsigned char c : sv) {
    if (!(std::isalnum(c) || c == '.' || c == '-'))
      return false;
  }
  return sv.find('.') != std::string_view::npos;
}

inline bool IsAlnumLowerChar(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool IsCommonUrlToken(std::string_view tok) {
  static constexpr const char *kCommon[] = {
      "com", "net", "org", "www", "http", "https", "html", "htm",
      "php", "cdn", "api", "static", "img", "css", "app", "web",
  };
  for (const char *c : kCommon) {
    if (tok == c)
      return true;
  }
  return false;
}

std::string_view ExtractBestInteriorToken(std::string_view pat) {
  std::string_view best;
  int best_score = -1;
  size_t i = 0;
  while (i < pat.size()) {
    while (i < pat.size() && !IsAlnumLowerChar(static_cast<unsigned char>(pat[i]))) {
      ++i;
    }
    size_t start = i;
    while (i < pat.size() && IsAlnumLowerChar(static_cast<unsigned char>(pat[i]))) {
      ++i;
    }
    size_t end = i;
    if (end - start < 3)
      continue;
    if (start == 0 || end >= pat.size())
      continue;
    if (pat[start - 1] == '*' || pat[end] == '*')
      continue;

    std::string_view cand = pat.substr(start, end - start);
    int score = static_cast<int>(cand.size()) * 4;
    if (IsCommonUrlToken(cand))
      score -= 24;
    if (score > best_score) {
      best_score = score;
      best = cand;
    }
  }
  return best;
}

bool WildcardMatch(std::string_view text, std::string_view pat) {
  if (pat.empty())
    return true;
  if (pat.find('*') == std::string_view::npos &&
      pat.find('^') == std::string_view::npos) {
    return text.find(pat) != std::string_view::npos;
  }
  size_t cur = 0;
  size_t p_idx = 0;
  while (p_idx < pat.size()) {
    size_t star = pat.find('*', p_idx);
    std::string_view seg = (star == std::string_view::npos)
                               ? pat.substr(p_idx)
                               : pat.substr(p_idx, star - p_idx);
    if (!seg.empty()) {
      bool sep_end = false;
      if (seg.back() == '^') {
        sep_end = true;
        seg.remove_suffix(1);
      }
      if (!seg.empty()) {
        size_t search_from = cur;
        bool matched_seg = false;
        while (search_from < text.size()) {
          size_t found = text.find(seg, search_from);
          if (found == std::string_view::npos)
            return false;
          size_t end_pos = found + seg.size();
          if (sep_end && end_pos < text.size()) {
            unsigned char ch = static_cast<unsigned char>(text[end_pos]);
            if (std::isalnum(ch) || ch == '_' || ch == '-' || ch == '.' || ch == '%') {
              search_from = found + 1;
              continue;
            }
          }
          cur = end_pos;
          matched_seg = true;
          break;
        }
        if (!matched_seg)
          return false;
      }
    }
    if (star == std::string_view::npos)
      break;
    p_idx = star + 1;
  }
  return true;
}

bool MatchRule(const FilterSnapshot &snap, const CompactNetRule &r,
               std::string_view host, std::string_view host_and_rest,
               std::string_view fp_host, bool is_third_party,
               uint32_t rt_mask) {
  if ((r.type_mask & rt_mask) == 0)
    return false;
  if (r.third_party_req == 1 && !is_third_party)
    return false;
  if (r.third_party_req == -1 && is_third_party)
    return false;

  if (!r.domain_anchor.empty() &&
      !HostMatchesOrSubdomain(host, snap.View(r.domain_anchor))) {
    return false;
  }

  for (uint16_t i = 0; i < r.exc_len; ++i) {
    if (HostMatchesOrSubdomain(fp_host, snap.View(snap.domain_pool[r.exc_off + i])))
      return false;
  }
  if (r.inc_len > 0) {
    bool ok = false;
    for (uint16_t i = 0; i < r.inc_len; ++i) {
      if (HostMatchesOrSubdomain(fp_host, snap.View(snap.domain_pool[r.inc_off + i]))) {
        ok = true;
        break;
      }
    }
    if (!ok)
      return false;
  }

  if (r.pattern.empty())
    return true;
  std::string_view pat = snap.View(r.pattern);
  if (!r.domain_anchor.empty()) {
    if (host.size() > host_and_rest.size())
      return false;
    return WildcardMatch(host_and_rest.substr(host.size()), pat);
  }
  return WildcardMatch(host_and_rest, pat);
}

struct ParsedRuleOptions {
  uint32_t type_mask = RT_ANY;
  int8_t third_party_req = 0;
  bool has_net_types = false;
  bool opt_document = false;
  bool opt_elemhide = false;
  bool opt_generichide = false;
  bool opt_badfilter = false;
  std::vector<std::string> include_domains;
  std::vector<std::string> exclude_domains;
};

std::string MakeBadfilterDomainKey(bool is_exc, std::string_view dom) {
  std::string out(is_exc ? "ed:" : "bd:");
  out.append(dom.data(), dom.size());
  return out;
}

std::string MakeBadfilterRuleKey(bool is_exc,
                                 std::string_view dom,
                                 std::string_view pat,
                                 uint32_t type_mask,
                                 int8_t third_party_req) {
  std::string out(is_exc ? "er:" : "br:");
  out.append(dom.data(), dom.size());
  out.push_back('|');
  out.append(pat.data(), pat.size());
  out.push_back('|');
  out += std::to_string(type_mask);
  out.push_back('|');
  out += std::to_string(static_cast<int>(third_party_req));
  return out;
}

bool ParseOptions(std::string_view opts_sv, ParsedRuleOptions &out) {
  uint32_t include_mask = 0;
  uint32_t exclude_mask = 0;
  size_t pos = 0;
  while (pos < opts_sv.size()) {
    size_t comma = opts_sv.find(',', pos);
    std::string_view tok = (comma == std::string_view::npos)
                               ? opts_sv.substr(pos)
                               : opts_sv.substr(pos, comma - pos);
    pos = (comma == std::string_view::npos) ? opts_sv.size() : comma + 1;
    std::string opt = ToLowerAscii(TrimAsciiView(tok));
    if (opt.empty())
      continue;
    if (opt == "third-party" || opt == "3p") {
      out.third_party_req = 1;
    } else if (opt == "~third-party" || opt == "~3p" || opt == "first-party" || opt == "1p") {
      out.third_party_req = -1;
    } else if (opt.rfind("domain=", 0) == 0) {
      std::string_view doms = std::string_view(opt).substr(7);
      size_t dp = 0;
      while (dp < doms.size()) {
        size_t bar = doms.find('|', dp);
        std::string_view d = (bar == std::string_view::npos)
                                 ? doms.substr(dp)
                                 : doms.substr(dp, bar - dp);
        dp = (bar == std::string_view::npos) ? doms.size() : bar + 1;
        if (d.empty())
          continue;
        if (d.front() == '~')
          out.exclude_domains.emplace_back(d.substr(1));
        else
          out.include_domains.emplace_back(d);
      }
    } else if (opt == "document" || opt == "doc") {
      out.opt_document = true;
    } else if (opt == "elemhide" || opt == "ehide") {
      out.opt_elemhide = true;
    } else if (opt == "generichide" || opt == "ghide") {
      out.opt_generichide = true;
    } else if (opt == "badfilter") {
      out.opt_badfilter = true;
    } else if (opt == "script") {
      include_mask |= RT_SCRIPT;
      out.has_net_types = true;
    } else if (opt == "~script") {
      exclude_mask |= RT_SCRIPT;
      out.has_net_types = true;
    } else if (opt == "image") {
      include_mask |= RT_IMAGE;
      out.has_net_types = true;
    } else if (opt == "~image") {
      exclude_mask |= RT_IMAGE;
      out.has_net_types = true;
    } else if (opt == "stylesheet" || opt == "css") {
      include_mask |= RT_STYLESHEET;
      out.has_net_types = true;
    } else if (opt == "~stylesheet" || opt == "~css") {
      exclude_mask |= RT_STYLESHEET;
      out.has_net_types = true;
    } else if (opt == "xmlhttprequest" || opt == "xhr" || opt == "fetch") {
      include_mask |= RT_XHR;
      out.has_net_types = true;
    } else if (opt == "~xmlhttprequest" || opt == "~xhr" || opt == "~fetch") {
      exclude_mask |= RT_XHR;
      out.has_net_types = true;
    } else if (opt == "subdocument" || opt == "frame") {
      include_mask |= RT_SUBDOCUMENT;
      out.has_net_types = true;
    } else if (opt == "~subdocument" || opt == "~frame") {
      exclude_mask |= RT_SUBDOCUMENT;
      out.has_net_types = true;
    } else if (opt == "font") {
      include_mask |= RT_FONT;
      out.has_net_types = true;
    } else if (opt == "~font") {
      exclude_mask |= RT_FONT;
      out.has_net_types = true;
    } else if (opt == "media") {
      include_mask |= RT_MEDIA;
      out.has_net_types = true;
    } else if (opt == "~media") {
      exclude_mask |= RT_MEDIA;
      out.has_net_types = true;
    } else if (opt == "ping" || opt == "beacon") {
      include_mask |= RT_PING;
      out.has_net_types = true;
    } else if (opt == "~ping" || opt == "~beacon") {
      exclude_mask |= RT_PING;
      out.has_net_types = true;
    } else if (opt == "websocket") {
      include_mask |= RT_WEBSOCKET;
      out.has_net_types = true;
    } else if (opt == "~websocket") {
      exclude_mask |= RT_WEBSOCKET;
      out.has_net_types = true;
    } else if (opt == "object" || opt == "object-subrequest") {
      include_mask |= RT_OBJECT;
      out.has_net_types = true;
    } else if (opt == "~object" || opt == "~object-subrequest") {
      exclude_mask |= RT_OBJECT;
      out.has_net_types = true;
    } else if (opt == "other") {
      include_mask |= RT_OTHER;
      out.has_net_types = true;
    } else if (opt == "~other") {
      exclude_mask |= RT_OTHER;
      out.has_net_types = true;
    } else if (opt == "important" || opt == "match-case") {
      // Supported implicitly.
    } else {
      return false;
    }
  }
  if (include_mask != 0)
    out.type_mask = include_mask & ~exclude_mask;
  else if (exclude_mask != 0)
    out.type_mask = RT_ANY & ~exclude_mask;
  return out.type_mask != 0;
}

bool HasUnsupportedProceduralCss(std::string_view sel) {
  if (sel.find(":has-text(") != std::string_view::npos ||
      sel.find(":-abp-") != std::string_view::npos ||
      sel.find(":upward(") != std::string_view::npos ||
      sel.find(":style(") != std::string_view::npos ||
      sel.find(":xpath(") != std::string_view::npos ||
      sel.find(":matches-path(") != std::string_view::npos ||
      sel.find(":matches-css") != std::string_view::npos ||
      sel.find(":min-text-length(") != std::string_view::npos ||
      sel.find(":watch-attr(") != std::string_view::npos ||
      sel.find(":others(") != std::string_view::npos ||
      sel.find(":remove(") != std::string_view::npos ||
      sel.find(":remove-attr(") != std::string_view::npos ||
      sel.find(":remove-class(") != std::string_view::npos ||
      sel.find(":nth-ancestor(") != std::string_view::npos ||
      sel.find('{') != std::string_view::npos ||
      sel.find('}') != std::string_view::npos ||
      sel.find('\n') != std::string_view::npos ||
      sel.find('\r') != std::string_view::npos) {
    return true;
  }
  int paren_depth = 0;
  int bracket_depth = 0;
  for (char c : sel) {
    if (c == '(')
      ++paren_depth;
    else if (c == ')' && --paren_depth < 0)
      return true;
    else if (c == '[')
      ++bracket_depth;
    else if (c == ']' && --bracket_depth < 0)
      return true;
  }
  return paren_depth != 0 || bracket_depth != 0;
}

void AppendDomainSlice(FilterSnapshot &snap,
                       const std::vector<std::string> &domains,
                       uint32_t *out_off,
                       uint16_t *out_len) {
  if (domains.empty()) {
    *out_off = 0;
    *out_len = 0;
    return;
  }
  *out_off = static_cast<uint32_t>(snap.domain_pool.size());
  const size_t n = std::min<size_t>(domains.size(), std::numeric_limits<uint16_t>::max());
  for (size_t i = 0; i < n; ++i) {
    snap.domain_pool.push_back(snap.Intern(domains[i]));
  }
  *out_len = static_cast<uint16_t>(n);
}

std::string NormalizeHostArg(const std::string &host_or_url) {
  std::string h;
  if (host_or_url.find("://") != std::string::npos) {
    h = CefAdblockEngine::ExtractHost(host_or_url);
  } else {
    h = ToLowerAscii(TrimAsciiView(host_or_url));
  }
  if (h.rfind("www.", 0) == 0 && h.find('.', 4) != std::string::npos) {
    h = h.substr(4);
  }
  return h;
}

} // namespace

void FilterSnapshot::Finalize() {
  auto span_less = [this](StrSpan a, StrSpan b) { return View(a) < View(b); };
  auto span_eq = [this](StrSpan a, StrSpan b) { return View(a) == View(b); };
  auto keyed_less = [this](const KeyedIdx &a, const KeyedIdx &b) {
    std::string_view ka = View(a.key);
    std::string_view kb = View(b.key);
    if (ka != kb)
      return ka < kb;
    return a.idx < b.idx;
  };

  if (!badfilter_keys.empty()) {
    auto is_bad_dom = [&](bool is_exc, StrSpan sp) {
      return badfilter_keys.count(MakeBadfilterDomainKey(is_exc, View(sp))) > 0;
    };
    auto is_bad_rule = [&](const CompactNetRule &r) {
      return badfilter_keys.count(MakeBadfilterRuleKey(
                 r.is_exception, View(r.domain_anchor), View(r.pattern),
                 r.type_mask, r.third_party_req)) > 0;
    };
    block_domains.erase(
        std::remove_if(block_domains.begin(), block_domains.end(),
                       [&](StrSpan sp) { return is_bad_dom(false, sp); }),
        block_domains.end());
    exc_domains.erase(
        std::remove_if(exc_domains.begin(), exc_domains.end(),
                       [&](StrSpan sp) { return is_bad_dom(true, sp); }),
        exc_domains.end());
    domain_rule_index.erase(
        std::remove_if(domain_rule_index.begin(), domain_rule_index.end(),
                       [&](const KeyedIdx &k) {
                         return is_bad_rule(domain_rule_storage[k.idx]);
                       }),
        domain_rule_index.end());
    exc_domain_rule_index.erase(
        std::remove_if(exc_domain_rule_index.begin(), exc_domain_rule_index.end(),
                       [&](const KeyedIdx &k) {
                         return is_bad_rule(exc_domain_rule_storage[k.idx]);
                       }),
        exc_domain_rule_index.end());
    generic_token_index.erase(
        std::remove_if(generic_token_index.begin(), generic_token_index.end(),
                       [&](const KeyedIdx &k) {
                         return is_bad_rule(generic_rules[k.idx]);
                       }),
        generic_token_index.end());
    generic_gram4_index.erase(
        std::remove_if(generic_gram4_index.begin(), generic_gram4_index.end(),
                       [&](const KeyedGram4Idx &k) {
                         return is_bad_rule(generic_rules[k.idx]);
                       }),
        generic_gram4_index.end());
    generic_fallback.erase(
        std::remove_if(generic_fallback.begin(), generic_fallback.end(),
                       [&](uint32_t idx) { return is_bad_rule(generic_rules[idx]); }),
        generic_fallback.end());
    exc_token_index.erase(
        std::remove_if(exc_token_index.begin(), exc_token_index.end(),
                       [&](const KeyedIdx &k) {
                         return is_bad_rule(exc_rules[k.idx]);
                       }),
        exc_token_index.end());
    exc_gram4_index.erase(
        std::remove_if(exc_gram4_index.begin(), exc_gram4_index.end(),
                       [&](const KeyedGram4Idx &k) {
                         return is_bad_rule(exc_rules[k.idx]);
                       }),
        exc_gram4_index.end());
    exc_fallback.erase(
        std::remove_if(exc_fallback.begin(), exc_fallback.end(),
                       [&](uint32_t idx) { return is_bad_rule(exc_rules[idx]); }),
        exc_fallback.end());
    badfilter_keys.clear();
  }

  auto gram4_less = [](const KeyedGram4Idx &a, const KeyedGram4Idx &b) {
    if (a.gram != b.gram)
      return a.gram < b.gram;
    return a.idx < b.idx;
  };
  auto build_gram4_bits = [](const std::vector<KeyedGram4Idx> &index,
                             std::vector<uint64_t> &bits) {
    if (index.empty()) {
      bits.clear();
      return;
    }
    bits.assign(kGram4BitsetWords, 0);
    for (const auto &entry : index) {
      const uint32_t b1 = Gram4BitIndex1(entry.gram);
      const uint32_t b2 = Gram4BitIndex2(entry.gram);
      bits[b1 >> 6] |= (uint64_t{1} << (b1 & 63));
      bits[b2 >> 6] |= (uint64_t{1} << (b2 & 63));
    }
  };

  std::sort(block_domains.begin(), block_domains.end(), span_less);
  block_domains.erase(std::unique(block_domains.begin(), block_domains.end(), span_eq),
                      block_domains.end());

  std::sort(exc_domains.begin(), exc_domains.end(), span_less);
  exc_domains.erase(std::unique(exc_domains.begin(), exc_domains.end(), span_eq),
                    exc_domains.end());

  std::sort(doc_exc_domains.begin(), doc_exc_domains.end(), span_less);
  doc_exc_domains.erase(std::unique(doc_exc_domains.begin(), doc_exc_domains.end(), span_eq),
                        doc_exc_domains.end());

  std::sort(elemhide_exc_domains.begin(), elemhide_exc_domains.end(), span_less);
  elemhide_exc_domains.erase(
      std::unique(elemhide_exc_domains.begin(), elemhide_exc_domains.end(), span_eq),
      elemhide_exc_domains.end());

  std::sort(generichide_exc_domains.begin(), generichide_exc_domains.end(), span_less);
  generichide_exc_domains.erase(
      std::unique(generichide_exc_domains.begin(), generichide_exc_domains.end(), span_eq),
      generichide_exc_domains.end());

  std::sort(domain_rule_index.begin(), domain_rule_index.end(), keyed_less);
  std::sort(exc_domain_rule_index.begin(), exc_domain_rule_index.end(), keyed_less);
  std::sort(generic_token_index.begin(), generic_token_index.end(), keyed_less);
  if (generic_token_index.empty()) {
    generic_token_bits.clear();
  } else {
    generic_token_bits.assign(kGram4BitsetWords, 0);
    for (const auto &entry : generic_token_index) {
      const uint32_t h = HashToken32(View(entry.key));
      const uint32_t b1 = Gram4BitIndex1(h);
      const uint32_t b2 = Gram4BitIndex2(h);
      generic_token_bits[b1 >> 6] |= (uint64_t{1} << (b1 & 63));
      generic_token_bits[b2 >> 6] |= (uint64_t{1} << (b2 & 63));
    }
  }
  std::sort(generic_gram4_index.begin(), generic_gram4_index.end(), gram4_less);
  build_gram4_bits(generic_gram4_index, generic_gram4_bits);
  std::sort(exc_token_index.begin(), exc_token_index.end(), keyed_less);
  std::sort(exc_gram4_index.begin(), exc_gram4_index.end(), gram4_less);
  build_gram4_bits(exc_gram4_index, exc_gram4_bits);
  std::sort(domain_cosmetic_index.begin(), domain_cosmetic_index.end(), keyed_less);
  std::sort(domain_cosmetic_exc_index.begin(), domain_cosmetic_exc_index.end(), keyed_less);

  arena.shrink_to_fit();
  domain_pool.shrink_to_fit();
  block_domains.shrink_to_fit();
  exc_domains.shrink_to_fit();
  doc_exc_domains.shrink_to_fit();
  elemhide_exc_domains.shrink_to_fit();
  generichide_exc_domains.shrink_to_fit();
  domain_rule_storage.shrink_to_fit();
  domain_rule_index.shrink_to_fit();
  exc_domain_rule_storage.shrink_to_fit();
  exc_domain_rule_index.shrink_to_fit();
  generic_rules.shrink_to_fit();
  generic_token_index.shrink_to_fit();
  generic_token_bits.shrink_to_fit();
  generic_gram4_index.shrink_to_fit();
  generic_gram4_bits.shrink_to_fit();
  generic_fallback.shrink_to_fit();
  exc_rules.shrink_to_fit();
  exc_token_index.shrink_to_fit();
  exc_gram4_index.shrink_to_fit();
  exc_gram4_bits.shrink_to_fit();
  exc_fallback.shrink_to_fit();
  global_cosmetic.shrink_to_fit();
  domain_cosmetic_storage.shrink_to_fit();
  domain_cosmetic_index.shrink_to_fit();
  global_cosmetic_exc.shrink_to_fit();
  domain_cosmetic_exc_storage.shrink_to_fit();
  domain_cosmetic_exc_index.shrink_to_fit();
}

size_t FilterSnapshot::MemoryFootprintBytes() const {
  return arena.capacity() +
         domain_pool.capacity() * sizeof(StrSpan) +
         block_domains.capacity() * sizeof(StrSpan) +
         exc_domains.capacity() * sizeof(StrSpan) +
         doc_exc_domains.capacity() * sizeof(StrSpan) +
         elemhide_exc_domains.capacity() * sizeof(StrSpan) +
         generichide_exc_domains.capacity() * sizeof(StrSpan) +
         domain_rule_storage.capacity() * sizeof(CompactNetRule) +
         domain_rule_index.capacity() * sizeof(KeyedIdx) +
         exc_domain_rule_storage.capacity() * sizeof(CompactNetRule) +
         exc_domain_rule_index.capacity() * sizeof(KeyedIdx) +
         generic_rules.capacity() * sizeof(CompactNetRule) +
         generic_token_index.capacity() * sizeof(KeyedIdx) +
         generic_token_bits.capacity() * sizeof(uint64_t) +
         generic_gram4_index.capacity() * sizeof(KeyedGram4Idx) +
         generic_gram4_bits.capacity() * sizeof(uint64_t) +
         generic_fallback.capacity() * sizeof(uint32_t) +
         exc_rules.capacity() * sizeof(CompactNetRule) +
         exc_token_index.capacity() * sizeof(KeyedIdx) +
         exc_gram4_index.capacity() * sizeof(KeyedGram4Idx) +
         exc_gram4_bits.capacity() * sizeof(uint64_t) +
         exc_fallback.capacity() * sizeof(uint32_t) +
         global_cosmetic.capacity() * sizeof(CompactCosmeticRule) +
         domain_cosmetic_storage.capacity() * sizeof(CompactCosmeticRule) +
         domain_cosmetic_index.capacity() * sizeof(KeyedIdx) +
         global_cosmetic_exc.capacity() * sizeof(CompactCosmeticRule) +
         domain_cosmetic_exc_storage.capacity() * sizeof(CompactCosmeticRule) +
         domain_cosmetic_exc_index.capacity() * sizeof(KeyedIdx);
}

const std::vector<FilterListSpec> &GetDefaultFilterListSpecs() {
  static const std::vector<FilterListSpec> kSpecs = {
      {"easylist", "EasyList", "https://easylist.to/easylist/easylist.txt"},
      {"easyprivacy", "EasyPrivacy",
       "https://easylist.to/easylist/easyprivacy.txt"},
      {"regional-fi", "EasyList Finland",
       "https://raw.githubusercontent.com/finnish-easylist-addition/"
       "finnish-easylist-addition/gh-pages/Finland_adb.txt"},
      {"nordic", "Nordic Filters",
       "https://raw.githubusercontent.com/DandelionSprout/adfilt/master/"
       "NorwegianExperimentalList%20alternate%20versions/"
       "NordicFiltersABP-Inclusion.txt"},
      {"cookies", "Fanboy Cookie Notices",
       "https://secure.fanboy.co.nz/fanboy-cookiemonster.txt"},
  };
  return kSpecs;
}

std::string CefAdblockEngine::ExtractHost(const std::string &url) {
  std::string_view host, rest;
  if (SplitHostAndRestViews(url, host, rest))
    return ToLowerAscii(host);
  return "";
}

size_t CefAdblockEngine::ParseFilterStreamInto(std::istream &in,
                                               FilterSnapshot &snap) {
  std::string line;
  size_t added = 0;

  while (std::getline(in, line)) {
    std::string_view trimmed = TrimAsciiView(line);
    if (trimmed.empty() || trimmed[0] == '!' || trimmed[0] == '[')
      continue;
    if (trimmed[0] == '#' &&
        (trimmed.size() == 1 || (trimmed[1] != '#' && trimmed[1] != '@' &&
                                 trimmed[1] != '?'))) {
      continue;
    }

    // Cosmetic exception: [domains]#@#selector
    auto exc_hh = trimmed.find("#@#");
    if (exc_hh != std::string_view::npos) {
      std::string_view prefix = trimmed.substr(0, exc_hh);
      std::string_view sel = TrimAsciiView(trimmed.substr(exc_hh + 3));
      if (sel.empty() || sel.front() == '+' || HasUnsupportedProceduralCss(sel) ||
          sel.find('{') != std::string_view::npos) {
        continue;
      }
      if (prefix.empty()) {
        CompactCosmeticRule cr;
        cr.selector = snap.Intern(sel);
        snap.global_cosmetic_exc.push_back(cr);
        ++added;
      } else {
        std::vector<std::string> inc;
        std::vector<std::string> exc;
        size_t p = 0;
        std::string low_p = ToLowerAscii(prefix);
        while (p < low_p.size()) {
          size_t c = low_p.find(',', p);
          std::string_view tok = (c == std::string::npos)
                                     ? std::string_view(low_p).substr(p)
                                     : std::string_view(low_p).substr(p, c - p);
          p = (c == std::string::npos) ? low_p.size() : c + 1;
          std::string_view t = TrimAsciiView(tok);
          if (t.empty())
            continue;
          if (t[0] == '~')
            exc.emplace_back(t.substr(1));
          else
            inc.emplace_back(t);
        }
        if (inc.empty()) {
          CompactCosmeticRule cr;
          cr.selector = snap.Intern(sel);
          AppendDomainSlice(snap, exc, &cr.exc_off, &cr.exc_len);
          snap.global_cosmetic_exc.push_back(cr);
          ++added;
        } else {
          CompactCosmeticRule cr;
          cr.selector = snap.Intern(sel);
          AppendDomainSlice(snap, exc, &cr.exc_off, &cr.exc_len);
          const uint32_t cidx = static_cast<uint32_t>(snap.domain_cosmetic_exc_storage.size());
          snap.domain_cosmetic_exc_storage.push_back(cr);
          for (const auto &d : inc) {
            snap.domain_cosmetic_exc_index.push_back({snap.Intern(d), cidx});
          }
          ++added;
        }
      }
      continue;
    }

    if (trimmed.find("#?#") != std::string_view::npos) {
      continue;
    }

    // Cosmetic hiding: [domains]##selector
    auto hh = trimmed.find("##");
    if (hh != std::string_view::npos) {
      std::string_view prefix = trimmed.substr(0, hh);
      std::string_view sel = TrimAsciiView(trimmed.substr(hh + 2));
      if (sel.empty() || sel.front() == '+' || HasUnsupportedProceduralCss(sel) ||
          sel.find('{') != std::string_view::npos) {
        continue;
      }
      if (prefix.empty()) {
        if (snap.global_cosmetic.size() < kMaxGlobalCosmeticStored) {
          CompactCosmeticRule cr;
          cr.selector = snap.Intern(sel);
          snap.global_cosmetic.push_back(cr);
          ++added;
        }
      } else {
        std::vector<std::string> inc;
        std::vector<std::string> exc;
        size_t p = 0;
        std::string low_p = ToLowerAscii(prefix);
        while (p < low_p.size()) {
          size_t c = low_p.find(',', p);
          std::string_view tok = (c == std::string::npos)
                                     ? std::string_view(low_p).substr(p)
                                     : std::string_view(low_p).substr(p, c - p);
          p = (c == std::string::npos) ? low_p.size() : c + 1;
          std::string_view t = TrimAsciiView(tok);
          if (t.empty())
            continue;
          if (t[0] == '~')
            exc.emplace_back(t.substr(1));
          else
            inc.emplace_back(t);
        }
        if (inc.empty()) {
          if (snap.global_cosmetic.size() < kMaxGlobalCosmeticStored) {
            CompactCosmeticRule cr;
            cr.selector = snap.Intern(sel);
            AppendDomainSlice(snap, exc, &cr.exc_off, &cr.exc_len);
            snap.global_cosmetic.push_back(cr);
            ++added;
          }
        } else {
          CompactCosmeticRule cr;
          cr.selector = snap.Intern(sel);
          AppendDomainSlice(snap, exc, &cr.exc_off, &cr.exc_len);
          const uint32_t cidx = static_cast<uint32_t>(snap.domain_cosmetic_storage.size());
          snap.domain_cosmetic_storage.push_back(cr);
          for (const auto &d : inc) {
            snap.domain_cosmetic_index.push_back({snap.Intern(d), cidx});
          }
          ++added;
        }
      }
      continue;
    }

    // Hosts-file line: 0.0.0.0 domain.com [domain2 ...] or 127.0.0.1 domain.com
    if (trimmed.rfind("0.0.0.0 ", 0) == 0 || trimmed.rfind("127.0.0.1 ", 0) == 0) {
      std::string host_line(trimmed);
      std::istringstream hs(host_line);
      std::string ip, h;
      hs >> ip;
      while (hs >> h) {
        if (h[0] == '#')
          break;
        std::string lh = ToLowerAscii(h);
        if (lh != "localhost" && IsPlainDomainString(lh)) {
          snap.block_domains.push_back(snap.Intern(lh));
          ++added;
        }
      }
      continue;
    }

    bool is_exc = false;
    std::string_view body = trimmed;
    if (body.rfind("@@", 0) == 0) {
      is_exc = true;
      body.remove_prefix(2);
    }

    std::string_view opts_sv;
    if (auto dol = body.rfind('$'); dol != std::string_view::npos) {
      std::string_view cand = body.substr(dol + 1);
      if (!cand.empty() &&
          cand.find('/') == std::string_view::npos &&
          cand.find('?') == std::string_view::npos) {
        opts_sv = cand;
        body = body.substr(0, dol);
      }
    }
    if (body.empty())
      continue;
    if (body.size() >= 2 && body.front() == '/' && body.back() == '/')
      continue;

    ParsedRuleOptions opts;
    if (!opts_sv.empty() && !ParseOptions(opts_sv, opts))
      continue;

    const bool has_site_exc = opts.opt_document || opts.opt_elemhide || opts.opt_generichide;
    if (has_site_exc) {
      if (!is_exc || opts.opt_badfilter)
        continue;
      auto record_site_exc = [&](const std::string &d) {
        if (!IsPlainDomainString(d))
          return;
        StrSpan sp = snap.Intern(d);
        if (opts.opt_document)
          snap.doc_exc_domains.push_back(sp);
        if (opts.opt_elemhide)
          snap.elemhide_exc_domains.push_back(sp);
        if (opts.opt_generichide)
          snap.generichide_exc_domains.push_back(sp);
        ++added;
      };
      if (body.rfind("||", 0) == 0) {
        std::string_view rest = body.substr(2);
        size_t sep = rest.find_first_of("^/*");
        std::string dom = ToLowerAscii(
            sep == std::string_view::npos ? rest : rest.substr(0, sep));
        std::string pat =
            sep == std::string_view::npos ? "" : ToLowerAscii(rest.substr(sep));
        if (pat == "^" || pat == "/" || pat.empty()) {
          record_site_exc(dom);
        }
      } else if (body.rfind("|http://", 0) == 0 || body.rfind("|https://", 0) == 0) {
        std::string h = CefAdblockEngine::ExtractHost(std::string(body.substr(1)));
        if (!h.empty())
          record_site_exc(h);
      } else if (body.rfind("http://", 0) == 0 || body.rfind("https://", 0) == 0) {
        std::string h = CefAdblockEngine::ExtractHost(std::string(body));
        if (!h.empty())
          record_site_exc(h);
      } else if (!opts.include_domains.empty()) {
        for (const auto &d : opts.include_domains)
          record_site_exc(d);
      }
      if (!opts.has_net_types)
        continue;
    }

    if (body.rfind("||", 0) == 0) {
      std::string_view rest = body.substr(2);
      size_t sep = rest.find_first_of("^/*");
      std::string dom = ToLowerAscii(
          sep == std::string_view::npos ? rest : rest.substr(0, sep));
      std::string pat =
          sep == std::string_view::npos ? "" : ToLowerAscii(rest.substr(sep));
      if (pat == "^")
        pat.clear();
      else if (!pat.empty() && pat.front() == '^')
        pat.erase(pat.begin());

      if (!IsPlainDomainString(dom))
        continue;

      if (opts.opt_badfilter) {
        if (pat.empty() && opts.third_party_req == 0 && opts.type_mask == RT_ANY &&
            opts.include_domains.empty() && opts.exclude_domains.empty()) {
          snap.badfilter_keys.insert(MakeBadfilterDomainKey(is_exc, dom));
        } else {
          snap.badfilter_keys.insert(
              MakeBadfilterRuleKey(is_exc, dom, pat, opts.type_mask, opts.third_party_req));
        }
        continue;
      }

      if (pat.empty() && opts.third_party_req == 0 && opts.type_mask == RT_ANY &&
          opts.include_domains.empty() && opts.exclude_domains.empty()) {
        StrSpan dspan = snap.Intern(dom);
        if (is_exc)
          snap.exc_domains.push_back(dspan);
        else
          snap.block_domains.push_back(dspan);
        ++added;
      } else {
        CompactNetRule rule;
        rule.is_exception = is_exc;
        rule.third_party_req = opts.third_party_req;
        rule.type_mask = opts.type_mask;
        rule.domain_anchor = snap.Intern(dom);
        rule.pattern = snap.Intern(pat);
        AppendDomainSlice(snap, opts.include_domains, &rule.inc_off, &rule.inc_len);
        AppendDomainSlice(snap, opts.exclude_domains, &rule.exc_off, &rule.exc_len);
        if (is_exc) {
          const uint32_t idx = static_cast<uint32_t>(snap.exc_domain_rule_storage.size());
          snap.exc_domain_rule_storage.push_back(rule);
          snap.exc_domain_rule_index.push_back({rule.domain_anchor, idx});
        } else {
          const uint32_t idx = static_cast<uint32_t>(snap.domain_rule_storage.size());
          snap.domain_rule_storage.push_back(rule);
          snap.domain_rule_index.push_back({rule.domain_anchor, idx});
        }
        ++added;
      }
      continue;
    }

    if (body.rfind("|http://", 0) == 0 || body.rfind("|https://", 0) == 0) {
      body.remove_prefix(1);
    }
    std::string pat = ToLowerAscii(body);
    if (pat.size() < 4)
      continue;

    if (opts.opt_badfilter) {
      snap.badfilter_keys.insert(
          MakeBadfilterRuleKey(is_exc, "", pat, opts.type_mask, opts.third_party_req));
      continue;
    }

    CompactNetRule rule;
    rule.is_exception = is_exc;
    rule.third_party_req = opts.third_party_req;
    rule.type_mask = opts.type_mask;
    rule.pattern = snap.Intern(pat);
    AppendDomainSlice(snap, opts.include_domains, &rule.inc_off, &rule.inc_len);
    AppendDomainSlice(snap, opts.exclude_domains, &rule.exc_off, &rule.exc_len);

    if (rule.inc_len > 0) {
      if (is_exc) {
        const uint32_t idx = static_cast<uint32_t>(snap.exc_domain_rule_storage.size());
        snap.exc_domain_rule_storage.push_back(rule);
        for (uint16_t i = 0; i < rule.inc_len; ++i) {
          snap.exc_domain_rule_index.push_back({snap.domain_pool[rule.inc_off + i], idx});
        }
      } else {
        const uint32_t idx = static_cast<uint32_t>(snap.domain_rule_storage.size());
        snap.domain_rule_storage.push_back(rule);
        for (uint16_t i = 0; i < rule.inc_len; ++i) {
          snap.domain_rule_index.push_back({snap.domain_pool[rule.inc_off + i], idx});
        }
      }
    } else if (is_exc) {
      const uint32_t idx = static_cast<uint32_t>(snap.exc_rules.size());
      const std::string_view pat_view = snap.View(rule.pattern);
      const std::string_view tok = ExtractBestInteriorToken(pat_view);
      snap.exc_rules.push_back(rule);
      if (!tok.empty()) {
        const uint32_t tok_off = static_cast<uint32_t>(tok.data() - snap.arena.data());
        snap.exc_token_index.push_back({{tok_off, static_cast<uint32_t>(tok.size())}, idx});
      } else {
        uint32_t gram = 0;
        if (ExtractBestGram4(pat_view, gram)) {
          snap.exc_gram4_index.push_back({gram, idx});
        } else {
          snap.exc_fallback.push_back(idx);
        }
      }
    } else {
      const uint32_t idx = static_cast<uint32_t>(snap.generic_rules.size());
      const std::string_view pat_view = snap.View(rule.pattern);
      const std::string_view tok = ExtractBestInteriorToken(pat_view);
      snap.generic_rules.push_back(rule);
      if (!tok.empty()) {
        const uint32_t tok_off = static_cast<uint32_t>(tok.data() - snap.arena.data());
        snap.generic_token_index.push_back({{tok_off, static_cast<uint32_t>(tok.size())}, idx});
      } else {
        uint32_t gram = 0;
        if (ExtractBestGram4(pat_view, gram)) {
          snap.generic_gram4_index.push_back({gram, idx});
        } else {
          snap.generic_fallback.push_back(idx);
        }
      }
    }
    ++added;
  }

  snap.total_rules += added;
  return added;
}

size_t CefAdblockEngine::ParseFilterTextInto(const std::string &text,
                                             FilterSnapshot &snap) {
  std::istringstream iss(text);
  return ParseFilterStreamInto(iss, snap);
}

CefAdblockEngine::CefAdblockEngine() {
  auto snap = std::make_shared<FilterSnapshot>();
  snap->baseline_rules = ParseFilterTextInto(kBuiltinBaselineRules, *snap);
  snap->loaded_lists = 1;
  snap->Finalize();
  snapshot_ = std::move(snap);
}

void CefAdblockEngine::SetEnabled(bool enabled) {
  enabled_.store(enabled, std::memory_order_release);
}

bool CefAdblockEngine::IsEnabled() const {
  return enabled_.load(std::memory_order_acquire);
}

void CefAdblockEngine::SetDirectories(const std::string &cache_dir,
                                      const std::string &data_dir) {
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cache_dir_ = cache_dir;
    data_dir_ = data_dir;
  }
  LoadAllowlist();
}

void CefAdblockEngine::LoadAllowlist() {
  std::string dir;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    dir = data_dir_;
    paused_hosts_.clear();
    has_paused_hosts_.store(false, std::memory_order_release);
  }
  if (dir.empty())
    return;
  fs::path p = fs::path(dir) / "adblock-allowlist.txt";
  std::ifstream in(p);
  if (!in.is_open())
    return;
  std::vector<std::string> hosts;
  std::string line;
  while (std::getline(in, line)) {
    std::string h = ToLowerAscii(TrimAsciiView(line));
    if (!h.empty())
      hosts.push_back(std::move(h));
  }
  std::sort(hosts.begin(), hosts.end());
  hosts.erase(std::unique(hosts.begin(), hosts.end()), hosts.end());
  std::lock_guard<std::mutex> lk(cfg_mu_);
  paused_hosts_ = std::move(hosts);
  has_paused_hosts_.store(!paused_hosts_.empty(), std::memory_order_release);
}

void CefAdblockEngine::SaveAllowlistLocked() const {
  if (data_dir_.empty())
    return;
  std::error_code ec;
  fs::create_directories(data_dir_, ec);
  fs::path p = fs::path(data_dir_) / "adblock-allowlist.txt";
  std::ofstream out(p, std::ios::trunc);
  if (!out.is_open())
    return;
  for (const auto &h : paused_hosts_) {
    out << h << "\n";
  }
}

void CefAdblockEngine::ReloadFromDisk(const std::string &custom_rules_path) {
  auto snap = std::make_shared<FilterSnapshot>();
  snap->arena.reserve(2U * 1024U * 1024U);
  snap->baseline_rules = ParseFilterTextInto(kBuiltinBaselineRules, *snap);
  snap->loaded_lists = 1;

  std::string cdir;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cdir = cache_dir_;
  }

  if (!cdir.empty()) {
    fs::path ab_dir = fs::path(cdir) / "adblock";
    for (const auto &spec : GetDefaultFilterListSpecs()) {
      fs::path f = ab_dir / (std::string(spec.slug) + ".txt");
      std::ifstream in(f);
      if (in.is_open()) {
        size_t n = ParseFilterStreamInto(in, *snap);
        snap->list_rule_counts[spec.slug] = n;
        if (n > 0)
          ++snap->loaded_lists;
      }
    }
  }

  if (!custom_rules_path.empty()) {
    std::ifstream in(custom_rules_path);
    if (in.is_open()) {
      if (ParseFilterStreamInto(in, *snap) > 0)
        ++snap->loaded_lists;
    }
  }

  snap->Finalize();

  std::shared_ptr<const FilterSnapshot> old_snap;
  {
    std::lock_guard<std::mutex> lk(snap_mu_);
    old_snap = std::move(snapshot_);
    snapshot_ = std::move(snap);
  }
  old_snap.reset();
#ifdef __GLIBC__
  ::malloc_trim(0);
#endif
}

bool CefAdblockEngine::WriteListFileOnly(const std::string &slug,
                                         const std::string &content) {
  std::string cdir;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cdir = cache_dir_;
  }
  if (cdir.empty())
    return false;
  std::error_code ec;
  fs::path ab_dir = fs::path(cdir) / "adblock";
  fs::create_directories(ab_dir, ec);
  fs::path tmp = ab_dir / (slug + ".txt.tmp");
  fs::path dst = ab_dir / (slug + ".txt");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
      return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out.good())
      return false;
  }
  fs::rename(tmp, dst, ec);
  return !ec;
}

bool CefAdblockEngine::SaveListAndReload(const std::string &slug,
                                         const std::string &content,
                                         const std::string &custom_rules_path) {
  if (!WriteListFileOnly(slug, content))
    return false;
  ReloadFromDisk(custom_rules_path);
  return true;
}

bool CefAdblockEngine::HasMissingOrStaleLists(int max_age_hours) const {
  std::string cdir;
  {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    cdir = cache_dir_;
  }
  if (cdir.empty())
    return false;
  fs::path ab_dir = fs::path(cdir) / "adblock";
  const auto now = fs::file_time_type::clock::now();
  const auto max_age = std::chrono::hours(std::max(1, max_age_hours));
  for (const auto &spec : GetDefaultFilterListSpecs()) {
    fs::path f = ab_dir / (std::string(spec.slug) + ".txt");
    std::error_code ec;
    if (!fs::exists(f, ec) || fs::file_size(f, ec) == 0 || ec) {
      return true;
    }
    auto mtime = fs::last_write_time(f, ec);
    if (ec || (now - mtime) > max_age) {
      return true;
    }
  }
  return false;
}

void CefAdblockEngine::LoadAdditionalRulesText(const std::string &text) {
  auto next = std::make_shared<FilterSnapshot>();
  if (auto cur = GetSnapshot()) {
    *next = *cur;
  }
  if (ParseFilterTextInto(text, *next) > 0) {
    ++next->loaded_lists;
  }
  next->Finalize();
  std::lock_guard<std::mutex> lk(snap_mu_);
  snapshot_ = std::move(next);
}

std::shared_ptr<const FilterSnapshot> CefAdblockEngine::GetSnapshot() const {
  std::lock_guard<std::mutex> lk(snap_mu_);
  return snapshot_;
}

bool CefAdblockEngine::ShouldBlock(const std::string &url,
                                   const std::string &first_party_url,
                                   uint32_t resource_type_mask) const {
  if (resource_type_mask & RT_MAIN_FRAME)
    return false;
  if (!enabled_.load(std::memory_order_acquire))
    return false;

  std::string_view raw_host, raw_rest;
  if (!SplitHostAndRestViews(url, raw_host, raw_rest))
    return false;

  char url_stack[kUrlStackBufSize];
  std::string url_heap;
  const size_t host_len = raw_host.size();
  const size_t total_len = host_len + raw_rest.size();
  char *url_dst = url_stack;
  if (total_len > sizeof(url_stack)) {
    url_heap.resize(total_len);
    url_dst = url_heap.data();
  }
  CopyLowerAscii(raw_host, url_dst);
  CopyLowerAscii(raw_rest, url_dst + host_len);
  const std::string_view host(url_dst, host_len);
  const std::string_view host_and_rest(url_dst, total_len);

  char fp_stack[kHostStackBufSize];
  std::string fp_heap;
  std::string_view fp_host = host;
  std::string_view raw_fp_host, raw_fp_rest;
  if (SplitHostAndRestViews(first_party_url, raw_fp_host, raw_fp_rest) &&
      !raw_fp_host.empty()) {
    char *fp_dst = fp_stack;
    if (raw_fp_host.size() > sizeof(fp_stack)) {
      fp_heap.resize(raw_fp_host.size());
      fp_dst = fp_heap.data();
    }
    CopyLowerAscii(raw_fp_host, fp_dst);
    fp_host = std::string_view(fp_dst, raw_fp_host.size());
  }

  if (has_paused_hosts_.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    if (HasDomainInSortedStrings(fp_host, paused_hosts_))
      return false;
  }

  auto snap = GetSnapshot();
  if (!snap)
    return false;

  if (!fp_host.empty() && HasDomainInSortedSpans(fp_host, *snap, snap->doc_exc_domains))
    return false;

  const bool is_3p = !IsSameSite(host, fp_host);

  auto check_domain_idx = [&](const std::vector<KeyedIdx> &index,
                              const std::vector<CompactNetRule> &storage,
                              std::string_view key) -> bool {
    return ForEachIndexedMatch(*snap, index, key, [&](uint32_t idx) {
      return MatchRule(*snap, storage[idx], host, host_and_rest, fp_host,
                       is_3p, resource_type_mask);
    });
  };

  auto check_host_chain = [&](const std::vector<KeyedIdx> &index,
                              const std::vector<CompactNetRule> &storage) -> bool {
    if (index.empty())
      return false;
    if (check_domain_idx(index, storage, host))
      return true;
    size_t pos = 0;
    while ((pos = host.find('.', pos)) != std::string_view::npos) {
      ++pos;
      if (pos < host.size() && check_domain_idx(index, storage, host.substr(pos)))
        return true;
    }
    if (!fp_host.empty() && fp_host != host) {
      if (check_domain_idx(index, storage, fp_host))
        return true;
      pos = 0;
      while ((pos = fp_host.find('.', pos)) != std::string_view::npos) {
        ++pos;
        if (pos < fp_host.size() && check_domain_idx(index, storage, fp_host.substr(pos)))
          return true;
      }
    }
    return false;
  };

  auto check_token_index = [&](const std::vector<KeyedIdx> &index,
                               const std::vector<uint64_t> *bits,
                               const std::vector<CompactNetRule> &storage) -> bool {
    if (index.empty())
      return false;
    const bool use_bits = bits && bits->size() == kGram4BitsetWords;
    size_t i = 0;
    while (i < host_and_rest.size()) {
      while (i < host_and_rest.size() &&
             !IsAlnumLowerChar(static_cast<unsigned char>(host_and_rest[i]))) {
        ++i;
      }
      size_t start = i;
      while (i < host_and_rest.size() &&
             IsAlnumLowerChar(static_cast<unsigned char>(host_and_rest[i]))) {
        ++i;
      }
      if (i - start < 3)
        continue;
      std::string_view tok = host_and_rest.substr(start, i - start);
      if (use_bits) {
        const uint32_t h = HashToken32(tok);
        const uint32_t b1 = Gram4BitIndex1(h);
        if (((*bits)[b1 >> 6] & (uint64_t{1} << (b1 & 63))) == 0)
          continue;
        const uint32_t b2 = Gram4BitIndex2(h);
        if (((*bits)[b2 >> 6] & (uint64_t{1} << (b2 & 63))) == 0)
          continue;
      }
      if (ForEachIndexedMatch(*snap, index, tok, [&](uint32_t idx) {
            return MatchRule(*snap, storage[idx], host, host_and_rest, fp_host,
                             is_3p, resource_type_mask);
          })) {
        return true;
      }
    }
    return false;
  };

  auto check_gram4_index = [&](const std::vector<KeyedGram4Idx> &index,
                               const std::vector<uint64_t> &bits,
                               const std::vector<CompactNetRule> &storage) -> bool {
    if (index.empty() || bits.size() != kGram4BitsetWords || host_and_rest.size() < 4)
      return false;
    const char *p = host_and_rest.data();
    const size_t limit = host_and_rest.size() - 3;
    for (size_t i = 0; i < limit; ++i) {
      const uint32_t g = PackGram4(p + i);
      const uint32_t b1 = Gram4BitIndex1(g);
      if ((bits[b1 >> 6] & (uint64_t{1} << (b1 & 63))) == 0)
        continue;
      const uint32_t b2 = Gram4BitIndex2(g);
      if ((bits[b2 >> 6] & (uint64_t{1} << (b2 & 63))) == 0)
        continue;
      auto it = std::lower_bound(
          index.begin(), index.end(), g,
          [](const KeyedGram4Idx &entry, uint32_t key) { return entry.gram < key; });
      for (; it != index.end() && it->gram == g; ++it) {
        if (MatchRule(*snap, storage[it->idx], host, host_and_rest, fp_host,
                      is_3p, resource_type_mask)) {
          return true;
        }
      }
    }
    return false;
  };

  /* 1. Evaluate block rules first; only check exceptions if something matched. */
  bool blocked = HasDomainInSortedSpans(host, *snap, snap->block_domains);
  if (!blocked) {
    blocked = check_host_chain(snap->domain_rule_index, snap->domain_rule_storage);
  }
  if (!blocked) {
    blocked = check_token_index(snap->generic_token_index, &snap->generic_token_bits,
                                snap->generic_rules);
  }
  if (!blocked) {
    blocked = check_gram4_index(snap->generic_gram4_index, snap->generic_gram4_bits,
                                snap->generic_rules);
  }
  if (!blocked) {
    for (uint32_t idx : snap->generic_fallback) {
      if (MatchRule(*snap, snap->generic_rules[idx], host, host_and_rest, fp_host,
                    is_3p, resource_type_mask)) {
        blocked = true;
        break;
      }
    }
  }
  if (!blocked)
    return false;

  /* 2. Check exceptions only when a block rule hit. */
  if (HasDomainInSortedSpans(host, *snap, snap->exc_domains))
    return false;
  if (check_host_chain(snap->exc_domain_rule_index, snap->exc_domain_rule_storage))
    return false;
  if (check_token_index(snap->exc_token_index, nullptr, snap->exc_rules))
    return false;
  if (check_gram4_index(snap->exc_gram4_index, snap->exc_gram4_bits, snap->exc_rules))
    return false;
  for (uint32_t idx : snap->exc_fallback) {
    if (MatchRule(*snap, snap->exc_rules[idx], host, host_and_rest, fp_host,
                  is_3p, resource_type_mask)) {
      return false;
    }
  }
  return true;
}

std::string CefAdblockEngine::GetCosmeticCssForHost(const std::string &host) const {
  if (!enabled_.load(std::memory_order_acquire))
    return "";
  std::string lh = NormalizeHostArg(host);
  if (lh.empty())
    return "";
  if (has_paused_hosts_.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    if (HasDomainInSortedStrings(lh, paused_hosts_))
      return "";
  }
  auto snap = GetSnapshot();
  if (!snap)
    return "";

  if (HasDomainInSortedSpans(lh, *snap, snap->doc_exc_domains) ||
      HasDomainInSortedSpans(lh, *snap, snap->elemhide_exc_domains)) {
    return "";
  }

  std::vector<std::string_view> selectors;
  selectors.reserve(kMaxDomainCosmeticInjected + kMaxGlobalCosmeticInjected);

  auto is_excluded = [&](const CompactCosmeticRule &cr) -> bool {
    for (uint16_t i = 0; i < cr.exc_len; ++i) {
      if (HostMatchesOrSubdomain(lh, snap->View(snap->domain_pool[cr.exc_off + i])))
        return true;
    }
    return false;
  };

  std::unordered_set<std::string_view> excepted_selectors;
  auto collect_exc_key = [&](std::string_view key) {
    ForEachIndexedMatch(*snap, snap->domain_cosmetic_exc_index, key, [&](uint32_t idx) {
      const auto &cr = snap->domain_cosmetic_exc_storage[idx];
      if (!is_excluded(cr)) {
        excepted_selectors.insert(snap->View(cr.selector));
      }
      return false;
    });
  };
  {
    std::string_view lhv(lh);
    collect_exc_key(lhv);
    size_t epos = 0;
    while ((epos = lhv.find('.', epos)) != std::string_view::npos) {
      ++epos;
      if (epos < lhv.size()) {
        collect_exc_key(lhv.substr(epos));
      }
    }
    for (const auto &cr : snap->global_cosmetic_exc) {
      if (!is_excluded(cr)) {
        excepted_selectors.insert(snap->View(cr.selector));
      }
    }
  }

  size_t domain_added = 0;
  auto collect_domain_key = [&](std::string_view key) {
    ForEachIndexedMatch(*snap, snap->domain_cosmetic_index, key, [&](uint32_t idx) {
      if (domain_added >= kMaxDomainCosmeticInjected)
        return true;
      const auto &cr = snap->domain_cosmetic_storage[idx];
      std::string_view sv = snap->View(cr.selector);
      if (!is_excluded(cr) && excepted_selectors.find(sv) == excepted_selectors.end()) {
        selectors.push_back(sv);
        ++domain_added;
      }
      return false;
    });
  };

  std::string_view lhv(lh);
  collect_domain_key(lhv);
  size_t pos = 0;
  while (domain_added < kMaxDomainCosmeticInjected &&
         (pos = lhv.find('.', pos)) != std::string_view::npos) {
    ++pos;
    if (pos < lhv.size()) {
      collect_domain_key(lhv.substr(pos));
    }
  }

  size_t global_added = 0;
  if (!HasDomainInSortedSpans(lh, *snap, snap->generichide_exc_domains)) {
    for (const auto &cr : snap->global_cosmetic) {
      if (global_added >= kMaxGlobalCosmeticInjected)
        break;
      std::string_view sv = snap->View(cr.selector);
      if (!is_excluded(cr) && excepted_selectors.find(sv) == excepted_selectors.end()) {
        selectors.push_back(sv);
        ++global_added;
      }
    }
  }

  if (selectors.empty())
    return "";

  std::string css;
  css.reserve(selectors.size() * 48);
  for (std::string_view sel : selectors) {
    css.append(sel.data(), sel.size());
    css.append("{display:none!important;}\n");
  }
  return css;
}

bool CefAdblockEngine::IsHostPaused(const std::string &host) const {
  if (!has_paused_hosts_.load(std::memory_order_acquire))
    return false;
  std::string lh = NormalizeHostArg(host);
  if (lh.empty())
    return false;
  std::lock_guard<std::mutex> lk(cfg_mu_);
  return HasDomainInSortedStrings(lh, paused_hosts_);
}

bool CefAdblockEngine::ToggleHostPaused(const std::string &host) {
  std::string lh = NormalizeHostArg(host);
  if (lh.empty())
    return false;
  std::lock_guard<std::mutex> lk(cfg_mu_);
  bool now_paused = false;
  auto it = std::lower_bound(paused_hosts_.begin(), paused_hosts_.end(), lh);
  if (it != paused_hosts_.end() && *it == lh) {
    paused_hosts_.erase(it);
    now_paused = false;
  } else {
    paused_hosts_.insert(it, std::move(lh));
    now_paused = true;
  }
  has_paused_hosts_.store(!paused_hosts_.empty(), std::memory_order_release);
  SaveAllowlistLocked();
  return now_paused;
}

size_t CefAdblockEngine::GetPausedHostCount() const {
  std::lock_guard<std::mutex> lk(cfg_mu_);
  return paused_hosts_.size();
}

std::vector<std::string> CefAdblockEngine::GetPausedHosts() const {
  std::lock_guard<std::mutex> lk(cfg_mu_);
  return paused_hosts_;
}

size_t CefAdblockEngine::GetRuleCount() const {
  auto s = GetSnapshot();
  return s ? s->total_rules : 0;
}

size_t CefAdblockEngine::GetBaselineRuleCount() const {
  auto s = GetSnapshot();
  return s ? s->baseline_rules : 0;
}

size_t CefAdblockEngine::GetRuleCountForList(const std::string &slug) const {
  auto s = GetSnapshot();
  if (!s)
    return 0;
  auto it = s->list_rule_counts.find(slug);
  return it != s->list_rule_counts.end() ? it->second : 0;
}

size_t CefAdblockEngine::GetLoadedListCount() const {
  auto s = GetSnapshot();
  return s ? s->loaded_lists : 0;
}

size_t CefAdblockEngine::GetSnapshotMemoryBytes() const {
  auto s = GetSnapshot();
  return s ? s->MemoryFootprintBytes() : 0;
}

void CefAdblockEngine::RecordBlockedForTab(int browser_id) {
  std::lock_guard<std::mutex> lk(count_mu_);
  ++blocked_per_tab_[browser_id];
  ++total_blocked_;
}

void CefAdblockEngine::ResetTabBlockedCount(int browser_id) {
  std::lock_guard<std::mutex> lk(count_mu_);
  blocked_per_tab_[browser_id] = 0;
}

void CefAdblockEngine::RemoveTabBlockedCount(int browser_id) {
  std::lock_guard<std::mutex> lk(count_mu_);
  blocked_per_tab_.erase(browser_id);
}

uint64_t CefAdblockEngine::GetBlockedCountForTab(int browser_id) const {
  std::lock_guard<std::mutex> lk(count_mu_);
  auto it = blocked_per_tab_.find(browser_id);
  return it != blocked_per_tab_.end() ? it->second : 0;
}

uint64_t CefAdblockEngine::GetTotalBlockedCount() const {
  std::lock_guard<std::mutex> lk(count_mu_);
  return total_blocked_;
}

} // namespace kajo_web
