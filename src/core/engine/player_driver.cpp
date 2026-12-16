#include "core/engine/player_driver.h"

#include <mutex>
#include <utility>

#include <huxerui/task.h>

namespace huxerui::videofeed::detail {

namespace {

class LibMediaPlayerSlot final : public PlayerSlotHandle {
public:
  explicit LibMediaPlayerSlot(media::MediaPlayer player) noexcept : player_(std::move(player)) {}

  bool IsOpen() const noexcept override { return player_.IsOpen(); }

  void Close() noexcept override { player_.Close(); }

  media::MediaPlayerStatus Status() const override { return player_.Status(); }

  media::MediaPlaybackProgress Progress() const override { return player_.Progress(); }

  media::MediaTime EstimatedPosition() const override { return player_.EstimatedPosition(); }

  std::shared_ptr<ExternalTexture> VideoTexture() const override { return player_.VideoTexture(); }

  std::optional<media::MediaPlayer> NativePlayer() const noexcept override { return player_; }

  bool Prepare(const media::MediaSource& source, media::MediaPrepareOptions options) override {
    return player_.Prepare(source, options);
  }

  bool Clear() override { return player_.Clear(); }

  bool Play() override { return player_.Play(); }

  bool Pause() override { return player_.Pause(); }

  bool SeekTo(media::MediaTime position, media::MediaSeekMode mode) override { return player_.SeekTo(position, mode); }

  bool SetPlaybackRate(double rate) override { return player_.SetPlaybackRate(rate); }

  bool SetVolume(double volume) override { return player_.SetVolume(volume); }

  bool SetMuted(bool muted) override { return player_.SetMuted(muted); }

  bool SetLooping(bool looping) override { return player_.SetLooping(looping); }

  bool SetAudioPolicy(media::MediaAudioPolicy policy) override { return player_.SetAudioPolicy(policy); }

  std::function<void()> SubscribeStatus(std::function<void(const media::MediaPlayerStatus&)> handler) override {
    auto token = std::make_shared<media::MediaSubscription>(player_.SubscribeStatus(std::move(handler)));
    return [token] { token->Cancel(); };
  }

  std::function<void()> SubscribeProgress(std::function<void(const media::MediaPlaybackProgress&)> handler) override {
    auto token = std::make_shared<media::MediaSubscription>(player_.SubscribeProgress(std::move(handler)));
    return [token] { token->Cancel(); };
  }

  std::function<void()> SubscribeFirstFrame(std::function<void()> handler) override {
    auto token = std::make_shared<media::MediaSubscription>(player_.SubscribeFirstFrame(std::move(handler)));
    return [token] { token->Cancel(); };
  }

  std::function<void()> SubscribeEnded(std::function<void()> handler) override {
    auto token = std::make_shared<media::MediaSubscription>(player_.SubscribeEnded(std::move(handler)));
    return [token] { token->Cancel(); };
  }

  std::function<void()> SubscribeError(std::function<void(const media::MediaError&)> handler) override {
    auto token = std::make_shared<media::MediaSubscription>(player_.SubscribeError(std::move(handler)));
    return [token] { token->Cancel(); };
  }

private:
  media::MediaPlayer player_;
};

class LibMediaPrefetchHandle final : public PrefetchHandle {
public:
  explicit LibMediaPrefetchHandle(media::MediaPrefetchTask task) noexcept : task_(std::move(task)) {}

  void Cancel() noexcept override { task_.Cancel(); }

  bool IsActive() const noexcept override { return task_.IsActive(); }

private:
  media::MediaPrefetchTask task_;
};

class LibMediaDriverFactory final : public MediaDriverFactory {
public:
  std::shared_ptr<PlayerSlotHandle> CreatePlayer(media::MediaPlayerOptions options) override {
    return std::make_shared<LibMediaPlayerSlot>(media::MediaPlayer::Create(std::move(options)));
  }

  std::shared_ptr<PrefetchHandle> StartPrefetch(
      const std::optional<media::MediaCache>& cache, const media::MediaSource& source,
      media::MediaPrefetchOptions options,
      std::function<void(std::optional<media::MediaError>)> on_complete) override {
    if (!cache.has_value() || !cache->IsValid()) {
      return {};
    }
    auto task = cache->Prefetch(source, options, {}, std::move(on_complete));
    return std::make_shared<LibMediaPrefetchHandle>(std::move(task));
  }
};

std::mutex& OverrideMutex() {
  static std::mutex mutex;
  return mutex;
}

std::shared_ptr<MediaDriverFactory>& OverrideSlot() {
  static std::shared_ptr<MediaDriverFactory> slot;
  return slot;
}

} // namespace

std::shared_ptr<MediaDriverFactory> ActiveDriverFactory() {
  std::lock_guard<std::mutex> lock(OverrideMutex());
  if (OverrideSlot()) {
    return OverrideSlot();
  }
  static auto default_factory = std::make_shared<LibMediaDriverFactory>();
  return default_factory;
}

void SetDriverFactoryOverride(std::shared_ptr<MediaDriverFactory> factory) {
  std::lock_guard<std::mutex> lock(OverrideMutex());
  OverrideSlot() = std::move(factory);
}

} // namespace huxerui::videofeed::detail
