#pragma once

#include <cstddef>
#include <list>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace huxerui::videofeed::core {

class ProgressMemory final {
public:
  explicit ProgressMemory(std::size_t capacity = 128);

  void Remember(const std::string& item_id, double position_seconds, std::optional<double> duration_seconds);

  std::optional<double> Lookup(const std::string& item_id) const;

  void Erase(const std::string& item_id);

  void Clear();

  std::size_t Size() const noexcept { return entries_.size(); }

private:
  using EntryList = std::list<std::pair<std::string, double>>;

  std::size_t capacity_ = 128;
  mutable EntryList order_;
  std::unordered_map<std::string, EntryList::iterator> entries_;
};

} // namespace huxerui::videofeed::core
