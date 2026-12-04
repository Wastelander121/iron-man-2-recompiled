// GPU performance helpers of the patched ReXGlue GPU plugin (patches 0172-0175): the headers the command processor,
// shared memory, render target cache and D3D12 submission thread use, the real cvar registry of the loaded plugin,
// and the patch series wiring. Headless: no device, window or audio.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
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
#include <stdlib.h>
#include <time.h>
#endif

#include <rex/cvar.h>
#include <rex/graphics/deferred_writeback.h>
#include <rex/graphics/device_loss.h>
#include <rex/graphics/draw_state_memo.h>
#include <rex/graphics/fence_wait.h>
#include <rex/graphics/page_bitmap.h>
#include <rex/graphics/register_write_ranges.h>
#include <rex/graphics/submission_queue.h>
#include <rex/math.h>
#include <rex/memory/utils.h>
#include <rex/platform/dynlib.h>

#include "test_isolation.h"

namespace {

using namespace rex::graphics;
namespace isolation = iron_man_2::test_isolation;

int g_failures = 0;
int g_checks = 0;

void Expect(bool ok, const char* expr, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL line %d: %s\n", line, expr);
  }
}
#define EXPECT(cond) Expect(static_cast<bool>(cond), #cond, __LINE__)

uint32_t FloatBits(float value) {
  return std::bit_cast<uint32_t>(value);
}

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool Has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

// ---------------------------------------------------------------------------------------------------------------------
// Register writes: which ranges skip WriteRegister, and the bulk store equals one register at a time.

bool HasWriteSideEffect(uint32_t index) {
  return (index >= XE_GPU_REG_SHADER_CONSTANT_000_X && index <= XE_GPU_REG_SHADER_CONSTANT_LOOP_31) ||
         (index >= XE_GPU_REG_SCRATCH_REG0 && index <= XE_GPU_REG_SCRATCH_REG7) ||
         index == XE_GPU_REG_COHER_STATUS_HOST || index == XE_GPU_REG_DC_LUT_RW_INDEX ||
         index == XE_GPU_REG_DC_LUT_SEQ_COLOR || index == XE_GPU_REG_DC_LUT_PWL_DATA ||
         index == XE_GPU_REG_DC_LUT_30_COLOR;
}

void TestSideEffectFreeRanges() {
  constexpr uint32_t kCount = uint32_t(RegisterFile::kRegisterCount);
  uint32_t mismatches = 0;
  for (uint32_t index = 0; index < kCount; ++index) {
    mismatches += IsSideEffectFreeRegisterRange(index, index) == HasWriteSideEffect(index);
  }
  EXPECT(mismatches == 0);
  EXPECT(!IsSideEffectFreeRegisterRange(kCount, kCount));
  EXPECT(!IsSideEffectFreeRegisterRange(5, 4));
  EXPECT(IsSideEffectFreeRegisterRange(0x2000, XE_GPU_REG_SHADER_CONSTANT_000_X - 1));
  EXPECT(!IsSideEffectFreeRegisterRange(0x2000, XE_GPU_REG_SHADER_CONSTANT_000_X));
  EXPECT(!IsSideEffectFreeRegisterRange(XE_GPU_REG_SCRATCH_REG0 - 4, XE_GPU_REG_SCRATCH_REG0));
  EXPECT(IsSideEffectFreeRegisterRange(XE_GPU_REG_SCRATCH_REG7 + 1, XE_GPU_REG_SCRATCH_REG7 + 4));
  EXPECT(!IsSideEffectFreeRegisterRange(XE_GPU_REG_COHER_STATUS_HOST - 1, XE_GPU_REG_COHER_STATUS_HOST + 1));
  EXPECT(!IsSideEffectFreeRegisterRange(XE_GPU_REG_DC_LUT_30_COLOR, XE_GPU_REG_DC_LUT_30_COLOR + 8));
  EXPECT(IsSideEffectFreeRegisterRange(XE_GPU_REG_SHADER_CONSTANT_LOOP_31 + 1, kCount - 1));
}

void TestBulkWritableRanges() {
  EXPECT(!IsBulkWritableRegisterRange(0x2000, 2));
  EXPECT(IsBulkWritableRegisterRange(0x2000, 3));
  EXPECT(IsBulkWritableRegisterRange(XE_GPU_REG_SHADER_CONSTANT_000_X, 512 * 4));
  EXPECT(IsBulkWritableRegisterRange(XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0, 32 * 6));
  EXPECT(IsBulkWritableRegisterRange(XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031,
                                     XE_GPU_REG_SHADER_CONSTANT_LOOP_31 - XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031 + 1));
  // Spans mixing constant kinds, or constants with state, take the per-register path.
  EXPECT(!IsBulkWritableRegisterRange(XE_GPU_REG_SHADER_CONSTANT_511_W - 1, 4));
  EXPECT(!IsBulkWritableRegisterRange(XE_GPU_REG_SHADER_CONSTANT_000_X - 2, 4));
  EXPECT(!IsBulkWritableRegisterRange(XE_GPU_REG_SHADER_CONSTANT_FETCH_31_5 - 1, 4));
  EXPECT(!IsBulkWritableRegisterRange(XE_GPU_REG_SCRATCH_REG0, 8));
  EXPECT(!IsBulkWritableRegisterRange(XE_GPU_REG_COHER_STATUS_HOST - 1, 3));
  EXPECT(!IsBulkWritableRegisterRange(XE_GPU_REG_DC_LUT_RW_INDEX, 4));
  EXPECT(!IsBulkWritableRegisterRange(uint32_t(RegisterFile::kRegisterCount) - 2, 3));
  EXPECT(!IsBulkWritableRegisterRange(0, UINT32_MAX));
  EXPECT(!IsBulkWritableRegisterRange(UINT32_MAX - 1, 3));
}

// The guest's big-endian values: special float bit patterns included, so equality is bitwise.
std::vector<uint32_t> GuestRegisterWords(uint32_t count, uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<uint32_t> words(count);
  const uint32_t specials[] = {FloatBits(0.0f), FloatBits(-0.0f), 0x7FC00000u, 0x7FC00001u, 0xFFC00000u,
                               FloatBits(std::numeric_limits<float>::infinity()), 0x00000001u, 0x80000000u};
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t value = i < std::size(specials) ? specials[i] : rng();
    words[i] = rex::byte_swap(value);
  }
  return words;
}

void TestBulkStoreEquivalence() {
  constexpr uint32_t kCount = 512 * 4;
  const std::vector<uint32_t> guest = GuestRegisterWords(kCount, 1);
  std::vector<uint32_t> individual(kCount + 8, 0xCDCDCDCDu);
  std::vector<uint32_t> bulk(kCount + 8, 0xCDCDCDCDu);
  std::vector<uint32_t> stored(kCount + 8, 0xCDCDCDCDu);
  for (uint32_t i = 0; i < kCount; ++i) {
    individual[4 + i] = rex::byte_swap(guest[i]);
  }
  rex::memory::copy_and_swap(bulk.data() + 4, guest.data(), kCount);
  EXPECT(StoreSwappedRegisters(stored.data() + 4, guest.data(), kCount));
  EXPECT(individual == bulk);
  EXPECT(individual == stored);
  EXPECT(stored[3] == 0xCDCDCDCDu && stored[4 + kCount] == 0xCDCDCDCDu);
  EXPECT(stored[4] == FloatBits(0.0f) && stored[5] == FloatBits(-0.0f) && stored[7] == 0x7FC00001u);
}

