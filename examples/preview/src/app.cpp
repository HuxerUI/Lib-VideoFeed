#include <huxerui/huxerui.h>
#include <huxerui/media_player.h>
#include <huxerui/videofeed.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace huxerui;
using namespace huxerui::videofeed;

namespace {

struct VideoMeta {
  std::string author;
  std::string initials;
  std::string caption;
  std::string tag;
  Color avatar_start = Color::Rgb(254, 44, 85);
  Color avatar_end = Color::Rgb(118, 75, 255);
  int initial_likes = 0;
  std::optional<std::size_t> drama_episode_index;
  std::string drama_series_title;
  int drama_total_episodes = 0;
};

struct DramaEpisodeMeta {
  int episode_number = 1;
  int total_episodes = 40;
  std::string series_title;
  std::string subtitle;
  bool is_vip = false;
  double trial_seconds = 0.0;
};

struct PromoCardPayload {
  std::string badge;
  std::string headline;
  std::string subtitle;
  std::string cta_label;
};

struct DramaRoute {
  std::string series_id;
  std::size_t initial_episode_index = 0;

  bool operator==(const DramaRoute&) const = default;
};

struct HandoffCarrier {
  PlaybackLease lease;
};

std::string HitKindName(PrewarmHitKind kind) {
  switch (kind) {
    case PrewarmHitKind::ColdMiss:
      return "ColdMiss";
    case PrewarmHitKind::DiskCacheHit:
      return "DiskCache";
    case PrewarmHitKind::PrewarmInFlight:
      return "InFlight";
    case PrewarmHitKind::WarmFirstFrameHit:
      return "WarmHit";
    case PrewarmHitKind::CrossRouteHandoff:
      return "Handoff";
  }
  return "Unknown";
}

std::string FormatCount(int count) {
  if (count >= 10000) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1fw", static_cast<double>(count) / 10000.0);
    return std::string(buf);
  }
  if (count >= 1000) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1fk", static_cast<double>(count) / 1000.0);
    return std::string(buf);
  }
  return std::to_string(count);
}

std::string FormatRateLabel(double rate) {
  if (std::abs(rate - 1.0) < 0.05) {
    return "1x";
  }
  if (std::abs(rate - 2.0) < 0.05) {
    return "2x";
  }
  char buf[16]{};
  std::snprintf(buf, sizeof(buf), "%.1fx", rate);
  return std::string(buf);
}

double NextPlaybackRate(double current) {
  if (current < 1.25) {
    return 1.5;
  }
  if (current < 1.75) {
    return 2.0;
  }
  return 1.0;
}

// --- Custom crisp vector icons drawn directly via Canvas (no bulky Button chrome) ---

View HeartIcon(bool filled, float size = 28.0F) {
  return Canvas([filled](PaintContext& paint, Size s) {
           const float w = s.width;
           const float h = s.height;
           Path heart;
           heart.MoveTo({w * 0.50F, h * 0.86F})
               .CubicTo({w * 0.16F, h * 0.62F}, {w * 0.06F, h * 0.36F}, {w * 0.22F, h * 0.21F})
               .CubicTo({w * 0.34F, h * 0.10F}, {w * 0.47F, h * 0.18F}, {w * 0.50F, h * 0.30F})
               .CubicTo({w * 0.53F, h * 0.18F}, {w * 0.66F, h * 0.10F}, {w * 0.78F, h * 0.21F})
               .CubicTo({w * 0.94F, h * 0.36F}, {w * 0.84F, h * 0.62F}, {w * 0.50F, h * 0.86F})
               .Close();
           if (filled) {
             paint.FillPath(heart, Color::Rgb(254, 44, 85));
           } else {
             paint.FillPath(heart, Color::Rgb(255, 255, 255, 0.94F));
           }
         })
      .With(Frame{.width = size, .height = size});
}

View SpeakerIcon(bool muted, float size = 24.0F) {
  return Canvas([muted](PaintContext& paint, Size s) {
           const float w = s.width;
           const float h = s.height;
           const Color fg = Color::Rgb(255, 255, 255, 0.95F);
           Path body;
           body.MoveTo({w * 0.14F, h * 0.38F})
               .LineTo({w * 0.34F, h * 0.38F})
               .LineTo({w * 0.56F, h * 0.20F})
               .LineTo({w * 0.56F, h * 0.80F})
               .LineTo({w * 0.34F, h * 0.62F})
               .LineTo({w * 0.14F, h * 0.62F})
               .Close();
           paint.FillPath(body, fg);

           const StrokeStyle stroke{.width = 2.0F, .cap = StrokeCap::Round, .join = StrokeJoin::Round};
           if (muted) {
             Path slash;
             slash.MoveTo({w * 0.68F, h * 0.34F}).LineTo({w * 0.90F, h * 0.66F});
             slash.MoveTo({w * 0.90F, h * 0.34F}).LineTo({w * 0.68F, h * 0.66F});
             paint.StrokePath(slash, Color::Rgb(255, 92, 118), stroke);
           } else {
             Path waves;
             waves.MoveTo({w * 0.68F, h * 0.36F})
                 .QuadraticTo({w * 0.78F, h * 0.50F}, {w * 0.68F, h * 0.64F});
             waves.MoveTo({w * 0.78F, h * 0.24F})
                 .QuadraticTo({w * 0.94F, h * 0.50F}, {w * 0.78F, h * 0.76F});
             paint.StrokePath(waves, fg, stroke);
           }
         })
      .With(Frame{.width = size, .height = size});
}

View EpisodesIcon(float size = 24.0F) {
  return Canvas([](PaintContext& paint, Size s) {
           const float w = s.width;
           const float h = s.height;
           const StrokeStyle stroke{.width = 2.0F, .cap = StrokeCap::Round, .join = StrokeJoin::Round};
           Path top_layer;
           top_layer.MoveTo({w * 0.50F, h * 0.16F})
               .LineTo({w * 0.86F, h * 0.34F})
               .LineTo({w * 0.50F, h * 0.52F})
               .LineTo({w * 0.14F, h * 0.34F})
               .Close();
           paint.FillPath(top_layer, Color::Rgb(255, 255, 255, 0.92F));

           Path mid;
           mid.MoveTo({w * 0.16F, h * 0.52F})
               .LineTo({w * 0.50F, h * 0.69F})
               .LineTo({w * 0.84F, h * 0.52F});
           paint.StrokePath(mid, Color::Rgb(255, 255, 255, 0.85F), stroke);

           Path bot;
           bot.MoveTo({w * 0.16F, h * 0.69F})
               .LineTo({w * 0.50F, h * 0.86F})
               .LineTo({w * 0.84F, h * 0.69F});
           paint.StrokePath(bot, Color::Rgb(255, 255, 255, 0.62F), stroke);
         })
      .With(Frame{.width = size, .height = size});
}

View BackChevronIcon(float size = 20.0F) {
  return Canvas([](PaintContext& paint, Size s) {
           const float w = s.width;
           const float h = s.height;
           Path chevron;
           chevron.MoveTo({w * 0.64F, h * 0.20F})
               .LineTo({w * 0.32F, h * 0.50F})
               .LineTo({w * 0.64F, h * 0.80F});
           paint.StrokePath(chevron, Color::White(),
                            StrokeStyle{.width = 2.2F, .cap = StrokeCap::Round, .join = StrokeJoin::Round});
         })
      .With(Frame{.width = size, .height = size});
}

