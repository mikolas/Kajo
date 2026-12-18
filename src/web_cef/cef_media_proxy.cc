#include "web_cef/cef_media_dl.h"
#include "web_cef/cef_media_dl_internal.h"

#include <gio/gio.h>
#include <glib.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>

namespace kajo_web {

using detail::ExtractUrlExtension;
using detail::IsHttpOrHttpsUrl;
using detail::StripCrLf;
using detail::ToLowerAscii;
using detail::TrimAscii;

namespace {

bool HasNonHttpScheme(const std::string& uri) {
  const std::string trimmed = TrimAscii(uri);
  if (trimmed.empty()) return false;
  if (!std::isalpha(static_cast<unsigned char>(trimmed[0]))) return false;
  size_t i = 1;
  while (i < trimmed.size()) {
    const unsigned char c = static_cast<unsigned char>(trimmed[i]);
    if (std::isalnum(c) || c == '+' || c == '-' || c == '.') {
      ++i;
      continue;
    }
    break;
  }
  if (i >= trimmed.size() || trimmed[i] != ':') return false;
  const std::string scheme = ToLowerAscii(trimmed.substr(0, i));
  return scheme != "http" && scheme != "https";
}

std::string ResolveRelativeHttpUrl(const std::string& base_url, const std::string& rel) {
  const std::string trimmed = TrimAscii(rel);
  if (trimmed.empty()) return "";
  if (IsHttpOrHttpsUrl(trimmed)) {
    return trimmed;
  }
  if (base_url.empty() || !IsHttpOrHttpsUrl(base_url)) return "";
  g_autoptr(GUri) base = g_uri_parse(base_url.c_str(), G_URI_FLAGS_NONE, nullptr);
  if (!base) return "";
  g_autoptr(GUri) resolved = g_uri_parse_relative(base, trimmed.c_str(), G_URI_FLAGS_NONE, nullptr);
  if (!resolved) return "";
  g_autofree gchar* s = g_uri_to_string(resolved);
  std::string out = s ? std::string(s) : "";
  return IsHttpOrHttpsUrl(out) ? out : "";
}

/* Prevent FFmpeg's URL-suffix probe (e.g. image2 on disguised .jpg/.png HLS segments)
 * from misdetecting proxy URLs; HandleClient strips "&..." when decoding "u=". */
bool HasProbeHijackingExtension(const std::string& url) {
  const std::string ext = ExtractUrlExtension(url);
  return ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "gif" ||
         ext == "webp" || ext == "bmp" || ext == "ico" || ext == "svg" ||
         ext == "html" || ext == "htm" || ext == "css" || ext == "js" ||
         ext == "txt";
}

std::string EncodeFetchQueryUrl(const std::string& prefix, const std::string& abs_url) {
  g_autofree gchar* esc = g_uri_escape_string(abs_url.c_str(), nullptr, FALSE);
  std::string out = prefix + (esc ? std::string(esc) : abs_url);
  if (HasProbeHijackingExtension(abs_url)) {
    out += "&s=1";
  }
  return out;
}

bool SendAllFd(int fd, const char* data, size_t len, const std::atomic<bool>* stop_flag) {
  size_t sent = 0;
  while (sent < len) {
    if (stop_flag && stop_flag->load(std::memory_order_acquire)) return false;
    ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
    if (n > 0) {
      sent += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

bool SendStringFd(int fd, const std::string& s, const std::atomic<bool>* stop_flag) {
  return SendAllFd(fd, s.data(), s.size(), stop_flag);
}

const char* HttpStatusReason(int status) {
  switch (status) {
    case 200: return "OK";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 416: return "Range Not Satisfiable";
    case 502: return "Bad Gateway";
    default: return "OK";
  }
}

bool LooksLikeManifestResponse(const std::string& url,
                               const std::map<std::string, std::string>& hdrs,
                               bool* out_is_hls,
                               bool* out_is_dash) {
  std::string ext = ExtractUrlExtension(url);
  std::string ct;
  for (const auto& kv : hdrs) {
    if (ToLowerAscii(kv.first) == "content-type") {
      ct = ToLowerAscii(kv.second);
      break;
    }
  }
  const bool hls = (ext == "m3u8" || ct.find("mpegurl") != std::string::npos);
  const bool dash = (ext == "mpd" || ct.find("dash+xml") != std::string::npos);
  if (out_is_hls) *out_is_hls = hls;
  if (out_is_dash) *out_is_dash = dash;
  return hls || dash;
}

std::mutex g_test_host_resolver_mu;
MediaHostResolverFn g_test_host_resolver;

bool IsBlockedIpv4(uint32_t ip) {
  if ((ip & 0xFF000000u) == 0x00000000u) return true; /* 0.0.0.0/8 unspecified */
  if ((ip & 0xFF000000u) == 0x0A000000u) return true; /* 10.0.0.0/8 private */
  if ((ip & 0xFFC00000u) == 0x64400000u) return true; /* 100.64.0.0/10 CGNAT */
  if ((ip & 0xFF000000u) == 0x7F000000u) return true; /* 127.0.0.0/8 loopback */
  if ((ip & 0xFFFF0000u) == 0xA9FE0000u) return true; /* 169.254.0.0/16 link-local */
  if ((ip & 0xFFF00000u) == 0xAC100000u) return true; /* 172.16.0.0/12 private */
  if ((ip & 0xFFFFFF00u) == 0xC0000000u) return true; /* 192.0.0.0/24 IETF */
  if ((ip & 0xFFFF0000u) == 0xC0A80000u) return true; /* 192.168.0.0/16 private */
  if ((ip & 0xF0000000u) == 0xE0000000u) return true; /* 224.0.0.0/4 multicast */
  if ((ip & 0xF0000000u) == 0xF0000000u) return true; /* 240.0.0.0/4 reserved/broadcast */
  return false;
}

bool IsBlockedIpv6(const struct in6_addr& addr) {
  const uint8_t* b = addr.s6_addr;
  bool all_zero = true;
  for (int i = 0; i < 16; ++i) {
    if (b[i] != 0) {
      all_zero = false;
      break;
    }
  }
  if (all_zero) return true; /* :: unspecified */

  bool first15_zero = true;
  for (int i = 0; i < 15; ++i) {
    if (b[i] != 0) {
      first15_zero = false;
      break;
    }
  }
  if (first15_zero && b[15] == 1) return true; /* ::1 loopback */

  bool first10_zero = true;
  for (int i = 0; i < 10; ++i) {
    if (b[i] != 0) {
      first10_zero = false;
      break;
    }
  }
  /* Reject all ::ffff:0:0/96 (IPv4-mapped IPv6) and ::/96 (IPv4-compatible) */
  if (first10_zero && b[10] == 0xFF && b[11] == 0xFF) return true;
  if (first10_zero && b[10] == 0 && b[11] == 0) return true;

  /* 64:ff9b::/96 NAT64 well-known prefix */
  if (b[0] == 0x00 && b[1] == 0x64 && b[2] == 0xFF && b[3] == 0x9B &&
      b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] == 0 &&
      b[8] == 0 && b[9] == 0 && b[10] == 0 && b[11] == 0) {
    const uint32_t v4 = (static_cast<uint32_t>(b[12]) << 24) |
                        (static_cast<uint32_t>(b[13]) << 16) |
                        (static_cast<uint32_t>(b[14]) << 8) |
                        static_cast<uint32_t>(b[15]);
    if (IsBlockedIpv4(v4)) return true;
  }

  if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) return true; /* fe80::/10 link-local */
  if (b[0] == 0xFE && (b[1] & 0xC0) == 0xC0) return true; /* fec0::/10 site-local */
  if ((b[0] & 0xFE) == 0xFC) return true;                 /* fc00::/7 unique local */
  if (b[0] == 0xFF) return true;                          /* ff00::/8 multicast */
  return false;
}

bool IsBlockedIpString(const std::string& ip_str, bool* out_is_literal) {
  if (out_is_literal) *out_is_literal = false;
  if (ip_str.empty()) return false;

  struct in_addr v4{};
  if (::inet_pton(AF_INET, ip_str.c_str(), &v4) == 1) {
    if (out_is_literal) *out_is_literal = true;
    return IsBlockedIpv4(ntohl(v4.s_addr));
  }
  struct in6_addr v6{};
  if (::inet_pton(AF_INET6, ip_str.c_str(), &v6) == 1) {
    if (out_is_literal) *out_is_literal = true;
    return IsBlockedIpv6(v6);
  }
  if (::inet_aton(ip_str.c_str(), &v4) != 0) {
    if (out_is_literal) *out_is_literal = true;
    return IsBlockedIpv4(ntohl(v4.s_addr));
  }
  return false;
}

bool IsLocalhostName(const std::string& host) {
  if (host == "localhost") return true;
  static const char kSuffix[] = ".localhost";
  const size_t slen = sizeof(kSuffix) - 1;
  return host.size() > slen &&
         host.compare(host.size() - slen, slen, kSuffix) == 0;
}

bool ParseHttpTargetUrl(const std::string& url,
                        std::string* out_origin,
                        std::string* out_host) {
  if (url.empty()) return false;
  g_autoptr(GUri) uri = g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr);
  if (!uri) return false;

  const char* raw_scheme = g_uri_get_scheme(uri);
  if (!raw_scheme || !raw_scheme[0]) return false;
  const std::string scheme = ToLowerAscii(raw_scheme);
  if (scheme != "http" && scheme != "https") return false;

  /* Reject any embedded userinfo (including empty "http://@host/"). */
  if (g_uri_get_userinfo(uri) != nullptr ||
      g_uri_get_user(uri) != nullptr ||
      g_uri_get_password(uri) != nullptr) {
    return false;
  }

  const char* raw_host = g_uri_get_host(uri);
  if (!raw_host || !raw_host[0]) return false;

  std::string host = ToLowerAscii(raw_host);
  if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
    host = host.substr(1, host.size() - 2);
  }
  if (host.empty()) return false;
  for (unsigned char c : host) {
    if (c <= 0x20 || c == '%' || c == '/' || c == '\\') return false;
  }
  const bool is_ipv6 = (host.find(':') != std::string::npos);
  if (!is_ipv6) {
    while (!host.empty() && host.back() == '.') host.pop_back();
    if (host.empty()) return false;
  }

