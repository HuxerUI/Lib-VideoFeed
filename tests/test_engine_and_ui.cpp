#include "test_harness.h"

#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>
#include <huxerui/videofeed.h>

#include "core/engine/player_driver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace huxerui;
using namespace huxerui::testing;
using namespace huxerui::videofeed;
using namespace huxerui::videofeed::detail;

namespace {

class DummyVideoTexture final : public ExternalTexture {
public:
  explicit DummyVideoTexture(Size size) : ExternalTexture(size) {}

  Task<std::optional<Bitmap>> SnapshotAsync() const override { co_return std::nullopt; }
};

class FakePlayerSlot final : public PlayerSlotHandle {
public:
  bool open = true;
  int prepare_count = 0;
  int play_count = 0;
  int pause_count = 0;
  int clear_count = 0;
  int close_count = 0;
  int seek_count = 0;
  media::MediaTime last_seek_position{};
  media::MediaSeekMode last_seek_mode = media::MediaSeekMode::Default;
  media::MediaPrepareOptions last_prepare_options{};
  media::MediaPlayerStatus status{};
  media::MediaPlaybackProgress progress{};
  std::shared_ptr<ExternalTexture> texture;

  std::uint64_t next_sub_id = 0;
  std::map<std::uint64_t, std::function<void(const media::MediaPlayerStatus&)>> status_subs;
  std::map<std::uint64_t, std::function<void(const media::MediaPlaybackProgress&)>> progress_subs;
  std::map<std::uint64_t, std::function<void()>> first_frame_subs;
  std::map<std::uint64_t, std::function<void()>> ended_subs;
  std::map<std::uint64_t, std::function<void(const media::MediaError&)>> error_subs;

  bool IsOpen() const noexcept override { return open; }

  void Close() noexcept override {
    if (open) {
      open = false;
      ++close_count;
      status.phase = media::MediaPlaybackPhase::Empty;
      status.first_frame_rendered = false;
      texture.reset();
    }
  }

  media::MediaPlayerStatus Status() const override { return status; }

  media::MediaPlaybackProgress Progress() const override { return progress; }

  media::MediaTime EstimatedPosition() const override { return progress.position; }

  std::shared_ptr<ExternalTexture> VideoTexture() const override { return texture; }

  std::optional<media::MediaPlayer> NativePlayer() const noexcept override { return std::nullopt; }

  bool Prepare(const media::MediaSource&, media::MediaPrepareOptions options) override {
    if (!open) {
      return false;
    }
    ++prepare_count;
    last_prepare_options = options;
    status.phase = media::MediaPlaybackPhase::Preparing;
    status.first_frame_rendered = false;
    status.play_when_ready = false;
    status.is_buffering = false;
    status.error.reset();
    status.seekability = media::MediaSeekability::Seekable;
    status.duration = media::MediaTime{60.0};
    status.video_size = Size{1080.0F, 1920.0F};
    texture.reset();
    progress.position = options.start_position;
    progress.duration = media::MediaTime{60.0};
    NotifyStatus();
    return true;
  }

  bool Clear() override {
    if (!open) {
      return false;
    }
    ++clear_count;
    status.phase = media::MediaPlaybackPhase::Empty;
    status.first_frame_rendered = false;
    status.play_when_ready = false;
    texture.reset();
    NotifyStatus();
    return true;
  }

  bool Play() override {
    if (!open) {
      return false;
    }
    ++play_count;
    status.play_when_ready = true;
    if (status.phase != media::MediaPlaybackPhase::Preparing && status.phase != media::MediaPlaybackPhase::Empty) {
      status.phase = media::MediaPlaybackPhase::Playing;
    }
    NotifyStatus();
    return true;
  }

  bool Pause() override {
    if (!open) {
      return false;
    }
    ++pause_count;
    status.play_when_ready = false;
    if (status.phase == media::MediaPlaybackPhase::Playing) {
      status.phase = media::MediaPlaybackPhase::Paused;
    }
    NotifyStatus();
    return true;
  }

  bool SeekTo(media::MediaTime position, media::MediaSeekMode mode) override {
    if (!open) {
      return false;
    }
    ++seek_count;
    last_seek_position = position;
    last_seek_mode = mode;
    progress.position = position;
    NotifyProgress();
    return true;
  }

  bool SetPlaybackRate(double rate) override {
    status.playback_rate = rate;
    NotifyStatus();
    return open;
  }

  bool SetVolume(double volume) override {
    status.volume = volume;
    return open;
  }

  bool SetMuted(bool muted) override {
    status.muted = muted;
    return open;
  }

  bool SetLooping(bool looping) override {
    status.looping = looping;
    return open;
  }

  bool SetAudioPolicy(media::MediaAudioPolicy policy) override {
    status.audio_policy = policy;
    return open;
  }

  std::function<void()> SubscribeStatus(std::function<void(const media::MediaPlayerStatus&)> handler) override {
    const auto id = ++next_sub_id;
    status_subs.emplace(id, std::move(handler));
    return [this, id] { status_subs.erase(id); };
  }

  std::function<void()> SubscribeProgress(std::function<void(const media::MediaPlaybackProgress&)> handler) override {
    const auto id = ++next_sub_id;
    progress_subs.emplace(id, std::move(handler));
    return [this, id] { progress_subs.erase(id); };
  }

  std::function<void()> SubscribeFirstFrame(std::function<void()> handler) override {
    const auto id = ++next_sub_id;
    first_frame_subs.emplace(id, std::move(handler));
    return [this, id] { first_frame_subs.erase(id); };
  }

  std::function<void()> SubscribeEnded(std::function<void()> handler) override {
    const auto id = ++next_sub_id;
    ended_subs.emplace(id, std::move(handler));
    return [this, id] { ended_subs.erase(id); };
  }

  std::function<void()> SubscribeError(std::function<void(const media::MediaError&)> handler) override {
    const auto id = ++next_sub_id;
    error_subs.emplace(id, std::move(handler));
    return [this, id] { error_subs.erase(id); };
  }