View MetricsIcon(bool active, float size = 18.0F) {
  return Canvas([active](PaintContext& paint, Size s) {
           const float w = s.width;
           const float h = s.height;
           Path pulse;
           pulse.MoveTo({w * 0.08F, h * 0.54F})
               .LineTo({w * 0.30F, h * 0.54F})
               .LineTo({w * 0.42F, h * 0.22F})
               .LineTo({w * 0.58F, h * 0.80F})
               .LineTo({w * 0.70F, h * 0.46F})
               .LineTo({w * 0.92F, h * 0.46F});
           const Color color = active ? Color::Rgb(110, 240, 175) : Color::Rgb(255, 255, 255, 0.85F);
           paint.StrokePath(pulse, color, StrokeStyle{.width = 1.8F, .cap = StrokeCap::Round, .join = StrokeJoin::Round});
         })
      .With(Frame{.width = size, .height = size});
}

View CrownIcon(float size = 34.0F) {
  return Canvas([](PaintContext& paint, Size s) {
           const float w = s.width;
           const float h = s.height;
           Path crown;
           crown.MoveTo({w * 0.14F, h * 0.74F})
               .LineTo({w * 0.10F, h * 0.30F})
               .LineTo({w * 0.34F, h * 0.48F})
               .LineTo({w * 0.50F, h * 0.20F})
               .LineTo({w * 0.66F, h * 0.48F})
               .LineTo({w * 0.90F, h * 0.30F})
               .LineTo({w * 0.86F, h * 0.74F})
               .Close();
           paint.FillPath(crown,
                          LinearGradient{
                              .start = {0.0F, 0.0F},
                              .end = {1.0F, 1.0F},
                              .stops = {{0.0F, Color::Rgb(255, 220, 115)}, {1.0F, Color::Rgb(245, 162, 42)}},
                          });
           paint.DrawRect(Rect{w * 0.16F, h * 0.79F, w * 0.68F, h * 0.09F}, Color::Rgb(255, 206, 92), CornerRadii(3.0F));
         })
      .With(Frame{.width = size, .height = size});
}

View MiniPlayIcon(float size = 14.0F) {
  return Canvas([](PaintContext& paint, Size s) {
           const float w = s.width;
           const float h = s.height;
           Path tri;
           tri.MoveTo({w * 0.26F, h * 0.18F})
               .LineTo({w * 0.84F, h * 0.50F})
               .LineTo({w * 0.26F, h * 0.82F})
               .Close();
           paint.FillPath(tri, Color::White());
         })
      .With(Frame{.width = size, .height = size});
}

View RailActionItem(View icon, std::string label, std::function<void()> on_tap, bool compact = false) {
  const float button_size = compact ? 36.0F : 44.0F;
  return Column {
    Stack {
      std::move(icon),
    }.With(
        Frame{.width = button_size, .height = button_size},
        Align(HorizontalAlignment::Center, VerticalAlignment::Center),
        Background(Color::Rgb(0, 0, 0, 0.28F)),
        CornerRadius(button_size * 0.5F),
        Border{.color = Color::Rgb(255, 255, 255, 0.14F), .width = 1.0F}
    ),
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(compact ? 10.0F : 11.0F).WithWeight(FontWeight::Medium),
                         .foreground = Color::Rgb(255, 255, 255, 0.94F)}),
  }
      .With(
          Spacing(compact ? 2.0F : 4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          PointerCursor(PointerCursorKind::Hand)
      )
      .OnClick(std::move(on_tap));
}

