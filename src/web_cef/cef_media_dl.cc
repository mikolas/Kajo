#include "web_cef/cef_media_dl.h"
#include "web_cef/cef_media_dl_internal.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <sys/stat.h>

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

constexpr const char* kHlsAllowedExtensions =
    "m3u8,m3u,ts,m2ts,mts,m4s,m4v,m4a,mp4,fmp4,cmfv,cmfa,cmft,"
    "aac,mp3,ac3,eac3,ec3,flac,ogg,oga,ogv,opus,webm,mkv,mov,mpeg,mpegts,mpg,3gp,wav,"
    "vtt,webvtt,ttml,srt,key,bin,jpg,jpeg,png,webp";
constexpr const char* kHlsAllowedSegmentExtensions =
    "ts,m2ts,mts,m4s,m4v,m4a,mp4,fmp4,cmfv,cmfa,cmft,"
    "aac,mp3,ac3,eac3,ec3,flac,ogg,oga,ogv,opus,webm,mkv,mov,mpeg,mpegts,mpg,3gp,wav,"
    "vtt,webvtt,ttml,srt,jpg,jpeg,png,webp";
constexpr const char* kDashAllowedExtensions =
    "mpd,xml,m4s,m4v,m4a,mp4,fmp4,cmfv,cmfa,cmft,aac,mp3,ac3,eac3,ec3,"
    "webm,mkv,mov,ts,ogg,opus,vtt,webvtt,ttml";

int64_t ParseUnitBytes(double val, const std::string& unit) {
  if (val <= 0.0) return 0;
  const std::string u = ToLowerAscii(unit);
  double mult = 1.0;
  if (u == "kib" || u == "kib/s") mult = 1024.0;
  else if (u == "mib" || u == "mib/s") mult = 1024.0 * 1024.0;
  else if (u == "gib" || u == "gib/s") mult = 1024.0 * 1024.0 * 1024.0;
  else if (u == "kb" || u == "kb/s") mult = 1000.0;
  else if (u == "mb" || u == "mb/s") mult = 1000.0 * 1000.0;
  else if (u == "gb" || u == "gb/s") mult = 1000.0 * 1000.0 * 1000.0;
  return static_cast<int64_t>(val * mult);
}

int64_t FileSizeBytes(const std::string& path) {
  if (path.empty()) return 0;
  GStatBuf st{};
  if (g_stat(path.c_str(), &st) == 0 && st.st_size > 0) {
    return static_cast<int64_t>(st.st_size);
  }
  return 0;
}

void RemoveTempFileSecurely(const std::string& path) {
  if (path.empty()) return;
  FILE* fp = std::fopen(path.c_str(), "r+b");
  if (fp) {
    if (std::fseek(fp, 0, SEEK_END) == 0) {
      long sz = std::ftell(fp);
      if (sz > 0 && sz < 1024L * 1024L) {
        std::rewind(fp);
        std::vector<char> zeros(static_cast<size_t>(sz), '\0');
        (void)std::fwrite(zeros.data(), 1, zeros.size(), fp);
        std::fflush(fp);
      }
    }
    std::fclose(fp);
  }
  g_unlink(path.c_str());
}

std::string MapMimeToExt(const std::string& mime, const std::string& uri) {
  const std::string m = ToLowerAscii(mime);
  if (m.find("webm") != std::string::npos) return "webm";
  if (m.find("matroska") != std::string::npos) return "mkv";
  if (m.find("audio/mpeg") != std::string::npos) return "mp3";
  if (m.find("audio/mp4") != std::string::npos || m.find("m4a") != std::string::npos) return "m4a";
  if (m.find("ogg") != std::string::npos) return "ogg";
  if (m.find("quicktime") != std::string::npos) return "mov";
  std::string ext = ExtractUrlExtension(uri);
  if (ext == "webm" || ext == "mkv" || ext == "mov" || ext == "m4v" ||
      ext == "m4a" || ext == "mp3" || ext == "flv" || ext == "mp4") {
    return ext;
  }
  return "mp4";
}

std::string LastNonEmptyLine(const std::string& text) {
  std::string last;
  std::istringstream iss(text);
  std::string line;
  while (std::getline(iss, line)) {
    std::string t = TrimAscii(line);
    if (!t.empty()) last = t;
  }
  return last;
}

bool IsHttpOrHttpsUrl(const std::string& url) {
  const std::string lower = ToLowerAscii(url);
  if (lower.rfind("http://", 0) == 0) {
    return url.size() > 7;
  }
  if (lower.rfind("https://", 0) == 0) {
    return url.size() > 8;
  }
  return false;
}

bool RealpathString(const std::string& path, std::string* out) {
  if (path.empty() || !out || path.find('\0') != std::string::npos) return false;
  char* resolved = ::realpath(path.c_str(), nullptr);
  if (!resolved) return false;
  out->assign(resolved);
  std::free(resolved);
  return true;
}

bool IsPathStrictlyInsideDir(const std::string& canonical_path,
                             const std::string& canonical_dir) {
  if (canonical_path.empty() || canonical_dir.empty()) return false;
  std::string prefix = canonical_dir;
  if (prefix.back() != '/') prefix.push_back('/');
  return canonical_path.size() > prefix.size() &&
         canonical_path.compare(0, prefix.size(), prefix) == 0;
}

bool ResolveConfinedRegularFile(const std::string& dir,
                                const std::string& candidate_path,
                                std::string* out_canonical_path) {
  if (dir.empty() || candidate_path.empty() || !out_canonical_path) return false;
  if (candidate_path.find('\0') != std::string::npos) return false;

  std::string canonical_dir;
  if (!RealpathString(dir, &canonical_dir)) return false;

  struct stat lst{};
  if (::lstat(candidate_path.c_str(), &lst) != 0) {
    /* If the target does not exist yet, validate parent containment but do not
     * treat a nonexistent path as a valid regular file. */
    if (errno == ENOENT) {
      g_autofree gchar* parent = g_path_get_dirname(candidate_path.c_str());
      std::string canonical_parent;
      if (parent && RealpathString(parent, &canonical_parent)) {
        (void)(canonical_parent == canonical_dir ||
               IsPathStrictlyInsideDir(canonical_parent, canonical_dir));
      }
    }
    return false;
  }
  if (!S_ISREG(lst.st_mode)) return false;

  std::string canonical_candidate;
  if (!RealpathString(candidate_path, &canonical_candidate)) return false;
  if (!IsPathStrictlyInsideDir(canonical_candidate, canonical_dir)) return false;

  *out_canonical_path = std::move(canonical_candidate);
  return true;
}

}  // namespace

struct MediaDownloadManager::Job {
  uint32_t id = 0;
  std::atomic<bool> canceled{false};
  std::atomic<bool> finished{false};
  GCancellable* cancellable = nullptr;
  std::mutex proc_mu;
  GSubprocess* proc = nullptr;
  std::weak_ptr<MediaLoopbackProxy> proxy;
  std::thread worker;

  Job() : cancellable(g_cancellable_new()) {}

  ~Job() {
    if (proc) {
      g_object_unref(proc);
      proc = nullptr;
    }
    if (cancellable) {
      g_object_unref(cancellable);
      cancellable = nullptr;
    }
  }
};

