#include "legacy_settings.h"

#include <algorithm>
#include <cctype>
#include <optional>

namespace iron_man_2 {
std::string TomlString(std::string_view value) {
  std::string quoted = "\"";
  for (char c : value) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
    }
    quoted += c;
  }
  return quoted + '"';
}

}  // namespace iron_man_2