  // Test helpers simulating native backend callbacks.
  void EmitFirstFrame() {
    texture = std::make_shared<DummyVideoTexture>(Size{1080.0F, 1920.0F});
    status.first_frame_rendered = true;
    status.phase = status.play_when_ready ? media::MediaPlaybackPhase::Playing : media::MediaPlaybackPhase::Ready;
    NotifyStatus();
    auto copy = first_frame_subs;
    for (const auto& [_, fn] : copy) {
      fn();
    }
  }

  void EmitPosition(double seconds) {
    progress.position = media::MediaTime{seconds};
    progress.buffered_ranges = std::vector<media::MediaTimeRange>{{media::MediaTime{0.0}, media::MediaTime{seconds + 5.0}}};
    NotifyProgress();
  }

  void EmitEnded() {
    status.phase = media::MediaPlaybackPhase::Ended;
    NotifyStatus();
    auto copy = ended_subs;
    for (const auto& [_, fn] : copy) {
      fn();
    }
  }

  void EmitFatalError(media::MediaErrorCode code, std::string message) {
    media::MediaError err{.code = code, .message = std::move(message), .fatal = true};
    status.phase = media::MediaPlaybackPhase::Failed;
    status.error = err;
    auto copy = error_subs;
    for (const auto& [_, fn] : copy) {
      fn(err);
    }
  }

private:
  void NotifyStatus() {
    auto copy = status_subs;
    for (const auto& [_, fn] : copy) {
      fn(status);
    }
  }

  void NotifyProgress() {
    auto copy = progress_subs;
    for (const auto& [_, fn] : copy) {
      fn(progress);
    }
  }
};

class FakePrefetchHandle final : public PrefetchHandle {
public:
  bool active = true;
  bool canceled = false;

  void Cancel() noexcept override {
    active = false;
    canceled = true;
  }

  bool IsActive() const noexcept override { return active; }
};

class FakeDriverFactory final : public MediaDriverFactory {
public:
  std::vector<std::shared_ptr<FakePlayerSlot>> created_players;
  std::vector<std::shared_ptr<FakePrefetchHandle>> created_prefetches;

  std::shared_ptr<PlayerSlotHandle> CreatePlayer(media::MediaPlayerOptions) override {
    auto player = std::make_shared<FakePlayerSlot>();
    created_players.push_back(player);
    return player;
  }

  std::shared_ptr<PrefetchHandle> StartPrefetch(
      const std::optional<media::MediaCache>&, const media::MediaSource&, media::MediaPrefetchOptions,
      std::function<void(std::optional<media::MediaError>)> on_complete) override {
    auto handle = std::make_shared<FakePrefetchHandle>();
    created_prefetches.push_back(handle);
    handle->active = false;
    if (on_complete) {
      on_complete(std::nullopt);
    }
    return handle;
  }
};

struct DriverGuard {
  explicit DriverGuard(std::shared_ptr<FakeDriverFactory> factory) { SetDriverFactoryOverride(std::move(factory)); }
  ~DriverGuard() { SetDriverFactoryOverride(nullptr); }
};

FeedItem MakeVideoItem(std::string id, double duration_sec = 60.0) {
  VideoFeedMedia media = VideoFeedMedia::Single(
      media::MediaHttpSource{.url = "https://cdn.example.com/" + id + ".mp4", .cache_key = id},
      CoverHttpSource{.placeholder_color = Color::Rgb(20, 20, 30)});
  media.duration_hint = media::MediaTime{duration_sec};
  return FeedItem{.id = std::move(id), .content = std::move(media)};
}

} // namespace

