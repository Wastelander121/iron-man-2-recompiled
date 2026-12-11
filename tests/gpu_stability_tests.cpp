// GPU stability tests for Lote 2.
// Tests production helpers in the SDK header src/gpu/xenos/device_loss.h (header-only, no GPU required).

#include <array>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gpu/xenos/device_loss.h>
#include <gpu/xenos/pipeline/texture/invalid_fetch.h>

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

static rex::xenos::TextureFetch MakeFetch(uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3, uint32_t d4,
                                          uint32_t d5) {
  rex::xenos::TextureFetch fetch{};
  fetch.dword_0 = d0;
  fetch.dword_1 = d1;
  fetch.dword_2 = d2;
  fetch.dword_3 = d3;
  fetch.dword_4 = d4;
  fetch.dword_5 = d5;
  return fetch;
}

// The constant the guest left in a slot when gameplay started: a complete 1280x720 8888 tiled descriptor whose only
// difference from a valid texture is the type field.
static void TestInvalidTextureFetchDecode() {
  std::printf("[texture-fetch] the observed invalid-type constant decodes as a coherent descriptor (0230)\n");
  using rex::xenos::FetchConstantType;
  const auto fetch = MakeFetch(0x8A024800, 0x1D200086, 0x0059E4FF, 0x00A80C14, 0x00000003, 0x00000200);
  CHECK(fetch.type == FetchConstantType::kInvalidTexture, "type 0 is the invalid texture type");
  const InvalidTextureFetchInfo info = DescribeInvalidTextureFetch(fetch);
  CHECK(!info.all_zero, "the constant is not empty");
  CHECK(info.payload_coherent, "the rest of the descriptor is self-consistent");
  CHECK(info.width == 1280 && info.height == 720, "1280x720");
  CHECK(info.pitch_pixels == 1280, "pitch 1280 pixels");
  CHECK(info.base_address == 0x1D200000, "base 1D200000");
  CHECK(info.tiled, "tiled");
  CHECK(fetch.format == rex::xenos::TextureFormat::k_8_8_8_8, "format 8888");

  const auto valid = MakeFetch(0x8A024800 | 2, 0x1D200086, 0x0059E4FF, 0x00A80C14, 0x00000003, 0x00000200);
  CHECK(valid.type == FetchConstantType::kTexture, "setting only the type bits makes it a valid texture");
  CHECK(valid.dword_1 == fetch.dword_1 && valid.dword_2 == fetch.dword_2, "the rest is unchanged");

  const auto vertex = MakeFetch(0x8A024800 | 3, 0x1D200086, 0, 0, 0, 0);
  CHECK(vertex.type == FetchConstantType::kVertex, "type 3 is a vertex fetch");
  const auto invalid_vertex = MakeFetch(0x8A024800 | 1, 0x1D200086, 0, 0, 0, 0);
  CHECK(invalid_vertex.type == FetchConstantType::kInvalidVertex, "type 1 is the invalid vertex type");

  const auto empty = MakeFetch(0, 0, 0, 0, 0, 0);
  const InvalidTextureFetchInfo empty_info = DescribeInvalidTextureFetch(empty);
  CHECK(empty_info.all_zero && !empty_info.payload_coherent, "an empty constant is not a coherent descriptor");

  const auto partial = MakeFetch(0x8A024800, 0, 0, 0, 0, 0);
  CHECK(!DescribeInvalidTextureFetch(partial).payload_coherent, "a partly written constant is not coherent");

  const auto small_pitch = MakeFetch(0x00400000, 0x1D200086, 0x0059E4FF, 0, 0, 0);
  CHECK(!DescribeInvalidTextureFetch(small_pitch).payload_coherent, "a pitch narrower than the width is not coherent");
}

static void TestInvalidTextureFetchTracker() {
  std::printf("[texture-fetch] the tracker reports each slot and constant once and counts the rest (0230)\n");
  InvalidTextureFetchTracker tracker;
  const auto fetch = MakeFetch(0x8A024800, 0x1D200086, 0x0059E4FF, 0x00A80C14, 0x00000003, 0x00000200);
  bool first = false;
  auto* entry = tracker.Record(5, fetch, 2, 0xAAAA, 0xBBBB, first);
  CHECK(entry != nullptr && first, "the first use is reported");
  CHECK(entry->slot == 5 && entry->previous_type == 2, "the slot and the previous type are kept");
  CHECK(entry->vertex_shader_hash == 0xAAAA && entry->pixel_shader_hash == 0xBBBB, "the shaders are kept");
  entry = tracker.Record(5, fetch, 0, 0xCCCC, 0xDDDD, first);
  CHECK(entry != nullptr && !first && entry->count == 2, "the same slot and constant counts");
  CHECK(entry->previous_type == 2 && entry->vertex_shader_hash == 0xAAAA, "the first draw stays recorded");
  entry = tracker.Record(6, fetch, 3, 0, 0, first);
  CHECK(entry != nullptr && first && entry->previous_type == 3, "another slot is reported");
  auto changed = fetch;
  changed.dword_5 ^= 1;
  entry = tracker.Record(5, changed, 0, 0, 0, first);
  CHECK(entry != nullptr && first, "another constant in the same slot is reported");
  CHECK(tracker.total() == 4 && tracker.distinct() == 3, "totals");

  InvalidTextureFetchTracker full;
  for (uint32_t i = 0; i < InvalidTextureFetchTracker::kMaxDistinct; ++i) {
    CHECK(full.Record(i, fetch, 0, 0, 0, first) != nullptr && first, "distinct entries fit");
  }
  CHECK(full.Record(31, fetch, 0, 0, 0, first) == nullptr && !first, "no entry past the limit");
  CHECK(full.total() == InvalidTextureFetchTracker::kMaxDistinct + 1, "the total still counts");
  CHECK(full.distinct() == InvalidTextureFetchTracker::kMaxDistinct, "distinct stops at the limit");
}

