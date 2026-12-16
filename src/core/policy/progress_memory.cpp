#include "core/policy/progress_memory.h"

#include <algorithm>
#include <cmath>

namespace huxerui::videofeed::core {

ProgressMemory::ProgressMemory(std::size_t capacity) : capacity_(std::max<std::size_t>(1, capacity)) {}

void ProgressMemory::Remember(const std::string& item_id, double position_seconds,
                              std::optional<double> duration_seconds) {
  if (item_id.empty() || !std::isfinite(position_seconds)) {
    return;
  }
  constexpr double kMinResumePosition = 1.0;
  constexpr double kEndCompletionMargin = 1.5;
  if (position_seconds < kMinResumePosition) {
    Erase(item_id);
    return;
  }
  if (duration_seconds.has_value() && std::isfinite(*duration_seconds) &&
      (*duration_seconds - position_seconds) <= kEndCompletionMargin) {
    Erase(item_id);
    return;
  }
  if (auto found = entries_.find(item_id); found != entries_.end()) {
    found->second->second = position_seconds;
    order_.splice(order_.begin(), order_, found->second);
    return;
  }
  if (entries_.size() >= capacity_) {
    const auto& evicted = order_.back();
    entries_.erase(evicted.first);
    order_.pop_back();
  }
  order_.emplace_front(item_id, position_seconds);
  entries_.emplace(item_id, order_.begin());
}

std::optional<double> ProgressMemory::Lookup(const std::string& item_id) const {
  auto found = entries_.find(item_id);
  if (found == entries_.end()) {
    return std::nullopt;
  }
  order_.splice(order_.begin(), order_, found->second);
  return found->second->second;
}

void ProgressMemory::Erase(const std::string& item_id) {
  auto found = entries_.find(item_id);
  if (found == entries_.end()) {
    return;
  }
  order_.erase(found->second);
  entries_.erase(found);
}

void ProgressMemory::Clear() {
  order_.clear();
  entries_.clear();
}

} // namespace huxerui::videofeed::core
