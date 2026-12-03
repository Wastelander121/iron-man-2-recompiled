#pragma once

struct PPCFuncMapping;

namespace iron_man_2 {

// Registers the generated guest-to-host function table, so a native crash address can name the recompiled function.
void InstallGuestFunctionTable(const PPCFuncMapping* mappings);

}  // namespace iron_man_2