VF_TEST("VideoFeed mounts, renders first frame, triggers neighbor prewarm, and disambiguates single vs double tap") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  static VideoFeedController shared_ctrl;
  static int ttff_count = 0;
  static std::vector<DoubleTapLikeEvent> likes;
  static std::vector<SpeedBoostEvent> boosts;
  ttff_count = 0;
  likes.clear();
  boosts.clear();

  shared_ctrl = VideoFeedController::Create({.player_pool_size = 3, .max_prefetch_ahead = 2});
  shared_ctrl.SetItems({MakeVideoItem("v0"), MakeVideoItem("v1"), MakeVideoItem("v2"), MakeVideoItem("v3")}, 0);

  const Application app{
      []() -> View {
        return VideoFeed(shared_ctrl)
            .On<VideoFeedEvents::FirstFrameRendered>([](const TtffReport&) { ++ttff_count; })
            .On<VideoFeedEvents::DoubleTapLiked>([](const DoubleTapLikeEvent& ev) { likes.push_back(ev); })
            .On<VideoFeedEvents::SpeedBoostChanged>([](const SpeedBoostEvent& ev) { boosts.push_back(ev); });
      },
      {.application_hooks = {huxerui::videofeed::Install}},
  };

  UiTest ui(app, {.viewport = {390.0F, 844.0F}});
  ui.Pump();

  // Primary player for v0 created and prepared; neighbor v1 still locked before first frame.
  REQUIRE(fake_factory->created_players.size() == 1);
  REQUIRE(shared_ctrl.Snapshot().phase == FeedPlaybackPhase::Preparing);
  REQUIRE(!shared_ctrl.Snapshot().first_frame_rendered);
  REQUIRE(ui.Find(UiSelector::Key("videofeed.cover.v0")).Exists());

  // Emit first frame on v0 -> TTFF fires, v0 plays, neighbor v1 prewarms automatically, and cover unmounts after fade!
  fake_factory->created_players[0]->EmitFirstFrame();
  ui.Pump();
  REQUIRE(ttff_count == 1);
  REQUIRE(shared_ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);
  REQUIRE(shared_ctrl.Snapshot().first_frame_rendered);
  REQUIRE(fake_factory->created_players.size() >= 2);
  // Wait for the 140ms post-fade cover unmount task to complete on virtual time.
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Key("videofeed.cover.v0")).Exists(); },
               {.timeout = std::chrono::milliseconds(500), .step = std::chrono::milliseconds(20)});
  REQUIRE(!ui.Find(UiSelector::Key("videofeed.cover.v0")).Exists());

  // Double-tap + rapid 3rd tap must emit combo likes WITHOUT pausing playback.
  ui.TapAt({195.0F, 400.0F});
  ui.Pump(std::chrono::milliseconds(60));
  ui.TapAt({197.0F, 402.0F});
  ui.Pump(std::chrono::milliseconds(60));
  ui.TapAt({198.0F, 404.0F});
  ui.Pump(std::chrono::milliseconds(400));
  ui.Pump();

  REQUIRE(likes.size() == 2);
  REQUIRE(likes[0].combo_count == 1);
  REQUIRE(likes[1].combo_count == 2);
  REQUIRE(shared_ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);
  REQUIRE(!shared_ctrl.Snapshot().paused_by_user);

  // Single tap followed by >220ms wait toggles pause cleanly.
  ui.TapAt({195.0F, 400.0F});
  ui.PumpUntil([&] { return shared_ctrl.Snapshot().paused_by_user; },
               {.timeout = std::chrono::milliseconds(500), .step = std::chrono::milliseconds(20)});
  REQUIRE(shared_ctrl.Snapshot().paused_by_user);
  REQUIRE(shared_ctrl.Snapshot().phase == FeedPlaybackPhase::Paused);

  // Resume via single tap, then verify long-press 2.0x speed boost & release restore.
  ui.TapAt({195.0F, 400.0F});
  ui.PumpUntil([&] { return shared_ctrl.Snapshot().phase == FeedPlaybackPhase::Playing; },
               {.timeout = std::chrono::milliseconds(500), .step = std::chrono::milliseconds(20)});
  REQUIRE(shared_ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);

  PointerEvent down{
      .type = PointerEventType::Down,
      .pointer_id = 42,
      .position = {195.0F, 420.0F},
      .device_kind = PointerDeviceKind::Touch,
      .changed_button = PointerButton::Primary,
      .pressed_buttons = PointerButton::Primary,
  };
  ui.SendPointer(down);
  ui.Pump(std::chrono::milliseconds(400));
  REQUIRE(shared_ctrl.Snapshot().is_speed_boosting);
  REQUIRE(std::abs(shared_ctrl.Snapshot().effective_playback_rate - 2.0) < 1e-6);

  PointerEvent up = down;
  up.type = PointerEventType::Up;
  up.pressed_buttons = PointerButton::None;
  ui.SendPointer(up);
  ui.Pump();
  REQUIRE(!shared_ctrl.Snapshot().is_speed_boosting);
  REQUIRE(std::abs(shared_ctrl.Snapshot().effective_playback_rate - 1.0) < 1e-6);
  REQUIRE(boosts.size() == 2);
  REQUIRE(boosts[0].active);
  REQUIRE(!boosts[1].active);

  shared_ctrl.Close();
}

VF_TEST("Short-drama jump to ep 18 resume, 15s trial preview limit, and in-place unlock") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  static VideoFeedController drama_ctrl;
  static bool unlocked_ep12 = false;
  static int trial_events = 0;
  unlocked_ep12 = false;
  trial_events = 0;

  drama_ctrl = VideoFeedController::Create({
      .player_pool_size = 3,
      .default_looping = false,
      .auto_advance_on_ended = true,
      .play_interceptor = [](const PlayInterceptRequest& req) -> PlayInterceptDecision {
        if (req.item && req.item->id == "ep_12" && !unlocked_ep12) {
          if (req.is_primary) {
            return InterceptAllowTrial{.max_position = media::MediaTime{15.0}, .reason_code = "vip_trial"};
          }
          return InterceptBlock{.reason_code = "vip_locked"};
        }
        return InterceptAllow{};
      },
  });

  std::vector<FeedItem> episodes;
  for (int i = 1; i <= 20; ++i) {
    episodes.push_back(MakeVideoItem("ep_" + std::to_string(i), 60.0));
  }
  drama_ctrl.SetItems(std::move(episodes), 0);

  const Application app{
      []() -> View {
        return VideoFeed(
                   drama_ctrl,
                   {
                       .slots = {
                           .intercept_overlay = [](const InterceptOverlayContext& ctx) {
                             return Text("PAYWALL:" + ctx.reason_code).Key("paywall_label");
                           },
                       },
                   })
            .On<VideoFeedEvents::TrialLimitReached>([](std::size_t, const std::string&) { ++trial_events; });
      },
      {.application_hooks = {huxerui::videofeed::Install}},
  };

  UiTest ui(app, {.viewport = {390.0F, 844.0F}});
  ui.Pump();

  // Jump directly to ep_18 at 42.5s without animating through ep_2..ep_17.
  REQUIRE(drama_ctrl.JumpToItem("ep_18", {.start_position = media::MediaTime{42.5}, .animate = false}));
  ui.Pump();
  REQUIRE(drama_ctrl.Snapshot().current_index == 17);
  REQUIRE(drama_ctrl.Snapshot().current_item_id == "ep_18");
  REQUIRE(std::abs(fake_factory->created_players[0]->last_prepare_options.start_position.count() - 42.5) < 1e-6);

  // Jump to ep_12 -> starts 15s trial preview.
  REQUIRE(drama_ctrl.JumpToItem("ep_12", {.animate = false}));
  ui.Pump();
  auto active_player = fake_factory->created_players[0];
  active_player->EmitFirstFrame();
  ui.Pump();
  REQUIRE(drama_ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);

  // Advance past 15.0s -> auto-pauses and enters BlockedByGuard showing paywall overlay.
  active_player->EmitPosition(15.2);
  ui.Pump();
  REQUIRE(trial_events == 1);
  REQUIRE(drama_ctrl.Snapshot().phase == FeedPlaybackPhase::BlockedByGuard);
  REQUIRE(ui.Find(UiSelector::Key("paywall_label")).Exists());
  const auto ticket = drama_ctrl.Snapshot().active_intercept_ticket;
  REQUIRE(ticket.has_value());

  // Unlock in-place via ResolveInterception -> resumes cleanly!
  unlocked_ep12 = true;
  REQUIRE(drama_ctrl.ResolveInterception(*ticket, InterceptAllow{}));
  ui.Pump();
  REQUIRE(drama_ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);
  REQUIRE(!ui.Find(UiSelector::Key("paywall_label")).Exists());

  drama_ctrl.Close();
}