std::string SanitizeMediaFilename(const std::string& raw, const std::string& fallback_stem) {
  std::string s = raw;
  size_t q = s.find_first_of("?#");
  if (q != std::string::npos && (s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0)) {
    s = s.substr(0, q);
  }
  size_t slash = s.find_last_of("/\\");
  if (slash != std::string::npos &&
      (raw.rfind("http://", 0) == 0 || raw.rfind("https://", 0) == 0 || raw.rfind("file://", 0) == 0)) {
    s = s.substr(slash + 1);
  }
  for (const char* ext : {".m3u8", ".mpd", ".mp4", ".webm", ".mkv", ".ts", ".m4a", ".mp3"}) {
    const size_t elen = std::strlen(ext);
    if (s.size() > elen && g_ascii_strcasecmp(s.c_str() + s.size() - elen, ext) == 0) {
      s.resize(s.size() - elen);
      break;
    }
  }

  std::string out;
  out.reserve(s.size());
  for (unsigned char ch : s) {
    if (ch < 32 || ch == 127) continue;
    if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' ||
        ch == '"' || ch == '<' || ch == '>' || ch == '|') {
      out.push_back('_');
    } else {
      out.push_back(static_cast<char>(ch));
    }
  }
  while (!out.empty() && (out.front() == ' ' || out.front() == '.' || out.front() == '_')) {
    out.erase(out.begin());
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '.' || out.back() == '_')) {
    out.pop_back();
  }
  if (out.size() > 110) out.resize(110);
  if (out.empty()) return fallback_stem.empty() ? "video" : fallback_stem;
  return out;
}

std::string BuildUniqueMediaPath(const std::string& dir,
                                 const std::string& stem,
                                 const std::string& ext) {
  const std::string clean_stem = SanitizeMediaFilename(stem, "video");
  const std::string clean_ext = (!ext.empty() && ext.front() == '.') ? ext.substr(1) : ext;
  const std::string suffix = clean_ext.empty() ? "" : ("." + clean_ext);
  const std::string base_dir = dir.empty() ? "." : dir;

  for (int idx = 0; idx < 1000; ++idx) {
    std::string fname = (idx == 0)
                            ? (clean_stem + suffix)
                            : (clean_stem + "-" + std::to_string(idx) + suffix);
    g_autofree gchar* joined = g_build_filename(base_dir.c_str(), fname.c_str(), nullptr);
    if (joined && !g_file_test(joined, G_FILE_TEST_EXISTS)) {
      return std::string(joined);
    }
  }
  g_autofree gchar* fallback = g_build_filename(
      base_dir.c_str(), (clean_stem + "-" + std::to_string(g_get_real_time()) + suffix).c_str(),
      nullptr);
  return fallback ? std::string(fallback) : (clean_stem + suffix);
}

std::string BuildFfmpegHeaderArg(const std::string& referer, const std::string& cookie_header) {
  std::string out;
  const std::string ref = StripCrLf(referer);
  const std::string ck = StripCrLf(cookie_header);
  if (!ref.empty()) out += "Referer: " + ref + "\r\n";
  if (!ck.empty()) out += "Cookie: " + ck + "\r\n";
  return out;
}

std::vector<std::string> BuildFfmpegRemuxArgs(const std::string& ffmpeg_bin,
                                              const std::string& uri,
                                              const std::string& out_path,
                                              const std::string& headers_arg,
                                              const std::string& user_agent,
                                              bool mkv_fallback) {
  const bool is_http = IsHttpOrHttpsUrl(uri);
  std::vector<std::string> args = {
      ffmpeg_bin.empty() ? "ffmpeg" : ffmpeg_bin,
      "-y",
      "-nostdin",
      "-hide_banner",
      "-loglevel",
      "error",
      "-progress",
      "pipe:1",
      "-protocol_whitelist",
      is_http ? "http,https,tcp,tls,crypto" : "file,crypto",
  };
  if (ToLowerAscii(uri).find(".m3u8") != std::string::npos) {
    args.emplace_back("-allowed_extensions");
    args.emplace_back(kHlsAllowedExtensions);
    args.emplace_back("-allowed_segment_extensions");
    args.emplace_back(kHlsAllowedSegmentExtensions);
    args.emplace_back("-extension_picky");
    args.emplace_back("0");
    args.emplace_back("-seg_max_retry");
    args.emplace_back("3");
  }
  if (is_http) {
    if (!user_agent.empty()) {
      args.emplace_back("-user_agent");
      args.push_back(StripCrLf(user_agent));
    }
    if (!headers_arg.empty()) {
      args.emplace_back("-headers");
      args.push_back(headers_arg);
    }
  }
  args.emplace_back("-i");
  args.push_back(uri);
  args.emplace_back("-c");
  args.emplace_back("copy");
  if (!mkv_fallback) {
    args.emplace_back("-bsf:a");
    args.emplace_back("aac_adtstoasc");
    args.emplace_back("-movflags");
    args.emplace_back("+faststart");
  }
  args.push_back(out_path);
  return args;
}

