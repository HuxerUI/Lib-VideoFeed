#pragma once

/// @file
/// @brief Headless feed controller, observable snapshots, RAII subscriptions, and cross-route handoff leases.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/geometry.h>
#include <huxerui/media_player.h>
#include <huxerui/task.h>
#include <huxerui/videofeed/events.h>
#include <huxerui/videofeed/interceptor.h>

namespace huxerui::videofeed {

namespace detail {
class FeedEngine;
struct FeedControllerAccess;
} // namespace detail

/// @brief Low-frequency observable snapshot of the active VideoFeed page and playback status.
///
/// Intentionally excludes high-frequency playback timeline ticks so UI composables reading Snapshot() do not recompose
/// on every clock update. Read Progress() or EstimatedPosition() inside small seek-bar composables instead.
struct VideoFeedSnapshot {
  /// Zero-based index of the active feed item.
  std::size_t current_index = 0;
  /// Total number of items currently loaded in the controller.
  std::size_t item_count = 0;
  /// Stable identifier of the active item, or empty when no items are loaded.
  std::string current_item_id;
  /// Current lifecycle phase of the active page.
  FeedPlaybackPhase phase = FeedPlaybackPhase::Empty;
  /// True once the active video item has rendered its first frame onto VideoTexture().
  bool first_frame_rendered = false;
  /// Current mute preference shared across pooled players.
  bool muted = false;
  /// Normalized volume in [0, 1] shared across pooled players.
  double volume = 1.0;
  /// Persistent playback speed multiplier selected via SetPlaybackRate().
  double base_playback_rate = 1.0;
  /// Actual playback speed currently active (equals long_press_playback_rate while boosting).
  double effective_playback_rate = 1.0;
  /// True while temporary long-press speed boost is held.
  bool is_speed_boosting = false;
  /// True while the user is actively dragging the seek bar.
  bool is_scrubbing = false;
  /// True when PauseReason::UserManual is set in the pause mask.
  bool paused_by_user = false;
  /// Active bitmask of PauseReason flags.
  std::uint32_t pause_reason_mask = 0u;
  /// Reason code supplied by PlayInterceptor while blocked or in trial mode.
  std::optional<std::string> intercept_reason_code;
  /// Active ticket ID awaiting ResolveInterception() when blocked or pending async authorization.
  std::optional<std::uint64_t> active_intercept_ticket;
  /// Retained fatal error when phase == FeedPlaybackPhase::Failed.
  std::optional<media::MediaError> error;

  bool operator==(const VideoFeedSnapshot&) const = default;
};

/// @brief High-frequency playback timeline snapshot for seek bars and time labels.
struct VideoFeedProgress {
  /// Stable identifier of the item this progress belongs to.
  std::string item_id;
  /// Last published playback position on the media timeline.
  media::MediaTime position{};
  /// Known total duration of the active video, when finite and available.
  std::optional<media::MediaTime> duration;
  /// Normalized forward buffered ratio in [0, 1].
  double buffered_ratio = 0.0;
  /// Target preview position while the user is actively dragging a seek bar.
  std::optional<media::MediaTime> scrub_preview_position;

  bool operator==(const VideoFeedProgress&) const = default;
};

/// @brief Options controlling programmatic jumps such as jumping to a specific short-drama episode.
struct JumpOptions {
  /// Optional explicit start position; overrides both initial_position and stored resume history when present.
  std::optional<media::MediaTime> start_position;
  /// True to animate when jumping to an adjacent page; cross-page jumps rebase immediately when false.
  bool animate = false;
  /// True to clear any lingering UserManual pause flag and start playing once the target page is ready.
  bool auto_play = true;

