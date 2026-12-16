#include "ui/feed_pager.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <huxerui/animation.h>
#include <huxerui/modifier.h>
#include <huxerui/semantics.h>

namespace huxerui::videofeed::detail {

namespace {

struct FeedPagerModifier {
  class Extension;

  std::shared_ptr<FeedEngine> engine;
  ScrollController scroll_controller;
  std::size_t item_count = 0;
  std::size_t current_index = 0;
  ProgrammaticNavRequest nav_request{};
  bool vertical_swipe_enabled = true;
  bool wheel_paging_enabled = true;

  bool operator==(const FeedPagerModifier&) const = default;
};

class FeedPagerModifier::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const FeedPagerModifier& spec) { Update(node, spec); }

  void Update(ViewNode& node, const FeedPagerModifier& spec) {
    const std::uint64_t previous_nav_serial = spec_.nav_request.serial;
    const bool first_update = !initialized_;
    spec_ = spec;
    initialized_ = true;

    const float extent = ResolveExtent(node);
    if (spec_.item_count == 0) {
      animating_ = false;
      dragging_ = false;
      awaiting_commit_ = false;
      anchored_index_ = 0;
      drag_anchor_index_ = 0;
      return;
    }
    if (anchored_index_ >= spec_.item_count) {
      anchored_index_ = spec_.item_count - 1;
    }
    if (!dragging_) {
      drag_anchor_index_ = anchored_index_;
    }

    if (first_update && spec_.current_index > 0 && extent > 0.0F) {
      anchored_index_ = std::min(spec_.current_index, spec_.item_count - 1);
      drag_anchor_index_ = anchored_index_;
      spec_.scroll_controller.ScrollTo(static_cast<float>(anchored_index_) * extent);
      return;
    }

    if (spec_.nav_request.serial != previous_nav_serial) {
      const std::size_t target = std::min(spec_.nav_request.target_index, spec_.item_count - 1);
      awaiting_commit_ = false;
      if (extent <= 0.0F || !spec_.nav_request.animate) {
        animating_ = false;
        dragging_ = false;
        anchored_index_ = target;
        drag_anchor_index_ = target;
        if (extent > 0.0F) {
          spec_.scroll_controller.ScrollTo(static_cast<float>(target) * extent);
        }
        pending_settle_index_ = target;
        InvalidatePaint();
      } else {
        anchored_index_ = target;
        drag_anchor_index_ = target;
        StartSnapAnimation(node, target);
      }
    }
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
          if (spec_.engine) {
            spec_.engine->OnUserPageChanged(target, false);
          }
          StartSnapAnimation(node, target);
        }
      }
      return available;
    }
    if (source == ScrollSource::Drag) {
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
    if (activity.axis != Axis::Vertical || activity.source != ScrollSource::Drag) {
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
      release_displacement_ = 0.0F;
      const float clamped_offset = std::clamp(activity.metrics.offset, 0.0F,
                                              static_cast<float>(spec_.item_count - 1) * extent);
      drag_anchor_index_ = std::min<std::size_t>(
          spec_.item_count - 1, static_cast<std::size_t>(std::round(clamped_offset / extent)));
      anchored_index_ = drag_anchor_index_;
      if (spec_.engine) {
        spec_.engine->OnUserTouchDown();
      }
      return;
    }

    if (activity.phase == ScrollPhase::Update && dragging_) {
      const float anchor_offset = static_cast<float>(drag_anchor_index_) * extent;
      const float normalized = (activity.metrics.offset - anchor_offset) / extent;
      if (spec_.engine) {
        spec_.engine->OnUserDragProgress(normalized);
      }
      return;
    }

    if (activity.phase == ScrollPhase::End && dragging_) {
      dragging_ = false;
      const float anchor_offset = static_cast<float>(drag_anchor_index_) * extent;
      release_displacement_ = activity.metrics.offset - anchor_offset;
      // Defer target commit by one frame so OnPreFling (dispatched right after End) populates release_velocity_.
      awaiting_commit_ = true;
      spec_.scroll_controller.ScrollTo(activity.metrics.offset);
      InvalidatePaint();
      return;
    }

    if (activity.phase == ScrollPhase::Cancel && dragging_) {
      dragging_ = false;
      awaiting_commit_ = false;
      anchored_index_ = drag_anchor_index_;
      StartSnapAnimation(node, drag_anchor_index_);
    }
  }

  FrameResult OnFrame(ViewNode& node, const FrameInfo& frame) override {
    if (awaiting_commit_) {
      awaiting_commit_ = false;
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
    const float extent = ResolveExtent(node);
    if (extent <= 0.0F) {
      animating_ = false;
      return {};
    }
    const float target_offset = static_cast<float>(snap_target_index_) * extent;
    const MotionAdvanceResult advance = snap_motion_.Advance(frame);
    const float current_offset = snap_start_offset_ + (target_offset - snap_start_offset_) * snap_motion_.Value();
    spec_.scroll_controller.ScrollTo(current_offset);

    if (!advance.needs_frame && !advance.wake_after.has_value()) {
      animating_ = false;
      spec_.scroll_controller.ScrollTo(target_offset);
      if (spec_.engine) {
        spec_.engine->OnUserPageSettled(snap_target_index_);
      }
      return {};
    }
    return {.needs_frame = advance.needs_frame, .wake_after = advance.wake_after};
  }

private:
  void CommitReleaseTarget(const ViewNode& node) {
    const float extent = ResolveExtent(node);
    std::size_t proposed = drag_anchor_index_;
    if (extent > 0.0F && spec_.item_count > 0) {
      constexpr float kDecisiveVelocity = 480.0F;
      constexpr float kCommitFraction = 0.28F;
      const bool velocity_trigger = std::abs(release_velocity_) >= kDecisiveVelocity;
      const bool distance_trigger = std::abs(release_displacement_) >= extent * kCommitFraction;
      if (velocity_trigger || distance_trigger) {
        const float dir_signal = velocity_trigger ? release_velocity_ : release_displacement_;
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
    if (proposed != drag_anchor_index_ && spec_.engine) {
      spec_.engine->OnUserPageChanged(proposed, false);
    }
    StartSnapAnimation(node, proposed);
  }

  float ResolveExtent(const ViewNode& node) const noexcept {
    const float ctrl_extent = spec_.scroll_controller.ViewportExtent();
    if (ctrl_extent > 0.0F) {
      return ctrl_extent;
    }
    return node.ContentBounds().height;
  }

  void StartSnapAnimation(const ViewNode& node, std::size_t target_index) {
    const float extent = ResolveExtent(node);
    if (extent <= 0.0F) {
      animating_ = false;
      return;
    }
    const float current = spec_.scroll_controller.Offset();
    const float target_offset = static_cast<float>(target_index) * extent;
    snap_target_index_ = target_index;
    if (std::abs(target_offset - current) < 0.5F) {
      animating_ = false;
      spec_.scroll_controller.ScrollTo(target_offset);
      pending_settle_index_ = target_index;
      InvalidatePaint();
      return;
    }
    snap_start_offset_ = current;
    snap_motion_.Set(0.0F);
    snap_motion_.AnimateTo(1.0F, TweenSpec{.duration = 0.22, .easing = Easing::EaseOut});
    animating_ = true;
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
  float snap_start_offset_ = 0.0F;
  float release_displacement_ = 0.0F;
  float release_velocity_ = 0.0F;
  MotionController snap_motion_{};
};

} // namespace

VirtualLayoutResult FeedViewportPager::Measure(VirtualLayoutContext& context, ViewNode&, Constraints constraints) {
  VirtualLayoutResult result;
  result.SetAxis(Axis::Vertical);
  const float width = constraints.HasBoundedWidth() ? constraints.max_width : constraints.min_width;
  const float height = constraints.HasBoundedHeight() ? constraints.max_height : constraints.min_height;
  const Size viewport_size = constraints.Constrain(Size{width, height});
  result.SetSize(viewport_size);

  const std::size_t count = context.ItemCount();
  if (count == 0 || viewport_size.height <= 0.0F) {
    result.SetContentSize(Size{viewport_size.width, 0.0F});
    return result;
  }

  const float extent = viewport_size.height;
  result.SetContentSize(Size{viewport_size.width, extent * static_cast<float>(count)});
  result.SetCollectionSemantics(SemanticRole::ScrollView, SemanticRole::Generic, SemanticCollection{.item_count = count});

  const VirtualViewport viewport = context.Viewport();
  const float clamped_offset = std::clamp(viewport.offset.y, 0.0F, extent * static_cast<float>(count - 1));
  const std::size_t anchor =
      std::min<std::size_t>(count - 1, static_cast<std::size_t>(std::round(clamped_offset / extent)));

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

View BuildFeedViewportPager(std::shared_ptr<FeedEngine> engine, ScrollController scroll_controller,
                            std::size_t item_count, std::size_t current_index, ProgrammaticNavRequest nav_request,
                            bool vertical_swipe_enabled, bool wheel_paging_enabled,
                            std::function<View(std::size_t)> page_builder) {
  return FeedViewportPager(item_count, std::move(page_builder))
      .Controller(scroll_controller)
      .With(
          ScrollPhysics{
              .fling_enabled = false,
              .overscroll_enabled = true,
              .overscroll_resistance = 0.35F,
              .maximum_overscroll = 64.0F,
          },
          FeedPagerModifier{
              .engine = std::move(engine),
              .scroll_controller = std::move(scroll_controller),
              .item_count = item_count,
              .current_index = current_index,
              .nav_request = nav_request,
              .vertical_swipe_enabled = vertical_swipe_enabled,
              .wheel_paging_enabled = wheel_paging_enabled,
          });
}

} // namespace huxerui::videofeed::detail
