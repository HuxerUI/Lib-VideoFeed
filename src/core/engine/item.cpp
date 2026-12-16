#include <huxerui/videofeed/item.h>

#include <atomic>
#include <utility>

namespace huxerui::videofeed {

namespace {

std::uint64_t NextRenditionIdentity() noexcept {
  static std::atomic<std::uint64_t> counter{1};
  return counter.fetch_add(1, std::memory_order_relaxed);
}

std::string MakeHttpIdentity(const media::MediaHttpSource& http) {
  std::string identity = "http:";
  identity += http.cache_key.empty() ? http.url : http.cache_key;
  identity += "|";
  identity += http.url;
  identity += "|";
  identity += http.mime_type;
  for (const auto& [name, value] : http.headers) {
    identity += "|";
    identity += name;
    identity += "=";
    identity += value;
  }
  return identity;
}

} // namespace

VideoRendition::VideoRendition(std::string quality_id, std::uint64_t bitrate_bps, std::string cache_key,
                               bool prefetchable, std::string identity,
                               std::shared_ptr<const media::MediaSource> source)
    : quality_id_(std::move(quality_id)),
      bitrate_bps_(bitrate_bps),
      cache_key_(std::move(cache_key)),
      prefetchable_(prefetchable),
      identity_(std::move(identity)),
      source_(std::move(source)) {}

VideoRendition VideoRendition::Http(media::MediaHttpSource http, std::string quality_id, std::uint64_t bitrate_bps) {
  std::string key = http.cache_key.empty() ? http.url : http.cache_key;
  std::string identity = MakeHttpIdentity(http);
  auto source = std::make_shared<const media::MediaSource>(std::move(http));
  return VideoRendition(std::move(quality_id), bitrate_bps, std::move(key), true, std::move(identity),
                        std::move(source));
}

VideoRendition VideoRendition::FromFile(File file, std::string quality_id, std::uint64_t bitrate_bps) {
  std::string key = file.Path();
  std::string identity = "file:" + key;
  auto source = std::make_shared<const media::MediaSource>(std::move(file));
  return VideoRendition(std::move(quality_id), bitrate_bps, std::move(key), false, std::move(identity),
                        std::move(source));
}

VideoRendition VideoRendition::FromFileReference(FileReference reference, std::string quality_id,
                                                 std::uint64_t bitrate_bps) {
  std::string key = reference.Name();
  std::string identity = "fileref:" + key + "#" + std::to_string(NextRenditionIdentity());
  auto source = std::make_shared<const media::MediaSource>(std::move(reference));
  return VideoRendition(std::move(quality_id), bitrate_bps, std::move(key), false, std::move(identity),
                        std::move(source));
}

VideoRendition VideoRendition::FromSource(media::MediaSource source, std::string cache_key, bool prefetchable,
                                          std::string quality_id, std::uint64_t bitrate_bps) {
  std::string identity =
      "source:" + cache_key + "#" + std::to_string(NextRenditionIdentity());
  auto wrapped = std::make_shared<const media::MediaSource>(std::move(source));
  return VideoRendition(std::move(quality_id), bitrate_bps, std::move(cache_key), prefetchable, std::move(identity),
                        std::move(wrapped));
}

bool VideoRendition::operator==(const VideoRendition& other) const noexcept {
  return quality_id_ == other.quality_id_ && bitrate_bps_ == other.bitrate_bps_ && cache_key_ == other.cache_key_ &&
         prefetchable_ == other.prefetchable_ && identity_ == other.identity_;
}

VideoFeedMedia VideoFeedMedia::Single(media::MediaHttpSource http, CoverSource cover) {
  VideoFeedMedia media_item;
  media_item.renditions.push_back(VideoRendition::Http(std::move(http)));
  media_item.cover = std::move(cover);
  return media_item;
}

VideoFeedMedia VideoFeedMedia::Single(File file, CoverSource cover) {
  VideoFeedMedia media_item;
  media_item.renditions.push_back(VideoRendition::FromFile(std::move(file)));
  media_item.cover = std::move(cover);
  return media_item;
}

VideoFeedMedia VideoFeedMedia::Single(VideoRendition rendition, CoverSource cover) {
  VideoFeedMedia media_item;
  media_item.renditions.push_back(std::move(rendition));
  media_item.cover = std::move(cover);
  return media_item;
}

} // namespace huxerui::videofeed
