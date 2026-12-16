#include "core/policy/pool_allocator.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace huxerui::videofeed::core {

PoolAllocator::PoolAllocator(std::size_t max_slots)
    : max_slots_(std::clamp<std::size_t>(max_slots, 1, 3)), effective_slots_(max_slots_) {
  slots_.resize(max_slots_);
  for (std::size_t i = 0; i < max_slots_; ++i) {
    slots_[i].slot_id = i;
  }
}

const PoolSlotRecord* PoolAllocator::FindSlotByItem(const std::string& item_id) const noexcept {
  if (item_id.empty()) {
    return nullptr;
  }
  for (const auto& slot : slots_) {
    if (slot.allocated && slot.bound_item_id == item_id) {
      return &slot;
    }
  }
  return nullptr;
}

PoolSlotRecord* PoolAllocator::FindSlotById(std::size_t slot_id) noexcept {
  if (slot_id >= slots_.size()) {
    return nullptr;
  }
  return &slots_[slot_id];
}

std::optional<std::size_t> PoolAllocator::FindNearestVideo(const std::vector<PolicyItemDescriptor>& items,
                                                           std::size_t anchor_index, int direction,
                                                           std::size_t max_heterogeneous_skip) {
  if (items.empty() || anchor_index >= items.size() || direction == 0) {
    return std::nullopt;
  }
  const int step = direction > 0 ? 1 : -1;
  std::size_t skipped = 0;
  std::ptrdiff_t cursor = static_cast<std::ptrdiff_t>(anchor_index) + step;
  while (cursor >= 0 && static_cast<std::size_t>(cursor) < items.size()) {
    const auto idx = static_cast<std::size_t>(cursor);
    if (items[idx].is_video) {
      return idx;
    }
    ++skipped;
    if (skipped > max_heterogeneous_skip) {
      return std::nullopt;
    }
    cursor += step;
  }
  return std::nullopt;
}

PoolWindowPlan PoolAllocator::ComputeWindowPlan(const std::vector<PolicyItemDescriptor>& items,
                                                std::size_t anchor_index, int direction,
                                                bool allow_prewarm_neighbors, bool reverse_drag_preempt) const {
  PoolWindowPlan plan;
  if (items.empty() || anchor_index >= items.size()) {
    return plan;
  }
  const int dir = direction < 0 ? -1 : 1;
  if (items[anchor_index].is_video) {
    plan.primary_index = anchor_index;
  }
  if (!allow_prewarm_neighbors || effective_slots_ <= 1) {
    return plan;
  }

  const auto forward = FindNearestVideo(items, anchor_index, dir);
  const auto backward = FindNearestVideo(items, anchor_index, -dir);

  if (effective_slots_ >= 3) {
    if (forward && items[*forward].allow_prewarm) {
      plan.forward_index = forward;
    }
    if (backward && items[*backward].allow_prewarm) {
      plan.backward_index = backward;
    }
  } else if (effective_slots_ == 2) {
    if (!plan.primary_index.has_value()) {
      if (forward && items[*forward].allow_prewarm) {
        plan.forward_index = forward;
      }
      if (backward && items[*backward].allow_prewarm) {
        plan.backward_index = backward;
      }
    } else if (reverse_drag_preempt && backward && items[*backward].allow_prewarm) {
      plan.backward_index = backward;
    } else if (forward && items[*forward].allow_prewarm) {
      plan.forward_index = forward;
    } else if (backward && items[*backward].allow_prewarm) {
      plan.backward_index = backward;
    }
  }
  return plan;
}