// Both renderers take the key from the one TextureCache function, so a constant that binds no texture in one binds
// none in the other, and neither overrides the invalid-type rule or turns the permissive setting on.
static void TestInvalidTextureFetchSources() {
  std::printf("[texture-fetch] Direct3D 12 and Vulkan share the invalid-type rule (0230)\n");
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
  CHECK(Has(cache, "invalid_fetch_tracker_.Record("), "the diagnostics record the draw that reads the constant");

  const std::string d3d12_commands = ReadText(sdk + "/src/gpu/xenos/d3d12/command_processor.cpp");
  const std::string vulkan_commands = ReadText(sdk + "/src/gpu/xenos/vulkan/command_processor.cpp");
  const char* context_call = "texture_cache_->SetDrawShaderContext(";
  const char* request_call = "texture_cache_->RequestTextures(used_texture_mask);";
  for (const std::string* commands : {&d3d12_commands, &vulkan_commands}) {
    const size_t context = commands->find(context_call);
    const size_t request = commands->find(request_call);
    CHECK(context != std::string::npos && request != std::string::npos && context < request,
          "the shaders are set before the textures are requested");
  }

  const std::string inventory = ReadText(std::string(IM2_PATCH_DIR) + "/patches.txt");
  CHECK(Has(inventory, "0230-invalid-texture-fetch-diagnostics.patch"), "the patch is in the inventory");
  CHECK(Has(inventory, "0228-command-processor-shutdown-cancellation.patch"), "the cancellation patch is in the inventory");
  CHECK(Has(inventory, "0227-graphics-interrupts-during-title-stop.patch"), "the interrupt patch is in the inventory");
}

// Pixel shader A8F8C38DD5FFC96E reads slot 3 only behind setp_gt on float constants c76 and c77, so the first use of
// an invalid-type constant logs the draw's float constants. A fake register file stands in for the GPU's.
static void TestInvalidTextureFetchShaderConstants() {
  std::printf("[texture-fetch] the first use lists the pixel shader's float constants and their values (0231)\n");
  std::array<uint64_t, 4> bitmap{};
  bitmap[76 >> 6] |= uint64_t(1) << (76 & 63);
  bitmap[77 >> 6] |= uint64_t(1) << (77 & 63);
  constexpr uint32_t kFirst = 0x4400;
  const auto read = [](uint32_t reg) {
    const uint32_t index = (reg - kFirst) / 4;
    const uint32_t component = (reg - kFirst) % 4;
    if (index == 76) return component == 0 ? 1.0f : 0.0f;
    if (index == 77) return component == 0 ? -0.5f : 2.0f;
    return 9.0f;
  };
  CHECK(DescribeUsedFloatConstants(bitmap, kFirst, read, 16) == "c76=(1, 0, 0, 0) c77=(-0.5, 2, 2, 2)",
        "the used constants are listed with their values");
  CHECK(DescribeUsedFloatConstants(bitmap, kFirst, read, 1) == "c76=(1, 0, 0, 0) and 1 more",
        "the list stops at the limit and says how many are left");
  CHECK(DescribeUsedFloatConstants(std::array<uint64_t, 4>{}, kFirst, read, 16) == "none", "no constants");
  std::array<uint64_t, 4> last{};
  last[3] = uint64_t(1) << 63;
  CHECK(DescribeUsedFloatConstants(last, kFirst, read, 16) == "c255=(9, 9, 9, 9)", "c255 is the last pixel constant");

  const std::string sdk = IM2_SDK_SOURCE_DIR;
  const std::string cache = ReadText(sdk + "/src/gpu/xenos/pipeline/texture/cache.cpp");
  CHECK(Has(cache, "DescribeUsedFloatConstants(") && Has(cache, "xenos::Register::SHADER_CONSTANT_256_X"),
        "the texture cache reads the pixel constants from c256 on");
  CHECK(Has(cache, "read by {} draw bindings"), "the destructor counts each distinct slot and constant");
  for (const char* renderer : {"/src/gpu/xenos/d3d12/command_processor.cpp", "/src/gpu/xenos/vulkan/command_processor.cpp"}) {
    const std::string commands = ReadText(sdk + renderer);
    const size_t context = commands.find("texture_cache_->SetDrawShaderContext(");
    const size_t bitmap_arg = commands.find("pixel_shader->GetConstantRegisterMap().float_bitmap", context);
    const size_t request = commands.find("texture_cache_->RequestTextures(used_texture_mask);");
    CHECK(context != std::string::npos && bitmap_arg != std::string::npos && request != std::string::npos &&
              bitmap_arg < request,
          "both renderers pass the pixel shader's float constants before the textures are requested");
  }
  const std::string inventory = ReadText(std::string(IM2_PATCH_DIR) + "/patches.txt");
  CHECK(Has(inventory, "0231-invalid-texture-fetch-shader-constants.patch"), "the patch is in the inventory");
}

int main() {
  TestFirstFaultOwnership();
  TestMemoryFallbackOrder();
  TestAllocationFallback();
  TestInvalidTextureFetchDecode();
  TestInvalidTextureFetchTracker();
  TestInvalidTextureFetchSources();
  TestInvalidTextureFetchShaderConstants();
  if (failures == 0) {
    std::printf("PASS\n");
    return 0;
  }
  std::printf("FAIL: %d\n", failures);
  return 1;
}
