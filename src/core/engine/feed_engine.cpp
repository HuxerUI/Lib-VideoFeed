#include "core/engine/feed_engine.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "core/engine/runtime_service.h"

namespace huxerui::videofeed::detail {

namespace {

PrewarmHitKind ConvertHitKind(core::PolicyPrewarmHitKind kind) noexcept {
  switch (kind) {
    case core::PolicyPrewarmHitKind::ColdMiss:
      return PrewarmHitKind::ColdMiss;
    case core::PolicyPrewarmHitKind::DiskCacheHit:
      return PrewarmHitKind::DiskCacheHit;
    case core::PolicyPrewarmHitKind::PrewarmInFlight:
      return PrewarmHitKind::PrewarmInFlight;
    case core::PolicyPrewarmHitKind::WarmFirstFrameHit:
      return PrewarmHitKind::WarmFirstFrameHit;
    case core::PolicyPrewarmHitKind::CrossRouteHandoff:
      return PrewarmHitKind::CrossRouteHandoff;
  }
  return PrewarmHitKind::ColdMiss;
}

SessionExitReason ConvertExitReason(core::PolicyExitReason reason) noexcept {
  switch (reason) {
    case core::PolicyExitReason::SwipedNext:
      return SessionExitReason::SwipedNext;
    case core::PolicyExitReason::SwipedPrevious:
      return SessionExitReason::SwipedPrevious;
    case core::PolicyExitReason::ProgrammaticJump:
      return SessionExitReason::ProgrammaticJump;
    case core::PolicyExitReason::AutoAdvancedOnEnd:
      return SessionExitReason::AutoAdvancedOnEnd;
    case core::PolicyExitReason::TransferredViaHandoff:
      return SessionExitReason::TransferredViaHandoff;
    case core::PolicyExitReason::BlockedByInterceptor:
      return SessionExitReason::BlockedByInterceptor;
    case core::PolicyExitReason::DatasetReplaced:
      return SessionExitReason::DatasetReplaced;
    case core::PolicyExitReason::ClosedOrUnmounted:
      return SessionExitReason::ClosedOrUnmounted;
    case core::PolicyExitReason::FatalError:
      return SessionExitReason::FatalError;
  }
  return SessionExitReason::SwipedNext;
}

double ComputeBufferedRatio(const media::MediaPlaybackProgress& progress,
                            std::optional<media::MediaTime> fallback_duration) noexcept {
  const auto duration = progress.duration.has_value() ? progress.duration : fallback_duration;
  if (!duration.has_value() || duration->count() <= 0.0 || !progress.buffered_ranges.has_value() ||
      progress.buffered_ranges->empty()) {
    return 0.0;
  }
  double max_end = 0.0;
  for (const auto& range : *progress.buffered_ranges) {
    if (range.end.count() > max_end) {
      max_end = range.end.count();
    }
  }
  return std::clamp(max_end / duration->count(), 0.0, 1.0);
}

void ValidateItems(std::span<const FeedItem> items, bool allow_duplicates = false) {
  std::unordered_set<std::string> seen;
  seen.reserve(items.size());
  for (const auto& item : items) {
    if (item.id.empty()) {
      throw std::invalid_argument("HuxerUI VideoFeed item id must not be empty");
    }
    if (!allow_duplicates && !seen.insert(item.id).second) {
      throw std::invalid_argument("HuxerUI VideoFeed item ids must be unique");
    }
    if (const auto* video = item.Video()) {
      if (video->renditions.empty()) {
        throw std::invalid_argument("HuxerUI VideoFeed video item must provide at least one rendition");
      }
      if (!std::isfinite(video->initial_position.count()) || video->initial_position.count() < 0.0) {
        throw std::invalid_argument("HuxerUI VideoFeed initial_position must be finite and nonnegative");
      }
    }
  }
}

} // namespace

} // namespace huxerui::videofeed::detail

namespace huxerui::videofeed {

struct PlaybackLease::Impl {
  std::shared_ptr<detail::PlayerSlotHandle> driver;
  std::string item_id;
  bool first_frame_rendered = false;
  media::MediaPlayerStatus last_status{};
  media::MediaPlaybackProgress last_progress{};

  ~Impl() {
    if (driver) {
      driver->Close();
    }
  }
};

PlaybackLease::PlaybackLease() noexcept = default;
PlaybackLease::PlaybackLease(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

PlaybackLease::PlaybackLease(PlaybackLease&&) noexcept = default;
PlaybackLease& PlaybackLease::operator=(PlaybackLease&&) noexcept = default;
PlaybackLease::~PlaybackLease() = default;

bool PlaybackLease::HasPlayer() const noexcept {
  return impl_ && impl_->driver && impl_->driver->IsOpen();
}

const std::string& PlaybackLease::ItemId() const noexcept {
  static const std::string kEmpty;
  return impl_ ? impl_->item_id : kEmpty;
}

media::MediaPlayer PlaybackLease::Player() const noexcept {
  if (!impl_ || !impl_->driver) {
    return {};
  }
  if (auto native = impl_->driver->NativePlayer()) {
    return *native;
  }
  return {};
}

void PlaybackLease::Release() noexcept {
  impl_.reset();
}

} // namespace huxerui::videofeed

namespace huxerui::videofeed::detail {

FeedEngine::FeedEngine(VideoFeedEngineOptions options)
    : options_(std::move(options)),
      cache_(options_.cache),
      pool_allocator_(options_.player_pool_size),
      prefetch_planner_(core::PrefetchPlannerConfig{
          .max_ahead = options_.max_prefetch_ahead,
          .default_head_bytes = options_.prefetch_max_bytes,
      }),
      muted_(options_.initial_muted) {
  if (options_.player_pool_size == 0 || options_.player_pool_size > 3) {
    throw std::invalid_argument("HuxerUI VideoFeed player_pool_size must be in [1, 3]");
  }
  if (options_.max_prefetch_ahead > 0 && options_.prefetch_max_bytes == 0) {
    throw std::invalid_argument("HuxerUI VideoFeed prefetch_max_bytes must be strictly positive");
  }
  live_slots_.resize(pool_allocator_.MaxSlots());
  snapshot_.muted = muted_;
  snapshot_.volume = volume_;
  snapshot_.base_playback_rate = base_playback_rate_;
  snapshot_.effective_playback_rate = base_playback_rate_;
  EnsureObservedStates();
}

void FeedEngine::EnsureObservedStates() const noexcept {
  if (observed_snapshot_.IsValid()) {
    return;
  }
  try {
    observed_snapshot_ = State<VideoFeedSnapshot>(snapshot_);
    observed_progress_ = State<VideoFeedProgress>(progress_);
    observed_viewport_size_ = State<Size>(viewport_size_);
    observed_items_revision_ = State<std::uint64_t>(items_revision_);
    observed_slots_revision_ = State<std::uint64_t>(slots_revision_);
    observed_nav_request_ = State<ProgrammaticNavRequest>(nav_request_);
  } catch (...) {
  }
}

FeedEngine::~FeedEngine() {
  Close();
}

void FeedEngine::EnsureTaskScope() {
  if (tasks_.has_value()) {
    return;
  }
  try {
    tasks_ = UseApplicationTaskScope();
  } catch (...) {
  }
}

void FeedEngine::EnsureCacheInitialized() {
  if (cache_checked_) {
    return;
  }
  cache_checked_ = true;
  if (cache_.has_value() && cache_->IsValid()) {
    return;
  }
  if (auto service = TryGetRuntimeService()) {
    cache_ = service->DefaultMediaCache();
  }
}

std::int64_t FeedEngine::NowMs() const noexcept {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void FeedEngine::PostToUiThread(std::function<void()> callback) {
  if (!callback) {
    return;
  }
  EnsureTaskScope();
  if (tasks_.has_value()) {
    tasks_->Post(std::move(callback));
  } else {
    callback();
  }
}

void FeedEngine::Close() noexcept {
  if (closed_) {
    return;
  }
  closed_ = true;
  settle_debounce_task_.Cancel();
  retry_task_.Cancel();
  background_trim_task_.Cancel();
  source_resolve_task_.Cancel();
  CancelActivePrefetch();
  try {
    EmitSummaryIfActive(core::PolicyExitReason::ClosedOrUnmounted);
  } catch (...) {
  }
  for (std::size_t i = 0; i < live_slots_.size(); ++i) {
    DetachSlotSubscriptions(i);
    if (live_slots_[i].driver) {
      live_slots_[i].driver->Close();
      live_slots_[i].driver.reset();
    }
  }
  pool_allocator_.ResetAll();
  snapshot_.phase = FeedPlaybackPhase::Empty;
  snapshot_.first_frame_rendered = false;
  snapshot_.is_speed_boosting = false;
  snapshot_.is_scrubbing = false;
  try {
    PublishSnapshot();
    BumpSlotsRevision();
  } catch (...) {
  }
}

void FeedEngine::SetItems(std::vector<FeedItem> items, std::size_t initial_index) {
  if (closed_) {
    return;
  }
  ValidateItems(items);

  const std::string previous_active_id =
      (current_index_ < items_.size()) ? items_[current_index_].id : std::string{};

  items_ = std::move(items);
  id_to_index_.clear();
  id_to_index_.reserve(items_.size());
  for (std::size_t i = 0; i < items_.size(); ++i) {
    id_to_index_.emplace(items_[i].id, i);
  }
  last_load_more_total_ = 0;

  if (items_.empty()) {
    EmitSummaryIfActive(core::PolicyExitReason::DatasetReplaced);
    CancelActivePrefetch();
    for (std::size_t i = 0; i < live_slots_.size(); ++i) {
      if (live_slots_[i].driver) {
        live_slots_[i].driver->Clear();
      }
    }
    pool_allocator_.ResetAll();
    current_index_ = 0;
    snapshot_.current_index = 0;
    snapshot_.item_count = 0;
    snapshot_.current_item_id.clear();
    snapshot_.phase = FeedPlaybackPhase::Empty;
    snapshot_.first_frame_rendered = false;
    snapshot_.error.reset();
    ++items_revision_;
    if (observed_items_revision_.IsValid()) {
      observed_items_revision_ = items_revision_;
    }
    PublishSnapshot();
    BumpSlotsRevision();
    return;
  }

  const std::size_t target_index = std::min(initial_index, items_.size() - 1);
  const bool same_active_item = !previous_active_id.empty() && items_[target_index].id == previous_active_id;

  current_index_ = target_index;
  snapshot_.current_index = current_index_;
  snapshot_.item_count = items_.size();
  snapshot_.current_item_id = items_[current_index_].id;

  ++items_revision_;
  if (observed_items_revision_.IsValid()) {
    observed_items_revision_ = items_revision_;
  }
  nav_request_.serial += 1;
  nav_request_.target_index = current_index_;
  nav_request_.animate = false;
  if (observed_nav_request_.IsValid()) {
    observed_nav_request_ = nav_request_;
  }

  if (!same_active_item) {
    EmitSummaryIfActive(core::PolicyExitReason::DatasetReplaced);
    CancelActivePrefetch();
    window_planner_.ResetFastScrub();
    if (mounted_view_count_ > 0 || prewarm_requested_) {
      ActivateCurrentPage(true, std::nullopt, true);
    } else {
      snapshot_.phase = items_[current_index_].IsVideo() ? FeedPlaybackPhase::Preparing
                                                         : FeedPlaybackPhase::NonVideoCard;
      snapshot_.first_frame_rendered = false;
      PublishSnapshot();
    }
  } else {
    PublishSnapshot();
    if (mounted_view_count_ > 0 || prewarm_requested_) {
      ReconcilePoolWindow(std::nullopt);
      SchedulePrefetch();
    }
  }
}

void FeedEngine::AppendItems(std::span<const FeedItem> more_items) {
  if (closed_ || more_items.empty()) {
    return;
  }
  ValidateItems(more_items, true);

  bool appended_any = false;
  for (const auto& item : more_items) {
    if (id_to_index_.contains(item.id)) {
      continue;
    }
    const std::size_t new_index = items_.size();
    id_to_index_.emplace(item.id, new_index);
    items_.push_back(item);
    appended_any = true;
  }
  if (!appended_any) {
    return;
  }

  snapshot_.item_count = items_.size();
  ++items_revision_;
  if (observed_items_revision_.IsValid()) {
    observed_items_revision_ = items_revision_;
  }
  PublishSnapshot();

  if (mounted_view_count_ > 0 || prewarm_requested_) {
    ReconcilePoolWindow(std::nullopt);
    SchedulePrefetch();
  }
}

std::vector<FeedItem> FeedEngine::Items() const {
  return items_;
}

void FeedEngine::Prewarm() {
  if (closed_ || items_.empty()) {
    return;
  }
  prewarm_requested_ = true;
  EnsureTaskScope();
  EnsureCacheInitialized();
  if (mounted_view_count_ == 0) {
    window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::RouteInactive));
  }
  ActivateCurrentPage(true, std::nullopt, false);
}

VideoFeedSnapshot FeedEngine::Snapshot() const {
  EnsureObservedStates();
  if (!observed_snapshot_.IsValid()) {
    return snapshot_;
  }
  VideoFeedSnapshot value = observed_snapshot_;
  return value;
}

VideoFeedProgress FeedEngine::Progress() const {
  EnsureObservedStates();
  if (!observed_progress_.IsValid()) {
    return progress_;
  }
  VideoFeedProgress value = observed_progress_;
  return value;
}

Size FeedEngine::ViewportSize() const {
  EnsureObservedStates();
  if (!observed_viewport_size_.IsValid()) {
    return viewport_size_;
  }
  Size value = observed_viewport_size_;
  return value;
}

void FeedEngine::SetViewportSize(Size size) {
  if (closed_ || !std::isfinite(size.width) || !std::isfinite(size.height) || size.width <= 0.0F ||
      size.height <= 0.0F) {
    return;
  }
  if (std::abs(size.width - viewport_size_.width) < 0.5F && std::abs(size.height - viewport_size_.height) < 0.5F) {
    return;
  }
  viewport_size_ = size;
  EnsureObservedStates();
  if (observed_viewport_size_.IsValid()) {
    observed_viewport_size_ = viewport_size_;
  }
}

media::MediaTime FeedEngine::EstimatedPosition() const {
  if (is_scrubbing_ && scrub_preview_.has_value()) {
    return *scrub_preview_;
  }
  if (auto slot_id = ActivePrimarySlotId(); slot_id && live_slots_[*slot_id].driver) {
    return live_slots_[*slot_id].driver->EstimatedPosition();
  }
  return progress_.position;
}

std::optional<media::MediaPlayer> FeedEngine::ActivePlayer() const {
  if (auto slot_id = ActivePrimarySlotId(); slot_id && live_slots_[*slot_id].driver) {
    return live_slots_[*slot_id].driver->NativePlayer();
  }
  return std::nullopt;
}

std::optional<media::MediaCache> FeedEngine::Cache() {
  EnsureCacheInitialized();
  return cache_;
}

bool FeedEngine::Play() {
  if (closed_ || items_.empty() || !items_[current_index_].IsVideo() || intercepted_blocked_ || intercepted_pending_) {
    return false;
  }
  window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual));
  window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::PlatformInterrupted));
  ApplyEffectivePlaybackPolicy();
  return true;
}