std::vector<std::string> BuildFfmpegJobArgs(const FfmpegJobSpec& spec) {
  std::vector<std::string> args = {
      spec.ffmpeg_bin.empty() ? "ffmpeg" : spec.ffmpeg_bin,
      "-y",
      "-nostdin",
      "-hide_banner",
      "-loglevel",
      "error",
      "-progress",
      "pipe:1",
  };

  auto append_input_opts = [&](const std::string& url, const std::string& fmt_override) {
    const bool is_http = IsHttpOrHttpsUrl(url);
    args.emplace_back("-protocol_whitelist");
    if (spec.proxied) {
      args.emplace_back("http,tcp,crypto");
    } else if (is_http) {
      args.emplace_back("http,https,tcp,tls,crypto");
    } else {
      args.emplace_back("file,crypto");
    }
    if (!fmt_override.empty()) {
      args.emplace_back("-f");
      args.push_back(fmt_override);
      if (fmt_override == "hls") {
        args.emplace_back("-allowed_extensions");
        args.emplace_back(kHlsAllowedExtensions);
        args.emplace_back("-allowed_segment_extensions");
        args.emplace_back(kHlsAllowedSegmentExtensions);
        args.emplace_back("-extension_picky");
        args.emplace_back("0");
        args.emplace_back("-seg_max_retry");
        args.emplace_back("3");
      } else if (fmt_override == "dash") {
        args.emplace_back("-allowed_extensions");
        args.emplace_back(kDashAllowedExtensions);
      }
    }
    if (is_http) {
      if (spec.proxied) {
        args.emplace_back("-http_persistent");
        args.emplace_back("0");
      } else {
        if (!spec.user_agent.empty()) {
          args.emplace_back("-user_agent");
          args.push_back(StripCrLf(spec.user_agent));
        }
        if (!spec.headers_arg.empty()) {
          args.emplace_back("-headers");
          args.push_back(spec.headers_arg);
        }
      }
    }
  };

  append_input_opts(spec.video_uri, spec.input_format);
  args.emplace_back("-i");
  args.push_back(spec.video_uri);

  int next_idx = 1;
  int audio_in_idx = -1;
  if (!spec.audio_uri.empty() && spec.audio_uri != spec.video_uri) {
    const std::string afmt = (spec.input_format == "hls") ? "hls" : "";
    append_input_opts(spec.audio_uri, afmt);
    args.emplace_back("-i");
    args.push_back(spec.audio_uri);
    audio_in_idx = next_idx++;
  }

  int sub_in_idx = -1;
  if (!spec.subtitle_uri.empty() && !spec.audio_only) {
    const std::string sfmt = (spec.subtitle_uri.find(".m3u8") != std::string::npos ||
                              spec.input_format == "hls")
                                 ? "hls"
                                 : "";
    append_input_opts(spec.subtitle_uri, sfmt);
    args.emplace_back("-i");
    args.push_back(spec.subtitle_uri);
    sub_in_idx = next_idx++;
  }

  if (spec.audio_only) {
    if (audio_in_idx >= 0) {
      args.emplace_back("-map");
      args.push_back(std::to_string(audio_in_idx) + ":a:0?");
    } else if (!spec.dash_rep_id.empty()) {
      args.emplace_back("-map");
      args.push_back("0:m:id:" + spec.dash_rep_id + "?");
    } else {
      args.emplace_back("-map");
      args.emplace_back("0:a:0?");
    }
    args.emplace_back("-vn");
  } else {
    if (!spec.dash_rep_id.empty() && spec.input_format == "dash") {
      args.emplace_back("-map");
      args.push_back("0:m:id:" + spec.dash_rep_id + "?");
      args.emplace_back("-map");
      args.emplace_back("0:v:0?");
    } else {
      args.emplace_back("-map");
      args.emplace_back("0:v:0?");
    }
    if (audio_in_idx >= 0) {
      args.emplace_back("-map");
      args.push_back(std::to_string(audio_in_idx) + ":a:0?");
    } else {
      args.emplace_back("-map");
      args.emplace_back("0:a:0?");
    }
    if (sub_in_idx >= 0) {
      args.emplace_back("-map");
      args.push_back(std::to_string(sub_in_idx) + ":s:0?");
    }
  }

  args.emplace_back("-c");
  args.emplace_back("copy");
  if (sub_in_idx >= 0 && !spec.mkv_fallback && !spec.audio_only) {
    args.emplace_back("-c:s");
    args.emplace_back("mov_text");
  }
  args.emplace_back("-avoid_negative_ts");
  args.emplace_back("make_zero");
  if (!spec.mkv_fallback && !spec.audio_only) {
    args.emplace_back("-movflags");
    args.emplace_back("+faststart");
  }
  args.push_back(spec.out_path);
  return args;
}

std::string FormatNetscapeCookieLine(const std::string& domain,
                                     bool include_subdomains,
                                     const std::string& path,
                                     bool secure,
                                     int64_t expires_unix,
                                     const std::string& name,
                                     const std::string& value) {
  std::ostringstream oss;
  std::string dom = StripCrLf(domain);
  if (include_subdomains && !dom.empty() && dom.front() != '.') {
    dom = "." + dom;
  }
  oss << dom << '\t'
      << (include_subdomains ? "TRUE" : "FALSE") << '\t'
      << (path.empty() ? "/" : StripCrLf(path)) << '\t'
      << (secure ? "TRUE" : "FALSE") << '\t'
      << std::max<int64_t>(0, expires_unix) << '\t'
      << StripCrLf(name) << '\t'
      << StripCrLf(value);
  return oss.str();
}

std::vector<YtDlpFormatOption> ParseYtDlpInfoJson(const std::string& json_text,
                                                  std::string* out_title) {
  std::vector<YtDlpFormatOption> out;
  if (json_text.empty()) return out;

  g_autoptr(JsonParser) parser = json_parser_new();
  if (!json_parser_load_from_data(parser, json_text.data(), static_cast<gssize>(json_text.size()), nullptr)) {
    return out;
  }
  JsonNode* root_node = json_parser_get_root(parser);
  if (!root_node || !JSON_NODE_HOLDS_OBJECT(root_node)) return out;
  JsonObject* root = json_node_get_object(root_node);

  if (out_title && json_object_has_member(root, "title")) {
    const gchar* t = json_object_get_string_member_with_default(root, "title", "");
    if (t) *out_title = t;
  }
  const double dur = json_object_get_double_member_with_default(root, "duration", 0.0);

  if (!json_object_has_member(root, "formats")) return out;
  JsonArray* fmts = json_object_get_array_member(root, "formats");
  if (!fmts) return out;

  const guint n = json_array_get_length(fmts);
  std::unordered_set<std::string> seen;
  for (guint i = 0; i < n; ++i) {
    JsonObject* f = json_array_get_object_element(fmts, i);
    if (!f) continue;
    const gchar* fid = json_object_get_string_member_with_default(f, "format_id", "");
    const gchar* ext = json_object_get_string_member_with_default(f, "ext", "");
    const gchar* vcodec = json_object_get_string_member_with_default(f, "vcodec", "none");
    const gchar* acodec = json_object_get_string_member_with_default(f, "acodec", "none");
    const gchar* note = json_object_get_string_member_with_default(f, "format_note", "");
    if (!fid || !fid[0]) continue;
    if (g_strcmp0(ext, "mhtml") == 0) continue; /* storyboard thumbnails */

    const bool has_v = (vcodec && g_strcmp0(vcodec, "none") != 0);
    const bool has_a = (acodec && g_strcmp0(acodec, "none") != 0);
    if (!has_v && !has_a) continue;

    YtDlpFormatOption opt;
    opt.format_id = fid;
    opt.ext = ext ? ext : "";
    opt.width = static_cast<int>(json_object_get_int_member_with_default(f, "width", 0));
    opt.height = static_cast<int>(json_object_get_int_member_with_default(f, "height", 0));
    double tbr = json_object_get_double_member_with_default(f, "tbr", 0.0);
    opt.bandwidth = tbr > 0.0 ? static_cast<int64_t>(tbr * 1000.0) : 0;
    opt.filesize = static_cast<int64_t>(json_object_get_int_member_with_default(f, "filesize", 0));
    if (opt.filesize <= 0) {
      opt.filesize = static_cast<int64_t>(
          json_object_get_int_member_with_default(f, "filesize_approx", 0));
    }
    opt.duration_sec = dur > 0.0 ? dur : 0.0;
    opt.audio_only = (!has_v && has_a);

    std::ostringstream lbl;
    if (opt.audio_only) {
      lbl << "Audio";
      if (!opt.ext.empty()) lbl << " (" << opt.ext << ")";
      if (tbr > 0.0) lbl << " · " << static_cast<int>(tbr + 0.5) << " kbps";
    } else if (opt.height > 0) {
      lbl << opt.height << "p";
      if (!opt.ext.empty()) lbl << " " << ToLowerAscii(opt.ext);
      if (note && note[0]) lbl << " · " << note;
      if (!has_a) lbl << " (+auto audio)";
    } else {
      lbl << "Format " << opt.format_id;
      if (!opt.ext.empty()) lbl << " (" << opt.ext << ")";
    }
    opt.label = lbl.str();
    if (!seen.insert(opt.format_id).second) continue;
    out.push_back(std::move(opt));
  }

  std::sort(out.begin(), out.end(), [](const YtDlpFormatOption& a, const YtDlpFormatOption& b) {
    if (a.audio_only != b.audio_only) return !a.audio_only;
    if (a.height != b.height) return a.height > b.height;
    return a.bandwidth > b.bandwidth;
  });
  if (out.size() > 24) out.resize(24);
  return out;
}

