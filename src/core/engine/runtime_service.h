#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

#include <huxerui/media_player.h>

namespace huxerui::videofeed::detail {

class CoverCacheService;

class VideoFeedRuntimeService final {
public:
  VideoFeedRuntimeService();
  ~VideoFeedRuntimeService();

  std::optional<media::MediaCache> DefaultMediaCache();

  std::shared_ptr<CoverCacheService> CoverCache() const noexcept { return cover_cache_; }

private:
  std::optional<media::MediaCache> default_cache_;
  bool cache_init_attempted_ = false;
  std::shared_ptr<CoverCacheService> cover_cache_;
};

std::shared_ptr<VideoFeedRuntimeService> TryGetRuntimeService() noexcept;

} // namespace huxerui::videofeed::detail
