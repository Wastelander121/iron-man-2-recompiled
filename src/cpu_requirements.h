#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace iron_man_2 {

// Raw results of CPUID and XGETBV. The decision below works on these, so tests can feed any CPU.
struct CpuidLeaves {
  std::uint32_t max_basic_leaf = 0;
  std::uint32_t leaf1_ecx = 0;
  std::uint32_t leaf1_edx = 0;
  std::uint32_t leaf7_ebx = 0;
  std::uint32_t max_extended_leaf = 0;
  std::uint32_t ext1_ecx = 0;
  bool xgetbv_valid = false;
  std::uint64_t xcr0 = 0;
};

struct CpuFeatures {
  bool sse2 = false;
  bool sse3 = false;
  bool ssse3 = false;
  bool sse41 = false;
  bool sse42 = false;
  bool popcnt = false;
  bool cmpxchg16b = false;
  bool lahf = false;
  // Reported only when the OS saves the YMM state: declared support alone does not make AVX usable.
  bool avx = false;
  bool avx2 = false;
  bool fma = false;
  bool bmi1 = false;
  bool bmi2 = false;
  bool cpu_declares_avx = false;
  bool os_saves_ymm = false;
};

CpuFeatures DecodeCpuFeatures(const CpuidLeaves& leaves);

// The x86-64-v2 baseline of the runtime and GPU plugin (-march=x86-64-v2) and of the host and guest code (-msse4.1).
// AVX and later are never required.
std::vector<std::string> MissingRequiredCpuFeatures(const CpuFeatures& features);

std::string DescribeCpuFeatures(const CpuFeatures& features);

// Executes CPUID and XGETBV on x86-64; every feature is false elsewhere.
CpuFeatures QueryHostCpuFeatures();

}  // namespace iron_man_2
