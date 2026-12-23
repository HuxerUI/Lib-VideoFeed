#include "ui/feed_pager.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include <huxerui/animation.h>
#include <huxerui/modifier.h>
#include <huxerui/semantics.h>

namespace huxerui::videofeed::detail {

namespace {

struct PagerSharedStateKey {
  using Value = std::shared_ptr<PagerSharedState>;
};

struct FeedPagerModifier {
  class Extension;

  std::shared_ptr<FeedEngine> engine;
  std::shared_ptr<PagerSharedState> shared;
  TaskScope tasks;
  ScrollController scroll_controller;
  std::size_t item_count = 0;
  std::size_t current_index = 0;
  ProgrammaticNavRequest nav_request{};
  bool vertical_swipe_enabled = true;
  bool wheel_paging_enabled = true;

  bool operator==(const FeedPagerModifier& other) const {
    return engine == other.engine && shared == other.shared && scroll_controller == other.scroll_controller &&
           item_count == other.item_count && current_index == other.current_index &&
           nav_request == other.nav_request && vertical_swipe_enabled == other.vertical_swipe_enabled &&
           wheel_paging_enabled == other.wheel_paging_enabled;
  }
};

class FeedPagerModifier::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const FeedPagerModifier& spec) { Update(node, spec); }

  void Update(ViewNode& node, const FeedPagerModifier& spec) {
    const std::uint64_t previous_nav_serial = spec_.nav_request.serial;
    const bool first_update = !initialized_;
    spec_ = spec;
    initialized_ = true;

    // Avoid calling ScrollController::Metrics() inside Update(), which runs inside ComposeScope and would otherwise
    // subscribe VideoFeedImpl to every scroll-offset change.
    const float extent = ResolveLayoutExtent(node);
    if (spec_.item_count == 0) {
      animating_ = false;
      dragging_ = false;
      awaiting_commit_ = false;
      anchored_index_ = 0;
      drag_anchor_index_ = 0;
      release_displacement_pages_ = 0.0F;
      snap_current_page_ = 0.0F;
      SyncSharedState();
      return;
    }
    if (anchored_index_ >= spec_.item_count) {
      anchored_index_ = spec_.item_count - 1;
    }
    if (!dragging_) {
      drag_anchor_index_ = anchored_index_;
    }

    if (first_update) {
      anchored_index_ = std::min(spec_.current_index, spec_.item_count - 1);
      drag_anchor_index_ = anchored_index_;
      snap_current_page_ = static_cast<float>(anchored_index_);
      SyncSharedState();
      return;
    }

    if (spec_.nav_request.serial != previous_nav_serial) {
      const float previous_page = animating_ ? snap_current_page_ : static_cast<float>(anchored_index_);
      const std::size_t target = std::min(spec_.nav_request.target_index, spec_.item_count - 1);
      awaiting_commit_ = false;
      if (extent <= 0.0F || !spec_.nav_request.animate) {
        animating_ = false;
        dragging_ = false;
        anchored_index_ = target;
        drag_anchor_index_ = target;
        snap_current_page_ = static_cast<float>(target);
        SyncSharedState();
        if (extent > 0.0F) {
          spec_.scroll_controller.ScrollTo(static_cast<float>(target) * extent);
        }
        pending_settle_index_ = target;
        InvalidatePaint();
      } else {
        anchored_index_ = target;
        drag_anchor_index_ = target;
        StartSnapAnimation(node, target, previous_page);
      }
      return;
    }

    SyncSharedState();
  }

  PaintInvalidation PrepareGeometry(ViewNode& node, TextMeasurer&) override {
    const Rect bounds = node.ContentBounds();
    if (std::isfinite(bounds.width) && std::isfinite(bounds.height) && bounds.width > 0.0F && bounds.height > 0.0F) {
      const Size viewport{bounds.width, bounds.height};
      if (spec_.shared) {
        spec_.shared->viewport_size = viewport;
        spec_.shared->committed_extent = viewport.height;
      }
      if (std::abs(viewport.width - reported_viewport_size_.width) >= 0.5F ||
          std::abs(viewport.height - reported_viewport_size_.height) >= 0.5F) {
        reported_viewport_size_ = viewport;
        if (spec_.engine) {
          spec_.tasks.Post([engine = spec_.engine, viewport] {
            if (!engine->IsClosed()) {
              engine->SetViewportSize(viewport);
            }
          });
        }
      }
    }
    return PaintInvalidation::None;
  }