VF_TEST("Cross-route CheckoutActivePlayback and AdoptPlayback continue at 0ms without Prepare") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  static VideoFeedController home_ctrl;
  static VideoFeedController drama_ctrl;
  static std::vector<TtffReport> drama_ttffs;
  static std::vector<PlaybackSummaryReport> home_summaries;
  drama_ttffs.clear();
  home_summaries.clear();

  home_ctrl = VideoFeedController::Create({.player_pool_size = 2});
  home_ctrl.SetItems({MakeVideoItem("ep_5"), MakeVideoItem("ep_6")}, 0);

  drama_ctrl = VideoFeedController::Create({.player_pool_size = 3});
  drama_ctrl.SetItems({MakeVideoItem("ep_1"), MakeVideoItem("ep_2"), MakeVideoItem("ep_3"), MakeVideoItem("ep_4"),
                       MakeVideoItem("ep_5"), MakeVideoItem("ep_6")},
                      0);

  auto sub_summary = home_ctrl.SubscribeSummary([](const PlaybackSummaryReport& r) { home_summaries.push_back(r); });
  auto sub_ttff = drama_ctrl.SubscribeFirstFrame([](const TtffReport& r) { drama_ttffs.push_back(r); });

  const Application app{
      []() -> View { return VideoFeed(home_ctrl); },
      {.application_hooks = {huxerui::videofeed::Install}},
  };

  UiTest ui(app, {.viewport = {390.0F, 844.0F}});
  ui.Pump();

  REQUIRE(fake_factory->created_players.size() == 1);
  auto live_player = fake_factory->created_players[0];
  const int prepares_before = live_player->prepare_count;
  live_player->EmitFirstFrame();
  ui.Pump();

  // Checkout from home feed: must NOT pause or close live_player!
  const int pauses_before = live_player->pause_count;
  PlaybackLease lease = home_ctrl.CheckoutActivePlayback();
  REQUIRE(lease.HasPlayer());
  REQUIRE(lease.ItemId() == "ep_5");
  REQUIRE(live_player->IsOpen());
  REQUIRE(live_player->pause_count == pauses_before);
  REQUIRE(home_summaries.size() == 1);
  REQUIRE(home_summaries[0].exit_reason == SessionExitReason::TransferredViaHandoff);

  // Adopt into drama_ctrl at index 4 ("ep_5"): 0ms CrossRouteHandoff TTFF and zero new Prepare()!
  REQUIRE(drama_ctrl.AdoptPlayback(std::move(lease), 4));
  REQUIRE(drama_ctrl.Snapshot().current_index == 4);
  REQUIRE(drama_ctrl.Snapshot().first_frame_rendered);
  REQUIRE(live_player->prepare_count == prepares_before);
  REQUIRE(drama_ttffs.size() == 1);
  REQUIRE(drama_ttffs[0].hit_kind == PrewarmHitKind::CrossRouteHandoff);
  REQUIRE(drama_ttffs[0].user_perceived_ttff.count() == 0);

  sub_summary.Cancel();
  sub_ttff.Cancel();
  home_ctrl.Close();
  drama_ctrl.Close();
}

VF_TEST("Heterogeneous cards, AppendItems, PlaybackHold, and Decoder Exhaustion self-healing") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  static VideoFeedController ctrl;
  static int load_more_calls = 0;
  load_more_calls = 0;

  ctrl = VideoFeedController::Create({.player_pool_size = 3, .load_more_threshold = 1});
  ctrl.SetItems(
      {
          MakeVideoItem("v0"),
          FeedItem{.id = "ad_1", .content = CustomFeedCard{.card_kind = "promo_banner"}},
          MakeVideoItem("v2"),
      },
      0);

  const Application app{
      []() -> View {
        return VideoFeed(
                   ctrl,
                   {
                       .slots = {
                           .custom_card_builder = [](const CustomCardContext& ctx) {
                             return Text("CARD:" + ctx.card.card_kind).Key("custom_card_view");
                           },
                       },
                   })
            .On<VideoFeedEvents::LoadMoreRequested>([](const LoadMoreRequestedEvent&) { ++load_more_calls; });
      },
      {.application_hooks = {huxerui::videofeed::Install}},
  };

  UiTest ui(app, {.viewport = {390.0F, 844.0F}});
  ui.Pump();

  fake_factory->created_players[0]->EmitFirstFrame();
  ui.Pump();
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);

  // AcquirePlaybackHold pauses playback and releasing resumes automatically.
  {
    auto hold = ctrl.AcquirePlaybackHold();
    ui.Pump();
    REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Paused);
  }
  ui.Pump();
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);

  // Jump onto heterogeneous ad card: renders custom card, triggers LoadMoreRequested, preserves item list on append.
  REQUIRE(ctrl.JumpTo(1, {.animate = false}));
  ui.Pump();
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::NonVideoCard);
  REQUIRE(ui.Find(UiSelector::Key("custom_card_view")).Exists());
  REQUIRE(load_more_calls == 1);

  std::vector<FeedItem> more{MakeVideoItem("v3"), MakeVideoItem("v4")};
  ctrl.AppendItems(more);
  ui.Pump();
  REQUIRE(ctrl.Snapshot().item_count == 5);
  REQUIRE(ctrl.Snapshot().current_index == 1);

  // Jump to v2 and simulate hardware decoder exhaustion -> non-primary slots closed and primary retried.
  REQUIRE(ctrl.JumpTo(2, {.animate = false}));
  ui.Pump();
  auto* primary_v2 = fake_factory->created_players[1].get();
  const int prepares_before = primary_v2->prepare_count;
  primary_v2->EmitFatalError(media::MediaErrorCode::Decode, "OMX decoder exhausted");
  ui.Pump();
  REQUIRE(primary_v2->prepare_count == prepares_before + 1);
  REQUIRE(!fake_factory->created_players[0]->IsOpen());

  ctrl.Close();
}

