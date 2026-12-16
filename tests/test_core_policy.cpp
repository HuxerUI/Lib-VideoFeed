#include "test_harness.h"

#include "core/policy/pool_allocator.h"
#include "core/policy/prefetch_planner.h"
#include "core/policy/progress_memory.h"
#include "core/policy/qoe_machine.h"
#include "core/policy/window_planner.h"

#include <cmath>
#include <unordered_set>
#include <vector>

using namespace huxerui::videofeed::core;

VF_TEST("ProgressMemory enforces LRU eviction and ignores near-start or near-end positions") {
  ProgressMemory mem(2);
  mem.Remember("short", 0.5, 30.0);
  REQUIRE(!mem.Lookup("short").has_value());

  mem.Remember("near_end", 29.0, 30.0);
  REQUIRE(!mem.Lookup("near_end").has_value());

  mem.Remember("ep1", 12.5, 60.0);
  mem.Remember("ep2", 24.0, 60.0);
  REQUIRE(mem.Lookup("ep1").has_value());
  REQUIRE(std::abs(*mem.Lookup("ep1") - 12.5) < 1e-6);

  // Accessing ep1 made it MRU, so inserting ep3 evicts ep2.
  mem.Remember("ep3", 18.0, 60.0);
  REQUIRE(mem.Lookup("ep1").has_value());
  REQUIRE(!mem.Lookup("ep2").has_value());
  REQUIRE(mem.Lookup("ep3").has_value());

  // Re-remembering near end erases existing entry.
  mem.Remember("ep1", 59.0, 60.0);
  REQUIRE(!mem.Lookup("ep1").has_value());
}

VF_TEST("PoolAllocator K=3 reuses prewarmed neighbor without reload and skips heterogeneous cards") {
  PoolAllocator pool(3);
  std::vector<PolicyItemDescriptor> items{
      {"v0", true, true},
      {"ad1", false, false},
      {"v2", true, true},
      {"v3", true, true},
      {"v4", true, true},
  };

  // Initial settle on v0 before first frame: neighbor prewarm locked.
  auto actions = pool.ReconcileWindow(items, 0, 1, /*allow_prewarm_neighbors=*/false, false, 100);
  REQUIRE(actions.size() == 1);
  REQUIRE(actions[0].kind == SlotAssignmentAction::Kind::PrepareSlot);
  REQUIRE(actions[0].item_id == "v0");
  const auto v0_slot = actions[0].slot_id;
  const auto v0_epoch = actions[0].lease_epoch;

  // Stale epoch must be ignored.
  pool.MarkSlotFirstFrame(v0_slot, v0_epoch + 99);
  REQUIRE(!pool.FindSlotByItem("v0")->first_frame_rendered);

  // Valid first frame unlocks neighbor lookahead across heterogeneous ad1 -> prewarms v2!
  pool.MarkSlotFirstFrame(v0_slot, v0_epoch);
  actions = pool.ReconcileWindow(items, 0, 1, /*allow_prewarm_neighbors=*/true, false, 200);
  const auto* v2_slot = pool.FindSlotByItem("v2");
  REQUIRE(v2_slot != nullptr);
  REQUIRE(v2_slot->role == PoolSlotRole::ForwardPrewarm);
  pool.MarkSlotFirstFrame(v2_slot->slot_id, v2_slot->lease_epoch);

  // Swipe onto ad1 (heterogeneous): v0 demotes to warm, v2 stays prewarmed, zero decoder wasted on ad1.
  actions = pool.ReconcileWindow(items, 1, 1, true, false, 300);
  REQUIRE(pool.FindSlotByItem("ad1") == nullptr);
  REQUIRE(pool.FindSlotByItem("v0") != nullptr);
  REQUIRE(pool.FindSlotByItem("v2") != nullptr);

  // Swipe onto v2: promotes already-warm v2 with 0ms warm hit and prewarms v3!
  actions = pool.ReconcileWindow(items, 2, 1, true, false, 400);
  bool promoted_v2_warm = false;
  for (const auto& a : actions) {
    if (a.item_id == "v2" && a.kind == SlotAssignmentAction::Kind::PromoteToPrimary) {
      promoted_v2_warm = a.was_already_warm;
    }
  }
  REQUIRE(promoted_v2_warm);
  REQUIRE(pool.FindSlotByItem("v3") != nullptr);

  // Decoder exhaustion shrinks pool K=3 -> 1 and closes non-primary slots.
  auto shrink = pool.ShrinkOnDecoderExhaustion();
  REQUIRE(pool.EffectiveSlots() == 1);
  REQUIRE(shrink.size() == 2);
  REQUIRE(pool.FindSlotByItem("v2") != nullptr);
}

