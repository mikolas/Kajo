#ifndef KAJO_CEF_ADBLOCK_H
#define KAJO_CEF_ADBLOCK_H

#include <atomic>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace kajo_web {

enum ResourceTypeMask : uint32_t {
  RT_OTHER = 1u << 0,
  RT_SCRIPT = 1u << 1,
  RT_IMAGE = 1u << 2,
  RT_STYLESHEET = 1u << 3,
  RT_XHR = 1u << 4,
  RT_SUBDOCUMENT = 1u << 5,
  RT_FONT = 1u << 6,
  RT_MEDIA = 1u << 7,
  RT_MAIN_FRAME = 1u << 8,
  RT_PING = 1u << 9,
  RT_WEBSOCKET = 1u << 10,
  RT_OBJECT = 1u << 11,
  RT_ANY = 0xFFFFFFFFu,
};

struct FilterListSpec {
  const char *slug;
  const char *title;
  const char *url;
};

const std::vector<FilterListSpec> &GetDefaultFilterListSpecs();

struct StrSpan {
  uint32_t off = 0;
  uint32_t len = 0;
  bool empty() const { return len == 0; }
};

struct CompactNetRule {
  StrSpan pattern;       // lowercase match substring (empty for domain-only rules)
  StrSpan domain_anchor; // lowercase domain if anchored with ||
  uint32_t inc_off = 0;  // slice into FilterSnapshot::domain_pool
  uint32_t exc_off = 0;  // slice into FilterSnapshot::domain_pool
  uint16_t inc_len = 0;
  uint16_t exc_len = 0;
  uint32_t type_mask = RT_ANY;
  int8_t third_party_req = 0; // 0=any, 1=third-party only, -1=first-party only
  bool is_exception = false;
};

struct CompactCosmeticRule {
  StrSpan selector;
  uint32_t exc_off = 0; // slice into FilterSnapshot::domain_pool
  uint16_t exc_len = 0;
};

struct KeyedIdx {
  StrSpan key;
  uint32_t idx = 0;
};

struct KeyedGram4Idx {
  uint32_t gram = 0;
  uint32_t idx = 0;
};

struct FilterSnapshot {
  std::string arena;
  std::vector<StrSpan> domain_pool;

  std::vector<StrSpan> block_domains;
  std::vector<StrSpan> exc_domains;
  std::vector<StrSpan> doc_exc_domains;
  std::vector<StrSpan> elemhide_exc_domains;
  std::vector<StrSpan> generichide_exc_domains;
  std::unordered_set<std::string> badfilter_keys; /* transient; cleared in Finalize() */

  std::vector<CompactNetRule> domain_rule_storage;
  std::vector<KeyedIdx> domain_rule_index;

  std::vector<CompactNetRule> exc_domain_rule_storage;
  std::vector<KeyedIdx> exc_domain_rule_index;

  std::vector<CompactNetRule> generic_rules;
  std::vector<KeyedIdx> generic_token_index;
  std::vector<uint64_t> generic_token_bits;
  std::vector<KeyedGram4Idx> generic_gram4_index;
  std::vector<uint64_t> generic_gram4_bits;
  std::vector<uint32_t> generic_fallback;

  std::vector<CompactNetRule> exc_rules;
  std::vector<KeyedIdx> exc_token_index;
  std::vector<KeyedGram4Idx> exc_gram4_index;
  std::vector<uint64_t> exc_gram4_bits;
  std::vector<uint32_t> exc_fallback;

  std::vector<CompactCosmeticRule> global_cosmetic;
  std::vector<CompactCosmeticRule> domain_cosmetic_storage;
  std::vector<KeyedIdx> domain_cosmetic_index;

  std::vector<CompactCosmeticRule> global_cosmetic_exc;
  std::vector<CompactCosmeticRule> domain_cosmetic_exc_storage;
  std::vector<KeyedIdx> domain_cosmetic_exc_index;

  std::unordered_map<std::string, size_t> list_rule_counts;
  size_t baseline_rules = 0;
  size_t total_rules = 0;
  size_t loaded_lists = 0;

  StrSpan Intern(std::string_view sv) {
    if (sv.empty())
      return {};
    const uint32_t off = static_cast<uint32_t>(arena.size());
    arena.append(sv.data(), sv.size());
    return {off, static_cast<uint32_t>(sv.size())};
  }

  std::string_view View(StrSpan s) const {
    if (s.len == 0)
      return {};
    return std::string_view(arena.data() + s.off, s.len);
  }

  void Finalize();
  size_t MemoryFootprintBytes() const;
};

class CefAdblockEngine {
public:
  CefAdblockEngine();

  void SetEnabled(bool enabled);
  bool IsEnabled() const;

  void SetDirectories(const std::string &cache_dir, const std::string &data_dir);
  void ReloadFromDisk(const std::string &custom_rules_path = "");
  bool WriteListFileOnly(const std::string &slug, const std::string &content);
  bool SaveListAndReload(const std::string &slug, const std::string &content,
                         const std::string &custom_rules_path = "");
  bool HasMissingOrStaleLists(int max_age_hours = 24) const;
  void LoadAdditionalRulesText(const std::string &text);

  // Thread-safe IO-thread lookup. Never blocks main/top-level navigations.
  bool ShouldBlock(const std::string &url, const std::string &first_party_url,
                   uint32_t resource_type_mask) const;

  // Returns ready-to-inject CSS rule string for host (empty if disabled or paused).
  std::string GetCosmeticCssForHost(const std::string &host) const;

  // Per-host allowlist persisted in <data_dir>/adblock-allowlist.txt.
  bool IsHostPaused(const std::string &host) const;
  bool ToggleHostPaused(const std::string &host);
  size_t GetPausedHostCount() const;
  std::vector<std::string> GetPausedHosts() const;

  // Telemetry counters (real blocks only).
  size_t GetRuleCount() const;
  size_t GetBaselineRuleCount() const;
  size_t GetRuleCountForList(const std::string &slug) const;
  size_t GetLoadedListCount() const;
  size_t GetSnapshotMemoryBytes() const;
  void RecordBlockedForTab(int browser_id);
  void ResetTabBlockedCount(int browser_id);
  void RemoveTabBlockedCount(int browser_id);
  uint64_t GetBlockedCountForTab(int browser_id) const;
  uint64_t GetTotalBlockedCount() const;

  // Exposed for unit tests and direct parsing.
  static size_t ParseFilterStreamInto(std::istream &in, FilterSnapshot &snap);
  static size_t ParseFilterTextInto(const std::string &text, FilterSnapshot &snap);
  static std::string ExtractHost(const std::string &url);

private:
  void LoadAllowlist();
  void SaveAllowlistLocked() const;
  std::shared_ptr<const FilterSnapshot> GetSnapshot() const;

  mutable std::mutex cfg_mu_;
  std::atomic<bool> enabled_{true};
  std::atomic<bool> has_paused_hosts_{false};
  std::string cache_dir_;
  std::string data_dir_;
  std::vector<std::string> paused_hosts_;

  mutable std::mutex snap_mu_;
  std::shared_ptr<const FilterSnapshot> snapshot_;

  mutable std::mutex count_mu_;
  std::unordered_map<int, uint64_t> blocked_per_tab_;
  uint64_t total_blocked_ = 0;
};

} // namespace kajo_web

#endif // KAJO_CEF_ADBLOCK_H