  float OnPreScroll(ViewNode& node, Axis axis, float available, ScrollSource source) override {
    if (axis != Axis::Vertical || !std::isfinite(available) || available == 0.0F) {
      return 0.0F;
    }
    if (spec_.item_count <= 1) {
      return 0.0F;
    }
    if (!spec_.vertical_swipe_enabled) {
      return available;
    }
    if (source == ScrollSource::Wheel) {
      if (!spec_.wheel_paging_enabled) {
        return available;
      }
      if (std::abs(available) >= 12.0F && !animating_ && !dragging_ && !awaiting_commit_) {
        const std::size_t from = anchored_index_;
        const std::size_t target = available > 0.0F ? std::min(from + 1, spec_.item_count - 1)
                                                    : (from > 0 ? from - 1 : 0);
        if (target != from && (!spec_.engine || spec_.engine->CanChangePage(from, target))) {
          anchored_index_ = target;
          drag_anchor_index_ = target;
          SyncSharedState();
          if (spec_.engine) {
            spec_.engine->OnUserPageChanged(target, false);
          }
          StartSnapAnimation(node, target, std::nullopt);
        }
      }
      return available;
    }
    if (source == ScrollSource::Drag || source == ScrollSource::Gesture) {
      const float extent = ResolveExtent(node);
      if (extent <= 0.0F) {
        return 0.0F;
      }
      // Allow rubber-band overscroll at the first/last page; clamp interior drag excursion to +-1 page from anchor.
      // Guarantee returned consumption always matches available's sign and never exceeds |available|.
      const std::size_t anchor = std::min(dragging_ ? drag_anchor_index_ : anchored_index_, spec_.item_count - 1);
      const float anchor_offset = static_cast<float>(anchor) * extent;
      const float current = spec_.scroll_controller.Offset();
      const float desired = current + available;
      float consumed = 0.0F;
      if (available > 0.0F) {
        if (anchor + 1 < spec_.item_count) {
          const float limit = anchor_offset + extent;
          if (desired > limit) {
            consumed = desired - std::max(current, limit);
          }
        }
        consumed = std::clamp(consumed, 0.0F, available);
      } else {
        if (anchor > 0) {
          const float limit = anchor_offset - extent;
          if (desired < limit) {
            consumed = desired - std::min(current, limit);
          }
        }
        consumed = std::clamp(consumed, available, 0.0F);
      }
      return std::isfinite(consumed) ? consumed : 0.0F;
    }
    return 0.0F;
  }

  float OnPreFling(ViewNode&, Axis axis, float available_velocity) override {
    if (axis != Axis::Vertical || !std::isfinite(available_velocity)) {
      return 0.0F;
    }
    if (dragging_ || awaiting_commit_) {
      release_velocity_ = available_velocity;
    }
    return available_velocity;
  }

  void OnScrollActivity(ViewNode& node, const ScrollActivity& activity) override {
    if (activity.axis != Axis::Vertical ||
        (activity.source != ScrollSource::Drag && activity.source != ScrollSource::Gesture)) {
      return;
    }
    const float extent = activity.metrics.viewport_extent > 0.0F ? activity.metrics.viewport_extent : ResolveExtent(node);
    if (extent <= 0.0F || spec_.item_count == 0) {
      return;
    }

    if (activity.phase == ScrollPhase::Begin) {
      dragging_ = true;
      animating_ = false;
      awaiting_commit_ = false;
      release_velocity_ = 0.0F;
      release_displacement_pages_ = 0.0F;
      const float clamped_offset = std::clamp(activity.metrics.offset, 0.0F,
                                              static_cast<float>(spec_.item_count - 1) * extent);
      drag_anchor_index_ = std::min<std::size_t>(
          spec_.item_count - 1, static_cast<std::size_t>(std::round(clamped_offset / extent)));
      anchored_index_ = drag_anchor_index_;
      snap_current_page_ = clamped_offset / extent;
      if (spec_.shared) {
        spec_.shared->committed_extent = extent;
      }
      SyncSharedState();
      if (spec_.engine) {
        spec_.engine->OnUserTouchDown();
      }
      return;
    }

    if (activity.phase == ScrollPhase::Update && dragging_) {
      const float anchor_offset = static_cast<float>(drag_anchor_index_) * extent;
      const float normalized = (activity.metrics.offset - anchor_offset) / extent;
      snap_current_page_ = static_cast<float>(drag_anchor_index_) + normalized;
      SyncSharedState();
      if (spec_.engine) {
        spec_.engine->OnUserDragProgress(normalized);
      }
      return;
    }

    if (activity.phase == ScrollPhase::End && dragging_) {
      dragging_ = false;
      if (activity.source == ScrollSource::Gesture) {
        release_velocity_ = activity.release_velocity;
      }
      const float anchor_offset = static_cast<float>(drag_anchor_index_) * extent;
      release_displacement_pages_ = (activity.metrics.offset - anchor_offset) / extent;
      snap_current_page_ = static_cast<float>(drag_anchor_index_) + release_displacement_pages_;
      // Defer target commit by one frame so OnPreFling (dispatched right after End) populates release_velocity_.
      awaiting_commit_ = true;
      SyncSharedState();
      spec_.scroll_controller.ScrollTo(activity.metrics.offset);
      InvalidatePaint();
      return;
    }

    if (activity.phase == ScrollPhase::Cancel && dragging_) {
      dragging_ = false;
      awaiting_commit_ = false;
      anchored_index_ = drag_anchor_index_;
      SyncSharedState();
      StartSnapAnimation(node, drag_anchor_index_, std::nullopt);
    }
  }

