// Guest memory holding the real default.xex image, for fixtures that run recompiled functions. Include after
// iron_man_2_pch.h.
#pragma once

#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace {

constexpr u32 kImageBase = 0x82000000;
constexpr u32 kHeap = 0x40000000;
constexpr u32 kStack = 0x70000000;
// The indirect call table the recompiled code reads, right after the image.
constexpr u64 kFunctionTable = REX_IMAGE_BASE + REX_IMAGE_SIZE;
constexpr u64 kFunctionTableSize = REX_CODE_SIZE * 2 + 8;

struct GuestMemory {
  u8* base = nullptr;

  bool Map(const std::filesystem::path& image_path) {
    constexpr u64 kSpace = 0x100010000ull;
#if defined(_WIN32)
    base = static_cast<u8*>(VirtualAlloc(nullptr, kSpace, MEM_RESERVE, PAGE_NOACCESS));
#else
    void* mapped = mmap(nullptr, kSpace, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    base = mapped == MAP_FAILED ? nullptr : static_cast<u8*>(mapped);
#endif
    if (!base) {
      return false;
    }
    for (const auto& [address, size] : {std::pair<u64, u64>{kImageBase, REX_IMAGE_SIZE}, {kHeap, 0x10000},
                                        {kStack, 0x20000}, {kFunctionTable, kFunctionTableSize}}) {
#if defined(_WIN32)
      if (!VirtualAlloc(base + address, size, MEM_COMMIT, PAGE_READWRITE)) {
        return false;
      }
#else
      if (mprotect(base + address, size, PROT_READ | PROT_WRITE) != 0) {
        return false;
      }
#endif
    }
    std::ifstream in(image_path, std::ios::binary);
    const std::vector<char> image((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (image.size() != REX_IMAGE_SIZE) {
      return false;
    }
    std::memcpy(base + kImageBase, image.data(), image.size());
    return true;
  }

  ~GuestMemory() {
    if (base) {
#if defined(_WIN32)
      VirtualFree(base, 0, MEM_RELEASE);
#else
      munmap(base, 0x100010000ull);
#endif
    }
  }

  u32 Load32(u32 address) const { return __builtin_bswap32(*reinterpret_cast<const u32*>(base + address)); }
  void Store32(u32 address, u32 value) { *reinterpret_cast<u32*>(base + address) = __builtin_bswap32(value); }
  void Store64(u32 address, u64 value) { *reinterpret_cast<u64*>(base + address) = __builtin_bswap64(value); }
  float LoadFloat(u32 address) const { return std::bit_cast<float>(Load32(address)); }
  void StoreFloat(u32 address, float value) { Store32(address, std::bit_cast<u32>(value)); }
  // The recompiled code calls `function` when it branches through a pointer holding `address`.
  void SetFunction(u32 address, PPCFunc* function) { REX_LOOKUP_FUNC(base, address) = function; }
};

// The registers a callee must preserve, seeded with distinct values.
constexpr PPCRegister PPCContext::* kSaved[] = {
    &PPCContext::r13, &PPCContext::r14, &PPCContext::r15, &PPCContext::r16, &PPCContext::r17, &PPCContext::r18,
    &PPCContext::r19, &PPCContext::r20, &PPCContext::r21, &PPCContext::r22, &PPCContext::r23, &PPCContext::r24,
    &PPCContext::r25, &PPCContext::r26, &PPCContext::r27, &PPCContext::r28, &PPCContext::r29, &PPCContext::r30,
    &PPCContext::r31, &PPCContext::f14, &PPCContext::f31};

PPCContext NewContext() {
  PPCContext ctx{};
  ctx.r1.u64 = kStack + 0x10000;
  ctx.lr = 0x82000000;
  u64 seed = 0x5EED000000000100ull;
  for (const auto reg : kSaved) {
    (ctx.*reg).u64 = seed++;
  }
  return ctx;
}

}  // namespace
