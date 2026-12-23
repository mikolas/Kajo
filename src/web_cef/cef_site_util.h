#ifndef KAJO_WEB_CEF_SITE_UTIL_H
#define KAJO_WEB_CEF_SITE_UTIL_H

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace kajo_web {

inline char ToLowerAsciiChar(unsigned char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c);
}

inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (ToLowerAsciiChar(static_cast<unsigned char>(a[i])) !=
        ToLowerAsciiChar(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

inline std::string ToLowerAsciiCopy(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char c : sv) {
    out.push_back(ToLowerAsciiChar(c));
  }
  return out;
}

inline bool IsIpLiteralHost(std::string_view host) {
  if (host.find(':') != std::string_view::npos) return true;
  bool all_digits_or_dots = !host.empty();
  for (unsigned char c : host) {
    if (!std::isdigit(c) && c != '.') {
      all_digits_or_dots = false;
      break;
    }
  }
  return all_digits_or_dots;
}

inline std::string_view RegistrableSiteHostView(std::string_view host) {
  while (!host.empty() && host.back() == '.') host.remove_suffix(1);
  if (host.empty() || IsIpLiteralHost(host)) return host;

  auto prev_label = [&](size_t& cur_end, size_t& out_start, size_t& out_len) -> bool {
    while (cur_end > 0 && host[cur_end - 1] == '.') --cur_end;
    if (cur_end == 0) return false;
    size_t dot = host.rfind('.', cur_end - 1);
    out_start = (dot == std::string_view::npos) ? 0 : dot + 1;
    out_len = cur_end - out_start;
    cur_end = (dot == std::string_view::npos) ? 0 : dot;
    return true;
  };

  size_t end = host.size();
  size_t l1_start = 0, l1_len = 0;
  size_t l2_start = 0, l2_len = 0;
  size_t l3_start = 0, l3_len = 0;
  if (!prev_label(end, l1_start, l1_len)) return host;
  if (!prev_label(end, l2_start, l2_len)) return host;
  if (!prev_label(end, l3_start, l3_len)) return host;

  static constexpr std::string_view kMultiTlds[] = {
      "co.uk", "org.uk", "ac.uk", "gov.uk",
      "com.au", "net.au", "org.au",
      "co.jp", "ne.jp", "or.jp",
      "com.br", "co.nz", "co.za", "co.kr",
      "com.cn", "com.tw", "com.hk",
      "co.in", "com.mx", "com.tr", "com.sg",
  };
  const std::string_view last2 = host.substr(l2_start);
  for (std::string_view tld : kMultiTlds) {
    if (EqualsIgnoreCaseAscii(last2, tld)) {
      return host.substr(l3_start);
    }
  }
  return last2;
}

inline std::string RegistrableSiteHost(const std::string& raw_host) {
  return ToLowerAsciiCopy(RegistrableSiteHostView(raw_host));
}

inline bool IsSameSiteHost(std::string_view a, std::string_view b) {
  if (a.empty() || b.empty()) return true;
  if (EqualsIgnoreCaseAscii(a, b)) return true;
  return EqualsIgnoreCaseAscii(RegistrableSiteHostView(a),
                               RegistrableSiteHostView(b));
}

inline bool IsLocalOrPrivateHost(const std::string& raw_host) {
  std::string host = ToLowerAsciiCopy(raw_host);
  if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
    host = host.substr(1, host.size() - 2);
  }
  while (!host.empty() && host.back() == '.') host.pop_back();
  if (host.empty()) return false;
  if (host == "localhost" || host == "::1") return true;
  if (host.size() > 10 && host.compare(host.size() - 10, 10, ".localhost") == 0) return true;
  if (host.size() > 6 && host.compare(host.size() - 6, 6, ".local") == 0) return true;
  if (host.rfind("127.", 0) == 0 || host.rfind("10.", 0) == 0 || host.rfind("192.168.", 0) == 0) {
    return true;
  }
  if (host.rfind("172.", 0) == 0) {
    size_t dot2 = host.find('.', 4);
    if (dot2 != std::string::npos && dot2 > 4) {
      bool all_digits = true;
      for (size_t i = 4; i < dot2; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(host[i]))) {
          all_digits = false;
          break;
        }
      }
      if (all_digits) {
        long second = std::strtol(host.substr(4, dot2 - 4).c_str(), nullptr, 10);
        if (second >= 16 && second <= 31) return true;
      }
    }
  }
  return false;
}

