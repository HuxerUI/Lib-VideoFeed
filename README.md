# Lib-VideoFeed

Lib-VideoFeed is a C++20 vertical full-screen swipe video feed player library for
[HuxerUI](https://github.com/HuxerUI/HuxerUI). Built on `HuxerUI` and `HuxerUI::Media`
([Lib-Media](https://github.com/HuxerUI/Lib-Media)), it targets short-video feeds, Reels, short dramas, and product
video streams with instant first-frame start, zero-black-screen page transitions, smooth 60 FPS vertical paging, and
bounded hardware decoder usage on low-memory devices.

- CMake target: `HuxerUI::VideoFeed`
- C++ namespace: `huxerui::videofeed`
- Umbrella header: `<huxerui/videofeed.h>`
- Android Library ID: `org.huxerui.lib.videofeed`

## Showcase

![A double tap likes a surfing clip, a swipe opens the next video, and a long press doubles the playback speed](docs/showcase/swipe-and-hold.webp)

Double-tap to like the first clip, then swipe up to the next one. Hold for **2× playback** and
release to return to normal speed. Swipe back to see that the first clip is still liked.

Footage by [Lukas Faust](https://www.pexels.com/video/surfer-19677277/) and
[Kampus Production](https://www.pexels.com/video/a-man-enjoying-paddling-on-a-surfboard-8154479/) on Pexels.

## Integration

Use CMake 3.20 or later and load the HuxerUI SDK with `find_package(HuxerUI CONFIG REQUIRED)`. Add **one** of the
following calls after creating your application's CMake target. Linking `HuxerUI::VideoFeed` transitively links
`HuxerUI::Media`.

### Git tag

Set `LIB_VIDEOFEED_TAG` to an existing [Lib-VideoFeed Git tag](https://github.com/HuxerUI/Lib-VideoFeed/tags), such as
a release tag. Pass the plain tag name, for example through the CMake cache. Use the commit form below when pinning an
untagged revision.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::VideoFeed
    URL "https://github.com/HuxerUI/Lib-VideoFeed.git"
    TAG "${LIB_VIDEOFEED_TAG}"
)
```

### Git commit

Use the full 40-character SHA to pin a specific revision that provides the APIs your application needs.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::VideoFeed
    URL "https://github.com/HuxerUI/Lib-VideoFeed.git"
    COMMIT "<40-character-commit-sha>"
)
```

> [!NOTE]
> On Android, ensure your application's `AndroidManifest.xml` declares `android.permission.INTERNET` for remote streams,
> and allows cleartext loopback traffic (`127.0.0.1`) on Android 9+ when using `MediaCache` disk caching and
> prefetching.

## Quick start

Register both `huxerui::media::Install` and `huxerui::videofeed::Install` once in `AppOptions::application_hooks`. Place
composable functions in a HuxerUI codegen-enabled source file.

```cpp
#include <huxerui/huxerui.h>
#include <huxerui/media_player.h>
#include <huxerui/videofeed.h>

#include <string>
#include <unordered_set>
#include <vector>

using namespace huxerui;
using namespace huxerui::videofeed;

[[huxerui::composable]]
View FeedScreen() {
  auto liked_ids = UseState(std::unordered_set<std::string>{});
  auto items = UseState(std::vector<FeedItem>{
      FeedItem{
          .id = "clip_01",
          .content = VideoFeedMedia::Single(
              media::MediaHttpSource{
                  .url = "https://cdn.example.com/clip_01.mp4",
                  .cache_key = "clip_01",
              },
              CoverHttpSource{
                  .url = "https://cdn.example.com/clip_01_cover.jpg",
                  .cache_key = "cover_clip_01",
              }),
      },
      FeedItem{
          .id = "clip_02",
          .content = VideoFeedMedia::Single(
              media::MediaHttpSource{
                  .url = "https://cdn.example.com/clip_02.m3u8",
                  .cache_key = "clip_02",
                  .mime_type = "application/x-mpegURL",
              }),
      },
  });

  auto feed = UseVideoFeed({
      .player_pool_size = 3,
      .default_looping = true,
  });

  const std::vector<FeedItem>& current_items = items;
  return VideoFeed(
             feed,
             current_items,
             {
                 .slots = {
                     .page_overlay = [liked_ids](const VideoOverlayContext& ctx) {
                       const bool liked = liked_ids->contains(ctx.item.id);
                       return Column {
                         Spacer(),
                         Text(liked ? "Liked" : "Double-tap to like")
                             .Style(TextStyle{.font = Font::System(14.0F), .foreground = Color::White()})
                             .With(Padding(16.0F)),
                       };
                     },
                 },
             })
      .With(Grow(1.0F))
      .On<VideoFeedEvents::DoubleTapLiked>([liked_ids](const DoubleTapLikeEvent& ev) {
        liked_ids.Update([&](auto& set) { set.insert(ev.item_id); });
      })
      .On<VideoFeedEvents::FirstFrameRendered>([](const TtffReport& report) {
        // report.user_perceived_ttff, report.hit_kind (ColdMiss / DiskCacheHit / WarmFirstFrameHit / CrossRouteHandoff)
      });
}

View App() {
  return FeedScreen();
}

const Application application{
    App,
    {
        .application_hooks = {
            huxerui::media::Install,
            huxerui::videofeed::Install,
        },
    },
};
```

Use `UseVideoFeed()` for composition-scoped feeds, or `VideoFeedController::Create()` to prewarm a feed before route
navigation and manage cross-route handoff imperatively.

## Capabilities

| Use case | Public API |
| --- | --- |
| Headless feed controller, player pool, resume memory, and programmatic episode jumps | `VideoFeedController`, `VideoFeedEngineOptions`, `JumpOptions`, `UseVideoFeed()`. [Controller API](include/huxerui/videofeed/controller.h) |
| Low-frequency status snapshots, progress extrapolation, and imperative RAII subscriptions | `VideoFeedSnapshot`, `VideoFeedProgress`, `Snapshot()`, `EstimatedPosition()`, `Subscribe*()`. [Controller API](include/huxerui/videofeed/controller.h) |
| Multi-rendition HTTP/HLS/file media, flattened cover posters, and heterogeneous non-video cards | `FeedItem`, `VideoFeedMedia`, `VideoRendition`, `CoverSource`, `CoverHttpSource`, `CustomFeedCard`. [Item API](include/huxerui/videofeed/item.h) |
| Pre-playback gating, bounded free trials, paywalls, and in-place unlock without reload | `PlayInterceptor`, `InterceptAllow`, `InterceptAllowTrial`, `InterceptBlock`, `InterceptDeferAsync`, `ResolveInterception()`. [Interceptor API](include/huxerui/videofeed/interceptor.h) |
| Zero-black-screen cross-route playback handoff between distinct feeds or routes | `CheckoutActivePlayback()`, `AdoptPlayback()`, `PlaybackLease`. [Controller API](include/huxerui/videofeed/controller.h) |
| Pluggable page, status, intercept, viewport, custom-card slots, and bottom seek bar | `VideoFeedSlots`, `VideoFeedSeekBar()`, `VideoOverlayContext`, `InterceptOverlayContext`, `CustomCardContext`. [Slots API](include/huxerui/videofeed/slots.h) |
| Vertical swipe paging, single/double-tap disambiguation, long-press speed boost, and QoE events | `VideoFeed()`, `VideoFeedOptions`, `GestureOptions`, `VideoFeedEvents`, `TtffReport`, `StallReport`, `PlaybackSummaryReport`. [Options](include/huxerui/videofeed/options.h) · [Events](include/huxerui/videofeed/events.h) |

## Architecture

Lib-VideoFeed separates playback scheduling from HuxerUI presentation into two layers:

- **Headless core (`src/core/policy`, `src/core/engine`)**:
  - **Fixed-capacity `MediaPlayer` pool** (`player_pool_size` in `[1, 3]`): reuses warm sessions across `Prepare()`,
    isolates stale asynchronous callbacks with monotonic `lease_epoch` tokens, looks past heterogeneous `CustomFeedCard`
    entries when prewarming neighbors, and shrinks gracefully under hardware decoder exhaustion.
  - **Swipe & bandwidth discipline**: enforces a Primary First-Frame Bandwidth Lock so background prefetching and
    neighbor preparation never starve the active page's TTFF; defers neighbor `MediaPlayer` creation until vertical snap
    settlement (`OnUserPageSettled`) to keep paging animations at 60 FPS; debounces rapid multi-page flings; and drives
    serial `MediaCache::Prefetch()` with direction reversal preemption and weak-network rendition fallback.
  - **Multi-source pause coordination**: combines user pause, app backgrounding, window hiding, route/tab inactivity
    (`VideoFeedOptions::is_active`), RAII `PlaybackHold` tokens, and platform interruptions through a 6-bit
    `PauseReason` bitmask so automatic foreground resumption never overrides an explicit user pause.
  - **QoE & recovery**: distinguishes perceived TTFF from backend prepare duration, filters user seek stalls from real
    mid-playback rebuffering, tracks completion and abandonment, backs off on transient network failures, and invokes
    `MediaSourceResolver` on HTTP 403 expiration while preserving `cache_key`.
- **HuxerUI presentation layer (`src/ui`)**:
  - **3-slot virtualized pager**: renders only `[N - 1, N, N + 1]` via `VirtualLayout` with single-page drag clamping,
    edge overscroll, velocity-aware snap commit, desktop wheel paging, and `BeforePageChange` veto support.
  - **Seamless `ExternalTexture` stage**: renders `media::VideoSurface` frame-locked with paging, fades the cover poster
    over 120ms once `first_frame_rendered` fires, and unmounts the cover after fade completion to eliminate steady-state
    overdraw.
  - **Gesture arbitration & isolated seek bar**: disambiguates single-tap pause from double-tap combo likes without
    false pauses, supports long-press temporary speed boost (`PreferCleanMode()`), and isolates `VideoFeedSeekBar`
    timeline painting (`EstimatedPosition()`) from parent recomposition.

## Platform support

Playback and disk caching delegate directly to `HuxerUI::Media`:

| Platform | Underlying playback backend | Disk cache & prefetch (`MediaCache`) |
| --- | --- | --- |
| Android | Media3 ExoPlayer (`ExternalTexture`) | Supported (MP4 & HLS; API 23+) |
| iOS | AVFoundation (`ExternalTexture`) | Supported (MP4 & HLS) |
| macOS | AVFoundation (`ExternalTexture`) | Supported (MP4 & HLS) |
| Windows | Media Foundation (`ExternalTexture`) | Supported (MP4 & HLS) |
| Linux | GTK / GStreamer (`ExternalTexture`) | Supported (MP4 & HLS) |
| Web | HTML media elements | Playback only (`Prefetch` reports `Unsupported`) |

> [!TIP]
> Avoid placing real-time `Backdrop(BackdropFilter::GaussianBlur(...))` modifiers directly over continuously updating
> `ExternalTexture` video surfaces in page overlays, as software/readback blur passes can severely impact UI-thread
> frame times on mobile GPUs. Prefer translucent solid fills or gradients with subtle borders.

## Preview

The [preview app](examples/preview) opens with the two surfing videos shown above. It streams the clips from
Pexels and requires an internet connection. Tap the metrics icon to show playback statistics.

The app demonstrates a full-screen multi-tab feed (`For You` and `Short Drama`) including
9:16 portrait MP4s, 16:9 landscape auto-contain fallback, HLS `.m3u8` playback, heterogeneous editorial cards,
double-tap combo likes, long-press 2x speed boost, bottom-edge `Fast -> Exact` scrubbing, a 40-episode drawer with
direct jump-and-resume (`JumpTo`), 15-second VIP trial gating with in-place unlock (`ResolveInterception`), cross-route
`CheckoutActivePlayback()` / `AdoptPlayback()` handoff, and a live QoE telemetry pill.

From a Lib-VideoFeed checkout, run the preview app for a target platform supported by your SDK and toolchain:

```sh
cd examples/preview
huxerui run macos --config debug
```

## Testing

Build and run the headless policy test suite (`videofeed_policy_tests`) and windowless `HuxerUI::testing` UI
integration suite (`videofeed_ui_tests`) from the repository root:

```sh
cmake -S . -B build -G Ninja \
    -DHUXERUI_HOME=/path/to/huxerui-sdk \
    -DHUXERUI_VIDEOFEED_BUILD_TESTS=ON \
    -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

## License

Lib-VideoFeed is distributed under the [MIT License](LICENSE).