View CreatorAvatarBadge(const std::string& initials, Color start, Color end, bool followed,
                        std::function<void()> on_toggle_follow, bool compact = false) {
  const float avatar_size = compact ? 36.0F : 46.0F;
  const float badge_size = compact ? 16.0F : 20.0F;
  return Stack {
    Stack {
      Text(initials)
          .Style(TextStyle{.font = Font::System(compact ? 13.0F : 15.0F).WithWeight(FontWeight::Bold),
                           .foreground = Color::White()}),
    }.With(
        Frame{.width = avatar_size, .height = avatar_size},
        Align(HorizontalAlignment::Center, VerticalAlignment::Center),
        Background(LinearGradient{
            .start = {0.0F, 0.0F},
            .end = {1.0F, 1.0F},
            .stops = {{0.0F, start}, {1.0F, end}},
        }),
        CornerRadius(avatar_size * 0.5F),
        Border{.color = Color::White(), .width = compact ? 1.5F : 2.0F}
    ),
    Column {
      Spacer(),
      Stack {
        Text(followed ? "✓" : "+")
            .Style(TextStyle{.font = Font::System(compact ? 9.5F : 11.0F).WithWeight(FontWeight::Bold),
                             .foreground = Color::White()}),
      }.With(
          Frame{.width = badge_size, .height = badge_size},
          Align(HorizontalAlignment::Center, VerticalAlignment::Center),
          Background(followed ? Color::Rgb(46, 204, 113) : Color::Rgb(254, 44, 85)),
          CornerRadius(badge_size * 0.5F),
          Border{.color = Color::Rgb(16, 16, 22), .width = 1.5F}
      ),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
  }
      .With(
          Frame{.width = compact ? 38.0F : 48.0F, .height = compact ? 43.0F : 54.0F},
          Align(HorizontalAlignment::Center, VerticalAlignment::Start),
          PointerCursor(PointerCursorKind::Hand)
      )
      .OnClick(std::move(on_toggle_follow));
}

// --- Demo datasets: For You recommendation stream + 40-episode Short Drama series ---

std::vector<FeedItem> BuildDramaEpisodes(int total_episodes) {
  struct SampleClip {
    const char* video_url;
    const char* cover_url;
    float aspect_ratio;
  };
  static const SampleClip kSampleClips[] = {
      {"https://assets.mixkit.co/videos/34487/34487-720.mp4",
       "https://assets.mixkit.co/videos/34487/34487-thumb-720-0.jpg", 9.0F / 16.0F},
      {"https://assets.mixkit.co/videos/39767/39767-720.mp4",
       "https://assets.mixkit.co/videos/39767/39767-thumb-720-0.jpg", 9.0F / 16.0F},
      {"https://assets.mixkit.co/videos/42933/42933-720.mp4",
       "https://assets.mixkit.co/videos/42933/42933-thumb-720-0.jpg", 16.0F / 9.0F},
      {"https://assets.mixkit.co/videos/32960/32960-720.mp4",
       "https://assets.mixkit.co/videos/32960/32960-thumb-720-0.jpg", 16.0F / 9.0F},
  };
  static const char* kSubtitles[] = {
      "午夜港口神秘信号再现，线索直指失踪十年的旧档案。",
      "双人正面交锋，关键证物在最后十秒惊险调包。",
      "旧友反水背后的真相浮出水面，反转一触即发。",
      "雨夜码头终极对决，隐藏幕后推手终于现身。",
  };

  std::vector<FeedItem> episodes;
  episodes.reserve(static_cast<std::size_t>(total_episodes));

  for (int ep = 1; ep <= total_episodes; ++ep) {
    const bool is_vip = ep >= 12;
    const auto& clip = kSampleClips[static_cast<std::size_t>((ep - 1) % 4)];
    VideoFeedMedia video = VideoFeedMedia::Single(
        media::MediaHttpSource{
            .url = clip.video_url,
            .cache_key = "drama_ep_" + std::to_string(ep),
        },
        CoverHttpSource{
            .url = clip.cover_url,
            .cache_key = "cover_drama_ep_" + std::to_string(ep),
            .placeholder_color = Color::Rgb(16 + (ep * 5) % 36, 18, 32 + (ep * 7) % 42),
        });
    video.aspect_ratio_hint = clip.aspect_ratio;
    video.allow_prewarm = !is_vip;
    video.looping = false;
    video.duration_hint = media::MediaTime{30.0};

    episodes.push_back(FeedItem{
        .id = "drama_ep_" + std::to_string(ep),
        .content = std::move(video),
        .metadata = std::make_shared<DramaEpisodeMeta>(DramaEpisodeMeta{
            .episode_number = ep,
            .total_episodes = total_episodes,
            .series_title = "霓虹港迷踪",
            .subtitle = kSubtitles[static_cast<std::size_t>((ep - 1) % 4)],
            .is_vip = is_vip,
            .trial_seconds = is_vip ? 15.0 : 0.0,
        }),
    });
  }
  return episodes;
}

std::vector<FeedItem> BuildForYouFeedItems() {
  std::vector<FeedItem> items;

  auto add_video = [&](std::string id, std::string url, std::string cover_url, std::string cache_key, VideoMeta meta,
                       float aspect_hint, Color poster_color, std::string mime_type = {}) {
    VideoFeedMedia media_item = VideoFeedMedia::Single(
        media::MediaHttpSource{
            .url = std::move(url),
            .cache_key = cache_key,
            .mime_type = std::move(mime_type),
        },
        CoverHttpSource{
            .url = std::move(cover_url),
            .cache_key = "cover_" + cache_key,
            .placeholder_color = poster_color,
        });
    media_item.aspect_ratio_hint = aspect_hint;
    items.push_back(FeedItem{
        .id = std::move(id),
        .content = std::move(media_item),
        .metadata = std::make_shared<VideoMeta>(std::move(meta)),
    });
  };

  add_video("island_surf", "https://videos.pexels.com/video-files/19677277/19677277-hd_720_1280_25fps.mp4",
            "", "pexels_19677277",
            VideoMeta{
                .author = "@reefbreak",
                .initials = "R",
                .caption = "One more wave before sunset.",
                .tag = "Island surf",
                .avatar_start = Color::Rgb(255, 141, 83),
                .avatar_end = Color::Rgb(239, 59, 105),
                .initial_likes = 317,
            },
            9.0F / 16.0F, Color::Rgb(22, 40, 55), "video/mp4");

  add_video("ocean_session", "https://videos.pexels.com/video-files/8154479/8154479-hd_720_1280_25fps.mp4",
            "", "pexels_8154479",
            VideoMeta{
                .author = "@linedup",
                .initials = "L",
                .caption = "Paddling out past the break.",
                .tag = "Ocean sessions",
                .avatar_start = Color::Rgb(44, 219, 187),
                .avatar_end = Color::Rgb(52, 91, 208),
                .initial_likes = 528,
            },
            9.0F / 16.0F, Color::Rgb(22, 53, 77), "video/mp4");

  add_video("drama_ep_1", "https://assets.mixkit.co/videos/34487/34487-720.mp4",
            "https://assets.mixkit.co/videos/34487/34487-thumb-720-0.jpg", "drama_ep_1",
            VideoMeta{
                .author = "@霓虹剧场",
                .initials = "霓",
                .caption = "第1集高能开局：点击下方剧集卡可 0ms 无缝接力进入 40 集全集页，不断音不黑屏。",
                .tag = "9:16 竖屏 · 跨路由接力",
                .avatar_start = Color::Rgb(254, 44, 85),
                .avatar_end = Color::Rgb(255, 138, 61),
                .initial_likes = 24800,
                .drama_episode_index = 0,
                .drama_series_title = "霓虹港迷踪",
                .drama_total_episodes = 40,
            },
            9.0F / 16.0F, Color::Rgb(22, 26, 40));

  add_video("feed_02", "https://assets.mixkit.co/videos/39767/39767-720.mp4",
            "https://assets.mixkit.co/videos/39767/39767-thumb-720-0.jpg", "demo_portrait_02",
            VideoMeta{
                .author = "@motion_lab",
                .initials = "M",
                .caption = "上下滑动体验 N-1 / N / N+1 播放器池热复用，首帧渲染后封面自动淡出卸载。",
                .tag = "9:16 竖屏 · Pool Prewarm",
                .avatar_start = Color::Rgb(56, 189, 248),
                .avatar_end = Color::Rgb(99, 102, 241),
                .initial_likes = 3420,
            },
            9.0F / 16.0F, Color::Rgb(30, 22, 42));

  items.push_back(FeedItem{
      .id = "promo_card_01",
      .content = CustomFeedCard{
          .card_kind = "editorial_feature",
          .payload = std::make_shared<PromoCardPayload>(PromoCardPayload{
              .badge = "HETEROGENEOUS CARD",
              .headline = "异构非视频卡片无缝混排",
              .subtitle = "广告、商品或推荐合集卡不占用 MediaPlayer 硬解槽位，同时保持前后相邻视频在池中预热。",
              .cta_label = "继续下滑观看 ↓",
          }),
      },
  });

  add_video("feed_03", "https://test-streams.mux.dev/x36xhzz/x36xhzz.m3u8", "", "demo_hls_mux",
            VideoMeta{
                .author = "@cinema_hls",
                .initials = "H",
                .caption = "HLS (.m3u8) 自适应流无缝混排：双击连赞不误暂停，长按画面开启 2.0x 纯净倍速。",
                .tag = "HLS .m3u8 · 双击连赞",
                .avatar_start = Color::Rgb(16, 185, 129),
                .avatar_end = Color::Rgb(6, 182, 212),
                .initial_likes = 9180,
            },
            16.0F / 9.0F, Color::Rgb(16, 36, 34), "application/x-mpegURL");

  add_video("feed_04", "https://assets.mixkit.co/videos/42933/42933-720.mp4",
            "https://assets.mixkit.co/videos/42933/42933-thumb-720-0.jpg", "demo_landscape_04",
            VideoMeta{
                .author = "@drive_daily",
                .initials = "D",
                .caption = "16:9 横屏自动切换 Contain 完整展示画面；拖动底部进度条实时 Fast 预览、松手 Exact 落位。",
                .tag = "16:9 Contain · Fast+Exact",
                .avatar_start = Color::Rgb(245, 158, 11),
                .avatar_end = Color::Rgb(239, 68, 68),
                .initial_likes = 5140,
            },
            16.0F / 9.0F, Color::Rgb(40, 26, 20));

  return items;
}

// --- Episode Drawer Sheet (sleek dark grid tiles instead of raw Buttons) ---

[[huxerui::composable]]
View EpisodeDrawerSheet(const std::vector<FeedItem>& episodes, State<std::unordered_set<std::string>> unlocked,
                        std::size_t active_index, Size viewport_size,
                        std::function<void(std::size_t, std::optional<media::MediaTime>)> on_pick) {
  std::vector<View> tiles;
  tiles.reserve(episodes.size());

  for (std::size_t i = 0; i < episodes.size(); ++i) {
    const auto* meta = episodes[i].MetadataAs<DramaEpisodeMeta>();
    const bool is_active = (i == active_index);
    const bool is_vip = meta && meta->is_vip;
    const bool is_locked = is_vip && !unlocked->contains(episodes[i].id);

    const Color bg = is_active ? Color::Rgb(254, 44, 85, 0.22F) : Color::Rgb(255, 255, 255, 0.06F);
    const Color border_color = is_active
                                   ? Color::Rgb(254, 44, 85)
                                   : (is_locked ? Color::Rgb(245, 185, 66, 0.45F) : Color::Rgb(255, 255, 255, 0.08F));
    const Color num_color = is_active ? Color::Rgb(255, 118, 146) : Color::White();

    std::vector<View> tile_layers;
    tile_layers.push_back(
        Text(std::to_string(i + 1))
            .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold), .foreground = num_color}));
    if (is_locked) {
      tile_layers.push_back(
          Column {
            Row {
              Spacer(),
              Text("VIP")
                  .Style(TextStyle{.font = Font::System(8.0F).WithWeight(FontWeight::Bold),
                                   .foreground = Color::Rgb(34, 22, 6)})
                  .With(
                      Padding(EdgeInsets::Symmetric(4.0F, 1.0F)),
                      Background(Color::Rgb(250, 196, 78)),
                      CornerRadius(4.0F)
                  ),
            },
            Spacer(),
          }.With(Padding(3.0F)));
    } else if (is_active) {
      tile_layers.push_back(
          Column {
            Spacer(),
            Row {
              Spacer(),
              Text("播放中")
                  .Style(TextStyle{.font = Font::System(8.0F).WithWeight(FontWeight::Medium),
                                   .foreground = Color::Rgb(255, 130, 156)}),
              Spacer(),
            },
          }.With(Padding(EdgeInsets{.bottom = 3.0F})));
    }

    tiles.push_back(
        Stack(std::move(tile_layers))
            .With(
                Frame{.width = 74.0F, .height = 46.0F},
                Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                Background(bg),
                CornerRadius(10.0F),
                Border{.color = border_color, .width = 1.0F},
                PointerCursor(PointerCursorKind::Hand)
            )
            .OnClick([on_pick, i] { on_pick(i, std::nullopt); }));
  }

  const float list_height =
      viewport_size.height > 0.0F ? std::clamp(viewport_size.height * 0.42F, 128.0F, 276.0F) : 276.0F;
  const bool compact = viewport_size.width > viewport_size.height && viewport_size.height > 0.0F;

  return Column {
    Row {
      Column {
        Text("霓虹港迷踪")
            .Style(TextStyle{.font = Font::System(17.0F).WithWeight(FontWeight::Bold), .foreground = Color::White()}),
        Text("共40集 · 12集起免费试看15秒")
            .Style(TextStyle{.font = Font::System(12.0F), .foreground = Color::Rgb(255, 255, 255, 0.56F)}),
      }.With(Spacing(3.0F), Grow(1.0F)),
      // Quick jump pill to test JumpTo(17, start_position = 42.5s)
      Row {
        MiniPlayIcon(12.0F),
        Text("跳第18集 00:42")
            .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = Color::White()}),
      }
          .With(
              Spacing(5.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Padding(EdgeInsets::Symmetric(12.0F, 7.0F)),
              Background(LinearGradient{
                  .start = {0.0F, 0.0F},
                  .end = {1.0F, 0.0F},
                  .stops = {{0.0F, Color::Rgb(254, 44, 85)}, {1.0F, Color::Rgb(255, 112, 82)}},
              }),
              CornerRadius(16.0F),
              PointerCursor(PointerCursorKind::Hand)
          )
          .OnClick([on_pick] { on_pick(17, media::MediaTime{42.5}); }),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    ScrollView(Flow(std::move(tiles)).With(Spacing(8.0F))).With(Frame{.height = list_height}),
  }.With(
      Spacing(compact ? 10.0F : 14.0F),
      Padding(EdgeInsets{.top = 6.0F, .right = 16.0F, .bottom = compact ? 12.0F : 20.0F, .left = 16.0F}),
      SafeAreaPadding{.top = false, .right = true, .bottom = true, .left = true},
      Background(Color::Rgb(20, 22, 30)),
      CrossAlign(CrossAxisAlignment::Stretch)
  );
}

