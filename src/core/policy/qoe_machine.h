#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace huxerui::videofeed::core {

enum class PolicyPrewarmHitKind {
  ColdMiss,
  DiskCacheHit,
  PrewarmInFlight,
  WarmFirstFrameHit,
  CrossRouteHandoff,
};

enum class PolicyExitReason {
  SwipedNext,
  SwipedPrevious,
  ProgrammaticJump,
  AutoAdvancedOnEnd,
  TransferredViaHandoff,
  BlockedByInterceptor,
  DatasetReplaced,
  ClosedOrUnmounted,
  FatalError,
};

struct PolicyTtff {
  std::uint64_t play_session_id = 0;
  std::size_t index = 0;
  std::string item_id;
  bool is_cold_start = false;
  PolicyPrewarmHitKind hit_kind = PolicyPrewarmHitKind::ColdMiss;
  std::int64_t user_perceived_ttff_ms = 0;
  std::int64_t player_prepare_duration_ms = 0;
};

struct PolicyStall {
  std::uint64_t play_session_id = 0;
  std::size_t index = 0;
  std::string item_id;
  std::uint32_t stall_sequence = 1;
  double media_position_seconds = 0.0;
  std::int64_t stall_duration_ms = 0;
};

struct PolicySummary {
  std::uint64_t play_session_id = 0;
  std::size_t index = 0;
  std::string item_id;
  PolicyExitReason exit_reason = PolicyExitReason::SwipedNext;
  std::int64_t page_dwell_ms = 0;
  std::int64_t watched_ms = 0;
  double max_position_seconds = 0.0;
  std::optional<double> media_duration_seconds;
  std::uint32_t completed_loops = 0;
  bool completed = false;
  bool abandoned_before_first_frame = false;
  std::uint32_t stall_count = 0;
  std::int64_t total_stall_ms = 0;
};

class QoeMachine final {
public:
  QoeMachine() = default;

  std::uint64_t BeginSession(std::size_t index, std::string item_id, std::int64_t now_ms,
                             PolicyPrewarmHitKind hit_kind, std::optional<std::int64_t> prepare_started_ms,
                             std::optional<double> duration_seconds);

  std::optional<PolicyTtff> MarkFirstFrame(std::int64_t now_ms);

  void SetPlayingActive(bool playing, std::int64_t now_ms);

  void SetSeeking(bool seeking, std::int64_t now_ms);

  std::optional<PolicyStall> SetBuffering(bool buffering, double media_position_seconds, std::int64_t now_ms);

  void UpdatePosition(double position_seconds, std::optional<double> duration_seconds, bool looping);

  void MarkNaturalEnded();

  std::optional<PolicySummary> FinishSession(PolicyExitReason reason, std::int64_t now_ms);

  bool HasActiveSession() const noexcept { return active_.has_value(); }

  std::uint64_t ActiveSessionId() const noexcept { return active_ ? active_->session_id : 0; }

private:
  struct Session {
    std::uint64_t session_id = 0;
    std::size_t index = 0;
    std::string item_id;
    bool is_cold_start = false;
    PolicyPrewarmHitKind hit_kind = PolicyPrewarmHitKind::ColdMiss;
    std::int64_t entered_ms = 0;
    std::optional<std::int64_t> prepare_started_ms;
    bool first_frame_reported = false;
    bool playing_active = false;
    std::int64_t play_segment_start_ms = 0;
    std::int64_t watched_ms = 0;
    bool is_seeking = false;
    bool is_stalling = false;
    std::int64_t stall_start_ms = 0;
    double stall_position_seconds = 0.0;
    std::uint32_t stall_count = 0;
    std::int64_t total_stall_ms = 0;
    double last_position_seconds = 0.0;
    double max_position_seconds = 0.0;
    std::optional<double> media_duration_seconds;
    std::uint32_t completed_loops = 0;
    bool completed = false;
  };

  std::uint64_t next_session_id_ = 0;
  bool cold_start_consumed_ = false;
  std::optional<Session> active_;
};

} // namespace huxerui::videofeed::core