bool ParseFfmpegProgressLine(const std::string& line, MediaProgressSample* sample) {
  if (!sample) return false;
  const size_t eq = line.find('=');
  if (eq == std::string::npos || eq == 0) return false;
  std::string k = line.substr(0, eq);
  std::string v = line.substr(eq + 1);
  while (!v.empty() && (v.back() == '\r' || v.back() == '\n' || v.back() == ' ')) v.pop_back();

  if (k == "out_time_us" || k == "out_time_ms") {
    sample->out_time_us = std::max<int64_t>(0, std::strtoll(v.c_str(), nullptr, 10));
    return true;
  }
  if (k == "total_size") {
    sample->total_size = std::max<int64_t>(0, std::strtoll(v.c_str(), nullptr, 10));
    return true;
  }
  if (k == "speed") {
    sample->speed_x = std::max(0.0, std::strtod(v.c_str(), nullptr));
    return true;
  }
  if (k == "progress") {
    sample->progress_end = (v == "end");
    return true;
  }
  return false;
}

bool ParseYtDlpProgressLine(const std::string& line,
                            int* out_percent,
                            int64_t* out_speed_bps,
                            int64_t* out_total_bytes) {
  if (line.find("[download]") == std::string::npos) return false;
  const size_t pct_pos = line.find('%');
  if (pct_pos == std::string::npos || pct_pos == 0) return false;

  size_t num_start = pct_pos;
  while (num_start > 0 &&
         (std::isdigit(static_cast<unsigned char>(line[num_start - 1])) || line[num_start - 1] == '.')) {
    --num_start;
  }
  if (num_start == pct_pos) return false;

  const double pct_d = std::strtod(line.substr(num_start, pct_pos - num_start).c_str(), nullptr);
  if (out_percent) *out_percent = std::clamp(static_cast<int>(pct_d + 0.5), 0, 100);

  if (out_total_bytes) {
    size_t of_pos = line.find(" of ", pct_pos);
    if (of_pos != std::string::npos) {
      size_t p = of_pos + 4;
      while (p < line.size() && (line[p] == ' ' || line[p] == '~')) ++p;
      char* endp = nullptr;
      double val = std::strtod(line.c_str() + p, &endp);
      if (endp && endp > line.c_str() + p) {
        size_t ustart = static_cast<size_t>(endp - line.c_str());
        size_t uend = ustart;
        while (uend < line.size() && !std::isspace(static_cast<unsigned char>(line[uend]))) ++uend;
        int64_t bytes = ParseUnitBytes(val, line.substr(ustart, uend - ustart));
        if (bytes > 0) *out_total_bytes = bytes;
      }
    }
  }

  if (out_speed_bps) {
    size_t at_pos = line.find(" at ", pct_pos);
    if (at_pos != std::string::npos) {
      size_t p = at_pos + 4;
      while (p < line.size() && line[p] == ' ') ++p;
      char* endp = nullptr;
      double val = std::strtod(line.c_str() + p, &endp);
      if (endp && endp > line.c_str() + p) {
        size_t ustart = static_cast<size_t>(endp - line.c_str());
        size_t uend = ustart;
        while (uend < line.size() && !std::isspace(static_cast<unsigned char>(line[uend]))) ++uend;
        int64_t bps = ParseUnitBytes(val, line.substr(ustart, uend - ustart));
        if (bps >= 0) *out_speed_bps = bps;
      }
    }
  }
  return true;
}

bool IsFfmpegAvailable() {
  g_autofree gchar* p = g_find_program_in_path("ffmpeg");
  return p != nullptr && p[0] != '\0';
}

bool IsYtDlpAvailable() {
  g_autofree gchar* p = g_find_program_in_path("yt-dlp");
  return p != nullptr && p[0] != '\0';
}

/* ── MediaDownloadManager ──────────────────────────────────────────────────────────────── */

MediaDownloadManager::MediaDownloadManager(ProgressCb cb) : cb_(std::move(cb)) {}

MediaDownloadManager::~MediaDownloadManager() {
  CancelAll();
}

uint32_t MediaDownloadManager::AllocateIdLocked() {
  uint32_t id = next_id_++;
  if (next_id_ < 0x80000001u) next_id_ = 0x80000001u;
  return id;
}

std::string MediaDownloadManager::ResolveDownloadDir(const std::string& requested) const {
  std::string dir = requested;
  if (dir.empty()) {
    const gchar* dl = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    dir = dl ? dl : g_get_home_dir();
  }
  g_mkdir_with_parents(dir.c_str(), 0755);
  return dir;
}

void MediaDownloadManager::ReapFinishedLocked() {
  for (auto it = jobs_.begin(); it != jobs_.end();) {
    if (it->second && it->second->finished.load(std::memory_order_acquire)) {
      if (it->second->worker.joinable()) it->second->worker.join();
      it = jobs_.erase(it);
    } else {
      ++it;
    }
  }
}

void MediaDownloadManager::EmitUpdate(const ChromeDownloadView& dl) {
  if (cb_) cb_(dl);
}

bool MediaDownloadManager::HasJob(uint32_t id) const {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = jobs_.find(id);
  return it != jobs_.end() && it->second && !it->second->finished.load(std::memory_order_acquire);
}

bool MediaDownloadManager::Cancel(uint32_t id) {
  std::shared_ptr<Job> job;
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = jobs_.find(id);
    if (it == jobs_.end() || !it->second) return false;
    job = it->second;
  }
  job->canceled.store(true, std::memory_order_release);
  if (job->cancellable) g_cancellable_cancel(job->cancellable);
  std::shared_ptr<MediaLoopbackProxy> proxy;
  {
    std::lock_guard<std::mutex> plock(job->proc_mu);
    if (job->proc) g_subprocess_force_exit(job->proc);
    proxy = job->proxy.lock();
  }
  if (proxy) proxy->Stop();
  return true;
}

void MediaDownloadManager::CancelAll() {
  std::map<uint32_t, std::shared_ptr<Job>> snapshot;
  {
    std::lock_guard<std::mutex> lock(mu_);
    snapshot.swap(jobs_);
  }
  for (auto& kv : snapshot) {
    if (!kv.second) continue;
    kv.second->canceled.store(true, std::memory_order_release);
    if (kv.second->cancellable) g_cancellable_cancel(kv.second->cancellable);
    std::shared_ptr<MediaLoopbackProxy> proxy;
    {
      std::lock_guard<std::mutex> plock(kv.second->proc_mu);
      if (kv.second->proc) g_subprocess_force_exit(kv.second->proc);
      proxy = kv.second->proxy.lock();
    }
    if (proxy) proxy->Stop();
  }
  for (auto& kv : snapshot) {
    if (kv.second && kv.second->worker.joinable()) {
      kv.second->worker.join();
    }
  }
}