std::optional<std::size_t> PoolAllocator::SelectSlotForBinding(const std::vector<std::size_t>& protected_slots,
                                                               std::size_t anchor_index, int direction) const {
  const auto is_protected = [&](std::size_t id) {
    return std::find(protected_slots.begin(), protected_slots.end(), id) != protected_slots.end();
  };

  // Prefer already-allocated empty/failed slots before allocating a new hardware decoder slot.
  for (std::size_t i = 0; i < effective_slots_; ++i) {
    if (is_protected(i)) {
      continue;
    }
    if (slots_[i].allocated && (slots_[i].bound_item_id.empty() || slots_[i].failed)) {
      return i;
    }
  }

  // Reuse already-allocated slots that are far outside the active window (distance > 2) before opening another decoder.
  for (std::size_t i = 0; i < effective_slots_; ++i) {
    if (is_protected(i) || !slots_[i].allocated) {
      continue;
    }
    if (!slots_[i].bound_index.has_value()) {
      return i;
    }
    const auto dist =
        std::abs(static_cast<std::ptrdiff_t>(*slots_[i].bound_index) - static_cast<std::ptrdiff_t>(anchor_index));
    if (dist > 2) {
      return i;
    }
  }

  // Next, allocate a previously unused slot up to effective_slots_.
  for (std::size_t i = 0; i < effective_slots_; ++i) {
    if (is_protected(i)) {
      continue;
    }
    if (!slots_[i].allocated) {
      return i;
    }
  }

  // Otherwise evict the unprotected slot with highest eviction score (farthest / behind scroll direction).
  std::optional<std::size_t> victim;
  int best_score = std::numeric_limits<int>::min();
  const int dir = direction < 0 ? -1 : 1;

  for (std::size_t i = 0; i < effective_slots_; ++i) {
    if (is_protected(i)) {
      continue;
    }
    int score = 0;
    if (!slots_[i].bound_index.has_value()) {
      score = 100000;
    } else {
      const auto signed_delta =
          static_cast<std::ptrdiff_t>(*slots_[i].bound_index) - static_cast<std::ptrdiff_t>(anchor_index);
      const int distance = static_cast<int>(std::abs(signed_delta));
      const bool behind_direction = (signed_delta * dir) < 0;
      score = distance * 100 + (behind_direction ? 35 : 0);
      if (!slots_[i].first_frame_rendered) {
        score += 10;
      }
    }
    if (!victim.has_value() || score > best_score) {
      best_score = score;
      victim = i;
    }
  }
  return victim;
}