// --- Shared Drama Feed Player (used both in the "短剧" tab and the pushed cross-route handoff page) ---

[[huxerui::composable]]
View DramaFeedStage(bool is_active, bool show_back_button, std::size_t initial_episode_index,
                    std::shared_ptr<HandoffCarrier> handoff, State<std::string> qoe_hud,
                    State<std::string> combo_hint, State<std::unordered_set<std::string>> unlocked_episodes,
                    std::function<void()> on_back) {
  auto sheets = UseBottomSheet();
  auto episodes = UseState(BuildDramaEpisodes(40));
  auto liked_ids = UseState(std::unordered_set<std::string>{});

  auto feed = UseVideoFeed({
      .player_pool_size = 3,
      .default_looping = false,
      .auto_advance_on_ended = true,
      .play_interceptor = [unlocked_episodes](const PlayInterceptRequest& req) -> PlayInterceptDecision {
        const auto* meta = req.item ? req.item->MetadataAs<DramaEpisodeMeta>() : nullptr;
        if (!meta || !meta->is_vip || unlocked_episodes->contains(req.item->id)) {
          return InterceptAllow{};
        }
        if (meta->trial_seconds > 0.0 && req.is_primary) {
          return InterceptAllowTrial{.max_position = media::MediaTime{meta->trial_seconds}, .reason_code = "vip_trial"};
        }
        return InterceptBlock{.reason_code = "vip_locked"};
      },
  });

  Lifecycle(
      [feed, episodes, initial_episode_index, handoff] {
        feed.SetItems(episodes.Get(), initial_episode_index);
        if (handoff && handoff->lease.HasPlayer()) {
          feed.AdoptPlayback(std::move(handoff->lease), initial_episode_index);
        }
      },
      feed);

  return VideoFeed(
             feed,
             {
                 .is_active = is_active,
                 .slots = {
                     .page_overlay = [sheets, episodes, unlocked_episodes, liked_ids](const VideoOverlayContext& ctx) {
                       const auto* meta = ctx.item.MetadataAs<DramaEpisodeMeta>();
                       const bool liked = liked_ids->contains(ctx.item.id);
                       const int ep_num = meta ? meta->episode_number : static_cast<int>(ctx.index + 1);
                       const bool is_trial = meta && meta->is_vip && !unlocked_episodes->contains(ctx.item.id);
                       const float chrome_alpha = ctx.PreferCleanMode() ? 0.12F : 1.0F;
                       const auto id = ctx.item.id;
                       const auto ctrl = ctx.controller;
                       const auto snap = ctrl.Snapshot();
                       const std::size_t idx = ctx.index;
                       const bool landscape = ctx.IsLandscape();

                       auto open_drawer = [sheets, episodes, unlocked_episodes, ctrl, idx] {
                         sheets.Show([episodes, unlocked_episodes, ctrl, idx](BottomSheetContext sheet) {
                           return EpisodeDrawerSheet(
                               episodes.Get(), unlocked_episodes, idx, ctrl.ViewportSize(),
                               [ctrl, sheet](std::size_t target_idx, std::optional<media::MediaTime> resume_pos) {
                                 sheet.Dismiss();
                                 ctrl.JumpTo(target_idx, {
                                                             .start_position = resume_pos,
                                                             .animate = false,
                                                             .auto_play = true,
                                                         });
                               });
                         });
                       };

                       std::vector<View> rail_actions;
                       rail_actions.push_back(RailActionItem(
                           HeartIcon(liked, landscape ? 21.0F : 26.0F),
                           FormatCount(18200 + ep_num * 37 + (liked ? 1 : 0)),
                           [liked_ids, id] {
                             liked_ids.Update([&](auto& set) {
                               if (set.contains(id)) {
                                 set.erase(id);
                               } else {
                                 set.insert(id);
                               }
                             });
                           },
                           landscape));
                       rail_actions.push_back(
                           RailActionItem(EpisodesIcon(landscape ? 18.0F : 22.0F), "选集", open_drawer, landscape));
                       rail_actions.push_back(RailActionItem(
                           SpeakerIcon(snap.muted, landscape ? 18.0F : 22.0F), snap.muted ? "静音" : "声音",
                           [ctrl, snap] { ctrl.SetMuted(!snap.muted); }, landscape));
                       rail_actions.push_back(RailActionItem(
                           Text(FormatRateLabel(snap.base_playback_rate))
                               .Style(TextStyle{.font = Font::System(landscape ? 11.5F : 13.0F)
                                                            .WithWeight(FontWeight::Bold),
                                                .foreground = Color::White()}),
                           "倍速",
                           [ctrl, snap] { ctrl.SetPlaybackRate(NextPlaybackRate(snap.base_playback_rate)); },
                           landscape));
                       View action_rail =
                           landscape
                               ? View(Row(std::move(rail_actions))
                                          .With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)))
                               : View(Column(std::move(rail_actions))
                                          .With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Center)));

                       return Stack {
                         // Subtle bottom scrim so white text stays readable over bright scenes
                         Column {
                           Spacer(),
                           Canvas([](PaintContext&, Size) {})
                               .With(
                                   Frame{.height = landscape ? 148.0F : 240.0F},
                                   Background(LinearGradient{
                                       .start = {0.5F, 0.0F},
                                       .end = {0.5F, 1.0F},
                                       .stops = {{0.0F, Color::Rgb(0, 0, 0, 0.0F)}, {1.0F, Color::Rgb(0, 0, 0, 0.78F)}},
                                   })
                               ),
                         }.With(CrossAlign(CrossAxisAlignment::Stretch)),
                         Column {
                           Spacer(),
                           Row {
                             // Bottom-left drama metadata + tappable episode bar
                             Column {
                               Row {
                                 Text("第 " + std::to_string(ep_num) + " 集")
                                     .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Bold),
                                                      .foreground = Color::White()})
                                     .With(
                                         Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
                                         Background(Color::Rgb(254, 44, 85, 0.85F)),
                                         CornerRadius(6.0F)
                                     ),
                                 is_trial
                                     ? Text("VIP 试看前15秒")
                                           .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                                                            .foreground = Color::Rgb(34, 22, 6)})
                                           .With(
                                               Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
                                               Background(Color::Rgb(250, 196, 78)),
                                               CornerRadius(6.0F)
                                           )
                                     : Canvas([](PaintContext&, Size) {}).With(Frame{.width = 0.0F, .height = 0.0F}),
                               }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
                               Text(meta ? meta->series_title : "霓虹港迷踪")
                                   .Style(TextStyle{.font = Font::System(landscape ? 15.0F : 17.0F)
                                                                .WithWeight(FontWeight::Bold),
                                                    .foreground = Color::White()}),
                               Text(meta ? meta->subtitle : "")
                                   .Style(TextStyle{.font = Font::System(landscape ? 12.0F : 13.0F),
                                                    .foreground = Color::Rgb(255, 255, 255, 0.84F)})
                                   .LineLimit(landscape ? 1 : 2),
                               // Sleek frosted episode-picker bar (replaces plain Button)
                               Row {
                                 EpisodesIcon(16.0F),
                                 Text("选集 · 全40集 · 跳转第18集续播")
                                     .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                                                      .foreground = Color::White()}),
                                 Spacer(),
                                 Text("›")
                                     .Style(TextStyle{.font = Font::System(15.0F).WithWeight(FontWeight::Bold),
                                                      .foreground = Color::Rgb(255, 255, 255, 0.75F)}),
                               }
                                   .With(
                                       Spacing(8.0F),
                                       CrossAlign(CrossAxisAlignment::Center),
                                       Padding(EdgeInsets::Symmetric(12.0F, landscape ? 6.0F : 8.0F)),
                                       Background(Color::Rgb(18, 20, 28, 0.62F)),
                                       CornerRadius(10.0F),
                                       Border{.color = Color::Rgb(255, 255, 255, 0.16F), .width = 1.0F},
                                       PointerCursor(PointerCursorKind::Hand)
                                   )
                                   .OnClick(open_drawer),
                             }.With(Spacing(landscape ? 5.0F : 7.0F), Grow(1.0F)),
                             std::move(action_rail),
                           }.With(
                               Spacing(14.0F),
                               CrossAlign(CrossAxisAlignment::End),
                               Padding(EdgeInsets{.top = 0.0F,
                                                  .right = landscape ? 16.0F : 12.0F,
                                                  .bottom = landscape ? 28.0F : 42.0F,
                                                  .left = landscape ? 16.0F : 14.0F}),
                               SafeAreaPadding{.top = false, .right = true, .bottom = true, .left = true}
                           ),
                         },
                       }.With(
                           Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
                           Opacity(AnimateTo(chrome_alpha, TweenSpec{.duration = 0.15}))
                       );
                     },
                     .intercept_overlay = [unlocked_episodes, episodes](const InterceptOverlayContext& ctx) {
                       const auto id = ctx.item.id;
                       const auto ctrl = ctx.controller;
                       const auto ticket = ctx.ticket_id;
                       const bool is_trial_end = (ctx.reason_code == "vip_trial");
                       const bool landscape = ctx.IsLandscape();

                       return Stack {
                         Column {
                           CrownIcon(landscape ? 28.0F : 36.0F),
                           Text(is_trial_end ? "免费 15 秒试看已结束" : "VIP 专属剧集")
                               .Style(TextStyle{.font = Font::System(landscape ? 16.0F : 18.0F)
                                                            .WithWeight(FontWeight::Bold),
                                                .foreground = Color::White()}),
                           Text("解锁后原地立即续播，无需重新加载播放器。")
                               .Style(TextStyle{.font = Font::System(landscape ? 12.0F : 13.0F),
                                                .foreground = Color::Rgb(255, 255, 255, 0.78F)}),
                           // Styled golden gradient unlock capsule (replaces raw Button)
                           Stack {
                             Text("立即解锁本集 · 原地续播")
                                 .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::Bold),
                                                  .foreground = Color::Rgb(36, 22, 4)}),
                           }
                               .With(
                                   Padding(EdgeInsets::Symmetric(24.0F, landscape ? 9.0F : 11.0F)),
                                   Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                                   Background(LinearGradient{
                                       .start = {0.0F, 0.0F},
                                       .end = {1.0F, 0.0F},
                                       .stops = {{0.0F, Color::Rgb(255, 224, 125)}, {1.0F, Color::Rgb(245, 168, 48)}},
                                   }),
                                   CornerRadius(22.0F),
                                   PointerCursor(PointerCursorKind::Hand)
                               )
                               .OnClick([unlocked_episodes, ctrl, ticket, id] {
                                 unlocked_episodes.Update([&](auto& set) { set.insert(id); });
                                 ctrl.ResolveInterception(ticket, InterceptAllow{});
                               }),
                           Text("一键解锁全剧 40 集")
                               .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                                                .foreground = Color::Rgb(255, 214, 120, 0.88F)})
                               .With(Padding(EdgeInsets::Symmetric(8.0F, 4.0F)), PointerCursor(PointerCursorKind::Hand))
                               .OnClick([unlocked_episodes, episodes, ctrl, ticket] {
                                 unlocked_episodes.Update([&](auto& set) {
                                   for (const auto& ep : episodes.Get()) {
                                     set.insert(ep.id);
                                   }
                                 });
                                 ctrl.ResolveInterception(ticket, InterceptAllow{});
                               }),
                         }.With(
                             Spacing(landscape ? 8.0F : 12.0F),
                             CrossAlign(CrossAxisAlignment::Center),
                             Padding(landscape ? 18.0F : 24.0F),
                             Background(Color::Rgb(18, 16, 28, 0.90F)),
                             CornerRadius(20.0F),
                             Border{.color = Color::Rgb(255, 210, 108, 0.32F), .width = 1.0F}
                         ),
                       }.With(
                           Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                           Padding(landscape ? 14.0F : 24.0F),
                           SafeAreaPadding{}
                       );
                     },
                     .viewport_overlay = [show_back_button, on_back, qoe_hud](const VideoFeedController& ctrl) -> View {
                       if (!show_back_button) {
                         return Canvas([](PaintContext&, Size) {}).With(Frame{.width = 0.0F, .height = 0.0F});
                       }
                       const auto snap = ctrl.Snapshot();
                       const bool landscape = ctrl.IsLandscape();
                       return Column {
                         Row {
                           Stack {
                             BackChevronIcon(20.0F),
                           }
                               .With(
                                   Frame{.width = 36.0F, .height = 36.0F},
                                   Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                                   Background(Color::Rgb(0, 0, 0, 0.48F)),
                                   CornerRadius(18.0F),
                                   Border{.color = Color::Rgb(255, 255, 255, 0.16F), .width = 1.0F},
                                   PointerCursor(PointerCursorKind::Hand)
                               )
                               .OnClick([on_back] {
                                 if (on_back) {
                                   on_back();
                                 }
                               }),
                           Column {
                             Text("霓虹港迷踪 · 第 " + std::to_string(snap.current_index + 1) + "/40 集")
                                 .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                                                  .foreground = Color::White()}),
                             Text(qoe_hud.Get())
                                 .Style(TextStyle{.font = Font::System(10.0F),
                                                  .foreground = Color::Rgb(150, 245, 190)}),
                           }.With(Spacing(1.0F)),
                           Spacer(),
                         }.With(
                             Spacing(10.0F),
                             CrossAlign(CrossAxisAlignment::Center),
                             Padding(EdgeInsets{.top = landscape ? 8.0F : 14.0F,
                                                .right = 14.0F,
                                                .bottom = 8.0F,
                                                .left = 14.0F}),
                             SafeAreaPadding{.top = true, .right = true, .bottom = false, .left = true}
                         ),
                         Spacer(),
                       };
                     },
                 },
             })
      .With(Grow(1.0F))
      .On<VideoFeedEvents::DoubleTapLiked>([liked_ids, combo_hint](const DoubleTapLikeEvent& ev) {
        liked_ids.Update([&](auto& set) { set.insert(ev.item_id); });
        combo_hint = "连赞 x" + std::to_string(ev.combo_count);
      })
      .On<VideoFeedEvents::FirstFrameRendered>([qoe_hud](const TtffReport& report) {
        qoe_hud = "TTFF " + std::to_string(report.user_perceived_ttff.count()) + "ms · " +
                  HitKindName(report.hit_kind);
      })
      .On<VideoFeedEvents::PlaybackSummary>([qoe_hud](const PlaybackSummaryReport& report) {
        qoe_hud = report.item_id + " · " + std::to_string(report.watched_duration.count() / 1000) +
                  "s · 卡顿 " + std::to_string(report.stall_count);
      });
}