  bool operator==(const JumpOptions&) const = default;
};

/// @brief Optional asynchronous source resolver used for lazy URL fetching or HTTP 403 signed-URL renewal.
///
/// When force_refresh is true, callers should request a fresh CDN signature while preserving the same cache_key so
/// previously cached segments in MediaCache remain usable.
using MediaSourceResolver = std::function<Task<std::optional<std::vector<VideoRendition>>>(
    const FeedItem& item, bool force_refresh)>;

/// @brief Configuration for constructing a headless VideoFeedController engine.
struct VideoFeedEngineOptions {
  /// Fixed maximum number of concurrent pooled MediaPlayer instances in [1, 3]. Use 2 on low-memory devices.
  std::size_t player_pool_size = 3;
  /// Optional explicit MediaCache shared across feeds and routes; opens a default 512 MB app cache when omitted.
  std::optional<media::MediaCache> cache;
  /// Leading byte budget passed to MediaCache::Prefetch() per upcoming video (defaults to 768 KB).
  std::size_t prefetch_max_bytes = 768ull * 1024ull;
  /// Maximum number of upcoming videos queued for serial disk prefetching ahead of the active page.
  std::size_t max_prefetch_ahead = 2;
  /// Number of remaining items at the tail of the list that triggers LoadMoreRequested.
  std::size_t load_more_threshold = 3;
  /// Default automatic looping preference when VideoFeedMedia::looping is not explicitly specified.
  bool default_looping = true;
  /// Automatically advances to the next page on natural completion when looping is disabled (ideal for short dramas).
  bool auto_advance_on_ended = false;
  /// Initial mute preference applied to newly created pooled players.
  bool initial_muted = false;
  /// Releases non-primary prewarm slots after backgrounding to reclaim hardware decoders and memory.
  bool trim_pool_on_background = true;
  /// Optional synchronous or deferred pre-play guard (trial preview / paywall / ad gate).
  PlayInterceptor play_interceptor{};
  /// Optional asynchronous source resolver for lazy URLs or expired CDN signature refresh.
  MediaSourceResolver source_resolver{};
};

/// @brief Move-only RAII token managing an imperative headless subscription or playback hold lock.
///
/// Destroying the token automatically cancels the underlying registration on the UI thread.
class FeedSubscription final {
public:
  FeedSubscription() noexcept = default;
  FeedSubscription(const FeedSubscription&) = delete;
  FeedSubscription& operator=(const FeedSubscription&) = delete;
  FeedSubscription(FeedSubscription&& other) noexcept : cancel_(std::move(other.cancel_)) {}
  FeedSubscription& operator=(FeedSubscription&& other) noexcept {
    if (this != &other) {
      Cancel();
      cancel_ = std::move(other.cancel_);
    }
    return *this;
  }
  ~FeedSubscription() { Cancel(); }

  /// @brief Immediately cancels this subscription or releases the associated lock; repeated calls are safe no-ops.
  void Cancel() noexcept;

  /// @brief Reports whether this token still owns an active registration.
  /// @return True while active; false when default-constructed, moved-from, or already canceled.
  bool IsActive() const noexcept { return static_cast<bool>(cancel_); }

private:
  explicit FeedSubscription(std::function<void()> cancel) noexcept : cancel_(std::move(cancel)) {}

  std::function<void()> cancel_;
  friend class VideoFeedController;
  friend class detail::FeedEngine;
};

/// @brief RAII lock token that holds feed playback paused until released or destroyed.
///
/// Ideal when presenting full-screen rewarded ads, purchase sheets, or modal dialogs above the feed.
using PlaybackHold = FeedSubscription;

/// @brief Move-only handoff lease carrying a live MediaPlayer session across routes or distinct VideoFeedControllers.
///
/// Checkout via VideoFeedController::CheckoutActivePlayback() and adopt via VideoFeedController::AdoptPlayback() to
/// transition between feeds (for example from a recommendation stream into a drama's full-episode feed) with zero
/// reload, zero black flash, and uninterrupted audio.
class PlaybackLease final {
public:
  PlaybackLease() noexcept;
  PlaybackLease(const PlaybackLease&) = delete;
  PlaybackLease& operator=(const PlaybackLease&) = delete;
  PlaybackLease(PlaybackLease&&) noexcept;
  PlaybackLease& operator=(PlaybackLease&&) noexcept;
  ~PlaybackLease();

  /// @brief Reports whether this lease currently retains a live MediaPlayer session.
  /// @return True when holding an unadopted live session; false otherwise.
  bool HasPlayer() const noexcept;

  /// @brief Returns the stable item identifier that was playing on the leased MediaPlayer.
  /// @return Const reference to the item ID, or an empty string when empty.
  const std::string& ItemId() const noexcept;

  /// @brief Returns a shared handle to the leased MediaPlayer for inspection or preview rendering during transition.
  /// @return Active MediaPlayer handle, or an empty handle if no player is held.
  media::MediaPlayer Player() const noexcept;