bool FeedEngine::Pause() {
  if (closed_ || items_.empty() || !items_[current_index_].IsVideo()) {
    return false;
  }
  window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual));
  ApplyEffectivePlaybackPolicy();
  return true;
}

bool FeedEngine::TogglePlayPause() {
  if (closed_ || items_.empty() || !items_[current_index_].IsVideo() || intercepted_blocked_ || intercepted_pending_) {
    return false;
  }
  if (window_planner_.HasPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual))) {
    return Play();
  }
  return Pause();
}

bool FeedEngine::ReplayCurrent() {
  if (closed_ || items_.empty() || !items_[current_index_].IsVideo() || intercepted_blocked_ || intercepted_pending_) {
    return false;
  }
  auto slot_id = ActivePrimarySlotId();
  if (!slot_id || !live_slots_[*slot_id].driver) {
    return false;
  }
  window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual));
  live_slots_[*slot_id].driver->SeekTo(media::MediaTime{0.0}, media::MediaSeekMode::Exact);
  ApplyEffectivePlaybackPolicy();
  return true;
}

bool FeedEngine::RetryCurrent() {
  if (closed_ || items_.empty() || !items_[current_index_].IsVideo()) {
    return false;
  }
  retry_task_.Cancel();
  std::optional<media::MediaTime> resume_pos;
  if (progress_.position.count() > 0.5) {
    resume_pos = progress_.position;
  }
  if (auto slot_id = ActivePrimarySlotId()) {
    live_slots_[*slot_id].network_retries = 0;
    live_slots_[*slot_id].refreshed_source_once = false;
  }
  ActivateCurrentPage(true, resume_pos, true);
  return true;
}

bool FeedEngine::SeekTo(media::MediaTime position, media::MediaSeekMode mode) {
  if (!std::isfinite(position.count()) || position.count() < 0.0) {
    throw std::invalid_argument("HuxerUI VideoFeed seek position must be finite and nonnegative");
  }
  if (closed_ || items_.empty() || !items_[current_index_].IsVideo()) {
    return false;
  }
  auto slot_id = ActivePrimarySlotId();
  if (!slot_id || !live_slots_[*slot_id].driver) {
    return false;
  }
  qoe_machine_.SetSeeking(true, NowMs());
  return live_slots_[*slot_id].driver->SeekTo(position, mode);
}

bool FeedEngine::SetMuted(bool muted) {
  if (closed_) {
    return false;
  }
  muted_ = muted;
  for (auto& slot : live_slots_) {
    if (slot.driver && slot.driver->IsOpen()) {
      slot.driver->SetMuted(muted_);
    }
  }
  snapshot_.muted = muted_;
  PublishSnapshot();
  return true;
}

bool FeedEngine::SetVolume(double volume) {
  if (!std::isfinite(volume) || volume < 0.0 || volume > 1.0) {
    throw std::invalid_argument("HuxerUI VideoFeed volume must be finite and in [0, 1]");
  }
  if (closed_) {
    return false;
  }
  volume_ = volume;
  for (auto& slot : live_slots_) {
    if (slot.driver && slot.driver->IsOpen()) {
      slot.driver->SetVolume(volume_);
    }
  }
  snapshot_.volume = volume_;
  PublishSnapshot();
  return true;
}

bool FeedEngine::SetPlaybackRate(double rate) {
  if (!std::isfinite(rate) || rate <= 0.0 || rate > 4.0) {
    throw std::invalid_argument("HuxerUI VideoFeed playback rate must be finite and in (0, 4]");
  }
  if (closed_) {
    return false;
  }
  base_playback_rate_ = rate;
  const double effective = is_speed_boosting_ ? boost_playback_rate_ : base_playback_rate_;
  if (auto slot_id = ActivePrimarySlotId(); slot_id && live_slots_[*slot_id].driver) {
    live_slots_[*slot_id].driver->SetPlaybackRate(effective);
  }
  snapshot_.base_playback_rate = base_playback_rate_;
  snapshot_.effective_playback_rate = effective;
  PublishSnapshot();
  return true;
}

bool FeedEngine::JumpTo(std::size_t index, JumpOptions options) {
  if (closed_ || index >= items_.size()) {
    return false;
  }
  if (index != current_index_ && !CanChangePage(current_index_, index)) {
    return false;
  }
  const std::size_t previous = current_index_;
  if (auto old_primary = ActivePrimarySlotId()) {
    RememberSlotProgress(*old_primary);
  }
  if (previous != index || options.start_position.has_value()) {
    EmitSummaryIfActive(core::PolicyExitReason::ProgrammaticJump);
  }
  CancelActivePrefetch();
  settle_debounce_task_.Cancel();
  retry_task_.Cancel();

  current_index_ = index;
  if (options.auto_play) {
    window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual));
  }
  window_planner_.OnPageChanged(previous, index, NowMs(), true, false);

  nav_request_.serial += 1;
  nav_request_.target_index = index;
  nav_request_.animate = options.animate && (previous != index);
  if (observed_nav_request_.IsValid()) {
    observed_nav_request_ = nav_request_;
  }

  if (view_page_changed_ && previous != index) {
    view_page_changed_({previous, index, items_[index].id, true});
  }
  MaybeRequestLoadMore(index);
  ActivateCurrentPage(true, options.start_position, options.auto_play);
  return true;
}

bool FeedEngine::JumpToItem(std::string_view item_id, JumpOptions options) {
  auto found = id_to_index_.find(std::string(item_id));
  if (found == id_to_index_.end()) {
    return false;
  }
  return JumpTo(found->second, options);
}

bool FeedEngine::NextPage(bool animate) {
  if (closed_ || items_.empty() || current_index_ + 1 >= items_.size()) {
    return false;
  }
  return JumpTo(current_index_ + 1, {.animate = animate, .auto_play = true});
}

bool FeedEngine::PreviousPage(bool animate) {
  if (closed_ || items_.empty() || current_index_ == 0) {
    return false;
  }
  return JumpTo(current_index_ - 1, {.animate = animate, .auto_play = true});
}

PlaybackHold FeedEngine::AcquirePlaybackHold() {
  if (closed_) {
    return {};
  }
  ++active_hold_count_;
  window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::OverlayHold));
  ApplyEffectivePlaybackPolicy();

  std::weak_ptr<FeedEngine> weak = shared_from_this();
  return PlaybackHold([weak] {
    if (auto self = weak.lock(); self && !self->closed_) {
      if (self->active_hold_count_ > 0) {
        --self->active_hold_count_;
      }
      if (self->active_hold_count_ == 0) {
        self->window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::OverlayHold));
        self->ApplyEffectivePlaybackPolicy();
      }
    }
  });
}

