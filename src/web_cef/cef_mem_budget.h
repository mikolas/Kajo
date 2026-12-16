#ifndef KAJO_WEB_CEF_MEM_BUDGET_H
#define KAJO_WEB_CEF_MEM_BUDGET_H

#include <dirent.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <limits>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace kajo_web {

/* Default polling & eviction cooldown cadences for soft RSS budget monitoring.
 * Monitoring is only armed while at least one unsuspended eligible background
 * tab exists, so single-tab or all-suspended sessions emit zero wakeups. */
constexpr int64_t kRssPollIntervalMs = 30000;
constexpr int64_t kRssEvictCooldownMs = 3000;
constexpr int64_t kRssEvictMinIdleUs = 60LL * 1000000LL;
constexpr uint64_t kRssHysteresisPercent = 90;

/* Parses PPID (field 4) from a Linux /proc/<pid>/stat line.
 * Handles process comm names containing spaces or nested parentheses by
 * locating the final ')' character first. */
inline bool ParseProcStatPpid(std::string_view stat_line, pid_t* out_ppid) {
  if (!out_ppid) return false;
  const size_t rparen = stat_line.rfind(')');
  if (rparen == std::string_view::npos || rparen + 2 >= stat_line.size()) {
    return false;
  }
  /* After ") " comes: state (1 char), space, ppid (signed int). */
  size_t pos = rparen + 1;
  while (pos < stat_line.size() && stat_line[pos] == ' ') ++pos;
  if (pos >= stat_line.size()) return false;
  /* Skip state token. */
  while (pos < stat_line.size() && stat_line[pos] != ' ') ++pos;
  while (pos < stat_line.size() && stat_line[pos] == ' ') ++pos;
  if (pos >= stat_line.size()) return false;

  long long ppid_val = -1;
  const char* begin = stat_line.data() + pos;
  const char* end = stat_line.data() + stat_line.size();
  const auto [ptr, ec] = std::from_chars(begin, end, ppid_val);
  if (ec != std::errc() || ptr == begin || ppid_val < 0) return false;
  *out_ppid = static_cast<pid_t>(ppid_val);
  return true;
}

/* Parses resident set pages (2nd column) from a Linux /proc/<pid>/statm line. */
inline bool ParseProcStatmResidentPages(std::string_view statm_line, uint64_t* out_pages) {
  if (!out_pages) return false;
  size_t pos = 0;
  while (pos < statm_line.size() && (statm_line[pos] == ' ' || statm_line[pos] == '\t')) ++pos;
  /* Skip 1st column (VmSize pages). */
  size_t col1_start = pos;
  while (pos < statm_line.size() && statm_line[pos] != ' ' && statm_line[pos] != '\t' &&
         statm_line[pos] != '\n') {
    ++pos;
  }
  if (pos == col1_start) return false;
  while (pos < statm_line.size() && (statm_line[pos] == ' ' || statm_line[pos] == '\t')) ++pos;
  if (pos >= statm_line.size()) return false;

  uint64_t resident = 0;
  const char* begin = statm_line.data() + pos;
  const char* end = statm_line.data() + statm_line.size();
  const auto [ptr, ec] = std::from_chars(begin, end, resident);
  if (ec != std::errc() || ptr == begin) return false;
  *out_pages = resident;
  return true;
}

/* Parses Proportional Set Size ("Pss: <N> kB") from Linux /proc/<pid>/smaps_rollup.
 * Using PSS avoids multi-counting shared libraries (e.g. libcef.so) across every
 * Chromium renderer/utility/GPU subprocess. */
inline bool ParseProcSmapsRollupPssBytes(std::string_view text, uint64_t* out_bytes) {
  if (!out_bytes) return false;
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t eol = text.find('\n', pos);
    const size_t line_end = (eol == std::string_view::npos) ? text.size() : eol;
    const std::string_view line = text.substr(pos, line_end - pos);
    if (line.size() > 4 && line.compare(0, 4, "Pss:") == 0) {
      size_t p = 4;
      while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
      uint64_t kb = 0;
      const char* begin = line.data() + p;
      const char* end = line.data() + line.size();
      const auto [ptr, ec] = std::from_chars(begin, end, kb);
      if (ec == std::errc() && ptr != begin) {
        *out_bytes = kb * 1024ULL;
        return true;
      }
      return false;
    }
    if (eol == std::string_view::npos) break;
    pos = eol + 1;
  }
  return false;
}

/* Measures total RSS (in bytes) of root_pid and all its descendant processes
 * by reading /proc/<pid>/stat (for PPID tree) and /proc/<pid>/statm (resident
 * pages). Intended to run off TID_UI (on TID_FILE_USER_VISIBLE). */
