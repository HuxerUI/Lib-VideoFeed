#pragma once

/// @file
/// @brief Feed item models covering multi-rendition video sources, covers, and heterogeneous non-video cards.

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <huxerui/color.h>
#include <huxerui/file.h>
#include <huxerui/media_player.h>
#include <huxerui/resource.h>
#include <huxerui/videofeed/types.h>

namespace huxerui::videofeed {

/// @brief Remote HTTP or HTTPS cover poster description cached in memory by VideoFeed.
struct CoverHttpSource {
  /// Absolute HTTP or HTTPS image URL.
  std::string url;
  /// Optional stable cache key overriding url when image URLs contain expiring query signatures.
  std::string cache_key;
  /// Optional HTTP headers forwarded when fetching the cover image.
  std::map<std::string, std::string, std::less<>> headers;
  /// Solid background color displayed while the remote cover image is downloading.
  Color placeholder_color = Color::Black();

  bool operator==(const CoverHttpSource&) const = default;
};

/// @brief Poster image input supporting no cover, a packaged ImageResource, an encoded ImageAsset, a VectorAsset, a
/// decoded Bitmap, or a remote CoverHttpSource.
using CoverSource = std::variant<std::monostate, ImageResource, ImageAsset, VectorAsset, Bitmap, CoverHttpSource>;

/// @brief A single playable video rendition carrying its MediaSource, bitrate hint, and stable cache identity.
///
/// Supply multiple VideoRendition values in VideoFeedMedia::renditions for adaptive multi-bitrate MP4 fallback under
/// constrained networks, or a single rendition for HLS (.m3u8) adaptive streams.
/// @code{.cpp}
/// auto hd = VideoRendition::Http(
///     {.url = "https://cdn.example.com/ep18_1080p.mp4?token=abc", .cache_key = "drama_1024_ep18_1080p"},
///     "1080p",
///     4'500'000);
/// @endcode
class VideoRendition final {
public:
  VideoRendition(const VideoRendition&) = default;
  VideoRendition(VideoRendition&&) noexcept = default;
  VideoRendition& operator=(const VideoRendition&) = default;
  VideoRendition& operator=(VideoRendition&&) noexcept = default;
  ~VideoRendition() = default;

  /// @brief Creates an HTTP or HTTPS rendition eligible for MediaCache disk prefetching.
  /// @param http HTTP source including URL, optional headers, stable cache_key, and MIME hint.
  /// @param quality_id Optional caller-defined quality label such as "1080p", "720p", or "hls".
  /// @param bitrate_bps Optional estimated bitrate in bits per second used for weak-network tier selection.
  /// @return A validated VideoRendition retaining the constructed MediaSource.
  /// @throws std::invalid_argument If http violates MediaHttpSource validation rules.
  static VideoRendition Http(media::MediaHttpSource http, std::string quality_id = {}, std::uint64_t bitrate_bps = 0);

  /// @brief Creates a rendition backed by a local file path.
  /// @param file Accessible local media file.
  /// @param quality_id Optional caller-defined quality label.
  /// @param bitrate_bps Optional estimated bitrate in bits per second.
  /// @return A VideoRendition referencing the local file without disk prefetching.
  static VideoRendition FromFile(File file, std::string quality_id = {}, std::uint64_t bitrate_bps = 0);

  /// @brief Creates a rendition backed by a platform FileReference retaining its access grant.
  /// @param reference Platform-granted file reference.
  /// @param quality_id Optional caller-defined quality label.
  /// @param bitrate_bps Optional estimated bitrate in bits per second.
  /// @return A VideoRendition referencing the file grant without disk prefetching.
  static VideoRendition FromFileReference(FileReference reference, std::string quality_id = {},
                                          std::uint64_t bitrate_bps = 0);

  /// @brief Wraps a preconstructed MediaSource with explicit cache identity and prefetchability flags.
  /// @param source Preconstructed Lib-Media source.
  /// @param cache_key Logical cache key used for equality comparison and prefetch deduplication.
  /// @param prefetchable True when the underlying source is an HTTP(S) stream eligible for MediaCache::Prefetch().
  /// @param quality_id Optional caller-defined quality label.
  /// @param bitrate_bps Optional estimated bitrate in bits per second.
  /// @return A VideoRendition wrapping source.
  static VideoRendition FromSource(media::MediaSource source, std::string cache_key = {}, bool prefetchable = false,
                                   std::string quality_id = {}, std::uint64_t bitrate_bps = 0);

  /// @brief Returns the caller-defined quality label.
  /// @return Quality identifier string, possibly empty.
  const std::string& QualityId() const noexcept { return quality_id_; }

  /// @brief Returns the estimated bitrate in bits per second.
  /// @return Estimated bitrate, or zero if unspecified.
  std::uint64_t BitrateBps() const noexcept { return bitrate_bps_; }

  /// @brief Returns the logical cache key used for MediaCache deduplication and identity comparison.
  /// @return Stable cache key string.
  const std::string& CacheKey() const noexcept { return cache_key_; }

  /// @brief Reports whether this rendition can be prefetched into MediaCache.
  /// @return True for HTTP(S) renditions; false for local files.
  bool IsPrefetchable() const noexcept { return prefetchable_; }

  /// @brief Returns the underlying Lib-Media MediaSource ready for Prepare() or MediaCache::Prefetch().
  /// @return Const reference to the retained MediaSource.
  const media::MediaSource& Source() const noexcept { return *source_; }

