#include "core/policy/window_planner.h"

namespace huxerui::videofeed::core {

WindowPlanner::WindowPlanner(WindowPlannerConfig config) : config_(config) {}

CommitMode WindowPlanner::OnPageChanged(std::size_t previous_index, std::size_t new_index, std::int64_t now_ms,
                                        bool is_programmatic_jump, bool target_already_warm) {
  if (new_index > previous_index) {
    direction_ = 1;
  } else if (new_index < previous_index) {
    direction_ = -1;
  }
  trial_limit_seconds_.reset();
  trial_triggered_ = false;

  if (is_programmatic_jump) {
    fast_scrub_active_ = false;
    pending_settle_index_.reset();
    last_swipe_ms_ = now_ms;
    return CommitMode::ActivateImmediately;
  }

  const bool rapid_cadence =
      last_swipe_ms_.has_value() && (now_ms - *last_swipe_ms_) < config_.fast_scrub_interval_ms;
  last_swipe_ms_ = now_ms;

  if (rapid_cadence && !target_already_warm) {
    fast_scrub_active_ = true;
    pending_settle_index_ = new_index;
    return CommitMode::DeferFastScrub;
  }

  if (!rapid_cadence) {
    fast_scrub_active_ = false;
    pending_settle_index_.reset();
  }
  return CommitMode::ActivateImmediately;
}

void WindowPlanner::OnTouchDown() {
  if (fast_scrub_active_) {
    pending_settle_index_.reset();
  }
}

bool WindowPlanner::OnPageSettled(std::size_t index, std::int64_t) {
  if (!fast_scrub_active_) {
    return false;
  }
  pending_settle_index_ = index;
  return true;
}

std::optional<std::size_t> WindowPlanner::OnDebounceExpired() {
  if (!pending_settle_index_.has_value()) {
    fast_scrub_active_ = false;
    return std::nullopt;
  }
  const std::size_t committed = *pending_settle_index_;
  pending_settle_index_.reset();
  fast_scrub_active_ = false;
  return committed;
}

void WindowPlanner::ResetFastScrub() {
  fast_scrub_active_ = false;
  pending_settle_index_.reset();
}

void WindowPlanner::SetTrialLimit(std::optional<double> max_seconds) {
  trial_limit_seconds_ = max_seconds;
  trial_triggered_ = false;
}

bool WindowPlanner::CheckTrialExceeded(double current_position_seconds) {
  if (!trial_limit_seconds_.has_value() || trial_triggered_) {
    return false;
  }
  if (current_position_seconds >= *trial_limit_seconds_) {
    trial_triggered_ = true;
    return true;
  }
  return false;
}

} // namespace huxerui::videofeed::core