void TestUnchangedConstantWrites() {
  constexpr uint32_t kCount = 64;
  std::vector<uint32_t> guest = GuestRegisterWords(kCount, 2);
  std::vector<uint32_t> file(kCount + 2, 0);
  EXPECT(StoreSwappedRegisters(file.data() + 1, guest.data(), kCount));
  EXPECT(!StoreSwappedRegisters(file.data() + 1, guest.data(), kCount));
  // Partial rewrites of the same values are unchanged, of other values changed, and only their span is stored.
  EXPECT(!StoreSwappedRegisters(file.data() + 1 + 10, guest.data() + 10, 5));
  std::vector<uint32_t> before = file;
  std::vector<uint32_t> partial(guest.begin() + 20, guest.begin() + 24);
  partial[3] ^= rex::byte_swap(1u);
  EXPECT(StoreSwappedRegisters(file.data() + 1 + 20, partial.data(), 4));
  for (uint32_t i = 0; i < file.size(); ++i) {
    EXPECT(i == 1 + 23 ? file[i] != before[i] : file[i] == before[i]);
  }
  // Values comparing equal as floats are still different bits.
  uint32_t zero = FloatBits(0.0f);
  uint32_t negative_zero = rex::byte_swap(FloatBits(-0.0f));
  EXPECT(StoreSwappedRegisters(&zero, &negative_zero, 1));
  uint32_t nan = 0x7FC00000u;
  uint32_t other_nan = rex::byte_swap(0x7FC00001u);
  EXPECT(StoreSwappedRegisters(&nan, &other_nan, 1));
  uint32_t same_nan = rex::byte_swap(0x7FC00001u);
  EXPECT(!StoreSwappedRegisters(&nan, &same_nan, 1));
  EXPECT(!StoreSwappedRegisters(file.data(), guest.data(), 0));
}

bool ReferenceRangeUsage(const uint64_t* map, uint32_t first, uint32_t last) {
  for (uint32_t i = first; i <= last && first <= last; ++i) {
    if ((map[i >> 6] >> (i & 63)) & 1) {
      return true;
    }
  }
  return false;
}

void TestConstantUsageRanges() {
  uint64_t map[4] = {0, uint64_t(1) << 63, 0, 1};
  EXPECT(!RangeHasAnyConstantUsage(map, 0, 63));
  EXPECT(RangeHasAnyConstantUsage(map, 127, 127));
  EXPECT(RangeHasAnyConstantUsage(map, 100, 130));
  EXPECT(!RangeHasAnyConstantUsage(map, 128, 191));
  EXPECT(RangeHasAnyConstantUsage(map, 192, 192));
  EXPECT(!RangeHasAnyConstantUsage(map, 10, 9));
  std::mt19937 rng(3);
  uint32_t mismatches = 0;
  for (int round = 0; round < 2000; ++round) {
    uint64_t random_map[4];
    for (uint64_t& word : random_map) {
      word = (uint64_t(rng()) << 32 | rng()) & (uint64_t(rng()) << 32 | rng()) & (uint64_t(rng()) << 32 | rng());
    }
    uint32_t a = rng() % 256, b = rng() % 256;
    mismatches += RangeHasAnyConstantUsage(random_map, a, b) != ReferenceRangeUsage(random_map, a, b);
  }
  EXPECT(mismatches == 0);
}

uint8_t* CopyUsedFloatConstantsOneByOne(uint8_t* dest, const uint32_t* first_register, const uint64_t* bitmap) {
  for (uint32_t i = 0; i < 4; ++i) {
    uint64_t entry = bitmap[i];
    uint32_t index;
    while (rex::bit_scan_forward(entry, &index)) {
      entry &= ~(uint64_t(1) << index);
      std::memcpy(dest, first_register + (i << 8) + (index << 2), 4 * sizeof(float));
      dest += 4 * sizeof(float);
    }
  }
  return dest;
}