uint32_t MediaDownloadManager::StartFfmpegStream(const std::string& uri,
                                                 const std::string& suggested_title,
                                                 const std::string& download_dir,
                                                 const std::string& referer,
                                                 const std::string& user_agent,
                                                 const std::string& cookie_header) {
  g_autofree gchar* ffmpeg_path = g_find_program_in_path("ffmpeg");
  if (!ffmpeg_path || uri.empty()) return 0;

  std::lock_guard<std::mutex> lock(mu_);
  ReapFinishedLocked();
  auto job = std::make_shared<Job>();
  job->id = AllocateIdLocked();

  std::string dir = ResolveDownloadDir(download_dir);
  std::string stem = SanitizeMediaFilename(suggested_title, "");
  if (stem.empty()) stem = SanitizeMediaFilename(uri, "stream");

  FfmpegJobSpec spec;
  spec.ffmpeg_bin = ffmpeg_path;
  spec.video_uri = StripUrlFragment(uri);
  spec.headers_arg = BuildFfmpegHeaderArg(referer, cookie_header);
  spec.user_agent = user_agent;
  spec.proxied = false;

  jobs_[job->id] = job;
  job->worker = std::thread([this, job, uri, dir, stem, spec]() mutable {
    RunFfmpegJob(job, uri, dir, stem, 0.0, std::move(spec), nullptr);
  });
  return job->id;
}

uint32_t MediaDownloadManager::StartProxiedStream(const ProxiedStreamRequest& req,
                                                  MediaFetchStreamFn fetcher) {
  g_autofree gchar* ffmpeg_path = g_find_program_in_path("ffmpeg");
  if (!ffmpeg_path || req.video_uri.empty() || !fetcher) return 0;

  auto proxy = std::make_shared<MediaLoopbackProxy>(std::move(fetcher));
  if (!proxy->Start()) return 0;

  std::lock_guard<std::mutex> lock(mu_);
  ReapFinishedLocked();
  auto job = std::make_shared<Job>();
  job->id = AllocateIdLocked();
  job->proxy = proxy;

  std::string dir = ResolveDownloadDir(req.download_dir);
  std::string stem = SanitizeMediaFilename(req.suggested_title, "");
  if (stem.empty()) stem = SanitizeMediaFilename(req.video_uri, "stream");

  FfmpegJobSpec spec;
  spec.ffmpeg_bin = ffmpeg_path;
  spec.video_uri = proxy->WrapUrl(StripUrlFragment(req.video_uri));
  if (!req.audio_uri.empty()) {
    spec.audio_uri = proxy->WrapUrl(StripUrlFragment(req.audio_uri));
  }
  if (!req.subtitle_uri.empty()) {
    spec.subtitle_uri = proxy->WrapUrl(StripUrlFragment(req.subtitle_uri));
  }
  if (req.kind == "HLS") spec.input_format = "hls";
  else if (req.kind == "DASH") spec.input_format = "dash";
  spec.dash_rep_id = req.dash_rep_id;
  spec.audio_only = req.audio_only;
  spec.proxied = true;

  jobs_[job->id] = job;
  std::string display_url = req.video_uri;
  double dur = req.duration_sec;
  job->worker = std::thread([this, job, display_url, dir, stem, dur, spec, proxy]() mutable {
    RunFfmpegJob(job, display_url, dir, stem, dur, std::move(spec), std::move(proxy));
  });
  return job->id;
}

void MediaDownloadManager::RunFfmpegJob(const std::shared_ptr<Job>& job,
                                        const std::string& display_url,
                                        const std::string& dir,
                                        const std::string& stem,
                                        double duration_sec,
                                        FfmpegJobSpec spec,
                                        std::shared_ptr<MediaLoopbackProxy> proxy) {
  const std::string primary_ext = spec.audio_only ? "m4a" : "mp4";
  std::string out_path = BuildUniqueMediaPath(dir, stem, primary_ext);
  g_autofree gchar* bname = g_path_get_basename(out_path.c_str());

  ChromeDownloadView dl;
  dl.id = job->id;
  dl.url = display_url;
  dl.full_path = out_path;
  dl.filename = bname ? bname : (stem + "." + primary_ext);
  dl.percent = 0;
  dl.updated_at_ms = g_get_real_time() / 1000;
  dl.in_progress = true;
  EmitUpdate(dl);

  std::string last_stderr;
  auto run_once = [&](const std::string& target_path, bool mkv_fallback) -> bool {
    last_stderr.clear();
    spec.out_path = target_path;
    spec.mkv_fallback = mkv_fallback;
    std::vector<std::string> args = spec.proxied
        ? BuildFfmpegJobArgs(spec)
        : BuildFfmpegRemuxArgs(spec.ffmpeg_bin, spec.video_uri, target_path,
                               spec.headers_arg, spec.user_agent, mkv_fallback);
    std::vector<const gchar*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);

    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                      G_SUBPROCESS_FLAGS_STDERR_PIPE));
    if (spec.proxied) {
      g_subprocess_launcher_unsetenv(launcher, "http_proxy");
      g_subprocess_launcher_unsetenv(launcher, "HTTP_PROXY");
      g_subprocess_launcher_unsetenv(launcher, "https_proxy");
      g_subprocess_launcher_unsetenv(launcher, "HTTPS_PROXY");
    }
    if (job->canceled.load(std::memory_order_acquire)) {
      return false;
    }
    g_autoptr(GError) err = nullptr;
    GSubprocess* proc = g_subprocess_launcher_spawnv(launcher, argv.data(), &err);
    if (!proc) {
      if (err && err->message) last_stderr = err->message;
      return false;
    }
    {
      std::lock_guard<std::mutex> plock(job->proc_mu);
      if (job->canceled.load(std::memory_order_acquire)) {
        g_subprocess_force_exit(proc);
        g_object_unref(proc);
        return false;
      }
      job->proc = proc;
    }

    std::string stderr_buf;
    std::thread stderr_thread;
    if (GInputStream* err_pipe = g_subprocess_get_stderr_pipe(proc)) {
      g_object_ref(err_pipe);
      GCancellable* cancel = job->cancellable;
      if (cancel) g_object_ref(cancel);
      stderr_thread = std::thread([err_pipe, cancel, &stderr_buf]() {
        char buf[1024];
        for (;;) {
          gssize r = g_input_stream_read(err_pipe, buf, sizeof(buf), cancel, nullptr);
          if (r <= 0) break;
          stderr_buf.append(buf, static_cast<size_t>(r));
          if (stderr_buf.size() > 8192) {
            stderr_buf.erase(0, stderr_buf.size() - 4096);
          }
        }
        if (cancel) g_object_unref(cancel);
        g_object_unref(err_pipe);
      });
    }

    if (GInputStream* pipe = g_subprocess_get_stdout_pipe(proc)) {
      g_autoptr(GDataInputStream) dis = g_data_input_stream_new(pipe);
      MediaProgressSample sample;
      gint64 start_us = g_get_monotonic_time();
      gint64 last_emit_us = start_us;
      while (!job->canceled.load(std::memory_order_acquire)) {
        gsize len = 0;
        g_autofree gchar* line = g_data_input_stream_read_line(dis, &len, job->cancellable, nullptr);
        if (!line) break;
        if (ParseFfmpegProgressLine(std::string(line, len), &sample)) {
          gint64 now_us = g_get_monotonic_time();
          if (sample.progress_end || (now_us - last_emit_us) >= 250000) {
            last_emit_us = now_us;
            int64_t bytes = sample.total_size > 0 ? sample.total_size : FileSizeBytes(target_path);
            double elapsed_s = std::max(0.1, static_cast<double>(now_us - start_us) / 1e6);
            dl.received_bytes = bytes;
            dl.current_speed = static_cast<int64_t>(static_cast<double>(bytes) / elapsed_s);
            if (duration_sec > 0.0 && sample.out_time_us > 0) {
              double pct = 100.0 * (static_cast<double>(sample.out_time_us) / (duration_sec * 1e6));
              dl.percent = std::clamp(static_cast<int>(pct + 0.5), 0, 99);
            } else {
              dl.percent = -1;
            }
            dl.updated_at_ms = g_get_real_time() / 1000;
            EmitUpdate(dl);
          }
        }
      }
    }

    gboolean ok = g_subprocess_wait_check(proc, job->cancellable, nullptr);
    if (stderr_thread.joinable()) stderr_thread.join();
    last_stderr = LastNonEmptyLine(stderr_buf);
    {
      std::lock_guard<std::mutex> plock(job->proc_mu);
      g_clear_object(&job->proc);
    }
    return ok != FALSE;
  };

  bool ok = run_once(out_path, false);
  if (!ok && !job->canceled.load(std::memory_order_acquire) && !spec.audio_only) {
    g_unlink(out_path.c_str());
    out_path = BuildUniqueMediaPath(dir, stem, "mkv");
    g_autofree gchar* mkv_name = g_path_get_basename(out_path.c_str());
    dl.full_path = out_path;
    dl.filename = mkv_name ? mkv_name : (stem + ".mkv");
    dl.received_bytes = 0;
    dl.percent = 0;
    dl.updated_at_ms = g_get_real_time() / 1000;
    EmitUpdate(dl);
    ok = run_once(out_path, true);
  }

  if (proxy) proxy->Stop();

  const int64_t final_bytes = FileSizeBytes(out_path);
  const bool keep_partial = (!ok && final_bytes > 65536 && dl.percent >= 5);
  if (ok && !job->canceled.load(std::memory_order_acquire) && final_bytes > 0) {
    dl.in_progress = false;
    dl.complete = true;
    dl.canceled = false;
    dl.percent = 100;
    dl.received_bytes = final_bytes;
    dl.total_bytes = final_bytes;
    dl.current_speed = 0;
    dl.error_message.clear();
  } else {
    if (!keep_partial) g_unlink(out_path.c_str());
    dl.in_progress = false;
    dl.complete = false;
    dl.canceled = true;
    dl.current_speed = 0;
    if (job->canceled.load(std::memory_order_acquire)) {
      dl.error_message = keep_partial ? "Canceled (partial file kept)" : "Canceled by user";
    } else if (!last_stderr.empty()) {
      dl.error_message = last_stderr;
    } else if (final_bytes == 0) {
      dl.error_message = "ffmpeg produced empty output (check stream encryption or network)";
    } else {
      dl.error_message = "ffmpeg exited with error";
    }
  }
  dl.updated_at_ms = g_get_real_time() / 1000;
  EmitUpdate(dl);
  job->finished.store(true, std::memory_order_release);
}

