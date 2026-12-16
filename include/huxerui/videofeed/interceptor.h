#pragma once

/// @file
/// @brief Pre-playback interception and trial-gating contracts for HuxerUI::VideoFeed.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include <huxerui/media_player.h>
#include <huxerui/videofeed/item.h>

namespace huxerui::videofeed {

/// @brief Context supplied to a PlayInterceptor before preparing or playing a video feed item.
struct PlayInterceptRequest {
  /// Monotonic ticket identifying this interception check; pass to ResolveInterception() for deferred or blocked items.
  std::uint64_t ticket_id = 0;
  /// Zero-based index of the item in the current feed list.
  std::size_t index = 0;
  /// Borrowed pointer to the item being evaluated; valid for the synchronous invocation only.
  const FeedItem* item = nullptr;
  /// True when the item is requesting active foreground playback; false when requesting background prewarming.
  bool is_primary = true;
};

/// @brief Permits unrestricted playback of the requested item.
struct InterceptAllow {
  /// Optional override replacing initial_position and resume memory for this playback activation.
  std::optional<media::MediaTime> override_start_position;

  bool operator==(const InterceptAllow&) const = default;
};

/// @brief Permits a bounded free preview up to max_position, then pauses and transitions into BlockedByGuard.
///
/// Suited for short-drama free trial windows (for example allowing the first 15 seconds before showing an unlock card).
struct InterceptAllowTrial {
  /// Timeline position at which playback automatically pauses and triggers VideoFeedEvents::TrialLimitReached.
  media::MediaTime max_position{15.0};
  /// Business-defined reason tag forwarded into VideoFeedSnapshot::intercept_reason_code and InterceptOverlayContext.
  std::string reason_code = "trial_preview";

  bool operator==(const InterceptAllowTrial&) const = default;
};

/// @brief Blocks playback immediately, keeping the cover visible and presenting VideoFeedSlots::intercept_overlay.
struct InterceptBlock {
  /// Business-defined reason tag forwarded into VideoFeedSnapshot::intercept_reason_code and InterceptOverlayContext.
  std::string reason_code = "locked";

  bool operator==(const InterceptBlock&) const = default;
};

/// @brief Suspends playback in FeedPlaybackPhase::InterceptPending until business code calls ResolveInterception().
struct InterceptDeferAsync {
  bool operator==(const InterceptDeferAsync&) const = default;
};

/// @brief Closed set of decisions a PlayInterceptor or ResolveInterception() call can return.
using PlayInterceptDecision =
    std::variant<InterceptAllow, InterceptAllowTrial, InterceptBlock, InterceptDeferAsync>;

/// @brief Synchronous hook evaluated on the UI thread before preparing or activating a video item.
///
/// Return InterceptDeferAsync to perform asynchronous entitlement checks without blocking UI frames, then complete
/// the request via VideoFeedController::ResolveInterception().
using PlayInterceptor = std::function<PlayInterceptDecision(const PlayInterceptRequest&)>;

} // namespace huxerui::videofeed