inline bool IsSafeHexColor(const std::string& s) {
  if (s.size() != 7 || s[0] != '#') return false;
  for (size_t i = 1; i < 7; ++i) {
    if (!std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
  }
  return true;
}

inline std::string SanitizeHexColor(const std::string& s, const char* fallback = "#0078d4") {
  if (IsSafeHexColor(s)) return s;
  return fallback ? std::string(fallback) : std::string("#0078d4");
}

inline std::string SanitizeSafeHref(const std::string& url) {
  std::string trimmed = url;
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) {
    trimmed.pop_back();
  }
  if (trimmed.empty()) return "#";
  const std::string low = ToLowerAsciiCopy(trimmed);
  if (low.rfind("http://", 0) == 0 ||
      low.rfind("https://", 0) == 0 ||
      low.rfind("kajo://", 0) == 0 ||
      low.rfind("file://", 0) == 0 ||
      low == "about:blank") {
    return trimmed;
  }
  return "#";
}

inline std::string DeriveOriginFaviconFallback(const std::string& url) {
  if (url.empty()) return "";
  for (unsigned char c : url) {
    if (c <= 0x20 || c == 0x7f) return "";
  }
  const std::string low = ToLowerAsciiCopy(url);
  std::string scheme;
  size_t pos = 0;
  if (low.rfind("https://", 0) == 0) {
    scheme = "https";
    pos = 8;
  } else if (low.rfind("http://", 0) == 0) {
    scheme = "http";
    pos = 7;
  } else {
    return "";
  }
  size_t end = url.find_first_of("/?#", pos);
  std::string auth = (end == std::string::npos) ? url.substr(pos) : url.substr(pos, end - pos);
  size_t at = auth.rfind('@');
  if (at != std::string::npos) auth = auth.substr(at + 1);
  if (auth.empty()) return "";
  if (auth.front() == '[') {
    size_t rb = auth.find(']');
    if (rb == std::string::npos || rb <= 1) return "";
    if (rb + 1 < auth.size()) {
      if (auth[rb + 1] != ':' || rb + 2 >= auth.size()) return "";
      for (size_t i = rb + 2; i < auth.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(auth[i]))) return "";
      }
    }
  } else {
    size_t colon = auth.find(':');
    if (colon != std::string::npos) {
      if (colon == 0) return "";
      if (colon + 1 >= auth.size()) {
        auth = auth.substr(0, colon);
      } else {
        for (size_t i = colon + 1; i < auth.size(); ++i) {
          if (!std::isdigit(static_cast<unsigned char>(auth[i]))) return "";
        }
      }
    }
  }
  return scheme + "://" + ToLowerAsciiCopy(auth) + "/favicon.ico";
}

struct ChromeUiMetrics {
  int topbar_height_px;
  int control_height_px;
  int icon_size_px;
  int infobar_height_px;
  int findbar_height_px;
  int compact_rail_width_px;
};

inline ChromeUiMetrics ComputeChromeUiMetrics(int ui_font_size_px) {
  const int fs = std::clamp(ui_font_size_px, 11, 20);
  ChromeUiMetrics m{};
  m.topbar_height_px = std::max(40, fs * 2 + 14);
  m.control_height_px = m.topbar_height_px - 12;
  m.icon_size_px = std::clamp(fs + 2, 14, 22);
  m.infobar_height_px = std::max(42, m.topbar_height_px + 2);
  m.findbar_height_px = std::max(48, m.topbar_height_px + 8);
  m.compact_rail_width_px = std::max(48, m.control_height_px + 18);
  return m;
}

enum class ZoomShortcutAction {
  kNone = 0,
  kZoomIn,
  kZoomOut,
  kZoomReset,
};