  int port = g_uri_get_port(uri);
  if (port <= 0) {
    port = (scheme == "https") ? 443 : 80;
  } else if (port > 65535) {
    return false;
  }

  if (out_host) *out_host = host;
  if (out_origin) {
    *out_origin = scheme + "://" + (is_ipv6 ? ("[" + host + "]") : host) +
                  ":" + std::to_string(port);
  }
  return true;
}

std::vector<std::string> ResolveHostIpStrings(const std::string& host, bool* out_ok) {
  if (out_ok) *out_ok = false;
  MediaHostResolverFn test_resolver;
  {
    std::lock_guard<std::mutex> lock(g_test_host_resolver_mu);
    test_resolver = g_test_host_resolver;
  }
  if (test_resolver) {
    std::vector<std::string> ips = test_resolver(host);
    if (out_ok) *out_ok = !ips.empty();
    return ips;
  }

  struct addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* res = nullptr;
  const int rc = ::getaddrinfo(host.c_str(), nullptr, &hints, &res);
  if (rc != 0 || !res) {
    return {};
  }

  std::vector<std::string> ips;
  char ip_buf[INET6_ADDRSTRLEN];
  for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
    if (ai->ai_family == AF_INET && ai->ai_addr) {
      const auto* sin = reinterpret_cast<const struct sockaddr_in*>(ai->ai_addr);
      if (::inet_ntop(AF_INET, &sin->sin_addr, ip_buf, sizeof(ip_buf))) {
        ips.emplace_back(ip_buf);
      }
    } else if (ai->ai_family == AF_INET6 && ai->ai_addr) {
      const auto* sin6 = reinterpret_cast<const struct sockaddr_in6*>(ai->ai_addr);
      if (::inet_ntop(AF_INET6, &sin6->sin6_addr, ip_buf, sizeof(ip_buf))) {
        ips.emplace_back(ip_buf);
      }
    }
  }
  ::freeaddrinfo(res);
  if (out_ok) *out_ok = !ips.empty();
  return ips;
}

