#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <huxerui/geometry.h>
#include <huxerui/state.h>
#include <huxerui/task.h>
#include <huxerui/videofeed/controller.h>
#include <huxerui/videofeed/events.h>
#include <huxerui/videofeed/options.h>

#include "core/engine/player_driver.h"
#include "core/policy/pool_allocator.h"
#include "core/policy/prefetch_planner.h"
#include "core/policy/progress_memory.h"
#include "core/policy/qoe_machine.h"
#include "core/policy/window_planner.h"

namespace huxerui::videofeed::detail {

struct ProgrammaticNavRequest {
  std::uint64_t serial = 0;
  std::size_t target_index = 0;
  bool animate = false;

  bool operator==(const ProgrammaticNavRequest&) const = default;
};

struct PageRenderBinding {
  bool has_slot = false;
  std::optional<media::MediaPlayer> native_player;
  std::shared_ptr<ExternalTexture> texture;
  bool first_frame_rendered = false;
  bool skip_cover_fade = false;
  std::optional<Size> video_size;
  FeedPlaybackPhase phase = FeedPlaybackPhase::Empty;
};

struct FeedControllerAccess {
  static std::shared_ptr<FeedEngine> Engine(const VideoFeedController& controller) noexcept {
    return controller.engine_;
  }

  static VideoFeedController Wrap(std::shared_ptr<FeedEngine> engine) noexcept {
    return VideoFeedController(std::move(engine));
  }
};

class FeedEngine final : public std::enable_shared_from_this<FeedEngine> {
public:
  explicit FeedEngine(VideoFeedEngineOptions options);
  ~FeedEngine();

  void Close() noexcept;

  bool IsClosed() const noexcept { return closed_; }

  void SetItems(std::vector<FeedItem> items, std::size_t initial_index);

  void AppendItems(std::span<const FeedItem> more_items);

  std::vector<FeedItem> Items() const;

  const std::vector<FeedItem>& ItemsRef() const noexcept { return items_; }

  void Prewarm();

  VideoFeedSnapshot Snapshot() const;

  VideoFeedProgress Progress() const;

  Size ViewportSize() const;

  void SetViewportSize(Size size);

  media::MediaTime EstimatedPosition() const;

  std::optional<media::MediaPlayer> ActivePlayer() const;

  std::optional<media::MediaCache> Cache();

  bool Play();

  bool Pause();

  bool TogglePlayPause();

  bool ReplayCurrent();

  bool RetryCurrent();

  bool SeekTo(media::MediaTime position, media::MediaSeekMode mode);

  bool SetMuted(bool muted);

  bool SetVolume(double volume);

  bool SetPlaybackRate(double rate);

  bool JumpTo(std::size_t index, JumpOptions options);

  bool JumpToItem(std::string_view item_id, JumpOptions options);

  bool NextPage(bool animate);

  bool PreviousPage(bool animate);

  PlaybackHold AcquirePlaybackHold();

  bool ResolveInterception(std::uint64_t ticket_id, PlayInterceptDecision decision);

  PlaybackLease CheckoutActivePlayback();

  bool AdoptPlayback(PlaybackLease lease, std::size_t target_index);

  FeedSubscription SubscribeSnapshot(std::function<void(const VideoFeedSnapshot&)> handler);

  FeedSubscription SubscribeProgress(std::function<void(const VideoFeedProgress&)> handler);

  FeedSubscription SubscribeFirstFrame(std::function<void(const TtffReport&)> handler);

  FeedSubscription SubscribeStall(std::function<void(const StallReport&)> handler);

  FeedSubscription SubscribeSummary(std::function<void(const PlaybackSummaryReport&)> handler);

  // --- UI presentation bridge methods ---
  void AttachView(TaskScope ui_tasks, bool is_active);

  void DetachView(bool keep_playing_on_unmount);

  void SetHostActive(bool is_active);

  void SetAppBackground(bool in_background);

  void SetWindowHidden(bool hidden);

  void OnUserTouchDown();

  void OnUserDragProgress(float normalized_displacement);

  void OnUserPageChanged(std::size_t new_index, bool is_programmatic_jump);

