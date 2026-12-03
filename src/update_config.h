#pragma once

#include <filesystem>

#include "updater/update_controller.h"

namespace iron_man_2 {

trg::update::UpdateConfig MakeUpdateConfig(const std::filesystem::path& install_dir);

}  // namespace iron_man_2