uint32_t MediaDownloadManager::StartProgressiveDownload(const ProgressiveDownloadRequest& req,
                                                        MediaFetchStreamFn fetcher) {
  if (req.uri.empty() || !fetcher) return 0;

  std::lock_guard<std::mutex> lock(mu_);
  ReapFinishedLocked();
  auto job = std::make_shared<Job>();
  job->id = AllocateIdLocked();

  std::string dir = ResolveDownloadDir(req.download_dir);
  std::string ext = MapMimeToExt(req.mime_type, req.uri);
  std::string stem = !req.suggested_filename.empty()
                         ? SanitizeMediaFilename(req.suggested_filename, "")
                         : SanitizeMediaFilename(req.suggested_title, "");
  if (stem.empty()) stem = SanitizeMediaFilename(req.uri, "video");
  std::string out_path = BuildUniqueMediaPath(dir, stem, ext);

  jobs_[job->id] = job;
  job->worker = std::thread([this, job, req, dir, out_path, fetcher = std::move(fetcher)]() mutable {
    RunProgressiveWorker(job, std::move(req), std::move(dir), std::move(out_path), std::move(fetcher));
  });
  return job->id;
}

void MediaDownloadManager::RunProgressiveWorker(const std::shared_ptr<Job>& job,
                                                ProgressiveDownloadRequest req,
                                                std::string dir G_GNUC_UNUSED,
                                                std::string out_path,
                                                MediaFetchStreamFn fetcher) {
  g_autofree gchar* bname = g_path_get_basename(out_path.c_str());
  ChromeDownloadView dl;
  dl.id = job->id;
  dl.url = req.uri;
  dl.full_path = out_path;
  dl.filename = bname ? bname : "video.mp4";
  dl.percent = 0;
  dl.total_bytes = req.expected_size;
  dl.updated_at_ms = g_get_real_time() / 1000;
  dl.in_progress = true;
  EmitUpdate(dl);

  FILE* fp = std::fopen(out_path.c_str(), "wb");
  if (!fp) {
    dl.in_progress = false;
    dl.canceled = true;
    dl.error_message = "Cannot create output file";
    dl.updated_at_ms = g_get_real_time() / 1000;
    EmitUpdate(dl);
    job->finished.store(true, std::memory_order_release);
    return;
  }

  int http_status = 0;
  int64_t received = 0;
  int64_t total = req.expected_size;
  bool fetch_ok = false;
  std::string fetch_err;
  bool write_err = false;
  const gint64 start_us = g_get_monotonic_time();
  gint64 last_emit_us = start_us;

  std::map<std::string, std::string> empty_hdrs;
  fetcher(
      req.uri, "GET", empty_hdrs, &job->canceled,
      [&](int status, const std::map<std::string, std::string>& hdrs) {
        http_status = status;
        for (const auto& kv : hdrs) {
          if (ToLowerAscii(kv.first) == "content-length") {
            int64_t cl = std::strtoll(kv.second.c_str(), nullptr, 10);
            if (cl > 0) total = cl;
          }
        }
      },
      [&](const char* data, size_t len) -> bool {
        if (job->canceled.load(std::memory_order_acquire) || http_status < 200 || http_status >= 300) {
          return false;
        }
        if (data && len > 0) {
          if (std::fwrite(data, 1, len, fp) != len) {
            write_err = true;
            return false;
          }
          received += static_cast<int64_t>(len);
          gint64 now_us = g_get_monotonic_time();
          if (now_us - last_emit_us >= 200000) {
            last_emit_us = now_us;
            double elapsed_s = std::max(0.1, static_cast<double>(now_us - start_us) / 1e6);
            dl.received_bytes = received;
            dl.total_bytes = total;
            dl.current_speed = static_cast<int64_t>(static_cast<double>(received) / elapsed_s);
            dl.percent = (total > 0) ? std::clamp(static_cast<int>((received * 100) / total), 0, 99) : -1;
            dl.updated_at_ms = g_get_real_time() / 1000;
            EmitUpdate(dl);
          }
        }
        return true;
      },
      [&](bool ok, const std::string& err) {
        fetch_ok = ok;
        fetch_err = err;
      });

  std::fclose(fp);

  const int64_t final_bytes = FileSizeBytes(out_path);
  const bool success = fetch_ok && !write_err && !job->canceled.load(std::memory_order_acquire) &&
                       http_status >= 200 && http_status < 300 && final_bytes > 0;
  if (success) {
    dl.in_progress = false;
    dl.complete = true;
    dl.canceled = false;
    dl.percent = 100;
    dl.received_bytes = final_bytes;
    dl.total_bytes = final_bytes;
    dl.current_speed = 0;
    dl.error_message.clear();
  } else {
    g_unlink(out_path.c_str());
    dl.in_progress = false;
    dl.complete = false;
    dl.canceled = true;
    dl.current_speed = 0;
    if (job->canceled.load(std::memory_order_acquire)) {
      dl.error_message = "Canceled by user";
    } else if (write_err) {
      dl.error_message = "Disk write failed";
    } else if (http_status >= 400) {
      dl.error_message = "HTTP error " + std::to_string(http_status);
    } else if (!fetch_err.empty()) {
      dl.error_message = fetch_err;
    } else {
      dl.error_message = "Download failed";
    }
  }
  dl.updated_at_ms = g_get_real_time() / 1000;
  EmitUpdate(dl);
  job->finished.store(true, std::memory_order_release);
}