std::vector<SlotAssignmentAction> PoolAllocator::ReconcileWindow(const std::vector<PolicyItemDescriptor>& items,
                                                                 std::size_t anchor_index, int direction,
                                                                 bool allow_prewarm_neighbors,
                                                                 bool reverse_drag_preempt, std::int64_t now_ms) {
  std::vector<SlotAssignmentAction> actions;
  if (items.empty() || anchor_index >= items.size()) {
    for (auto& slot : slots_) {
      if (slot.allocated && !slot.bound_item_id.empty()) {
        slot.role = PoolSlotRole::Idle;
        slot.bound_item_id.clear();
        slot.bound_index.reset();
        slot.first_frame_rendered = false;
        slot.prepare_in_flight = false;
        slot.failed = false;
        slot.prepare_started_ms.reset();
        slot.lease_epoch = ++next_epoch_;
        actions.push_back({SlotAssignmentAction::Kind::ClearSlot, slot.slot_id, slot.lease_epoch, PoolSlotRole::Idle,
                           0, {}, false, false});
      }
    }
    return actions;
  }

  // Refresh bound_index values against current item IDs (items may have been refreshed or shifted).
  for (auto& slot : slots_) {
    if (!slot.allocated || slot.bound_item_id.empty()) {
      continue;
    }
    slot.bound_index.reset();
    for (std::size_t idx = 0; idx < items.size(); ++idx) {
      if (items[idx].id == slot.bound_item_id) {
        slot.bound_index = idx;
        break;
      }
    }
  }

  const PoolWindowPlan plan =
      ComputeWindowPlan(items, anchor_index, direction, allow_prewarm_neighbors, reverse_drag_preempt);

  std::vector<std::size_t> protected_slots;

  auto find_allocated_slot = [&](const std::string& id) -> std::optional<std::size_t> {
    for (std::size_t i = 0; i < effective_slots_; ++i) {
      if (slots_[i].allocated && slots_[i].bound_item_id == id && !slots_[i].failed) {
        return i;
      }
    }
    return std::nullopt;
  };

  // First reserve any slots already holding planned items so they are not evicted by another role.
  auto reserve_existing = [&](std::optional<std::size_t> target_index) {
    if (!target_index.has_value()) {
      return;
    }
    if (auto existing = find_allocated_slot(items[*target_index].id)) {
      protected_slots.push_back(*existing);
    }
  };
  reserve_existing(plan.primary_index);
  reserve_existing(plan.forward_index);
  reserve_existing(plan.backward_index);

  auto assign_target = [&](std::optional<std::size_t> target_index, PoolSlotRole role) {
    if (!target_index.has_value()) {
      return;
    }
    const auto& desc = items[*target_index];
    if (auto existing = find_allocated_slot(desc.id)) {
      auto& slot = slots_[*existing];
      const PoolSlotRole previous_role = slot.role;
      slot.role = role;
      slot.bound_index = *target_index;
      if (role == PoolSlotRole::Primary && previous_role != PoolSlotRole::Primary) {
        actions.push_back({SlotAssignmentAction::Kind::PromoteToPrimary, slot.slot_id, slot.lease_epoch, role,
                           *target_index, desc.id, slot.first_frame_rendered, slot.prepare_in_flight});
      } else if (role != PoolSlotRole::Primary && previous_role == PoolSlotRole::Primary) {
        actions.push_back({SlotAssignmentAction::Kind::DemoteToWarm, slot.slot_id, slot.lease_epoch, role,
                           *target_index, desc.id, slot.first_frame_rendered, slot.prepare_in_flight});
      } else {
        actions.push_back({SlotAssignmentAction::Kind::KeepExisting, slot.slot_id, slot.lease_epoch, role,
                           *target_index, desc.id, slot.first_frame_rendered, slot.prepare_in_flight});
      }
      return;
    }

    auto slot_id = SelectSlotForBinding(protected_slots, anchor_index, direction);
    if (!slot_id.has_value()) {
      return;
    }
    protected_slots.push_back(*slot_id);
    auto& slot = slots_[*slot_id];
    slot.allocated = true;
    slot.lease_epoch = ++next_epoch_;
    slot.role = role;
    slot.bound_item_id = desc.id;
    slot.bound_index = *target_index;
    slot.first_frame_rendered = false;
    slot.prepare_in_flight = true;
    slot.failed = false;
    slot.prepare_started_ms = now_ms;
    actions.push_back({SlotAssignmentAction::Kind::PrepareSlot, slot.slot_id, slot.lease_epoch, role, *target_index,
                       desc.id, false, false});
  };

  // Demote any previously Primary slot that is no longer the active anchor before promoting the new Primary.
  for (std::size_t i = 0; i < effective_slots_; ++i) {
    auto& slot = slots_[i];
    if (!slot.allocated || slot.role != PoolSlotRole::Primary) {
      continue;
    }
    const bool still_primary = plan.primary_index.has_value() && items[*plan.primary_index].id == slot.bound_item_id;
    if (!still_primary) {
      slot.role = PoolSlotRole::BackwardWarm;
      actions.push_back({SlotAssignmentAction::Kind::DemoteToWarm, slot.slot_id, slot.lease_epoch, slot.role,
                         slot.bound_index.value_or(0), slot.bound_item_id, slot.first_frame_rendered,
                         slot.prepare_in_flight});
    }
  }

  assign_target(plan.primary_index, PoolSlotRole::Primary);
  assign_target(plan.forward_index, PoolSlotRole::ForwardPrewarm);
  assign_target(plan.backward_index, PoolSlotRole::BackwardWarm);

  return actions;
}

void PoolAllocator::MarkSlotFirstFrame(std::size_t slot_id, std::uint64_t lease_epoch) {
  if (slot_id >= slots_.size()) {
    return;
  }
  auto& slot = slots_[slot_id];
  if (slot.lease_epoch != lease_epoch) {
    return;
  }
  slot.first_frame_rendered = true;
  slot.prepare_in_flight = false;
}

void PoolAllocator::MarkSlotFailed(std::size_t slot_id, std::uint64_t lease_epoch) {
  if (slot_id >= slots_.size()) {
    return;
  }
  auto& slot = slots_[slot_id];
  if (slot.lease_epoch != lease_epoch) {
    return;
  }
  slot.failed = true;
  slot.prepare_in_flight = false;
}

