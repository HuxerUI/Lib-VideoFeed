#pragma once

/// @file
/// @brief Pluggable overlay slots and built-in seek bar controls for HuxerUI::VideoFeed.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include <huxerui/geometry.h>
#include <huxerui/view.h>
#include <huxerui/videofeed/controller.h>
#include <huxerui/videofeed/item.h>

namespace huxerui::videofeed {

/// @brief Read-only context supplied to per-page video overlay slots.
struct VideoOverlayContext {
  /// Zero-based index of this page in the feed list.
  std::size_t index = 0;
  /// Borrowed reference to the FeedItem rendered by this page.
  const FeedItem& item;
  /// Handle controlling the enclosing VideoFeed engine.
  VideoFeedController controller;
  /// True when this page is the currently active primary page; false while pre-rendered offscreen.
  bool is_primary = false;
  /// Current playback phase for this page.
  FeedPlaybackPhase phase = FeedPlaybackPhase::Empty;
  /// True while the user is holding long-press speed boost on this page.
  bool is_speed_boosting = false;
  /// True while the user is actively scrubbing the seek bar on this page.
  bool is_scrubbing = false;
  /// Current logical viewport size of the VideoFeed container in DIPs (zero before first layout).
  Size viewport_size{};

  /// @brief Reports whether the VideoFeed viewport is currently wider than it is tall.
  /// @return True when viewport_size has positive height and width > height; false otherwise.
  bool IsLandscape() const noexcept { return viewport_size.width > viewport_size.height && viewport_size.height > 0.0F; }

  /// @brief Reports whether overlays should dim or hide for unobstructed video viewing during boost or scrubbing.
  /// @return True when either is_speed_boosting or is_scrubbing is active.
  bool PreferCleanMode() const noexcept { return is_speed_boosting || is_scrubbing; }
};

/// @brief Context supplied to VideoFeedSlots::intercept_overlay when a video is blocked by a PlayInterceptor.
struct InterceptOverlayContext {
  /// Zero-based index of the blocked video page.
  std::size_t index = 0;
  /// Borrowed reference to the blocked FeedItem.
  const FeedItem& item;
  /// Ticket identifier to pass to controller.ResolveInterception() once unlocked.
  std::uint64_t ticket_id = 0;
  /// Business-defined reason code returned by InterceptBlock or InterceptAllowTrial.
  std::string reason_code;
  /// Handle controlling the enclosing VideoFeed engine.
  VideoFeedController controller;
  /// Current logical viewport size of the VideoFeed container in DIPs (zero before first layout).
  Size viewport_size{};

  /// @brief Reports whether the VideoFeed viewport is currently wider than it is tall.
  bool IsLandscape() const noexcept { return viewport_size.width > viewport_size.height && viewport_size.height > 0.0F; }
};

/// @brief Context supplied to VideoFeedSlots::custom_card_builder when rendering a heterogeneous non-video page.
struct CustomCardContext {
  /// Zero-based index of the custom card page.
  std::size_t index = 0;
  /// Borrowed reference to the enclosing FeedItem.
  const FeedItem& item;
  /// Borrowed reference to the CustomFeedCard payload.
  const CustomFeedCard& card;
  /// True when this card is the active foreground page.
  bool is_primary = false;
  /// Handle controlling the enclosing VideoFeed engine (for example to call controller.NextPage()).
  VideoFeedController controller;
  /// Current logical viewport size of the VideoFeed container in DIPs (zero before first layout).
  Size viewport_size{};

  /// @brief Reports whether the VideoFeed viewport is currently wider than it is tall.
  bool IsLandscape() const noexcept { return viewport_size.width > viewport_size.height && viewport_size.height > 0.0F; }
};

/// @brief Pluggable UI slot factories decoupling the core feed engine from domain-specific overlays.
///
/// Every slot is optional; empty slots either omit that layer or fall back to minimal built-in chrome.
struct VideoFeedSlots {
  /// Per-page business overlay (author profile, captions, action rail, short-drama episode trigger).
  std::function<View(const VideoOverlayContext&)> page_overlay;
  /// Per-page playback state feedback (pause badge, 2x pill, loading spinner, retry button); defaults to built-in HUD.
  std::function<View(const VideoOverlayContext&)> status_overlay;
  /// Per-page guard overlay rendered above the cover when blocked by PlayInterceptor or trial expiration.
  std::function<View(const InterceptOverlayContext&)> intercept_overlay;
  /// Custom bottom seek bar slot; defaults to VideoFeedSeekBar() when GestureOptions::enable_bottom_seek_bar is true.
  std::function<View(const VideoOverlayContext&)> bottom_bar_overlay;
  /// Builder for heterogeneous CustomFeedCard items mixed into the vertical feed.
  std::function<View(const CustomCardContext&)> custom_card_builder;
  /// Viewport-fixed top-level chrome (back button, tab bar, global mute button) that does not scroll with pages.
  std::function<View(const VideoFeedController&)> viewport_overlay;
};

/// @brief Built-in bottom-edge vertical feed seek bar supporting hairline idle display and smooth horizontal scrubbing.
///
/// Isolates high-frequency timeline updates inside its own composition boundary and uses MediaPlayer::EstimatedPosition()
/// for fluid visual progress without triggering parent feed recomposition.
/// @param controller Feed controller providing progress and seek commands.
/// @param policy Controls whether live Fast keyframe seeks run during dragging before the final Exact seek on release.
/// @return A declarative View sized for placement along the bottom edge of a video stage.
View VideoFeedSeekBar(VideoFeedController controller,
                      SeekScrubPolicy policy = SeekScrubPolicy::LiveFastSeekThenExact);

} // namespace huxerui::videofeed
