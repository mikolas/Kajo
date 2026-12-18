#ifndef KAJO_WEB_CEF_MEDIA_DL_INTERNAL_H
#define KAJO_WEB_CEF_MEDIA_DL_INTERNAL_H

#include <cctype>
#include <string>

namespace kajo_web::detail {

inline std::string StripCrLf(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    if (c != '\r' && c != '\n') out.push_back(c);
  }
  return out;
}

inline std::string ToLowerAscii(const std::string& in) {
  std::string out = in;
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

inline std::string TrimAscii(const std::string& in) {
  size_t a = 0;
  size_t b = in.size();
  while (a < b && (in[a] == ' ' || in[a] == '\t' || in[a] == '\r' || in[a] == '\n')) ++a;
  while (b > a && (in[b - 1] == ' ' || in[b - 1] == '\t' || in[b - 1] == '\r' || in[b - 1] == '\n')) --b;
  return in.substr(a, b - a);
}

inline bool IsHttpOrHttpsUrl(const std::string& url) {
  const std::string lower = ToLowerAscii(TrimAscii(url));
  if (lower.rfind("http://", 0) == 0) return lower.size() > 7;
  if (lower.rfind("https://", 0) == 0) return lower.size() > 8;
  return false;
}

inline std::string ExtractUrlExtension(const std::string& url) {
  size_t end = url.find_first_of("?#");
  std::string path = (end == std::string::npos) ? url : url.substr(0, end);
  size_t slash = path.find_last_of('/');
  std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
  size_t dot = base.find_last_of('.');
  if (dot == std::string::npos || dot + 1 >= base.size()) return "";
  return ToLowerAscii(base.substr(dot + 1));
}

}  // namespace kajo_web::detail

#endif  // KAJO_WEB_CEF_MEDIA_DL_INTERNAL_H