  void OnUserPageSettled(std::size_t index);

  void SetSpeedBoosting(bool active, double boost_rate);

  void BeginScrubbing();

  void UpdateScrubPreview(media::MediaTime preview_position, SeekScrubPolicy policy);

  void CommitScrubbing(media::MediaTime final_position);

  void CancelScrubbing();

  void SetViewEventCallbacks(
      std::function<bool(std::size_t, std::size_t)> before_page_change,
      std::function<void(const PageChangedEvent&)> on_page_changed,
      std::function<void(std::size_t)> on_page_settled,
      std::function<void(const SpeedBoostEvent&)> on_speed_boost,
      std::function<void(std::size_t, const std::string&)> on_trial_limit,
      std::function<void(const LoadMoreRequestedEvent&)> on_load_more,
      std::function<void(const TtffReport&)> on_first_frame,
      std::function<void(const StallReport&)> on_stall,
      std::function<void(const PlaybackSummaryReport&)> on_summary);

  void ClearViewEventCallbacks();

  bool CanChangePage(std::size_t from_index, std::size_t to_index) const;

  std::size_t CurrentIndex() const noexcept { return current_index_; }

  std::uint64_t ObserveItemsRevision() const;

  std::uint64_t ObserveSlotsRevision() const;

  ProgrammaticNavRequest ObserveNavRequest() const;

  PageRenderBinding RenderBindingForItem(const std::string& item_id) const;

  void NotifySpeedBoostViewEvent(bool active);

private:
  struct LiveSlot {
    std::shared_ptr<PlayerSlotHandle> driver;
    std::vector<std::function<void()>> subscriptions;
    std::function<void()> progress_subscription;
    std::uint64_t bound_epoch = 0;
    std::size_t rendition_index = 0;
    int network_retries = 0;
    bool refreshed_source_once = false;
    bool prewarmed_offscreen = false;
    bool adopted_handoff = false;
    media::MediaPlayerStatus last_status{};
    media::MediaPlaybackProgress last_progress{};
  };

  void EnsureTaskScope();

  void EnsureCacheInitialized();

  std::int64_t NowMs() const noexcept;

  std::shared_ptr<PlayerSlotHandle> EnsureSlotDriver(std::size_t slot_id);

  void AttachSlotSubscriptions(std::size_t slot_id, std::uint64_t epoch);

  void AttachPrimaryProgressSubscription(std::size_t slot_id, std::uint64_t epoch);

  void DetachSlotSubscriptions(std::size_t slot_id);

  void ActivateCurrentPage(bool is_programmatic_jump, std::optional<media::MediaTime> start_override,
                           bool auto_play_request);

  void ApplyInterceptDecision(std::size_t index, std::uint64_t ticket_id, PlayInterceptDecision decision,
                              std::optional<media::MediaTime> start_override);

  void ReconcilePoolWindow(std::optional<media::MediaTime> primary_start_override);

  void PrepareSlotForItem(std::size_t slot_id, std::uint64_t epoch, std::size_t item_index,
                          core::PoolSlotRole target_role, std::optional<media::MediaTime> start_override);

  void SchedulePrefetch();

  void CancelActivePrefetch();

  void OnSlotStatus(std::size_t slot_id, std::uint64_t epoch, const media::MediaPlayerStatus& status);

  void OnSlotProgress(std::size_t slot_id, std::uint64_t epoch, const media::MediaPlaybackProgress& progress);

  void OnSlotFirstFrame(std::size_t slot_id, std::uint64_t epoch);

  void OnSlotEnded(std::size_t slot_id, std::uint64_t epoch);

  void OnSlotError(std::size_t slot_id, std::uint64_t epoch, const media::MediaError& error);

  void ApplyEffectivePlaybackPolicy();

  void SyncPrimarySnapshotFromSlot();

  void PublishSnapshot();

  void PublishProgress(const VideoFeedProgress& progress);

  void BumpSlotsRevision();

  void EmitSummaryIfActive(core::PolicyExitReason reason, std::optional<media::MediaError> fatal_error = std::nullopt);

  void MaybeRequestLoadMore(std::size_t index);

  void RememberSlotProgress(std::size_t slot_id);

