#include "ui/gesture_arbiter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

#include <huxerui/animation.h>
#include <huxerui/gesture.h>
#include <huxerui/lifecycle.h>
#include <huxerui/modifier.h>
#include <huxerui/paint.h>
#include <huxerui/semantics.h>
#include <huxerui/state.h>
#include <huxerui/task.h>
#include <huxerui/window.h>
#include <huxerui/videofeed/slots.h>

namespace huxerui::videofeed::detail {

namespace {

std::string FormatMediaClock(double seconds) {
  if (!std::isfinite(seconds) || seconds < 0.0) {
    seconds = 0.0;
  }
  const int total_sec = static_cast<int>(std::floor(seconds));
  const int minutes = total_sec / 60;
  const int secs = total_sec % 60;
  char buffer[32]{};
  std::snprintf(buffer, sizeof(buffer), "%02d:%02d", minutes, secs);
  return std::string(buffer);
}

struct TapArbiterState {
  TaskHandle single_tap_task;
  TaskHandle combo_reset_task;
  bool has_pending_first_tap = false;
  Point first_tap_window_pos{};
  std::uint32_t combo_count = 0;

  void CancelAll() {
    single_tap_task.Cancel();
    combo_reset_task.Cancel();
    has_pending_first_tap = false;
    combo_count = 0;
  }
};

struct FeedTapArbiterModifier {
  class Extension;

  std::shared_ptr<FeedEngine> engine;
  std::shared_ptr<TapArbiterState> arbiter;
  TaskScope tasks;
  std::size_t index = 0;
  std::string item_id;
  GestureOptions options{};
  std::shared_ptr<std::function<void(const DoubleTapLikeEvent&)>> on_double_tap_like;

  bool operator==(const FeedTapArbiterModifier& other) const {
    return engine == other.engine && arbiter == other.arbiter && index == other.index && item_id == other.item_id &&
           options == other.options && on_double_tap_like == other.on_double_tap_like;
  }
};

class FeedTapArbiterModifier::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const FeedTapArbiterModifier& spec) { Update(node, spec); }

  void Update(ViewNode&, const FeedTapArbiterModifier& spec) { spec_ = spec; }

  bool HitTest(ViewNode& node, Point point) const override {
    return node.IsEnabled() && node.Bounds().Contains(point);
  }

  PointerResult OnPointer(ViewNode& node, const PointerEvent& event) override {
    if (!spec_.options.single_tap_toggle_pause && !spec_.options.double_tap_like_enabled) {
      return PointerResult::Ignored;
    }

    if (event.type == PointerEventType::Down) {
      if (event.changed_button != PointerButton::Primary) {
        return PointerResult::Ignored;
      }
      tracking_pointer_ = event.pointer_id;
      down_local_pos_ = event.position;
      down_window_pos_ = node.LocalToWindow(event.position);
      moved_past_slop_ = false;
      // Return Observe so vertical paging drag and LongPressGesture can win ownership cleanly when active.
      return PointerResult::Observe;
    }

    if (!tracking_pointer_.has_value() || event.pointer_id != *tracking_pointer_) {
      return PointerResult::Ignored;
    }

    if (event.type == PointerEventType::Move) {
      const float dx = event.position.x - down_local_pos_.x;
      const float dy = event.position.y - down_local_pos_.y;
      if ((dx * dx + dy * dy) > (12.0F * 12.0F)) {
        moved_past_slop_ = true;
      }
      return PointerResult::Observe;
    }

    if (event.type == PointerEventType::Cancel) {
      tracking_pointer_.reset();
      moved_past_slop_ = false;
      return PointerResult::Ignored;
    }

    if (event.type == PointerEventType::Up) {
      tracking_pointer_.reset();
      const bool valid_tap = !moved_past_slop_;
      moved_past_slop_ = false;
      if (!valid_tap || !spec_.arbiter || !spec_.engine) {
        return PointerResult::Ignored;
      }

      const Point local_pos = event.position;
      const Point window_pos = node.LocalToWindow(event.position);
      HandleTapRelease(local_pos, window_pos);
      return PointerResult::Handled;
    }
    return PointerResult::Ignored;
  }

  void BuildSemantics(SemanticBuilder& builder) const override {
    builder.SetOwner(Semantics{.role = SemanticRole::Button, .label = "Video playback stage"});
    builder.AddAction(0, SemanticActionKind::Activate);
  }