  bool operator==(const VideoRendition& other) const noexcept;

private:
  VideoRendition(std::string quality_id, std::uint64_t bitrate_bps, std::string cache_key, bool prefetchable,
                 std::string identity, std::shared_ptr<const media::MediaSource> source);

  std::string quality_id_;
  std::uint64_t bitrate_bps_ = 0;
  std::string cache_key_;
  bool prefetchable_ = false;
  std::string identity_;
  std::shared_ptr<const media::MediaSource> source_;
};

/// @brief Media payload describing one playable vertical-feed video entry.
struct VideoFeedMedia {
  /// One or more playable renditions; multiple MP4 renditions enable automatic bitrate fallback under weak networks.
  std::vector<VideoRendition> renditions;
  /// Poster image rendered before first_frame_rendered and whenever a page does not hold an active player lease.
  CoverSource cover;
  /// Optional known duration hint displayed in seek bars before media metadata finishes loading.
  std::optional<media::MediaTime> duration_hint;
  /// Preferred initial resume position applied the first time this entry is prepared.
  media::MediaTime initial_position{};
  /// Optional known video display aspect ratio (width / height) used to align cover fit before decoding completes.
  std::optional<float> aspect_ratio_hint;
  /// Optional per-item aspect fitting override; falls back to VideoFeedOptions::default_aspect_policy when empty.
  std::optional<VideoAspectPolicy> aspect_policy;
  /// Optional per-item loop override; falls back to VideoFeedEngineOptions::default_looping when empty.
  std::optional<bool> looping;
  /// Whether this entry may be prewarmed in a background player pool slot while adjacent to the active page.
  /// Set to false for locked paid episodes that must not download protected media ahead of unlock.
  bool allow_prewarm = true;

  /// @brief Constructs a single-rendition HTTP video media payload.
  /// @param http HTTP source including URL, headers, cache_key, and MIME type.
  /// @param cover Optional cover poster displayed before first frame rendering.
  /// @return A populated VideoFeedMedia value.
  static VideoFeedMedia Single(media::MediaHttpSource http, CoverSource cover = {});

  /// @brief Constructs a single-rendition local-file video media payload.
  /// @param file Accessible local media file.
  /// @param cover Optional cover poster displayed before first frame rendering.
  /// @return A populated VideoFeedMedia value.
  static VideoFeedMedia Single(File file, CoverSource cover = {});

  /// @brief Constructs a single-rendition video payload from a prebuilt VideoRendition.
  /// @param rendition Playable video rendition.
  /// @param cover Optional cover poster displayed before first frame rendering.
  /// @return A populated VideoFeedMedia value.
  static VideoFeedMedia Single(VideoRendition rendition, CoverSource cover = {});

  bool operator==(const VideoFeedMedia&) const = default;
};

/// @brief Heterogeneous non-video page payload (for example sponsored cards, live promos, or recommendation grids).
///
/// Non-video cards participate in full-screen vertical paging without consuming a MediaPlayer pool slot and without
/// attaching the video gesture interception layer.
struct CustomFeedCard {
  /// Caller-defined card category string dispatched inside VideoFeedSlots::custom_card_builder.
  std::string card_kind;
  /// Optional opaque immutable payload shared into the card builder without copying.
  std::shared_ptr<const void> payload;

  /// @brief Casts the opaque card payload to its concrete immutable type.
  /// @tparam T Exact payload type originally stored in payload.
  /// @return Const pointer to the payload, or nullptr when empty.
  template <class T> const T* PayloadAs() const noexcept {
    return static_cast<const T*>(payload.get());
  }

  bool operator==(const CustomFeedCard&) const = default;
};

/// @brief A single logical entry in a VideoFeed list, holding either a video item or a heterogeneous card.
/// @code{.cpp}
/// FeedItem item{
///     .id = "ep_18",
///     .content = VideoFeedMedia::Single({.url = "https://cdn.example.com/ep18.m3u8", .cache_key = "ep_18"}),
///     .metadata = std::make_shared<EpisodeMeta>(EpisodeMeta{.episode = 18}),
/// };
/// @endcode
struct FeedItem {
  /// Nonempty unique identifier for reconciliation, resume history, prefetch deduplication, and QoE reporting.
  std::string id;
  /// Video media payload or heterogeneous non-video card payload.
  std::variant<VideoFeedMedia, CustomFeedCard> content;
  /// Optional opaque immutable business metadata read inside overlay slots and play interceptors.
  std::shared_ptr<const void> metadata;

  /// @brief Reports whether this entry carries a playable video payload.
  /// @return True when content holds VideoFeedMedia; false for CustomFeedCard.
  bool IsVideo() const noexcept { return std::holds_alternative<VideoFeedMedia>(content); }

  /// @brief Returns the video payload when this entry is a video item.
  /// @return Pointer to VideoFeedMedia, or nullptr for non-video cards.
  const VideoFeedMedia* Video() const noexcept { return std::get_if<VideoFeedMedia>(&content); }

  /// @brief Returns the heterogeneous card payload when this entry is a non-video item.
  /// @return Pointer to CustomFeedCard, or nullptr for video items.
  const CustomFeedCard* Card() const noexcept { return std::get_if<CustomFeedCard>(&content); }

  /// @brief Casts the opaque business metadata pointer to its concrete immutable type.
  /// @tparam T Exact metadata type originally stored in metadata.
  /// @return Const pointer to the metadata, or nullptr when empty.
  template <class T> const T* MetadataAs() const noexcept {
    return static_cast<const T*>(metadata.get());
  }

  bool operator==(const FeedItem&) const = default;
};

} // namespace huxerui::videofeed