VF_TEST("Vertical drag paging, BeforePageChange veto, and horizontal SeekBar Fast-then-Exact scrubbing") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  static VideoFeedController ctrl;
  static bool veto_page_change = false;
  static std::vector<PageChangedEvent> page_changes;
  static std::vector<std::size_t> page_settles;
  veto_page_change = false;
  page_changes.clear();
  page_settles.clear();

  ctrl = VideoFeedController::Create({.player_pool_size = 3});
  ctrl.SetItems({MakeVideoItem("p0"), MakeVideoItem("p1"), MakeVideoItem("p2")}, 0);

  const Application app{
      []() -> View {
        return VideoFeed(
                   ctrl,
                   {
                       .gestures = {
                           .seek_scrub_policy = SeekScrubPolicy::LiveFastSeekThenExact,
                       },
                   })
            .On<VideoFeedEvents::BeforePageChange>([](std::size_t, std::size_t) { return !veto_page_change; })
            .On<VideoFeedEvents::PageChanged>([](const PageChangedEvent& ev) { page_changes.push_back(ev); })
            .On<VideoFeedEvents::PageSettled>([](std::size_t idx) { page_settles.push_back(idx); });
      },
      {.application_hooks = {huxerui::videofeed::Install}},
  };

  UiTest ui(app, {.viewport = {390.0F, 844.0F}});
  ui.Pump();
  REQUIRE(fake_factory->created_players.size() == 1);
  auto p0_player = fake_factory->created_players[0];
  p0_player->EmitFirstFrame();
  ui.Pump();

  // Horizontal scrub on bottom SeekBar (32px touch target at bottom of 844px viewport -> y=832).
  // Must issue Fast seek during drag and Exact seek on release even while the cover unmounts mid-drag!
  ui.Drag({60.0F, 832.0F}, {260.0F, 832.0F},
          {.duration = std::chrono::milliseconds(250), .segments = 6});
  ui.Pump();
  REQUIRE(ctrl.Snapshot().current_index == 0);
  REQUIRE(!ctrl.Snapshot().is_scrubbing);
  REQUIRE(p0_player->seek_count >= 1);
  REQUIRE(p0_player->last_seek_mode == media::MediaSeekMode::Exact);
  REQUIRE(p0_player->last_seek_position.count() > 20.0);

  // Top overscroll drag (pulling down on page 0) must never throw invalid scroll consumption!
  ui.Drag({195.0F, 240.0F}, {195.0F, 680.0F},
          {.duration = std::chrono::milliseconds(180), .segments = 8});
  for (int i = 0; i < 15; ++i) {
    ui.Pump(std::chrono::milliseconds(20));
  }
  REQUIRE(ctrl.Snapshot().current_index == 0);

  // Vetoed vertical swipe up must stay on index 0 and emit no PageChanged event.
  veto_page_change = true;
  ui.Drag({195.0F, 700.0F}, {195.0F, 200.0F},
          {.duration = std::chrono::milliseconds(180), .segments = 6});
  for (int i = 0; i < 20; ++i) {
    ui.Pump(std::chrono::milliseconds(20));
  }
  REQUIRE(ctrl.Snapshot().current_index == 0);
  REQUIRE(page_changes.empty());

  // Allowed vertical swipe up advances cleanly to p1 and settles.
  veto_page_change = false;
  ui.Drag({195.0F, 700.0F}, {195.0F, 200.0F},
          {.duration = std::chrono::milliseconds(180), .segments = 6});
  ui.PumpUntil([&] { return ctrl.Snapshot().current_index == 1 && !page_settles.empty() && page_settles.back() == 1; },
               {.timeout = std::chrono::seconds(1), .step = std::chrono::milliseconds(20)});
  REQUIRE(ctrl.Snapshot().current_index == 1);
  REQUIRE(ctrl.Snapshot().current_item_id == "p1");
  REQUIRE(page_changes.size() == 1);
  REQUIRE(page_changes[0].previous_index == 0);
  REQUIRE(page_changes[0].current_index == 1);
  REQUIRE(!page_settles.empty());
  REQUIRE(page_settles.back() == 1);

  // Swipe up to last page (p2), pull past bottom (bottom overscroll), then swipe back down to p1 cleanly.
  ui.Drag({195.0F, 700.0F}, {195.0F, 200.0F},
          {.duration = std::chrono::milliseconds(180), .segments = 6});
  ui.PumpUntil([&] { return ctrl.Snapshot().current_index == 2 && page_settles.back() == 2; },
               {.timeout = std::chrono::seconds(1), .step = std::chrono::milliseconds(20)});
  REQUIRE(ctrl.Snapshot().current_index == 2);

  ui.Drag({195.0F, 680.0F}, {195.0F, 220.0F},
          {.duration = std::chrono::milliseconds(180), .segments = 8});
  for (int i = 0; i < 15; ++i) {
    ui.Pump(std::chrono::milliseconds(20));
  }
  REQUIRE(ctrl.Snapshot().current_index == 2);

  ui.Drag({195.0F, 220.0F}, {195.0F, 720.0F},
          {.duration = std::chrono::milliseconds(180), .segments = 6});
  ui.PumpUntil([&] { return ctrl.Snapshot().current_index == 1 && page_settles.back() == 1; },
               {.timeout = std::chrono::seconds(1), .step = std::chrono::milliseconds(20)});
  REQUIRE(ctrl.Snapshot().current_index == 1);

  ctrl.Close();
}

