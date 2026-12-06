#ifndef KAJO_WEB_CEF_MEM_CTRL_H
#define KAJO_WEB_CEF_MEM_CTRL_H

#include <cstdint>
#include <string_view>
#include <vector>

namespace kajo_web {

struct ProcessTreeMemory {
  int process_count = 0;
  uint64_t pss_kb = 0;
  uint64_t rss_kb = 0;

  double PssMb() const { return static_cast<double>(pss_kb) / 1024.0; }
  double RssMb() const { return static_cast<double>(rss_kb) / 1024.0; }
};

struct MemoryTuning {
  int memory_limit_mb = 2048;
  int max_live_tabs = 8;
  int renderer_process_limit = 6;
  int v8_max_old_space_mb = 512;
  int disk_cache_size_bytes = 256 * 1024 * 1024;
  int soft_freeze_idle_sec = 240;
};

struct LiveTabMemoryInfo {
  uint64_t tab_id = 0;
  int64_t last_active_us = 0;
  int64_t last_purge_us = 0;
  bool is_active = false;
  bool is_pinned = false;
  bool is_audible = false;
  bool is_internal = false;
  bool capture_active = false;
  bool download_active = false;
  bool has_notifications = false;
  bool is_frozen = false;
};

struct MemoryActionPlan {
  std::vector<uint64_t> tabs_to_suspend;
  std::vector<uint64_t> tabs_to_freeze;
  std::vector<uint64_t> tabs_to_purge_only;
  bool soft_pressure = false;
  bool hard_pressure = false;
  bool critical_pressure = false;
};

/* Pure parsers exposed for deterministic unit tests. */
bool ParseSmapsRollupKb(std::string_view content, uint64_t* out_pss_kb, uint64_t* out_rss_kb);
bool ParseProcStatPpid(std::string_view stat_line, int* out_ppid);

/* Measures cumulative PSS/RSS of root_pid (or getpid() if <= 0) and all
 * descendant processes via /proc. Safe to invoke on a background thread. */
ProcessTreeMemory MeasureProcessTreeMemory(int root_pid = 0);

/* Derives Chromium process/cache limits and tab-cap thresholds from the user's
 * memory_limit_mb and suspend_idle_min settings. */
MemoryTuning ComputeMemoryTuning(int memory_limit_mb, int suspend_idle_min);

/* Evaluates which background tabs should be hard-suspended, softly frozen, or
 * JS-heap-purged on this sweep tick. */
MemoryActionPlan EvaluateMemoryPlan(const std::vector<LiveTabMemoryInfo>& live_tabs,
                                    int memory_limit_mb,
                                    double measured_pss_mb,
                                    int suspend_idle_min,
                                    int64_t now_us);

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_MEM_CTRL_H