bool FeedEngine::ResolveInterception(std::uint64_t ticket_id, PlayInterceptDecision decision) {
  if (closed_ || !active_intercept_ticket_.has_value() || *active_intercept_ticket_ != ticket_id ||
      current_index_ >= items_.size()) {
    return false;
  }
  ApplyInterceptDecision(current_index_, ticket_id, std::move(decision), std::nullopt);
  return true;
}

PlaybackLease FeedEngine::CheckoutActivePlayback() {
  if (closed_ || current_index_ >= items_.size()) {
    return {};
  }
  auto slot_id = ActivePrimarySlotId();
  if (!slot_id || !live_slots_[*slot_id].driver || !live_slots_[*slot_id].driver->IsOpen()) {
    return {};
  }

  EmitSummaryIfActive(core::PolicyExitReason::TransferredViaHandoff);
  CancelActivePrefetch();

  auto impl = std::make_unique<PlaybackLease::Impl>();
  impl->driver = std::move(live_slots_[*slot_id].driver);
  impl->item_id = items_[current_index_].id;
  impl->last_status = impl->driver->Status();
  impl->last_progress = impl->driver->Progress();
  impl->first_frame_rendered = impl->last_status.first_frame_rendered;

  DetachSlotSubscriptions(*slot_id);
  live_slots_[*slot_id] = LiveSlot{};
  pool_allocator_.CheckoutPrimarySlot();
  BumpSlotsRevision();
  PublishSnapshot();
  return PlaybackLease(std::move(impl));
}

bool FeedEngine::AdoptPlayback(PlaybackLease lease, std::size_t target_index) {
  if (closed_ || !lease.HasPlayer() || target_index >= items_.size() || !items_[target_index].IsVideo()) {
    return false;
  }
  EnsureTaskScope();
  EnsureCacheInitialized();
  EmitSummaryIfActive(core::PolicyExitReason::ProgrammaticJump);
  CancelActivePrefetch();
  settle_debounce_task_.Cancel();

  const std::size_t previous = current_index_;
  current_index_ = target_index;
  const std::int64_t now_ms = NowMs();

  // Pause any previous primary slot before adopting the incoming live session.
  if (auto old_primary = ActivePrimarySlotId(); old_primary && live_slots_[*old_primary].driver) {
    live_slots_[*old_primary].driver->Pause();
  }

  const bool already_rendered = lease.impl_->first_frame_rendered;
  const std::size_t slot_id =
      pool_allocator_.AdoptPrimarySlot(items_[target_index].id, target_index, already_rendered, now_ms);

  // Close whatever driver previously sat in target slot before adopting the new one.
  DetachSlotSubscriptions(slot_id);
  if (live_slots_[slot_id].driver) {
    live_slots_[slot_id].driver->Close();
  }

  const auto* slot_rec = pool_allocator_.FindSlotById(slot_id);
  live_slots_[slot_id] = LiveSlot{};
  live_slots_[slot_id].driver = std::move(lease.impl_->driver);
  live_slots_[slot_id].bound_epoch = slot_rec->lease_epoch;
  live_slots_[slot_id].last_status = lease.impl_->last_status;
  live_slots_[slot_id].last_progress = lease.impl_->last_progress;
  live_slots_[slot_id].prewarmed_offscreen = already_rendered;
  live_slots_[slot_id].adopted_handoff = true;
  lease.impl_.reset();

  AttachSlotSubscriptions(slot_id, slot_rec->lease_epoch);
  AttachPrimaryProgressSubscription(slot_id, slot_rec->lease_epoch);

  const auto* video = items_[target_index].Video();
  const auto duration_hint = video->duration_hint
                                 ? std::optional<double>(video->duration_hint->count())
                                 : (live_slots_[slot_id].last_status.duration
                                        ? std::optional<double>(live_slots_[slot_id].last_status.duration->count())
                                        : std::nullopt);
  qoe_machine_.BeginSession(target_index, items_[target_index].id, now_ms,
                            core::PolicyPrewarmHitKind::CrossRouteHandoff, now_ms, duration_hint);

  nav_request_.serial += 1;
  nav_request_.target_index = target_index;
  nav_request_.animate = false;
  if (observed_nav_request_.IsValid()) {
    observed_nav_request_ = nav_request_;
  }

  intercepted_blocked_ = false;
  intercepted_pending_ = false;
  active_intercept_ticket_.reset();
  intercept_reason_code_.reset();
  window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual));

  if (already_rendered) {
    prefetch_planner_.SetPrimaryFirstFrameLocked(false);
    if (auto ttff = qoe_machine_.MarkFirstFrame(now_ms)) {
      TtffReport report{
          .play_session_id = ttff->play_session_id,
          .index = ttff->index,
          .item_id = ttff->item_id,
          .is_cold_start = ttff->is_cold_start,
          .hit_kind = ConvertHitKind(ttff->hit_kind),
          .user_perceived_ttff = std::chrono::milliseconds(ttff->user_perceived_ttff_ms),
          .player_prepare_duration = std::chrono::milliseconds(ttff->player_prepare_duration_ms),
      };
      for (const auto& [_, fn] : first_frame_handlers_) {
        fn(report);
      }
      if (view_first_frame_) {
        view_first_frame_(report);
      }
    }
  } else {
    prefetch_planner_.SetPrimaryFirstFrameLocked(true);
  }

  ApplyEffectivePlaybackPolicy();
  SyncPrimarySnapshotFromSlot();
  BumpSlotsRevision();

  if (view_page_changed_ && previous != target_index) {
    view_page_changed_({previous, target_index, items_[target_index].id, true});
  }
  ReconcilePoolWindow(std::nullopt);
  SchedulePrefetch();
  return true;
}

FeedSubscription FeedEngine::SubscribeSnapshot(std::function<void(const VideoFeedSnapshot&)> handler) {
  if (!handler) {
    throw std::invalid_argument("HuxerUI VideoFeed snapshot handler must not be empty");
  }
  const std::uint64_t id = ++next_subscription_id_;
  snapshot_handlers_.emplace(id, std::move(handler));
  std::weak_ptr<FeedEngine> weak = shared_from_this();
  return FeedSubscription([weak, id] {
    if (auto self = weak.lock()) {
      self->snapshot_handlers_.erase(id);
    }
  });
}

FeedSubscription FeedEngine::SubscribeProgress(std::function<void(const VideoFeedProgress&)> handler) {
  if (!handler) {
    throw std::invalid_argument("HuxerUI VideoFeed progress handler must not be empty");
  }
  const std::uint64_t id = ++next_subscription_id_;
  progress_handlers_.emplace(id, std::move(handler));
  std::weak_ptr<FeedEngine> weak = shared_from_this();
  return FeedSubscription([weak, id] {
    if (auto self = weak.lock()) {
      self->progress_handlers_.erase(id);
    }
  });
}

FeedSubscription FeedEngine::SubscribeFirstFrame(std::function<void(const TtffReport&)> handler) {
  if (!handler) {
    throw std::invalid_argument("HuxerUI VideoFeed first-frame handler must not be empty");
  }
  const std::uint64_t id = ++next_subscription_id_;
  first_frame_handlers_.emplace(id, std::move(handler));
  std::weak_ptr<FeedEngine> weak = shared_from_this();
  return FeedSubscription([weak, id] {
    if (auto self = weak.lock()) {
      self->first_frame_handlers_.erase(id);
    }
  });
}

FeedSubscription FeedEngine::SubscribeStall(std::function<void(const StallReport&)> handler) {
  if (!handler) {
    throw std::invalid_argument("HuxerUI VideoFeed stall handler must not be empty");
  }
  const std::uint64_t id = ++next_subscription_id_;
  stall_handlers_.emplace(id, std::move(handler));
  std::weak_ptr<FeedEngine> weak = shared_from_this();
  return FeedSubscription([weak, id] {
    if (auto self = weak.lock()) {
      self->stall_handlers_.erase(id);
    }
  });
}

FeedSubscription FeedEngine::SubscribeSummary(std::function<void(const PlaybackSummaryReport&)> handler) {
  if (!handler) {
    throw std::invalid_argument("HuxerUI VideoFeed summary handler must not be empty");
  }
  const std::uint64_t id = ++next_subscription_id_;
  summary_handlers_.emplace(id, std::move(handler));
  std::weak_ptr<FeedEngine> weak = shared_from_this();
  return FeedSubscription([weak, id] {
    if (auto self = weak.lock()) {
      self->summary_handlers_.erase(id);
    }
  });
}

void FeedEngine::AttachView(TaskScope ui_tasks, bool is_active) {
  if (closed_) {
    return;
  }
  if (!tasks_.has_value()) {
    tasks_ = ui_tasks;
    EnsureTaskScope();
  }
  EnsureCacheInitialized();
  ++mounted_view_count_;
  if (is_active) {
    window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::RouteInactive));
  } else {
    window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::RouteInactive));
  }
  if (!items_.empty()) {
    if (!ActivePrimarySlotId().has_value() && !intercepted_blocked_ && !intercepted_pending_) {
      ActivateCurrentPage(true, std::nullopt, true);
    } else {
      ApplyEffectivePlaybackPolicy();
    }
    MaybeRequestLoadMore(current_index_);
  }
}

void FeedEngine::DetachView(bool keep_playing_on_unmount) {
  if (mounted_view_count_ > 0) {
    --mounted_view_count_;
  }
  if (closed_) {
    return;
  }
  if (mounted_view_count_ == 0 && !keep_playing_on_unmount) {
    SetSpeedBoosting(false, base_playback_rate_);
    CancelScrubbing();
    window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::RouteInactive));
    ApplyEffectivePlaybackPolicy();
  }
}

void FeedEngine::SetHostActive(bool is_active) {
  if (closed_) {
    return;
  }
  if (is_active) {
    window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::RouteInactive));
  } else {
    SetSpeedBoosting(false, base_playback_rate_);
    window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::RouteInactive));
  }
  ApplyEffectivePlaybackPolicy();
}

void FeedEngine::SetAppBackground(bool in_background) {
  if (closed_) {
    return;
  }
  if (in_background) {
    SetSpeedBoosting(false, base_playback_rate_);
    window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::AppBackground));
    ApplyEffectivePlaybackPolicy();
    if (options_.trim_pool_on_background) {
      background_trim_task_.Cancel();
      EnsureTaskScope();
      if (tasks_.has_value()) {
        std::weak_ptr<FeedEngine> weak = shared_from_this();
        background_trim_task_ = tasks_->Launch([weak]() -> Task<void> {
          co_await Delay(std::chrono::seconds(5));
          auto self = weak.lock();
          if (!self || self->closed_ ||
              !self->window_planner_.HasPauseBit(static_cast<std::uint32_t>(PauseReason::AppBackground))) {
            co_return;
          }
          self->CancelActivePrefetch();
          const auto trim_actions = self->pool_allocator_.TrimNonPrimarySlots(/*close_players=*/true);
          for (const auto& act : trim_actions) {
            self->DetachSlotSubscriptions(act.slot_id);
            if (self->live_slots_[act.slot_id].driver) {
              self->live_slots_[act.slot_id].driver->Close();
              self->live_slots_[act.slot_id].driver.reset();
            }
          }
          self->BumpSlotsRevision();
        });
      }
    }
  } else {
    background_trim_task_.Cancel();
    window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::AppBackground));
    ApplyEffectivePlaybackPolicy();
    if (!items_.empty() && mounted_view_count_ > 0) {
      ReconcilePoolWindow(std::nullopt);
      SchedulePrefetch();
    }
  }
}

