#include "ui/page_stage.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <type_traits>
#include <utility>

#include <huxerui/animation.h>
#include <huxerui/lifecycle.h>
#include <huxerui/media_player.h>
#include <huxerui/paint.h>
#include <huxerui/state.h>
#include <huxerui/task.h>
#include <huxerui/window.h>

#include "core/engine/runtime_service.h"
#include "ui/cover_cache.h"
#include "ui/gesture_arbiter.h"

namespace huxerui::videofeed::detail {

namespace {

ImageFit ResolveMediaFit(VideoAspectPolicy policy, std::optional<Size> video_size,
                         std::optional<float> aspect_ratio_hint, Size viewport_size) noexcept {
  if (policy == VideoAspectPolicy::AlwaysCover) {
    return ImageFit::Cover;
  }
  if (policy == VideoAspectPolicy::AlwaysContain) {
    return ImageFit::Contain;
  }
  // In a landscape viewport, always use Contain so portrait videos are not heavily cropped top/bottom and landscape
  // videos preserve full framing and subtitles across ultrawide or notched displays.
  if (viewport_size.width > viewport_size.height && viewport_size.height > 0.0F) {
    return ImageFit::Contain;
  }
  if (video_size.has_value() && video_size->width > 0.0F && video_size->height > 0.0F) {
    return (video_size->width < video_size->height) ? ImageFit::Cover : ImageFit::Contain;
  }
  if (aspect_ratio_hint.has_value() && std::isfinite(*aspect_ratio_hint) && *aspect_ratio_hint > 0.0F) {
    return (*aspect_ratio_hint < 1.0F) ? ImageFit::Cover : ImageFit::Contain;
  }
  return ImageFit::Cover;
}

[[huxerui::composable]]
View CoverPosterLayer(const CoverSource& cover_source, ImageFit fit, bool visible, bool instant_snap,
                      std::size_t max_cached_covers) {
  auto tasks = UseTaskScope();
  auto remote_asset = UseState(std::optional<ImageAsset>{});
  auto loaded_key = UseState(std::string{});

  Color placeholder = Color::Black();
  if (const auto* http = std::get_if<CoverHttpSource>(&cover_source)) {
    placeholder = http->placeholder_color;
    const std::string key = http->cache_key.empty() ? http->url : http->cache_key;
    Lifecycle(
        [http_copy = *http, key, tasks, remote_asset, loaded_key, max_cached_covers] {
          auto runtime_service = TryGetRuntimeService();
          auto cache = runtime_service ? runtime_service->CoverCache() : std::make_shared<CoverCacheService>(max_cached_covers);
          cache->SetLimits(max_cached_covers, 24ull * 1024ull * 1024ull);
          if (auto cached = cache->Lookup(key)) {
            loaded_key = key;
            remote_asset = std::move(cached);
            return std::function<void()>([] {});
          }
          auto handle = cache->FetchAsync(http_copy, tasks, [key, remote_asset, loaded_key](std::optional<ImageAsset> asset) {
            if (asset.has_value()) {
              loaded_key = key;
              remote_asset = std::move(asset);
            }
          });
          return std::function<void()>([handle]() mutable { handle.Cancel(); });
        },
        key);
  }

  View poster = Canvas([](PaintContext&, Size) {}).With(Background(placeholder));
  std::visit(
      [&](const auto& src) {
        using T = std::decay_t<decltype(src)>;
        if constexpr (std::is_same_v<T, ImageResource> || std::is_same_v<T, ImageAsset> ||
                      std::is_same_v<T, VectorAsset> || std::is_same_v<T, Bitmap>) {
          poster = Image(src)
                       .Fit(fit)
                       .Align(HorizontalAlignment::Center, VerticalAlignment::Center)
                       .With(Background(placeholder));
        } else if constexpr (std::is_same_v<T, CoverHttpSource>) {
          const std::string key = src.cache_key.empty() ? src.url : src.cache_key;
          const std::optional<ImageAsset> current = remote_asset;
          if (current.has_value() && loaded_key.Get() == key) {
            poster = Image(*current)
                         .Fit(fit)
                         .Align(HorizontalAlignment::Center, VerticalAlignment::Center)
                         .With(Background(placeholder));
          }
        }
      },
      cover_source);

  if (instant_snap) {
    return std::move(poster).With(Opacity(AnimateTo(visible ? 1.0F : 0.0F, SnapSpec{})));
  }
  return std::move(poster).With(Opacity(AnimateTo(visible ? 1.0F : 0.0F, TweenSpec{.duration = 0.12, .easing = Easing::EaseOut})));
}

View DefaultStatusOverlay(const VideoOverlayContext& ctx, const VideoFeedSnapshot& snap) {
  std::vector<View> layers;

  if (ctx.is_speed_boosting) {
    char label[32]{};
    std::snprintf(label, sizeof(label), "%.1fx", snap.effective_playback_rate);
    layers.push_back(
        Column {
          Row {
            Spacer(),
            Text(std::string(label) + " Speed")
                .Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::SemiBold), .foreground = Color::White()})
                .With(
                    Padding(EdgeInsets::Symmetric(12.0F, 6.0F)),
                    Background(Color::Rgb(0, 0, 0, 0.58F)),
                    CornerRadius(16.0F)
                ),
            Spacer(),
          }.With(
              Padding(EdgeInsets{.top = ctx.IsLandscape() ? 16.0F : 48.0F}),
              SafeAreaPadding{.top = true, .right = true, .bottom = false, .left = true}
          ),
          Spacer(),
        });
  }

  if (ctx.is_primary && ctx.phase == FeedPlaybackPhase::Paused && snap.paused_by_user) {
    layers.push_back(
        Stack {
          Canvas([](PaintContext& paint, Size size) {
            const float cx = size.width * 0.5F;
            const float cy = size.height * 0.5F;
            paint.DrawCircle(Point{cx, cy}, 34.0F, Color::Rgb(0, 0, 0, 0.42F));
            Path triangle;
            triangle.MoveTo(Point{cx - 10.0F, cy - 15.0F})
                .LineTo(Point{cx + 16.0F, cy})
                .LineTo(Point{cx - 10.0F, cy + 15.0F})
                .Close();
            paint.FillPath(triangle, Color::Rgb(255, 255, 255, 0.92F));
          }).With(Frame{.width = 76.0F, .height = 76.0F}),
        }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center)));
  } else if (ctx.is_primary && (ctx.phase == FeedPlaybackPhase::Buffering ||
                                ctx.phase == FeedPlaybackPhase::InterceptPending)) {
    layers.push_back(
        Stack {
          ProgressCircle().With(Frame{.width = 32.0F, .height = 32.0F}),
        }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center)));
  } else if (ctx.is_primary && ctx.phase == FeedPlaybackPhase::Failed) {
    const auto ctrl = ctx.controller;
    layers.push_back(
        Stack {
          Column {
            Text("Playback failed")
                .Style(TextStyle{.font = Font::System(15.0F).WithWeight(FontWeight::SemiBold), .foreground = Color::White()}),
            Stack {
              Text("Retry")
                  .Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::SemiBold),
                                   .foreground = Color::White()}),
            }
                .With(
                    Padding(EdgeInsets::Symmetric(20.0F, 8.0F)),
                    Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                    Background(Color::Rgb(255, 255, 255, 0.18F)),
                    CornerRadius(16.0F),
                    Border{.color = Color::Rgb(255, 255, 255, 0.24F), .width = 1.0F},
                    PointerCursor(PointerCursorKind::Hand)
                )
                .OnClick([ctrl] { ctrl.RetryCurrent(); }),
          }.With(
              Spacing(12.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Padding(EdgeInsets::Symmetric(24.0F, 18.0F)),
              Background(Color::Rgb(16, 18, 26, 0.84F)),
              CornerRadius(16.0F),
              Border{.color = Color::Rgb(255, 255, 255, 0.14F), .width = 1.0F}
          ),
        }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center)));
  }

  return Stack(std::move(layers)).With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));
}

