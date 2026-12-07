#pragma once

#include <cstdint>

namespace iron_man_2 {

// Changes whenever SDL reports a display added, removed or moved, or a change of mode, scale, orientation or work area.
uint64_t DisplayConfigurationGeneration();

void StartDisplayConfigurationWatch();
void StopDisplayConfigurationWatch();

}  // namespace iron_man_2
