// Tests production helpers in the SDK header src/gpu/xenos/device_loss.h (header-only, no GPU required).

#include <atomic>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gpu/xenos/device_loss.h>

using namespace rex::gpu;

static int failures = 0;
#define CHECK(cond, msg) \
  do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++failures; } } while (0)

// First fault ownership under concurrency
static void TestFirstFaultOwnership() {
  // Reset monitor state by using a fresh instance is not possible (singleton),
  // so test logic via direct ReportFatal on the global monitor once.
  auto& mon = GpuDeviceLossMonitor::Global();
  if (mon.IsLost()) {
    std::printf("SKIP: monitor already lost from prior test\n");
    return;
  }
  std::atomic<int> winners{0};
  std::atomic<int> losers{0};
  const int N = 8;
  std::vector<std::thread> ts;
  for (int i = 0; i < N; ++i) {
    ts.emplace_back([&] {
      bool r = mon.ReportFatal(GpuBackend::kD3D12, GpuFaultOperation::kQueueSubmit,
                               "test", gpu_codes::kDxgiErrorDeviceRemoved,
                               gpu_codes::kDxgiErrorDeviceRemoved,
                               [](const GpuFaultRecord&) {}, [](const GpuFaultRecord&) {});
      if (r) ++winners; else ++losers;
    });
  }
  for (auto& t : ts) t.join();
  CHECK(winners.load() == 1, "exactly one thread wins first fault ownership");
  CHECK(losers.load() == N - 1, "remaining threads are suppressed");
  CHECK(mon.IsLost(), "monitor reports lost after fatal");
  CHECK(mon.record().error_code == gpu_codes::kDxgiErrorDeviceRemoved, "first error code preserved");
}

// Memory type fallback order
static void TestMemoryFallbackOrder() {
  // preferred type 2, allowed bits all, device-local bits: type 0 and 2
  auto order = BuildMemoryTypeFallbackOrder(0xFFFFFFFFu, 2, (1u << 0) | (1u << 2));
  CHECK(!order.empty() && order[0] == 2, "preferred type first");
  // no duplicates
  std::vector<uint32_t> seen;
  for (uint32_t t : order) {
    for (uint32_t s : seen) CHECK(s != t, "no duplicate memory types");
    seen.push_back(t);
  }
}

// Allocation fallback: only OOM advances, device lost stops
static void TestAllocationFallback() {
  // candidate types 0,1,2; type 0 and 1 return OOM, type 2 succeeds
  std::vector<uint32_t> cands = {0, 1, 2};
  auto res = AllocateMemoryWithFallback(cands, [](uint32_t t) -> int32_t {
    if (t < 2) return gpu_codes::kVkErrorOutOfDeviceMemory;
    return gpu_codes::kVkSuccess;
  });
  CHECK(res.vk_result == gpu_codes::kVkSuccess, "allocation succeeds on fallback");
  CHECK(res.chosen_type == 2, "chosen type is fallback");
  CHECK(res.used_fallback, "used_fallback true");
  CHECK(res.attempts == 3, "three attempts");

  // device lost on first stops immediately
  auto res2 = AllocateMemoryWithFallback(cands, [](uint32_t) -> int32_t {
    return gpu_codes::kVkErrorDeviceLost;
  });
  CHECK(res2.vk_result == gpu_codes::kVkErrorDeviceLost, "device lost propagates");
  CHECK(res2.attempts == 1, "no retry on device lost");
}


static std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

static bool Has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

// Both renderers take the key from the one TextureCache function, so a constant that binds no texture in one binds
// none in the other, and neither overrides the invalid-type rule or turns the permissive setting on.
static void TestInvalidTextureFetchSources() {
  std::printf("[texture-fetch] Direct3D 12 and Vulkan share the invalid-type rule\n");
  const std::string sdk = IM2_SDK_SOURCE_DIR;
  const std::string cache = ReadText(sdk + "/src/gpu/xenos/pipeline/texture/cache.cpp");
  const std::string d3d12 = ReadText(sdk + "/src/gpu/xenos/d3d12/texture_cache.cpp");
  const std::string vulkan = ReadText(sdk + "/src/gpu/xenos/vulkan/texture_cache.cpp");
  CHECK(!cache.empty() && !d3d12.empty() && !vulkan.empty(), "sources are readable");
  CHECK(Has(cache, "void TextureCache::GetTextureKeyFromFetchConstant("), "the shared rule exists");
  CHECK(Has(cache, "case xenos::FetchConstantType::kInvalidTexture: {\n      if (settings_.allow_invalid_fetch_constants.Get()) {\n        break;\n      }"),
        "only the setting accepts an invalid type");
  CHECK(Has(cache, "has \\\"invalid\\\" type!"), "the warning is kept");
  CHECK(!Has(d3d12, "::GetTextureKeyFromFetchConstant(") && !Has(vulkan, "::GetTextureKeyFromFetchConstant(") &&
        Has(d3d12, "GetTextureKeyFromFetchConstant(fetch, key, nullptr)") &&
        Has(vulkan, "GetTextureKeyFromFetchConstant(fetch, key, nullptr)"),
        "both renderers call the shared rule and define none");
  CHECK(!Has(cache, "allow_invalid_fetch_constants.Set"), "the setting is never forced on");

  const std::string inventory = ReadText(std::string(IM2_PATCH_DIR) + "/patches.txt");
  CHECK(!Has(inventory, "0230-invalid-texture-fetch-diagnostics.patch") && !Has(inventory, "0231-"),
        "the temporary invalid fetch diagnostics are not in the series");
  CHECK(Has(inventory, "0228-command-processor-shutdown-cancellation.patch"), "the cancellation patch is in the inventory");
  CHECK(Has(inventory, "0227-graphics-interrupts-during-title-stop.patch"), "the interrupt patch is in the inventory");
}

int main() {
  TestFirstFaultOwnership();
  TestMemoryFallbackOrder();
  TestAllocationFallback();
  TestInvalidTextureFetchSources();
  if (failures == 0) {
    std::printf("PASS\n");
    return 0;
  }
  std::printf("FAIL: %d\n", failures);
  return 1;
}
