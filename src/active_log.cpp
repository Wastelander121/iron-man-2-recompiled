#include "active_log.h"

#include "log_filter.h"

namespace iron_man_2 {

std::filesystem::path ActiveLogFile() {
  return SessionLogFile();
}

}  // namespace iron_man_2