inline uint64_t MeasureProcessTreeRssBytes(pid_t root_pid,
                                           const std::string& proc_root = "/proc",
                                           int64_t page_size_override = 0) {
  if (root_pid <= 0) return 0;

  int64_t page_size = page_size_override;
  if (page_size <= 0) {
    const long ps = sysconf(_SC_PAGESIZE);
    page_size = (ps > 0) ? static_cast<int64_t>(ps) : 4096;
  }

  std::unordered_map<pid_t, std::vector<pid_t>> children_by_ppid;
  DIR* dir = opendir(proc_root.c_str());
  if (!dir) return 0;

  while (struct dirent* ent = readdir(dir)) {
    const char* name = ent->d_name;
    if (!name || name[0] < '0' || name[0] > '9') continue;
    long long pid_val = 0;
    const std::string_view sv(name);
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), pid_val);
    if (ec != std::errc() || ptr != sv.data() + sv.size() || pid_val <= 0) continue;

    const pid_t pid = static_cast<pid_t>(pid_val);
    std::ifstream stat_f(proc_root + "/" + name + "/stat");
    if (!stat_f.is_open()) continue;
    std::string line;
    if (!std::getline(stat_f, line)) continue;

    pid_t ppid = 0;
    if (ParseProcStatPpid(line, &ppid) && ppid > 0 && ppid != pid) {
      children_by_ppid[ppid].push_back(pid);
    }
  }
  closedir(dir);

  std::queue<pid_t> q;
  std::unordered_set<pid_t> visited;
  q.push(root_pid);
  visited.insert(root_pid);

  uint64_t total_bytes = 0;
  while (!q.empty()) {
    const pid_t cur = q.front();
    q.pop();

    bool got_pss = false;
    {
      std::ifstream rollup_f(proc_root + "/" + std::to_string(cur) + "/smaps_rollup");
      if (rollup_f.is_open()) {
        std::string rollup_text((std::istreambuf_iterator<char>(rollup_f)),
                                std::istreambuf_iterator<char>());
        uint64_t pss_bytes = 0;
        if (ParseProcSmapsRollupPssBytes(rollup_text, &pss_bytes)) {
          total_bytes += pss_bytes;
          got_pss = true;
        }
      }
    }
    if (!got_pss) {
      std::ifstream statm_f(proc_root + "/" + std::to_string(cur) + "/statm");
      if (statm_f.is_open()) {
        std::string statm_line;
        uint64_t resident_pages = 0;
        if (std::getline(statm_f, statm_line) &&
            ParseProcStatmResidentPages(statm_line, &resident_pages)) {
          total_bytes += resident_pages * static_cast<uint64_t>(page_size);
        }
      }
    }

    auto it = children_by_ppid.find(cur);
    if (it != children_by_ppid.end()) {
      for (pid_t child : it->second) {
        if (visited.insert(child).second) {
          q.push(child);
        }
      }
    }
  }

  return total_bytes;
}

/* Computes exact millisecond delay until the earliest routinely eligible
 * background tab crosses suspend_idle_min. Returns std::nullopt if no timer
 * should be armed (suspend_idle_min <= 0 or no eligible tabs). */
inline std::optional<int64_t> ComputeNextIdleDelayMs(
    const std::vector<int64_t>& eligible_last_active_us,
    int suspend_idle_min,
    int64_t now_us) {
  if (suspend_idle_min <= 0 || eligible_last_active_us.empty()) {
    return std::nullopt;
  }
  const int64_t threshold_us = static_cast<int64_t>(suspend_idle_min) * 60LL * 1000000LL;
  int64_t min_remaining_us = std::numeric_limits<int64_t>::max();
  for (int64_t last_active_us : eligible_last_active_us) {
    const int64_t remaining_us = (last_active_us + threshold_us) - now_us;
    if (remaining_us < min_remaining_us) {
      min_remaining_us = remaining_us;
    }
  }
  if (min_remaining_us <= 0) {
    return int64_t{0};
  }
  return (min_remaining_us + 999LL) / 1000LL;
}

enum class RssBudgetDecision {
  kStop = 0,
  kPollNormal,
  kEvictAndCooldown,
};

/* Soft RSS budget hysteresis state machine:
 * - Enters pressure when RSS exceeds memory_limit_mb.
 * - Keeps evicting 1 LRU eligible background tab per cooldown until RSS drops
 *   below 90% of memory_limit_mb or no eligible background tab remains. */
class RssBudgetController {
public:
  RssBudgetDecision Evaluate(uint64_t rss_bytes,
                             int memory_limit_mb,
                             bool has_eligible_tab) {
    if (!has_eligible_tab || memory_limit_mb <= 0) {
      pressure_active_ = false;
      return RssBudgetDecision::kStop;
    }
    const uint64_t limit_bytes =
        static_cast<uint64_t>(memory_limit_mb) * 1024ULL * 1024ULL;
    const uint64_t low_water_bytes = (limit_bytes * kRssHysteresisPercent) / 100ULL;

    if (!pressure_active_) {
      if (rss_bytes > limit_bytes) {
        pressure_active_ = true;
        return RssBudgetDecision::kEvictAndCooldown;
      }
      return RssBudgetDecision::kPollNormal;
    }

    if (rss_bytes < low_water_bytes) {
      pressure_active_ = false;
      return RssBudgetDecision::kPollNormal;
    }
    return RssBudgetDecision::kEvictAndCooldown;
  }

  void Reset() { pressure_active_ = false; }
  bool IsPressureActive() const { return pressure_active_; }

private:
  bool pressure_active_ = false;
};

struct PressureTabCandidate {
  uint64_t id = 0;
  int64_t last_active_us = 0;
  bool pinned = false;
};

/* Two-tier LRU victim selector for soft RSS eviction:
 * Tier 1: oldest eligible unpinned tab.
 * Tier 2: oldest eligible pinned tab, only when no unpinned candidate exists. */
inline std::optional<uint64_t> SelectPressureVictim(
    const std::vector<PressureTabCandidate>& candidates,
    int64_t now_us = 0,
    int64_t min_idle_us = 0) {
  auto pick_oldest = [&](bool want_pinned) -> std::optional<uint64_t> {
    bool found = false;
    uint64_t best_id = 0;
    int64_t best_us = std::numeric_limits<int64_t>::max();
    for (const auto& c : candidates) {
      if (c.pinned != want_pinned) continue;
      if (min_idle_us > 0 && (now_us - c.last_active_us) < min_idle_us) continue;
      if (!found || c.last_active_us < best_us) {
        found = true;
        best_id = c.id;
        best_us = c.last_active_us;
      }
    }
    if (!found) return std::nullopt;
    return best_id;
  };

  if (auto unpinned = pick_oldest(false)) {
    return unpinned;
  }
  return pick_oldest(true);
}

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_MEM_BUDGET_H