bool IsRedirectHttpStatus(int status) {
  return status == 301 || status == 302 || status == 303 ||
         status == 307 || status == 308;
}

}  // namespace

std::string ExtractHttpOrigin(const std::string& url) {
  std::string origin;
  if (!ParseHttpTargetUrl(url, &origin, nullptr)) return "";
  return origin;
}

std::string ComputeAllowedLocalOrigin(const std::string& initial_url) {
  std::string origin;
  std::string host;
  if (!ParseHttpTargetUrl(initial_url, &origin, &host)) return "";
  if (IsLocalhostName(host)) return origin;

  bool is_literal = false;
  const bool literal_blocked = IsBlockedIpString(host, &is_literal);
  if (is_literal) {
    return literal_blocked ? origin : "";
  }

  bool ok = false;
  const std::vector<std::string> ips = ResolveHostIpStrings(host, &ok);
  if (!ok || ips.empty()) return "";
  for (const auto& ip : ips) {
    bool parsed = false;
    if (IsBlockedIpString(ip, &parsed) && parsed) {
      return origin;
    }
  }
  return "";
}

bool IsAllowedMediaProxyTargetUrl(const std::string& target_url,
                                  const std::string& allowed_local_origin,
                                  bool resolve_dns) {
  std::string origin;
  std::string host;
  if (!ParseHttpTargetUrl(target_url, &origin, &host)) return false;

  if (!allowed_local_origin.empty() && origin == allowed_local_origin) {
    return true;
  }

  if (IsLocalhostName(host)) return false;

  bool is_literal = false;
  const bool literal_blocked = IsBlockedIpString(host, &is_literal);
  if (is_literal) {
    return !literal_blocked;
  }

  if (!resolve_dns) {
    return true;
  }

  bool ok = false;
  const std::vector<std::string> ips = ResolveHostIpStrings(host, &ok);
  if (!ok || ips.empty()) return false;

  for (const auto& ip : ips) {
    bool parsed = false;
    if (IsBlockedIpString(ip, &parsed) || !parsed) {
      return false;
    }
  }
  return true;
}

void SetMediaProxyHostResolverForTesting(MediaHostResolverFn resolver) {
  std::lock_guard<std::mutex> lock(g_test_host_resolver_mu);
  g_test_host_resolver = std::move(resolver);
}

std::string StripUrlFragment(const std::string& uri) {
  size_t hash = uri.find('#');
  return (hash == std::string::npos) ? uri : uri.substr(0, hash);
}

std::string Base64UrlEncode(const std::string& raw) {
  if (raw.empty()) return "";
  g_autofree gchar* b64 = g_base64_encode(
      reinterpret_cast<const guchar*>(raw.data()), raw.size());
  if (!b64) return "";
  std::string out(b64);
  for (char& c : out) {
    if (c == '+') c = '-';
    else if (c == '/') c = '_';
  }
  while (!out.empty() && out.back() == '=') out.pop_back();
  return out;
}

std::string Base64UrlDecode(const std::string& encoded) {
  if (encoded.empty()) return "";
  std::string b64 = encoded;
  for (char& c : b64) {
    if (c == '-') c = '+';
    else if (c == '_') c = '/';
  }
  while (b64.size() % 4 != 0) b64.push_back('=');
  gsize out_len = 0;
  g_autofree guchar* raw = g_base64_decode(b64.c_str(), &out_len);
  if (!raw || out_len == 0) return "";
  return std::string(reinterpret_cast<const char*>(raw), out_len);
}

