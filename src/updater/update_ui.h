#pragma once

#include <cstdint>
#include <string>

#include "trg/launcher.h"

#include "updater/update_controller.h"

namespace trg::update {

enum class UpdateUiAction { kNone, kDownload, kRetry, kRestart, kCancel, kRecover };

// "12.5 MB", one decimal, for the banner's progress line.
std::string FormatUpdateBytes(std::uint64_t bytes);

UpdateUiAction DrawUpdateBanner(const UpdateSnapshot& snapshot, const trg::Theme& theme, const trg::Fonts& fonts);

}  // namespace trg::update