  std::optional<std::size_t> ActivePrimarySlotId() const noexcept;

  std::vector<core::PolicyItemDescriptor> BuildPolicyDescriptors() const;

  std::vector<core::PrefetchItemInfo> BuildPrefetchInfos() const;

  void PostToUiThread(std::function<void()> callback);

  VideoFeedEngineOptions options_;
  std::optional<media::MediaCache> cache_;
  bool cache_checked_ = false;
  std::optional<TaskScope> tasks_;
  bool closed_ = false;
  int mounted_view_count_ = 0;
  bool prewarm_requested_ = false;

  std::vector<FeedItem> items_;
  std::unordered_map<std::string, std::size_t> id_to_index_;
  std::size_t current_index_ = 0;
  std::size_t last_load_more_total_ = 0;

  core::PoolAllocator pool_allocator_;
  core::WindowPlanner window_planner_;
  core::PrefetchPlanner prefetch_planner_;
  core::ProgressMemory progress_memory_;
  core::QoeMachine qoe_machine_;

  std::vector<LiveSlot> live_slots_;
  std::shared_ptr<PrefetchHandle> active_prefetch_;
  std::string active_prefetch_key_;

  double volume_ = 1.0;
  bool muted_ = false;
  double base_playback_rate_ = 1.0;
  bool is_speed_boosting_ = false;
  double boost_playback_rate_ = 2.0;
  bool is_scrubbing_ = false;
  std::optional<media::MediaTime> scrub_preview_;
  std::int64_t last_fast_seek_ms_ = 0;
  bool reverse_drag_preempt_ = false;
  bool defer_neighbor_prewarm_ = false;
  int active_hold_count_ = 0;

  std::uint64_t next_intercept_ticket_ = 0;
  std::optional<std::uint64_t> active_intercept_ticket_;
  std::optional<std::string> intercept_reason_code_;
  std::optional<std::string> pending_trial_reason_code_;
  bool intercepted_blocked_ = false;
  bool intercepted_pending_ = false;

  TaskHandle settle_debounce_task_;
  TaskHandle retry_task_;
  TaskHandle background_trim_task_;
  TaskHandle source_resolve_task_;

  void EnsureObservedStates() const noexcept;

  VideoFeedSnapshot snapshot_;
  VideoFeedProgress progress_;
  Size viewport_size_{};
  std::uint64_t items_revision_ = 0;
  std::uint64_t slots_revision_ = 0;
  ProgrammaticNavRequest nav_request_{};
  mutable State<VideoFeedSnapshot> observed_snapshot_;
  mutable State<VideoFeedProgress> observed_progress_;
  mutable State<Size> observed_viewport_size_;
  mutable State<std::uint64_t> observed_items_revision_;
  mutable State<std::uint64_t> observed_slots_revision_;
  mutable State<ProgrammaticNavRequest> observed_nav_request_;

  std::uint64_t next_subscription_id_ = 0;
  std::map<std::uint64_t, std::function<void(const VideoFeedSnapshot&)>> snapshot_handlers_;
  std::map<std::uint64_t, std::function<void(const VideoFeedProgress&)>> progress_handlers_;
  std::map<std::uint64_t, std::function<void(const TtffReport&)>> first_frame_handlers_;
  std::map<std::uint64_t, std::function<void(const StallReport&)>> stall_handlers_;
  std::map<std::uint64_t, std::function<void(const PlaybackSummaryReport&)>> summary_handlers_;

  std::function<bool(std::size_t, std::size_t)> view_before_page_change_;
  std::function<void(const PageChangedEvent&)> view_page_changed_;
  std::function<void(std::size_t)> view_page_settled_;
  std::function<void(const SpeedBoostEvent&)> view_speed_boost_;
  std::function<void(std::size_t, const std::string&)> view_trial_limit_;
  std::function<void(const LoadMoreRequestedEvent&)> view_load_more_;
  std::function<void(const TtffReport&)> view_first_frame_;
  std::function<void(const StallReport&)> view_stall_;
  std::function<void(const PlaybackSummaryReport&)> view_summary_;
};

} // namespace huxerui::videofeed::detail
