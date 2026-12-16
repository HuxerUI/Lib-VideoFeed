#pragma once

/// @file
/// @brief Declarative VideoFeed view entry points, gesture configuration, and runtime installation hook.

#include <chrono>
#include <cstddef>
#include <span>

#include <huxerui/app.h>
#include <huxerui/view.h>
#include <huxerui/videofeed/controller.h>
#include <huxerui/videofeed/slots.h>

namespace huxerui::videofeed {

/// @brief Interaction toggles and timing thresholds for the built-in video stage gesture arbiter.
struct GestureOptions {
  /// Enables direct vertical touch dragging and desktop wheel paging between feed items.
  bool vertical_swipe_enabled = true;
  /// Enables mouse wheel / trackpad scroll stepping on desktop viewports.
  bool wheel_paging_enabled = true;
  /// Enables single-tap play/pause toggling (disambiguated cleanly from double-tap liking).
  bool single_tap_toggle_pause = true;
  /// Enables double-tap and rapid combo-tap like recognition without pausing video playback.
  bool double_tap_like_enabled = true;
  /// Delay window distinguishing a single tap from the first tap of a double-tap sequence.
  std::chrono::duration<double> double_tap_window{0.22};
  /// Maximum interval between consecutive taps that continue incrementing DoubleTapLikeEvent::combo_count.
  std::chrono::duration<double> like_combo_interval{0.35};
  /// Interactive region enabling long-press temporary speed boost.
  SpeedBoostRegion long_press_speed_region = SpeedBoostRegion::FullArea;
  /// Press hold duration required to activate temporary speed boost.
  std::chrono::duration<double> long_press_duration{0.35};
  /// Playback speed multiplier applied while long-press boost is active (must be in (0, 4.0]).
  double long_press_playback_rate = 2.0;
  /// Enables the built-in bottom-edge VideoFeedSeekBar when VideoFeedSlots::bottom_bar_overlay is empty.
  bool enable_bottom_seek_bar = true;
  /// Seek dispatch behavior during horizontal progress bar dragging.
  SeekScrubPolicy seek_scrub_policy = SeekScrubPolicy::LiveFastSeekThenExact;

  bool operator==(const GestureOptions&) const = default;
};

/// @brief Declarative presentation and interaction options for VideoFeed().
struct VideoFeedOptions {
  /// Visibility flag controlled by the host tab or route; setting false pauses playback via PauseReason::RouteInactive.
  bool is_active = true;
  /// Keeps the controller's active player running across view unmount (enable only during cross-route shared-controller
  /// transitions; defaults to pausing when unmounted).
  bool keep_playing_on_unmount = false;
  /// Default video and cover aspect fitting strategy when VideoFeedMedia::aspect_policy is unset.
  VideoAspectPolicy default_aspect_policy = VideoAspectPolicy::AutoPortraitCover;
  /// Maximum number of encoded remote cover posters retained in memory per application session.
  std::size_t max_cached_covers = 16;
  /// Gesture recognition configuration applied to video pages.
  GestureOptions gestures{};
  /// Optional pluggable UI slot builders and heterogeneous card factory.
  VideoFeedSlots slots{};
};

/// @brief Declares a full-screen vertical paging video feed bound to a headless VideoFeedController.
///
/// Place inside a bounded-height parent layout (for example the root screen or a Grow(1.0F) slot). Attach typed event
/// listeners such as VideoFeedEvents::PageChanged, DoubleTapLiked, FirstFrameRendered, and PlaybackSummary with .On<>().
/// @param controller Headless controller owning the player pool, item list, and cache.
/// @param options Presentation, visibility, gesture, and overlay slot options.
/// @return A declarative View presenting the virtualized vertical video feed.
/// @throws std::invalid_argument If controller is empty or gesture thresholds are invalid.
/// @code{.cpp}
/// auto feed = UseVideoFeed({.player_pool_size = 3});
/// return VideoFeed(feed, items, {
///     .slots = {.page_overlay = BuildOverlay},
/// }).With(Grow(1.0F))
///   .On<VideoFeedEvents::DoubleTapLiked>([](const DoubleTapLikeEvent& event) {
///     SpawnHeart(event.local_position, event.combo_count);
///   });
/// @endcode
View VideoFeed(VideoFeedController controller, VideoFeedOptions options = {});

/// @brief Convenience overload that synchronizes an item slice into controller before rendering the feed.
/// @param controller Headless controller owning the player pool and cache.
/// @param items Ordered span of feed items to synchronize when changed.
/// @param options Presentation, visibility, gesture, and overlay slot options.
/// @return A declarative View presenting the virtualized vertical video feed.
/// @throws std::invalid_argument If controller is empty, gesture options are invalid, or items are malformed.
View VideoFeed(VideoFeedController controller, std::span<const FeedItem> items, VideoFeedOptions options = {});

/// @brief Registers Lib-VideoFeed's application-wide shared MediaCache and bounded cover image cache services.
///
/// Add this hook alongside huxerui::media::Install in AppOptions::application_hooks before using VideoFeed.
/// Calling Install() does not open media files, allocate decoders, or perform network I/O.
/// @param context Application context receiving Lib-VideoFeed's shared runtime services.
/// @code{.cpp}
/// const Application application{
///     App,
///     {.application_hooks = {huxerui::media::Install, huxerui::videofeed::Install}},
/// };
/// @endcode
void Install(ApplicationContext& context);

} // namespace huxerui::videofeed