  bool OnSemanticAction(std::uint64_t local_id, const SemanticAction& action) override {
    if (local_id == 0 && action.kind == SemanticActionKind::Activate && spec_.engine &&
        spec_.options.single_tap_toggle_pause) {
      return spec_.engine->TogglePlayPause();
    }
    return false;
  }

private:
  void HandleTapRelease(Point local_pos, Point window_pos) {
    auto& state = *spec_.arbiter;

    if (!spec_.options.double_tap_like_enabled) {
      if (spec_.options.single_tap_toggle_pause) {
        spec_.engine->TogglePlayPause();
      }
      return;
    }

    // Active combo sequence (3rd, 4th... consecutive rapid tap).
    if (state.combo_count > 0) {
      state.single_tap_task.Cancel();
      state.has_pending_first_tap = false;
      ++state.combo_count;
      EmitDoubleTap(local_pos, window_pos, state.combo_count);
      ArmComboReset();
      return;
    }

    // Second tap within double_tap_window & multi-tap slop completes a double-tap WITHOUT pausing playback.
    if (state.has_pending_first_tap) {
      const float dx = window_pos.x - state.first_tap_window_pos.x;
      const float dy = window_pos.y - state.first_tap_window_pos.y;
      if ((dx * dx + dy * dy) <= (28.0F * 28.0F)) {
        state.single_tap_task.Cancel();
        state.has_pending_first_tap = false;
        state.combo_count = 1;
        EmitDoubleTap(local_pos, window_pos, state.combo_count);
        ArmComboReset();
        return;
      }
    }

    // First tap: arm disambiguation timer before toggling play/pause.
    state.single_tap_task.Cancel();
    state.has_pending_first_tap = true;
    state.first_tap_window_pos = window_pos;

    auto arbiter = spec_.arbiter;
    auto engine = spec_.engine;
    const bool allow_single_tap = spec_.options.single_tap_toggle_pause;
    const auto window = spec_.options.double_tap_window;
    state.single_tap_task = spec_.tasks.Launch([arbiter, engine, allow_single_tap, window]() -> Task<void> {
      co_await Delay(window);
      if (!arbiter->has_pending_first_tap) {
        co_return;
      }
      arbiter->has_pending_first_tap = false;
      if (allow_single_tap && engine && !engine->IsClosed()) {
        engine->TogglePlayPause();
      }
    });
  }

  void EmitDoubleTap(Point local_pos, Point window_pos, std::uint32_t combo) {
    if (spec_.on_double_tap_like && *spec_.on_double_tap_like) {
      (*spec_.on_double_tap_like)(DoubleTapLikeEvent{
          .index = spec_.index,
          .item_id = spec_.item_id,
          .local_position = local_pos,
          .window_position = window_pos,
          .combo_count = combo,
      });
    }
  }

  void ArmComboReset() {
    auto arbiter = spec_.arbiter;
    const auto interval = spec_.options.like_combo_interval;
    arbiter->combo_reset_task.Cancel();
    arbiter->combo_reset_task = spec_.tasks.Launch([arbiter, interval]() -> Task<void> {
      co_await Delay(interval);
      arbiter->combo_count = 0;
    });
  }

  FeedTapArbiterModifier spec_;
  std::optional<std::int64_t> tracking_pointer_;
  Point down_local_pos_{};
  Point down_window_pos_{};
  bool moved_past_slop_ = false;
};

struct SeekBarPaintModifier {
  class Extension;

  std::shared_ptr<FeedEngine> engine;
  std::shared_ptr<float> measured_width;
  bool active_playing = false;
  bool scrubbing = false;
  double duration_seconds = 0.0;
  double fallback_position_seconds = 0.0;
  float buffered_fraction = 0.0F;

  bool operator==(const SeekBarPaintModifier& other) const {
    return engine == other.engine && measured_width == other.measured_width && active_playing == other.active_playing &&
           scrubbing == other.scrubbing && duration_seconds == other.duration_seconds &&
           fallback_position_seconds == other.fallback_position_seconds &&
           buffered_fraction == other.buffered_fraction;
  }
};

