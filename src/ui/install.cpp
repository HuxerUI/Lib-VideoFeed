#include <huxerui/videofeed/options.h>

#include <filesystem>
#include <memory>

#include <huxerui/app.h>
#include <huxerui/media_player.h>

#include "core/engine/runtime_service.h"
#include "ui/cover_cache.h"

namespace huxerui::videofeed::detail {

VideoFeedRuntimeService::VideoFeedRuntimeService() : cover_cache_(std::make_shared<CoverCacheService>()) {}

VideoFeedRuntimeService::~VideoFeedRuntimeService() = default;

std::optional<media::MediaCache> VideoFeedRuntimeService::DefaultMediaCache() {
  if (cache_init_attempted_) {
    return default_cache_;
  }
  cache_init_attempted_ = true;
  try {
    media::MediaCacheConfig config;
    config.max_bytes = 512ull * 1024ull * 1024ull;
    try {
      const auto dirs = UseApplication().Directories();
      if (!dirs.cache_directory.Path().empty()) {
        std::filesystem::path dir(dirs.cache_directory.Path());
        dir /= "huxerui_videofeed_media";
        config.directory = dir.string();
      }
    } catch (...) {
    }
    default_cache_ = media::MediaCache::Open(std::move(config));
  } catch (...) {
    default_cache_.reset();
  }
  return default_cache_;
}

std::shared_ptr<VideoFeedRuntimeService> TryGetRuntimeService() noexcept {
  try {
    return UseService<VideoFeedRuntimeService>();
  } catch (...) {
    return {};
  }
}

} // namespace huxerui::videofeed::detail

namespace huxerui::videofeed {

void Install(ApplicationContext& context) {
  context.Provide(std::make_shared<detail::VideoFeedRuntimeService>());
}

} // namespace huxerui::videofeed