std::string RewriteHlsManifestForProxy(const std::string& m3u8,
                                       const std::string& base_url,
                                       const std::string& proxy_fetch_prefix,
                                       const std::string& allowed_local_origin) {
  std::istringstream iss(m3u8);
  std::ostringstream out;
  std::string line;
  bool first = true;

  auto rewrite_uri_attr = [&](std::string s) -> std::string {
    size_t pos = 0;
    while ((pos = s.find("URI=\"", pos)) != std::string::npos) {
      size_t val_start = pos + 5;
      size_t val_end = s.find('"', val_start);
      if (val_end == std::string::npos) break;
      std::string orig = s.substr(val_start, val_end - val_start);
      if (orig.empty() ||
          (!proxy_fetch_prefix.empty() && orig.rfind(proxy_fetch_prefix, 0) == 0)) {
        pos = val_end + 1;
      } else {
        std::string abs = ResolveRelativeHttpUrl(base_url, orig);
        std::string repl;
        if (!abs.empty() && IsAllowedMediaProxyTargetUrl(abs, allowed_local_origin, /*resolve_dns=*/false)) {
          repl = EncodeFetchQueryUrl(proxy_fetch_prefix, abs);
        }
        s.replace(val_start, val_end - val_start, repl);
        pos = val_start + repl.size() + 1;
      }
    }
    return s;
  };

  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();

    std::string trimmed = TrimAscii(line);
    if (trimmed.empty()) {
      if (!first) out << '\n';
      first = false;
      continue;
    }
    if (trimmed[0] == '#') {
      if (!first) out << '\n';
      first = false;
      out << rewrite_uri_attr(trimmed);
    } else if (!proxy_fetch_prefix.empty() && trimmed.rfind(proxy_fetch_prefix, 0) == 0) {
      if (!first) out << '\n';
      first = false;
      out << trimmed;
    } else {
      std::string abs = ResolveRelativeHttpUrl(base_url, trimmed);
      if (!abs.empty() && IsAllowedMediaProxyTargetUrl(abs, allowed_local_origin, /*resolve_dns=*/false)) {
        if (!first) out << '\n';
        first = false;
        out << EncodeFetchQueryUrl(proxy_fetch_prefix, abs);
      }
    }
  }
  if (!m3u8.empty() && m3u8.back() == '\n' && !first) out << '\n';
  return out.str();
}

std::string RewriteDashManifestForProxy(const std::string& mpd,
                                        const std::string& base_url,
                                        const std::string& proxy_rel_prefix,
                                        const std::string& proxy_fetch_prefix,
                                        const std::string& allowed_local_origin) {
  std::string s = mpd;
  /* Rewrite existing <BaseURL>...</BaseURL> elements; drop non-HTTP(S) and disallowed targets. */
  size_t pos = 0;
  bool has_top_base_url = false;
  while ((pos = s.find("<BaseURL", pos)) != std::string::npos) {
    size_t after_tag = pos + 8;
    if (after_tag < s.size() && s[after_tag] != '>' &&
        !std::isspace(static_cast<unsigned char>(s[after_tag]))) {
      pos = after_tag;
      continue;
    }
    size_t open_end = s.find('>', pos);
    size_t close_pos = (open_end == std::string::npos) ? std::string::npos : s.find("</BaseURL>", open_end);
    if (open_end == std::string::npos || close_pos == std::string::npos) break;
    std::string val = TrimAscii(s.substr(open_end + 1, close_pos - open_end - 1));
    if ((!proxy_rel_prefix.empty() && val.rfind(proxy_rel_prefix, 0) == 0) ||
        (!proxy_fetch_prefix.empty() && val.rfind(proxy_fetch_prefix, 0) == 0)) {
      has_top_base_url = true;
      pos = close_pos + 10;
      continue;
    }
    std::string abs = ResolveRelativeHttpUrl(base_url, val);
    if (!abs.empty() && IsAllowedMediaProxyTargetUrl(abs, allowed_local_origin, /*resolve_dns=*/false)) {
      std::string repl;
      if (abs.back() == '/') {
        repl = proxy_rel_prefix + Base64UrlEncode(abs) + "/";
      } else {
        repl = EncodeFetchQueryUrl(proxy_fetch_prefix, abs);
      }
      s.replace(open_end + 1, close_pos - open_end - 1, repl);
      has_top_base_url = true;
      pos = open_end + 1 + repl.size() + 10;
    } else {
      s.erase(pos, (close_pos + 10) - pos);
    }
  }

  /* Strip non-HTTP(S) schemes from DASH URI attributes (media, initialization, sourceURL, xlink:href) */
  for (const char* attr_name : {"media=", "initialization=", "sourceURL=", "xlink:href="}) {
    const size_t alen = std::strlen(attr_name);
    size_t apos = 0;
    while ((apos = s.find(attr_name, apos)) != std::string::npos) {
      if (apos > 0) {
        const unsigned char prev = static_cast<unsigned char>(s[apos - 1]);
        if (std::isalnum(prev) || prev == '_' || prev == '-' || prev == ':') {
          apos += alen;
          continue;
        }
      }
      const size_t qpos = apos + alen;
      if (qpos >= s.size() || (s[qpos] != '"' && s[qpos] != '\'')) {
        apos = qpos;
        continue;
      }
      const char quote = s[qpos];
      const size_t vstart = qpos + 1;
      const size_t vend = s.find(quote, vstart);
      if (vend == std::string::npos) break;
      const std::string aval = s.substr(vstart, vend - vstart);
      const bool already_proxied =
          (!proxy_rel_prefix.empty() && aval.rfind(proxy_rel_prefix, 0) == 0) ||
          (!proxy_fetch_prefix.empty() && aval.rfind(proxy_fetch_prefix, 0) == 0);
      if (HasNonHttpScheme(aval) ||
          (IsHttpOrHttpsUrl(aval) && !already_proxied &&
           !IsAllowedMediaProxyTargetUrl(aval, allowed_local_origin, /*resolve_dns=*/false))) {
        s.replace(vstart, vend - vstart, "");
        apos = vstart + 1;
      } else {
        apos = vend + 1;
      }
    }
  }

  /* Inject a <BaseURL> right after <MPD ...> if no <BaseURL> was rewritten so
   * ffmpeg's DASH demuxer resolves relative SegmentTemplate/SegmentList paths
   * through /<token>/rel/<b64>/... */
  if (!has_top_base_url && IsHttpOrHttpsUrl(base_url)) {
    size_t mpd_start = s.find("<MPD");
    size_t mpd_gt = (mpd_start != std::string::npos) ? s.find('>', mpd_start) : std::string::npos;
    if (mpd_gt != std::string::npos) {
      std::string base_dir = StripUrlFragment(base_url);
      size_t q = base_dir.find('?');
      if (q != std::string::npos) base_dir.resize(q);
      size_t slash = base_dir.find_last_of('/');
      if (slash != std::string::npos) base_dir.resize(slash + 1);
      if (IsAllowedMediaProxyTargetUrl(base_dir, allowed_local_origin, /*resolve_dns=*/false)) {
        std::string injected = "<BaseURL>" + proxy_rel_prefix + Base64UrlEncode(base_dir) + "/</BaseURL>";
        s.insert(mpd_gt + 1, injected);
      }
    }
  }
  return s;
}