class SeekBarPaintModifier::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const SeekBarPaintModifier& spec) { Update(node, spec); }

  void Update(ViewNode&, const SeekBarPaintModifier& spec) {
    spec_ = spec;
    cached_position_seconds_ = spec_.fallback_position_seconds;
    InvalidatePaint();
  }

  PaintInvalidation PrepareGeometry(ViewNode& node, TextMeasurer&) override {
    const Rect bounds = node.Bounds();
    if (spec_.measured_width && bounds.width > 0.0F) {
      *spec_.measured_width = bounds.width;
    }
    return PaintInvalidation::None;
  }

  FrameResult OnFrame(ViewNode&, const FrameInfo&) override {
    if (!spec_.active_playing || spec_.scrubbing || !spec_.engine) {
      return {};
    }
    const double estimated = spec_.engine->EstimatedPosition().count();
    if (std::abs(estimated - cached_position_seconds_) >= 0.015) {
      cached_position_seconds_ = estimated;
      InvalidatePaint();
    }
    return {.needs_frame = true};
  }

  void PaintAboveContent(const ViewNode& node, PaintContext& paint) const override {
    const Rect bounds = node.Bounds();
    if (spec_.measured_width && bounds.width > 0.0F) {
      *spec_.measured_width = bounds.width;
    }
    const float track_height = spec_.scrubbing ? 6.0F : 2.5F;
    const float y = bounds.height - track_height - (spec_.scrubbing ? 10.0F : 6.0F);
    const CornerRadii radius(track_height * 0.5F);

    const double pos = (spec_.active_playing && !spec_.scrubbing) ? cached_position_seconds_
                                                                  : spec_.fallback_position_seconds;
    const float played_fraction =
        spec_.duration_seconds > 0.0 ? static_cast<float>(std::clamp(pos / spec_.duration_seconds, 0.0, 1.0)) : 0.0F;

    paint.DrawRect(Rect{0.0F, y, bounds.width, track_height}, Color::Rgb(255, 255, 255, 0.24F), radius);
    if (spec_.buffered_fraction > 0.0F) {
      paint.DrawRect(Rect{0.0F, y, bounds.width * spec_.buffered_fraction, track_height},
                     Color::Rgb(255, 255, 255, 0.45F), radius);
    }
    const float played_w = bounds.width * played_fraction;
    if (played_w > 0.0F) {
      paint.DrawRect(Rect{0.0F, y, played_w, track_height},
                     Color::Rgb(255, 255, 255, spec_.scrubbing ? 1.0F : 0.88F), radius);
    }
    if (spec_.scrubbing) {
      const float cx = std::clamp(played_w, 6.0F, std::max(6.0F, bounds.width - 6.0F));
      const float cy = y + track_height * 0.5F;
      paint.DrawCircle(Point{cx, cy}, 6.0F, Color::White());
    }
  }

private:
  SeekBarPaintModifier spec_;
  double cached_position_seconds_ = 0.0;
};

} // namespace

[[huxerui::composable]]
View BuildVideoGestureLayer(std::shared_ptr<FeedEngine> engine, std::size_t index, std::string item_id,
                            GestureOptions options, std::function<void(const DoubleTapLikeEvent&)> on_double_tap_like) {
  auto tasks = UseTaskScope();
  auto arbiter_state = UseState(std::make_shared<TapArbiterState>());
  auto width_cell = UseState(std::make_shared<float>(0.0F));
  std::shared_ptr<TapArbiterState> arbiter = arbiter_state;
  std::shared_ptr<float> stage_width = width_cell;
  auto like_callback = std::make_shared<std::function<void(const DoubleTapLikeEvent&)>>(std::move(on_double_tap_like));

  Lifecycle([arbiter] { return [arbiter] { arbiter->CancelAll(); }; }, arbiter);

  auto backdrop = Canvas([stage_width](PaintContext&, Size size) {
                    if (size.width > 0.0F) {
                      *stage_width = size.width;
                    }
                  })
                      .With(
                          Grow(1.0F),
                          FeedTapArbiterModifier{
                              .engine = engine,
                              .arbiter = arbiter,
                              .tasks = tasks,
                              .index = index,
                              .item_id = std::move(item_id),
                              .options = options,
                              .on_double_tap_like = std::move(like_callback),
                          });

  if (options.long_press_speed_region != SpeedBoostRegion::Disabled) {
    backdrop = std::move(backdrop)
                   .With(LongPressGesture{.minimum_duration = options.long_press_duration})
                   .On<LongPressEvents::Started>([engine, arbiter, stage_width, region = options.long_press_speed_region,
                                                  rate = options.long_press_playback_rate](const LongPressEvent& ev) {
                     arbiter->CancelAll();
                     if (region == SpeedBoostRegion::SideEdgesOnly) {
                       const float w = *stage_width;
                       if (w > 0.0F && ev.position.x >= w * 0.22F && ev.position.x <= w * 0.78F) {
                         return;
                       }
                     }
                     engine->SetSpeedBoosting(true, rate);
                   })
                   .On<LongPressEvents::Ended>([engine](const LongPressEvent&) {
                     engine->SetSpeedBoosting(false, 1.0);
                   })
                   .On<LongPressEvents::Canceled>([engine](const LongPressEvent&) {
                     engine->SetSpeedBoosting(false, 1.0);
                   });
  }

  return backdrop;
}

} // namespace huxerui::videofeed::detail

