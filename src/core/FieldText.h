#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace vcd {

// A fixed-width text field of a disc structure (volume name, album, ...)
// without its padding: spaces going by the standards, but some authoring
// tools leave zeros, and those would end up on screen.
inline std::string fieldText(const uint8_t* data, size_t size) {
  std::string s(data, std::find(data, data + size, uint8_t{0}));
  const auto start = s.find_first_not_of(' ');
  if (start == std::string::npos) return "";
  return s.substr(start, s.find_last_not_of(' ') - start + 1);
}

}  // namespace vcd