inline ZoomShortcutAction ClassifyZoomShortcutKey(int vk, int ch, int unmod_ch) {
  if (vk == 0xBB /*VK_OEM_PLUS*/ || vk == 0x6B /*VK_ADD*/ ||
      ch == '+' || ch == '=' || unmod_ch == '+' || unmod_ch == '=') {
    return ZoomShortcutAction::kZoomIn;
  }
  if (vk == 0xBD /*VK_OEM_MINUS*/ || vk == 0x6D /*VK_SUBTRACT*/ ||
      ch == '-' || unmod_ch == '-') {
    return ZoomShortcutAction::kZoomOut;
  }
  if (vk == '0' || vk == 0x60 /*VK_NUMPAD0*/ ||
      ch == '0' || unmod_ch == '0') {
    return ZoomShortcutAction::kZoomReset;
  }
  return ZoomShortcutAction::kNone;
}

enum class ShortcutDispatchPhase {
  kNone = 0,
  kPreKeyReserved,
  kPostKeyFallback,
};

/* Classifies browser shortcuts into Chrome-parity dispatch phases:
 * - kPreKeyReserved: handled in OnPreKeyEvent before the renderer (tab/window
 *   lifecycle shortcuts that sites cannot override).
 * - kPostKeyFallback: offered to the page first (with is_keyboard_shortcut=true)
 *   and handled in OnKeyEvent only if the page does not consume them (e.g.
 *   Ctrl+B bold, Ctrl+U underline, Ctrl+K insert-link, Ctrl+Shift+V paste plain
 *   text, Ctrl+F in-editor find, Ctrl+M meet mute, Ctrl+P print). */
inline ShortcutDispatchPhase ClassifyTabShortcutPhase(int vk,
                                                      bool ctrl,
                                                      bool shift,
                                                      bool alt,
                                                      int ch = 0,
                                                      int unmod_ch = 0) {
  if (ctrl && !alt) {
    if (vk == 'T' || (vk == 'W' && !shift) || (vk == 'Q' && !shift) ||
        (vk == 'L' && !shift) || (vk == 'N' && shift) ||
        (vk == 'U' && shift) || (vk == 0xBC /*VK_OEM_COMMA*/ && !shift) ||
        vk == 0x09 /*VK_TAB*/) {
      return ShortcutDispatchPhase::kPreKeyReserved;
    }
    if ((vk == 'K' && !shift) || (vk == 'F' && !shift) || vk == 'R' ||
        (vk == 0x74 /*Ctrl+F5*/ && !shift) || (vk == 'B' && !shift) ||
        (vk == 'U' && !shift) || (vk == 'D' && !shift) || vk == 'M' ||
        (vk == 'J' && !shift) || (vk == 'V' && shift) ||
        (vk == 'P' && !shift) ||
        ClassifyZoomShortcutKey(vk, ch, unmod_ch) != ZoomShortcutAction::kNone) {
      return ShortcutDispatchPhase::kPostKeyFallback;
    }
  }
  if (alt && !ctrl && !shift) {
    if (vk == 'D' || (vk >= '1' && vk <= '9')) {
      return ShortcutDispatchPhase::kPreKeyReserved;
    }
    if (vk == 0x25 /*LEFT*/ || vk == 0x27 /*RIGHT*/) {
      return ShortcutDispatchPhase::kPostKeyFallback;
    }
  }
  if (!ctrl && !alt && !shift) {
    if (vk == 0x70 /*F1*/ || vk == 0x7A /*F11*/ || vk == 0x7B /*F12*/) {
      return ShortcutDispatchPhase::kPreKeyReserved;
    }
    if (vk == 0x74 /*F5*/) {
      return ShortcutDispatchPhase::kPostKeyFallback;
    }
  }
  return ShortcutDispatchPhase::kNone;
}

inline double ZoomPercentToCefLevel(int zoom_pct) {
  if (zoom_pct <= 0 || zoom_pct == 100) return 0.0;
  return std::log(static_cast<double>(zoom_pct) / 100.0) / std::log(1.2);
}