// --- For You Recommendation Feed Tab ---

[[huxerui::composable]]
View ForYouFeedStage(bool is_active, std::shared_ptr<HandoffCarrier> handoff, State<std::string> qoe_hud,
                     State<std::string> combo_hint, std::function<void(std::size_t)> on_open_drama) {
  auto items = UseState(BuildForYouFeedItems());
  auto liked_ids = UseState(std::unordered_set<std::string>{});
  auto followed_authors = UseState(std::unordered_set<std::string>{});

  auto feed = UseVideoFeed({
      .player_pool_size = 3,
      .default_looping = true,
  });

  const std::vector<FeedItem>& current_items = items;

  return VideoFeed(
             feed,
             current_items,
             {
                 .is_active = is_active,
                 .slots = {
                     .page_overlay = [liked_ids, followed_authors, handoff, on_open_drama](const VideoOverlayContext& ctx) {
                       const auto* meta = ctx.item.MetadataAs<VideoMeta>();
                       const bool liked = liked_ids->contains(ctx.item.id);
                       const std::string author = meta ? meta->author : "@creator";
                       const bool followed = followed_authors->contains(author);
                       const int like_count = (meta ? meta->initial_likes : 0) + (liked ? 1 : 0);
                       const float chrome_alpha = ctx.PreferCleanMode() ? 0.12F : 1.0F;
                       const auto id = ctx.item.id;
                       const auto ctrl = ctx.controller;
                       const auto snap = ctrl.Snapshot();
                       const bool landscape = ctx.IsLandscape();

                       std::vector<View> left_column;
                       left_column.push_back(
                           Text(meta ? meta->tag : "Video")
                               .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                                                .foreground = Color::Rgb(255, 255, 255, 0.92F)})
                               .With(
                                   Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
                                   Background(Color::Rgb(255, 255, 255, 0.16F)),
                                   CornerRadius(6.0F)
                               ));
                       left_column.push_back(
                           Text(author)
                               .Style(TextStyle{.font = Font::System(landscape ? 15.0F : 17.0F)
                                                            .WithWeight(FontWeight::Bold),
                                                .foreground = Color::White()}));
                       left_column.push_back(
                           Text(meta ? meta->caption : "")
                               .Style(TextStyle{.font = Font::System(landscape ? 12.0F : 13.0F),
                                                .foreground = Color::Rgb(255, 255, 255, 0.86F)})
                               .LineLimit(landscape ? 1 : 2));

                       if (meta && meta->drama_episode_index.has_value()) {
                         const std::size_t ep_index = *meta->drama_episode_index;
                         left_column.push_back(
                             Row {
                               Stack {
                                 MiniPlayIcon(13.0F),
                               }.With(
                                   Frame{.width = 22.0F, .height = 22.0F},
                                   Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                                   Background(Color::Rgb(254, 44, 85)),
                                   CornerRadius(11.0F)
                               ),
                               Text("短剧 · " + meta->drama_series_title + " · 观看全集 " +
                                    std::to_string(meta->drama_total_episodes) + " 集")
                                   .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                                                    .foreground = Color::White()}),
                               Spacer(),
                               Text("›")
                                   .Style(TextStyle{.font = Font::System(16.0F).WithWeight(FontWeight::Bold),
                                                    .foreground = Color::Rgb(255, 255, 255, 0.80F)}),
                             }
                                 .With(
                                     Spacing(8.0F),
                                     CrossAlign(CrossAxisAlignment::Center),
                                     Padding(EdgeInsets::Symmetric(10.0F, landscape ? 6.0F : 8.0F)),
                                     Background(Color::Rgb(18, 20, 28, 0.62F)),
                                     CornerRadius(12.0F),
                                     Border{.color = Color::Rgb(255, 255, 255, 0.18F), .width = 1.0F},
                                     PointerCursor(PointerCursorKind::Hand)
                                 )
                                 .OnClick([handoff, ctrl, on_open_drama, ep_index] {
                                   if (handoff) {
                                     handoff->lease = ctrl.CheckoutActivePlayback();
                                   }
                                   if (on_open_drama) {
                                     on_open_drama(ep_index);
                                   }
                                 }));
                       }

                       std::vector<View> rail_actions;
                       rail_actions.push_back(CreatorAvatarBadge(
                           meta ? meta->initials : "H",
                           meta ? meta->avatar_start : Color::Rgb(254, 44, 85),
                           meta ? meta->avatar_end : Color::Rgb(118, 75, 255),
                           followed,
                           [followed_authors, author] {
                             followed_authors.Update([&](auto& set) {
                               if (set.contains(author)) {
                                 set.erase(author);
                               } else {
                                 set.insert(author);
                               }
                             });
                           },
                           landscape));
                       rail_actions.push_back(RailActionItem(
                           HeartIcon(liked, landscape ? 21.0F : 26.0F), FormatCount(like_count),
                           [liked_ids, id] {
                             liked_ids.Update([&](auto& set) {
                               if (set.contains(id)) {
                                 set.erase(id);
                               } else {
                                 set.insert(id);
                               }
                             });
                           },
                           landscape));
                       rail_actions.push_back(RailActionItem(
                           SpeakerIcon(snap.muted, landscape ? 18.0F : 22.0F), snap.muted ? "Muted" : "Sound",
                           [ctrl, snap] { ctrl.SetMuted(!snap.muted); }, landscape));
                       rail_actions.push_back(RailActionItem(
                           Text(FormatRateLabel(snap.base_playback_rate))
                               .Style(TextStyle{.font = Font::System(landscape ? 11.5F : 13.0F)
                                                            .WithWeight(FontWeight::Bold),
                                                .foreground = Color::White()}),
                           "Speed",
                           [ctrl, snap] { ctrl.SetPlaybackRate(NextPlaybackRate(snap.base_playback_rate)); },
                           landscape));
                       View action_rail =
                           landscape
                               ? View(Row(std::move(rail_actions))
                                          .With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)))
                               : View(Column(std::move(rail_actions))
                                          .With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Center)));

                       return Stack {
                         // Subtle bottom scrim for legibility
                         Column {
                           Spacer(),
                           Canvas([](PaintContext&, Size) {})
                               .With(
                                   Frame{.height = landscape ? 144.0F : 230.0F},
                                   Background(LinearGradient{
                                       .start = {0.5F, 0.0F},
                                       .end = {0.5F, 1.0F},
                                       .stops = {{0.0F, Color::Rgb(0, 0, 0, 0.0F)}, {1.0F, Color::Rgb(0, 0, 0, 0.76F)}},
                                   })
                               ),
                         }.With(CrossAlign(CrossAxisAlignment::Stretch)),
                         Column {
                           Spacer(),
                           Row {
                             Column(std::move(left_column)).With(Spacing(landscape ? 5.0F : 7.0F), Grow(1.0F)),
                             std::move(action_rail),
                           }.With(
                               Spacing(14.0F),
                               CrossAlign(CrossAxisAlignment::End),
                               Padding(EdgeInsets{.top = 0.0F,
                                                  .right = landscape ? 16.0F : 12.0F,
                                                  .bottom = landscape ? 28.0F : 42.0F,
                                                  .left = landscape ? 16.0F : 14.0F}),
                               SafeAreaPadding{.top = false, .right = true, .bottom = true, .left = true}
                           ),
                         },
                       }.With(
                           Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
                           Opacity(AnimateTo(chrome_alpha, TweenSpec{.duration = 0.15}))
                       );
                     },
                     .custom_card_builder = [](const CustomCardContext& ctx) {
                       const auto* payload = ctx.card.PayloadAs<PromoCardPayload>();
                       const auto ctrl = ctx.controller;
                       const bool landscape = ctx.IsLandscape();
                       return Stack {
                         Column {
                           Text(payload ? payload->badge : "FEATURED")
                               .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Bold),
                                                .foreground = Color::Rgb(125, 211, 252)})
                               .With(
                                   Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
                                   Background(Color::Rgb(56, 189, 248, 0.16F)),
                                   CornerRadius(10.0F)
                               ),
                           Text(payload ? payload->headline : "异构推荐卡片")
                               .Style(TextStyle{.font = Font::System(landscape ? 19.0F : 23.0F)
                                                            .WithWeight(FontWeight::Bold),
                                                .foreground = Color::White()}),
                           Text(payload ? payload->subtitle : "")
                               .Style(TextStyle{.font = Font::System(landscape ? 12.5F : 14.0F),
                                                .foreground = Color::Rgb(255, 255, 255, 0.78F)}),
                           Row {
                             Text("不占用硬解槽位")
                                 .Style(TextStyle{.font = Font::System(11.0F),
                                                  .foreground = Color::Rgb(255, 255, 255, 0.85F)})
                                 .With(
                                     Padding(EdgeInsets::Symmetric(10.0F, 5.0F)),
                                     Background(Color::Rgb(255, 255, 255, 0.08F)),
                                     CornerRadius(8.0F)
                                 ),
                             Text("邻页保持热预载")
                                 .Style(TextStyle{.font = Font::System(11.0F),
                                                  .foreground = Color::Rgb(255, 255, 255, 0.85F)})
                                 .With(
                                     Padding(EdgeInsets::Symmetric(10.0F, 5.0F)),
                                     Background(Color::Rgb(255, 255, 255, 0.08F)),
                                     CornerRadius(8.0F)
                                 ),
                           }.With(Spacing(8.0F)),
                           // Styled capsule CTA (no raw Button)
                           Stack {
                             Text(payload ? payload->cta_label : "继续下滑 ↓")
                                 .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                                                  .foreground = Color::White()}),
                           }
                               .With(
                                   Padding(EdgeInsets::Symmetric(24.0F, landscape ? 9.0F : 12.0F)),
                                   Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                                   Background(LinearGradient{
                                       .start = {0.0F, 0.0F},
                                       .end = {1.0F, 0.0F},
                                       .stops = {{0.0F, Color::Rgb(56, 189, 248)}, {1.0F, Color::Rgb(99, 102, 241)}},
                                   }),
                                   CornerRadius(22.0F),
                                   PointerCursor(PointerCursorKind::Hand)
                               )
                               .OnClick([ctrl] { ctrl.NextPage(true); }),
                         }.With(
                             Spacing(landscape ? 10.0F : 16.0F),
                             CrossAlign(CrossAxisAlignment::Center),
                             Padding(landscape ? 18.0F : 28.0F),
                             Background(Color::Rgb(26, 28, 46, 0.86F)),
                             CornerRadius(24.0F),
                             Border{.color = Color::Rgb(255, 255, 255, 0.14F), .width = 1.0F}
                         ),
                       }.With(
                           Background(LinearGradient{
                               .start = {0.0F, 0.0F},
                               .end = {1.0F, 1.0F},
                               .stops = {{0.0F, Color::Rgb(12, 16, 30)}, {1.0F, Color::Rgb(28, 22, 54)}},
                           }),
                           Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                           Padding(landscape ? 16.0F : 24.0F),
                           SafeAreaPadding{}
                       );
                     },
                 },
             })
      .With(Grow(1.0F))
      .On<VideoFeedEvents::DoubleTapLiked>([liked_ids, combo_hint](const DoubleTapLikeEvent& ev) {
        liked_ids.Update([&](auto& set) { set.insert(ev.item_id); });
        combo_hint = "连赞 x" + std::to_string(ev.combo_count);
      })
      .On<VideoFeedEvents::FirstFrameRendered>([qoe_hud](const TtffReport& report) {
        qoe_hud = "TTFF " + std::to_string(report.user_perceived_ttff.count()) + "ms · " +
                  HitKindName(report.hit_kind);
      })
      .On<VideoFeedEvents::PlaybackSummary>([qoe_hud](const PlaybackSummaryReport& report) {
        qoe_hud = report.item_id + " · " + std::to_string(report.watched_duration.count() / 1000) +
                  "s · 卡顿 " + std::to_string(report.stall_count);
      });
}

