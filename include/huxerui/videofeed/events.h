#pragma once

/// @file
/// @brief Typed UI interaction events and QoE telemetry payloads emitted by HuxerUI::VideoFeed.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include <huxerui/event.h>
#include <huxerui/geometry.h>
#include <huxerui/media_player.h>
#include <huxerui/videofeed/item.h>

namespace huxerui::videofeed {

/// @brief Describes a transition of the active feed page index.
struct PageChangedEvent {
  /// Zero-based index before the transition.
  std::size_t previous_index = 0;
  /// Zero-based index after the transition.
  std::size_t current_index = 0;
  /// Stable identifier of the newly active feed item.
  std::string current_item_id;
  /// True when triggered by JumpTo(), JumpToItem(), NextPage(), or PreviousPage(); false for direct user swiping.
  bool is_programmatic_jump = false;

  bool operator==(const PageChangedEvent&) const = default;
};

/// @brief Describes a recognized double-tap or rapid follow-up combo tap on a video page.
struct DoubleTapLikeEvent {
  /// Zero-based index of the tapped video page.
  std::size_t index = 0;
  /// Stable identifier of the tapped video item.
  std::string item_id;
  /// Tap position in the video stage's local logical coordinates (ideal for spawning floating heart animations).
  Point local_position;
  /// Tap position in host-window logical coordinates.
  Point window_position;
  /// Consecutive combo count (1 on double-tap, incrementing on rapid follow-up taps within like_combo_interval).
  std::uint32_t combo_count = 1;

  bool operator==(const DoubleTapLikeEvent&) const = default;
};

/// @brief Reports activation or deactivation of temporary long-press playback speed boost.
struct SpeedBoostEvent {
  /// Zero-based index of the affected video page.
  std::size_t index = 0;
  /// Stable identifier of the affected video item.
  std::string item_id;
  /// True when temporary speed boost started; false when released or canceled.
  bool active = false;
  /// Effective playback rate currently applied to the underlying player.
  double effective_rate = 1.0;

  bool operator==(const SpeedBoostEvent&) const = default;
};

/// @brief Requests the application to fetch and append additional feed items near the end of the list.
struct LoadMoreRequestedEvent {
  /// Active zero-based page index that crossed the prefetch tail threshold.
  std::size_t current_index = 0;
  /// Total number of items currently loaded in the controller.
  std::size_t total_count = 0;

  bool operator==(const LoadMoreRequestedEvent&) const = default;
};

/// @brief Classifies how the active video's first frame was warmed prior to becoming visible.
enum class PrewarmHitKind {
  /// Neither disk cache prefetch nor pool prewarming was available when the page became active.
  ColdMiss,
  /// Leading bytes or HLS segments were prefetched into MediaCache before on-demand preparation.
  DiskCacheHit,
  /// A neighbor pool slot had already started Prepare() in the background before the user swiped in.
  PrewarmInFlight,
  /// A neighbor pool slot had already rendered its first frame offscreen, yielding near-zero perceived TTFF.
  WarmFirstFrameHit,
  /// The active MediaPlayer was adopted seamlessly from another route via PlaybackLease with zero reload.
  CrossRouteHandoff,
};

/// @brief QoE telemetry emitted once per playback session when the first video frame becomes visible.
struct TtffReport {
  /// Monotonically increasing identifier unique to this playback session.
  std::uint64_t play_session_id = 0;
  /// Zero-based index of the playing item.
  std::size_t index = 0;
  /// Stable identifier of the playing item.
  std::string item_id;
  /// True for the first video session played after controller creation.
  bool is_cold_start = false;
  /// Prewarm path that produced this first frame.
  PrewarmHitKind hit_kind = PrewarmHitKind::ColdMiss;
  /// Elapsed time from the page becoming the active foreground item until first_frame_rendered (0ms on warm hits).
  std::chrono::milliseconds user_perceived_ttff{0};
  /// Elapsed time from MediaPlayer::Prepare() until first_frame_rendered in the underlying engine.
  std::chrono::milliseconds player_prepare_duration{0};

  bool operator==(const TtffReport&) const = default;
};

/// @brief QoE telemetry emitted when a mid-playback rebuffer stall resolves.
///
/// Initial first-frame preparation and user-initiated seeks are excluded so stall metrics reflect genuine rebuffering.
struct StallReport {
  /// Identifier of the playback session that experienced the stall.
  std::uint64_t play_session_id = 0;
  /// Zero-based index of the stalled item.
  std::size_t index = 0;
  /// Stable identifier of the stalled item.
  std::string item_id;
  /// One-based counter of stalls within this playback session.
  std::uint32_t stall_sequence = 1;
  /// Media timeline position where rebuffering occurred.
  media::MediaTime media_position{};
  /// Wall-clock duration spent waiting for rebuffering to recover.
  std::chrono::milliseconds stall_duration{0};

