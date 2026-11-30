#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string_view>

namespace democue {

// Specialized beside each enum whose values are written as text: kNames holds the wire names in
// the order of the enum's values, so one table serves every writer and reader.
template <class E>
struct WireNames;

// The name `value` is written as in logs, replies and flags.
template <class E>
constexpr std::string_view wire_name(E value) {
  return WireNames<E>::kNames.at(static_cast<std::size_t>(value));
}

// The value whose wire name is `text`; nullopt when no value has it.
template <class E>
constexpr std::optional<E> parse_wire(std::string_view text) {
  const auto& names = WireNames<E>::kNames;
  const auto* it = std::ranges::find(names, text);
  if (it == names.end()) {
    return std::nullopt;
  }
  return static_cast<E>(std::distance(names.begin(), it));
}

}  // namespace democue
