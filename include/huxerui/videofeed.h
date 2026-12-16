#pragma once

/// @file
/// @brief Umbrella header for HuxerUI::VideoFeed, a vertical full-screen video feed player suite for HuxerUI.
///
/// Link HuxerUI::VideoFeed (which transitively brings in HuxerUI::Media) and register both huxerui::media::Install and
/// huxerui::videofeed::Install in AppOptions::application_hooks.

#include <huxerui/videofeed/controller.h>
#include <huxerui/videofeed/events.h>
#include <huxerui/videofeed/interceptor.h>
#include <huxerui/videofeed/item.h>
#include <huxerui/videofeed/options.h>
#include <huxerui/videofeed/slots.h>
#include <huxerui/videofeed/types.h>
