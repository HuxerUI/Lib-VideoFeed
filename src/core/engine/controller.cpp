#include <huxerui/videofeed/controller.h>

#include <utility>

#include <huxerui/lifecycle.h>
#include <huxerui/state.h>

#include "core/engine/feed_engine.h"

namespace huxerui::videofeed {

void FeedSubscription::Cancel() noexcept {
  if (auto cancel = std::exchange(cancel_, {})) {
    cancel();
  }
}

VideoFeedController::VideoFeedController(std::shared_ptr<detail::FeedEngine> engine) noexcept
    : engine_(std::move(engine)) {}

VideoFeedController VideoFeedController::Create(VideoFeedEngineOptions options) {
  return VideoFeedController(std::make_shared<detail::FeedEngine>(std::move(options)));
}

void VideoFeedController::Close() const noexcept {
  if (engine_) {
    engine_->Close();
  }
}

bool VideoFeedController::IsClosed() const noexcept {
  return !engine_ || engine_->IsClosed();
}

void VideoFeedController::SetItems(std::vector<FeedItem> items, std::size_t initial_index) const {
  if (engine_) {
    engine_->SetItems(std::move(items), initial_index);
  }
}

void VideoFeedController::AppendItems(std::span<const FeedItem> more_items) const {
  if (engine_) {
    engine_->AppendItems(more_items);
  }
}

std::vector<FeedItem> VideoFeedController::Items() const {
  return engine_ ? engine_->Items() : std::vector<FeedItem>{};
}

void VideoFeedController::Prewarm() const {
  if (engine_) {
    engine_->Prewarm();
  }
}

VideoFeedSnapshot VideoFeedController::Snapshot() const {
  return engine_ ? engine_->Snapshot() : VideoFeedSnapshot{};
}

VideoFeedProgress VideoFeedController::Progress() const {
  return engine_ ? engine_->Progress() : VideoFeedProgress{};
}

Size VideoFeedController::ViewportSize() const {
  return engine_ ? engine_->ViewportSize() : Size{};
}

bool VideoFeedController::IsLandscape() const {
  const Size size = ViewportSize();
  return size.width > size.height && size.height > 0.0F;
}

media::MediaTime VideoFeedController::EstimatedPosition() const {
  return engine_ ? engine_->EstimatedPosition() : media::MediaTime{};
}

std::optional<media::MediaPlayer> VideoFeedController::ActivePlayer() const {
  return engine_ ? engine_->ActivePlayer() : std::nullopt;
}

std::optional<media::MediaCache> VideoFeedController::Cache() const {
  return engine_ ? engine_->Cache() : std::nullopt;
}

bool VideoFeedController::Play() const {
  return engine_ ? engine_->Play() : false;
}

bool VideoFeedController::Pause() const {
  return engine_ ? engine_->Pause() : false;
}

bool VideoFeedController::TogglePlayPause() const {
  return engine_ ? engine_->TogglePlayPause() : false;
}

bool VideoFeedController::ReplayCurrent() const {
  return engine_ ? engine_->ReplayCurrent() : false;
}

bool VideoFeedController::RetryCurrent() const {
  return engine_ ? engine_->RetryCurrent() : false;
}

bool VideoFeedController::SeekTo(media::MediaTime position, media::MediaSeekMode mode) const {
  return engine_ ? engine_->SeekTo(position, mode) : false;
}

bool VideoFeedController::SetMuted(bool muted) const {
  return engine_ ? engine_->SetMuted(muted) : false;
}

bool VideoFeedController::SetVolume(double volume) const {
  return engine_ ? engine_->SetVolume(volume) : false;
}

bool VideoFeedController::SetPlaybackRate(double rate) const {
  return engine_ ? engine_->SetPlaybackRate(rate) : false;
}

bool VideoFeedController::JumpTo(std::size_t index, JumpOptions options) const {
  return engine_ ? engine_->JumpTo(index, options) : false;
}

bool VideoFeedController::JumpToItem(std::string_view item_id, JumpOptions options) const {
  return engine_ ? engine_->JumpToItem(item_id, options) : false;
}

bool VideoFeedController::NextPage(bool animate) const {
  return engine_ ? engine_->NextPage(animate) : false;
}

bool VideoFeedController::PreviousPage(bool animate) const {
  return engine_ ? engine_->PreviousPage(animate) : false;
}

PlaybackHold VideoFeedController::AcquirePlaybackHold() const {
  return engine_ ? engine_->AcquirePlaybackHold() : PlaybackHold{};
}

bool VideoFeedController::ResolveInterception(std::uint64_t ticket_id, PlayInterceptDecision decision) const {
  return engine_ ? engine_->ResolveInterception(ticket_id, std::move(decision)) : false;
}

PlaybackLease VideoFeedController::CheckoutActivePlayback() const {
  return engine_ ? engine_->CheckoutActivePlayback() : PlaybackLease{};
}

bool VideoFeedController::AdoptPlayback(PlaybackLease lease, std::size_t target_index) const {
  return engine_ ? engine_->AdoptPlayback(std::move(lease), target_index) : false;
}

FeedSubscription VideoFeedController::SubscribeSnapshot(std::function<void(const VideoFeedSnapshot&)> handler) const {
  if (!engine_) {
    throw std::logic_error("HuxerUI VideoFeed controller handle is empty");
  }
  return engine_->SubscribeSnapshot(std::move(handler));
}

FeedSubscription VideoFeedController::SubscribeProgress(std::function<void(const VideoFeedProgress&)> handler) const {
  if (!engine_) {
    throw std::logic_error("HuxerUI VideoFeed controller handle is empty");
  }
  return engine_->SubscribeProgress(std::move(handler));
}

FeedSubscription VideoFeedController::SubscribeFirstFrame(std::function<void(const TtffReport&)> handler) const {
  if (!engine_) {
    throw std::logic_error("HuxerUI VideoFeed controller handle is empty");
  }
  return engine_->SubscribeFirstFrame(std::move(handler));
}

FeedSubscription VideoFeedController::SubscribeStall(std::function<void(const StallReport&)> handler) const {
  if (!engine_) {
    throw std::logic_error("HuxerUI VideoFeed controller handle is empty");
  }
  return engine_->SubscribeStall(std::move(handler));
}

FeedSubscription VideoFeedController::SubscribeSummary(std::function<void(const PlaybackSummaryReport&)> handler) const {
  if (!engine_) {
    throw std::logic_error("HuxerUI VideoFeed controller handle is empty");
  }
  return engine_->SubscribeSummary(std::move(handler));
}

VideoFeedController UseVideoFeed(VideoFeedEngineOptions options, const std::source_location& location) {
  auto retained = UseState(VideoFeedController::Create(std::move(options)), location);
  const VideoFeedController controller = retained;
  Lifecycle([controller] { return [controller] { controller.Close(); }; }, controller);
  return controller;
}

} // namespace huxerui::videofeed
