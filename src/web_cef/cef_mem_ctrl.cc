#include "web_cef/cef_mem_ctrl.h"

#include <dirent.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace kajo_web {

namespace {

bool ReadSmallProcFile(const std::string& path, std::string* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) return false;
  out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return !out->empty();
}

bool ParseKbField(std::string_view line, std::string_view prefix, uint64_t* out_kb) {
  if (line.size() < prefix.size() || line.compare(0, prefix.size(), prefix) != 0) {
    return false;
  }
  size_t pos = prefix.size();
  while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
  uint64_t val = 0;
  auto res = std::from_chars(line.data() + pos, line.data() + line.size(), val);
  if (res.ec != std::errc{}) return false;
  *out_kb = val;
  return true;
}

bool ReadProcStatmRssKb(int pid, uint64_t* out_rss_kb) {
  std::string content;
  if (!ReadSmallProcFile("/proc/" + std::to_string(pid) + "/statm", &content)) {
    return false;
  }
  size_t sp = content.find(' ');
  if (sp == std::string::npos) return false;
  while (sp < content.size() && content[sp] == ' ') ++sp;
  uint64_t pages = 0;
  auto res = std::from_chars(content.data() + sp, content.data() + content.size(), pages);
  if (res.ec != std::errc{}) return false;
  const long page_sz = ::sysconf(_SC_PAGESIZE);
  const uint64_t kb_per_page = (page_sz > 0) ? static_cast<uint64_t>(page_sz) / 1024ULL : 4ULL;
  *out_rss_kb = pages * kb_per_page;
  return true;
}

bool IsDigitsOnly(const char* s) {
  if (!s || !*s) return false;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
    if (!std::isdigit(*p)) return false;
  }
  return true;
}

}  // namespace

bool ParseSmapsRollupKb(std::string_view content, uint64_t* out_pss_kb, uint64_t* out_rss_kb) {
  if (!out_pss_kb || !out_rss_kb) return false;
  uint64_t pss = 0;
  uint64_t rss = 0;
  bool got_pss = false;
  bool got_rss = false;
  size_t pos = 0;
  while (pos < content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? content.substr(pos)
                                : content.substr(pos, nl - pos);
    if (!got_pss && ParseKbField(line, "Pss:", &pss)) got_pss = true;
    else if (!got_rss && ParseKbField(line, "Rss:", &rss)) got_rss = true;
    if (got_pss && got_rss) break;
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }
  if (!got_pss && !got_rss) return false;
  *out_pss_kb = got_pss ? pss : rss;
  *out_rss_kb = got_rss ? rss : pss;
  return true;
}

bool ParseProcStatPpid(std::string_view stat_line, int* out_ppid) {
  if (!out_ppid) return false;
  /* Field 2 (comm) is enclosed in parentheses and may contain spaces or ')'.
   * Locate the last ')' so fields after comm start cleanly at state (field 3). */
  const size_t rparen = stat_line.rfind(')');
  if (rparen == std::string_view::npos || rparen + 2 >= stat_line.size()) {
    return false;
  }
  size_t pos = rparen + 1;
  while (pos < stat_line.size() && stat_line[pos] == ' ') ++pos;
  /* Skip field 3 (single-char process state). */
  while (pos < stat_line.size() && stat_line[pos] != ' ') ++pos;
  while (pos < stat_line.size() && stat_line[pos] == ' ') ++pos;
  if (pos >= stat_line.size()) return false;
  int ppid = 0;
  auto res = std::from_chars(stat_line.data() + pos, stat_line.data() + stat_line.size(), ppid);
  if (res.ec != std::errc{} || ppid < 0) return false;
  *out_ppid = ppid;
  return true;
}