  FrameResult OnFrame(ViewNode& node, const FrameInfo& frame) override {
    if (awaiting_commit_) {
      awaiting_commit_ = false;
      SyncSharedState();
      CommitReleaseTarget(node);
      return {.needs_frame = animating_ || pending_settle_index_.has_value()};
    }
    if (pending_settle_index_.has_value() && !animating_) {
      const std::size_t settled = *pending_settle_index_;
      pending_settle_index_.reset();
      if (spec_.engine) {
        spec_.engine->OnUserPageSettled(settled);
      }
      return {};
    }
    if (!animating_) {
      return {};
    }
    const float extent = ResolveLayoutExtent(node);
    if (extent <= 0.0F) {
      animating_ = false;
      SyncSharedState();
      return {};
    }
    const float target_offset = static_cast<float>(snap_target_index_) * extent;
    const MotionAdvanceResult advance = snap_motion_.Advance(frame);
    const float current_page =
        snap_start_page_ + (static_cast<float>(snap_target_index_) - snap_start_page_) * snap_motion_.Value();
    snap_current_page_ = current_page;
    SyncSharedState();
    const float current_offset = current_page * extent;
    spec_.scroll_controller.ScrollTo(current_offset);

    if (!advance.needs_frame && !advance.wake_after.has_value()) {
      animating_ = false;
      snap_current_page_ = static_cast<float>(snap_target_index_);
      SyncSharedState();
      spec_.scroll_controller.ScrollTo(target_offset);
      if (spec_.engine) {
        spec_.engine->OnUserPageSettled(snap_target_index_);
      }
      return {};
    }
    return {.needs_frame = advance.needs_frame, .wake_after = advance.wake_after};
  }

private:
  void SyncSharedState() noexcept {
    if (!spec_.shared) {
      return;
    }
    spec_.shared->anchored_index = anchored_index_;
    spec_.shared->drag_anchor_index = drag_anchor_index_;
    spec_.shared->dragging = dragging_;
    spec_.shared->awaiting_commit = awaiting_commit_;
    spec_.shared->animating = animating_;
    spec_.shared->release_displacement_pages = release_displacement_pages_;
    spec_.shared->snap_current_page = snap_current_page_;
  }

  void CommitReleaseTarget(const ViewNode& node) {
    const float extent = ResolveLayoutExtent(node);
    std::size_t proposed = drag_anchor_index_;
    if (extent > 0.0F && spec_.item_count > 0) {
      constexpr float kDecisiveVelocity = 480.0F;
      constexpr float kCommitFraction = 0.28F;
      const bool velocity_trigger = std::abs(release_velocity_) >= kDecisiveVelocity;
      const bool distance_trigger = std::abs(release_displacement_pages_) >= kCommitFraction;
      if (velocity_trigger || distance_trigger) {
        const float dir_signal = velocity_trigger ? release_velocity_ : release_displacement_pages_;
        if (dir_signal > 0.0F && drag_anchor_index_ + 1 < spec_.item_count) {
          proposed = drag_anchor_index_ + 1;
        } else if (dir_signal < 0.0F && drag_anchor_index_ > 0) {
          proposed = drag_anchor_index_ - 1;
        }
      }
    }

    if (proposed != drag_anchor_index_ && spec_.engine && !spec_.engine->CanChangePage(drag_anchor_index_, proposed)) {
      proposed = drag_anchor_index_;
    }

    anchored_index_ = proposed;
    SyncSharedState();
    if (proposed != drag_anchor_index_ && spec_.engine) {
      spec_.engine->OnUserPageChanged(proposed, false);
    }
    StartSnapAnimation(node, proposed, static_cast<float>(drag_anchor_index_) + release_displacement_pages_);
  }