VF_TEST("PoolAllocator K=2 switches auxiliary slot on reverse drag preemption") {
  PoolAllocator pool(2);
  std::vector<PolicyItemDescriptor> items{
      {"v0", true, true},
      {"v1", true, true},
      {"v2", true, true},
  };
  auto actions = pool.ReconcileWindow(items, 1, 1, true, /*reverse_drag_preempt=*/false, 100);
  REQUIRE(pool.FindSlotByItem("v1") != nullptr);
  REQUIRE(pool.FindSlotByItem("v2") != nullptr);
  REQUIRE(pool.FindSlotByItem("v0") == nullptr);

  actions = pool.ReconcileWindow(items, 1, 1, true, /*reverse_drag_preempt=*/true, 200);
  REQUIRE(pool.FindSlotByItem("v1") != nullptr);
  REQUIRE(pool.FindSlotByItem("v0") != nullptr);
}

VF_TEST("WindowPlanner manages PauseReasonMask, FastScrub debounce, and trial limits") {
  WindowPlanner planner;
  constexpr std::uint32_t kManual = 1u << 0u;
  constexpr std::uint32_t kBackground = 1u << 1u;

  REQUIRE(planner.CanPlay());
  planner.SetPauseBit(kManual);
  planner.SetPauseBit(kBackground);
  REQUIRE(!planner.CanPlay());
  planner.ClearPauseBit(kBackground);
  REQUIRE(!planner.CanPlay());
  planner.ClearPauseBit(kManual);
  REQUIRE(planner.CanPlay());

  // First normal step activates immediately.
  REQUIRE(planner.OnPageChanged(0, 1, 1000, false, false) == CommitMode::ActivateImmediately);
  REQUIRE(!planner.IsFastScrubActive());

  // Rapid second swipe within 180ms to cold item enters FastScrub mode.
  REQUIRE(planner.OnPageChanged(1, 2, 1100, false, false) == CommitMode::DeferFastScrub);
  REQUIRE(planner.IsFastScrubActive());

  // Touching down cancels pending debounce; settling on final page arms debounce.
  planner.OnTouchDown();
  REQUIRE(!planner.HasPendingDebounce());
  REQUIRE(planner.OnPageSettled(4, 1200));
  auto committed = planner.OnDebounceExpired();
  REQUIRE(committed.has_value());
  REQUIRE(*committed == 4);
  REQUIRE(!planner.IsFastScrubActive());

  // Trial preview triggers once when exceeding limit.
  planner.SetTrialLimit(15.0);
  REQUIRE(!planner.CheckTrialExceeded(14.9));
  REQUIRE(planner.CheckTrialExceeded(15.0));
  REQUIRE(!planner.CheckTrialExceeded(16.0));
}