  /// @brief Discards the lease and closes the leased MediaPlayer if it has not been adopted by another controller.
  void Release() noexcept;

private:
  struct Impl;
  explicit PlaybackLease(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
  friend class detail::FeedEngine;
  friend class VideoFeedController;
};

/// @brief First-class UI-thread controller owning the headless MediaPlayer pool, MediaCache, and prefetch scheduler.
///
/// Can be created imperatively via VideoFeedController::Create() ahead of route navigation (to prewarm the first video
/// before entering the screen) or retained inside a composable via UseVideoFeed(). Copying a handle shares the same
/// underlying engine; call Close() explicitly when tearing down a standalone controller.
/// @code{.cpp}
/// auto feed = VideoFeedController::Create({.player_pool_size = 3, .auto_advance_on_ended = true});
/// feed.SetItems(episodes, /*initial_index=*/0);
/// feed.Prewarm();
/// @endcode
class VideoFeedController final {
public:
  VideoFeedController() noexcept = default;
  VideoFeedController(const VideoFeedController&) noexcept = default;
  VideoFeedController(VideoFeedController&&) noexcept = default;
  VideoFeedController& operator=(const VideoFeedController&) noexcept = default;
  VideoFeedController& operator=(VideoFeedController&&) noexcept = default;
  ~VideoFeedController() = default;

  /// @brief Creates a standalone headless VideoFeedController owning its player pool and prefetch scheduler.
  /// @param options Pool capacity, cache injection, prefetch budgets, looping, and interception hooks.
  /// @return An open VideoFeedController handle ready for SetItems(), Prewarm(), and VideoFeed() binding.
  /// @throws std::invalid_argument If options.player_pool_size is zero or exceeds 3, or budgets are invalid.
  static VideoFeedController Create(VideoFeedEngineOptions options = {});

  /// @brief Permanently shuts down the engine, cancels all MediaPrefetchTasks, and closes every pooled MediaPlayer.
  ///
  /// Repeated calls and calls on an empty handle are safe no-ops.
  void Close() const noexcept;

  /// @brief Reports whether this handle is empty or has been permanently closed.
  /// @return True if empty or closed; false while open.
  bool IsClosed() const noexcept;

  /// @brief Replaces the feed item list and anchors playback at initial_index.
  ///
  /// When the new item at initial_index matches the currently playing item, playback continues cleanly without
  /// rebuilding pooled players.
  /// @param items New ordered list of video items and heterogeneous cards.
  /// @param initial_index Starting zero-based page index; clamped to the valid range when items is nonempty.
  /// @throws std::invalid_argument If any item has an empty id or duplicate id, or a video item has no renditions.
  void SetItems(std::vector<FeedItem> items, std::size_t initial_index = 0) const;

  /// @brief Appends additional items to the end of the feed without interrupting active playback or user dragging.
  /// @param more_items Trailing items to append; items whose ids already exist in the feed are skipped cleanly.
  /// @throws std::invalid_argument If any appended item has an empty id or a video item has no renditions.
  void AppendItems(std::span<const FeedItem> more_items) const;

  /// @brief Returns a copy of the currently loaded feed item list.
  /// @return Vector of items held by this controller.
  std::vector<FeedItem> Items() const;

  /// @brief Prewarms the active anchor item and its forward neighbor before mounting VideoFeed() on screen.
  ///
  /// Safe to invoke outside composition after SetItems() so the first frame is ready when a route opens.
  void Prewarm() const;

  /// @brief Reads the latest low-frequency feed status snapshot.
  ///
  /// Reading during HuxerUI composition subscribes only to low-frequency VideoFeedSnapshot transitions.
  /// @return Value copy of the current VideoFeedSnapshot.
  VideoFeedSnapshot Snapshot() const;

  /// @brief Reads the latest timeline progress snapshot for the active video.
  ///
  /// Reading during composition subscribes that scope to progress updates; confine reads to small seek-bar views.
  /// @return Value copy of the current VideoFeedProgress.
  VideoFeedProgress Progress() const;

  /// @brief Reads the latest logical viewport size of the mounted VideoFeed container in DIPs.
  ///
  /// Returns `{0, 0}` before first layout. Reading during HuxerUI composition subscribes the current scope only to
  /// viewport size changes (such as device rotation, foldable transitions, or window resizes).
  /// @return Current logical viewport size in DIPs.
  Size ViewportSize() const;

  /// @brief Reports whether the mounted VideoFeed viewport is currently wider than it is tall.
  ///
  /// Reading during HuxerUI composition subscribes the current scope to viewport size changes.
  /// @return True when ViewportSize() has positive height and width > height; false otherwise.
  bool IsLandscape() const;

