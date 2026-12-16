#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace huxerui::videofeed::core {

enum class CommitMode {
  ActivateImmediately,
  DeferFastScrub,
};

struct WindowPlannerConfig {
  std::int64_t fast_scrub_interval_ms = 180;
  std::int64_t settle_debounce_ms = 85;
};

class WindowPlanner final {
public:
  explicit WindowPlanner(WindowPlannerConfig config = {});

  void SetPauseBit(std::uint32_t bit) noexcept { pause_mask_ |= bit; }

  void ClearPauseBit(std::uint32_t bit) noexcept { pause_mask_ &= ~bit; }

  bool HasPauseBit(std::uint32_t bit) const noexcept { return (pause_mask_ & bit) != 0u; }

  std::uint32_t PauseMask() const noexcept { return pause_mask_; }

  bool CanPlay() const noexcept { return pause_mask_ == 0u; }

  int Direction() const noexcept { return direction_; }

  bool IsFastScrubActive() const noexcept { return fast_scrub_active_; }

  bool HasPendingDebounce() const noexcept { return pending_settle_index_.has_value(); }

  std::int64_t SettleDebounceMs() const noexcept { return config_.settle_debounce_ms; }

  CommitMode OnPageChanged(std::size_t previous_index, std::size_t new_index, std::int64_t now_ms,
                           bool is_programmatic_jump, bool target_already_warm);

  void OnTouchDown();

  bool OnPageSettled(std::size_t index, std::int64_t now_ms);

  std::optional<std::size_t> OnDebounceExpired();

  void ResetFastScrub();

  void SetTrialLimit(std::optional<double> max_seconds);

  bool CheckTrialExceeded(double current_position_seconds);

  std::optional<double> TrialLimit() const noexcept { return trial_limit_seconds_; }

private:
  WindowPlannerConfig config_;
  std::uint32_t pause_mask_ = 0u;
  int direction_ = 1;
  std::optional<std::int64_t> last_swipe_ms_;
  bool fast_scrub_active_ = false;
  std::optional<std::size_t> pending_settle_index_;
  std::optional<double> trial_limit_seconds_;
  bool trial_triggered_ = false;
};

} // namespace huxerui::videofeed::core
