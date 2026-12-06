#pragma once

#include <string>

namespace iron_man_2 {

// Non-identifying OS description, for the startup diagnostics.
std::string OsDescription();

// CPU model and logical processor count.
std::string CpuDescription();
int LogicalProcessorCount();

// Required baseline and optional extensions the OS lets this process use.
std::string CpuFeatureDescription();

const char* BuildConfigurationName();

// Starts the uptime clock. Call once early in the process.
void InitializeProcessUptime();

// HH:MM:SS since InitializeProcessUptime.
std::string ProcessUptimeText();

}  // namespace iron_man_2