  /// @brief Computes a smooth extrapolated timeline position from MediaPlayer::EstimatedPosition() without polling.
  /// @return Estimated current media position, or scrub preview position while actively scrubbing.
  media::MediaTime EstimatedPosition() const;

  /// @brief Returns the active primary page's MediaPlayer handle when bound to a video slot.
  /// @return Active MediaPlayer handle, or std::nullopt when empty, closed, or on a non-video card.
  std::optional<media::MediaPlayer> ActivePlayer() const;

  /// @brief Returns the MediaCache attached to this controller's player pool and prefetcher, when available.
  /// @return Shared MediaCache handle, or std::nullopt if caching is unavailable.
  std::optional<media::MediaCache> Cache() const;

  /// @brief Clears PauseReason::UserManual and starts or resumes playback of the active video page.
  /// @return True if accepted; false if closed, empty, blocked by an active guard, or on a non-video card.
  bool Play() const;

  /// @brief Sets PauseReason::UserManual and pauses playback of the active video page.
  /// @return True if accepted; false if closed, empty, or on a non-video card.
  bool Pause() const;

  /// @brief Toggles PauseReason::UserManual between playing and paused states.
  /// @return True if accepted; false if playback cannot be toggled on the current page.
  bool TogglePlayPause() const;

  /// @brief Restarts the active video from position zero and resumes playback.
  /// @return True if accepted; false if closed, empty, or on a non-video card.
  bool ReplayCurrent() const;

  /// @brief Retries loading the active video from its last known position after a failure.
  /// @return True if a retry was scheduled; false if closed, empty, or on a non-video card.
  bool RetryCurrent() const;

  /// @brief Seeks the active video to the specified timeline position.
  /// @param position Finite nonnegative target time in seconds.
  /// @param mode Seek precision preference (Fast for interactive scrubbing, Exact for final positioning).
  /// @return True if accepted by the active player; false otherwise.
  /// @throws std::invalid_argument If position is negative or nonfinite.
  bool SeekTo(media::MediaTime position, media::MediaSeekMode mode = media::MediaSeekMode::Exact) const;

  /// @brief Sets the mute preference across all pooled players in this controller.
  /// @param muted True to silence audio output; false to restore volume.
  /// @return True if open; false if closed or empty.
  bool SetMuted(bool muted) const;

  /// @brief Sets the normalized audio output volume across all pooled players.
  /// @param volume Finite normalized volume in [0, 1].
  /// @return True if open; false if closed or empty.
  /// @throws std::invalid_argument If volume is nonfinite or outside [0, 1].
  bool SetVolume(double volume) const;

  /// @brief Sets the persistent base playback rate (preserved across pages and restored after long-press boost).
  /// @param rate Finite playback multiplier in (0, 4.0].
  /// @return True if open; false if closed or empty.
  /// @throws std::invalid_argument If rate is nonfinite, <= 0, or > 4.0.
  bool SetPlaybackRate(double rate) const;

  /// @brief Navigates to the specified zero-based page index (for example jumping directly to episode 18).
  /// @param index Target zero-based page index.
  /// @param options Optional start_position override, animation preference, and auto-play flag.
  /// @return True if index is within range and navigation succeeded; false otherwise.
  bool JumpTo(std::size_t index, JumpOptions options = {}) const;

  /// @brief Navigates to the item matching item_id.
  /// @param item_id Stable identifier of the destination item.
  /// @param options Optional start_position override, animation preference, and auto-play flag.
  /// @return True if item_id exists in the current list and navigation succeeded; false otherwise.
  bool JumpToItem(std::string_view item_id, JumpOptions options = {}) const;

  /// @brief Advances by one page when not already on the final item.
  /// @param animate True to perform a smooth paging animation; false to snap immediately.
  /// @return True if a next page existed and navigation began; false otherwise.
  bool NextPage(bool animate = true) const;

  /// @brief Moves back by one page when not already on the first item.
  /// @param animate True to perform a smooth paging animation; false to snap immediately.
  /// @return True if a previous page existed and navigation began; false otherwise.
  bool PreviousPage(bool animate = true) const;

  /// @brief Acquires an RAII PlaybackHold pausing playback until the returned token is released or destroyed.
  /// @return Move-only PlaybackHold token.
  PlaybackHold AcquirePlaybackHold() const;