  bool operator==(const StallReport&) const = default;
};

/// @brief Reason why a playback session concluded and emitted its PlaybackSummaryReport.
enum class SessionExitReason {
  /// User swiped forward to a later page.
  SwipedNext,
  /// User swiped backward to an earlier page.
  SwipedPrevious,
  /// Application invoked JumpTo() or JumpToItem().
  ProgrammaticJump,
  /// Playback ended naturally and auto_advance_on_ended stepped to the next page.
  AutoAdvancedOnEnd,
  /// The active player was checked out to another route via CheckoutActivePlayback().
  TransferredViaHandoff,
  /// Playback was halted by PlayInterceptor or reached its trial limit.
  BlockedByInterceptor,
  /// The underlying item list was replaced via SetItems().
  DatasetReplaced,
  /// The controller was closed or its owning view unmounted.
  ClosedOrUnmounted,
  /// Playback terminated due to an unrecoverable fatal error.
  FatalError,
};

/// @brief Final QoE summary emitted when leaving a video page or closing an active playback session.
struct PlaybackSummaryReport {
  /// Identifier of the finished playback session.
  std::uint64_t play_session_id = 0;
  /// Zero-based index of the item.
  std::size_t index = 0;
  /// Stable identifier of the item.
  std::string item_id;
  /// Cause that closed this session.
  SessionExitReason exit_reason = SessionExitReason::SwipedNext;
  /// Total wall-clock dwell time spent on this page.
  std::chrono::milliseconds page_dwell_duration{0};
  /// Accumulated wall-clock time spent actively advancing video playback.
  std::chrono::milliseconds watched_duration{0};
  /// Furthest timeline position reached during this session.
  media::MediaTime max_position_reached{};
  /// Known total duration of the video when reported by metadata or duration_hint.
  std::optional<media::MediaTime> media_duration;
  /// Number of completed natural playthroughs or loop wrap-arounds.
  std::uint32_t completed_loops = 0;
  /// True when completed_loops >= 1 or max_position_reached reached completion threshold (>= 98% of finite duration).
  bool completed = false;
  /// True when the user left or the session failed before first_frame_rendered ever occurred.
  bool abandoned_before_first_frame = false;
  /// Total count of genuine mid-playback rebuffer stalls.
  std::uint32_t stall_count = 0;
  /// Total wall-clock time spent stalled during playback.
  std::chrono::milliseconds total_stall_duration{0};
  /// Fatal error details when exit_reason == SessionExitReason::FatalError.
  std::optional<media::MediaError> fatal_error;

  bool operator==(const PlaybackSummaryReport&) const = default;
};

/// @brief Typed event keys accepted via View::On<VideoFeedEvents::...>() on the View returned by VideoFeed().
struct VideoFeedEvents {
  /// Synchronous guard evaluated before committing a page change; return false to veto leaving the current page.
  struct BeforePageChange : Event<bool(std::size_t from_index, std::size_t to_index)> {};
  /// Emitted whenever the active page index changes.
  struct PageChanged : Event<void(const PageChangedEvent&)> {};
  /// Emitted after paging or rebound animation completely settles on a resting index.
  struct PageSettled : Event<void(std::size_t index)> {};
  /// Emitted on double-tap or rapid follow-up combo taps on a video page without pausing playback.
  struct DoubleTapLiked : Event<void(const DoubleTapLikeEvent&)> {};
  /// Emitted when long-press speed boost starts or stops.
  struct SpeedBoostChanged : Event<void(const SpeedBoostEvent&)> {};
  /// Emitted when an InterceptAllowTrial preview reaches its configured max_position.
  struct TrialLimitReached : Event<void(std::size_t index, const std::string& item_id)> {};
  /// Emitted when the active index approaches the tail of the list within load_more_threshold.
  struct LoadMoreRequested : Event<void(const LoadMoreRequestedEvent&)> {};
  /// Emitted once per playback session when the first frame renders.
  struct FirstFrameRendered : Event<void(const TtffReport&)> {};
  /// Emitted after a mid-playback stall recovers.
  struct StallRecovered : Event<void(const StallReport&)> {};
  /// Emitted when a playback session finishes, reporting dwell, completion, stall, and abandonment metrics.
  struct PlaybackSummary : Event<void(const PlaybackSummaryReport&)> {};
};

} // namespace huxerui::videofeed