  float ResolveLayoutExtent(const ViewNode& node) const noexcept {
    const float bounds_extent = node.ContentBounds().height;
    if (std::isfinite(bounds_extent) && bounds_extent > 0.0F) {
      return bounds_extent;
    }
    if (spec_.shared && spec_.shared->viewport_size.height > 0.0F) {
      return spec_.shared->viewport_size.height;
    }
    return 0.0F;
  }

  float ResolveExtent(const ViewNode& node) const noexcept {
    const float layout_extent = ResolveLayoutExtent(node);
    if (layout_extent > 0.0F) {
      return layout_extent;
    }
    return spec_.scroll_controller.ViewportExtent();
  }

  void StartSnapAnimation(const ViewNode& node, std::size_t target_index, std::optional<float> explicit_start_page) {
    const float extent = ResolveLayoutExtent(node);
    if (extent <= 0.0F) {
      animating_ = false;
      snap_current_page_ = static_cast<float>(target_index);
      SyncSharedState();
      return;
    }
    const float start_page =
        explicit_start_page.has_value() ? *explicit_start_page : (spec_.scroll_controller.Offset() / extent);
    const float current = start_page * extent;
    const float target_offset = static_cast<float>(target_index) * extent;
    snap_target_index_ = target_index;
    if (std::abs(target_offset - current) < 0.5F) {
      animating_ = false;
      snap_current_page_ = static_cast<float>(target_index);
      SyncSharedState();
      spec_.scroll_controller.ScrollTo(target_offset);
      pending_settle_index_ = target_index;
      InvalidatePaint();
      return;
    }
    snap_start_page_ = start_page;
    snap_current_page_ = start_page;
    snap_motion_.Set(0.0F);
    snap_motion_.AnimateTo(1.0F, TweenSpec{.duration = 0.22, .easing = Easing::EaseOut});
    animating_ = true;
    SyncSharedState();
    // Wake the next frame cleanly through a zero-visual-change scroll sync so OnFrame advances MotionController.
    spec_.scroll_controller.ScrollTo(current);
    InvalidatePaint();
  }

  FeedPagerModifier spec_;
  bool initialized_ = false;
  bool dragging_ = false;
  bool awaiting_commit_ = false;
  bool animating_ = false;
  std::size_t drag_anchor_index_ = 0;
  std::size_t anchored_index_ = 0;
  std::size_t snap_target_index_ = 0;
  std::optional<std::size_t> pending_settle_index_;
  float snap_start_page_ = 0.0F;
  float snap_current_page_ = 0.0F;
  float release_displacement_pages_ = 0.0F;
  float release_velocity_ = 0.0F;
  Size reported_viewport_size_{};
  MotionController snap_motion_{};
};

} // namespace