ProcessTreeMemory MeasureProcessTreeMemory(int root_pid) {
  ProcessTreeMemory out;
  if (root_pid <= 0) root_pid = static_cast<int>(::getpid());
  if (root_pid <= 0) return out;

  std::unordered_map<int, std::vector<int>> children;
  DIR* dir = ::opendir("/proc");
  if (dir) {
    struct dirent* ent = nullptr;
    std::string stat_buf;
    while ((ent = ::readdir(dir)) != nullptr) {
      if (!IsDigitsOnly(ent->d_name)) continue;
      const int pid = std::atoi(ent->d_name);
      if (pid <= 0) continue;
      if (!ReadSmallProcFile("/proc/" + std::string(ent->d_name) + "/stat", &stat_buf)) {
        continue;
      }
      int ppid = 0;
      if (ParseProcStatPpid(stat_buf, &ppid) && ppid > 0) {
        children[ppid].push_back(pid);
      }
    }
    ::closedir(dir);
  }

  std::queue<int> q;
  std::unordered_set<int> visited;
  q.push(root_pid);
  visited.insert(root_pid);

  std::string rollup_buf;
  while (!q.empty()) {
    const int pid = q.front();
    q.pop();

    uint64_t pss_kb = 0;
    uint64_t rss_kb = 0;
    bool ok = false;
    if (ReadSmallProcFile("/proc/" + std::to_string(pid) + "/smaps_rollup", &rollup_buf)) {
      ok = ParseSmapsRollupKb(rollup_buf, &pss_kb, &rss_kb);
    }
    if (!ok && ReadProcStatmRssKb(pid, &rss_kb)) {
      pss_kb = rss_kb;
      ok = true;
    }
    if (ok) {
      ++out.process_count;
      out.pss_kb += pss_kb;
      out.rss_kb += rss_kb;
    }

    auto it = children.find(pid);
    if (it != children.end()) {
      for (int cpid : it->second) {
        if (visited.insert(cpid).second) q.push(cpid);
      }
    }
  }
  return out;
}

MemoryTuning ComputeMemoryTuning(int memory_limit_mb, int suspend_idle_min) {
  MemoryTuning t;
  t.memory_limit_mb = std::clamp(memory_limit_mb, 512, 16384);
  t.max_live_tabs = std::clamp(t.memory_limit_mb / 256, 4, 24);
  if (t.memory_limit_mb <= 1024) {
    t.renderer_process_limit = 4;
    t.v8_max_old_space_mb = 384;
    t.disk_cache_size_bytes = 128 * 1024 * 1024;
  } else if (t.memory_limit_mb <= 2048) {
    t.renderer_process_limit = 6;
    t.v8_max_old_space_mb = 512;
    t.disk_cache_size_bytes = 256 * 1024 * 1024;
  } else if (t.memory_limit_mb <= 4096) {
    t.renderer_process_limit = 10;
    t.v8_max_old_space_mb = 768;
    t.disk_cache_size_bytes = 384 * 1024 * 1024;
  } else {
    t.renderer_process_limit = 16;
    t.v8_max_old_space_mb = 1024;
    t.disk_cache_size_bytes = 512 * 1024 * 1024;
  }
  if (suspend_idle_min <= 0) {
    t.soft_freeze_idle_sec = 300;
  } else {
    t.soft_freeze_idle_sec = std::clamp((suspend_idle_min * 60) / 3, 60, 240);
  }
  return t;
}