VF_TEST("Window lifecycle PauseReasonMask preserves UserManual pause and recovers network/403 errors") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  static VideoFeedController ctrl;
  static int resolver_calls = 0;
  resolver_calls = 0;

  ctrl = VideoFeedController::Create({
      .player_pool_size = 2,
      .source_resolver = [](const FeedItem& item, bool force_refresh)
          -> Task<std::optional<std::vector<VideoRendition>>> {
        if (!force_refresh) {
          co_return std::nullopt;
        }
        ++resolver_calls;
        co_return std::vector<VideoRendition>{
            VideoRendition::Http(
                media::MediaHttpSource{
                    .url = "https://cdn.example.com/refreshed/" + item.id + ".mp4?token=fresh",
                    .cache_key = item.id,
                },
                "1080p", 2'500'000),
        };
      },
  });
  ctrl.SetItems({MakeVideoItem("net_0"), MakeVideoItem("net_1")}, 0);

  const Application app{
      []() -> View { return VideoFeed(ctrl); },
      {.application_hooks = {huxerui::videofeed::Install}},
  };

  UiTest ui(app, {.viewport = {390.0F, 844.0F}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  auto player = fake_factory->created_players[0];
  player->EmitFirstFrame();
  ui.Pump();
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);

  // Window background pauses automatically; returning to foreground auto-resumes when not manually paused.
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Background);
  ui.Pump();
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Paused);
  REQUIRE(!ctrl.Snapshot().paused_by_user);

  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);

  // Manual user pause MUST remain paused after window background -> foreground cycle.
  ctrl.Pause();
  ui.Pump();
  REQUIRE(ctrl.Snapshot().paused_by_user);
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Background);
  ui.Pump();
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  REQUIRE(ctrl.Snapshot().paused_by_user);
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Paused);

  ctrl.Play();
  ui.Pump();
  REQUIRE(ctrl.Snapshot().phase == FeedPlaybackPhase::Playing);

  // Recoverable fatal network error schedules automatic backoff retry (1000ms first attempt).
  const int prepares_before_net = player->prepare_count;
  player->EmitFatalError(media::MediaErrorCode::Network, "connection reset");
  ui.Pump();
  ui.PumpUntil([&] { return player->prepare_count > prepares_before_net; },
               {.timeout = std::chrono::seconds(2), .step = std::chrono::milliseconds(50)});
  REQUIRE(player->prepare_count == prepares_before_net + 1);

  // PermissionDenied (403 expired CDN token) invokes MediaSourceResolver and re-prepares cleanly.
  const int prepares_before_403 = player->prepare_count;
  player->EmitFatalError(media::MediaErrorCode::PermissionDenied, "HTTP 403 expired signature");
  ui.Pump();
  ui.PumpUntil([&] { return resolver_calls == 1 && player->prepare_count > prepares_before_403; },
               {.timeout = std::chrono::seconds(1), .step = std::chrono::milliseconds(20)});
  REQUIRE(resolver_calls == 1);
  REQUIRE(player->prepare_count == prepares_before_403 + 1);

  ctrl.Close();
}