VirtualLayoutResult FeedViewportPager::Measure(VirtualLayoutContext& context, ViewNode& node, Constraints constraints) {
  VirtualLayoutResult result;
  result.SetAxis(Axis::Vertical);
  const float width = constraints.HasBoundedWidth() ? constraints.max_width : constraints.min_width;
  const float height = constraints.HasBoundedHeight() ? constraints.max_height : constraints.min_height;
  const Size viewport_size = constraints.Constrain(Size{width, height});
  result.SetSize(viewport_size);

  const auto shared = node.LayoutValueOr<PagerSharedStateKey>({});
  if (shared && viewport_size.width > 0.0F && viewport_size.height > 0.0F) {
    shared->viewport_size = viewport_size;
  }

  const std::size_t count = context.ItemCount();
  if (count == 0 || viewport_size.height <= 0.0F) {
    result.SetContentSize(Size{viewport_size.width, 0.0F});
    return result;
  }

  const float extent = viewport_size.height;
  const float max_offset = extent * static_cast<float>(count - 1);
  result.SetContentSize(Size{viewport_size.width, extent * static_cast<float>(count)});
  result.SetCollectionSemantics(SemanticRole::ScrollView, SemanticRole::Generic, SemanticCollection{.item_count = count});

  const VirtualViewport viewport = context.Viewport();
  float effective_offset = std::clamp(viewport.offset.y, 0.0F, max_offset);
  std::optional<std::size_t> forced_anchor;

  // Keep the active page anchored across orientation switches, foldable transitions, window resizes, and multi-pass
  // parent layout. Measure() must remain purely idempotent before LayoutNode() commits pending_scroll_offset.
  if (shared) {
    if (!shared->dragging && !shared->animating && !shared->awaiting_commit) {
      const std::size_t target = std::min(shared->anchored_index, count - 1);
      const float target_offset = static_cast<float>(target) * extent;
      if (std::abs(viewport.offset.y - target_offset) > 0.5F) {
        result.SetScrollOffset(target_offset);
      }
      effective_offset = target_offset;
      forced_anchor = target;
    } else if (shared->awaiting_commit) {
      const std::size_t drag_anchor = std::min(shared->drag_anchor_index, count - 1);
      const float target_offset = std::clamp(
          (static_cast<float>(drag_anchor) + shared->release_displacement_pages) * extent, 0.0F, max_offset);
      if (std::abs(viewport.offset.y - target_offset) > 0.5F) {
        result.SetScrollOffset(target_offset);
      }
      effective_offset = target_offset;
    } else if (shared->animating) {
      if (shared->committed_extent > 0.0F && std::abs(extent - shared->committed_extent) > 0.5F) {
        const float target_offset = std::clamp(shared->snap_current_page * extent, 0.0F, max_offset);
        if (std::abs(viewport.offset.y - target_offset) > 0.5F) {
          result.SetScrollOffset(target_offset);
        }
        effective_offset = target_offset;
      }
    } else if (shared->dragging) {
      if (shared->committed_extent > 0.0F && std::abs(extent - shared->committed_extent) > 0.5F) {
        const std::size_t drag_anchor = std::min(shared->drag_anchor_index, count - 1);
        const float prev_extent = shared->committed_extent;
        const float prev_max = prev_extent * static_cast<float>(count - 1);
        const float prev_offset = std::clamp(viewport.offset.y, 0.0F, prev_max);
        const float frac = std::clamp(
            (prev_offset - static_cast<float>(drag_anchor) * prev_extent) / prev_extent, -1.0F, 1.0F);
        const float target_offset = std::clamp((static_cast<float>(drag_anchor) + frac) * extent, 0.0F, max_offset);
        if (std::abs(viewport.offset.y - target_offset) > 0.5F) {
          result.SetScrollOffset(target_offset);
        }
        effective_offset = target_offset;
      }
    }
  }

  const std::size_t anchor = forced_anchor.value_or(
      std::min<std::size_t>(count - 1, static_cast<std::size_t>(std::round(effective_offset / extent))));

  // Materialize and pre-place [anchor - 1, anchor, anchor + 1] (at most 3 full-screen pages) so adjacent surfaces are
  // laid out offscreen before touch-down while memory stays O(1).
  const std::size_t first = anchor > 0 ? anchor - 1 : 0;
  const std::size_t last = std::min(count - 1, anchor + 1);
  const Constraints page_constraints{viewport_size.width, viewport_size.width, extent, extent};

  for (std::size_t index = first; index <= last; ++index) {
    ViewNode& page = context.Item(index);
    context.Measure(page, page_constraints);
    result.Place(page, Point{0.0F, static_cast<float>(index) * extent}, SemanticCollectionItem{.index = index});
  }
  return result;
}

std::optional<float> FeedViewportPager::ScrollOffsetForItem(ViewNode&, std::size_t index, ScrollAlignment,
                                                            float viewport_extent) {
  if (viewport_extent <= 0.0F) {
    return std::nullopt;
  }
  return static_cast<float>(index) * viewport_extent;
}

View BuildFeedViewportPager(std::shared_ptr<FeedEngine> engine, std::shared_ptr<PagerSharedState> shared,
                            TaskScope tasks, ScrollController scroll_controller, std::size_t item_count,
                            std::size_t current_index, ProgrammaticNavRequest nav_request, bool vertical_swipe_enabled,
                            bool wheel_paging_enabled, std::function<View(std::size_t)> page_builder) {
  const auto layout_shared = shared;
  return FeedViewportPager(item_count, std::move(page_builder))
      .Controller(scroll_controller)
      .LayoutValue<PagerSharedStateKey>(layout_shared)
      .With(
          ScrollPhysics{
              .fling_enabled = false,
              .overscroll = OverscrollMode::DragOnly,
              .overscroll_resistance = 0.35F,
              .maximum_overscroll = 64.0F,
          },
          FeedPagerModifier{
              .engine = std::move(engine),
              .shared = std::move(shared),
              .tasks = std::move(tasks),
              .scroll_controller = std::move(scroll_controller),
              .item_count = item_count,
              .current_index = current_index,
              .nav_request = nav_request,
              .vertical_swipe_enabled = vertical_swipe_enabled,
              .wheel_paging_enabled = wheel_paging_enabled,
          });
}

} // namespace huxerui::videofeed::detail