/* ── MediaLoopbackProxy ─────────────────────────────────────────────────────────────────── */

MediaLoopbackProxy::MediaLoopbackProxy(MediaFetchStreamFn fetch_fn,
                                       std::string initial_url)
    : fetch_fn_(std::move(fetch_fn)),
      allowed_local_origin_(ComputeAllowedLocalOrigin(initial_url)) {}

MediaLoopbackProxy::~MediaLoopbackProxy() {
  Stop();
}

std::string MediaLoopbackProxy::ProxyFetchPrefix() const {
  if (port_ == 0 || token_.empty()) return "";
  return "http://127.0.0.1:" + std::to_string(port_) + "/" + token_ + "/fetch?u=";
}

std::string MediaLoopbackProxy::ProxyRelPrefix() const {
  if (port_ == 0 || token_.empty()) return "";
  return "http://127.0.0.1:" + std::to_string(port_) + "/" + token_ + "/rel/";
}

std::string MediaLoopbackProxy::WrapUrl(const std::string& target_url) const {
  if (target_url.empty()) return "";
  return EncodeFetchQueryUrl(ProxyFetchPrefix(), target_url);
}

bool MediaLoopbackProxy::Start() {
  if (listen_fd_ >= 0 || !fetch_fn_) return false;
  stopped_.store(false, std::memory_order_release);

  int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return false;
  int yes = 1;
  (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
      ::listen(fd, 32) != 0) {
    ::close(fd);
    return false;
  }
  socklen_t alen = sizeof(addr);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &alen) != 0) {
    ::close(fd);
    return false;
  }

  if (::pipe2(wake_pipe_, O_NONBLOCK | O_CLOEXEC) != 0) {
    ::close(fd);
    wake_pipe_[0] = -1;
    wake_pipe_[1] = -1;
    return false;
  }

  port_ = ntohs(addr.sin_port);
  uint8_t rand_bytes[16] = {};
  bool got_rand = false;
  {
    size_t got = 0;
    while (got < sizeof(rand_bytes)) {
      ssize_t r = ::getrandom(rand_bytes + got, sizeof(rand_bytes) - got, 0);
      if (r < 0) {
        if (errno == EINTR) continue;
        break;
      }
      got += static_cast<size_t>(r);
    }
    got_rand = (got == sizeof(rand_bytes));
  }
  if (!got_rand) {
    int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ufd >= 0) {
      size_t got = 0;
      while (got < sizeof(rand_bytes)) {
        ssize_t r = ::read(ufd, rand_bytes + got, sizeof(rand_bytes) - got);
        if (r <= 0) {
          if (r < 0 && errno == EINTR) continue;
          break;
        }
        got += static_cast<size_t>(r);
      }
      ::close(ufd);
      got_rand = (got == sizeof(rand_bytes));
    }
  }
  if (got_rand) {
    char hex[33];
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(rand_bytes); ++i) {
      hex[i * 2] = kHex[(rand_bytes[i] >> 4) & 0xF];
      hex[i * 2 + 1] = kHex[rand_bytes[i] & 0xF];
    }
    hex[32] = '\0';
    token_ = hex;
  } else {
    g_autofree gchar* tok = g_strdup_printf("%08x%08x%08x%08x",
                                            g_random_int(), g_random_int(),
                                            g_random_int(), g_random_int());
    token_ = tok ? tok : "kajo";
  }
  listen_fd_ = fd;
  accept_thread_ = std::thread([this]() { AcceptLoop(); });
  return true;
}