MemoryActionPlan EvaluateMemoryPlan(const std::vector<LiveTabMemoryInfo>& live_tabs,
                                    int memory_limit_mb,
                                    double measured_pss_mb,
                                    int suspend_idle_min,
                                    int64_t now_us) {
  MemoryActionPlan plan;
  const MemoryTuning tuning = ComputeMemoryTuning(memory_limit_mb, suspend_idle_min);
  const double limit_d = static_cast<double>(tuning.memory_limit_mb);
  plan.soft_pressure = (measured_pss_mb >= limit_d * 0.75);
  plan.hard_pressure = (measured_pss_mb >= limit_d * 0.95);
  plan.critical_pressure = (measured_pss_mb >= limit_d * 1.10);

  /* Sort copy oldest-first by last_active_us for deterministic LRU eviction. */
  std::vector<LiveTabMemoryInfo> ordered = live_tabs;
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const LiveTabMemoryInfo& a, const LiveTabMemoryInfo& b) {
                     if (a.last_active_us != b.last_active_us) {
                       return a.last_active_us < b.last_active_us;
                     }
                     return a.tab_id < b.tab_id;
                   });

  constexpr int64_t kSecUs = 1000000LL;
  constexpr int64_t kMinUs = 60LL * kSecUs;
  const int64_t idle_suspend_us =
      (suspend_idle_min > 0) ? (static_cast<int64_t>(suspend_idle_min) * kMinUs) : 0;
  const int64_t soft_freeze_us = static_cast<int64_t>(tuning.soft_freeze_idle_sec) * kSecUs;

  std::unordered_set<uint64_t> scheduled_suspend;
  auto can_never_evict = [](const LiveTabMemoryInfo& t) {
    return t.is_active || t.is_audible || t.capture_active || t.download_active;
  };
  auto normally_suspendable = [&](const LiveTabMemoryInfo& t) {
    return !can_never_evict(t) && !t.is_pinned && !t.is_internal && !t.has_notifications;
  };

  /* 1. Normal idle-timeout suspension. */
  if (idle_suspend_us > 0) {
    for (const auto& t : ordered) {
      if (!normally_suspendable(t)) continue;
      if ((now_us - t.last_active_us) >= idle_suspend_us) {
        scheduled_suspend.insert(t.tab_id);
        plan.tabs_to_suspend.push_back(t.tab_id);
      }
    }
  }

  /* 2. Enforce live-tab LRU cap (with 60s grace so quick tab toggling stays hot). */
  int remaining_live =
      static_cast<int>(ordered.size()) - static_cast<int>(scheduled_suspend.size());
  if (remaining_live > tuning.max_live_tabs) {
    for (const auto& t : ordered) {
      if (remaining_live <= tuning.max_live_tabs) break;
      if (scheduled_suspend.count(t.tab_id) || !normally_suspendable(t)) continue;
      if ((now_us - t.last_active_us) < 60 * kSecUs) continue;
      scheduled_suspend.insert(t.tab_id);
      plan.tabs_to_suspend.push_back(t.tab_id);
      --remaining_live;
    }
  }

  /* 3. Hard / critical memory pressure LRU suspension. */
  if (plan.hard_pressure) {
    const size_t max_pressure_evictions = plan.critical_pressure ? 5 : 3;
    for (const auto& t : ordered) {
      if (plan.tabs_to_suspend.size() >= max_pressure_evictions) break;
      if (scheduled_suspend.count(t.tab_id) || !normally_suspendable(t)) continue;
      if ((now_us - t.last_active_us) < 30 * kSecUs) continue;
      scheduled_suspend.insert(t.tab_id);
      plan.tabs_to_suspend.push_back(t.tab_id);
      --remaining_live;
    }
    /* Under critical pressure (>=110% of budget), even notification-enabled
     * background tabs that have been idle >= 5 minutes yield their RAM. */
    if (plan.critical_pressure && plan.tabs_to_suspend.size() < max_pressure_evictions) {
      for (const auto& t : ordered) {
        if (plan.tabs_to_suspend.size() >= max_pressure_evictions) break;
        if (scheduled_suspend.count(t.tab_id) || can_never_evict(t) ||
            t.is_pinned || t.is_internal || !t.has_notifications) {
          continue;
        }
        if ((now_us - t.last_active_us) < 5 * kMinUs) continue;
        scheduled_suspend.insert(t.tab_id);
        plan.tabs_to_suspend.push_back(t.tab_id);
      }
    }
  }

  /* 4. Stage 1: Soft freeze (Page.setWebLifecycleState("frozen") + V8 purge)
   *    and purge-only for non-freezable background tabs under soft pressure. */
  for (const auto& t : ordered) {
    if (scheduled_suspend.count(t.tab_id) || can_never_evict(t) || t.is_internal) {
      continue;
    }
    const int64_t idle_us = now_us - t.last_active_us;
    if (!t.has_notifications && !t.is_frozen) {
      if (idle_us >= soft_freeze_us || (plan.soft_pressure && idle_us >= 30 * kSecUs)) {
        plan.tabs_to_freeze.push_back(t.tab_id);
        continue;
      }
    }
    if (plan.soft_pressure && !t.is_frozen && (now_us - t.last_purge_us) >= 2 * kMinUs) {
      plan.tabs_to_purge_only.push_back(t.tab_id);
    }
  }

  return plan;
}

}  // namespace kajo_web