  /// @brief Resolves a pending or blocked PlayInterceptor ticket in place without reloading the page container.
  /// @param ticket_id Ticket identifier reported in PlayInterceptRequest or VideoFeedSnapshot::active_intercept_ticket.
  /// @param decision Updated decision such as InterceptAllow{} after purchase or rewarded-ad completion.
  /// @return True if ticket_id matched the active item and was applied; false if stale or closed.
  bool ResolveInterception(std::uint64_t ticket_id, PlayInterceptDecision decision) const;

  /// @brief Checks out the active primary MediaPlayer session for zero-reload cross-route handoff.
  ///
  /// Detaches the live MediaPlayer from this controller's pool without pausing playback or clearing VideoTexture(),
  /// emits a PlaybackSummaryReport with SessionExitReason::TransferredViaHandoff, and returns an owning PlaybackLease.
  /// @return A PlaybackLease holding the live session, or an empty lease if no active video player is bound.
  PlaybackLease CheckoutActivePlayback() const;

  /// @brief Adopts a checked-out PlaybackLease into this controller at target_index for zero-black-screen continuation.
  ///
  /// Skips MediaPlayer::Prepare() and cover fade when the adopted player already has first_frame_rendered == true,
  /// then resumes neighbor prewarming around target_index.
  /// @param lease Move-only lease obtained from another VideoFeedController::CheckoutActivePlayback().
  /// @param target_index Destination zero-based index in this controller's item list matching the leased media.
  /// @return True if adopted successfully; false if closed, lease is empty, or target_index is invalid.
  bool AdoptPlayback(PlaybackLease lease, std::size_t target_index) const;

  /// @brief Imperatively subscribes to low-frequency VideoFeedSnapshot transitions outside or inside composition.
  /// @param handler Nonempty callback invoked on the UI thread when Snapshot() changes.
  /// @return Move-only RAII FeedSubscription token.
  /// @throws std::invalid_argument If handler is empty.
  FeedSubscription SubscribeSnapshot(std::function<void(const VideoFeedSnapshot&)> handler) const;

  /// @brief Imperatively subscribes to playback progress updates.
  /// @param handler Nonempty callback invoked on the UI thread as progress advances.
  /// @return Move-only RAII FeedSubscription token.
  /// @throws std::invalid_argument If handler is empty.
  FeedSubscription SubscribeProgress(std::function<void(const VideoFeedProgress&)> handler) const;

  /// @brief Imperatively subscribes to first-frame TTFF QoE reports.
  /// @param handler Nonempty callback invoked on the UI thread when a session renders its first frame.
  /// @return Move-only RAII FeedSubscription token.
  /// @throws std::invalid_argument If handler is empty.
  FeedSubscription SubscribeFirstFrame(std::function<void(const TtffReport&)> handler) const;

  /// @brief Imperatively subscribes to recovered mid-playback stall QoE reports.
  /// @param handler Nonempty callback invoked on the UI thread when rebuffering finishes.
  /// @return Move-only RAII FeedSubscription token.
  /// @throws std::invalid_argument If handler is empty.
  FeedSubscription SubscribeStall(std::function<void(const StallReport&)> handler) const;

  /// @brief Imperatively subscribes to per-session playback completion and dwell QoE summaries.
  /// @param handler Nonempty callback invoked on the UI thread when a playback session concludes.
  /// @return Move-only RAII FeedSubscription token.
  /// @throws std::invalid_argument If handler is empty.
  FeedSubscription SubscribeSummary(std::function<void(const PlaybackSummaryReport&)> handler) const;

  bool operator==(const VideoFeedController&) const = default;

private:
  explicit VideoFeedController(std::shared_ptr<detail::FeedEngine> engine) noexcept;

  std::shared_ptr<detail::FeedEngine> engine_;
  friend struct detail::FeedControllerAccess;
};

/// @brief Declares and retains a VideoFeedController bound to the current HuxerUI composition scope.
///
/// Automatically closes the controller and releases pooled MediaPlayers when the owning scope unmounts. For cross-route
/// reuse or pre-route prewarming, create the controller with VideoFeedController::Create() instead.
/// @param options Engine configuration applied when the controller is first created.
/// @param location Source location differentiating multiple UseVideoFeed() calls within one scope.
/// @return Retained VideoFeedController handle.
VideoFeedController UseVideoFeed(VideoFeedEngineOptions options = {},
                                 const std::source_location& location = std::source_location::current());

} // namespace huxerui::videofeed
