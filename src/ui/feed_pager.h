#pragma once

#include <cstddef>
#include <functional>
#include <memory>

#include <huxerui/scroll.h>
#include <huxerui/view.h>
#include <huxerui/virtual_layout.h>

#include "core/engine/feed_engine.h"

namespace huxerui::videofeed::detail {

class FeedViewportPager final : public VirtualLayout<FeedViewportPager> {
public:
  using VirtualLayout::VirtualLayout;

  static VirtualLayoutResult Measure(VirtualLayoutContext& context, ViewNode& node, Constraints constraints);

  static std::optional<float> ScrollOffsetForItem(ViewNode& node, std::size_t index, ScrollAlignment alignment,
                                                  float viewport_extent);
};

View BuildFeedViewportPager(std::shared_ptr<FeedEngine> engine, ScrollController scroll_controller,
                            std::size_t item_count, std::size_t current_index, ProgrammaticNavRequest nav_request,
                            bool vertical_swipe_enabled, bool wheel_paging_enabled,
                            std::function<View(std::size_t)> page_builder);

} // namespace huxerui::videofeed::detail
