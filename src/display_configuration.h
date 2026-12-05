#pragma once

#include <cstdint>

namespace rex::ui {

// Added by patches/rexglue-sdk/0190-display-configuration-generation.patch: changes whenever SDL reports a display
// added, removed or moved, or a change of mode, scale, orientation or work area.
uint64_t DisplayConfigurationGeneration();

}  // namespace rex::ui