uint32_t MediaDownloadManager::StartYtDlp(const std::string& page_url,
                                          const std::string& suggested_title,
                                          const std::string& download_dir,
                                          const std::string& user_agent,
                                          const std::string& referer,
                                          const std::string& cookies_file,
                                          const std::string& format_id,
                                          bool audio_only) {
  g_autofree gchar* ytdlp_path = g_find_program_in_path("yt-dlp");
  if (!ytdlp_path || !IsHttpOrHttpsUrl(page_url)) {
    RemoveTempFileSecurely(cookies_file);
    return 0;
  }

  std::lock_guard<std::mutex> lock(mu_);
  ReapFinishedLocked();
  auto job = std::make_shared<Job>();
  job->id = AllocateIdLocked();

  std::string dir = ResolveDownloadDir(download_dir);
  std::string stem = SanitizeMediaFilename(suggested_title, "");
  if (stem.empty()) stem = SanitizeMediaFilename(page_url, "video");

  jobs_[job->id] = job;
  job->worker = std::thread([this, job, page_url, dir, stem, user_agent,
                             referer, cookies_file, format_id, audio_only]() {
    RunYtDlpWorker(job, page_url, dir, stem, user_agent, referer, cookies_file, format_id, audio_only);
  });
  return job->id;
}

void MediaDownloadManager::RunYtDlpWorker(const std::shared_ptr<Job>& job,
                                          std::string page_url,
                                          std::string dir,
                                          std::string stem,
                                          std::string user_agent,
                                          std::string referer,
                                          std::string cookies_file,
                                          std::string format_id,
                                          bool audio_only) {
  g_autofree gchar* ytdlp_bin = g_find_program_in_path("yt-dlp");
  if (!ytdlp_bin) {
    RemoveTempFileSecurely(cookies_file);
    job->finished.store(true, std::memory_order_release);
    return;
  }

  g_autofree gchar* out_tmpl = g_build_filename(dir.c_str(), "%(title).100s-%(id)s.%(ext)s", nullptr);
  ChromeDownloadView dl;
  dl.id = job->id;
  dl.url = page_url;
  dl.filename = stem + " (yt-dlp)";
  dl.percent = 0;
  dl.updated_at_ms = g_get_real_time() / 1000;
  dl.in_progress = true;
  EmitUpdate(dl);

  std::vector<std::string> args = {
      ytdlp_bin,
      "--no-playlist",
      "--newline",
      "--progress",
      "--print",
      "after_move:KAJO_FINAL_PATH:%(filepath)s",
      "-o",
      out_tmpl ? out_tmpl : (dir + "/%(title)s.%(ext)s"),
  };
  if (!format_id.empty()) {
    args.emplace_back("-f");
    args.push_back(audio_only ? format_id : (format_id + "+bestaudio/best"));
  } else if (audio_only) {
    args.emplace_back("-f");
    args.emplace_back("bestaudio/best");
  }
  if (!user_agent.empty()) {
    args.emplace_back("--user-agent");
    args.push_back(StripCrLf(user_agent));
  }
  if (!referer.empty()) {
    args.emplace_back("--referer");
    args.push_back(StripCrLf(referer));
  }
  if (!cookies_file.empty()) {
    args.emplace_back("--cookies");
    args.push_back(cookies_file);
  }
  args.emplace_back("--");
  args.push_back(page_url);

  std::vector<const gchar*> argv;
  argv.reserve(args.size() + 1);
  for (const auto& a : args) argv.push_back(a.c_str());
  argv.push_back(nullptr);

  g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
      static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                    G_SUBPROCESS_FLAGS_STDERR_PIPE));
  g_autoptr(GError) err = nullptr;
  GSubprocess* proc = nullptr;
  if (!job->canceled.load(std::memory_order_acquire)) {
    proc = g_subprocess_launcher_spawnv(launcher, argv.data(), &err);
  }
  std::string final_path;
  std::string last_err;
  bool ok = false;
  if (proc) {
    bool spawned_canceled = false;
    {
      std::lock_guard<std::mutex> plock(job->proc_mu);
      if (job->canceled.load(std::memory_order_acquire)) {
        g_subprocess_force_exit(proc);
        g_object_unref(proc);
        proc = nullptr;
        spawned_canceled = true;
      } else {
        job->proc = proc;
      }
    }
    if (!spawned_canceled && proc) {
      std::string stderr_last_err;
      std::thread stderr_thread;
      if (GInputStream* err_pipe = g_subprocess_get_stderr_pipe(proc)) {
        g_object_ref(err_pipe);
        GCancellable* cancel = job->cancellable;
        if (cancel) g_object_ref(cancel);
        stderr_thread = std::thread([err_pipe, cancel, &stderr_last_err]() {
          char buf[1024];
          std::string cur_line;
          auto flush_line = [&]() {
            while (!cur_line.empty() && (cur_line.back() == '\r' || cur_line.back() == '\n')) {
              cur_line.pop_back();
            }
            if (cur_line.rfind("ERROR:", 0) == 0) {
              stderr_last_err = cur_line;
            }
            cur_line.clear();
          };
          for (;;) {
            gssize r = g_input_stream_read(err_pipe, buf, sizeof(buf), cancel, nullptr);
            if (r <= 0) break;
            for (gssize i = 0; i < r; ++i) {
              if (buf[i] == '\n') {
                flush_line();
              } else if (cur_line.size() < 4096) {
                cur_line.push_back(buf[i]);
              }
            }
          }
          if (!cur_line.empty()) flush_line();
          if (cancel) g_object_unref(cancel);
          g_object_unref(err_pipe);
        });
      }

      if (GInputStream* pipe = g_subprocess_get_stdout_pipe(proc)) {
        g_autoptr(GDataInputStream) dis = g_data_input_stream_new(pipe);
        gint64 last_emit_us = 0;
        while (!job->canceled.load(std::memory_order_acquire)) {
          gsize len = 0;
          g_autofree gchar* line_c =
              g_data_input_stream_read_line(dis, &len, job->cancellable, nullptr);
          if (!line_c) break;
          std::string line(line_c, len);
          while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
          static const char kFinalPrefix[] = "KAJO_FINAL_PATH:";
          if (line.rfind(kFinalPrefix, 0) == 0) {
            final_path = line.substr(sizeof(kFinalPrefix) - 1);
            continue;
          }
          int pct = dl.percent;
          int64_t spd = dl.current_speed;
          int64_t tot = dl.total_bytes;
          if (ParseYtDlpProgressLine(line, &pct, &spd, &tot)) {
            gint64 now_us = g_get_monotonic_time();
            if ((now_us - last_emit_us) >= 250000 || pct == 100) {
              last_emit_us = now_us;
              dl.percent = pct;
              dl.current_speed = spd;
              dl.total_bytes = tot;
              if (tot > 0) dl.received_bytes = (tot * pct) / 100;
              dl.updated_at_ms = g_get_real_time() / 1000;
              EmitUpdate(dl);
            }
          }
        }
      }
      ok = g_subprocess_wait_check(proc, job->cancellable, nullptr) != FALSE;
      if (stderr_thread.joinable()) stderr_thread.join();
      if (!stderr_last_err.empty()) last_err = std::move(stderr_last_err);
      {
        std::lock_guard<std::mutex> plock(job->proc_mu);
        g_clear_object(&job->proc);
      }
    }
  } else if (err && err->message) {
    last_err = err->message;
  }

  RemoveTempFileSecurely(cookies_file);

  std::string validated_final_path;
  const bool has_valid_final =
      !final_path.empty() &&
      ResolveConfinedRegularFile(dir, final_path, &validated_final_path);

  if (ok && !job->canceled.load(std::memory_order_acquire) && has_valid_final) {
    g_autofree gchar* bname = g_path_get_basename(validated_final_path.c_str());
    const int64_t fbytes = FileSizeBytes(validated_final_path);
    dl.full_path = validated_final_path;
    if (bname) dl.filename = bname;
    dl.in_progress = false;
    dl.complete = true;
    dl.canceled = false;
    dl.percent = 100;
    dl.received_bytes = fbytes;
    dl.total_bytes = fbytes;
    dl.current_speed = 0;
    dl.error_message.clear();
  } else {
    if (has_valid_final) g_unlink(validated_final_path.c_str());
    dl.in_progress = false;
    dl.complete = false;
    dl.canceled = true;
    dl.current_speed = 0;
    if (!last_err.empty()) {
      dl.error_message = last_err;
    } else if (job->canceled.load(std::memory_order_acquire)) {
      dl.error_message = "Canceled by user";
    } else if (ok && !final_path.empty() && !has_valid_final) {
      dl.error_message = "yt-dlp output path rejected";
    } else {
      dl.error_message = "yt-dlp failed";
    }
  }
  dl.updated_at_ms = g_get_real_time() / 1000;
  EmitUpdate(dl);
  job->finished.store(true, std::memory_order_release);
}

