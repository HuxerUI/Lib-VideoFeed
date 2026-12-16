#include "ui/cover_cache.h"

#include <algorithm>
#include <utility>

#include <huxerui/app.h>
#include <huxerui/http.h>

namespace huxerui::videofeed::detail {

CoverCacheService::CoverCacheService(std::size_t max_entries, std::size_t max_bytes)
    : max_entries_(std::max<std::size_t>(1, max_entries)),
      max_bytes_(std::max<std::size_t>(1024ull * 1024ull, max_bytes)) {}

void CoverCacheService::SetLimits(std::size_t max_entries, std::size_t max_bytes) {
  max_entries_ = std::max<std::size_t>(1, max_entries);
  max_bytes_ = std::max<std::size_t>(1024ull * 1024ull, max_bytes);
  EvictIfNeeded();
}

std::optional<ImageAsset> CoverCacheService::Lookup(const std::string& cache_key) {
  auto found = index_.find(cache_key);
  if (found == index_.end()) {
    return std::nullopt;
  }
  lru_.splice(lru_.begin(), lru_, found->second);
  return found->second->asset;
}

TaskHandle CoverCacheService::FetchAsync(const CoverHttpSource& source, TaskScope scope,
                                         std::function<void(std::optional<ImageAsset>)> on_finished) {
  const std::string key = source.cache_key.empty() ? source.url : source.cache_key;
  if (auto cached = Lookup(key)) {
    if (on_finished) {
      on_finished(std::move(cached));
    }
    return {};
  }
  if (source.url.empty()) {
    if (on_finished) {
      on_finished(std::nullopt);
    }
    return {};
  }

  std::weak_ptr<CoverCacheService> weak = shared_from_this();
  return scope.Launch([weak, source, key, on_finished = std::move(on_finished)]() -> Task<void> {
    try {
      auto client = UseService<HttpClient>();
      HttpRequest request;
      request.url = source.url;
      request.method = HttpMethod::Get;
      request.timeout = std::chrono::milliseconds{10000};
      request.max_response_bytes = 8ull * 1024ull * 1024ull;
      for (const auto& [name, value] : source.headers) {
        request.headers.push_back({name, value});
      }

      auto response_result = co_await client->SendAsync(std::move(request));
      if (!response_result.Succeeded() || response_result.Value().StatusCode() < 200 ||
          response_result.Value().StatusCode() >= 300) {
        if (on_finished) {
          on_finished(std::nullopt);
        }
        co_return;
      }

      auto body_result = co_await response_result.Value().ReadBytesAsync();
      if (!body_result.Succeeded() || body_result.Value().empty()) {
        if (on_finished) {
          on_finished(std::nullopt);
        }
        co_return;
      }

      Bytes bytes = std::move(body_result).Value();
      const std::size_t byte_size = bytes.size();
      ImageAsset asset = ImageAsset::FromEncoded(std::move(bytes));
      if (auto self = weak.lock()) {
        self->Insert(key, asset, byte_size);
      }
      if (on_finished) {
        on_finished(std::move(asset));
      }
    } catch (...) {
      if (on_finished) {
        on_finished(std::nullopt);
      }
    }
  });
}

void CoverCacheService::Clear() {
  lru_.clear();
  index_.clear();
  total_bytes_ = 0;
}

void CoverCacheService::Insert(std::string key, ImageAsset asset, std::size_t byte_size) {
  if (key.empty() || !asset.HasValue()) {
    return;
  }
  if (auto found = index_.find(key); found != index_.end()) {
    total_bytes_ -= found->second->byte_size;
    found->second->asset = std::move(asset);
    found->second->byte_size = byte_size;
    total_bytes_ += byte_size;
    lru_.splice(lru_.begin(), lru_, found->second);
    EvictIfNeeded();
    return;
  }
  lru_.push_front(CacheEntry{std::move(key), std::move(asset), byte_size});
  index_.emplace(lru_.front().key, lru_.begin());
  total_bytes_ += byte_size;
  EvictIfNeeded();
}

void CoverCacheService::EvictIfNeeded() {
  while (!lru_.empty() && (lru_.size() > max_entries_ || total_bytes_ > max_bytes_)) {
    const auto& victim = lru_.back();
    total_bytes_ -= victim.byte_size;
    index_.erase(victim.key);
    lru_.pop_back();
  }
}

} // namespace huxerui::videofeed::detail