void MediaLoopbackProxy::Stop() {
  stopped_.store(true, std::memory_order_release);
  if (wake_pipe_[1] >= 0) {
    const char b = 'q';
    ssize_t ignored = ::write(wake_pipe_[1], &b, 1);
    (void)ignored;
  }
  /* Join accept_thread_ BEFORE closing listen_fd_ or shutting down client FDs,
   * eliminating both data races on listen_fd_ and FD-reuse races during poll/accept4. */
  if (accept_thread_.joinable()) {
    accept_thread_.join();
  }
  if (listen_fd_ >= 0) {
    ::close(listen_fd_);
    listen_fd_ = -1;
  }
  if (wake_pipe_[0] >= 0) {
    ::close(wake_pipe_[0]);
    wake_pipe_[0] = -1;
  }
  if (wake_pipe_[1] >= 0) {
    ::close(wake_pipe_[1]);
    wake_pipe_[1] = -1;
  }
  {
    std::lock_guard<std::mutex> lock(fds_mu_);
    for (int cfd : active_fds_) {
      if (cfd >= 0) ::shutdown(cfd, SHUT_RDWR);
    }
  }
  std::vector<std::unique_ptr<WorkerEntry>> rem;
  {
    std::lock_guard<std::mutex> lock(workers_mu_);
    rem.swap(workers_);
  }
  for (auto& w : rem) {
    if (w && w->th.joinable()) w->th.join();
  }
}

void MediaLoopbackProxy::PruneFinishedWorkersLocked() {
  for (auto it = workers_.begin(); it != workers_.end();) {
    if (*it && (*it)->done.load(std::memory_order_acquire)) {
      if ((*it)->th.joinable()) (*it)->th.join();
      it = workers_.erase(it);
    } else {
      ++it;
    }
  }
}

void MediaLoopbackProxy::AcceptLoop() {
  while (!stopped_.load(std::memory_order_acquire) && listen_fd_ >= 0) {
    pollfd pfds[2] = {
        {listen_fd_, POLLIN, 0},
        {wake_pipe_[0], POLLIN, 0},
    };
    int pr = ::poll(pfds, 2, 100);
    if (pr <= 0) continue;
    if ((pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) ||
        stopped_.load(std::memory_order_acquire)) {
      break;
    }
    if (!(pfds[0].revents & POLLIN)) continue;

    sockaddr_in cli{};
    socklen_t clen = sizeof(cli);
    int cfd = ::accept4(listen_fd_, reinterpret_cast<sockaddr*>(&cli), &clen, SOCK_CLOEXEC);
    if (cfd < 0) continue;

    {
      std::lock_guard<std::mutex> lock(workers_mu_);
      PruneFinishedWorkersLocked();
      if (workers_.size() >= 24) {
        ::close(cfd);
        continue;
      }
      auto w = std::make_unique<WorkerEntry>();
      WorkerEntry* raw_w = w.get();
      w->th = std::thread([this, cfd, raw_w]() {
        HandleClient(cfd);
        raw_w->done.store(true, std::memory_order_release);
      });
      workers_.push_back(std::move(w));
    }
  }
}