void FeedEngine::SetWindowHidden(bool hidden) {
  if (closed_) {
    return;
  }
  if (hidden) {
    SetSpeedBoosting(false, base_playback_rate_);
    window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::WindowHidden));
  } else {
    window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::WindowHidden));
  }
  ApplyEffectivePlaybackPolicy();
}

void FeedEngine::OnUserTouchDown() {
  if (closed_) {
    return;
  }
  window_planner_.OnTouchDown();
  settle_debounce_task_.Cancel();
}

void FeedEngine::OnUserDragProgress(float normalized_displacement) {
  if (closed_ || items_.empty()) {
    return;
  }
  const int dir = window_planner_.Direction();
  const bool dragging_reverse = (dir > 0 && normalized_displacement < -0.10F) ||
                                (dir < 0 && normalized_displacement > 0.10F);
  if (dragging_reverse != reverse_drag_preempt_) {
    reverse_drag_preempt_ = dragging_reverse;
    if (reverse_drag_preempt_) {
      SchedulePrefetch();
    }
  }
}

void FeedEngine::OnUserPageChanged(std::size_t new_index, bool is_programmatic_jump) {
  if (closed_ || new_index >= items_.size() || new_index == current_index_) {
    return;
  }
  const std::size_t previous = current_index_;
  if (auto old_primary = ActivePrimarySlotId()) {
    RememberSlotProgress(*old_primary);
  }
  const core::PolicyExitReason exit_reason =
      is_programmatic_jump
          ? core::PolicyExitReason::ProgrammaticJump
          : (new_index > previous ? core::PolicyExitReason::SwipedNext : core::PolicyExitReason::SwipedPrevious);
  EmitSummaryIfActive(exit_reason);

  SetSpeedBoosting(false, base_playback_rate_);
  CancelScrubbing();
  retry_task_.Cancel();
  reverse_drag_preempt_ = false;

  current_index_ = new_index;
  window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual));

  const auto* existing_slot = pool_allocator_.FindSlotByItem(items_[new_index].id);
  const bool already_warm = existing_slot != nullptr && existing_slot->first_frame_rendered && !existing_slot->failed;

  const core::CommitMode commit =
      window_planner_.OnPageChanged(previous, new_index, NowMs(), is_programmatic_jump, already_warm);

  if (view_page_changed_) {
    view_page_changed_({previous, new_index, items_[new_index].id, is_programmatic_jump});
  }
  MaybeRequestLoadMore(new_index);

  if (commit == core::CommitMode::DeferFastScrub) {
    CancelActivePrefetch();
    if (auto old_primary = ActivePrimarySlotId(); old_primary && live_slots_[*old_primary].driver) {
      live_slots_[*old_primary].driver->Pause();
    }
    snapshot_.current_index = current_index_;
    snapshot_.current_item_id = items_[current_index_].id;
    snapshot_.phase = items_[current_index_].IsVideo() ? FeedPlaybackPhase::Preparing
                                                       : FeedPlaybackPhase::NonVideoCard;
    snapshot_.first_frame_rendered = false;
    snapshot_.error.reset();
    PublishSnapshot();
    return;
  }

  // While a direct user swipe is animating to settle (220ms), promote & play the target immediately but defer
  // creating/preparing the next neighbor MediaPlayer until OnUserPageSettled() so the snap animation stays jank-free.
  defer_neighbor_prewarm_ = !is_programmatic_jump;
  ActivateCurrentPage(is_programmatic_jump, std::nullopt, true);
}

void FeedEngine::OnUserPageSettled(std::size_t index) {
  if (closed_) {
    return;
  }
  const bool had_deferred_neighbors = defer_neighbor_prewarm_;
  defer_neighbor_prewarm_ = false;
  if (view_page_settled_) {
    view_page_settled_(index);
  }
  if (!window_planner_.OnPageSettled(index, NowMs())) {
    if (had_deferred_neighbors && !items_.empty()) {
      ReconcilePoolWindow(std::nullopt);
      SchedulePrefetch();
    }
    return;
  }
  settle_debounce_task_.Cancel();
  EnsureTaskScope();
  if (!tasks_.has_value()) {
    if (auto committed = window_planner_.OnDebounceExpired(); committed && *committed < items_.size()) {
      current_index_ = *committed;
      ActivateCurrentPage(false, std::nullopt, true);
    }
    return;
  }

  const auto delay = std::chrono::milliseconds(window_planner_.SettleDebounceMs());
  std::weak_ptr<FeedEngine> weak = shared_from_this();
  settle_debounce_task_ = tasks_->Launch([weak, delay]() -> Task<void> {
    co_await Delay(delay);
    auto self = weak.lock();
    if (!self || self->closed_) {
      co_return;
    }
    if (auto committed = self->window_planner_.OnDebounceExpired(); committed && *committed < self->items_.size()) {
      self->current_index_ = *committed;
      self->ActivateCurrentPage(false, std::nullopt, true);
    }
  });
}

void FeedEngine::SetSpeedBoosting(bool active, double boost_rate) {
  if (closed_) {
    return;
  }
  const bool next_active = active && !items_.empty() && items_[current_index_].IsVideo() &&
                           !intercepted_blocked_ && !intercepted_pending_;
  if (is_speed_boosting_ == next_active) {
    return;
  }
  is_speed_boosting_ = next_active;
  boost_playback_rate_ = std::clamp(boost_rate, 0.25, 4.0);
  const double effective = is_speed_boosting_ ? boost_playback_rate_ : base_playback_rate_;
  if (auto slot_id = ActivePrimarySlotId(); slot_id && live_slots_[*slot_id].driver) {
    live_slots_[*slot_id].driver->SetPlaybackRate(effective);
  }
  snapshot_.is_speed_boosting = is_speed_boosting_;
  snapshot_.effective_playback_rate = effective;
  PublishSnapshot();
  NotifySpeedBoostViewEvent(is_speed_boosting_);
}

void FeedEngine::NotifySpeedBoostViewEvent(bool active) {
  if (view_speed_boost_ && current_index_ < items_.size()) {
    view_speed_boost_({current_index_, items_[current_index_].id, active, snapshot_.effective_playback_rate});
  }
}

void FeedEngine::BeginScrubbing() {
  if (closed_ || items_.empty() || !items_[current_index_].IsVideo()) {
    return;
  }
  is_scrubbing_ = true;
  scrub_preview_ = EstimatedPosition();
  snapshot_.is_scrubbing = true;
  PublishSnapshot();
  VideoFeedProgress prog = progress_;
  prog.scrub_preview_position = scrub_preview_;
  PublishProgress(prog);
}

void FeedEngine::UpdateScrubPreview(media::MediaTime preview_position, SeekScrubPolicy policy) {
  if (closed_ || !is_scrubbing_) {
    return;
  }
  scrub_preview_ = media::MediaTime{std::max(0.0, preview_position.count())};
  VideoFeedProgress prog = progress_;
  prog.scrub_preview_position = scrub_preview_;
  PublishProgress(prog);

  if (policy == SeekScrubPolicy::LiveFastSeekThenExact) {
    const std::int64_t now = NowMs();
    if (now - last_fast_seek_ms_ >= 90) {
      last_fast_seek_ms_ = now;
      SeekTo(*scrub_preview_, media::MediaSeekMode::Fast);
    }
  }
}

void FeedEngine::CommitScrubbing(media::MediaTime final_position) {
  if (closed_ || !is_scrubbing_) {
    return;
  }
  is_scrubbing_ = false;
  scrub_preview_.reset();
  snapshot_.is_scrubbing = false;
  PublishSnapshot();

  const media::MediaTime clamped{std::max(0.0, final_position.count())};
  SeekTo(clamped, media::MediaSeekMode::Exact);
  VideoFeedProgress prog = progress_;
  prog.position = clamped;
  prog.scrub_preview_position.reset();
  PublishProgress(prog);
}

void FeedEngine::CancelScrubbing() {
  if (!is_scrubbing_) {
    return;
  }
  is_scrubbing_ = false;
  scrub_preview_.reset();
  snapshot_.is_scrubbing = false;
  PublishSnapshot();
  VideoFeedProgress prog = progress_;
  prog.scrub_preview_position.reset();
  PublishProgress(prog);
}

void FeedEngine::SetViewEventCallbacks(
    std::function<bool(std::size_t, std::size_t)> before_page_change,
    std::function<void(const PageChangedEvent&)> on_page_changed,
    std::function<void(std::size_t)> on_page_settled,
    std::function<void(const SpeedBoostEvent&)> on_speed_boost,
    std::function<void(std::size_t, const std::string&)> on_trial_limit,
    std::function<void(const LoadMoreRequestedEvent&)> on_load_more,
    std::function<void(const TtffReport&)> on_first_frame,
    std::function<void(const StallReport&)> on_stall,
    std::function<void(const PlaybackSummaryReport&)> on_summary) {
  view_before_page_change_ = std::move(before_page_change);
  view_page_changed_ = std::move(on_page_changed);
  view_page_settled_ = std::move(on_page_settled);
  view_speed_boost_ = std::move(on_speed_boost);
  view_trial_limit_ = std::move(on_trial_limit);
  view_load_more_ = std::move(on_load_more);
  view_first_frame_ = std::move(on_first_frame);
  view_stall_ = std::move(on_stall);
  view_summary_ = std::move(on_summary);
}

void FeedEngine::ClearViewEventCallbacks() {
  view_before_page_change_ = {};
  view_page_changed_ = {};
  view_page_settled_ = {};
  view_speed_boost_ = {};
  view_trial_limit_ = {};
  view_load_more_ = {};
  view_first_frame_ = {};
  view_stall_ = {};
  view_summary_ = {};
}

bool FeedEngine::CanChangePage(std::size_t from_index, std::size_t to_index) const {
  if (view_before_page_change_) {
    return view_before_page_change_(from_index, to_index);
  }
  return true;
}

std::uint64_t FeedEngine::ObserveItemsRevision() const {
  EnsureObservedStates();
  if (!observed_items_revision_.IsValid()) {
    return items_revision_;
  }
  std::uint64_t value = observed_items_revision_;
  return value;
}

std::uint64_t FeedEngine::ObserveSlotsRevision() const {
  EnsureObservedStates();
  if (!observed_slots_revision_.IsValid()) {
    return slots_revision_;
  }
  std::uint64_t value = observed_slots_revision_;
  return value;
}

ProgrammaticNavRequest FeedEngine::ObserveNavRequest() const {
  EnsureObservedStates();
  if (!observed_nav_request_.IsValid()) {
    return nav_request_;
  }
  ProgrammaticNavRequest value = observed_nav_request_;
  return value;
}

