#pragma once

namespace iron_man_2 {

// Installs a project-level hook on XamUserReadProfileSettings so that title-specific
// profile settings that ReXGlue reports as unset (XSOURCE_NO_VALUE) are presented to
// the game as default (XSOURCE_DEFAULT), and the XUID field is filled in for each
// setting entry. Mirrors the Earthworm Jim profile_fix pattern.
void InstallProfileFix();

}  // namespace iron_man_2
