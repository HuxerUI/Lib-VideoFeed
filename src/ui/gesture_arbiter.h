#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include <huxerui/view.h>
#include <huxerui/videofeed/events.h>
#include <huxerui/videofeed/options.h>

#include "core/engine/feed_engine.h"

namespace huxerui::videofeed::detail {

View BuildVideoGestureLayer(std::shared_ptr<FeedEngine> engine, std::size_t index, std::string item_id,
                            GestureOptions options, std::function<void(const DoubleTapLikeEvent&)> on_double_tap_like);

} // namespace huxerui::videofeed::detail