VF_TEST("PrefetchPlanner enforces first-frame bandwidth lock, reverse preemption, and weak-net degradation") {
  PrefetchPlanner planner({.max_ahead = 2, .default_head_bytes = 800 * 1024, .failure_cooldown_ms = 15000});
  std::vector<PrefetchItemInfo> items{
      {0, "v0", true, true, true, "k0", {500000, 1500000, 4000000}},
      {1, "v1", true, true, true, "k1", {500000, 1500000, 4000000}},
      {2, "v2", true, true, true, "k2", {500000, 1500000, 4000000}},
      {3, "v3", true, true, true, "k3", {500000, 1500000, 4000000}},
  };
  std::unordered_set<std::string> in_pool{"v1"};

  // Locked before primary first frame -> no prefetch dispatched.
  planner.SetPrimaryFirstFrameLocked(true);
  auto dec = planner.Plan(items, 1, 1, false, 0.0, 30.0, in_pool, 100);
  REQUIRE(!dec.start_next.has_value());

  // Unlock -> dispatches v2 with highest bitrate rendition (index 2).
  planner.SetPrimaryFirstFrameLocked(false);
  dec = planner.Plan(items, 1, 1, false, 0.2, 24.0, in_pool, 200);
  REQUIRE(dec.start_next.has_value());
  REQUIRE(dec.start_next->item_id == "v2");
  REQUIRE(dec.start_next->rendition_index == 2);

  // Reverse drag preemption cancels v2 and prioritizes v0.
  dec = planner.Plan(items, 1, 1, /*reverse_drag_preempt=*/true, 0.2, 24.0, in_pool, 250);
  REQUIRE(dec.cancel_current);
  REQUIRE(dec.start_next.has_value());
  REQUIRE(dec.start_next->item_id == "v0");

  // Completing v0 and marking v2 failed skips v2 during cooldown -> moves to v3.
  planner.MarkPrefetchCompleted("k0");
  planner.MarkPrefetchFailed("k2", 300);
  dec = planner.Plan(items, 1, 1, false, 0.6, 12.0, in_pool, 400);
  REQUIRE(dec.start_next.has_value());
  REQUIRE(dec.start_next->item_id == "v3");

  // Two stalls degrade tier to Poor -> stops background prefetch and selects lowest bitrate rendition (index 0).
  planner.RecordStallSample();
  planner.RecordStallSample();
  REQUIRE(planner.CurrentNetworkTier() == NetworkTier::Poor);
  REQUIRE(planner.SelectRenditionIndex({500000, 1500000, 4000000}) == 0);
  dec = planner.Plan(items, 1, 1, false, 0.6, 12.0, in_pool, 500);
  REQUIRE(dec.cancel_current);
  REQUIRE(!dec.start_next.has_value());
}

VF_TEST("QoeMachine reports perceived TTFF, filters seek stalls, and detects completion and abandonment") {
  QoeMachine qoe;

  // Session 1: Warm hit -> perceived TTFF == 0ms, prepare duration == 450ms, seek buffering ignored, real stall tracked.
  qoe.BeginSession(1, "v1", 1000, PolicyPrewarmHitKind::WarmFirstFrameHit, 550, 20.0);
  auto ttff = qoe.MarkFirstFrame(1000);
  REQUIRE(ttff.has_value());
  REQUIRE(ttff->is_cold_start);
  REQUIRE(ttff->user_perceived_ttff_ms == 0);
  REQUIRE(ttff->player_prepare_duration_ms == 450);

  qoe.SetPlayingActive(true, 1000);
  // Buffering while seeking must NOT count as a stall.
  qoe.SetSeeking(true, 2000);
  REQUIRE(!qoe.SetBuffering(true, 5.0, 2050).has_value());
  REQUIRE(!qoe.SetBuffering(false, 8.0, 2300).has_value());
  qoe.SetSeeking(false, 2300);

  // Genuine mid-playback rebuffer stall (350ms).
  REQUIRE(!qoe.SetBuffering(true, 9.0, 3000).has_value());
  auto stall = qoe.SetBuffering(false, 9.0, 3350);
  REQUIRE(stall.has_value());
  REQUIRE(stall->stall_sequence == 1);
  REQUIRE(stall->stall_duration_ms == 350);

  // Loop wrap-around counts as completed loop.
  qoe.UpdatePosition(19.2, 20.0, true);
  qoe.UpdatePosition(0.5, 20.0, true);
  auto summary = qoe.FinishSession(PolicyExitReason::SwipedNext, 5000);
  REQUIRE(summary.has_value());
  REQUIRE(summary->completed);
  REQUIRE(summary->completed_loops == 1);
  REQUIRE(!summary->abandoned_before_first_frame);
  REQUIRE(summary->stall_count == 1);
  REQUIRE(summary->total_stall_ms == 350);
  REQUIRE(summary->page_dwell_ms == 4000);

  // Session 2: Swiped away before first frame -> abandoned_before_first_frame == true.
  qoe.BeginSession(2, "v2", 5000, PolicyPrewarmHitKind::ColdMiss, 5000, 30.0);
  auto abandoned = qoe.FinishSession(PolicyExitReason::SwipedNext, 5200);
  REQUIRE(abandoned.has_value());
  REQUIRE(abandoned->abandoned_before_first_frame);
  REQUIRE(!abandoned->completed);
}

int main() {
  return videofeed_test::RunAllTests();
}