void MediaLoopbackProxy::HandleClient(int client_fd) {
  {
    std::lock_guard<std::mutex> lock(fds_mu_);
    active_fds_.insert(client_fd);
  }
  auto cleanup = [this, client_fd]() {
    {
      std::lock_guard<std::mutex> lock(fds_mu_);
      active_fds_.erase(client_fd);
    }
    ::close(client_fd);
  };

  std::string raw_req;
  raw_req.reserve(2048);
  char buf[4096];
  size_t hdr_end = std::string::npos;
  while (raw_req.size() < 65536 && !stopped_.load(std::memory_order_acquire)) {
    pollfd pfd{client_fd, POLLIN, 0};
    int pr = ::poll(&pfd, 1, 100);
    if (pr == 0) continue;
    if (pr < 0) {
      cleanup();
      return;
    }
    ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
    if (n <= 0) {
      cleanup();
      return;
    }
    raw_req.append(buf, static_cast<size_t>(n));
    hdr_end = raw_req.find("\r\n\r\n");
    if (hdr_end != std::string::npos) break;
  }
  if (hdr_end == std::string::npos) {
    SendStringFd(client_fd, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", &stopped_);
    cleanup();
    return;
  }

  std::istringstream iss(raw_req.substr(0, hdr_end));
  std::string method, target_path, proto;
  iss >> method >> target_path >> proto;
  if ((method != "GET" && method != "HEAD") || target_path.empty()) {
    SendStringFd(client_fd, "HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", &stopped_);
    cleanup();
    return;
  }

  std::map<std::string, std::string> fwd_headers;
  std::string hline;
  std::getline(iss, hline); /* consume CRLF after request line */
  while (std::getline(iss, hline)) {
    if (!hline.empty() && hline.back() == '\r') hline.pop_back();
    size_t col = hline.find(':');
    if (col == std::string::npos) continue;
    std::string k = ToLowerAscii(TrimAscii(hline.substr(0, col)));
    std::string v = TrimAscii(hline.substr(col + 1));
    if (k == "range" && !v.empty()) {
      fwd_headers["Range"] = v;
    }
  }

  const std::string token_prefix = "/" + token_ + "/";
  if (target_path.rfind(token_prefix, 0) != 0) {
    SendStringFd(client_fd, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", &stopped_);
    cleanup();
    return;
  }

  const std::string sub = target_path.substr(token_prefix.size());
  std::string target_url;
  if (sub.rfind("fetch?", 0) == 0) {
    std::string query = sub.substr(6);
    size_t upos = query.find("u=");
    if (upos != std::string::npos) {
      std::string enc = query.substr(upos + 2);
      size_t amp = enc.find('&');
      if (amp != std::string::npos) enc.resize(amp);
      g_autofree gchar* unesc = g_uri_unescape_string(enc.c_str(), nullptr);
      if (unesc) target_url = unesc;
    }
  } else if (sub.rfind("rel/", 0) == 0) {
    std::string rest = sub.substr(4);
    size_t sl = rest.find('/');
    if (sl != std::string::npos) {
      std::string base = Base64UrlDecode(rest.substr(0, sl));
      std::string rel = rest.substr(sl + 1);
      target_url = ResolveRelativeHttpUrl(base, rel);
    }
  }

  if (target_url.empty()) {
    SendStringFd(client_fd, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", &stopped_);
    cleanup();
    return;
  }

  if (!IsAllowedMediaProxyTargetUrl(target_url, allowed_local_origin_, /*resolve_dns=*/true)) {
    SendStringFd(client_fd, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", &stopped_);
    cleanup();
    return;
  }

  bool headers_arrived = false;
  bool is_manifest = false;
  bool is_hls = false;
  bool is_dash = false;
  bool sniff_manifest = false;
  bool strip_content_len = false;
  bool blocked_upstream = false;
  int resp_status = 502;
  std::string effective_url = target_url;
  std::map<std::string, std::string> resp_hdrs;
  std::string sniff_buf;
  std::string manifest_buf;
  bool manifest_overflow = false;
  bool sent_stream_hdr = false;
  bool write_failed = false;

  auto emit_stream_headers = [&]() {
    if (sent_stream_hdr) return;
    sent_stream_hdr = true;
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << resp_status << " " << HttpStatusReason(resp_status) << "\r\n";
    for (const auto& kv : resp_hdrs) {
      const std::string lk = ToLowerAscii(kv.first);
      if (lk == "content-type" || lk == "content-range" || lk == "accept-ranges" ||
          (lk == "content-length" && !strip_content_len)) {
        hdr << kv.first << ": " << StripCrLf(kv.second) << "\r\n";
      }
    }
    hdr << "Connection: close\r\n\r\n";
    if (!SendStringFd(client_fd, hdr.str(), &stopped_)) {
      write_failed = true;
    }
  };

  auto sniff_body_prefix = [](const std::string& buf, bool* out_hls, bool* out_dash) -> int {
    size_t pos = 0;
    if (buf.size() >= 3 &&
        static_cast<unsigned char>(buf[0]) == 0xEF &&
        static_cast<unsigned char>(buf[1]) == 0xBB &&
        static_cast<unsigned char>(buf[2]) == 0xBF) {
      pos = 3;
    }
    while (pos < buf.size() &&
           (buf[pos] == ' ' || buf[pos] == '\t' || buf[pos] == '\r' || buf[pos] == '\n')) {
      ++pos;
    }
    if (pos >= buf.size()) {
      return (buf.size() >= 64) ? -1 : 0;
    }
    const std::string rem = buf.substr(pos);
    static const char kHlsMagic[] = "#EXTM3U";
    static const char kDashMagic[] = "<MPD";
    static const char kXmlMagic[] = "<?xml";
    if (rem.rfind(kHlsMagic, 0) == 0) {
      *out_hls = true;
      return 1;
    }
    if (rem.rfind(kDashMagic, 0) == 0 ||
        (rem.rfind(kXmlMagic, 0) == 0 && rem.find(kDashMagic, 5) != std::string::npos)) {
      *out_dash = true;
      return 1;
    }
    if (rem.rfind(kXmlMagic, 0) == 0) {
      return (buf.size() >= 512) ? -1 : 0;
    }
    if (buf.size() >= 64) return -1;
    if (rem.size() < 7 && std::string(kHlsMagic).rfind(rem, 0) == 0) return 0;
    if (rem.size() < 4 && std::string(kDashMagic).rfind(rem, 0) == 0) return 0;
    if (rem.size() < 5 && std::string(kXmlMagic).rfind(rem, 0) == 0) return 0;
    return -1;
  };

  auto on_headers = [&](int status, const std::map<std::string, std::string>& hdrs) {
    headers_arrived = true;
    resp_status = status > 0 ? status : 502;
    resp_hdrs = hdrs;
    std::string location_hdr;
    for (const auto& kv : hdrs) {
      const std::string lk = ToLowerAscii(kv.first);
      if (lk == "x-kajo-final-url") {
        if (!IsAllowedMediaProxyTargetUrl(kv.second, allowed_local_origin_, /*resolve_dns=*/true)) {
          blocked_upstream = true;
          return;
        }
        effective_url = kv.second;
      } else if (lk == "location") {
        location_hdr = kv.second;
      } else if (lk == "content-encoding") {
        const std::string lv = TrimAscii(ToLowerAscii(kv.second));
        if (!lv.empty() && lv != "identity") {
          strip_content_len = true;
        }
      }
    }
    if (IsRedirectHttpStatus(resp_status) && !location_hdr.empty()) {
      const std::string resolved_loc = ResolveRelativeHttpUrl(effective_url, location_hdr);
      if (!IsAllowedMediaProxyTargetUrl(resolved_loc, allowed_local_origin_, /*resolve_dns=*/true)) {
        blocked_upstream = true;
        return;
      }
    }
    if (method != "HEAD" && status >= 200 && status < 300) {
      is_manifest = LooksLikeManifestResponse(effective_url, hdrs, &is_hls, &is_dash);
    }
    if (!is_manifest) {
      /* Always sniff non-HEAD 2xx responses regardless of Content-Type so a
       * spoofed video/mp4 or audio/mpeg header cannot bypass manifest rewriting. */
      if (method != "HEAD" && status >= 200 && status < 300) {
        sniff_manifest = true;
      } else {
        emit_stream_headers();
      }
    }
  };

  auto on_chunk = [&](const char* data, size_t len) -> bool {
    if (stopped_.load(std::memory_order_acquire) || write_failed || blocked_upstream) return false;
    if (!data || len == 0) return true;
    if (sniff_manifest) {
      sniff_buf.append(data, len);
      const int verdict = sniff_body_prefix(sniff_buf, &is_hls, &is_dash);
      if (verdict == 1) {
        is_manifest = true;
        sniff_manifest = false;
        manifest_buf = std::move(sniff_buf);
        sniff_buf.clear();
        if (manifest_buf.size() > 4U * 1024U * 1024U) {
          manifest_overflow = true;
          return false;
        }
        return true;
      }
      if (verdict < 0) {
        sniff_manifest = false;
        emit_stream_headers();
        if (!write_failed && !SendAllFd(client_fd, sniff_buf.data(), sniff_buf.size(), &stopped_)) {
          write_failed = true;
        }
        sniff_buf.clear();
        return !write_failed;
      }
      return true;
    }
    if (is_manifest) {
      if (manifest_buf.size() + len > 4U * 1024U * 1024U) {
        manifest_overflow = true;
        return false;
      }
      manifest_buf.append(data, len);
      return true;
    }
    if (!SendAllFd(client_fd, data, len, &stopped_)) {
      write_failed = true;
      return false;
    }
    return true;
  };

  auto on_done = [&](bool ok, const std::string& err) {
    if (stopped_.load(std::memory_order_acquire)) return;
    if (blocked_upstream) {
      SendStringFd(client_fd, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", &stopped_);
      return;
    }
    if (sniff_manifest) {
      sniff_manifest = false;
      emit_stream_headers();
      if (!write_failed && !sniff_buf.empty()) {
        if (!SendAllFd(client_fd, sniff_buf.data(), sniff_buf.size(), &stopped_)) {
          write_failed = true;
        }
      }
      sniff_buf.clear();
      return;
    }
    if (is_manifest) {
      if (!ok || manifest_overflow) {
        std::string msg = manifest_overflow ? "Manifest too large" : (err.empty() ? "Upstream error" : err);
        std::ostringstream hdr;
        hdr << "HTTP/1.1 502 Bad Gateway\r\nContent-Type: text/plain\r\nContent-Length: "
            << msg.size() << "\r\nConnection: close\r\n\r\n" << msg;
        SendStringFd(client_fd, hdr.str(), &stopped_);
        return;
      }
      std::string rewritten;
      std::string ct = "application/octet-stream";
      if (is_hls) {
        rewritten = RewriteHlsManifestForProxy(
            manifest_buf, effective_url, ProxyFetchPrefix(), allowed_local_origin_);
        ct = "application/vnd.apple.mpegurl";
      } else {
        rewritten = RewriteDashManifestForProxy(
            manifest_buf, effective_url, ProxyRelPrefix(), ProxyFetchPrefix(), allowed_local_origin_);
        ct = "application/dash+xml";
      }
      std::ostringstream hdr;
      hdr << "HTTP/1.1 " << resp_status << " OK\r\n"
          << "Content-Type: " << ct << "\r\n"
          << "Content-Length: " << rewritten.size() << "\r\n"
          << "Connection: close\r\n\r\n";
      if (SendStringFd(client_fd, hdr.str(), &stopped_)) {
        SendAllFd(client_fd, rewritten.data(), rewritten.size(), &stopped_);
      }
    } else if (!headers_arrived && !sent_stream_hdr) {
      std::string msg = err.empty() ? "Upstream request failed" : err;
      std::ostringstream hdr;
      hdr << "HTTP/1.1 502 Bad Gateway\r\nContent-Type: text/plain\r\nContent-Length: "
          << msg.size() << "\r\nConnection: close\r\n\r\n" << msg;
      SendStringFd(client_fd, hdr.str(), &stopped_);
    }
  };

  fetch_fn_(target_url, method, fwd_headers, &stopped_,
            std::move(on_headers), std::move(on_chunk), std::move(on_done));
  cleanup();
}


}  // namespace kajo_web