inline std::string StripMenuMnemonic(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '&') {
      if (i + 1 < raw.size() && raw[i + 1] == '&') {
        out.push_back('&');
        ++i;
      } else if (i + 1 < raw.size() &&
                 !std::isspace(static_cast<unsigned char>(raw[i + 1])) &&
                 static_cast<unsigned char>(raw[i + 1]) >= 0x20) {
        continue;
      } else {
        out.push_back('&');
      }
    } else {
      out.push_back(raw[i]);
    }
  }
  return out;
}

inline std::string FormatMenuAccelerator(int key_code, bool shift, bool ctrl, bool alt) {
  if (key_code <= 0) return "";
  std::string key;
  if ((key_code >= 'A' && key_code <= 'Z') || (key_code >= '0' && key_code <= '9')) {
    key.push_back(static_cast<char>(key_code));
  } else if (key_code >= 0x70 && key_code <= 0x7B) {
    key = "F" + std::to_string(key_code - 0x70 + 1);
  } else {
    switch (key_code) {
      case 0x08: key = "Bksp"; break;
      case 0x09: key = "Tab"; break;
      case 0x0D: key = "Enter"; break;
      case 0x1B: key = "Esc"; break;
      case 0x20: key = "Space"; break;
      case 0x25: key = "←"; break;
      case 0x26: key = "↑"; break;
      case 0x27: key = "→"; break;
      case 0x28: key = "↓"; break;
      case 0x2E: key = "Del"; break;
      case 0xBB: key = "+"; break;
      case 0xBD: key = "-"; break;
      default: return "";
    }
  }
  std::string out;
  if (ctrl) out += "Ctrl+";
  if (alt) out += "Alt+";
  if (shift) out += "Shift+";
  out += key;
  return out;
}

struct ContextMenuBounds {
  int x = 0;
  int y = 0;
  int max_h = 80;
};

inline ContextMenuBounds ComputeContextMenuBounds(int anchor_x,
                                                  int anchor_y,
                                                  int menu_w,
                                                  int menu_h,
                                                  int viewport_w,
                                                  int viewport_h,
                                                  int margin = 6) {
  ContextMenuBounds b;
  const int safe_w = std::max(1, menu_w);
  const int safe_h = std::max(1, menu_h);
  const int m = std::max(0, margin);
  b.max_h = std::max(80, viewport_h - 2 * m);

  if (anchor_x + safe_w + m <= viewport_w) {
    b.x = anchor_x;
  } else if (anchor_x - safe_w >= m) {
    b.x = anchor_x - safe_w;
  } else {
    const int max_x = std::max(m, viewport_w - safe_w - m);
    b.x = std::clamp(anchor_x, m, max_x);
  }

  const int eff_h = std::min(safe_h, b.max_h);
  if (anchor_y + eff_h + m <= viewport_h) {
    b.y = anchor_y;
  } else if (anchor_y - eff_h >= m) {
    b.y = anchor_y - eff_h;
  } else {
    const int max_y = std::max(m, viewport_h - eff_h - m);
    b.y = std::clamp(anchor_y, m, max_y);
  }
  return b;
}

struct ContextMenuDimensions {
  int width = 224;
  int height = 36;
};

inline ContextMenuDimensions EstimateContextMenuDimensions(size_t item_count,
                                                           size_t sep_count,
                                                           size_t max_chars,
                                                           int sub_size_px,
                                                           bool has_back_header = false) {
  const int fs = std::clamp(sub_size_px, 10, 18);
  const int row_h = 12 + static_cast<int>(std::ceil(fs * 1.25));
  const int sep_h = 7;
  const int back_h = has_back_header ? (10 + fs) : 0;
  const int w = std::clamp(static_cast<int>(std::ceil(max_chars * fs * 0.66)) + 52, 216, 340);
  const int h = std::max(32, 8 + back_h + static_cast<int>(item_count) * row_h +
                                 static_cast<int>(sep_count) * sep_h);
  return {w, h};
}