std::vector<SlotAssignmentAction> PoolAllocator::ShrinkOnDecoderExhaustion() {
  std::vector<SlotAssignmentAction> actions;
  effective_slots_ = 1;

  // Move current primary (if located at slot > 0) or close all non-primary slots.
  std::optional<std::size_t> primary_slot;
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    if (slots_[i].allocated && slots_[i].role == PoolSlotRole::Primary) {
      primary_slot = i;
      break;
    }
  }
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    if (primary_slot.has_value() && i == *primary_slot) {
      continue;
    }
    if (slots_[i].allocated) {
      slots_[i].allocated = false;
      slots_[i].role = PoolSlotRole::Idle;
      slots_[i].bound_item_id.clear();
      slots_[i].bound_index.reset();
      slots_[i].first_frame_rendered = false;
      slots_[i].prepare_in_flight = false;
      slots_[i].failed = false;
      slots_[i].prepare_started_ms.reset();
      slots_[i].lease_epoch = ++next_epoch_;
      actions.push_back({SlotAssignmentAction::Kind::CloseSlot, slots_[i].slot_id, slots_[i].lease_epoch,
                         PoolSlotRole::Idle, 0, {}, false, false});
    }
  }
  return actions;
}

std::vector<SlotAssignmentAction> PoolAllocator::TrimNonPrimarySlots(bool close_players) {
  std::vector<SlotAssignmentAction> actions;
  for (auto& slot : slots_) {
    if (!slot.allocated || slot.role == PoolSlotRole::Primary) {
      continue;
    }
    slot.role = PoolSlotRole::Idle;
    slot.bound_item_id.clear();
    slot.bound_index.reset();
    slot.first_frame_rendered = false;
    slot.prepare_in_flight = false;
    slot.failed = false;
    slot.prepare_started_ms.reset();
    slot.lease_epoch = ++next_epoch_;
    if (close_players) {
      slot.allocated = false;
      actions.push_back({SlotAssignmentAction::Kind::CloseSlot, slot.slot_id, slot.lease_epoch, PoolSlotRole::Idle, 0,
                         {}, false, false});
    } else {
      actions.push_back({SlotAssignmentAction::Kind::ClearSlot, slot.slot_id, slot.lease_epoch, PoolSlotRole::Idle, 0,
                         {}, false, false});
    }
  }
  return actions;
}

std::optional<std::size_t> PoolAllocator::CheckoutPrimarySlot() {
  for (auto& slot : slots_) {
    if (slot.allocated && slot.role == PoolSlotRole::Primary && !slot.bound_item_id.empty()) {
      const std::size_t id = slot.slot_id;
      slot.allocated = false;
      slot.role = PoolSlotRole::Idle;
      slot.bound_item_id.clear();
      slot.bound_index.reset();
      slot.first_frame_rendered = false;
      slot.prepare_in_flight = false;
      slot.failed = false;
      slot.prepare_started_ms.reset();
      slot.lease_epoch = ++next_epoch_;
      return id;
    }
  }
  return std::nullopt;
}

std::size_t PoolAllocator::AdoptPrimarySlot(const std::string& item_id, std::size_t index, bool first_frame_rendered,
                                            std::int64_t now_ms) {
  // Demote existing primary if present.
  for (auto& slot : slots_) {
    if (slot.allocated && slot.role == PoolSlotRole::Primary) {
      slot.role = PoolSlotRole::BackwardWarm;
    }
  }
  std::size_t target_slot = 0;
  for (std::size_t i = 0; i < effective_slots_; ++i) {
    if (!slots_[i].allocated) {
      target_slot = i;
      break;
    }
  }
  auto& slot = slots_[target_slot];
  slot.allocated = true;
  slot.lease_epoch = ++next_epoch_;
  slot.role = PoolSlotRole::Primary;
  slot.bound_item_id = item_id;
  slot.bound_index = index;
  slot.first_frame_rendered = first_frame_rendered;
  slot.prepare_in_flight = !first_frame_rendered;
  slot.failed = false;
  slot.prepare_started_ms = now_ms;
  return target_slot;
}

void PoolAllocator::ResetAll() {
  effective_slots_ = max_slots_;
  for (auto& slot : slots_) {
    slot.allocated = false;
    slot.role = PoolSlotRole::Idle;
    slot.bound_item_id.clear();
    slot.bound_index.reset();
    slot.first_frame_rendered = false;
    slot.prepare_in_flight = false;
    slot.failed = false;
    slot.prepare_started_ms.reset();
    slot.lease_epoch = ++next_epoch_;
  }
}

} // namespace huxerui::videofeed::core