PageRenderBinding FeedEngine::RenderBindingForItem(const std::string& item_id) const {
  PageRenderBinding binding;
  const auto* slot_rec = pool_allocator_.FindSlotByItem(item_id);
  if (!slot_rec || slot_rec->slot_id >= live_slots_.size()) {
    return binding;
  }
  const auto& live = live_slots_[slot_rec->slot_id];
  if (!live.driver || !live.driver->IsOpen()) {
    return binding;
  }
  binding.has_slot = true;
  binding.native_player = live.driver->NativePlayer();
  binding.texture = live.driver->VideoTexture();
  binding.first_frame_rendered = slot_rec->first_frame_rendered;
  binding.skip_cover_fade = live.prewarmed_offscreen || live.adopted_handoff;
  binding.video_size = live.last_status.video_size;
  if (slot_rec->role == core::PoolSlotRole::Primary) {
    binding.phase = snapshot_.phase;
  } else {
    binding.phase = slot_rec->first_frame_rendered ? FeedPlaybackPhase::Paused : FeedPlaybackPhase::Preparing;
  }
  return binding;
}

std::shared_ptr<PlayerSlotHandle> FeedEngine::EnsureSlotDriver(std::size_t slot_id) {
  if (slot_id >= live_slots_.size()) {
    return {};
  }
  auto& slot = live_slots_[slot_id];
  if (slot.driver && slot.driver->IsOpen()) {
    return slot.driver;
  }
  EnsureCacheInitialized();
  media::MediaPlayerOptions player_options{
      .buffer_profile = media::MediaBufferProfile::FastStart,
      .audio_policy = media::MediaAudioPolicy::ExclusiveWhenAudible,
      .cache = cache_,
  };
  slot.driver = ActiveDriverFactory()->CreatePlayer(std::move(player_options));
  if (slot.driver && slot.driver->IsOpen()) {
    slot.driver->SetMuted(muted_);
    slot.driver->SetVolume(volume_);
    slot.driver->SetPlaybackRate(base_playback_rate_);
  }
  return slot.driver;
}

void FeedEngine::AttachSlotSubscriptions(std::size_t slot_id, std::uint64_t epoch) {
  DetachSlotSubscriptions(slot_id);
  auto& slot = live_slots_[slot_id];
  if (!slot.driver || !slot.driver->IsOpen()) {
    return;
  }
  slot.bound_epoch = epoch;
  std::weak_ptr<FeedEngine> weak = shared_from_this();

  slot.subscriptions.push_back(
      slot.driver->SubscribeStatus([weak, slot_id, epoch](const media::MediaPlayerStatus& status) {
        if (auto self = weak.lock(); self && !self->closed_) {
          self->OnSlotStatus(slot_id, epoch, status);
        }
      }));
  slot.subscriptions.push_back(slot.driver->SubscribeFirstFrame([weak, slot_id, epoch] {
    if (auto self = weak.lock(); self && !self->closed_) {
      self->OnSlotFirstFrame(slot_id, epoch);
    }
  }));
  slot.subscriptions.push_back(slot.driver->SubscribeEnded([weak, slot_id, epoch] {
    if (auto self = weak.lock(); self && !self->closed_) {
      self->OnSlotEnded(slot_id, epoch);
    }
  }));
  slot.subscriptions.push_back(slot.driver->SubscribeError([weak, slot_id, epoch](const media::MediaError& error) {
    if (auto self = weak.lock(); self && !self->closed_) {
      self->OnSlotError(slot_id, epoch, error);
    }
  }));
}

void FeedEngine::AttachPrimaryProgressSubscription(std::size_t slot_id, std::uint64_t epoch) {
  // Remove progress subscriptions from all non-primary slots so idle/prewarm slots incur zero progress callbacks.
  for (std::size_t i = 0; i < live_slots_.size(); ++i) {
    if (live_slots_[i].progress_subscription) {
      live_slots_[i].progress_subscription();
      live_slots_[i].progress_subscription = {};
    }
  }
  if (slot_id >= live_slots_.size() || !live_slots_[slot_id].driver || !live_slots_[slot_id].driver->IsOpen()) {
    return;
  }
  std::weak_ptr<FeedEngine> weak = shared_from_this();
  live_slots_[slot_id].progress_subscription =
      live_slots_[slot_id].driver->SubscribeProgress([weak, slot_id, epoch](const media::MediaPlaybackProgress& prog) {
        if (auto self = weak.lock(); self && !self->closed_) {
          self->OnSlotProgress(slot_id, epoch, prog);
        }
      });
}

void FeedEngine::DetachSlotSubscriptions(std::size_t slot_id) {
  if (slot_id >= live_slots_.size()) {
    return;
  }
  auto& slot = live_slots_[slot_id];
  for (auto& cancel : slot.subscriptions) {
    if (cancel) {
      cancel();
    }
  }
  slot.subscriptions.clear();
  if (slot.progress_subscription) {
    slot.progress_subscription();
    slot.progress_subscription = {};
  }
}

void FeedEngine::ActivateCurrentPage(bool, std::optional<media::MediaTime> start_override, bool) {
  if (closed_ || current_index_ >= items_.size()) {
    return;
  }
  intercepted_blocked_ = false;
  intercepted_pending_ = false;
  active_intercept_ticket_.reset();
  intercept_reason_code_.reset();
  pending_trial_reason_code_.reset();
  window_planner_.SetTrialLimit(std::nullopt);

  const auto& item = items_[current_index_];
  if (!item.IsVideo()) {
    // Pause any active primary slot while keeping pool slots warm for N-1 / N+1 video lookahead.
    if (auto old_primary = ActivePrimarySlotId(); old_primary && live_slots_[*old_primary].driver) {
      live_slots_[*old_primary].driver->Pause();
    }
    prefetch_planner_.SetPrimaryFirstFrameLocked(false);
    snapshot_.current_index = current_index_;
    snapshot_.item_count = items_.size();
    snapshot_.current_item_id = item.id;
    snapshot_.phase = FeedPlaybackPhase::NonVideoCard;
    snapshot_.first_frame_rendered = false;
    snapshot_.error.reset();
    PublishSnapshot();
    ReconcilePoolWindow(std::nullopt);
    SchedulePrefetch();
    return;
  }

  if (options_.play_interceptor) {
    const std::uint64_t ticket = ++next_intercept_ticket_;
    const PlayInterceptRequest request{
        .ticket_id = ticket,
        .index = current_index_,
        .item = &item,
        .is_primary = true,
    };
    ApplyInterceptDecision(current_index_, ticket, options_.play_interceptor(request), start_override);
    return;
  }

  ApplyInterceptDecision(current_index_, 0, InterceptAllow{}, start_override);
}

void FeedEngine::ApplyInterceptDecision(std::size_t index, std::uint64_t ticket_id, PlayInterceptDecision decision,
                                        std::optional<media::MediaTime> start_override) {
  if (closed_ || index != current_index_ || index >= items_.size()) {
    return;
  }
  if (const auto* block = std::get_if<InterceptBlock>(&decision)) {
    intercepted_blocked_ = true;
    intercepted_pending_ = false;
    active_intercept_ticket_ = ticket_id;
    intercept_reason_code_ = block->reason_code;
    window_planner_.SetTrialLimit(std::nullopt);
    if (auto primary = ActivePrimarySlotId(); primary && live_slots_[*primary].driver) {
      live_slots_[*primary].driver->Pause();
    }
    prefetch_planner_.SetPrimaryFirstFrameLocked(false);
    snapshot_.current_index = current_index_;
    snapshot_.item_count = items_.size();
    snapshot_.current_item_id = items_[current_index_].id;
    snapshot_.phase = FeedPlaybackPhase::BlockedByGuard;
    snapshot_.first_frame_rendered = false;
    snapshot_.active_intercept_ticket = active_intercept_ticket_;
    snapshot_.intercept_reason_code = intercept_reason_code_;
    snapshot_.error.reset();
    PublishSnapshot();
    ReconcilePoolWindow(std::nullopt);
    return;
  }

  if (std::holds_alternative<InterceptDeferAsync>(decision)) {
    intercepted_blocked_ = false;
    intercepted_pending_ = true;
    active_intercept_ticket_ = ticket_id;
    intercept_reason_code_.reset();
    if (auto primary = ActivePrimarySlotId(); primary && live_slots_[*primary].driver) {
      live_slots_[*primary].driver->Pause();
    }
    snapshot_.current_index = current_index_;
    snapshot_.item_count = items_.size();
    snapshot_.current_item_id = items_[current_index_].id;
    snapshot_.phase = FeedPlaybackPhase::InterceptPending;
    snapshot_.first_frame_rendered = false;
    snapshot_.active_intercept_ticket = active_intercept_ticket_;
    snapshot_.intercept_reason_code.reset();
    snapshot_.error.reset();
    PublishSnapshot();
    return;
  }

  std::optional<media::MediaTime> effective_start = start_override;
  if (const auto* allow = std::get_if<InterceptAllow>(&decision)) {
    intercepted_blocked_ = false;
    intercepted_pending_ = false;
    active_intercept_ticket_.reset();
    intercept_reason_code_.reset();
    pending_trial_reason_code_.reset();
    window_planner_.SetTrialLimit(std::nullopt);
    if (allow->override_start_position.has_value()) {
      effective_start = allow->override_start_position;
    }
  } else if (const auto* trial = std::get_if<InterceptAllowTrial>(&decision)) {
    intercepted_blocked_ = false;
    intercepted_pending_ = false;
    active_intercept_ticket_ = ticket_id;
    intercept_reason_code_.reset();
    pending_trial_reason_code_ = trial->reason_code;
    window_planner_.SetTrialLimit(trial->max_position.count());
  }

  // If the current page already holds a bound player (for instance resumed after trial block), resume directly.
  if (auto existing = ActivePrimarySlotId();
      existing && pool_allocator_.FindSlotById(*existing)->bound_item_id == items_[current_index_].id &&
      !effective_start.has_value() && live_slots_[*existing].driver &&
      live_slots_[*existing].last_status.phase != media::MediaPlaybackPhase::Failed) {
    ApplyEffectivePlaybackPolicy();
    SyncPrimarySnapshotFromSlot();
    return;
  }

  ReconcilePoolWindow(effective_start);
  SchedulePrefetch();
}