inline bool IsSafeExternalProtocolScheme(const std::string& url,
                                         std::string* out_scheme = nullptr) {
  const size_t colon = url.find(':');
  if (colon == std::string::npos || colon == 0 || colon > 32) return false;
  std::string scheme;
  scheme.reserve(colon);
  for (size_t i = 0; i < colon; ++i) {
    unsigned char c = static_cast<unsigned char>(url[i]);
    if (i == 0) {
      if (!std::isalpha(c)) return false;
    } else if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') {
      return false;
    }
    scheme.push_back(static_cast<char>(std::tolower(c)));
  }
  static const char* const kAllowedSchemes[] = {
      "mailto",   "tel",      "sms",       "webcal",    "zoommtg",
      "zoomus",   "slack",    "msteams",   "teams",     "vscode",
      "vscode-insiders",      "magnet",    "steam",     "spotify",
      "discord",  "tg",       "sgnl",      "element",   "obsidian",
      "irc",      "ircs",     "matrix",    "ssh",       "sftp",
      "vnc",      "rdp",      "itms",      "itms-apps", "geo",
      "callto",   "facetime", "feed",      "news",      "xmpp",
      "sip",      "sips",
  };
  for (const char* allowed : kAllowedSchemes) {
    if (scheme == allowed) {
      if (out_scheme) *out_scheme = scheme;
      return true;
    }
  }
  return false;
}

inline std::string FormatCertErrorLabel(int error_code) {
  switch (error_code) {
    case -200: return "Certificate Common Name Mismatch (ERR_CERT_COMMON_NAME_INVALID)";
    case -201: return "Certificate Expired or Not Yet Valid (ERR_CERT_DATE_INVALID)";
    case -202: return "Untrusted Certificate Authority (ERR_CERT_AUTHORITY_INVALID)";
    case -203: return "Certificate Contains Errors (ERR_CERT_CONTAINS_ERRORS)";
    case -204: return "No Revocation Mechanism (ERR_CERT_NO_REVOCATION_MECHANISM)";
    case -205: return "Unable to Check Revocation (ERR_CERT_UNABLE_TO_CHECK_REVOCATION)";
    case -206: return "Certificate Revoked (ERR_CERT_REVOKED)";
    case -207: return "Invalid Certificate (ERR_CERT_INVALID)";
    case -208: return "Weak Signature Algorithm (ERR_CERT_WEAK_SIGNATURE_ALGORITHM)";
    case -210: return "Non-Unique Certificate Name (ERR_CERT_NON_UNIQUE_NAME)";
    case -211: return "Weak Certificate Key (ERR_CERT_WEAK_KEY)";
    case -212: return "Name Constraint Violation (ERR_CERT_NAME_CONSTRAINT_VIOLATION)";
    case -213: return "Certificate Validity Too Long (ERR_CERT_VALIDITY_TOO_LONG)";
    case -214: return "Certificate Transparency Required (ERR_CERTIFICATE_TRANSPARENCY_REQUIRED)";
    case -215: return "Symantec Legacy Certificate (ERR_CERT_SYMANTEC_LEGACY)";
    case -217: return "Known Interception Certificate (ERR_CERT_KNOWN_INTERCEPTION_BLOCKED)";
    default: return "SSL Certificate Error (" + std::to_string(error_code) + ")";
  }
}

inline std::string SanitizePdfFilename(const std::string& raw_title) {
  std::string src = raw_title;
  while (!src.empty() && std::isspace(static_cast<unsigned char>(src.back()))) src.pop_back();
  if (src.size() >= 4 && ToLowerAsciiCopy(src.substr(src.size() - 4)) == ".pdf") {
    src.resize(src.size() - 4);
  }
  std::string out;
  out.reserve(std::min<size_t>(src.size(), 80) + 4);
  bool prev_space = true;
  for (unsigned char c : src) {
    if (out.size() >= 80) break;
    if (std::isalnum(c) || c == '-' || c == '_') {
      out.push_back(static_cast<char>(c));
      prev_space = false;
    } else if ((c == ' ' || c == '.') && !prev_space) {
      out.push_back('_');
      prev_space = true;
    }
  }
  while (!out.empty() && (out.back() == '_' || out.back() == '.' || out.back() == '-')) {
    out.pop_back();
  }
  if (out.empty()) out = "page";
  out += ".pdf";
  return out;
}

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_SITE_UTIL_H