namespace huxerui::videofeed {

[[huxerui::composable]]
View VideoFeedSeekBar(VideoFeedController controller, SeekScrubPolicy policy) {
  auto engine = detail::FeedControllerAccess::Engine(controller);
  const VideoFeedSnapshot snap = controller.Snapshot();
  const VideoFeedProgress prog = controller.Progress();
  auto width_cell = UseState(std::make_shared<float>(0.0F));
  auto drag_target = UseState(std::make_shared<double>(0.0));
  std::shared_ptr<float> bar_width = width_cell;
  std::shared_ptr<double> target_sec_cell = drag_target;

  const double duration_sec = prog.duration.has_value() ? std::max(0.0, prog.duration->count()) : 0.0;
  const double effective_sec = (snap.is_scrubbing && prog.scrub_preview_position.has_value())
                                   ? prog.scrub_preview_position->count()
                                   : prog.position.count();
  const float buffered_fraction = static_cast<float>(std::clamp(prog.buffered_ratio, 0.0, 1.0));
  const bool scrubbing = snap.is_scrubbing;

  auto resolve_time_at_x = [bar_width, duration_sec](float x) -> media::MediaTime {
    const float width = *bar_width;
    if (width <= 1.0F || duration_sec <= 0.0) {
      return media::MediaTime{0.0};
    }
    const float fraction = std::clamp(x / width, 0.0F, 1.0F);
    return media::MediaTime{duration_sec * static_cast<double>(fraction)};
  };

  View track =
      Canvas([](PaintContext&, Size) {})
          .Key("videofeed.seekbar.track")
          .With(
              Frame{.height = 32.0F},
              DragGesture{.axis = Axis::Horizontal, .minimum_distance = 4.0F},
              detail::SeekBarPaintModifier{
                  .engine = engine,
                  .measured_width = bar_width,
                  .active_playing = (snap.phase == FeedPlaybackPhase::Playing),
                  .scrubbing = scrubbing,
                  .duration_seconds = duration_sec,
                  .fallback_position_seconds = effective_sec,
                  .buffered_fraction = buffered_fraction,
              })
          .On<DragEvents::Started>([engine, resolve_time_at_x, target_sec_cell, policy](const DragEvent& ev) {
            if (!engine) {
              return;
            }
            const auto target = resolve_time_at_x(ev.position.x);
            *target_sec_cell = target.count();
            engine->BeginScrubbing();
            engine->UpdateScrubPreview(target, policy);
          })
          .On<DragEvents::Changed>([engine, resolve_time_at_x, target_sec_cell, policy](const DragEvent& ev) {
            if (!engine) {
              return;
            }
            const auto target = resolve_time_at_x(ev.position.x);
            *target_sec_cell = target.count();
            engine->UpdateScrubPreview(target, policy);
          })
          .On<DragEvents::Ended>([engine, target_sec_cell](const DragEvent&) {
            if (!engine) {
              return;
            }
            engine->CommitScrubbing(media::MediaTime{*target_sec_cell});
          })
          .On<DragEvents::Canceled>([engine](const DragEvent&) {
            if (engine) {
              engine->CancelScrubbing();
            }
          });

  std::vector<View> column_children;
  if (scrubbing) {
    const std::string time_text =
        detail::FormatMediaClock(effective_sec) + " / " + detail::FormatMediaClock(duration_sec);
    column_children.push_back(
        Row {
          Spacer(),
          Text(time_text)
              .Style(TextStyle{.font = Font::System(15.0F).WithWeight(FontWeight::SemiBold), .foreground = Color::White()})
              .With(
                  Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
                  Background(Color::Rgb(0, 0, 0, 0.65F)),
                  CornerRadius(12.0F)
              ),
          Spacer(),
        }.Key("videofeed.seekbar.preview").With(Padding(EdgeInsets{.bottom = 8.0F})));
  }
  column_children.push_back(std::move(track));
  return Column(std::move(column_children))
      .With(
          CrossAlign(CrossAxisAlignment::Stretch),
          SafeAreaPadding{.top = false, .right = true, .bottom = true, .left = true}
      );
}

} // namespace huxerui::videofeed