VF_TEST("Orientation and viewport resize preserve active page anchor, update overlay context, and rescale seek bar") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  static VideoFeedController ctrl;
  ctrl = VideoFeedController::Create({.player_pool_size = 3});
  ctrl.SetItems({MakeVideoItem("r0"), MakeVideoItem("r1"), MakeVideoItem("r2"), MakeVideoItem("r3"), MakeVideoItem("r4")},
                2);

  const Application app{
      []() -> View {
        return VideoFeed(
            ctrl,
            {
                .slots = {
                    .page_overlay = [](const VideoOverlayContext& ctx) {
                      return Text(std::string(ctx.IsLandscape() ? "LANDSCAPE:" : "PORTRAIT:") + ctx.item.id)
                          .Key("orient_overlay_" + ctx.item.id);
                    },
                    .viewport_overlay = [](const VideoFeedController& c) {
                      return Text(c.IsLandscape() ? "VP_LANDSCAPE" : "VP_PORTRAIT").Key("vp_orient_label");
                    },
                },
            });
      },
      {.application_hooks = {huxerui::videofeed::Install}},
  };

  UiTest ui(app, {.viewport = {390.0F, 844.0F}});
  ui.Pump();
  ui.Pump();

  // Initial mount at index 2 must anchor r2 at y=0 with exact portrait viewport bounds.
  REQUIRE(ctrl.Snapshot().current_index == 2);
  REQUIRE(ctrl.Snapshot().current_item_id == "r2");
  REQUIRE(std::abs(ctrl.ViewportSize().width - 390.0F) < 0.5F);
  REQUIRE(std::abs(ctrl.ViewportSize().height - 844.0F) < 0.5F);
  REQUIRE(!ctrl.IsLandscape());
  REQUIRE(ui.Find(UiSelector::Key("orient_overlay_r2")).One().text == std::optional<std::string>("PORTRAIT:r2"));
  REQUIRE(ui.Find(UiSelector::Key("vp_orient_label")).One().text == std::optional<std::string>("VP_PORTRAIT"));
  {
    const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.r2")).One().bounds;
    REQUIRE(std::abs(stage.x) < 1.0F);
    REQUIRE(std::abs(stage.y) < 1.0F);
    REQUIRE(std::abs(stage.width - 390.0F) < 1.0F);
    REQUIRE(std::abs(stage.height - 844.0F) < 1.0F);
  }

  REQUIRE(!fake_factory->created_players.empty());
  auto r2_player = fake_factory->created_players[0];
  r2_player->EmitFirstFrame();
  ui.Pump();
  const UiSnapshot portrait_snapshot = ui.CaptureSnapshot();

  // Rotate portrait -> landscape: r2 must remain pinned at y=0 immediately on the very first frame!
  ui.SetWindowMetrics({.viewport = {844.0F, 390.0F}});
  ui.Pump();
  {
    const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.r2")).One().bounds;
    REQUIRE(std::abs(stage.x) < 1.0F);
    REQUIRE(std::abs(stage.y) < 1.0F);
    REQUIRE(std::abs(stage.width - 844.0F) < 1.0F);
    REQUIRE(std::abs(stage.height - 390.0F) < 1.0F);
  }
  REQUIRE(ctrl.Snapshot().current_index == 2);
  REQUIRE(ctrl.Snapshot().current_item_id == "r2");

  // Posted viewport update commits on next frame: controller, page overlay, viewport overlay, and video fit all update.
  ui.Pump();
  REQUIRE(std::abs(ctrl.ViewportSize().width - 844.0F) < 0.5F);
  REQUIRE(std::abs(ctrl.ViewportSize().height - 390.0F) < 0.5F);
  REQUIRE(ctrl.IsLandscape());
  REQUIRE(ui.Find(UiSelector::Key("orient_overlay_r2")).One().text == std::optional<std::string>("LANDSCAPE:r2"));
  REQUIRE(ui.Find(UiSelector::Key("vp_orient_label")).One().text == std::optional<std::string>("VP_LANDSCAPE"));
  const UiSnapshot landscape_snapshot = ui.CaptureSnapshot();
  REQUIRE(portrait_snapshot.ToString() != landscape_snapshot.ToString());

  // SeekBar drag in landscape uses updated 844dp width (~75% -> ~45s, not clamped to 60s from stale 390dp width).
  ui.Drag({100.0F, 378.0F}, {633.0F, 378.0F}, {.duration = std::chrono::milliseconds(200), .segments = 6});
  ui.Pump();
  REQUIRE(r2_player->seek_count >= 1);
  REQUIRE(r2_player->last_seek_mode == media::MediaSeekMode::Exact);
  REQUIRE(r2_player->last_seek_position.count() > 40.0);
  REQUIRE(r2_player->last_seek_position.count() < 50.0);

  // Vertical swipe up in landscape advances cleanly from r2 to r3.
  ui.Drag({422.0F, 330.0F}, {422.0F, 60.0F}, {.duration = std::chrono::milliseconds(180), .segments = 6});
  ui.PumpUntil([&] { return ctrl.Snapshot().current_index == 3; },
               {.timeout = std::chrono::seconds(1), .step = std::chrono::milliseconds(20)});
  for (int i = 0; i < 15; ++i) {
    ui.Pump(std::chrono::milliseconds(20));
  }
  REQUIRE(ctrl.Snapshot().current_index == 3);
  REQUIRE(ctrl.Snapshot().current_item_id == "r3");
  {
    const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.r3")).One().bounds;
    REQUIRE(std::abs(stage.y) < 1.0F);
    REQUIRE(std::abs(stage.width - 844.0F) < 1.0F);
    REQUIRE(std::abs(stage.height - 390.0F) < 1.0F);
  }

  // Rotate back landscape -> portrait: r3 stays pinned at y=0 with 390x844 bounds.
  ui.SetWindowMetrics({.viewport = {390.0F, 844.0F}});
  ui.Pump();
  {
    const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.r3")).One().bounds;
    REQUIRE(std::abs(stage.y) < 1.0F);
    REQUIRE(std::abs(stage.width - 390.0F) < 1.0F);
    REQUIRE(std::abs(stage.height - 844.0F) < 1.0F);
  }
  ui.Pump();
  REQUIRE(ctrl.Snapshot().current_index == 3);
  REQUIRE(ctrl.Snapshot().current_item_id == "r3");
  REQUIRE(!ctrl.IsLandscape());
  REQUIRE(ui.Find(UiSelector::Key("orient_overlay_r3")).One().text == std::optional<std::string>("PORTRAIT:r3"));

  ctrl.Close();
}