void FeedEngine::ReconcilePoolWindow(std::optional<media::MediaTime> primary_start_override) {
  if (closed_ || items_.empty() || current_index_ >= items_.size()) {
    return;
  }
  const std::int64_t now_ms = NowMs();
  const auto descriptors = BuildPolicyDescriptors();

  // Only allow prewarming neighbor slots once the snap animation has settled and the active page is non-video,
  // blocked, or already rendered its first frame (Primary First-Frame Bandwidth Lock).
  const auto* active_rec = pool_allocator_.FindSlotByItem(items_[current_index_].id);
  const bool allow_neighbors =
      !defer_neighbor_prewarm_ &&
      (!items_[current_index_].IsVideo() || intercepted_blocked_ || intercepted_pending_ ||
       (active_rec != nullptr && active_rec->first_frame_rendered));

  const auto actions = pool_allocator_.ReconcileWindow(descriptors, current_index_, window_planner_.Direction(),
                                                       allow_neighbors, reverse_drag_preempt_, now_ms);

  for (const auto& action : actions) {
    switch (action.kind) {
      case core::SlotAssignmentAction::Kind::DemoteToWarm: {
        if (action.slot_id < live_slots_.size() && live_slots_[action.slot_id].driver) {
          RememberSlotProgress(action.slot_id);
          live_slots_[action.slot_id].driver->Pause();
          live_slots_[action.slot_id].driver->SetPlaybackRate(base_playback_rate_);
        }
        break;
      }
      case core::SlotAssignmentAction::Kind::ClearSlot: {
        if (action.slot_id < live_slots_.size()) {
          RememberSlotProgress(action.slot_id);
          DetachSlotSubscriptions(action.slot_id);
          if (live_slots_[action.slot_id].driver) {
            live_slots_[action.slot_id].driver->Clear();
          }
          live_slots_[action.slot_id].prewarmed_offscreen = false;
          live_slots_[action.slot_id].adopted_handoff = false;
        }
        break;
      }
      case core::SlotAssignmentAction::Kind::CloseSlot: {
        if (action.slot_id < live_slots_.size()) {
          DetachSlotSubscriptions(action.slot_id);
          if (live_slots_[action.slot_id].driver) {
            live_slots_[action.slot_id].driver->Close();
            live_slots_[action.slot_id].driver.reset();
          }
        }
        break;
      }
      case core::SlotAssignmentAction::Kind::PromoteToPrimary: {
        if (action.item_index < items_.size() && items_[action.item_index].IsVideo() && !intercepted_blocked_ &&
            !intercepted_pending_) {
          auto& slot = live_slots_[action.slot_id];
          slot.prewarmed_offscreen = action.was_already_warm;
          AttachPrimaryProgressSubscription(action.slot_id, action.lease_epoch);

          const auto* video = items_[action.item_index].Video();
          const auto duration_hint =
              video->duration_hint ? std::optional<double>(video->duration_hint->count()) : std::nullopt;
          const auto* slot_rec = pool_allocator_.FindSlotById(action.slot_id);
          const auto hit_kind = action.was_already_warm
                                    ? core::PolicyPrewarmHitKind::WarmFirstFrameHit
                                    : core::PolicyPrewarmHitKind::PrewarmInFlight;
          qoe_machine_.BeginSession(action.item_index, action.item_id, now_ms, hit_kind,
                                    slot_rec ? slot_rec->prepare_started_ms : std::nullopt, duration_hint);

          if (primary_start_override.has_value() && slot.driver) {
            slot.driver->SeekTo(*primary_start_override, media::MediaSeekMode::Exact);
          }

          if (action.was_already_warm) {
            prefetch_planner_.SetPrimaryFirstFrameLocked(false);
            if (auto ttff = qoe_machine_.MarkFirstFrame(now_ms)) {
              TtffReport report{
                  .play_session_id = ttff->play_session_id,
                  .index = ttff->index,
                  .item_id = ttff->item_id,
                  .is_cold_start = ttff->is_cold_start,
                  .hit_kind = ConvertHitKind(ttff->hit_kind),
                  .user_perceived_ttff = std::chrono::milliseconds(ttff->user_perceived_ttff_ms),
                  .player_prepare_duration = std::chrono::milliseconds(ttff->player_prepare_duration_ms),
              };
              for (const auto& [_, fn] : first_frame_handlers_) {
                fn(report);
              }
              if (view_first_frame_) {
                view_first_frame_(report);
              }
            }
          } else {
            prefetch_planner_.SetPrimaryFirstFrameLocked(true);
          }
          ApplyEffectivePlaybackPolicy();
        }
        break;
      }
      case core::SlotAssignmentAction::Kind::PrepareSlot: {
        if (action.target_role == core::PoolSlotRole::Primary && (intercepted_blocked_ || intercepted_pending_)) {
          break;
        }
        const auto start_pos =
            (action.target_role == core::PoolSlotRole::Primary) ? primary_start_override : std::nullopt;
        PrepareSlotForItem(action.slot_id, action.lease_epoch, action.item_index, action.target_role, start_pos);
        break;
      }
      case core::SlotAssignmentAction::Kind::KeepExisting: {
        if (action.target_role == core::PoolSlotRole::Primary && primary_start_override.has_value() &&
            action.slot_id < live_slots_.size() && live_slots_[action.slot_id].driver) {
          PrepareSlotForItem(action.slot_id, action.lease_epoch, action.item_index, action.target_role,
                             primary_start_override);
        }
        break;
      }
    }
  }

  SyncPrimarySnapshotFromSlot();
  BumpSlotsRevision();
}

void FeedEngine::PrepareSlotForItem(std::size_t slot_id, std::uint64_t epoch, std::size_t item_index,
                                    core::PoolSlotRole target_role, std::optional<media::MediaTime> start_override) {
  if (item_index >= items_.size() || !items_[item_index].IsVideo()) {
    return;
  }
  const auto& item = items_[item_index];
  const auto& video = *item.Video();

  // Check interceptor before prewarming neighbor slots so locked paid episodes never download protected media early.
  if (target_role != core::PoolSlotRole::Primary && options_.play_interceptor) {
    const auto decision = options_.play_interceptor({0, item_index, &item, false});
    if (std::holds_alternative<InterceptBlock>(decision) || std::holds_alternative<InterceptDeferAsync>(decision)) {
      return;
    }
  }

  RememberSlotProgress(slot_id);
  auto driver = EnsureSlotDriver(slot_id);
  if (!driver || !driver->IsOpen()) {
    return;
  }

  auto& slot = live_slots_[slot_id];
  slot.network_retries = 0;
  slot.refreshed_source_once = false;
  slot.prewarmed_offscreen = false;
  slot.adopted_handoff = false;
  slot.last_status = {};
  slot.last_progress = {};

  std::vector<std::uint64_t> bitrates;
  bitrates.reserve(video.renditions.size());
  for (const auto& r : video.renditions) {
    bitrates.push_back(r.BitrateBps());
  }
  slot.rendition_index = prefetch_planner_.SelectRenditionIndex(bitrates);
  const auto& chosen = video.renditions[slot.rendition_index];

  media::MediaTime start_pos = video.initial_position;
  if (start_override.has_value()) {
    start_pos = *start_override;
  } else if (auto remembered = progress_memory_.Lookup(item.id)) {
    start_pos = media::MediaTime{*remembered};
  }

  const bool looping = video.looping.value_or(options_.default_looping);
  driver->SetLooping(looping);
  driver->SetMuted(muted_);
  driver->SetVolume(volume_);
  driver->SetPlaybackRate(target_role == core::PoolSlotRole::Primary && is_speed_boosting_ ? boost_playback_rate_
                                                                                           : base_playback_rate_);
  driver->SetAudioPolicy(media::MediaAudioPolicy::ExclusiveWhenAudible);

  AttachSlotSubscriptions(slot_id, epoch);
  if (target_role == core::PoolSlotRole::Primary) {
    AttachPrimaryProgressSubscription(slot_id, epoch);
    const std::int64_t now_ms = NowMs();
    const auto hit_kind = prefetch_planner_.IsKeyPrefetched(chosen.CacheKey())
                              ? core::PolicyPrewarmHitKind::DiskCacheHit
                              : core::PolicyPrewarmHitKind::ColdMiss;
    const auto duration_hint =
        video.duration_hint ? std::optional<double>(video.duration_hint->count()) : std::nullopt;
    qoe_machine_.BeginSession(item_index, item.id, now_ms, hit_kind, now_ms, duration_hint);
    prefetch_planner_.SetPrimaryFirstFrameLocked(true);

    VideoFeedProgress initial_prog;
    initial_prog.item_id = item.id;
    initial_prog.position = start_pos;
    initial_prog.duration = video.duration_hint;
    PublishProgress(initial_prog);
  }

  driver->Prepare(chosen.Source(), media::MediaPrepareOptions{.start_position = start_pos, .use_cache = true});

  if (target_role == core::PoolSlotRole::Primary) {
    ApplyEffectivePlaybackPolicy();
  }
}

void FeedEngine::SchedulePrefetch() {
  if (closed_ || items_.empty() || current_index_ >= items_.size() || options_.max_prefetch_ahead == 0) {
    CancelActivePrefetch();
    return;
  }
  EnsureCacheInitialized();
  const auto infos = BuildPrefetchInfos();
  std::unordered_set<std::string> loaded_ids;
  for (const auto& slot : pool_allocator_.Slots()) {
    if (slot.allocated && !slot.bound_item_id.empty()) {
      loaded_ids.insert(slot.bound_item_id);
    }
  }

  double progress_ratio = 0.0;
  std::optional<double> remaining_sec;
  if (progress_.duration.has_value() && progress_.duration->count() > 0.0) {
    progress_ratio = std::clamp(progress_.position.count() / progress_.duration->count(), 0.0, 1.0);
    remaining_sec = std::max(0.0, progress_.duration->count() - progress_.position.count());
  }

  const auto decision = prefetch_planner_.Plan(infos, current_index_, window_planner_.Direction(),
                                               reverse_drag_preempt_, progress_ratio, remaining_sec, loaded_ids,
                                               NowMs());
  if (decision.cancel_current) {
    CancelActivePrefetch();
  }
  if (!decision.start_next.has_value()) {
    return;
  }
  const auto& req = *decision.start_next;
  if (req.item_index >= items_.size() || !items_[req.item_index].IsVideo()) {
    prefetch_planner_.ClearActive();
    return;
  }
  const auto& video = *items_[req.item_index].Video();
  if (req.rendition_index >= video.renditions.size()) {
    prefetch_planner_.ClearActive();
    return;
  }
  const auto& rendition = video.renditions[req.rendition_index];

  std::weak_ptr<FeedEngine> weak = shared_from_this();
  std::string key = req.cache_key;
  active_prefetch_key_ = key;
  active_prefetch_ = ActiveDriverFactory()->StartPrefetch(
      cache_, rendition.Source(), media::MediaPrefetchOptions{.max_bytes = req.max_bytes},
      [weak, key](std::optional<media::MediaError> err) {
        if (auto self = weak.lock()) {
          self->PostToUiThread([weak, key, err = std::move(err)] {
            auto engine = weak.lock();
            if (!engine || engine->closed_) {
              return;
            }
            if (engine->active_prefetch_key_ == key) {
              engine->active_prefetch_.reset();
              engine->active_prefetch_key_.clear();
            }
            if (err.has_value()) {
              engine->prefetch_planner_.MarkPrefetchFailed(key, engine->NowMs());
            } else {
              engine->prefetch_planner_.MarkPrefetchCompleted(key);
            }
            engine->SchedulePrefetch();
          });
        }
      });

  if (!active_prefetch_) {
    active_prefetch_key_.clear();
    prefetch_planner_.ClearActive();
  }
}

