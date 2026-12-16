#pragma once

/// @file
/// @brief Fundamental enumerations and configuration types for HuxerUI::VideoFeed.

#include <cstdint>

namespace huxerui::videofeed {

/// @brief Controls how video frames and cover images fit inside a full-screen feed viewport.
enum class VideoAspectPolicy {
  /// Fills portrait viewports with Cover for portrait videos (width < height), and fits landscape or square videos
  /// (as well as any video displayed in a landscape viewport) with Contain so subjects and subtitles are not clipped.
  AutoPortraitCover,
  /// Always scales proportionally to fill the entire viewport, cropping excess edges.
  AlwaysCover,
  /// Always scales proportionally to show the complete video frame without cropping.
  AlwaysContain,
};

/// @brief High-level playback lifecycle phase for the currently selected feed page.
enum class FeedPlaybackPhase {
  /// No feed items are loaded or the controller has been closed.
  Empty,
  /// The active page is a heterogeneous CustomFeedCard rather than a video item.
  NonVideoCard,
  /// Playback is paused while waiting for an asynchronous PlayInterceptor resolution.
  InterceptPending,
  /// Playback was blocked by PlayInterceptor (for example a paywall or ended trial preview).
  BlockedByGuard,
  /// The active video is preparing and has not yet rendered its first frame.
  Preparing,
  /// The active video has rendered its first frame and is actively playing.
  Playing,
  /// The active video has rendered its first frame and is temporarily stalling for network data.
  Buffering,
  /// Playback is paused by user action, backgrounding, route inactivity, hold lock, or platform interruption.
  Paused,
  /// The active video reached natural completion with looping disabled.
  Ended,
  /// Playback stopped with an unrecoverable fatal error after automatic retries were exhausted.
  Failed,
};

/// @brief Regions of a video page where long-pressing activates temporary speed boost playback.
enum class SpeedBoostRegion {
  /// Disables long-press speed boost completely.
  Disabled,
  /// Recognizes long-press speed boost across the entire interactive video stage.
  FullArea,
  /// Restricts long-press speed boost to the left and right 22% side bands of the viewport.
  SideEdgesOnly,
};

/// @brief Controls how horizontal progress bar dragging dispatches seek commands to MediaPlayer.
enum class SeekScrubPolicy {
  /// Updates only the visual preview during dragging and issues one Exact seek upon release.
  CommitOnRelease,
  /// Issues throttled Fast keyframe seeks during dragging for live visual feedback, then an Exact seek upon release.
  LiveFastSeekThenExact,
};

/// @brief Bitmask flags recording every active reason currently holding playback in a paused state.
///
/// Playback resumes automatically only when every active bit in the mask returns to zero.
enum class PauseReason : std::uint32_t {
  /// No pause reason is active.
  None = 0u,
  /// Paused explicitly by the user tapping the stage or calling VideoFeedController::Pause().
  UserManual = 1u << 0u,
  /// Paused because the host application entered an inactive or background lifecycle state.
  AppBackground = 1u << 1u,
  /// Paused because the hosting window became hidden or backgrounded.
  WindowHidden = 1u << 2u,
  /// Paused because the host tab or route reported VideoFeedOptions::is_active == false or unmounted.
  RouteInactive = 1u << 3u,
  /// Paused while one or more RAII PlaybackHold tokens are active.
  OverlayHold = 1u << 4u,
  /// Paused by a platform audio interruption such as an incoming phone call.
  PlatformInterrupted = 1u << 5u,
};

} // namespace huxerui::videofeed
