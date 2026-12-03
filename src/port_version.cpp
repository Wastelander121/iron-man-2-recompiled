#include "port_version.h"

namespace iron_man_2 {

const std::string& PortVersion() {
  static const std::string version = std::to_string(IM2_VERSION_MAJOR) + "." + std::to_string(IM2_VERSION_MINOR) +
                                     "." + std::to_string(IM2_VERSION_PATCH);
  return version;
}

}  // namespace iron_man_2
