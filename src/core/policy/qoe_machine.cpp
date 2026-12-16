#include "core/policy/qoe_machine.h"

#include <algorithm>
#include <cmath>

namespace huxerui::videofeed::core {

std::uint64_t QoeMachine::BeginSession(std::size_t index, std::string item_id, std::int64_t now_ms,
                                       PolicyPrewarmHitKind hit_kind, std::optional<std::int64_t> prepare_started_ms,
                                       std::optional<double> duration_seconds) {
  Session session;
  session.session_id = ++next_session_id_;
  session.index = index;
  session.item_id = std::move(item_id);
  session.is_cold_start = !cold_start_consumed_;
  cold_start_consumed_ = true;
  session.hit_kind = hit_kind;
  session.entered_ms = now_ms;
  session.prepare_started_ms = prepare_started_ms;
  session.media_duration_seconds = duration_seconds;
  active_ = std::move(session);
  return active_->session_id;
}

std::optional<PolicyTtff> QoeMachine::MarkFirstFrame(std::int64_t now_ms) {
  if (!active_ || active_->first_frame_reported) {
    return std::nullopt;
  }
  active_->first_frame_reported = true;

  PolicyTtff report;
  report.play_session_id = active_->session_id;
  report.index = active_->index;
  report.item_id = active_->item_id;
  report.is_cold_start = active_->is_cold_start;
  report.hit_kind = active_->hit_kind;

  if (active_->hit_kind == PolicyPrewarmHitKind::WarmFirstFrameHit ||
      active_->hit_kind == PolicyPrewarmHitKind::CrossRouteHandoff) {
    report.user_perceived_ttff_ms = 0;
  } else {
    report.user_perceived_ttff_ms = std::max<std::int64_t>(0, now_ms - active_->entered_ms);
  }

  if (active_->prepare_started_ms.has_value()) {
    report.player_prepare_duration_ms = std::max<std::int64_t>(0, now_ms - *active_->prepare_started_ms);
  } else {
    report.player_prepare_duration_ms = report.user_perceived_ttff_ms;
  }
  return report;
}

void QoeMachine::SetPlayingActive(bool playing, std::int64_t now_ms) {
  if (!active_ || active_->playing_active == playing) {
    return;
  }
  if (playing) {
    active_->playing_active = true;
    active_->play_segment_start_ms = now_ms;
  } else {
    active_->watched_ms += std::max<std::int64_t>(0, now_ms - active_->play_segment_start_ms);
    active_->playing_active = false;
  }
}

void QoeMachine::SetSeeking(bool seeking, std::int64_t now_ms) {
  if (!active_) {
    return;
  }
  active_->is_seeking = seeking;
  if (seeking && active_->is_stalling) {
    active_->is_stalling = false;
    active_->stall_start_ms = now_ms;
  }
}

std::optional<PolicyStall> QoeMachine::SetBuffering(bool buffering, double media_position_seconds,
                                                    std::int64_t now_ms) {
  if (!active_) {
    return std::nullopt;
  }
  if (!active_->first_frame_reported || active_->is_seeking) {
    if (!buffering) {
      active_->is_stalling = false;
    }
    return std::nullopt;
  }
  if (buffering) {
    if (!active_->is_stalling) {
      active_->is_stalling = true;
      active_->stall_start_ms = now_ms;
      active_->stall_position_seconds = std::max(0.0, media_position_seconds);
    }
    return std::nullopt;
  }
  if (!active_->is_stalling) {
    return std::nullopt;
  }
  active_->is_stalling = false;
  const std::int64_t duration_ms = std::max<std::int64_t>(0, now_ms - active_->stall_start_ms);
  ++active_->stall_count;
  active_->total_stall_ms += duration_ms;

  PolicyStall stall;
  stall.play_session_id = active_->session_id;
  stall.index = active_->index;
  stall.item_id = active_->item_id;
  stall.stall_sequence = active_->stall_count;
  stall.media_position_seconds = active_->stall_position_seconds;
  stall.stall_duration_ms = duration_ms;
  return stall;
}

void QoeMachine::UpdatePosition(double position_seconds, std::optional<double> duration_seconds, bool looping) {
  if (!active_ || !std::isfinite(position_seconds) || position_seconds < 0.0) {
    return;
  }
  if (duration_seconds.has_value() && std::isfinite(*duration_seconds) && *duration_seconds > 0.0) {
    active_->media_duration_seconds = duration_seconds;
  }
  if (looping && active_->media_duration_seconds.has_value() && *active_->media_duration_seconds > 1.0) {
    const double duration = *active_->media_duration_seconds;
    if (active_->last_position_seconds >= duration * 0.90 && position_seconds <= duration * 0.15) {
      ++active_->completed_loops;
      active_->completed = true;
    }
  }
  active_->last_position_seconds = position_seconds;
  active_->max_position_seconds = std::max(active_->max_position_seconds, position_seconds);
  if (active_->media_duration_seconds.has_value() && *active_->media_duration_seconds > 0.0) {
    if (active_->max_position_seconds >= (*active_->media_duration_seconds) * 0.98) {
      active_->completed = true;
    }
  }
}

void QoeMachine::MarkNaturalEnded() {
  if (!active_) {
    return;
  }
  ++active_->completed_loops;
  active_->completed = true;
  if (active_->media_duration_seconds.has_value()) {
    active_->max_position_seconds = std::max(active_->max_position_seconds, *active_->media_duration_seconds);
  }
}

std::optional<PolicySummary> QoeMachine::FinishSession(PolicyExitReason reason, std::int64_t now_ms) {
  if (!active_) {
    return std::nullopt;
  }
  if (active_->playing_active) {
    active_->watched_ms += std::max<std::int64_t>(0, now_ms - active_->play_segment_start_ms);
    active_->playing_active = false;
  }
  if (active_->is_stalling) {
    ++active_->stall_count;
    active_->total_stall_ms += std::max<std::int64_t>(0, now_ms - active_->stall_start_ms);
    active_->is_stalling = false;
  }

  PolicySummary summary;
  summary.play_session_id = active_->session_id;
  summary.index = active_->index;
  summary.item_id = active_->item_id;
  summary.exit_reason = reason;
  summary.page_dwell_ms = std::max<std::int64_t>(0, now_ms - active_->entered_ms);
  summary.watched_ms = active_->watched_ms;
  summary.max_position_seconds = active_->max_position_seconds;
  summary.media_duration_seconds = active_->media_duration_seconds;
  summary.completed_loops = active_->completed_loops;
  summary.completed = active_->completed;
  summary.abandoned_before_first_frame = !active_->first_frame_reported;
  summary.stall_count = active_->stall_count;
  summary.total_stall_ms = active_->total_stall_ms;

  active_.reset();
  return summary;
}

} // namespace huxerui::videofeed::core
