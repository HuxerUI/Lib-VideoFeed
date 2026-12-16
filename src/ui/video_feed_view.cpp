#include <huxerui/videofeed/options.h>

#include <cmath>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <huxerui/app.h>
#include <huxerui/event.h>
#include <huxerui/lifecycle.h>
#include <huxerui/scroll.h>
#include <huxerui/state.h>
#include <huxerui/task.h>
#include <huxerui/window.h>

#include "core/engine/feed_engine.h"
#include "ui/feed_pager.h"
#include "ui/page_stage.h"

namespace huxerui::videofeed {

namespace {

void ValidateGestureOptions(const GestureOptions& gestures) {
  if (!std::isfinite(gestures.double_tap_window.count()) || gestures.double_tap_window.count() < 0.0) {
    throw std::invalid_argument("HuxerUI VideoFeed double_tap_window must be finite and nonnegative");
  }
  if (!std::isfinite(gestures.like_combo_interval.count()) || gestures.like_combo_interval.count() < 0.0) {
    throw std::invalid_argument("HuxerUI VideoFeed like_combo_interval must be finite and nonnegative");
  }
  if (!std::isfinite(gestures.long_press_duration.count()) || gestures.long_press_duration.count() <= 0.0) {
    throw std::invalid_argument("HuxerUI VideoFeed long_press_duration must be finite and positive");
  }
  if (!std::isfinite(gestures.long_press_playback_rate) || gestures.long_press_playback_rate <= 0.0 ||
      gestures.long_press_playback_rate > 4.0) {
    throw std::invalid_argument("HuxerUI VideoFeed long_press_playback_rate must be finite and in (0, 4]");
  }
}

void SyncDeclaredItems(const std::shared_ptr<detail::FeedEngine>& engine, const std::vector<FeedItem>& items) {
  const auto& existing = engine->ItemsRef();
  bool identical = (existing.size() == items.size());
  if (identical) {
    for (std::size_t i = 0; i < existing.size(); ++i) {
      if (!(existing[i] == items[i])) {
        identical = false;
        break;
      }
    }
  }
  if (identical) {
    return;
  }

  bool is_pure_append = !existing.empty() && items.size() > existing.size();
  if (is_pure_append) {
    for (std::size_t i = 0; i < existing.size(); ++i) {
      if (!(existing[i] == items[i])) {
        is_pure_append = false;
        break;
      }
    }
  }
  if (is_pure_append) {
    engine->AppendItems(std::span<const FeedItem>(items).subspan(existing.size()));
  } else {
    engine->SetItems(items, 0);
  }
}

[[huxerui::composable]]
View VideoFeedImpl(VideoFeedController controller, std::optional<std::vector<FeedItem>> declared_items,
                   VideoFeedOptions options) {
  auto engine = detail::FeedControllerAccess::Engine(controller);
  if (!engine) {
    throw std::invalid_argument("HuxerUI VideoFeed requires a non-empty VideoFeedController");
  }
  ValidateGestureOptions(options.gestures);

  auto events = UseEvents();
  auto tasks = UseTaskScope();
  auto scroll_controller = UseScrollController();
  auto pager_shared_state = UseState(std::make_shared<detail::PagerSharedState>());
  std::shared_ptr<detail::PagerSharedState> pager_shared = pager_shared_state;
  const auto application = UseApplication();
  const auto window = UseWindow();

  Lifecycle(
      [engine, declared_items] {
        if (declared_items.has_value()) {
          SyncDeclaredItems(engine, *declared_items);
        }
      },
      engine, declared_items);

  Lifecycle(
      [engine, tasks, events, is_active = options.is_active, keep_playing = options.keep_playing_on_unmount] {
        engine->SetViewEventCallbacks(
            [events](std::size_t from, std::size_t to) {
              return events.Emit<VideoFeedEvents::BeforePageChange>(from, to).value_or(true);
            },
            [events](const PageChangedEvent& ev) { events.Emit<VideoFeedEvents::PageChanged>(ev); },
            [events](std::size_t idx) { events.Emit<VideoFeedEvents::PageSettled>(idx); },
            [events](const SpeedBoostEvent& ev) { events.Emit<VideoFeedEvents::SpeedBoostChanged>(ev); },
            [events](std::size_t idx, const std::string& id) {
              events.Emit<VideoFeedEvents::TrialLimitReached>(idx, id);
            },
            [events](const LoadMoreRequestedEvent& ev) { events.Emit<VideoFeedEvents::LoadMoreRequested>(ev); },
            [events](const TtffReport& report) { events.Emit<VideoFeedEvents::FirstFrameRendered>(report); },
            [events](const StallReport& report) { events.Emit<VideoFeedEvents::StallRecovered>(report); },
            [events](const PlaybackSummaryReport& report) { events.Emit<VideoFeedEvents::PlaybackSummary>(report); });
        engine->AttachView(tasks, is_active);
        return [engine, keep_playing] {
          engine->ClearViewEventCallbacks();
          engine->DetachView(keep_playing);
        };
      },
      engine);

  Lifecycle([engine, is_active = options.is_active] { engine->SetHostActive(is_active); }, engine, options.is_active);

  application.OnLifecycleChanged(
      [engine](ApplicationLifecycleState state) {
        engine->SetAppBackground(state != ApplicationLifecycleState::Active);
      },
      engine);

  window.OnLifecycleChanged(
      [engine](WindowLifecycleState state) { engine->SetWindowHidden(state == WindowLifecycleState::Background); },
      engine);

  // Subscribe only to low-frequency item list, programmatic jump revisions, and viewport size transitions (never
  // progress ticks or scrub state).
  (void)engine->ObserveItemsRevision();
  (void)engine->ViewportSize();
  const auto nav_request = engine->ObserveNavRequest();
  const std::size_t current_index = engine->CurrentIndex();
  std::vector<FeedItem> items_copy = engine->Items();
  if (items_copy.empty() && declared_items.has_value()) {
    items_copy = *declared_items;
  }

  auto on_double_tap_like = [events](const DoubleTapLikeEvent& ev) {
    events.Emit<VideoFeedEvents::DoubleTapLiked>(ev);
  };

  View pager = detail::BuildFeedViewportPager(
      engine, pager_shared, tasks, scroll_controller, items_copy.size(), current_index, nav_request,
      options.gestures.vertical_swipe_enabled, options.gestures.wheel_paging_enabled,
      [engine, pager_shared, controller, items_copy, options, on_double_tap_like](std::size_t index) -> View {
        const auto& item = items_copy[index];
        return detail::BuildFeedPageStage(engine, pager_shared, controller, index, item, options, on_double_tap_like)
            .Key(item.id);
      });

  std::vector<View> root_layers;
  root_layers.push_back(std::move(pager));
  if (options.slots.viewport_overlay) {
    root_layers.push_back(options.slots.viewport_overlay(controller));
  }

  return Stack(std::move(root_layers))
      .With(
          Background(Color::Black()),
          Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
          ClipChildren()
      );
}

} // namespace

View VideoFeed(VideoFeedController controller, VideoFeedOptions options) {
  return VideoFeedImpl(std::move(controller), std::nullopt, std::move(options));
}

View VideoFeed(VideoFeedController controller, std::span<const FeedItem> items, VideoFeedOptions options) {
  std::vector<FeedItem> copied(items.begin(), items.end());
  return VideoFeedImpl(std::move(controller), std::move(copied), std::move(options));
}

} // namespace huxerui::videofeed
