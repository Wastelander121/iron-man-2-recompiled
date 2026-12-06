// CPU requirement decisions on synthetic CPUID and XGETBV results, plus the host's own query. Headless: no files, no processes.
#include <cstdio>
#include <initializer_list>
#include <string>

#include "cpu_requirements.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("FAIL %s\n", what);
  }
}

using iron_man_2::CpuFeatures;
using iron_man_2::CpuidLeaves;
using iron_man_2::DecodeCpuFeatures;
using iron_man_2::DescribeCpuFeatures;
using iron_man_2::MissingRequiredCpuFeatures;

constexpr std::uint32_t Bits(std::initializer_list<int> bits) {
  std::uint32_t value = 0;
  for (int bit : bits) value |= 1u << bit;
  return value;
}

// leaf 1 ecx: SSE3 0, SSSE3 9, FMA 12, CX16 13, SSE4.1 19, SSE4.2 20, POPCNT 23, OSXSAVE 27, AVX 28
CpuidLeaves Core2() {
  CpuidLeaves l;
  l.max_basic_leaf = 10;
  l.leaf1_edx = Bits({26});
  l.leaf1_ecx = Bits({0, 9, 13});
  l.max_extended_leaf = 0x80000008u;
  l.ext1_ecx = Bits({0});
  return l;
}

CpuidLeaves Nehalem() {
  CpuidLeaves l = Core2();
  l.leaf1_ecx |= Bits({19, 20, 23});
  return l;
}

CpuidLeaves SandyBridge() {
  CpuidLeaves l = Nehalem();
  l.leaf1_ecx |= Bits({27, 28});
  l.xgetbv_valid = true;
  l.xcr0 = 0x7;
  return l;
}

CpuidLeaves Haswell() {
  CpuidLeaves l = SandyBridge();
  l.max_basic_leaf = 13;
  l.leaf1_ecx |= Bits({12});
  l.leaf7_ebx = Bits({3, 5, 8});
  return l;
}

void TestBaselineDecisions() {
  const CpuFeatures core2 = DecodeCpuFeatures(Core2());
  const auto missing = MissingRequiredCpuFeatures(core2);
  Check(missing.size() == 3, "a CPU without SSE4.1, SSE4.2 and POPCNT misses exactly those three");
  Check(missing.size() == 3 && missing[0] == "SSE4.1" && missing[1] == "SSE4.2" && missing[2] == "POPCNT",
        "the missing features are named in a stable order");
  Check(DescribeCpuFeatures(core2).find("NOT met (missing SSE4.1 SSE4.2 POPCNT)") != std::string::npos,
        "the description names what is missing");

  const CpuFeatures nehalem = DecodeCpuFeatures(Nehalem());
  Check(MissingRequiredCpuFeatures(nehalem).empty(), "SSE4.2 and POPCNT without AVX meets the baseline");
  Check(!nehalem.avx && !nehalem.avx2 && !nehalem.fma, "a CPU without AVX reports no AVX, AVX2 or FMA");
  Check(DescribeCpuFeatures(nehalem).find("baseline met") == 0, "the description of a baseline CPU starts with the baseline state");
  Check(DescribeCpuFeatures(nehalem).find("AVX2-") != std::string::npos, "AVX2 is listed as optional and absent");
}

void TestAvxStates() {
  const CpuFeatures sandy = DecodeCpuFeatures(SandyBridge());
  Check(sandy.avx && !sandy.avx2 && !sandy.fma, "AVX without AVX2: AVX only");
  Check(MissingRequiredCpuFeatures(sandy).empty(), "AVX does not change the baseline");

  const CpuFeatures haswell = DecodeCpuFeatures(Haswell());
  Check(haswell.avx && haswell.avx2 && haswell.fma && haswell.bmi1 && haswell.bmi2, "a Haswell class CPU has AVX2, FMA, BMI1 and BMI2");

  CpuidLeaves no_os_state = Haswell();
  no_os_state.xcr0 = 0x1;
  const CpuFeatures blocked = DecodeCpuFeatures(no_os_state);
  Check(blocked.cpu_declares_avx && !blocked.os_saves_ymm, "the CPU declares AVX while the OS does not save the YMM state");
  Check(!blocked.avx && !blocked.avx2 && !blocked.fma, "AVX, AVX2 and FMA are unusable without the OS YMM state");
  Check(DescribeCpuFeatures(blocked).find("does not save the YMM state") != std::string::npos, "the description explains the OS limit");
  Check(MissingRequiredCpuFeatures(blocked).empty(), "an OS without YMM state still meets the baseline");

  CpuidLeaves no_osxsave = Haswell();
  no_osxsave.leaf1_ecx &= ~Bits({27});
  no_osxsave.xgetbv_valid = false;
  Check(!DecodeCpuFeatures(no_osxsave).avx, "AVX needs OSXSAVE and XGETBV");

  CpuidLeaves no_leaf7 = Haswell();
  no_leaf7.max_basic_leaf = 4;
  const CpuFeatures limited = DecodeCpuFeatures(no_leaf7);
  Check(!limited.avx2 && !limited.bmi1 && !limited.bmi2, "leaf 7 bits are ignored when the CPU has no leaf 7");
}

void TestExtendedLeaf() {
  CpuidLeaves l = Nehalem();
  l.max_extended_leaf = 0x80000000u;
  Check(MissingRequiredCpuFeatures(DecodeCpuFeatures(l)).size() == 1, "without extended leaf 1 only LAHF/SAHF is missing");
  l.max_extended_leaf = 0x80000001u;
  l.ext1_ecx = 0;
  const auto missing = MissingRequiredCpuFeatures(DecodeCpuFeatures(l));
  Check(missing.size() == 1 && missing[0] == "LAHF/SAHF", "LAHF/SAHF is part of the baseline");
  Check(MissingRequiredCpuFeatures(DecodeCpuFeatures(CpuidLeaves{})).size() == 8, "an empty CPUID answer misses every baseline feature");
}

void TestHost() {
#if defined(_M_X64) || defined(__x86_64__)
  const CpuFeatures host = iron_man_2::QueryHostCpuFeatures();
  Check(host.sse2, "the host reports SSE2");
  Check(MissingRequiredCpuFeatures(host).empty(), "the host that runs this test meets the baseline of the runtime");
  Check(!host.avx2 || host.avx, "AVX2 is never reported without AVX");
  Check(DescribeCpuFeatures(host).find("baseline met") == 0, "the host description starts with the baseline state");
#else
  const CpuFeatures host = iron_man_2::QueryHostCpuFeatures();
  Check(!host.sse2 && !host.avx, "a non-x86 host reports no x86 features");
#endif
}

}  // namespace

int main() {
  TestBaselineDecisions();
  TestAvxStates();
  TestExtendedLeaf();
  TestHost();
  if (g_failures) {
    std::printf("build_release_hardening_tests: FAILED (%d checks, %d failed)\n", g_checks, g_failures);
    return 1;
  }
  std::printf("build_release_hardening_tests: passed (%d checks)\n", g_checks);
  return 0;
}