VF_TEST("Back-and-forth orientation switches with SafeArea, UseViewportClass, IndexedPages, and multi-pass layout") {
  auto fake_factory = std::make_shared<FakeDriverFactory>();
  DriverGuard guard(fake_factory);

  struct DummyRoute {
    int id = 0;
    bool operator==(const DummyRoute&) const = default;
  };

  static VideoFeedController tab0_ctrl;
  static VideoFeedController tab1_ctrl;
  static State<std::size_t> active_tab_state;

  const Application app{
      []() -> View {
        return Scope([]() -> View {
          auto path = UseState(NavigationPath<DummyRoute>{});
          return MaterialDarkTheme {
            NavigationStack(
                []() -> View {
                  return Scope([]() -> View {
                    const bool wide = UseViewportClass() != ViewportClass::Compact;
                    auto active_tab = UseState<std::size_t>(0);
                    active_tab_state = active_tab;
                    auto items0 = UseState(std::vector<FeedItem>{
                        MakeVideoItem("p0"),
                        MakeVideoItem("p1"),
                        MakeVideoItem("p2"),
                        MakeVideoItem("p3"),
                    });
                    auto items1 = UseState(std::vector<FeedItem>{
                        MakeVideoItem("d0"),
                        MakeVideoItem("d1"),
                        MakeVideoItem("d2"),
                    });
                    auto feed0 = UseVideoFeed({.player_pool_size = 3});
                    auto feed1 = UseVideoFeed({.player_pool_size = 3});
                    tab0_ctrl = feed0;
                    tab1_ctrl = feed1;
                    const std::vector<FeedItem>& current_items0 = items0;
                    const std::vector<FeedItem>& current_items1 = items1;
                    const std::size_t tab = active_tab.Get();
                    return Stack {
                      IndexedPages(
                          {
                              VideoFeed(
                                  feed0,
                                  current_items0,
                                  {
                                      .is_active = (tab == 0),
                                      .slots = {
                                          .page_overlay = [](const VideoOverlayContext& ctx) {
                                            return Text(std::string(ctx.IsLandscape() ? "L:" : "P:") + ctx.item.id)
                                                .Key("bf_overlay_" + ctx.item.id);
                                          },
                                      },
                                  })
                                  .With(Grow(1.0F)),
                              VideoFeed(
                                  feed1,
                                  current_items1,
                                  {
                                      .is_active = (tab == 1),
                                      .slots = {
                                          .page_overlay = [](const VideoOverlayContext& ctx) {
                                            return Text(std::string(ctx.IsLandscape() ? "L:" : "P:") + ctx.item.id)
                                                .Key("bf_overlay_" + ctx.item.id);
                                          },
                                      },
                                  })
                                  .With(Grow(1.0F)),
                          },
                          tab),
                      Text(wide ? "WIDE" : "COMPACT").Key("vp_class_label"),
                    }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));
                  });
                },
                path,
                [](const DummyRoute&) -> View { return Text("detail"); }),
          };
        });
      },
      {
          .window = {.content_mode = WindowContentMode::SafeArea},
          .application_hooks = {huxerui::videofeed::Install},
      },
  };

  UiTest ui(app, {.viewport = {360.0F, 800.0F}, .safe_area = EdgeInsets{.top = 38.0F}});
  ui.Pump();
  ui.Pump();

  // Swipe from p0 to p1 in portrait, and move hidden tab1 to index 2.
  ui.Drag({180.0F, 680.0F}, {180.0F, 180.0F}, {.duration = std::chrono::milliseconds(180), .segments = 6});
  ui.PumpUntil([&] { return tab0_ctrl.Snapshot().current_index == 1; },
               {.timeout = std::chrono::seconds(1), .step = std::chrono::milliseconds(20)});
  for (int i = 0; i < 15; ++i) {
    ui.Pump(std::chrono::milliseconds(20));
  }
  REQUIRE(tab0_ctrl.Snapshot().current_index == 1);
  REQUIRE(tab1_ctrl.JumpTo(2, {.animate = false}));
  ui.Pump();
  {
    const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.p1")).One().bounds;
    REQUIRE(std::abs(stage.y - 38.0F) < 1.0F);
    REQUIRE(std::abs(stage.height - 762.0F) < 1.0F);
  }

  // Repeated back-and-forth switches mimicking Android's two-step onSizeChanged + onApplyWindowInsets sequence.
  for (int cycle = 0; cycle < 4; ++cycle) {
    ui.SetWindowMetrics({.viewport = {800.0F, 360.0F}, .safe_area = EdgeInsets{.top = 38.0F}});
    ui.Pump();
    {
      const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.p1")).One().bounds;
      REQUIRE(std::abs(stage.y - 38.0F) < 1.0F);
      REQUIRE(std::abs(stage.height - 322.0F) < 1.0F);
      REQUIRE(ui.Find(UiSelector::Key("bf_overlay_p1")).One().text == std::optional<std::string>("L:p1"));
    }

    ui.SetWindowMetrics({.viewport = {800.0F, 360.0F}, .safe_area = EdgeInsets{.top = 38.0F, .left = 38.0F}});
    ui.Pump();
    ui.Pump();
    {
      const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.p1")).One().bounds;
      REQUIRE(std::abs(stage.x - 38.0F) < 1.0F);
      REQUIRE(std::abs(stage.y - 38.0F) < 1.0F);
      REQUIRE(std::abs(stage.width - 762.0F) < 1.0F);
      REQUIRE(std::abs(stage.height - 322.0F) < 1.0F);
      REQUIRE(tab0_ctrl.IsLandscape());
    }

    ui.SetWindowMetrics({.viewport = {360.0F, 800.0F}, .safe_area = EdgeInsets{.top = 38.0F, .left = 38.0F}});
    ui.Pump();
    {
      const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.p1")).One().bounds;
      REQUIRE(std::abs(stage.y - 38.0F) < 1.0F);
      REQUIRE(std::abs(stage.height - 762.0F) < 1.0F);
      REQUIRE(ui.Find(UiSelector::Key("bf_overlay_p1")).One().text == std::optional<std::string>("P:p1"));
    }

    ui.SetWindowMetrics({.viewport = {360.0F, 800.0F}, .safe_area = EdgeInsets{.top = 38.0F}});
    ui.Pump();
    ui.Pump();
    {
      const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.p1")).One().bounds;
      REQUIRE(std::abs(stage.x) < 1.0F);
      REQUIRE(std::abs(stage.y - 38.0F) < 1.0F);
      REQUIRE(std::abs(stage.width - 360.0F) < 1.0F);
      REQUIRE(std::abs(stage.height - 762.0F) < 1.0F);
      REQUIRE(!tab0_ctrl.IsLandscape());
    }
  }

  // Rotate to landscape while tab1 is hidden, then switch to tab1: d2 must immediately anchor at y=38 in landscape.
  ui.SetWindowMetrics({.viewport = {800.0F, 360.0F}, .safe_area = EdgeInsets{.top = 38.0F, .left = 38.0F}});
  ui.Pump();
  ui.Pump();
  active_tab_state = 1;
  ui.Pump();
  {
    const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.d2")).One().bounds;
    REQUIRE(std::abs(stage.x - 38.0F) < 1.0F);
    REQUIRE(std::abs(stage.y - 38.0F) < 1.0F);
    REQUIRE(std::abs(stage.width - 762.0F) < 1.0F);
    REQUIRE(std::abs(stage.height - 322.0F) < 1.0F);
    REQUIRE(ui.Find(UiSelector::Key("bf_overlay_d2")).One().text == std::optional<std::string>("L:d2"));
  }

  // Rotate back to portrait while on last page (d2) and verify clean anchor.
  ui.SetWindowMetrics({.viewport = {360.0F, 800.0F}, .safe_area = EdgeInsets{.top = 38.0F}});
  ui.Pump();
  ui.Pump();
  {
    const Rect stage = ui.Find(UiSelector::Key("videofeed.page_overlay.d2")).One().bounds;
    REQUIRE(std::abs(stage.y - 38.0F) < 1.0F);
    REQUIRE(std::abs(stage.height - 762.0F) < 1.0F);
    REQUIRE(ui.Find(UiSelector::Key("bf_overlay_d2")).One().text == std::optional<std::string>("P:d2"));
  }

  tab0_ctrl.Close();
  tab1_ctrl.Close();
}

int main() {
  return videofeed_test::RunAllTests();
}
