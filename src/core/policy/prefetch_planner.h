#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace huxerui::videofeed::core {

enum class NetworkTier {
  Normal,
  Constrained,
  Poor,
};

struct PrefetchItemInfo {
  std::size_t index = 0;
  std::string item_id;
  bool is_video = true;
  bool allow_prewarm = true;
  bool prefetchable = false;
  std::string cache_key;
  std::vector<std::uint64_t> rendition_bitrates_bps;
};

struct PrefetchRequest {
  std::size_t item_index = 0;
  std::string item_id;
  std::string cache_key;
  std::size_t rendition_index = 0;
  std::uint64_t max_bytes = 0;
};

struct PrefetchDecision {
  bool cancel_current = false;
  std::optional<PrefetchRequest> start_next;
};

struct PrefetchPlannerConfig {
  std::size_t max_ahead = 2;
  std::uint64_t default_head_bytes = 768ull * 1024ull;
  std::int64_t failure_cooldown_ms = 15000;
};

class PrefetchPlanner final {
public:
  explicit PrefetchPlanner(PrefetchPlannerConfig config = {});

  void SetPrimaryFirstFrameLocked(bool locked) noexcept { primary_first_frame_locked_ = locked; }

  bool IsPrimaryFirstFrameLocked() const noexcept { return primary_first_frame_locked_; }

  NetworkTier CurrentNetworkTier() const noexcept { return network_tier_; }

  std::size_t SelectRenditionIndex(const std::vector<std::uint64_t>& bitrates_bps) const;

  void RecordPrepareSample(std::int64_t prepare_duration_ms);

  void RecordStallSample();

  void MarkPrefetchCompleted(const std::string& cache_key);

  void MarkPrefetchFailed(const std::string& cache_key, std::int64_t now_ms);

  bool IsKeyPrefetched(const std::string& cache_key) const;

  std::optional<std::string> ActiveCacheKey() const noexcept { return active_cache_key_; }

  void ClearActive() noexcept { active_cache_key_.reset(); }

  PrefetchDecision Plan(const std::vector<PrefetchItemInfo>& items, std::size_t anchor_index, int direction,
                        bool reverse_drag_preempt, double primary_progress_ratio,
                        std::optional<double> primary_remaining_seconds,
                        const std::unordered_set<std::string>& loaded_in_pool_ids, std::int64_t now_ms);

  void Reset();

private:
  void RecomputeNetworkTier();

  PrefetchPlannerConfig config_;
  bool primary_first_frame_locked_ = false;
  NetworkTier network_tier_ = NetworkTier::Normal;
  std::deque<std::int64_t> recent_prepare_ms_;
  int recent_stall_score_ = 0;
  std::optional<std::string> active_cache_key_;
  std::unordered_set<std::string> completed_keys_;
  std::deque<std::string> completed_order_;
  std::unordered_map<std::string, std::int64_t> failed_until_ms_;
};

} // namespace huxerui::videofeed::core
