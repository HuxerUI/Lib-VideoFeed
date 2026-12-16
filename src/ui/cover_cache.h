#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <huxerui/resource.h>
#include <huxerui/task.h>
#include <huxerui/videofeed/item.h>

namespace huxerui::videofeed::detail {

class CoverCacheService final : public std::enable_shared_from_this<CoverCacheService> {
public:
  explicit CoverCacheService(std::size_t max_entries = 16, std::size_t max_bytes = 24ull * 1024ull * 1024ull);

  void SetLimits(std::size_t max_entries, std::size_t max_bytes);

  std::optional<ImageAsset> Lookup(const std::string& cache_key);

  TaskHandle FetchAsync(const CoverHttpSource& source, TaskScope scope,
                        std::function<void(std::optional<ImageAsset>)> on_finished);

  void Clear();

private:
  struct CacheEntry {
    std::string key;
    ImageAsset asset;
    std::size_t byte_size = 0;
  };

  void Insert(std::string key, ImageAsset asset, std::size_t byte_size);

  void EvictIfNeeded();

  std::size_t max_entries_ = 16;
  std::size_t max_bytes_ = 24ull * 1024ull * 1024ull;
  std::size_t total_bytes_ = 0;
  std::list<CacheEntry> lru_;
  std::unordered_map<std::string, std::list<CacheEntry>::iterator> index_;
};

} // namespace huxerui::videofeed::detail
