#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace huxerui::videofeed::core {

struct PolicyItemDescriptor {
  std::string id;
  bool is_video = true;
  bool allow_prewarm = true;
};

enum class PoolSlotRole {
  Idle,
  Primary,
  ForwardPrewarm,
  BackwardWarm,
};

struct PoolSlotRecord {
  std::size_t slot_id = 0;
  std::uint64_t lease_epoch = 0;
  bool allocated = false;
  PoolSlotRole role = PoolSlotRole::Idle;
  std::string bound_item_id;
  std::optional<std::size_t> bound_index;
  bool first_frame_rendered = false;
  bool prepare_in_flight = false;
  bool failed = false;
  std::optional<std::int64_t> prepare_started_ms;
};

struct PoolWindowPlan {
  std::optional<std::size_t> primary_index;
  std::optional<std::size_t> forward_index;
  std::optional<std::size_t> backward_index;
};

struct SlotAssignmentAction {
  enum class Kind {
    KeepExisting,
    PromoteToPrimary,
    DemoteToWarm,
    PrepareSlot,
    ClearSlot,
    CloseSlot,
  };

  Kind kind = Kind::KeepExisting;
  std::size_t slot_id = 0;
  std::uint64_t lease_epoch = 0;
  PoolSlotRole target_role = PoolSlotRole::Idle;
  std::size_t item_index = 0;
  std::string item_id;
  bool was_already_warm = false;
  bool was_prepare_in_flight = false;
};

class PoolAllocator final {
public:
  explicit PoolAllocator(std::size_t max_slots = 3);

  std::size_t MaxSlots() const noexcept { return max_slots_; }

  std::size_t EffectiveSlots() const noexcept { return effective_slots_; }

  const std::vector<PoolSlotRecord>& Slots() const noexcept { return slots_; }

  const PoolSlotRecord* FindSlotByItem(const std::string& item_id) const noexcept;

  PoolSlotRecord* FindSlotById(std::size_t slot_id) noexcept;

  static std::optional<std::size_t> FindNearestVideo(const std::vector<PolicyItemDescriptor>& items,
                                                     std::size_t anchor_index, int direction,
                                                     std::size_t max_heterogeneous_skip = 2);

  PoolWindowPlan ComputeWindowPlan(const std::vector<PolicyItemDescriptor>& items, std::size_t anchor_index,
                                   int direction, bool allow_prewarm_neighbors, bool reverse_drag_preempt) const;

  std::vector<SlotAssignmentAction> ReconcileWindow(const std::vector<PolicyItemDescriptor>& items,
                                                    std::size_t anchor_index, int direction,
                                                    bool allow_prewarm_neighbors, bool reverse_drag_preempt,
                                                    std::int64_t now_ms);

  void MarkSlotFirstFrame(std::size_t slot_id, std::uint64_t lease_epoch);

  void MarkSlotFailed(std::size_t slot_id, std::uint64_t lease_epoch);

  std::vector<SlotAssignmentAction> ShrinkOnDecoderExhaustion();

  std::vector<SlotAssignmentAction> TrimNonPrimarySlots(bool close_players);

  std::optional<std::size_t> CheckoutPrimarySlot();

  std::size_t AdoptPrimarySlot(const std::string& item_id, std::size_t index, bool first_frame_rendered,
                               std::int64_t now_ms);

  void ResetAll();

private:
  std::optional<std::size_t> SelectSlotForBinding(const std::vector<std::size_t>& protected_slots,
                                                  std::size_t anchor_index, int direction) const;

  std::size_t max_slots_ = 3;
  std::size_t effective_slots_ = 3;
  std::uint64_t next_epoch_ = 0;
  std::vector<PoolSlotRecord> slots_;
};

} // namespace huxerui::videofeed::core