// --- Top Translucent Tab Bar + Compact Glass QoE Pill ---

View TopTabItem(std::string title, bool active, std::function<void()> on_select) {
  return Column {
    Text(std::move(title))
        .Style(TextStyle{
            .font = Font::System(active ? 16.0F : 15.0F)
                        .WithWeight(active ? FontWeight::Bold : FontWeight::Medium),
            .foreground = active ? Color::White() : Color::Rgb(255, 255, 255, 0.62F),
        }),
    Canvas([](PaintContext&, Size) {})
        .With(
            Frame{.width = active ? 20.0F : 0.0F, .height = 2.5F},
            Background(Color::White()),
            CornerRadius(1.5F)
        ),
  }
      .With(
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
          PointerCursor(PointerCursorKind::Hand)
      )
      .OnClick(std::move(on_select));
}

[[huxerui::composable]]
View HomeFeedRoot(std::shared_ptr<HandoffCarrier> handoff, State<bool> route_on_top,
                  State<std::unordered_set<std::string>> unlocked_episodes, State<std::string> qoe_hud,
                  State<std::string> combo_hint) {
  auto nav = UseNavigation<DramaRoute>();
  auto active_tab = UseState<std::size_t>(0);
  auto show_qoe = UseState(false);

  const std::size_t current_tab = active_tab.Get();
  const bool home_visible = route_on_top.Get();
  const bool wide_viewport = UseViewportClass() != ViewportClass::Compact;

  return Stack {
    IndexedPages(
        {
            ForYouFeedStage(home_visible && current_tab == 0, handoff, qoe_hud, combo_hint,
                            [nav, route_on_top](std::size_t ep_index) {
                              route_on_top = false;
                              nav.Push(DramaRoute{.series_id = "neon_harbor", .initial_episode_index = ep_index});
                            }),
            DramaFeedStage(home_visible && current_tab == 1, false, 0, nullptr, qoe_hud, combo_hint,
                           unlocked_episodes, {}),
        },
        current_tab),
    // Top translucent bar: soft top scrim + centered 推荐 | 短剧 switcher + frosted QoE icon toggle
    Column {
      Column {
        Row {
          wide_viewport && show_qoe.Get()
              ? View(Text(qoe_hud.Get() + (combo_hint.Get().empty() ? "" : " · " + combo_hint.Get()))
                         .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                          .foreground = Color::Rgb(175, 245, 204)})
                         .With(
                             Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
                             Background(Color::Rgb(12, 16, 20, 0.64F)),
                             CornerRadius(12.0F),
                             Border{.color = Color::Rgb(110, 240, 175, 0.22F), .width = 1.0F}
                         ))
              : View(Canvas([](PaintContext&, Size) {}).With(Frame{.width = 34.0F, .height = 34.0F})),
          Spacer(),
          Row {
            TopTabItem("For You", current_tab == 0, [active_tab] { active_tab = 0; }),
            TopTabItem("Short Drama", current_tab == 1, [active_tab] { active_tab = 1; }),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
          Spacer(),
          Stack {
            MetricsIcon(show_qoe.Get(), 17.0F),
          }
              .With(
                  Frame{.width = 34.0F, .height = 34.0F},
                  Align(HorizontalAlignment::Center, VerticalAlignment::Center),
                  Background(show_qoe.Get() ? Color::Rgb(18, 36, 28, 0.72F) : Color::Rgb(0, 0, 0, 0.42F)),
                  CornerRadius(17.0F),
                  Border{.color = Color::Rgb(255, 255, 255, 0.16F), .width = 1.0F},
                  PointerCursor(PointerCursorKind::Hand)
              )
              .OnClick([show_qoe] { show_qoe = !show_qoe.Get(); }),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        !wide_viewport && show_qoe.Get()
            ? Row {
                Spacer(),
                Text(qoe_hud.Get() + (combo_hint.Get().empty() ? "" : " · " + combo_hint.Get()))
                    .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                     .foreground = Color::Rgb(175, 245, 204)})
                    .With(
                        Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
                        Background(Color::Rgb(12, 16, 20, 0.64F)),
                        CornerRadius(12.0F),
                        Border{.color = Color::Rgb(110, 240, 175, 0.22F), .width = 1.0F}
                    ),
                Spacer(),
              }
            : Canvas([](PaintContext&, Size) {}).With(Frame{.height = 0.0F}),
      }.With(
          Spacing(wide_viewport ? 2.0F : 6.0F),
          Padding(EdgeInsets{.top = wide_viewport ? 6.0F : 12.0F,
                             .right = 14.0F,
                             .bottom = wide_viewport ? 8.0F : 14.0F,
                             .left = 14.0F}),
          SafeAreaPadding{.top = true, .right = true, .bottom = false, .left = true},
          Background(LinearGradient{
              .start = {0.5F, 0.0F},
              .end = {0.5F, 1.0F},
              .stops = {{0.0F, Color::Rgb(0, 0, 0, 0.54F)}, {1.0F, Color::Rgb(0, 0, 0, 0.0F)}},
          })
      ),
      Spacer(),
    },
  }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));
}

