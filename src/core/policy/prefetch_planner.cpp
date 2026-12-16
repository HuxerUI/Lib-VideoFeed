#include "core/policy/prefetch_planner.h"

#include <algorithm>
#include <numeric>

namespace huxerui::videofeed::core {

PrefetchPlanner::PrefetchPlanner(PrefetchPlannerConfig config) : config_(config) {}

std::size_t PrefetchPlanner::SelectRenditionIndex(const std::vector<std::uint64_t>& bitrates_bps) const {
  if (bitrates_bps.size() <= 1) {
    return 0;
  }
  std::vector<std::size_t> indices(bitrates_bps.size());
  std::iota(indices.begin(), indices.end(), 0);
  // Sort ascending by bitrate (unknown 0 stays at front when mixed, keep stable order).
  std::stable_sort(indices.begin(), indices.end(),
                   [&](std::size_t a, std::size_t b) { return bitrates_bps[a] < bitrates_bps[b]; });
  if (network_tier_ == NetworkTier::Poor) {
    return indices.front();
  }
  if (network_tier_ == NetworkTier::Constrained) {
    return indices[indices.size() / 2];
  }
  return indices.back();
}

void PrefetchPlanner::RecordPrepareSample(std::int64_t prepare_duration_ms) {
  recent_prepare_ms_.push_back(std::max<std::int64_t>(0, prepare_duration_ms));
  while (recent_prepare_ms_.size() > 3) {
    recent_prepare_ms_.pop_front();
  }
  if (prepare_duration_ms < 600 && recent_stall_score_ > 0) {
    --recent_stall_score_;
  }
  RecomputeNetworkTier();
}

void PrefetchPlanner::RecordStallSample() {
  recent_stall_score_ = std::min(4, recent_stall_score_ + 1);
  RecomputeNetworkTier();
}

void PrefetchPlanner::RecomputeNetworkTier() {
  std::int64_t avg_ms = 0;
  if (!recent_prepare_ms_.empty()) {
    for (std::int64_t sample : recent_prepare_ms_) {
      avg_ms += sample;
    }
    avg_ms /= static_cast<std::int64_t>(recent_prepare_ms_.size());
  }
  if (avg_ms > 1800 || recent_stall_score_ >= 2) {
    network_tier_ = NetworkTier::Poor;
  } else if (avg_ms > 800 || recent_stall_score_ >= 1) {
    network_tier_ = NetworkTier::Constrained;
  } else {
    network_tier_ = NetworkTier::Normal;
  }
}

void PrefetchPlanner::MarkPrefetchCompleted(const std::string& cache_key) {
  if (active_cache_key_.has_value() && *active_cache_key_ == cache_key) {
    active_cache_key_.reset();
  }
  if (cache_key.empty()) {
    return;
  }
  if (completed_keys_.insert(cache_key).second) {
    completed_order_.push_back(cache_key);
    while (completed_order_.size() > 256) {
      completed_keys_.erase(completed_order_.front());
      completed_order_.pop_front();
    }
  }
  failed_until_ms_.erase(cache_key);
}

void PrefetchPlanner::MarkPrefetchFailed(const std::string& cache_key, std::int64_t now_ms) {
  if (active_cache_key_.has_value() && *active_cache_key_ == cache_key) {
    active_cache_key_.reset();
  }
  if (!cache_key.empty()) {
    failed_until_ms_[cache_key] = now_ms + config_.failure_cooldown_ms;
  }
}

bool PrefetchPlanner::IsKeyPrefetched(const std::string& cache_key) const {
  return !cache_key.empty() && completed_keys_.contains(cache_key);
}

PrefetchDecision PrefetchPlanner::Plan(const std::vector<PrefetchItemInfo>& items, std::size_t anchor_index,
                                       int direction, bool reverse_drag_preempt, double primary_progress_ratio,
                                       std::optional<double> primary_remaining_seconds,
                                       const std::unordered_set<std::string>& loaded_in_pool_ids,
                                       std::int64_t now_ms) {
  PrefetchDecision decision;
  if (items.empty() || anchor_index >= items.size() || config_.max_ahead == 0) {
    if (active_cache_key_.has_value()) {
      decision.cancel_current = true;
      active_cache_key_.reset();
    }
    return decision;
  }

  // Reserve 100% bandwidth for the primary item while it has not rendered its first frame or under Poor networks.
  if (primary_first_frame_locked_ || network_tier_ == NetworkTier::Poor) {
    if (active_cache_key_.has_value()) {
      decision.cancel_current = true;
      active_cache_key_.reset();
    }
    return decision;
  }

  const int dir = direction < 0 ? -1 : 1;
  const bool progress_boost =
      primary_progress_ratio >= 0.50 ||
      (primary_remaining_seconds.has_value() && *primary_remaining_seconds <= 5.0);

  std::size_t effective_ahead = config_.max_ahead;
  std::uint64_t head_bytes = config_.default_head_bytes;
  if (network_tier_ == NetworkTier::Constrained) {
    effective_ahead = std::min<std::size_t>(effective_ahead, 1);
    head_bytes = std::max<std::uint64_t>(256ull * 1024ull, head_bytes / 2);
  } else if (progress_boost) {
    effective_ahead = std::min<std::size_t>(effective_ahead + 1, 3);
  }

  std::vector<PrefetchRequest> candidates;
  auto consider_index = [&](std::ptrdiff_t raw_index, std::uint64_t budget) {
    if (raw_index < 0 || static_cast<std::size_t>(raw_index) >= items.size()) {
      return;
    }
    const auto& info = items[static_cast<std::size_t>(raw_index)];
    if (!info.is_video || !info.allow_prewarm || !info.prefetchable || info.cache_key.empty()) {
      return;
    }
    if (loaded_in_pool_ids.contains(info.item_id) || completed_keys_.contains(info.cache_key)) {
      return;
    }
    if (auto cooldown = failed_until_ms_.find(info.cache_key);
        cooldown != failed_until_ms_.end() && now_ms < cooldown->second) {
      return;
    }
    candidates.push_back({info.index, info.item_id, info.cache_key,
                          SelectRenditionIndex(info.rendition_bitrates_bps), budget});
  };

  // Reverse drag preemption boosts immediate reverse neighbor to top priority.
  if (reverse_drag_preempt) {
    consider_index(static_cast<std::ptrdiff_t>(anchor_index) - dir, head_bytes);
  }

  // Forward waterfall: N + dir, N + 2*dir, N + 3*dir...
  std::size_t found_videos = 0;
  for (std::size_t step = 1; step <= effective_ahead + 2 && found_videos < effective_ahead; ++step) {
    const std::ptrdiff_t target = static_cast<std::ptrdiff_t>(anchor_index) + dir * static_cast<std::ptrdiff_t>(step);
    if (target < 0 || static_cast<std::size_t>(target) >= items.size()) {
      break;
    }
    if (!items[static_cast<std::size_t>(target)].is_video) {
      continue;
    }
    ++found_videos;
    std::uint64_t budget = head_bytes;
    if (found_videos == 1 && progress_boost && network_tier_ == NetworkTier::Normal) {
      budget = (head_bytes * 3) / 2;
    } else if (found_videos >= 2) {
      budget = std::max<std::uint64_t>(256ull * 1024ull, (head_bytes * 2) / 3);
    }
    consider_index(target, budget);
  }

  // Keep active prefetch running if it is still within the desired candidate window (and not preempted by reverse drag).
  if (active_cache_key_.has_value()) {
    const bool still_desired = std::any_of(candidates.begin(), candidates.end(),
                                           [&](const PrefetchRequest& req) { return req.cache_key == *active_cache_key_; });
    const bool preempted =
        reverse_drag_preempt && !candidates.empty() && candidates.front().cache_key != *active_cache_key_;
    if (still_desired && !preempted) {
      return decision;
    }
    decision.cancel_current = true;
    active_cache_key_.reset();
  }

  if (!candidates.empty()) {
    active_cache_key_ = candidates.front().cache_key;
    decision.start_next = candidates.front();
  }
  return decision;
}

void PrefetchPlanner::Reset() {
  primary_first_frame_locked_ = false;
  active_cache_key_.reset();
  failed_until_ms_.clear();
}

} // namespace huxerui::videofeed::core
