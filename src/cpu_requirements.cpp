#include "cpu_requirements.h"

#if defined(_M_X64) || defined(__x86_64__)
#define IM2_CPU_X86_64 1
#if defined(_WIN32)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace iron_man_2 {
namespace {

constexpr bool Bit(std::uint32_t value, int bit) { return ((value >> bit) & 1u) != 0; }

}  // namespace

CpuFeatures DecodeCpuFeatures(const CpuidLeaves& leaves) {
  CpuFeatures f;
  if (leaves.max_basic_leaf >= 1) {
    f.sse2 = Bit(leaves.leaf1_edx, 26);
    f.sse3 = Bit(leaves.leaf1_ecx, 0);
    f.ssse3 = Bit(leaves.leaf1_ecx, 9);
    f.cmpxchg16b = Bit(leaves.leaf1_ecx, 13);
    f.sse41 = Bit(leaves.leaf1_ecx, 19);
    f.sse42 = Bit(leaves.leaf1_ecx, 20);
    f.popcnt = Bit(leaves.leaf1_ecx, 23);
    f.cpu_declares_avx = Bit(leaves.leaf1_ecx, 28);
    const bool os_xsave = Bit(leaves.leaf1_ecx, 27);
    // XCR0 bits 1 and 2: the OS saves the XMM and the YMM state.
    f.os_saves_ymm = os_xsave && leaves.xgetbv_valid && (leaves.xcr0 & 0x6u) == 0x6u;
    f.avx = f.cpu_declares_avx && f.os_saves_ymm;
    f.fma = f.avx && Bit(leaves.leaf1_ecx, 12);
  }
  if (leaves.max_basic_leaf >= 7) {
    f.avx2 = f.avx && Bit(leaves.leaf7_ebx, 5);
    f.bmi1 = Bit(leaves.leaf7_ebx, 3);
    f.bmi2 = Bit(leaves.leaf7_ebx, 8);
  }
  if (leaves.max_extended_leaf >= 0x80000001u) {
    f.lahf = Bit(leaves.ext1_ecx, 0);
  }
  return f;
}

std::vector<std::string> MissingRequiredCpuFeatures(const CpuFeatures& features) {
  std::vector<std::string> missing;
  const struct {
    const char* name;
    bool present;
  } required[] = {
      {"SSE2", features.sse2},     {"SSE3", features.sse3},     {"SSSE3", features.ssse3},
      {"SSE4.1", features.sse41},  {"SSE4.2", features.sse42},  {"POPCNT", features.popcnt},
      {"CMPXCHG16B", features.cmpxchg16b}, {"LAHF/SAHF", features.lahf},
  };
  for (const auto& entry : required) {
    if (!entry.present) {
      missing.emplace_back(entry.name);
    }
  }
  return missing;
}

std::string DescribeCpuFeatures(const CpuFeatures& f) {
  std::string text = "baseline ";
  const std::vector<std::string> missing = MissingRequiredCpuFeatures(f);
  if (missing.empty()) {
    text += "met";
  } else {
    text += "NOT met (missing";
    for (const std::string& name : missing) {
      text += " " + name;
    }
    text += ")";
  }
  text += " | optional:";
  const struct {
    const char* name;
    bool present;
  } optional[] = {{"AVX", f.avx}, {"AVX2", f.avx2}, {"FMA", f.fma}, {"BMI1", f.bmi1}, {"BMI2", f.bmi2}};
  for (const auto& entry : optional) {
    text += std::string(" ") + entry.name + (entry.present ? "+" : "-");
  }
  if (f.cpu_declares_avx && !f.os_saves_ymm) {
    text += " (the CPU declares AVX but the OS does not save the YMM state)";
  }
  return text;
}

CpuFeatures QueryHostCpuFeatures() {
#if defined(IM2_CPU_X86_64)
  CpuidLeaves leaves;
  int regs[4] = {0, 0, 0, 0};
#if defined(_WIN32)
  __cpuid(regs, 0);
  leaves.max_basic_leaf = static_cast<std::uint32_t>(regs[0]);
  if (leaves.max_basic_leaf >= 1) {
    __cpuid(regs, 1);
    leaves.leaf1_ecx = static_cast<std::uint32_t>(regs[2]);
    leaves.leaf1_edx = static_cast<std::uint32_t>(regs[3]);
  }
  if (leaves.max_basic_leaf >= 7) {
    __cpuidex(regs, 7, 0);
    leaves.leaf7_ebx = static_cast<std::uint32_t>(regs[1]);
  }
  __cpuid(regs, static_cast<int>(0x80000000u));
  leaves.max_extended_leaf = static_cast<std::uint32_t>(regs[0]);
  if (leaves.max_extended_leaf >= 0x80000001u) {
    __cpuid(regs, static_cast<int>(0x80000001u));
    leaves.ext1_ecx = static_cast<std::uint32_t>(regs[2]);
  }
#else
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  __cpuid(0, eax, ebx, ecx, edx);
  leaves.max_basic_leaf = eax;
  if (leaves.max_basic_leaf >= 1) {
    __cpuid(1, eax, ebx, ecx, edx);
    leaves.leaf1_ecx = ecx;
    leaves.leaf1_edx = edx;
  }
  if (leaves.max_basic_leaf >= 7) {
    __cpuid_count(7, 0, eax, ebx, ecx, edx);
    leaves.leaf7_ebx = ebx;
  }
  __cpuid(0x80000000u, eax, ebx, ecx, edx);
  leaves.max_extended_leaf = eax;
  if (leaves.max_extended_leaf >= 0x80000001u) {
    __cpuid(0x80000001u, eax, ebx, ecx, edx);
    leaves.ext1_ecx = ecx;
  }
#endif
  // XGETBV faults without OSXSAVE, so it runs only after CPUID reported it.
  if (Bit(leaves.leaf1_ecx, 27)) {
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
    leaves.xcr0 = (static_cast<std::uint64_t>(high) << 32) | low;
    leaves.xgetbv_valid = true;
  }
  return DecodeCpuFeatures(leaves);
#else
  return {};
#endif
}

}  // namespace iron_man_2