void FeedEngine::CancelActivePrefetch() {
  if (active_prefetch_) {
    active_prefetch_->Cancel();
    active_prefetch_.reset();
  }
  active_prefetch_key_.clear();
  prefetch_planner_.ClearActive();
}

void FeedEngine::OnSlotStatus(std::size_t slot_id, std::uint64_t epoch, const media::MediaPlayerStatus& status) {
  if (closed_ || slot_id >= live_slots_.size()) {
    return;
  }
  const auto* rec = pool_allocator_.FindSlotById(slot_id);
  if (!rec || rec->lease_epoch != epoch) {
    return;
  }
  live_slots_[slot_id].last_status = status;
  if (status.first_frame_rendered && !rec->first_frame_rendered) {
    OnSlotFirstFrame(slot_id, epoch);
  }
  if (rec->role != core::PoolSlotRole::Primary) {
    return;
  }

  const std::int64_t now_ms = NowMs();
  if (status.phase == media::MediaPlaybackPhase::Interrupted) {
    window_planner_.SetPauseBit(static_cast<std::uint32_t>(PauseReason::PlatformInterrupted));
  } else if (status.phase == media::MediaPlaybackPhase::Playing) {
    window_planner_.ClearPauseBit(static_cast<std::uint32_t>(PauseReason::PlatformInterrupted));
  }

  qoe_machine_.SetSeeking(status.is_seeking, now_ms);
  qoe_machine_.SetPlayingActive(status.phase == media::MediaPlaybackPhase::Playing && !status.is_buffering, now_ms);
  if (auto stall = qoe_machine_.SetBuffering(status.is_buffering, progress_.position.count(), now_ms)) {
    prefetch_planner_.RecordStallSample();
    StallReport report{
        .play_session_id = stall->play_session_id,
        .index = stall->index,
        .item_id = stall->item_id,
        .stall_sequence = stall->stall_sequence,
        .media_position = media::MediaTime{stall->media_position_seconds},
        .stall_duration = std::chrono::milliseconds(stall->stall_duration_ms),
    };
    for (const auto& [_, fn] : stall_handlers_) {
      fn(report);
    }
    if (view_stall_) {
      view_stall_(report);
    }
  }

  SyncPrimarySnapshotFromSlot();
}

void FeedEngine::OnSlotProgress(std::size_t slot_id, std::uint64_t epoch, const media::MediaPlaybackProgress& prog) {
  if (closed_ || slot_id >= live_slots_.size()) {
    return;
  }
  const auto* rec = pool_allocator_.FindSlotById(slot_id);
  if (!rec || rec->lease_epoch != epoch || rec->role != core::PoolSlotRole::Primary) {
    return;
  }
  live_slots_[slot_id].last_progress = prog;

  std::optional<media::MediaTime> duration = prog.duration;
  bool looping = options_.default_looping;
  if (current_index_ < items_.size()) {
    if (const auto* video = items_[current_index_].Video()) {
      if (!duration.has_value()) {
        duration = video->duration_hint;
      }
      looping = video->looping.value_or(options_.default_looping);
    }
  }

  qoe_machine_.UpdatePosition(prog.position.count(),
                              duration ? std::optional<double>(duration->count()) : std::nullopt, looping);

  // Enforce InterceptAllowTrial playback limit.
  if (window_planner_.CheckTrialExceeded(prog.position.count())) {
    if (live_slots_[slot_id].driver) {
      live_slots_[slot_id].driver->Pause();
    }
    intercepted_blocked_ = true;
    intercept_reason_code_ = pending_trial_reason_code_.value_or("trial_ended");
    EmitSummaryIfActive(core::PolicyExitReason::BlockedByInterceptor);
    SyncPrimarySnapshotFromSlot();
    if (view_trial_limit_ && current_index_ < items_.size()) {
      view_trial_limit_(current_index_, items_[current_index_].id);
    }
    return;
  }

  VideoFeedProgress updated;
  updated.item_id = rec->bound_item_id;
  updated.position = prog.position;
  updated.duration = duration;
  updated.buffered_ratio = ComputeBufferedRatio(prog, duration);
  updated.scrub_preview_position = is_scrubbing_ ? scrub_preview_ : std::nullopt;
  PublishProgress(updated);

  // Drive progress-triggered prefetch boost once halfway or <= 5s left.
  if (duration.has_value() && duration->count() > 0.0) {
    const double ratio = prog.position.count() / duration->count();
    const double remaining = duration->count() - prog.position.count();
    if (ratio >= 0.50 || remaining <= 5.0) {
      SchedulePrefetch();
    }
  }
}

void FeedEngine::OnSlotFirstFrame(std::size_t slot_id, std::uint64_t epoch) {
  if (closed_ || slot_id >= live_slots_.size()) {
    return;
  }
  const auto* rec = pool_allocator_.FindSlotById(slot_id);
  if (!rec || rec->lease_epoch != epoch) {
    return;
  }
  const bool was_already_recorded = rec->first_frame_rendered;
  pool_allocator_.MarkSlotFirstFrame(slot_id, epoch);
  live_slots_[slot_id].last_status.first_frame_rendered = true;
  if (rec->role != core::PoolSlotRole::Primary) {
    live_slots_[slot_id].prewarmed_offscreen = true;
    BumpSlotsRevision();
    return;
  }

  const std::int64_t now_ms = NowMs();
  if (!was_already_recorded) {
    prefetch_planner_.SetPrimaryFirstFrameLocked(false);
    if (auto ttff = qoe_machine_.MarkFirstFrame(now_ms)) {
      prefetch_planner_.RecordPrepareSample(ttff->player_prepare_duration_ms);
      TtffReport report{
          .play_session_id = ttff->play_session_id,
          .index = ttff->index,
          .item_id = ttff->item_id,
          .is_cold_start = ttff->is_cold_start,
          .hit_kind = ConvertHitKind(ttff->hit_kind),
          .user_perceived_ttff = std::chrono::milliseconds(ttff->user_perceived_ttff_ms),
          .player_prepare_duration = std::chrono::milliseconds(ttff->player_prepare_duration_ms),
      };
      for (const auto& [_, fn] : first_frame_handlers_) {
        fn(report);
      }
      if (view_first_frame_) {
        view_first_frame_(report);
      }
    }
  }

  SyncPrimarySnapshotFromSlot();
  BumpSlotsRevision();

  // First frame is on screen: release bandwidth lock and start neighbor prewarm & disk prefetch waterfall.
  ReconcilePoolWindow(std::nullopt);
  SchedulePrefetch();
}

void FeedEngine::OnSlotEnded(std::size_t slot_id, std::uint64_t epoch) {
  if (closed_ || slot_id >= live_slots_.size()) {
    return;
  }
  const auto* rec = pool_allocator_.FindSlotById(slot_id);
  if (!rec || rec->lease_epoch != epoch || rec->role != core::PoolSlotRole::Primary) {
    return;
  }
  qoe_machine_.MarkNaturalEnded();
  progress_memory_.Erase(rec->bound_item_id);
  SyncPrimarySnapshotFromSlot();

  if (options_.auto_advance_on_ended && current_index_ + 1 < items_.size()) {
    EmitSummaryIfActive(core::PolicyExitReason::AutoAdvancedOnEnd);
    NextPage(true);
  }
}

void FeedEngine::OnSlotError(std::size_t slot_id, std::uint64_t epoch, const media::MediaError& error) {
  if (closed_ || slot_id >= live_slots_.size() || !error.fatal) {
    return;
  }
  const auto* rec = pool_allocator_.FindSlotById(slot_id);
  if (!rec || rec->lease_epoch != epoch) {
    return;
  }
  if (rec->role != core::PoolSlotRole::Primary) {
    pool_allocator_.MarkSlotFailed(slot_id, epoch);
    return;
  }

  const std::optional<media::MediaTime> saved_pos =
      progress_.position.count() > 0.5 ? std::optional<media::MediaTime>(progress_.position) : std::nullopt;

  // 1) Self-healing pool shrink when low-end hardware decoders are exhausted.
  if ((error.code == media::MediaErrorCode::Decode || error.code == media::MediaErrorCode::Output) &&
      pool_allocator_.EffectiveSlots() > 1) {
    const auto shrink_actions = pool_allocator_.ShrinkOnDecoderExhaustion();
    for (const auto& act : shrink_actions) {
      DetachSlotSubscriptions(act.slot_id);
      if (live_slots_[act.slot_id].driver) {
        live_slots_[act.slot_id].driver->Close();
        live_slots_[act.slot_id].driver.reset();
      }
    }
    PrepareSlotForItem(slot_id, epoch, current_index_, core::PoolSlotRole::Primary, saved_pos);
    return;
  }

  // 2) Signed URL expiration (HTTP 403 / PermissionDenied): refresh URL via source_resolver preserving cache_key.
  if (error.code == media::MediaErrorCode::PermissionDenied && options_.source_resolver &&
      !live_slots_[slot_id].refreshed_source_once && current_index_ < items_.size()) {
    live_slots_[slot_id].refreshed_source_once = true;
    EnsureTaskScope();
    if (tasks_.has_value()) {
      const FeedItem item_copy = items_[current_index_];
      const std::size_t index = current_index_;
      std::weak_ptr<FeedEngine> weak = shared_from_this();
      source_resolve_task_.Cancel();
      source_resolve_task_ = tasks_->Launch([weak, item_copy, index, slot_id, epoch, saved_pos]() -> Task<void> {
        auto self = weak.lock();
        if (!self || self->closed_ || !self->options_.source_resolver) {
          co_return;
        }
        auto refreshed = co_await self->options_.source_resolver(item_copy, true);
        self = weak.lock();
        if (!self || self->closed_ || index != self->current_index_ || index >= self->items_.size()) {
          co_return;
        }
        if (refreshed.has_value() && !refreshed->empty()) {
          if (auto* video = std::get_if<VideoFeedMedia>(&self->items_[index].content)) {
            video->renditions = std::move(*refreshed);
            self->PrepareSlotForItem(slot_id, epoch, index, core::PoolSlotRole::Primary, saved_pos);
            co_return;
          }
        }
        self->pool_allocator_.MarkSlotFailed(slot_id, epoch);
        self->EmitSummaryIfActive(core::PolicyExitReason::FatalError,
                                  media::MediaError{.code = media::MediaErrorCode::PermissionDenied,
                                                    .message = "Source refresh returned no playable renditions",
                                                    .fatal = true});
        self->SyncPrimarySnapshotFromSlot();
      });
      return;
    }
  }

  // 3) Transient network failure: exponential backoff retry preserving playback position.
  if (error.code == media::MediaErrorCode::Network && live_slots_[slot_id].network_retries < 2) {
    const int attempt = ++live_slots_[slot_id].network_retries;
    const auto backoff = (attempt == 1) ? std::chrono::milliseconds(300) : std::chrono::milliseconds(1000);
    EnsureTaskScope();
    if (tasks_.has_value()) {
      std::weak_ptr<FeedEngine> weak = shared_from_this();
      const std::size_t index = current_index_;
      retry_task_.Cancel();
      retry_task_ = tasks_->Launch([weak, slot_id, epoch, index, saved_pos, backoff]() -> Task<void> {
        co_await Delay(backoff);
        auto self = weak.lock();
        if (!self || self->closed_ || index != self->current_index_) {
          co_return;
        }
        const auto* current_rec = self->pool_allocator_.FindSlotById(slot_id);
        if (!current_rec || current_rec->lease_epoch != epoch) {
          co_return;
        }
        if (self->live_slots_[slot_id].driver) {
          const auto& video = *self->items_[index].Video();
          const auto& chosen = video.renditions[self->live_slots_[slot_id].rendition_index];
          self->live_slots_[slot_id].driver->Prepare(
              chosen.Source(),
              media::MediaPrepareOptions{.start_position = saved_pos.value_or(media::MediaTime{}), .use_cache = true});
          self->ApplyEffectivePlaybackPolicy();
        }
      });
      return;
    }
  }

  pool_allocator_.MarkSlotFailed(slot_id, epoch);
  live_slots_[slot_id].last_status.phase = media::MediaPlaybackPhase::Failed;
  live_slots_[slot_id].last_status.error = error;
  prefetch_planner_.SetPrimaryFirstFrameLocked(false);
  EmitSummaryIfActive(core::PolicyExitReason::FatalError, error);
  SyncPrimarySnapshotFromSlot();
}

