// GPU performance tests against the v0.13.1 GPU plugins: the bulk register store, the bit helpers the caches use, and
// the performance paths the SDK now implements itself (bounded asynchronous submission, constant write skipping,
// sampler memo, deferred resolve writeback, per-draw vertex residency), checked against the patched sources and their
// settings. Headless: no device, window or audio.

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <rex/bit.h>
#include <rex/memory/endian.h>

#include "setting_access.h"

namespace {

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

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool Has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

std::string Between(const std::string& text, const char* from, const char* to) {
  const size_t a = text.find(from);
  if (a == std::string::npos) {
    return {};
  }
  const size_t b = text.find(to, a + 1);
  return b == std::string::npos ? std::string() : text.substr(a, b - a);
}

const std::filesystem::path& Sdk() {
  static const std::filesystem::path sdk(IM2_SDK_SOURCE_DIR);
  return sdk;
}

// The bulk register store reads guest words and swaps them; it must equal storing one register at a time.
void TestBulkStoreEquivalence() {
  constexpr size_t kCount = 1031;
  std::mt19937 random(0x1A2B3C4D);
  std::vector<uint32_t> guest(kCount);
  for (uint32_t& word : guest) {
    word = random();
  }
  std::vector<uint32_t> bulk(kCount + 8, 0xCCCCCCCCu);
  std::vector<uint32_t> individual(kCount + 8, 0xCCCCCCCCu);
  rex::memory::copy_and_swap_32_aligned(bulk.data() + 4, guest.data(), kCount);
  for (size_t i = 0; i < kCount; ++i) {
    individual[4 + i] = std::byteswap(guest[i]);
  }
  EXPECT(bulk == individual);
  EXPECT(bulk[3] == 0xCCCCCCCCu && bulk[4 + kCount] == 0xCCCCCCCCu);

  std::vector<uint32_t> templated(kCount + 8, 0xCCCCCCCCu);
  rex::memory::copy_and_swap(templated.data() + 4, guest.data(), kCount);
  EXPECT(templated == individual);

  // A store that changes nothing is detected by the XOR accumulation the constant skip uses.
  uint32_t difference = 0;
  for (size_t i = 0; i < kCount; ++i) {
    difference |= bulk[4 + i] ^ std::byteswap(guest[i]);
  }
  EXPECT(difference == 0);
  bulk[4 + 77] ^= 1;
  difference = 0;
  for (size_t i = 0; i < kCount; ++i) {
    difference |= bulk[4 + i] ^ std::byteswap(guest[i]);
  }
  EXPECT(difference != 0);
}

void TestBitScans() {
  EXPECT(rex::tzcnt(uint64_t(0)) == 64 && rex::tzcnt(uint64_t(1) << 63) == 63);
  EXPECT(rex::lzcnt(uint32_t(0)) == 32 && rex::lzcnt(uint32_t(1)) == 31);
  EXPECT(rex::tzcnt(uint32_t(0)) == 32 && rex::lzcnt(uint64_t(0)) == 64);
  int wrong = 0;
  for (uint32_t bit = 0; bit < 32; ++bit) {
    wrong += rex::tzcnt(uint32_t(1) << bit) != bit;
    wrong += rex::tzcnt((~uint32_t(0)) << bit) != bit;
    wrong += rex::lzcnt(uint32_t(1) << bit) != 31 - bit;
  }
  for (uint32_t bit = 0; bit < 64; ++bit) {
    wrong += rex::tzcnt(uint64_t(1) << bit) != bit;
    wrong += rex::lzcnt(uint64_t(1) << bit) != 63 - bit;
  }
  EXPECT(wrong == 0);
}

// An empty range overlaps nothing (patch 0172), and the 29-bit physical masks make the views of a page agree.
void TestGuestRangeOverlap() {
  const std::string patch = ReadText(std::filesystem::path(IM2_PATCH_DIR) / "0172-gpu-performance-helpers.patch");
  EXPECT(Has(patch, "+  return length_a && length_b && start_a < start_b + length_b && start_b < start_a + length_a;"));
  const std::string cache = ReadText(Sdk() / "src/gpu/xenos/pipeline/render_target/cache.cpp");
  EXPECT(Has(cache, "return length_a && length_b && start_a < start_b + length_b && start_b < start_a + length_a;"));
  EXPECT(Has(cache, "start_a &= 0x1FFFFFFF;\n  start_b &= 0x1FFFFFFF;"));
  auto overlap = [](uint32_t start_a, uint32_t length_a, uint32_t start_b, uint32_t length_b) {
    start_a &= 0x1FFFFFFF;
    start_b &= 0x1FFFFFFF;
    return length_a && length_b && start_a < start_b + length_b && start_b < start_a + length_a;
  };
  EXPECT(!overlap(0x1000, 0, 0x1000, 0x100) && !overlap(0x1000, 0x100, 0x1000, 0));
  EXPECT(overlap(0x1000, 0x100, 0x10FF, 0x100) && !overlap(0x1000, 0x100, 0x1100, 0x100));
  EXPECT(overlap(0xA0001000, 0x100, 0x00001080, 0x10));
}

// The register file takes a bulk copy only when no register in the range has a write side effect.
void TestRegisterWrites() {
  const std::string command = ReadText(Sdk() / "src/gpu/xenos/command_processor.cpp");
  const std::string range = Between(command, "bool IsSideEffectFreeRegisterRange(", "}  // namespace");
  EXPECT(!range.empty());
  for (const char* excluded : {"SHADER_CONSTANT_000_X", "SHADER_CONSTANT_LOOP_31", "SCRATCH_REG0", "SCRATCH_REG7",
                               "COHER_STATUS_HOST", "DC_LUT_RW_INDEX", "DC_LUT_30_COLOR"}) {
    EXPECT(Has(range, excluded));
  }
  EXPECT(Has(range, "last_index < xenos::RegisterFile::kRegisterCount"));
  const std::string bulk = Between(command, "void CommandProcessor::WriteRegistersFromMem(", "\n}\n");
  EXPECT(Has(bulk, "IsSideEffectFreeRegisterRange(start_index, start_index + num_registers - 1)"));
  EXPECT(Has(bulk, "memory::copy_and_swap(register_file_->values + start_index, base, num_registers);"));
  EXPECT(Has(bulk, "WriteRegister(start_index + i, data);"));

  const std::string d3d12 = ReadText(Sdk() / "src/gpu/xenos/d3d12/command_processor.cpp");
  EXPECT(Has(d3d12, "bool StoreSwappedRegisters("));
  EXPECT(Has(d3d12, "u8* CopyUsedFloatConstants("));
  EXPECT(Has(d3d12, "GetXenosSettings().gpu_skip_unchanged_constant_writes.Get()"));
}

// Asynchronous submission is bounded: EndSubmission waits once 16 are queued and device loss releases every waiter
// (patch 0174).
void TestAsyncSubmissionBound() {
  const std::filesystem::path patches(IM2_PATCH_DIR);
  const std::string patch = ReadText(patches / "0174-d3d12-gpu-performance-helpers.windows.patch");
  EXPECT(Has(patch, "+  static constexpr size_t kMaxQueuedAsyncSubmissions = 16;"));
  EXPECT(Has(patch, "+    async_submission_idle_cv_.notify_all();"));
  const std::string source = ReadText(Sdk() / "src/gpu/xenos/d3d12/command_processor.cpp");
  const std::string header = ReadText(Sdk() / "src/gpu/xenos/d3d12/command_processor.h");
  EXPECT(Has(header, "static constexpr size_t kMaxQueuedAsyncSubmissions = 16;"));
  const std::string enqueue = Between(source, "void D3D12CommandProcessor::EnqueueAsyncSubmission(", "\n}\n");
  EXPECT(Has(enqueue, "async_submission_idle_cv_.wait(lock, [this]() {"));
  EXPECT(Has(enqueue, "async_submission_queue_.size() < kMaxQueuedAsyncSubmissions || IsDeviceLost()"));
  EXPECT(Has(enqueue, "if (async_submission_stop_ || async_submission_queue_.size() >= kMaxQueuedAsyncSubmissions) {\n      return;"));
  EXPECT(enqueue.find("async_submission_idle_cv_.wait") < enqueue.find("async_submission_queue_.push_back"));
  const std::string worker = Between(source, "void D3D12CommandProcessor::AsyncSubmissionThread() {", "\n}\n");
  EXPECT(Has(worker, "async_submission_busy_ = true;"));
  EXPECT(Has(worker, "async_submission_idle_cv_.notify_all();"));
  EXPECT(Has(worker, "if (!IsDeviceLost()) {"));
  EXPECT(Has(source, "async_submission_queue_.empty() && !async_submission_busy_"));
}

// The render target and texture caches keep their memos and the deferred resolve writeback.
void TestCacheWiring() {
  const std::string cache = ReadText(Sdk() / "src/gpu/xenos/pipeline/render_target/cache.cpp");
  EXPECT(Has(cache, "settings_.resolve_defer_writeback.Get()"));
  EXPECT(Has(cache, "deferred_resolves_.clear();"));
  EXPECT(Has(cache, "SetHoldsDeferredResolve("));
  const std::string header = ReadText(Sdk() / "src/gpu/xenos/pipeline/render_target/cache.h");
  EXPECT(Has(header, "gpu_draw_state_memo") || Has(cache, "gpu_draw_state_memo"));
  const std::string d3d12 = ReadText(Sdk() / "src/gpu/xenos/d3d12/command_processor.cpp");
  EXPECT(Has(d3d12, "GetD3D12Settings().sampler_memo.Get()"));
  EXPECT(Has(d3d12, "sampler_memo_shader_vertex_ == vertex_shader"));
  EXPECT(Has(d3d12, "sampler_memo_fetch_generation_vertex_ == fetch_constants_generation_"));
  const std::string transfers = ReadText(Sdk() / "src/gpu/xenos/d3d12/render_target_cache.cpp");
  EXPECT(Has(transfers, "transfer_short_circuit"));
}

// Vertex buffer residency is per draw (patches 0173 and 0175): the address and size cache that survived draws is gone.
void TestVertexResidency() {
  const std::filesystem::path patches(IM2_PATCH_DIR);
  const std::string inventory = ReadText(patches / "patches.txt");
  for (const char* name : {"0173-vulkan-per-draw-vertex-buffer-residency.windows.patch",
                           "0175-vulkan-per-draw-vertex-buffer-residency.linux.patch"}) {
    const std::string patch = ReadText(patches / name);
    EXPECT(Has(inventory, name));
    EXPECT(Has(patch, "+  u64 vertex_buffers_resident[2] = {};"));
    EXPECT(Has(patch, "-      if (vertex_buffers_in_sync_[vfetch_index >> 6] & vfetch_bit) {"));
    EXPECT(Has(patch, "+      vertex_buffers_resident[vfetch_index >> 6] |= vfetch_bit;"));
    EXPECT(Has(patch, "-    InvalidateVertexBufferResidencyRange(first_fetch_dword / 2, last_fetch_dword / 2);"));
  }
  const std::string vulkan = ReadText(Sdk() / "src/gpu/xenos/vulkan/command_processor.cpp");
  EXPECT(Has(vulkan, "u64 vertex_buffers_resident[2] = {};"));
  EXPECT(Has(vulkan, "vertex_buffers_resident[vfetch_index >> 6] |= vfetch_bit;"));
  EXPECT(!Has(vulkan, "state.address == vfetch_constant.address"));
  EXPECT(!Has(vulkan, "InvalidateVertexBufferResidency"));
  EXPECT(!Has(vulkan, "vertex_buffers_in_sync_"));
}

// The defaults of the performance settings in the patched plugin sources, and the retired names that reach them.
void TestConfiguration() {
  const std::string xenos = ReadText(Sdk() / "src/gpu/xenos/xenos_settings.h");
  const std::string d3d12 = ReadText(Sdk() / "src/gpu/xenos/host/d3d12/d3d12_settings.h");
  for (const char* declaration : {"REX_SETTING(bool, execute_unclipped_draw_vs_on_cpu, true,",
                                  "REX_SETTING(bool, clear_memory_page_state, false,",
                                  "REX_SETTING(bool, gpu_draw_state_memo, true,",
                                  "REX_SETTING(bool, resolve_copy_into_textures, true,",
                                  "REX_SETTING(bool, resolve_defer_writeback, true,",
                                  "REX_SETTING(bool, direct_host_resolve, true,",
                                  "REX_SETTING(bool, gpu_skip_unchanged_constant_writes, true,"}) {
    EXPECT(Has(xenos, declaration));
  }
  for (const char* declaration : {"REX_SETTING(bool, async_submission, true,", "REX_SETTING(u32, async_submission_draws, 2000,",
                                  "REX_SETTING(bool, transfer_short_circuit, true,", "REX_SETTING(bool, sampler_memo, true,"}) {
    EXPECT(Has(d3d12, declaration));
  }
  EXPECT(!Has(xenos, "gpu_invalidation_expand_pages") && !Has(d3d12, "gpu_invalidation_expand_pages"));

  using iron_man_2::CanonicalSettingName;
  EXPECT(CanonicalSettingName("gpu_draw_state_memo") == "gpu.xenos.gpu_draw_state_memo");
  EXPECT(CanonicalSettingName("gpu_skip_unchanged_constant_writes") == "gpu.xenos.gpu_skip_unchanged_constant_writes");
  EXPECT(CanonicalSettingName("im2_d3d12_sampler_memo") == "gpu.d3d12.sampler_memo");
  EXPECT(CanonicalSettingName("im2_d3d12_transfer_short_circuit") == "gpu.d3d12.transfer_short_circuit");
  EXPECT(CanonicalSettingName("clear_memory_page_state") == "gpu.xenos.clear_memory_page_state");
  EXPECT(CanonicalSettingName("gpu.xenos.gpu_draw_state_memo") == "gpu.xenos.gpu_draw_state_memo");
  EXPECT(CanonicalSettingName("im2_removed_option") == "im2_removed_option");
}

void TestPatchInventory() {
  const std::string inventory = ReadText(std::filesystem::path(IM2_PATCH_DIR) / "patches.txt");
  for (const char* name : {"0172-gpu-performance-helpers.patch", "0174-d3d12-gpu-performance-helpers.windows.patch",
                           "0171-d3d12-fence-wait-slices.windows.patch", "0052-gpu-plugin-thinlto.windows.patch"}) {
    EXPECT(Has(inventory, name));
    EXPECT(std::filesystem::exists(std::filesystem::path(IM2_PATCH_DIR) / name));
  }
  EXPECT(Has(ReadText(std::filesystem::path(IM2_PATCH_DIR) / "0052-gpu-plugin-thinlto.windows.patch"), "lldlto"));
}

// Log 039: DEVICE_HUNG with the guest-word wake (0233) and the blocking GPU waits it served; both were removed, and the
// temporary frame profile spans of 0234 to 0237 went with the rest of the development diagnostics.
void TestNoGuestWordWake() {
  const std::filesystem::path patches(IM2_PATCH_DIR);
  const std::string inventory = ReadText(patches / "patches.txt");
  EXPECT(!Has(inventory, "guest-word-wake") && !std::filesystem::exists(patches / "0233-guest-word-wake.patch"));
  for (const char* name : {"0234-gpu-frame-profile-transfers.patch", "0235-d3d12-gpu-frame-profile-transfers.windows.patch",
                           "0236-vulkan-gpu-frame-profile-transfers.windows.patch",
                           "0237-vulkan-gpu-frame-profile-transfers.linux.patch"}) {
    EXPECT(!Has(inventory, name) && !std::filesystem::exists(patches / name));
  }
  const std::string processor = ReadText(Sdk() / "src/gpu/xenos/command_processor.cpp");
  const std::string store = Between(processor, "void StoreReleaseHost(", "\n}");
  EXPECT(Has(store, "memory.StoreRelease32(physical, value)") && !Has(processor, "WakeGuestWordWaiters"));
  EXPECT(!std::filesystem::exists(Sdk() / "src/gpu/xenos/guest_wake.cpp"));
  EXPECT(!Has(ReadText(Sdk() / "src/gpu/xenos/CMakeLists.txt"), "guest_wake.cpp"));
}

// The final series and the host carry no temporary development diagnostics or their build switches.
void TestNoTemporaryDiagnostics() {
  const std::string marker_text = std::string("DEBUG_") + "SAULO";
  const char* marker = marker_text.c_str();
  const std::filesystem::path patches(IM2_PATCH_DIR);
  for (const auto& entry : std::filesystem::directory_iterator(patches)) {
    const std::string text = ReadText(entry.path());
    EXPECT(!Has(text, marker) && !Has(text, "REX_DEV_DIAGNOSTICS"));
    if (Has(text, marker) || Has(text, "REX_DEV_DIAGNOSTICS")) {
      std::printf("  %s keeps a temporary diagnostic\n", entry.path().filename().string().c_str());
    }
  }
  EXPECT(!Has(ReadText(Sdk() / "CMakeLists.txt"), "REX_DEV_DIAGNOSTICS"));
  for (const char* file : {"src/kernel/process.cpp", "src/kernel/xma/decoder.cpp", "src/gpu/xenos/pipeline/texture/cache.cpp"}) {
    const std::string text = ReadText(Sdk() / file);
    EXPECT(!text.empty() && !Has(text, marker) && !Has(text, "REX_DEV_DIAGNOSTICS"));
  }
  const std::filesystem::path root(IM2_REPO_ROOT);
  for (const char* file : {"src/gameplay_qol.cpp", "src/subtitles.cpp", "src/launcher_host.cpp", "src/window_host.cpp",
                           "src/log_policy.h", "CMakeLists.txt", "cmake/Launcher.cmake"}) {
    const std::string text = ReadText(root / file);
    EXPECT(!text.empty() && !Has(text, marker) && !Has(text, "IM2_DEV_QOL_DIAGNOSTICS") &&
           !Has(text, "IM2_DEV_GPU_DIAGNOSTICS"));
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"bulk store equals individual writes", TestBulkStoreEquivalence},
                          {"bit scans", TestBitScans},
                          {"guest range overlap", TestGuestRangeOverlap},
                          {"side-effect-free register ranges", TestRegisterWrites},
                          {"bounded asynchronous submission", TestAsyncSubmissionBound},
                          {"render target and sampler memos", TestCacheWiring},
                          {"per-draw vertex residency", TestVertexResidency},
                          {"configuration defaults and aliases", TestConfiguration},
                          {"patch inventory", TestPatchInventory},
                          {"no guest-word wake in the command processor", TestNoGuestWordWake},
                          {"no temporary development diagnostics remain", TestNoTemporaryDiagnostics}};
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run();
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