void TestFloatConstantRuns() {
  std::vector<uint32_t> registers = GuestRegisterWords(256 * 4, 4);
  std::mt19937 rng(5);
  uint32_t mismatches = 0;
  const uint64_t fixed[][4] = {{0, 0, 0, 0},
                               {~uint64_t(0), ~uint64_t(0), ~uint64_t(0), ~uint64_t(0)},
                               {0x5555555555555555ull, 0xAAAAAAAAAAAAAAAAull, 1, uint64_t(1) << 63},
                               {0xFFFFFFFF00000000ull, 0x00000000FFFFFFFFull, 0x8000000000000001ull, 0}};
  for (int round = 0; round < 1000; ++round) {
    uint64_t bitmap[4];
    if (round < int(std::size(fixed))) {
      std::memcpy(bitmap, fixed[round], sizeof(bitmap));
    } else {
      for (uint64_t& word : bitmap) {
        word = uint64_t(rng()) << 32 | rng();
        if (rng() & 1) {
          word &= uint64_t(rng()) << 32 | rng();
        }
      }
    }
    std::vector<uint8_t> runs(256 * 16 + 64, 0xEE), single(256 * 16 + 64, 0xEE);
    uint8_t* end_runs = CopyUsedFloatConstants(runs.data(), registers.data(), bitmap);
    uint8_t* end_single = CopyUsedFloatConstantsOneByOne(single.data(), registers.data(), bitmap);
    mismatches += (end_runs - runs.data()) != (end_single - single.data()) || runs != single;
  }
  EXPECT(mismatches == 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Bit scans.

void TestBitScans() {
  uint32_t index = 123;
  EXPECT(!rex::bit_scan_forward(uint32_t(0), &index));
  EXPECT(!rex::bit_scan_forward(uint64_t(0), &index));
  EXPECT(!rex::bit_scan_forward(int32_t(0), &index));
  EXPECT(!rex::bit_scan_forward(int64_t(0), &index));
  uint32_t wrong = 0;
  for (uint32_t bit = 0; bit < 64; ++bit) {
    if (bit < 32) {
      wrong += !rex::bit_scan_forward(uint32_t(1) << bit, &index) || index != bit;
      wrong += !rex::bit_scan_forward((~uint32_t(0)) << bit, &index) || index != bit;
    }
    wrong += !rex::bit_scan_forward(uint64_t(1) << bit, &index) || index != bit;
    wrong += !rex::bit_scan_forward((~uint64_t(0)) << bit, &index) || index != bit;
  }
  EXPECT(wrong == 0);
  EXPECT(rex::bit_scan_forward(int32_t(-1), &index) && index == 0);
  EXPECT(rex::bit_scan_forward(int64_t(INT64_MIN), &index) && index == 63);
  EXPECT(rex::tzcnt(uint64_t(0)) == 64 && rex::tzcnt(uint64_t(1) << 63) == 63);
  EXPECT(rex::lzcnt(uint32_t(0)) == 32 && rex::lzcnt(uint32_t(1)) == 31);
}

// ---------------------------------------------------------------------------------------------------------------------
// Shared memory page bits and EDRAM tile bits.

void TestBitmapWordMask() {
  EXPECT(BitmapWordMask(0, 0, 63) == UINT64_MAX);
  EXPECT(BitmapWordMask(0, 3, 3) == (uint64_t(1) << 3));
  EXPECT(BitmapWordMask(0, 60, 70) == (~uint64_t(0) << 60));
  EXPECT(BitmapWordMask(1, 60, 70) == 0x7F);
  EXPECT(BitmapWordMask(1, 60, 200) == UINT64_MAX);
  EXPECT(BitmapWordMask(3, 64, 255) == UINT64_MAX);
  EXPECT(BitmapWordMask(1, 127, 127) == (uint64_t(1) << 63));
}

void TestValidPages() {
  uint64_t valid[4] = {};
  // Ranges are whole pages: [first, last].
  valid[0] = ~uint64_t(0);
  valid[1] = 0xFF;
  EXPECT(AreBitmapBitsSetAcquire(valid, 0, 63));
  EXPECT(AreBitmapBitsSetAcquire(valid, 60, 71));
  EXPECT(!AreBitmapBitsSetAcquire(valid, 60, 72));
  EXPECT(!AreBitmapBitsSetAcquire(valid, 72, 72));
  // Invalidating a page clears exactly it: adjacent pages stay valid, a range touching it is no longer valid.
  ClearBitmapRangeRelease(valid, 64, 64);
  EXPECT(valid[1] == 0xFE && valid[0] == ~uint64_t(0));
  EXPECT(AreBitmapBitsSetAcquire(valid, 0, 63));
  EXPECT(AreBitmapBitsSetAcquire(valid, 65, 71));
  EXPECT(!AreBitmapBitsSetAcquire(valid, 63, 65));
  // A range across a word boundary clears both sides and nothing else.
  valid[0] = valid[1] = valid[2] = ~uint64_t(0);
  ClearBitmapRangeRelease(valid, 62, 129);
  EXPECT(valid[0] == (~uint64_t(0) >> 2) && valid[1] == 0 && valid[2] == (~uint64_t(0) << 2));
  EXPECT(AreBitmapBitsSetAcquire(valid, 0, 61) && AreBitmapBitsSetAcquire(valid, 130, 191));

  std::mt19937 rng(6);
  uint32_t mismatches = 0;
  for (int round = 0; round < 3000; ++round) {
    uint64_t bits[4], reference[4];
    for (int i = 0; i < 4; ++i) {
      bits[i] = reference[i] = uint64_t(rng()) << 32 | rng() | ((rng() & 1) ? ~uint64_t(0) : 0);
    }
    uint32_t a = rng() % 256, b = rng() % 256;
    uint32_t first = std::min(a, b), last = std::max(a, b);
    bool all_set = true;
    for (uint32_t i = first; i <= last; ++i) {
      all_set &= ((reference[i >> 6] >> (i & 63)) & 1) != 0;
    }
    mismatches += AreBitmapBitsSetAcquire(bits, first, last) != all_set;
    ClearBitmapRangeRelease(bits, first, last);
    for (uint32_t i = first; i <= last; ++i) {
      reference[i >> 6] &= ~(uint64_t(1) << (i & 63));
    }
    mismatches += std::memcmp(bits, reference, sizeof(bits)) != 0;
  }
  EXPECT(mismatches == 0);
}

// A guest thread invalidates pages under its lock while the command processor checks them without it: once the
// invalidation is published, the reader never reports the range valid again.
void TestConcurrentInvalidation() {
  constexpr uint32_t kWords = 64;
  std::vector<uint64_t> valid(kWords, ~uint64_t(0));
  std::atomic<bool> start{false};
  std::atomic<uint32_t> cleared_through{0};
  std::atomic<uint32_t> stale_after_clear{0};
  std::thread writer([&] {
    while (!start.load()) {
    }
    for (uint32_t page = 0; page < kWords * 64; page += 7) {
      ClearBitmapRangeRelease(valid.data(), page, page);
      cleared_through.store(page + 1, std::memory_order_release);
    }
  });
  std::thread reader([&] {
    while (!start.load()) {
    }
    for (int round = 0; round < 20000; ++round) {
      uint32_t through = cleared_through.load(std::memory_order_acquire);
      for (uint32_t page = 0; page + 7 <= through; page += 7) {
        if (AreBitmapBitsSetAcquire(valid.data(), page, page)) {
          stale_after_clear.fetch_add(1);
        }
      }
    }
  });
  start.store(true);
  writer.join();
  reader.join();
  EXPECT(stale_after_clear.load() == 0);
  uint32_t still_valid = 0;
  for (uint32_t page = 0; page < kWords * 64; ++page) {
    still_valid += (valid[page >> 6] >> (page & 63)) & 1;
  }
  EXPECT(still_valid == kWords * 64 - (kWords * 64 + 6) / 7);
}

void TestEdramDirtyTiles() {
  constexpr uint32_t kTiles = 2048;
  uint64_t dirty[kTiles / 64] = {};
  SetBitmapRangeWrapping(dirty, kTiles, 2040, 16, true);
  for (uint32_t tile = 0; tile < kTiles; ++tile) {
    bool expected = tile >= 2040 || tile < 8;
    if ((((dirty[tile >> 6] >> (tile & 63)) & 1) != 0) != expected) {
      EXPECT(false);
      break;
    }
  }
  // A dump of a partial tile span clears only that span.
  SetBitmapRangeWrapping(dirty, kTiles, 2044, 2, false);
  EXPECT(((dirty[2044 >> 6] >> (2044 & 63)) & 3) == 0 && ((dirty[2046 >> 6] >> (2046 & 63)) & 1) == 1);
  // Starts beyond the ring wrap, lengths beyond it cover it once.
  SetBitmapRangeWrapping(dirty, kTiles, kTiles + 5, 1, false);
  EXPECT(((dirty[0] >> 5) & 1) == 0);
  SetBitmapRangeWrapping(dirty, kTiles, 100, kTiles * 3, true);
  EXPECT(std::all_of(std::begin(dirty), std::end(dirty), [](uint64_t w) { return w == ~uint64_t(0); }));

  std::mt19937 rng(7);
  uint32_t mismatches = 0;
  for (int round = 0; round < 2000; ++round) {
    uint64_t bits[kTiles / 64];
    std::vector<bool> reference(kTiles);
    for (uint32_t i = 0; i < kTiles / 64; ++i) {
      bits[i] = uint64_t(rng()) << 32 | rng();
      for (uint32_t b = 0; b < 64; ++b) {
        reference[i * 64 + b] = (bits[i] >> b) & 1;
      }
    }
    uint32_t start = rng() % (kTiles * 2), length = rng() % (kTiles + 300);
    bool value = rng() & 1;
    SetBitmapRangeWrapping(bits, kTiles, start, length, value);
    for (uint32_t i = 0; i < std::min(length, kTiles); ++i) {
      reference[(start + i) & (kTiles - 1)] = value;
    }
    for (uint32_t tile = 0; tile < kTiles; ++tile) {
      mismatches += (((bits[tile >> 6] >> (tile & 63)) & 1) != 0) != reference[tile];
    }
  }
  EXPECT(mismatches == 0);
}

void TestStencilTileBits() {
  constexpr uint32_t kTiles = 2048;
  std::mt19937 rng(8);
  uint32_t mismatches = 0;
  for (int round = 0; round < 2000; ++round) {
    std::vector<uint8_t> bytes(kTiles), reference(kTiles);
    for (uint32_t i = 0; i < kTiles; ++i) {
      bytes[i] = reference[i] = (rng() % 5 == 0) ? uint8_t(rng()) : 0;
    }
    uint32_t start = rng() % (kTiles * 2), length = rng() % (kTiles + 300);
    uint8_t expected = 0;
    for (uint32_t i = 0; i < std::min(length, kTiles); ++i) {
      expected |= reference[(start + i) & (kTiles - 1)];
    }
    mismatches += OrBytesWrapping(bytes.data(), kTiles, start, length) != expected;
    uint8_t add = uint8_t(rng());
    OrIntoBytesWrapping(bytes.data(), kTiles, start, length, add);
    for (uint32_t i = 0; i < std::min(length, kTiles); ++i) {
      reference[(start + i) & (kTiles - 1)] |= add;
    }
    mismatches += bytes != reference;
  }
  EXPECT(mismatches == 0);
  // Depth-only overwrites do not drop the stencil bits already recorded for a region.
  std::vector<uint8_t> stencil(kTiles, 0);
  OrIntoBytesWrapping(stencil.data(), kTiles, 10, 4, 0x2);
  OrIntoBytesWrapping(stencil.data(), kTiles, 10, 4, 0x0);
  EXPECT(OrBytesWrapping(stencil.data(), kTiles, 10, 4) == 0x2);
  EXPECT(OrBytesWrapping(stencil.data(), kTiles, 14, 100) == 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Draw state memos.

void TestOwnershipMemo() {
  OwnershipClaimMemo<uint32_t, 5> memo;
  uint32_t keys[5] = {11, 22, 33};
  uint32_t starts[5] = {0, 100, 300};
  uint32_t lengths[5] = {100, 200, 50};
  EXPECT(!memo.Matches(1, 3, keys, starts, lengths));
  memo.Store(1, 3, keys, starts, lengths);
  EXPECT(memo.Matches(1, 3, keys, starts, lengths));
  // Any transfer, clear or recreated render target bumps the ownership generation.
  EXPECT(!memo.Matches(2, 3, keys, starts, lengths));
  EXPECT(!memo.Matches(1, 2, keys, starts, lengths));
  uint32_t other_keys[5] = {11, 22, 34};
  EXPECT(!memo.Matches(1, 3, other_keys, starts, lengths));
  uint32_t other_starts[5] = {0, 101, 300};
  EXPECT(!memo.Matches(1, 3, keys, other_starts, lengths));
  uint32_t other_lengths[5] = {100, 200, 51};
  EXPECT(!memo.Matches(1, 3, keys, starts, other_lengths));
  // A draw claiming nothing still has to match only a previous empty claim.
  memo.Store(4, 0, keys, starts, lengths);
  EXPECT(memo.Matches(4, 0, nullptr, nullptr, nullptr));
  EXPECT(!memo.Matches(4, 1, keys, starts, lengths));
  memo.Reset();
  EXPECT(!memo.Matches(4, 0, nullptr, nullptr, nullptr));
  memo.Store(5, 6, keys, starts, lengths);
  EXPECT(!memo.Matches(5, 6, keys, starts, lengths));
}

void TestSamplerMemo() {
  int shader_a = 0, shader_b = 0;
  SamplerMemo memo;
  EXPECT(!memo.Matches(nullptr, 0, 0));
  EXPECT(!memo.Matches(&shader_a, 0, 0));
  memo.Store(&shader_a, 7, -1);
  EXPECT(memo.Matches(&shader_a, 7, -1));
  EXPECT(!memo.Matches(&shader_b, 7, -1));
  EXPECT(!memo.Matches(&shader_a, 8, -1));
  EXPECT(!memo.Matches(&shader_a, 7, 4));
  memo.Store(nullptr, 7, -1);
  EXPECT(!memo.Matches(nullptr, 7, -1));
  memo.Store(&shader_b, 9, 0);
  memo.Reset();
  EXPECT(!memo.Matches(&shader_b, 9, 0));
}

// ---------------------------------------------------------------------------------------------------------------------
// Deferred resolve writeback, composed as RenderTargetCache composes it.

struct PendingResolve {
  uint32_t start;
  uint32_t length;
  uint64_t frame;
  int id;
  bool same_writes_as_next;
};

void TestGuestRangeOverlap() {
  EXPECT(GuestRangesOverlap(0x1000, 0x100, 0x10F0, 0x20));
  EXPECT(!GuestRangesOverlap(0x1000, 0x100, 0x1100, 0x20));
  EXPECT(!GuestRangesOverlap(0x1100, 0x20, 0x1000, 0x100));
  EXPECT(GuestRangesOverlap(0x1000, 0x1000, 0x1800, 0x10));
  EXPECT(!GuestRangesOverlap(0x1000, 0, 0x1000, 0x10));
  EXPECT(!GuestRangesOverlap(0x1000, 0x10, 0x1008, 0));
  // Virtual mirrors of physical memory are the same bytes.
  EXPECT(GuestRangesOverlap(0xA0001000, 0x100, 0x00001080, 0x10));
  EXPECT(GuestRangesOverlap(0x00001000, 0x100, 0xC0001080, 0x10));
}

void TestDeferredWriteback() {
  std::vector<PendingResolve> pending;
  std::vector<int> written;
  std::vector<int> released;
  uint64_t frame = 0;
  auto add = [&](PendingResolve resolve) {
    // PrepareResolveDestination: overlapping deferred resolves leave the list; the ones the new resolve rewrites
    // identically are dropped, the rest written first.
    TakePendingWritebacks(
        pending, [&](const PendingResolve& p) { return GuestRangesOverlap(p.start, p.length, resolve.start, resolve.length); },
        [&](const PendingResolve& p) {
          released.push_back(p.id);
          EXPECT(std::none_of(pending.begin(), pending.end(), [&](const PendingResolve& q) { return q.id == p.id; }));
          if (!p.same_writes_as_next) {
            written.push_back(p.id);
          }
        });
    resolve.frame = frame;
    pending.push_back(resolve);
  };
  auto consume = [&](uint32_t start, uint32_t length) {
    return TakePendingWritebacks(
        pending, [&](const PendingResolve& p) { return GuestRangesOverlap(p.start, p.length, start, length); },
        [&](const PendingResolve& p) {
          released.push_back(p.id);
          written.push_back(p.id);
        });
  };
  auto next_frame = [&] {
    ++frame;
    return TakePendingWritebacks(
        pending, [&](const PendingResolve& p) { return IsWritebackStale(p.frame, frame); },
        [&](const PendingResolve& p) {
          released.push_back(p.id);
          written.push_back(p.id);
        });
  };

  add({0x10000, 0x4000, 0, 1, false});
  add({0x20000, 0x4000, 0, 2, false});
  add({0x30000, 0x4000, 0, 3, true});
  EXPECT(pending.size() == 3 && written.empty());
  // The same resolve repeated: the old one is dropped without a writeback.
  add({0x30000, 0x4000, 0, 4, false});
  EXPECT(pending.size() == 3 && written.empty() && released == std::vector<int>{3});
  // A different resolve partly over a pending one writes the old one first.
  add({0x12000, 0x4000, 0, 5, false});
  EXPECT(written == std::vector<int>{1});
  // A CPU or GPU consumer of other memory materializes nothing; of the pending bytes, exactly the overlapping ones.
  EXPECT(consume(0x50000, 0x1000) == 0);
  EXPECT(consume(0x21000, 0x10) == 1 && written.back() == 2);
  EXPECT(consume(0x21000, 0x10) == 0);
  // Adjacent, not overlapping.
  EXPECT(consume(0x34000, 0x1000) == 0 && consume(0x2F000, 0x1000) == 0);
  // Pending entries never overlap each other, so the swap-remove order does not matter.
  for (size_t i = 0; i < pending.size(); ++i) {
    for (size_t j = i + 1; j < pending.size(); ++j) {
      EXPECT(!GuestRangesOverlap(pending[i].start, pending[i].length, pending[j].start, pending[j].length));
    }
  }
  // Kept through the next frame, written when not repeated by the one after.
  EXPECT(next_frame() == 0 && pending.size() == 2);
  add({0x60000, 0x100, 0, 6, false});
  EXPECT(next_frame() == 2 && pending.size() == 1 && pending[0].id == 6);
  EXPECT(next_frame() == 1 && pending.empty() && written.back() == 6);
  // Every taken entry released its texture once and every entry was released exactly once.
  std::set<int> unique(released.begin(), released.end());
  EXPECT(unique.size() == released.size() && released.size() == 6);
  EXPECT(!IsWritebackStale(5, 5) && !IsWritebackStale(5, 6) && IsWritebackStale(5, 7));
}

// ---------------------------------------------------------------------------------------------------------------------
// Asynchronous submission: the bounded queue the D3D12 submission thread drains, with fences and device loss.

struct Submission {
  uint64_t fence_value = 0;
  int allocator = -1;
};

void TestQueueOrderAndBound() {
  BoundedSubmissionQueue<Submission> queue(4);
  std::atomic<uint64_t> signaled{0};
  std::atomic<uint32_t> out_of_order{0};
  std::atomic<bool> slow{true};
  std::thread worker([&] {
    Submission job;
    while (queue.Pop(job)) {
      if (slow.load()) {
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
      if (job.fence_value != signaled.load() + 1) {
        out_of_order.fetch_add(1);
      }
      signaled.store(job.fence_value);
      queue.Finish();
    }
  });
  constexpr uint64_t kSubmissions = 300;
  for (uint64_t value = 1; value <= kSubmissions; ++value) {
    EXPECT(queue.Push({value, int(value % 3)}, [] { return false; }));
    if (value == 100) {
      slow.store(false);
    }
  }
  queue.Drain([] { return false; });
  EXPECT(signaled.load() == kSubmissions);
  EXPECT(queue.size() == 0 && queue.max_depth() <= queue.capacity());
  EXPECT(queue.max_depth() == queue.capacity());
  EXPECT(queue.pushed() == kSubmissions && queue.finished() == kSubmissions);
  EXPECT(out_of_order.load() == 0);
  queue.Stop();
  worker.join();
  EXPECT(!queue.Push({kSubmissions + 1, 0}, [] { return false; }));
}

void TestQueueStopDrainsPending() {
  BoundedSubmissionQueue<Submission> queue(16);
  std::vector<uint64_t> executed;
  std::atomic<bool> gate{false};
  for (uint64_t value = 1; value <= 10; ++value) {
    EXPECT(queue.Push({value, 0}, [] { return false; }));
  }
  std::thread worker([&] {
    while (!gate.load()) {
      std::this_thread::yield();
    }
    Submission job;
    while (queue.Pop(job)) {
      executed.push_back(job.fence_value);
      queue.Finish();
    }
  });
  queue.Stop();
  gate.store(true);
  worker.join();
  std::vector<uint64_t> expected(10);
  for (uint64_t i = 0; i < 10; ++i) {
    expected[i] = i + 1;
  }
  EXPECT(executed == expected);
  // Restart after the worker is joined, with an empty queue, as StartAsyncSubmission does.
  queue.Restart();
  EXPECT(queue.Push({11, 0}, [] { return false; }));
  std::thread second([&] {
    Submission job;
    while (queue.Pop(job)) {
      executed.push_back(job.fence_value);
      queue.Finish();
    }
  });
  queue.Drain([] { return false; });
  queue.Stop();
  second.join();
  EXPECT(executed.size() == 11 && executed.back() == 11);
  queue.Restart();
  queue.Stop();
  Submission none;
  EXPECT(!queue.Pop(none));
}

void TestQueueConcurrentProducers() {
  BoundedSubmissionQueue<Submission> queue(8);
  std::vector<std::atomic<uint32_t>> seen(4 * 500);
  std::thread worker([&] {
    Submission job;
    while (queue.Pop(job)) {
      seen[job.fence_value].fetch_add(1);
      queue.Finish();
    }
  });
  std::vector<std::thread> producers;
  for (int p = 0; p < 4; ++p) {
    producers.emplace_back([&, p] {
      for (uint64_t i = 0; i < 500; ++i) {
        queue.Push({uint64_t(p) * 500 + i, p}, [] { return false; });
      }
    });
  }
  for (std::thread& producer : producers) {
    producer.join();
  }
  queue.Drain([] { return false; });
  queue.Stop();
  worker.join();
  uint32_t lost_or_duplicated = 0;
  for (auto& count : seen) {
    lost_or_duplicated += count.load() != 1;
  }
  EXPECT(lost_or_duplicated == 0);
  EXPECT(queue.max_depth() <= 8);
}

// Command allocators are reused only after the fence of the submission that used them completed; a failed wait is not
// a completion.
void TestAllocatorRetirement() {
  struct Allocator {
    uint64_t last_usage_submission = 0;
  };
  std::vector<Allocator> allocators(3);
  uint64_t completed = 0;
  auto reusable = [&](const Allocator& allocator) { return allocator.last_usage_submission <= completed; };
  allocators[0].last_usage_submission = 1;
  allocators[1].last_usage_submission = 2;
  EXPECT(!reusable(allocators[0]) && reusable(allocators[2]));

  FenceSlice slices[] = {FenceSlice::kTimedOut, FenceSlice::kSignaled};
  size_t next = 0;
  EXPECT(AwaitFence([&] { return slices[next++]; }, [] { return false; }) == FenceWait::kCompleted);
  completed = 1;
  EXPECT(reusable(allocators[0]) && !reusable(allocators[1]));

  bool failed_wait = AwaitFence([] { return FenceSlice::kFailed; }, [] { return false; }) == FenceWait::kFailed;
  EXPECT(failed_wait);
  EXPECT(!reusable(allocators[1]));
}

// Device loss: producers blocked on a full queue and the swap's drain return, the worker still takes every job without
// executing it, waits stop before a fence that can no longer complete, and the first fault keeps its owner.
void TestDeviceLossReleasesSubmission() {
  GpuDeviceLossMonitor& monitor = GpuDeviceLossMonitor::Global();
  EXPECT(!monitor.IsLost());
  BoundedSubmissionQueue<Submission> queue(2);
  std::atomic<bool> worker_blocked{true};
  std::atomic<uint32_t> executed{0};
  std::atomic<uint32_t> skipped{0};
  std::thread worker([&] {
    Submission job;
    while (queue.Pop(job)) {
      while (worker_blocked.load()) {
        std::this_thread::yield();
      }
      (monitor.IsLost() ? skipped : executed).fetch_add(1);
      queue.Finish();
    }
  });
  auto lost = [&] { return monitor.IsLost(); };
  EXPECT(queue.Push({1, 0}, lost));
  EXPECT(queue.Push({2, 0}, lost));
  EXPECT(queue.Push({3, 0}, lost));
  std::atomic<int> refused{-1};
  std::thread producer([&] { refused.store(queue.Push({4, 0}, lost) ? 0 : 1); });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT(refused.load() == -1);

  std::atomic<int> winners{0};
  std::vector<std::thread> reporters;
  for (int i = 0; i < 4; ++i) {
    reporters.emplace_back([&] {
      winners += monitor.ReportFatal(GpuBackend::kD3D12, GpuFaultOperation::kFenceSignal, "gpu_performance_tests",
                                     gpu_codes::kDxgiErrorDeviceRemoved, gpu_codes::kDxgiErrorDeviceRemoved,
                                     [](const GpuFaultRecord&) {}, [](const GpuFaultRecord&) {}, true);
    });
  }
  for (std::thread& reporter : reporters) {
    reporter.join();
  }
  queue.WakeWaiters();
  producer.join();
  EXPECT(winners.load() == 1 && monitor.IsLost());
  EXPECT(refused.load() == 1);
  queue.Drain(lost);
  EXPECT(AwaitFence([] { return FenceSlice::kTimedOut; }, lost) == FenceWait::kDeviceLost);
  worker_blocked.store(false);
  queue.Stop();
  worker.join();
  EXPECT(executed.load() + skipped.load() == 3 && skipped.load() >= 2);
  EXPECT(monitor.record().operation == GpuFaultOperation::kFenceSignal);
  EXPECT(!queue.Push({5, 0}, lost));
}

// ---------------------------------------------------------------------------------------------------------------------
// Configuration: the cvars of the loaded GPU plugin keep their defaults, and every source still applies.

std::filesystem::path ExecutableFolder() {
#if defined(_WIN32)
  wchar_t path[32768];
  DWORD length = GetModuleFileNameW(nullptr, path, 32768);
  return std::filesystem::path(std::wstring(path, length)).parent_path();
#else
  return std::filesystem::canonical("/proc/self/exe").parent_path();
#endif
}

void SetProcessEnvironment(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value ? value : "");
#else
  if (value) {
    setenv(name, value, 1);
  } else {
    unsetenv(name);
  }
#endif
}

struct CvarDefault {
  const char* name;
  const char* value;
};

void TestConfiguration() {
  // The plugin built with the runtime the test links: rexruntimerd.dll -> rexgpu-xenosrd.dll.
  std::string plugin_file = IM2_RUNTIME_FILE;
  const size_t runtime_name = plugin_file.find("rexruntime");
  EXPECT(runtime_name != std::string::npos);
  if (runtime_name == std::string::npos) {
    return;
  }
  plugin_file.replace(runtime_name, std::strlen("rexruntime"), "rexgpu-xenos");
  rex::platform::DynamicLibrary plugin;
  const bool loaded = plugin.Load(ExecutableFolder() / plugin_file, rex::platform::SymbolResolution::kImmediate);
  EXPECT(loaded);
  if (!loaded) {
    std::printf("  cannot load %s\n", plugin_file.c_str());
    return;
  }
  const CvarDefault defaults[] = {{"execute_unclipped_draw_vs_on_cpu", "true"},
                                  {"clear_memory_page_state", "false"},
                                  {"gpu_draw_state_memo", "true"},
                                  {"resolve_copy_into_textures", "true"},
                                  {"resolve_defer_writeback", "true"},
                                  {"direct_host_resolve", "true"},
#if defined(_WIN32)
                                  {"d3d12_async_submission", "true"},
                                  {"d3d12_async_submission_draws", "2000"},
                                  {"gpu_skip_unchanged_constant_writes", "true"},
                                  {"im2_d3d12_sampler_memo", "true"},
                                  {"im2_d3d12_transfer_short_circuit", "true"},
#endif
                                  {"gpu_invalidation_expand_pages", nullptr}};
  for (const CvarDefault& cvar : defaults) {
    const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(cvar.name);
    if (!cvar.value) {
      EXPECT(info == nullptr);
      continue;
    }
    EXPECT(info != nullptr);
    if (!info) {
      std::printf("  missing cvar %s\n", cvar.name);
      continue;
    }
    EXPECT(info->default_value == cvar.value);
    EXPECT(rex::cvar::GetFlagByName(cvar.name) == cvar.value);
    EXPECT(rex::cvar::GetFlagSource(cvar.name) == rex::cvar::Source::kDefault);
  }

  isolation::IsolatedTempDir temp("im2-gpu-performance");
  EXPECT(temp.ok());
  const std::filesystem::path config = temp.path() / "player.toml";
  {
    std::ofstream out(config);
    out << "# settings written by an older launcher\n"
           "gpu_draw_state_memo = false\n"
           "resolve_copy_into_textures = false\n"
           "clear_memory_page_state = false\n"
           "im2_removed_option = true\n";
  }
  rex::cvar::LoadConfig(config);
  EXPECT(!rex::cvar::Query<bool>("gpu_draw_state_memo"));
  EXPECT(!rex::cvar::Query<bool>("resolve_copy_into_textures"));
  EXPECT(rex::cvar::GetFlagSource("gpu_draw_state_memo") == rex::cvar::Source::kConfig);
  EXPECT(rex::cvar::Query<bool>("execute_unclipped_draw_vs_on_cpu"));

  SetProcessEnvironment("REX_CLEAR_MEMORY_PAGE_STATE", "true");
  rex::cvar::ApplyEnvironment();
  SetProcessEnvironment("REX_CLEAR_MEMORY_PAGE_STATE", nullptr);
  EXPECT(rex::cvar::Query<bool>("clear_memory_page_state"));
  EXPECT(rex::cvar::GetFlagSource("clear_memory_page_state") == rex::cvar::Source::kEnvironment);

  EXPECT(rex::cvar::SetFlagFromCommandLine("gpu_draw_state_memo", "true"));
  rex::cvar::LoadConfig(config);
  EXPECT(rex::cvar::Query<bool>("gpu_draw_state_memo"));
  EXPECT(rex::cvar::GetFlagSource("gpu_draw_state_memo") == rex::cvar::Source::kCommandLine);

  EXPECT(rex::cvar::SetFlagByName("gpu_draw_state_memo", "false"));
  EXPECT(!rex::cvar::Query<bool>("gpu_draw_state_memo"));
  EXPECT(rex::cvar::SetFlagByName("gpu_draw_state_memo", "true"));
  EXPECT(rex::cvar::Query<bool>("gpu_draw_state_memo"));
  for (const CvarDefault& cvar : defaults) {
    if (cvar.value) {
      rex::cvar::ResetToDefault(cvar.name);
      EXPECT(rex::cvar::GetFlagByName(cvar.name) == cvar.value);
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// The patch series puts the helpers in the production paths, and the Vulkan residency cache is gone.

void TestProductionWiring() {
  const std::filesystem::path patches(IM2_PATCH_DIR);
  const std::string helpers = ReadText(patches / "0172-gpu-performance-helpers.patch");
  const std::string d3d12 = ReadText(patches / "0174-d3d12-gpu-performance-helpers.windows.patch");
  const std::string vulkan_windows = ReadText(patches / "0173-vulkan-per-draw-vertex-buffer-residency.windows.patch");
  const std::string vulkan_linux = ReadText(patches / "0175-vulkan-per-draw-vertex-buffer-residency.linux.patch");
  const std::string inventory = ReadText(patches / "patches.txt");
  EXPECT(Has(helpers, "+#include <rex/graphics/register_write_ranges.h>"));
  EXPECT(Has(helpers, "+inline bool AreBitmapBitsSetAcquire(const uint64_t* words, uint32_t first, uint32_t last) {"));
  EXPECT(Has(helpers, "+    if (!AreBitmapBitsSetAcquire(system_page_flags_valid_.data(), start >> page_size_log2_,"));
  EXPECT(Has(helpers, "+  ClearBitmapRangeRelease(system_page_flags_valid_.data(), page_first, page_last);"));
  EXPECT(Has(helpers, "+  SetBitmapRangeWrapping(edram_dirty_tiles_, xenos::kEdramTileCount"));
  EXPECT(Has(helpers, "+      ownership_memo_.Matches(ownership_generation_, edram_bases_sorted_count"));
  EXPECT(Has(helpers, "+    ownership_memo_.Store(ownership_generation_, edram_bases_sorted_count"));
  EXPECT(Has(helpers, "+        return IsWritebackStale(resolve.frame, deferred_resolve_frame_);"));
  EXPECT(Has(d3d12, "+  BoundedSubmissionQueue<AsyncSubmission> async_submission_queue_{kMaxQueuedAsyncSubmissions};"));
  EXPECT(Has(d3d12, "+  while (async_submission_queue_.Pop(job)) {"));
  EXPECT(Has(d3d12, "+  async_submission_queue_.Drain([this]() { return IsDeviceLost(); });"));
  EXPECT(Has(d3d12, "+  async_submission_queue_.WakeWaiters();"));
  EXPECT(Has(d3d12, "sampler_memo_vertex_.Matches(vertex_shader, fetch_constants_generation_"));
  EXPECT(Has(d3d12, "+      return OrBytesWrapping(stencil_tile_bits_, xenos::kEdramTileCount"));
  EXPECT(Has(d3d12, "-bool StoreSwappedRegisters("));
  for (const std::string* vulkan : {&vulkan_windows, &vulkan_linux}) {
    EXPECT(Has(*vulkan, "-      if (state.address == vfetch_constant.address && state.size == vfetch_constant.size) {"));
    EXPECT(Has(*vulkan, "+  uint64_t vertex_buffers_resident[2] = {};"));
    EXPECT(Has(*vulkan, "-  uint64_t vertex_buffers_in_sync_[2] = {};"));
  }
  EXPECT(Has(inventory, "0172-gpu-performance-helpers.patch"));
  EXPECT(Has(inventory, "0173-vulkan-per-draw-vertex-buffer-residency.windows.patch"));
  EXPECT(Has(inventory, "0174-d3d12-gpu-performance-helpers.windows.patch"));
  EXPECT(Has(inventory, "0175-vulkan-per-draw-vertex-buffer-residency.linux.patch"));
  EXPECT(Has(ReadText(patches / "0052-gpu-plugin-thinlto.windows.patch"), "lldlto"));

  const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string d3d12_source = ReadText(sdk / "src/graphics/d3d12/command_processor.cpp");
  const std::string vulkan_source = ReadText(sdk / "src/graphics/vulkan/command_processor.cpp");
  const std::string command_processor = ReadText(sdk / "src/graphics/command_processor.cpp");
  EXPECT(!d3d12_source.empty() && !vulkan_source.empty() && !command_processor.empty());
  EXPECT(Has(command_processor, "if (!write_one_reg && IsBulkWritableRegisterRange(base_index, count)) {"));
  EXPECT(Has(command_processor, "IsSideEffectFreeRegisterRange(start_index, start_index + num_registers - 1)"));
  EXPECT(!Has(command_processor, "bool IsBulkWritableRegisterRange("));
  EXPECT(Has(d3d12_source, "RangeHasAnyConstantUsage("));
  EXPECT(Has(d3d12_source, "CopyUsedFloatConstants("));
  for (const std::string* source : {&d3d12_source, &vulkan_source}) {
    EXPECT(!Has(*source, "state.address == vfetch_constant.address"));
    EXPECT(Has(*source, "vertex_buffers_resident[vfetch_index >> 6] |= vfetch_bit;"));
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Microbenchmarks of the helpers against the loops they replaced. Informational: no pass threshold.

double ProcessCpuMs() {
#if defined(_WIN32)
  FILETIME creation, exit, kernel, user;
  GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user);
  auto ms = [](FILETIME t) { return double(uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime) / 1e4; };
  return ms(kernel) + ms(user);
#else
  timespec ts;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
  return double(ts.tv_sec) * 1e3 + double(ts.tv_nsec) / 1e6;
#endif
}

volatile uint64_t g_sink = 0;

// Repeats batches for at least 50 ms of wall time: process CPU time has a resolution of about 15.6 ms on Windows.
template <typename Body>
void Bench(const char* name, uint32_t batch, Body&& body) {
  auto wall_start = std::chrono::steady_clock::now();
  double cpu_start = ProcessCpuMs();
  uint64_t sum = 0;
  uint64_t iterations = 0;
  double wall = 0.0;
  do {
    for (uint32_t i = 0; i < batch; ++i) {
      sum += body(uint32_t(iterations + i));
    }
    iterations += batch;
    wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall_start).count();
  } while (wall < 50.0);
  double cpu = ProcessCpuMs() - cpu_start;
  g_sink = g_sink + sum;
  std::printf("  bench %-46s %9.1f ns/op  wall %6.1f ms  cpu %6.1f ms  (%llu ops)\n", name,
              wall * 1e6 / double(iterations), wall, cpu, static_cast<unsigned long long>(iterations));
}

void RunMicrobenchmarks() {
  constexpr uint32_t kRegisters = 512 * 4;
  const std::vector<uint32_t> guest = GuestRegisterWords(kRegisters, 9);
  std::vector<uint32_t> file(kRegisters, 0);
  Bench("register block store, copy_and_swap (2048 regs)", 2000, [&](uint32_t) {
    rex::memory::copy_and_swap(file.data(), guest.data(), kRegisters);
    return uint64_t(file[7]);
  });
  Bench("unchanged constants, branchy compare", 2000, [&](uint32_t) {
    bool changed = false;
    for (uint32_t i = 0; i < kRegisters; ++i) {
      uint32_t value = rex::byte_swap(guest[i]);
      if (file[i] != value) {
        changed = true;
        file[i] = value;
      }
    }
    return uint64_t(changed);
  });
  Bench("unchanged constants, StoreSwappedRegisters", 2000, [&](uint32_t) {
    return uint64_t(StoreSwappedRegisters(file.data(), guest.data(), kRegisters));
  });

  std::vector<uint32_t> registers = GuestRegisterWords(256 * 4, 10);
  std::vector<uint8_t> buffer(256 * 16);
  uint64_t bitmap[4] = {0x00FFFF00FFFF00FFull, 0xFFFFFFFF00000000ull, 0x0F0F0F0F0F0F0F0Full, 0x3FFull};
  Bench("used float constants, one per bit scan", 20000, [&](uint32_t) {
    return uint64_t(CopyUsedFloatConstantsOneByOne(buffer.data(), registers.data(), bitmap) - buffer.data());
  });
  Bench("used float constants, CopyUsedFloatConstants", 20000, [&](uint32_t) {
    return uint64_t(CopyUsedFloatConstants(buffer.data(), registers.data(), bitmap) - buffer.data());
  });

  std::vector<uint64_t> valid(8192, ~uint64_t(0));
  Bench("page validity, page at a time (4096 pages)", 20000, [&](uint32_t i) {
    uint32_t first = (i * 64) & 0x3FFFF;
    bool all = true;
    for (uint32_t page = first; page < first + 4096; ++page) {
      all &= (valid[page >> 6] >> (page & 63)) & 1;
    }
    return uint64_t(all);
  });
  Bench("page validity, AreBitmapBitsSetAcquire", 20000, [&](uint32_t i) {
    uint32_t first = (i * 64) & 0x3FFFF;
    return uint64_t(AreBitmapBitsSetAcquire(valid.data(), first, first + 4095));
  });

  uint64_t dirty[2048 / 64] = {};
  Bench("EDRAM dirty tiles, tile at a time (600 tiles)", 200000, [&](uint32_t i) {
    uint32_t start = (i * 37) & 2047;
    for (uint32_t t = 0; t < 600; ++t) {
      uint32_t tile = (start + t) & 2047;
      dirty[tile >> 6] |= uint64_t(1) << (tile & 63);
    }
    return dirty[i & 31];
  });
  Bench("EDRAM dirty tiles, SetBitmapRangeWrapping", 200000, [&](uint32_t i) {
    SetBitmapRangeWrapping(dirty, 2048, (i * 37) & 2047, 600, true);
    return dirty[i & 31];
  });

  std::vector<uint8_t> stencil(2048, 0);
  stencil[1500] = 1;
  Bench("stencil tile bits, modulo loop (600 tiles)", 200000, [&](uint32_t i) {
    uint8_t bits = 0;
    uint32_t start = (i * 37) & 2047;
    for (uint32_t t = 0; t < 600; ++t) {
      bits |= stencil[(start + t) & 2047];
    }
    return uint64_t(bits);
  });
  Bench("stencil tile bits, OrBytesWrapping", 200000, [&](uint32_t i) {
    return uint64_t(OrBytesWrapping(stencil.data(), 2048, (i * 37) & 2047, 600));
  });

  BoundedSubmissionQueue<Submission> queue(16);
  std::thread worker([&] {
    Submission job;
    while (queue.Pop(job)) {
      queue.Finish();
    }
  });
  Bench("submission queue push to finished (2 threads)", 20000, [&](uint32_t i) {
    queue.Push({uint64_t(i) + 1, 0}, [] { return false; });
    return uint64_t(1);
  });
  queue.Drain([] { return false; });
  queue.Stop();
  worker.join();
  std::printf("  bench submission queue max depth %zu of %zu\n", queue.max_depth(), queue.capacity());
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"side-effect-free register ranges", TestSideEffectFreeRanges},
                          {"bulk register writes", TestBulkWritableRanges},
                          {"bulk store equals individual writes", TestBulkStoreEquivalence},
                          {"unchanged constant writes", TestUnchangedConstantWrites},
                          {"constant usage ranges", TestConstantUsageRanges},
                          {"float constant runs", TestFloatConstantRuns},
                          {"bit scans", TestBitScans},
                          {"bitmap word masks", TestBitmapWordMask},
                          {"shared memory valid pages", TestValidPages},
                          {"concurrent invalidation", TestConcurrentInvalidation},
                          {"EDRAM dirty tiles", TestEdramDirtyTiles},
                          {"stencil tile bits", TestStencilTileBits},
                          {"render target ownership memo", TestOwnershipMemo},
                          {"sampler memo", TestSamplerMemo},
                          {"guest range overlap", TestGuestRangeOverlap},
                          {"deferred resolve writeback", TestDeferredWriteback},
                          {"submission order and bound", TestQueueOrderAndBound},
                          {"submission stop and restart", TestQueueStopDrainsPending},
                          {"concurrent producers", TestQueueConcurrentProducers},
                          {"allocator retirement and fences", TestAllocatorRetirement},
                          {"configuration defaults and sources", TestConfiguration},
                          {"production wiring", TestProductionWiring},
                          {"device loss releases submission", TestDeviceLossReleasesSubmission}};
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run();
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
  RunMicrobenchmarks();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