[[huxerui::composable]]
View DramaDetailRoutePage(DramaRoute route, std::shared_ptr<HandoffCarrier> carrier, State<bool> route_on_top,
                          State<std::unordered_set<std::string>> unlocked_episodes, State<std::string> qoe_hud,
                          State<std::string> combo_hint) {
  auto nav = UseNavigation<DramaRoute>();
  Lifecycle(
      [route_on_top] {
        route_on_top = false;
        return [route_on_top] { route_on_top = true; };
      },
      route_on_top);

  return DramaFeedStage(true, true, route.initial_episode_index, std::move(carrier), qoe_hud, combo_hint,
                        unlocked_episodes, [nav] { nav.Pop(); });
}

[[huxerui::composable]]
View FeedPreviewApp() {
  auto path = UseState(NavigationPath<DramaRoute>{});
  auto handoff = UseState(std::make_shared<HandoffCarrier>());
  auto unlocked_episodes = UseState(std::unordered_set<std::string>{});
  auto qoe_hud = UseState(std::string{"TTFF 等待首帧..."});
  auto combo_hint = UseState(std::string{});
  auto route_on_top = UseState(true);
  std::shared_ptr<HandoffCarrier> carrier = handoff;

  return MaterialDarkTheme {
    NavigationStack(
        [carrier, route_on_top, unlocked_episodes, qoe_hud, combo_hint] {
          return HomeFeedRoot(carrier, route_on_top, unlocked_episodes, qoe_hud, combo_hint);
        },
        path,
        [carrier, route_on_top, unlocked_episodes, qoe_hud, combo_hint](const DramaRoute& route) {
          return DramaDetailRoutePage(route, carrier, route_on_top, unlocked_episodes, qoe_hud, combo_hint);
        }),
  };
}

} // namespace

View App() {
  return FeedPreviewApp();
}

const Application application{
    App,
    {
        .window = {
            .title = "VideoFeed Preview",
            .initial_size = {396.0F, 704.0F},
        },
        .application_hooks = {
            huxerui::media::Install,
            huxerui::videofeed::Install,
        },
    },
};
