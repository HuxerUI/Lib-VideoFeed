#pragma once

#include <cstddef>
#include <functional>
#include <memory>

#include <huxerui/view.h>
#include <huxerui/videofeed/events.h>
#include <huxerui/videofeed/options.h>

#include "core/engine/feed_engine.h"
#include "ui/feed_pager.h"

namespace huxerui::videofeed::detail {

View BuildFeedPageStage(std::shared_ptr<FeedEngine> engine, std::shared_ptr<PagerSharedState> pager_shared,
                        VideoFeedController controller, std::size_t index, FeedItem item, VideoFeedOptions options,
                        std::function<void(const DoubleTapLikeEvent&)> on_double_tap_like);

} // namespace huxerui::videofeed::detail