View DefaultInterceptOverlay(const InterceptOverlayContext& ctx) {
  return Stack {
    Column {
      Text("Content locked")
          .Style(TextStyle{.font = Font::System(17.0F).WithWeight(FontWeight::SemiBold), .foreground = Color::White()}),
      Text(ctx.reason_code)
          .Style(TextStyle{.font = Font::System(13.0F), .foreground = Color::Rgb(255, 255, 255, 0.78F)}),
    }.With(
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Padding(20.0F),
        Background(Color::Rgb(0, 0, 0, 0.72F)),
        CornerRadius(14.0F)
    ),
  }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center));
}

} // namespace

[[huxerui::composable]]
View BuildFeedPageStage(std::shared_ptr<FeedEngine> engine, std::shared_ptr<PagerSharedState> pager_shared,
                        VideoFeedController controller, std::size_t index, FeedItem item, VideoFeedOptions options,
                        std::function<void(const DoubleTapLikeEvent&)> on_double_tap_like) {
  const VideoFeedSnapshot snap = controller.Snapshot();
  // Subscribe to engine viewport updates so pages recompose when PrepareGeometry publishes a resize, while preferring
  // pager_shared->viewport_size so Frame 1 of an orientation switch already composes with live layout dimensions.
  Size viewport_size = engine->ViewportSize();
  if (pager_shared && pager_shared->viewport_size.width > 0.0F && pager_shared->viewport_size.height > 0.0F) {
    viewport_size = pager_shared->viewport_size;
  }
  const bool is_primary = (snap.current_item_id == item.id);

  // Heterogeneous non-video card: bypass video surface, cover fade, and video gesture arbiter completely.
  if (const auto* card = item.Card()) {
    if (options.slots.custom_card_builder) {
      return options.slots.custom_card_builder(CustomCardContext{
          .index = index,
          .item = item,
          .card = *card,
          .is_primary = is_primary,
          .controller = controller,
          .viewport_size = viewport_size,
      });
    }
    return Stack {
      Text(card->card_kind.empty() ? "Custom card" : card->card_kind)
          .Style(TextStyle{.font = Font::System(16.0F), .foreground = Color::White()}),
    }.With(Background(Color::Black()), Align(HorizontalAlignment::Center, VerticalAlignment::Center));
  }

  // Subscribe to pool slot lease & first-frame transitions for this page.
  (void)engine->ObserveSlotsRevision();
  const PageRenderBinding binding = engine->RenderBindingForItem(item.id);
  const auto& video = *item.Video();

  auto tasks = UseTaskScope();
  auto cover_unmounted = UseState(false);

  const bool video_ready_on_screen = binding.has_slot && binding.first_frame_rendered &&
                                     !(is_primary && snap.phase == FeedPlaybackPhase::BlockedByGuard);

  // Unmount the cover image after its 120ms fade completes to avoid 2x full-screen GPU overdraw during playback.
  Lifecycle(
      [video_ready_on_screen, skip_fade = binding.skip_cover_fade, tasks, cover_unmounted] {
        if (!video_ready_on_screen) {
          cover_unmounted = false;
          return std::function<void()>([] {});
        }
        if (skip_fade) {
          cover_unmounted = true;
          return std::function<void()>([] {});
        }
        auto handle = tasks.Launch([cover_unmounted]() -> Task<void> {
          co_await Delay(std::chrono::milliseconds(140));
          cover_unmounted = true;
        });
        return std::function<void()>([handle]() mutable { handle.Cancel(); });
      },
      video_ready_on_screen, binding.skip_cover_fade);

  const VideoAspectPolicy aspect_policy = video.aspect_policy.value_or(options.default_aspect_policy);
  const ImageFit fit = ResolveMediaFit(aspect_policy, binding.video_size, video.aspect_ratio_hint, viewport_size);

  std::vector<View> stage_layers;
  stage_layers.reserve(6);

  // Layer 1: Unified ExternalTexture VideoSurface (transparent before first frame, zero stale-frame flash).
  if (binding.has_slot) {
    if (binding.native_player.has_value()) {
      stage_layers.push_back(media::VideoSurface(
          *binding.native_player,
          media::VideoSurfaceProperties{
              .fit = fit,
              .horizontal_alignment = HorizontalAlignment::Center,
              .vertical_alignment = VerticalAlignment::Center,
          }).Key("videofeed.video." + item.id));
    } else if (binding.texture) {
      stage_layers.push_back(Image(binding.texture)
                                 .Fit(fit)
                                 .Align(HorizontalAlignment::Center, VerticalAlignment::Center)
                                 .Key("videofeed.video." + item.id));
    }
  }

  // Layer 2: Cover poster image fading out cleanly on first_frame_rendered and unmounting once fully faded.
  const bool keep_cover_mounted = !cover_unmounted.Get() || !video_ready_on_screen;
  if (keep_cover_mounted && !(video_ready_on_screen && binding.skip_cover_fade)) {
    stage_layers.push_back(
        CoverPosterLayer(video.cover, fit, !video_ready_on_screen, !video_ready_on_screen, options.max_cached_covers)
            .Key("videofeed.cover." + item.id));
  }

  const FeedPlaybackPhase page_phase = is_primary ? snap.phase : binding.phase;
  const bool blocked = is_primary && snap.phase == FeedPlaybackPhase::BlockedByGuard;

  // Layer 3: Universal video gesture layer (single-tap disambiguation, double-tap combo like, long-press 2x).
  if (!blocked) {
    stage_layers.push_back(
        BuildVideoGestureLayer(engine, index, item.id, options.gestures, std::move(on_double_tap_like))
            .Key("videofeed.gestures." + item.id));
  }

  const VideoOverlayContext overlay_ctx{
      .index = index,
      .item = item,
      .controller = controller,
      .is_primary = is_primary,
      .phase = page_phase,
      .is_speed_boosting = is_primary && snap.is_speed_boosting,
      .is_scrubbing = is_primary && snap.is_scrubbing,
      .viewport_size = viewport_size,
  };

  // Layer 4: Pluggable business foreground overlay & playback status feedback.
  if (options.slots.page_overlay) {
    stage_layers.push_back(
        Stack {
          options.slots.page_overlay(overlay_ctx),
        }
            .Key("videofeed.page_overlay." + item.id)
            .With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch)));
  }
  if (options.slots.status_overlay) {
    stage_layers.push_back(
        Stack {
          options.slots.status_overlay(overlay_ctx),
        }
            .Key("videofeed.status_overlay." + item.id)
            .With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch)));
  } else {
    stage_layers.push_back(DefaultStatusOverlay(overlay_ctx, snap).Key("videofeed.status_overlay." + item.id));
  }

  // Layer 5: Paywall / trial-limit interception guard overlay.
  if (blocked) {
    const InterceptOverlayContext intercept_ctx{
        .index = index,
        .item = item,
        .ticket_id = snap.active_intercept_ticket.value_or(0),
        .reason_code = snap.intercept_reason_code.value_or("locked"),
        .controller = controller,
        .viewport_size = viewport_size,
    };
    if (options.slots.intercept_overlay) {
      stage_layers.push_back(
          Stack {
            options.slots.intercept_overlay(intercept_ctx),
          }
              .Key("videofeed.intercept_overlay." + item.id)
              .With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch)));
    } else {
      stage_layers.push_back(DefaultInterceptOverlay(intercept_ctx).Key("videofeed.intercept_overlay." + item.id));
    }
  }

  // Layer 6: Bottom-edge horizontal scrub bar (above gesture layer so horizontal drags cleanly win PointerSession).
  if (is_primary && !blocked) {
    if (options.slots.bottom_bar_overlay) {
      stage_layers.push_back(
          Column {
            Spacer(),
            options.slots.bottom_bar_overlay(overlay_ctx),
          }
              .Key("videofeed.bottom_bar." + item.id)
              .With(CrossAlign(CrossAxisAlignment::Stretch)));
    } else if (options.gestures.enable_bottom_seek_bar) {
      stage_layers.push_back(
          Column {
            Spacer(),
            VideoFeedSeekBar(controller, options.gestures.seek_scrub_policy),
          }
              .Key("videofeed.bottom_bar." + item.id)
              .With(CrossAlign(CrossAxisAlignment::Stretch)));
    }
  }

  return Stack(std::move(stage_layers))
      .With(
          Background(Color::Black()),
          Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
          ClipChildren()
      );
}

} // namespace huxerui::videofeed::detail