void FeedEngine::ApplyEffectivePlaybackPolicy() {
  if (closed_ || current_index_ >= items_.size() || !items_[current_index_].IsVideo()) {
    SyncPrimarySnapshotFromSlot();
    return;
  }
  auto slot_id = ActivePrimarySlotId();
  if (!slot_id || !live_slots_[*slot_id].driver || !live_slots_[*slot_id].driver->IsOpen()) {
    SyncPrimarySnapshotFromSlot();
    return;
  }
  const bool should_play = window_planner_.CanPlay() && !intercepted_blocked_ && !intercepted_pending_ &&
                           !window_planner_.IsFastScrubActive();
  if (should_play) {
    live_slots_[*slot_id].driver->Play();
  } else {
    live_slots_[*slot_id].driver->Pause();
  }
  SyncPrimarySnapshotFromSlot();
}

void FeedEngine::SyncPrimarySnapshotFromSlot() {
  snapshot_.current_index = current_index_;
  snapshot_.item_count = items_.size();
  snapshot_.current_item_id = (current_index_ < items_.size()) ? items_[current_index_].id : std::string{};
  snapshot_.muted = muted_;
  snapshot_.volume = volume_;
  snapshot_.base_playback_rate = base_playback_rate_;
  snapshot_.effective_playback_rate = is_speed_boosting_ ? boost_playback_rate_ : base_playback_rate_;
  snapshot_.is_speed_boosting = is_speed_boosting_;
  snapshot_.is_scrubbing = is_scrubbing_;
  snapshot_.paused_by_user = window_planner_.HasPauseBit(static_cast<std::uint32_t>(PauseReason::UserManual));
  snapshot_.pause_reason_mask = window_planner_.PauseMask();
  snapshot_.active_intercept_ticket = active_intercept_ticket_;
  snapshot_.intercept_reason_code = intercept_reason_code_;

  if (closed_ || items_.empty()) {
    snapshot_.phase = FeedPlaybackPhase::Empty;
    snapshot_.first_frame_rendered = false;
    snapshot_.error.reset();
    PublishSnapshot();
    return;
  }
  if (!items_[current_index_].IsVideo()) {
    snapshot_.phase = FeedPlaybackPhase::NonVideoCard;
    snapshot_.first_frame_rendered = false;
    snapshot_.error.reset();
    PublishSnapshot();
    return;
  }
  if (intercepted_pending_) {
    snapshot_.phase = FeedPlaybackPhase::InterceptPending;
    snapshot_.first_frame_rendered = false;
    snapshot_.error.reset();
    PublishSnapshot();
    return;
  }
  if (intercepted_blocked_) {
    snapshot_.phase = FeedPlaybackPhase::BlockedByGuard;
    snapshot_.error.reset();
    PublishSnapshot();
    return;
  }

  auto slot_id = ActivePrimarySlotId();
  if (!slot_id) {
    snapshot_.phase = FeedPlaybackPhase::Preparing;
    snapshot_.first_frame_rendered = false;
    snapshot_.error.reset();
    PublishSnapshot();
    return;
  }

  const auto* rec = pool_allocator_.FindSlotById(*slot_id);
  const auto& status = live_slots_[*slot_id].last_status;
  snapshot_.first_frame_rendered = rec ? rec->first_frame_rendered : status.first_frame_rendered;
  snapshot_.error = status.error;

  if (status.phase == media::MediaPlaybackPhase::Failed) {
    snapshot_.phase = FeedPlaybackPhase::Failed;
  } else if (status.phase == media::MediaPlaybackPhase::Ended) {
    snapshot_.phase = FeedPlaybackPhase::Ended;
  } else if (!window_planner_.CanPlay()) {
    snapshot_.phase = FeedPlaybackPhase::Paused;
  } else if (!snapshot_.first_frame_rendered) {
    snapshot_.phase = FeedPlaybackPhase::Preparing;
  } else if (status.is_buffering) {
    snapshot_.phase = FeedPlaybackPhase::Buffering;
  } else if (status.phase == media::MediaPlaybackPhase::Playing || status.play_when_ready) {
    snapshot_.phase = FeedPlaybackPhase::Playing;
  } else {
    snapshot_.phase = FeedPlaybackPhase::Paused;
  }

  PublishSnapshot();
}

void FeedEngine::PublishSnapshot() {
  EnsureObservedStates();
  if (observed_snapshot_.IsValid()) {
    if (observed_snapshot_.Get() == snapshot_) {
      return;
    }
    observed_snapshot_ = snapshot_;
  }
  const auto copy = snapshot_;
  for (const auto& [_, fn] : snapshot_handlers_) {
    fn(copy);
  }
}

void FeedEngine::PublishProgress(const VideoFeedProgress& prog) {
  if (progress_ == prog) {
    return;
  }
  progress_ = prog;
  EnsureObservedStates();
  if (observed_progress_.IsValid()) {
    observed_progress_ = prog;
  }
  for (const auto& [_, fn] : progress_handlers_) {
    fn(prog);
  }
}

void FeedEngine::BumpSlotsRevision() {
  ++slots_revision_;
  EnsureObservedStates();
  if (observed_slots_revision_.IsValid()) {
    observed_slots_revision_ = slots_revision_;
  }
}

void FeedEngine::EmitSummaryIfActive(core::PolicyExitReason reason, std::optional<media::MediaError> fatal_error) {
  auto summary = qoe_machine_.FinishSession(reason, NowMs());
  if (!summary.has_value()) {
    return;
  }
  PlaybackSummaryReport report{
      .play_session_id = summary->play_session_id,
      .index = summary->index,
      .item_id = summary->item_id,
      .exit_reason = ConvertExitReason(summary->exit_reason),
      .page_dwell_duration = std::chrono::milliseconds(summary->page_dwell_ms),
      .watched_duration = std::chrono::milliseconds(summary->watched_ms),
      .max_position_reached = media::MediaTime{summary->max_position_seconds},
      .media_duration = summary->media_duration_seconds
                            ? std::optional<media::MediaTime>(media::MediaTime{*summary->media_duration_seconds})
                            : std::nullopt,
      .completed_loops = summary->completed_loops,
      .completed = summary->completed,
      .abandoned_before_first_frame = summary->abandoned_before_first_frame,
      .stall_count = summary->stall_count,
      .total_stall_duration = std::chrono::milliseconds(summary->total_stall_ms),
      .fatal_error = std::move(fatal_error),
  };
  for (const auto& [_, fn] : summary_handlers_) {
    fn(report);
  }
  if (view_summary_) {
    view_summary_(report);
  }
}

void FeedEngine::MaybeRequestLoadMore(std::size_t index) {
  if (items_.empty() || !view_load_more_) {
    return;
  }
  const std::size_t remaining = (items_.size() - 1) - std::min(index, items_.size() - 1);
  if (remaining <= options_.load_more_threshold && last_load_more_total_ != items_.size()) {
    last_load_more_total_ = items_.size();
    view_load_more_({index, items_.size()});
  }
}

void FeedEngine::RememberSlotProgress(std::size_t slot_id) {
  if (slot_id >= live_slots_.size()) {
    return;
  }
  const auto* rec = pool_allocator_.FindSlotById(slot_id);
  if (!rec || rec->bound_item_id.empty() || !live_slots_[slot_id].driver) {
    return;
  }
  const auto pos = live_slots_[slot_id].driver->EstimatedPosition();
  const auto duration = live_slots_[slot_id].last_progress.duration.has_value()
                            ? live_slots_[slot_id].last_progress.duration
                            : live_slots_[slot_id].last_status.duration;
  progress_memory_.Remember(rec->bound_item_id, pos.count(),
                            duration ? std::optional<double>(duration->count()) : std::nullopt);
}

std::optional<std::size_t> FeedEngine::ActivePrimarySlotId() const noexcept {
  for (const auto& slot : pool_allocator_.Slots()) {
    if (slot.allocated && slot.role == core::PoolSlotRole::Primary) {
      return slot.slot_id;
    }
  }
  return std::nullopt;
}

std::vector<core::PolicyItemDescriptor> FeedEngine::BuildPolicyDescriptors() const {
  std::vector<core::PolicyItemDescriptor> descriptors;
  descriptors.reserve(items_.size());
  for (const auto& item : items_) {
    if (const auto* video = item.Video()) {
      descriptors.push_back({item.id, true, video->allow_prewarm});
    } else {
      descriptors.push_back({item.id, false, false});
    }
  }
  return descriptors;
}

std::vector<core::PrefetchItemInfo> FeedEngine::BuildPrefetchInfos() const {
  std::vector<core::PrefetchItemInfo> infos;
  infos.reserve(items_.size());
  for (std::size_t i = 0; i < items_.size(); ++i) {
    core::PrefetchItemInfo info;
    info.index = i;
    info.item_id = items_[i].id;
    if (const auto* video = items_[i].Video()) {
      info.is_video = true;
      info.allow_prewarm = video->allow_prewarm;
      for (const auto& r : video->renditions) {
        info.rendition_bitrates_bps.push_back(r.BitrateBps());
      }
      const std::size_t idx = prefetch_planner_.SelectRenditionIndex(info.rendition_bitrates_bps);
      info.prefetchable = video->renditions[idx].IsPrefetchable();
      info.cache_key = video->renditions[idx].CacheKey();
    } else {
      info.is_video = false;
      info.allow_prewarm = false;
    }
    infos.push_back(std::move(info));
  }
  return infos;
}

} // namespace huxerui::videofeed::detail