void MediaDownloadManager::ProbeYtDlpAsync(const std::string& page_url,
                                           const std::string& user_agent,
                                           const std::string& referer,
                                           const std::string& cookies_file,
                                           YtDlpProbeCb cb) {
  g_autofree gchar* ytdlp_path = g_find_program_in_path("yt-dlp");
  if (!ytdlp_path) {
    RemoveTempFileSecurely(cookies_file);
    if (cb) cb(false, "", {}, "yt-dlp not found in PATH");
    return;
  }
  if (!IsHttpOrHttpsUrl(page_url)) {
    RemoveTempFileSecurely(cookies_file);
    if (cb) cb(false, "", {}, "Unsupported URL scheme for yt-dlp");
    return;
  }

  std::lock_guard<std::mutex> lock(mu_);
  ReapFinishedLocked();
  auto job = std::make_shared<Job>();
  job->id = AllocateIdLocked();
  jobs_[job->id] = job;

  job->worker = std::thread([job, page_url, user_agent, referer, cookies_file, cb = std::move(cb)]() mutable {
    g_autofree gchar* ytdlp_bin = g_find_program_in_path("yt-dlp");
    if (!ytdlp_bin || job->canceled.load(std::memory_order_acquire)) {
      RemoveTempFileSecurely(cookies_file);
      if (cb) cb(false, "", {}, "yt-dlp probe canceled");
      job->finished.store(true, std::memory_order_release);
      return;
    }

    std::vector<std::string> args = {ytdlp_bin, "-J", "--no-playlist", "--no-warnings"};
    if (!user_agent.empty()) {
      args.emplace_back("--user-agent");
      args.push_back(StripCrLf(user_agent));
    }
    if (!referer.empty()) {
      args.emplace_back("--referer");
      args.push_back(StripCrLf(referer));
    }
    if (!cookies_file.empty()) {
      args.emplace_back("--cookies");
      args.push_back(cookies_file);
    }
    args.emplace_back("--");
    args.push_back(page_url);

    std::vector<const gchar*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(a.c_str());
    argv.push_back(nullptr);

    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                      G_SUBPROCESS_FLAGS_STDERR_PIPE));
    g_autoptr(GError) err = nullptr;
    GSubprocess* proc = nullptr;
    if (!job->canceled.load(std::memory_order_acquire)) {
      proc = g_subprocess_launcher_spawnv(launcher, argv.data(), &err);
    }
    std::string stdout_s;
    std::string stderr_s;
    bool ok = false;
    if (proc) {
      bool spawned_canceled = false;
      {
        std::lock_guard<std::mutex> plock(job->proc_mu);
        if (job->canceled.load(std::memory_order_acquire)) {
          g_subprocess_force_exit(proc);
          g_object_unref(proc);
          proc = nullptr;
          spawned_canceled = true;
        } else {
          job->proc = proc;
        }
      }
      if (!spawned_canceled && proc) {
        g_autofree gchar* out_c = nullptr;
        g_autofree gchar* err_c = nullptr;
        g_autoptr(GError) comm_err = nullptr;
        ok = g_subprocess_communicate_utf8(proc, nullptr, job->cancellable, &out_c, &err_c, &comm_err) != FALSE;
        ok = ok && g_subprocess_get_successful(proc);
        if (out_c) stdout_s = out_c;
        if (err_c) stderr_s = err_c;
        {
          std::lock_guard<std::mutex> plock(job->proc_mu);
          g_clear_object(&job->proc);
        }
      }
    } else if (err && err->message) {
      stderr_s = err->message;
    }

    RemoveTempFileSecurely(cookies_file);

    if (!job->canceled.load(std::memory_order_acquire)) {
      if (!ok || stdout_s.empty()) {
        std::string msg = LastNonEmptyLine(stderr_s);
        if (cb) cb(false, "", {}, msg.empty() ? "yt-dlp probe failed" : msg);
      } else {
        std::string title;
        auto formats = ParseYtDlpInfoJson(stdout_s, &title);
        const bool has_formats = !formats.empty();
        if (cb) cb(has_formats, std::move(title), std::move(formats),
                   has_formats ? "" : "No downloadable formats reported by yt-dlp");
      }
    }
    job->finished.store(true, std::memory_order_release);
  });
}

}  // namespace kajo_web
