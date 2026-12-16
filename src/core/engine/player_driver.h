#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include <huxerui/external_texture.h>
#include <huxerui/media_player.h>

namespace huxerui::videofeed::detail {

class PlayerSlotHandle {
public:
  virtual ~PlayerSlotHandle() = default;

  virtual bool IsOpen() const noexcept = 0;

  virtual void Close() noexcept = 0;

  virtual media::MediaPlayerStatus Status() const = 0;

  virtual media::MediaPlaybackProgress Progress() const = 0;

  virtual media::MediaTime EstimatedPosition() const = 0;

  virtual std::shared_ptr<ExternalTexture> VideoTexture() const = 0;

  virtual std::optional<media::MediaPlayer> NativePlayer() const noexcept = 0;

  virtual bool Prepare(const media::MediaSource& source, media::MediaPrepareOptions options) = 0;

  virtual bool Clear() = 0;

  virtual bool Play() = 0;

  virtual bool Pause() = 0;

  virtual bool SeekTo(media::MediaTime position, media::MediaSeekMode mode) = 0;

  virtual bool SetPlaybackRate(double rate) = 0;

  virtual bool SetVolume(double volume) = 0;

  virtual bool SetMuted(bool muted) = 0;

  virtual bool SetLooping(bool looping) = 0;

  virtual bool SetAudioPolicy(media::MediaAudioPolicy policy) = 0;

  virtual std::function<void()> SubscribeStatus(std::function<void(const media::MediaPlayerStatus&)> handler) = 0;

  virtual std::function<void()> SubscribeProgress(std::function<void(const media::MediaPlaybackProgress&)> handler) = 0;

  virtual std::function<void()> SubscribeFirstFrame(std::function<void()> handler) = 0;

  virtual std::function<void()> SubscribeEnded(std::function<void()> handler) = 0;

  virtual std::function<void()> SubscribeError(std::function<void(const media::MediaError&)> handler) = 0;
};

class PrefetchHandle {
public:
  virtual ~PrefetchHandle() = default;

  virtual void Cancel() noexcept = 0;

  virtual bool IsActive() const noexcept = 0;
};

class MediaDriverFactory {
public:
  virtual ~MediaDriverFactory() = default;

  virtual std::shared_ptr<PlayerSlotHandle> CreatePlayer(media::MediaPlayerOptions options) = 0;

  virtual std::shared_ptr<PrefetchHandle> StartPrefetch(
      const std::optional<media::MediaCache>& cache, const media::MediaSource& source,
      media::MediaPrefetchOptions options, std::function<void(std::optional<media::MediaError>)> on_complete) = 0;
};

std::shared_ptr<MediaDriverFactory> ActiveDriverFactory();

void SetDriverFactoryOverride(std::shared_ptr<MediaDriverFactory> factory);

} // namespace huxerui::videofeed::detail
