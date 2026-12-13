// Headless checks of the Linux and Vulkan work that can run without Linux or a GPU: the pipeline cache blob helper
// exactly as the patch ships it, the contents and inventory of the Linux patch series, the sources of the prepared
// Linux tree, the RenderDoc detection and Vulkan layer policy, the application icon, the relaunch command and the AppDir
// fixtures the Linux gates are run against.
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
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
#endif

#include <gpu/xenos/vulkan/pipeline_cache_blob.h>
#include <rex/platform/dynlib.h>

#include "relaunch_command.h"
#include "test_isolation.h"
#include "vulkan_layer_policy.h"

namespace {

namespace blob = rex::gpu::vulkan;
namespace isolation = iron_man_2::test_isolation;
namespace fs = std::filesystem;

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

std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  std::string value = text.str();
  value.erase(std::remove(value.begin(), value.end(), '\r'), value.end());
  return value;
}

bool Has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

size_t Count(const std::string& text, const std::string& part) {
  size_t count = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) {
    ++count;
  }
  return count;
}

std::vector<std::string> Lines(const std::string& text) {
  std::vector<std::string> lines;
  std::istringstream stream(text);
  for (std::string line; std::getline(stream, line);) lines.push_back(line);
  return lines;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pipeline cache blob

blob::PipelineCacheIdentity MakeIdentity() {
  blob::PipelineCacheIdentity identity;
  identity.title_id = 0x53450836;
  identity.render_target_path = 0;
  identity.vendor_id = 0x1002;
  identity.device_id = 0x163F;
  identity.driver_version = 0x800123;
  for (uint8_t i = 0; i < 16; ++i) {
    identity.pipeline_cache_uuid[i] = uint8_t(0x10 + i);
    identity.device_uuid[i] = uint8_t(0xA0 + i);
  }
  return identity;
}

std::vector<uint8_t> MakePayload(size_t size) {
  std::vector<uint8_t> payload(size);
  uint32_t state = 12345;
  for (uint8_t& byte : payload) {
    state = state * 1664525u + 1013904223u;
    byte = uint8_t(state >> 24);
  }
  return payload;
}

blob::PipelineCacheBlobStatus Parse(const blob::PipelineCacheIdentity& identity, const std::vector<uint8_t>& file) {
  const uint8_t* payload = nullptr;
  size_t payload_size = 0;
  return blob::ParsePipelineCacheBlob(identity, file.data(), file.size(), &payload, &payload_size);
}

void TestBlobFormat() {
  using Status = blob::PipelineCacheBlobStatus;
  const blob::PipelineCacheIdentity identity = MakeIdentity();
  const std::vector<uint8_t> payload = MakePayload(1000);
  const std::vector<uint8_t> file = blob::BuildPipelineCacheBlob(identity, payload.data(), payload.size());
  EXPECT(file.size() == blob::pipeline_cache_blob::kHeaderSize + payload.size());

  const uint8_t* parsed = nullptr;
  size_t parsed_size = 0;
  EXPECT(blob::ParsePipelineCacheBlob(identity, file.data(), file.size(), &parsed, &parsed_size) == Status::kOk);
  EXPECT(parsed_size == payload.size() && std::memcmp(parsed, payload.data(), payload.size()) == 0);

  // A cache from another GPU, driver, title or render target path is never handed to the driver.
  blob::PipelineCacheIdentity other = identity;
  other.vendor_id = 0x10DE;
  EXPECT(Parse(other, file) == Status::kIdentityMismatch);
  other = identity;
  other.device_id ^= 1;
  EXPECT(Parse(other, file) == Status::kIdentityMismatch);
  other = identity;
  other.driver_version += 1;
  EXPECT(Parse(other, file) == Status::kIdentityMismatch);
  other = identity;
  other.pipeline_cache_uuid[15] ^= 0x80;
  EXPECT(Parse(other, file) == Status::kIdentityMismatch);
  other = identity;
  other.device_uuid[0] ^= 1;
  EXPECT(Parse(other, file) == Status::kIdentityMismatch);
  other = identity;
  other.title_id ^= 0x100;
  EXPECT(Parse(other, file) == Status::kIdentityMismatch);
  other = identity;
  other.render_target_path = 1;
  EXPECT(Parse(other, file) == Status::kIdentityMismatch);

  // Truncated at every length, extended, or damaged at any single byte: never accepted, never read past the end.
  for (size_t length = 0; length < file.size(); ++length) {
    std::vector<uint8_t> truncated(file.begin(), file.begin() + length);
    EXPECT(Parse(identity, truncated) != Status::kOk);
  }
  std::vector<uint8_t> extended = file;
  extended.push_back(0);
  EXPECT(Parse(identity, extended) == Status::kSizeMismatch);
  size_t accepted_after_damage = 0;
  for (size_t at = 0; at < file.size(); ++at) {
    std::vector<uint8_t> damaged = file;
    damaged[at] ^= 0x01;
    if (Parse(identity, damaged) == Status::kOk) ++accepted_after_damage;
  }
  EXPECT(accepted_after_damage == 0);

  std::vector<uint8_t> bad_magic = file;
  bad_magic[0] ^= 0xFF;
  EXPECT(Parse(identity, bad_magic) == Status::kBadMagic);
  std::vector<uint8_t> bad_version = file;
  blob::pipeline_cache_blob::Put32(bad_version.data() + 4, blob::pipeline_cache_blob::kFormatVersion + 1);
  EXPECT(Parse(identity, bad_version) == Status::kBadVersion);

  EXPECT(Parse(identity, {}) == Status::kEmpty);
  const std::vector<uint8_t> no_payload = blob::BuildPipelineCacheBlob(identity, nullptr, 0);
  EXPECT(Parse(identity, no_payload) == Status::kEmpty);

  // A header that claims an enormous payload with a valid header checksum is refused before anything is sized by it.
  std::vector<uint8_t> forged = file;
  blob::pipeline_cache_blob::Put64(forged.data() + 64, blob::pipeline_cache_blob::kMaxPayloadSize + 1);
  blob::pipeline_cache_blob::Put32(forged.data() + 76, blob::pipeline_cache_blob::Crc32(forged.data(), 76));
  EXPECT(Parse(identity, forged) == Status::kTooLarge);
  blob::pipeline_cache_blob::Put64(forged.data() + 64, ~uint64_t(0));
  blob::pipeline_cache_blob::Put32(forged.data() + 76, blob::pipeline_cache_blob::Crc32(forged.data(), 76));
  EXPECT(Parse(identity, forged) == Status::kTooLarge);

  EXPECT(blob::pipeline_cache_blob::Crc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xCBF43926u);
}

void TestBlobFiles() {
  using Status = blob::PipelineCacheBlobStatus;
  isolation::IsolatedTempDir root("im2_vkpc");
  EXPECT(root.ok());
  if (!root.ok()) return;
  const blob::PipelineCacheIdentity identity = MakeIdentity();
  const fs::path directory = root.Child("cache/shaders/vulkan-driver");
  const fs::path path = blob::PipelineCacheFilePath(directory, identity);
  EXPECT(path.filename().string() == "53450836.fbo.1002-163F.vkpc");

  std::vector<uint8_t> payload_out;
  EXPECT(blob::ReadPipelineCacheFile(path, identity, payload_out) == Status::kMissing);

  const std::vector<uint8_t> payload = MakePayload(5000);
  EXPECT(blob::WritePipelineCacheFileAtomic(path, blob::BuildPipelineCacheBlob(identity, payload.data(), payload.size())));
  EXPECT(blob::ReadPipelineCacheFile(path, identity, payload_out) == Status::kOk && payload_out == payload);

  // Replacing keeps the file whole and leaves no temporary file behind.
  const std::vector<uint8_t> replacement = MakePayload(7000);
  EXPECT(blob::WritePipelineCacheFileAtomic(path, blob::BuildPipelineCacheBlob(identity, replacement.data(), replacement.size())));
  EXPECT(blob::ReadPipelineCacheFile(path, identity, payload_out) == Status::kOk && payload_out == replacement);
  size_t files = 0;
  for (const auto& entry : fs::directory_iterator(directory)) {
    ++files;
    EXPECT(entry.path().filename().string().find(".tmp") == std::string::npos);
  }
  EXPECT(files == 1);

  // Different GPUs, titles and render target paths never share a file.
  blob::PipelineCacheIdentity other = identity;
  other.device_id = 0x73BF;
  EXPECT(blob::PipelineCacheFilePath(directory, other) != path);
  other = identity;
  other.title_id = 1;
  EXPECT(blob::PipelineCacheFilePath(directory, other) != path);
  other = identity;
  other.render_target_path = 1;
  EXPECT(blob::PipelineCacheFilePath(directory, other) != path);
  // A file copied under another name is still refused by its content.
  const fs::path copied = blob::PipelineCacheFilePath(directory, other);
  fs::copy_file(path, copied);
  EXPECT(blob::ReadPipelineCacheFile(copied, other, payload_out) == Status::kIdentityMismatch && payload_out.empty());
  fs::copy_file(path, directory / "cache-of-another-gpu.vkpc");
  blob::PipelineCacheIdentity amd_other_uuid = identity;
  amd_other_uuid.pipeline_cache_uuid[0] ^= 1;
  EXPECT(blob::ReadPipelineCacheFile(directory / "cache-of-another-gpu.vkpc", amd_other_uuid, payload_out) ==
         Status::kIdentityMismatch);

  // Truncated and damaged files on disk are rejected, and the next save rebuilds the file.
  const fs::path damaged = directory / "damaged.vkpc";
  {
    std::vector<uint8_t> file = blob::BuildPipelineCacheBlob(identity, payload.data(), payload.size());
    file.resize(file.size() / 2);
    std::ofstream(damaged, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
  }
  EXPECT(blob::ReadPipelineCacheFile(damaged, identity, payload_out) == Status::kSizeMismatch);
  EXPECT(blob::WritePipelineCacheFileAtomic(damaged, blob::BuildPipelineCacheBlob(identity, payload.data(), payload.size())));
  EXPECT(blob::ReadPipelineCacheFile(damaged, identity, payload_out) == Status::kOk);
  { std::ofstream(directory / "empty.vkpc", std::ios::binary); }
  EXPECT(blob::ReadPipelineCacheFile(directory / "empty.vkpc", identity, payload_out) == Status::kEmpty);
  {
    std::ofstream out(directory / "garbage.vkpc", std::ios::binary);
    const std::vector<uint8_t> noise = MakePayload(4096);
    out.write(reinterpret_cast<const char*>(noise.data()), std::streamsize(noise.size()));
  }
  EXPECT(blob::ReadPipelineCacheFile(directory / "garbage.vkpc", identity, payload_out) == Status::kBadMagic);

  // A directory where the file belongs, or a parent that is a file, fails cleanly and leaves nothing behind.
  const fs::path blocked = root.Child("blocked");
  fs::create_directories(blocked / "target.vkpc");
  EXPECT(!blob::WritePipelineCacheFileAtomic(blocked / "target.vkpc", blob::BuildPipelineCacheBlob(identity, payload.data(), 16)));
  EXPECT(blob::ReadPipelineCacheFile(blocked / "target.vkpc", identity, payload_out) == Status::kMissing);
  size_t leftovers = 0;
  for (const auto& entry : fs::directory_iterator(blocked)) {
    if (entry.path().filename().string() != "target.vkpc") ++leftovers;
  }
  EXPECT(leftovers == 0);
  isolation::WriteText(root, root.Child("not_a_directory"), "x");
  EXPECT(!blob::WritePipelineCacheFileAtomic(root.Child("not_a_directory/file.vkpc"), blob::BuildPipelineCacheBlob(identity, payload.data(), 16)));

  // Concurrent writers: whichever finishes last, the file is a whole, valid cache.
  const fs::path shared = directory / "shared.vkpc";
  std::atomic<int> write_failures{0};
  std::vector<std::thread> writers;
  for (int writer = 0; writer < 4; ++writer) {
    writers.emplace_back([&, writer] {
      const std::vector<uint8_t> data = MakePayload(2000 + size_t(writer) * 1500);
      for (int round = 0; round < 15; ++round) {
        if (!blob::WritePipelineCacheFileAtomic(shared, blob::BuildPipelineCacheBlob(identity, data.data(), data.size()))) {
          ++write_failures;
        }
      }
    });
  }
  for (std::thread& writer : writers) writer.join();
  EXPECT(blob::ReadPipelineCacheFile(shared, identity, payload_out) == Status::kOk);
  EXPECT(write_failures.load() <= 4 * 15);
  size_t temporaries = 0;
  for (const auto& entry : fs::directory_iterator(directory)) {
    if (entry.path().filename().string().find(".tmp") != std::string::npos) ++temporaries;
  }
  EXPECT(temporaries == 0);

  EXPECT(root.Cleanup());
}

// ---------------------------------------------------------------------------------------------------------------------
// The patch series and the prepared Linux tree

struct InventoryRow {
  std::string name;
  std::set<std::string> platforms;
  std::string targets;
  std::string origin;
  std::string parity;
};

std::vector<InventoryRow> ReadInventory(const fs::path& patches) {
  std::vector<InventoryRow> rows;
  for (const std::string& line : Lines(ReadText(patches / "patches.txt"))) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream fields(line);
    InventoryRow row;
    std::string platforms;
    fields >> row.name >> platforms >> row.targets >> row.origin >> row.parity;
    std::istringstream split(platforms);
    for (std::string platform; std::getline(split, platform, ',');) row.platforms.insert(platform);
    rows.push_back(row);
  }
  return rows;
}

std::string NewFileFromPatch(const std::string& patch, const std::string& path) {
  const std::string marker = "+++ b/" + path + "\n";
  size_t at = patch.find(marker);
  if (at == std::string::npos) return {};
  at = patch.find('\n', patch.find("@@", at)) + 1;
  size_t end = patch.find("\ndiff --git", at);
  std::string body = patch.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
  std::string out;
  for (const std::string& line : Lines(body)) {
    if (!line.empty() && line[0] == '+') out += line.substr(1) + "\n";
  }
  return out;
}

void TestPatchSeries() {
  const fs::path patches(IM2_PATCH_DIR);
  const std::vector<InventoryRow> rows = ReadInventory(patches);
  size_t windows = 0, linux = 0;
  std::set<std::string> listed;
  for (const InventoryRow& row : rows) {
    EXPECT(listed.insert(row.name).second);
    EXPECT(fs::exists(patches / row.name));
    windows += row.platforms.count("windows");
    linux += row.platforms.count("linux");
    const bool linux_name = row.name.find(".linux.patch") != std::string::npos;
    const bool windows_name = row.name.find(".windows.patch") != std::string::npos;
    EXPECT(linux_name == (row.platforms.size() == 1 && row.platforms.count("linux")));
    EXPECT(windows_name == (row.platforms.size() == 1 && row.platforms.count("windows")));
  }
  size_t on_disk = 0, windows_only = 0, linux_only = 0;
  for (const auto& entry : fs::directory_iterator(patches)) {
    if (entry.path().extension() == ".patch") {
      ++on_disk;
      EXPECT(listed.count(entry.path().filename().string()) == 1);
      const std::string name = entry.path().filename().string();
      windows_only += name.ends_with(".windows.patch");
      linux_only += name.ends_with(".linux.patch");
    }
  }
  EXPECT(on_disk == rows.size());
  // Totals come from the file names, so a new patch needs no edit here and a wrong platform column still fails.
  EXPECT(windows_only > 0 && linux_only > 0 && on_disk > windows_only + linux_only);
  EXPECT(windows == on_disk - linux_only);
  EXPECT(linux == on_disk - windows_only);

  const std::string occlusion = ReadText(patches / "0192-vulkan-occlusion-query-end-pairing.linux.patch");
  const std::string constants = ReadText(patches / "0193-vulkan-unchanged-constant-writes.linux.patch");
  const std::string runs = ReadText(patches / "0194-vulkan-float-constant-runs.linux.patch");
  const std::string index = ReadText(patches / "0195-vulkan-index-buffer-binding-memo.linux.patch");
  const std::string cache = ReadText(patches / "0196-vulkan-pipeline-cache-validated-persistence.linux.patch");
  const std::string format = ReadText(patches / "0197-vulkan-2-10-10-10-exact-render-target-format.linux.patch");

  // Occlusion: the end block pairs with the active query, a stray begin abandons only that query, and nothing is faked.
  EXPECT(Has(occlusion, "+void VulkanCommandProcessor::AbandonActiveOcclusionQuery() {"));
  EXPECT(Has(occlusion, "-  if (!active_occlusion_query_.valid ||\n-      active_occlusion_query_.sample_count_address != sample_count_addr) {\n-    DisableHostOcclusionQueries();"));
  EXPECT(Has(occlusion, "+  if (!active_occlusion_query_.valid) {\n     return write_fallback_result();"));
  EXPECT(Has(occlusion, "+    WriteSampleCounts(*sample_counts, 0);"));
  EXPECT(!Has(occlusion, "query_occlusion_fake_sample_count"));

  // Constant writes: skipped only when the value is unchanged, and the vertex data residency is still reset.
  EXPECT(Has(constants, "+  const bool unchanged = GetXenosSettings().gpu_skip_unchanged_constant_writes.Get() &&"));
  EXPECT(Has(constants, "GetXenosSettings().gpu_skip_unchanged_constant_writes.Get()"));
  EXPECT(Has(constants, "StoreSwappedRegisters"));
  EXPECT(Has(runs, "+void CopyUsedFloatConstants(u8* dest, const u32* first_register, const u64* bitmap) {"));
  EXPECT(Has(runs, "std::countr_one"));
  EXPECT(Count(runs, "+      CopyUsedFloatConstants(\n") == 2);

  // Index binding memo: keyed by buffer, offset and index type, forgotten with the command buffer, and an index base
  // that is not a multiple of the index size keeps its own binding.
  EXPECT(Has(index, "+  struct IndexBufferBinding {"));
  EXPECT(Has(index, "+    if (current_index_buffer_.buffer != index_buffer.first ||"));
  EXPECT(Has(index, "+        current_index_buffer_.offset != index_buffer.second ||\n+        current_index_buffer_.type != index_type) {"));
  EXPECT(Has(index, "+    current_index_buffer_ = {};"));
  EXPECT(Has(index, "+          const bool aligned = base % index_size == 0;"));
  EXPECT(Has(index, "+          index_buffer.second = aligned ? 0 : base;"));
  EXPECT(Has(index, "+          first_index = aligned ? base / index_size : 0;"));
  EXPECT(Has(index, "first_index, 0, 0);"));

  // Pipeline cache: validated identity, driver cache only for guest pipelines, outside the shareable shader storage.
  EXPECT(Has(cache, "+  std::memcpy(identity.pipeline_cache_uuid.data(), properties.pipelineCacheUUID,"));
  EXPECT(Has(cache, "+      PipelineCacheFilePath(cache_root / \"shaders\" / \"vulkan-driver\", identity);"));
  EXPECT(Has(cache, "+  VkResult create_result = dfn.vkCreateGraphicsPipelines(device, driver_pipeline_cache_, 1,"));
  EXPECT(Has(cache, "+REX_VK_FUNCTION(vkCreatePipelineCache)"));
  EXPECT(Has(cache, "+REX_VK_FUNCTION(vkGetPipelineCacheData)"));
  EXPECT(Has(cache, "+REX_VK_FUNCTION(vkDestroyPipelineCache)"));
  EXPECT(Has(cache, "+      if (WritePipelineCacheFileAtomic("));
  EXPECT(Has(cache, "+  ShutdownDriverPipelineCache();"));
  EXPECT(!Has(cache, "shareable") || !Has(cache, "+      PipelineCacheFilePath(cache_root / \"shaders\" / \"shareable\""));

  // 2_10_10_10 render targets keep their 10-bit color like Direct3D 12, with the 8-bit storage one cvar away.
  EXPECT(Has(format, "+  REX_SETTING(bool, exact_2_10_10_10, true,"));
  EXPECT(Has(format, "+              kInitOnly);"));
  EXPECT(Has(format, "exact_2_10_10_10_ ? VK_FORMAT_A2B10G10R10_UNORM_PACK32"));
  EXPECT(Has(format, ": VK_FORMAT_A8B8G8R8_UNORM_PACK32;"));

  // The header the test compiles is the one in the patch.
  EXPECT(!NewFileFromPatch(cache, "src/gpu/xenos/vulkan/pipeline_cache_blob.h").empty());
}

// The AppImage runtime is built from a reviewed pin and a reviewed list of Alpine packages: an Alpine update cannot
// change the runtime unnoticed.
void TestAppImageRuntimePin() {
  const fs::path dir = fs::path(IM2_REPO_ROOT) / "patches/appimage-runtime";
  const std::string baseline = ReadText(dir / "baseline.env");
  const size_t at = baseline.find("RUNTIME_SHA256=");
  EXPECT(at != std::string::npos);
  const std::string hash = at == std::string::npos ? std::string() : baseline.substr(at + 15, 64);
  EXPECT(hash.size() == 64 && std::all_of(hash.begin(), hash.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }));
  EXPECT(Has(baseline, "RUNTIME_COMMIT=dd6cebedcbddde9c82f89b011e8e1d40b6e43868") && Has(baseline, "ALPINE_SHA256="));

  std::set<std::string> names;
  for (const std::string& line : Lines(ReadText(dir / "alpine-packages.lock"))) {
    if (line.empty()) continue;
    std::istringstream fields(line);
    std::string name, version, checksum, extra;
    fields >> name >> version >> checksum;
    EXPECT(!name.empty() && !version.empty() && checksum.size() > 8 && checksum.rfind("Q1", 0) == 0 && !(fields >> extra));
    EXPECT(names.insert(name).second);
  }
  for (const char* required : {"musl", "musl-dev", "zlib-static", "zstd-static", "mimalloc2-dev", "clang19", "gcc", "binutils"}) {
    EXPECT(names.count(required) == 1);
  }

  const std::string script = ReadText(fs::path(IM2_REPO_ROOT) / "tools/build-appimage-runtime.sh");
  EXPECT(Has(script, "alpine-packages.lock") && Has(script, "check_package_lock") && Has(script, "pin-packages.sh"));
  EXPECT(Has(script, "differ from patches/appimage-runtime/alpine-packages.lock"));
  EXPECT(Has(script, "\"$PATCH_DIR\"/*.patch \"$PACKAGE_LOCK\""));
}

void TestPreparedLinuxTree() {
  const std::string root_text = isolation::GetEnvironment("IM2_LINUX_PREPARED_DIR");
  if (root_text.empty()) {
    std::printf("  Prepared Linux tree: NOT RUN (IM2_LINUX_PREPARED_DIR is not set)\n");
    ++g_failures;
    return;
  }
  const fs::path tree(root_text);
  EXPECT(fs::is_directory(tree / "src/gpu/xenos/vulkan"));
  if (!fs::is_directory(tree / "src/gpu/xenos/vulkan")) return;

  // The header in the patch is the header in the prepared tree.
  const fs::path patches(IM2_PATCH_DIR);
  const std::string patched =
      NewFileFromPatch(ReadText(patches / "0196-vulkan-pipeline-cache-validated-persistence.linux.patch"),
                       "src/gpu/xenos/vulkan/pipeline_cache_blob.h");
  EXPECT(patched == ReadText(tree / "src/gpu/xenos/vulkan/pipeline_cache_blob.h"));

  // A setting declared twice in one owner header is a redefinition that no Windows build shows until it links.
  std::map<std::string, std::map<std::string, int>> declared;
  size_t total = 0;
  for (const auto& entry : fs::recursive_directory_iterator(tree / "src")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".h") continue;
    const std::string text = ReadText(entry.path());
    for (size_t at = text.find("REX_SETTING("); at != std::string::npos; at = text.find("REX_SETTING(", at + 1)) {
      if (at && (std::isalnum(static_cast<unsigned char>(text[at - 1])) || text[at - 1] == '_')) continue;
      const size_t type_end = text.find(',', at);
      if (type_end == std::string::npos) continue;
      const size_t name_start = text.find_first_not_of(" \n\t", type_end + 1);
      const size_t name_end = text.find(',', name_start);
      if (name_start == std::string::npos || name_end == std::string::npos) continue;
      ++declared[fs::relative(entry.path(), tree).generic_string()][text.substr(name_start, name_end - name_start)];
      ++total;
    }
  }
  size_t duplicated = 0;
  for (const auto& [file, names] : declared) {
    for (const auto& [name, count] : names) {
      if (count > 1) {
        ++duplicated;
        std::printf("  setting %s is declared %d times in %s\n", name.c_str(), count, file.c_str());
      }
    }
  }
  EXPECT(total > 100);
  EXPECT(duplicated == 0);
  EXPECT(declared["src/gpu/xenos/xenos_settings.h"]["gpu_skip_unchanged_constant_writes"] == 1);

  // The Vulkan color format of 2_10_10_10 matches Direct3D 12's, and the packing code around it assumes 10 bits.
  const std::string render_targets = ReadText(tree / "src/gpu/xenos/vulkan/render_target_cache.cpp");
  EXPECT(Count(render_targets, "VK_FORMAT_A2B10G10R10_UNORM_PACK32") == 1);
  EXPECT(Count(render_targets, "VK_FORMAT_A8B8G8R8_UNORM_PACK32") == 1);
  EXPECT(Has(render_targets, "unorm_scale_rgb = builder.makeFloatConstant(1023.0f);"));
  EXPECT(Has(ReadText(tree / "src/gpu/xenos/d3d12/render_target_cache.cpp"), "return DXGI_FORMAT_R10G10B10A2_UNORM;"));

  const std::string command_processor = ReadText(tree / "src/gpu/xenos/vulkan/command_processor.cpp");
  const std::string command_processor_header = ReadText(tree / "src/gpu/xenos/vulkan/command_processor.h");
  EXPECT(Count(command_processor, "void VulkanCommandProcessor::AbandonActiveOcclusionQuery()") == 1);
  EXPECT(Count(command_processor_header, "void AbandonActiveOcclusionQuery();") == 1);
  EXPECT(Count(command_processor, "void CopyUsedFloatConstants(") == 1);
  EXPECT(Has(command_processor, "#include <bit>"));
  EXPECT(Count(command_processor_header, "current_index_buffer_;") == 1);
  EXPECT(Count(command_processor, "current_index_buffer_ = {};") == 1);
  EXPECT(Count(command_processor, "AbandonActiveOcclusionQuery();") >= 3);

  // The reset of the index binding sits in the block that opens a submission, with the other command buffer state.
  const size_t reset = command_processor.find("current_index_buffer_ = {};");
  const size_t opened = command_processor.rfind("if (!submission_open_) {", reset);
  const size_t closed = command_processor.rfind("BeginSubmission(bool is_guest_command)", reset);
  EXPECT(reset != std::string::npos && opened != std::string::npos && closed != std::string::npos && closed < opened);
  EXPECT(command_processor.find("current_graphics_descriptor_sets_bound_up_to_date_ = 0;", opened) < reset);

  // Every pipeline of the guest uses the driver cache; the pipelines of the host's own passes do not.
  const std::string pipelines = ReadText(tree / "src/gpu/xenos/vulkan/pipeline_cache.cpp");
  EXPECT(Count(pipelines, "vkCreateGraphicsPipelines(device, driver_pipeline_cache_, 1,") == 1);
  EXPECT(Count(pipelines, "vkCreateGraphicsPipelines(device, VK_NULL_HANDLE") == 0);
  EXPECT(Count(pipelines, "ShutdownDriverPipelineCache();") == 1);
  EXPECT(Count(pipelines, "InitializeDriverPipelineCache(cache_root, title_id,") == 1);

  // A cache that cannot be used never stops the game: a refused file is retried empty, and a device that cannot make a
  // cache at all gets none. A lost device or a failed read saves nothing, and an unbounded size is never allocated.
  EXPECT(Has(pipelines, "if (result != VK_SUCCESS && !payload.empty()) {"));
  EXPECT(Count(pipelines, "dfn.vkCreatePipelineCache(device, &create_info, nullptr, &driver_pipeline_cache_)") == 2);
  EXPECT(Has(pipelines, "create_info.pInitialData = nullptr;"));
  EXPECT(Has(pipelines, "driver_pipeline_cache_ = VK_NULL_HANDLE;"));
  EXPECT(Has(pipelines, "vkGetPipelineCacheData(device, driver_pipeline_cache_, &data_size, nullptr) =="));
  EXPECT(Has(pipelines, "data_size <= pipeline_cache_blob::kMaxPayloadSize"));
  EXPECT(Has(pipelines, "(result == VK_SUCCESS || result == VK_INCOMPLETE) && data_size"));
  const size_t destroyed = pipelines.find("vkDestroyPipelineCache(device, driver_pipeline_cache_, nullptr)");
  const size_t written = pipelines.find("WritePipelineCacheFileAtomic(");
  EXPECT(written != std::string::npos && destroyed != std::string::npos && written < destroyed);
  const std::string blob_header = ReadText(tree / "src/gpu/xenos/vulkan/pipeline_cache_blob.h");
  const size_t size_limit = blob_header.find("file_size > kMaxPayloadSize + kHeaderSize");
  const size_t allocation = blob_header.find("std::vector<u8> file(static_cast<size_t>(file_size))");
  EXPECT(size_limit != std::string::npos && allocation != std::string::npos && size_limit < allocation);
  const std::string functions = ReadText(tree / "src/gpu/xenos/host/vulkan/functions/device_1_0.inc");
  for (const char* function : {"vkCreatePipelineCache", "vkDestroyPipelineCache", "vkGetPipelineCacheData"}) {
    EXPECT(Count(functions, std::string("REX_VK_FUNCTION(") + function + ")") == 1);
  }

  // Mechanisms of earlier batches the Linux work relies on are still in the prepared tree.
  EXPECT(Has(ReadText(tree / "src/gpu/xenos/host/renderdoc_api.cpp"), "library_.Attach("));
  EXPECT(!Has(ReadText(tree / "src/gpu/xenos/host/renderdoc_api.cpp"), "library_.Load(kRenderDoc)"));
  EXPECT(Has(ReadText(tree / "src/base/dynlib_posix.cpp"), "RTLD_NOLOAD"));
}

// ---------------------------------------------------------------------------------------------------------------------
// RenderDoc detection policy: only a library the process already holds is used, and nothing is loaded for it.

#if defined(_WIN32)
void TestRenderDocDetectionPolicy() {
  for (const wchar_t* candidate : {L"mscms.dll", L"wlanapi.dll", L"msftedit.dll", L"dbghelp.dll"}) {
    if (GetModuleHandleW(candidate)) continue;
    rex::platform::DynamicLibrary library;
    const bool existing = library.Attach(candidate);
    EXPECT(!existing);
    EXPECT(GetModuleHandleW(candidate) == nullptr);
    library.Close();
    EXPECT(GetModuleHandleW(candidate) == nullptr);
    return;
  }
  std::printf("  RenderDoc detection policy: NOT RUN (no suitable unloaded library)\n");
  ++g_failures;
}

void TestLoadExistingTakesAReference() {
  HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
  EXPECT(kernel != nullptr);
  rex::platform::DynamicLibrary library;
  EXPECT(library.Attach(L"kernel32.dll"));
  EXPECT(static_cast<bool>(library));
  library.Close();
  EXPECT(GetModuleHandleW(L"kernel32.dll") == kernel);
}
#endif

// ---------------------------------------------------------------------------------------------------------------------
// AppDir fixtures: minimal ELF files and release layouts, written for tools/check-appdir.sh and
// tools/check-glibc-baseline.sh to run against (tools/test.ps1 runs them with a time limit).

struct ElfSpec {
  std::vector<std::string> needed;
  std::string soname;
  std::string runpath;
  bool use_rpath = false;
  std::vector<std::pair<std::string, std::vector<std::string>>> version_needs;
};

uint32_t ElfHash(const std::string& name) {
  uint32_t h = 0;
  for (unsigned char c : name) {
    h = (h << 4) + c;
    const uint32_t g = h & 0xF0000000u;
    if (g) h ^= g >> 24;
    h &= ~g;
  }
  return h;
}

template <typename T>
void Append(std::string& out, T value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(T));
}

std::string BuildElf(const ElfSpec& spec) {
  std::string dynstr(1, '\0');
  auto add_string = [&](const std::string& text) {
    const uint32_t offset = uint32_t(dynstr.size());
    dynstr += text;
    dynstr.push_back('\0');
    return offset;
  };
  struct Dyn { int64_t tag; uint64_t value; };
  std::vector<Dyn> dynamic;
  for (const std::string& needed : spec.needed) dynamic.push_back({1, add_string(needed)});
  if (!spec.soname.empty()) dynamic.push_back({14, add_string(spec.soname)});
  if (!spec.runpath.empty()) dynamic.push_back({spec.use_rpath ? 15 : 29, add_string(spec.runpath)});

  std::string verneed;
  uint32_t verneed_count = 0;
  for (size_t i = 0; i < spec.version_needs.size(); ++i) {
    const auto& [file, versions] = spec.version_needs[i];
    const uint32_t file_offset = add_string(file);
    const bool last_file = i + 1 == spec.version_needs.size();
    Append<uint16_t>(verneed, 1);
    Append<uint16_t>(verneed, uint16_t(versions.size()));
    Append<uint32_t>(verneed, file_offset);
    Append<uint32_t>(verneed, 16);
    Append<uint32_t>(verneed, last_file ? 0 : uint32_t(16 + 16 * versions.size()));
    for (size_t v = 0; v < versions.size(); ++v) {
      Append<uint32_t>(verneed, ElfHash(versions[v]));
      Append<uint16_t>(verneed, 0);
      Append<uint16_t>(verneed, uint16_t(2 + v));
      Append<uint32_t>(verneed, add_string(versions[v]));
      Append<uint32_t>(verneed, v + 1 == versions.size() ? 0 : 16);
    }
    ++verneed_count;
  }

  static constexpr char kSectionNames[] = "\0.dynstr\0.dynamic\0.gnu.version_r\0.shstrtab";
  const std::string shstrtab(kSectionNames, sizeof(kSectionNames));
  const uint64_t program_headers_offset = 64;
  const uint64_t dynstr_offset = program_headers_offset + 2 * 56;
  const uint64_t dynamic_offset = (dynstr_offset + dynstr.size() + 7) & ~uint64_t(7);
  const uint64_t dynamic_entries = dynamic.size() + (verneed_count ? 2 : 0) + 3;
  const uint64_t verneed_offset = dynamic_offset + dynamic_entries * 16;
  const uint64_t shstrtab_offset = verneed_offset + verneed.size();
  const uint64_t section_headers_offset = (shstrtab_offset + shstrtab.size() + 7) & ~uint64_t(7);

  dynamic.push_back({5, dynstr_offset});
  dynamic.push_back({10, dynstr.size()});
  if (verneed_count) {
    dynamic.push_back({0x6ffffffe, verneed_offset});
    dynamic.push_back({0x6fffffff, verneed_count});
  }
  dynamic.push_back({0, 0});

  const uint64_t file_size = section_headers_offset + 5 * 64;
  std::string out;
  out.append("\x7f" "ELF", 4);
  out.push_back(2);
  out.push_back(1);
  out.push_back(1);
  out.append(9, '\0');
  Append<uint16_t>(out, 3);
  Append<uint16_t>(out, 62);
  Append<uint32_t>(out, 1);
  Append<uint64_t>(out, 0);
  Append<uint64_t>(out, program_headers_offset);
  Append<uint64_t>(out, section_headers_offset);
  Append<uint32_t>(out, 0);
  Append<uint16_t>(out, 64);
  Append<uint16_t>(out, 56);
  Append<uint16_t>(out, 2);
  Append<uint16_t>(out, 64);
  Append<uint16_t>(out, 5);
  Append<uint16_t>(out, 4);
  // PT_LOAD over the whole file, PT_DYNAMIC over the dynamic section.
  Append<uint32_t>(out, 1); Append<uint32_t>(out, 5);
  Append<uint64_t>(out, 0); Append<uint64_t>(out, 0); Append<uint64_t>(out, 0);
  Append<uint64_t>(out, file_size); Append<uint64_t>(out, file_size); Append<uint64_t>(out, 0x1000);
  Append<uint32_t>(out, 2); Append<uint32_t>(out, 6);
  Append<uint64_t>(out, dynamic_offset); Append<uint64_t>(out, dynamic_offset); Append<uint64_t>(out, dynamic_offset);
  Append<uint64_t>(out, dynamic.size() * 16); Append<uint64_t>(out, dynamic.size() * 16); Append<uint64_t>(out, 8);
  out += dynstr;
  out.resize(dynamic_offset, '\0');
  for (const Dyn& entry : dynamic) {
    Append<int64_t>(out, entry.tag);
    Append<uint64_t>(out, entry.value);
  }
  out += verneed;
  out += shstrtab;
  out.resize(section_headers_offset, '\0');
  auto section = [&](uint32_t name, uint32_t type, uint64_t flags, uint64_t offset, uint64_t size, uint32_t link,
                     uint32_t info, uint64_t alignment, uint64_t entry_size) {
    Append<uint32_t>(out, name); Append<uint32_t>(out, type);
    Append<uint64_t>(out, flags); Append<uint64_t>(out, offset); Append<uint64_t>(out, offset);
    Append<uint64_t>(out, size); Append<uint32_t>(out, link); Append<uint32_t>(out, info);
    Append<uint64_t>(out, alignment); Append<uint64_t>(out, entry_size);
  };
  section(0, 0, 0, 0, 0, 0, 0, 0, 0);
  section(1, 3, 2, dynstr_offset, dynstr.size(), 0, 0, 1, 0);
  section(9, 6, 3, dynamic_offset, dynamic.size() * 16, 1, 0, 8, 16);
  section(18, 0x6ffffffe, 2, verneed_offset, verneed.size(), 1, verneed_count, 8, 0);
  section(33, 3, 0, shstrtab_offset, shstrtab.size(), 0, 0, 1, 0);
  return out;
}

void AppendBigEndian(std::string& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>(value >> shift));
}

void AppendPngChunk(std::string& png, const std::string& type, const std::string& data) {
  AppendBigEndian(png, uint32_t(data.size()));
  const std::string body = type + data;
  png += body;
  AppendBigEndian(png, blob::pipeline_cache_blob::Crc32(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
}

// The header of a PNG, enough for the gates that read dimensions and format; it is not a decodable image.
std::string PngHeader(uint32_t width, uint32_t height, uint8_t depth = 8, uint8_t color_type = 6) {
  std::string png("\x89PNG\r\n\x1a\n", 8);
  std::string header;
  AppendBigEndian(header, width);
  AppendBigEndian(header, height);
  header.push_back(static_cast<char>(depth));
  header.push_back(static_cast<char>(color_type));
  header.append("\0\0\0", 3);
  AppendPngChunk(png, "IHDR", header);
  AppendPngChunk(png, "IEND", "");
  return png;
}

struct Fixture {
  std::string name;
  int expected_exit;
  fs::path root;
};

class FixtureWriter {
 public:
  explicit FixtureWriter(const fs::path& base) : base_(base) {}

  void Write(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(content.data(), std::streamsize(content.size()));
  }

  // The libraries the active stack stages beside the program: its Linux modules, SDL3 under its soname.
  static std::vector<std::string> RuntimeLibs() {
    const std::string baseline = ReadText(fs::path(IM2_REPO_ROOT) / "patches/rexglue-sdk-v0.13/baseline.env");
    const std::string key = "SDK_LINUX_MODULES=";
    const size_t at = baseline.find(key);
    std::vector<std::string> libs;
    if (at == std::string::npos) return libs;
    std::string list = baseline.substr(at + key.size(), baseline.find_first_of("\r\n", at) - at - key.size());
    std::string omits;
    if (const size_t omit_at = baseline.find("SDK_RELEASE_OMITS="); omit_at != std::string::npos) {
      const size_t value = omit_at + std::string("SDK_RELEASE_OMITS=").size();
      omits = "," + baseline.substr(value, baseline.find_first_of("\r\n", value) - value) + ",";
    }
    for (size_t start = 0; start <= list.size();) {
      size_t end = list.find(',', start);
      if (end == std::string::npos) end = list.size();
      const std::string module = list.substr(start, end - start);
      const bool omitted = omits.find("," + module + ",") != std::string::npos;
      if (!module.empty() && !omitted) libs.push_back(module == "SDL3" ? "libSDL3.so.0" : "lib" + module + ".so");
      start = end + 1;
    }
    return libs;
  }

  static ElfSpec Program() {
    ElfSpec spec;
    spec.needed = {"librexbase.so", "libc.so.6", "libstdc++.so.6"};
    spec.runpath = "$ORIGIN";
    spec.version_needs = {{"libc.so.6", {"GLIBC_2.2.5", "GLIBC_2.31"}},
                          {"libstdc++.so.6", {"GLIBCXX_3.4.29", "CXXABI_1.3.13"}}};
    return spec;
  }
  static ElfSpec Plugin() {
    ElfSpec spec;
    spec.needed = {"librexbase.so", "libc.so.6"};
    spec.runpath = "$ORIGIN:$ORIGIN/../lib";
    spec.version_needs = {{"libc.so.6", {"GLIBC_2.17"}}, {"libstdc++.so.6", {"GLIBCXX_3.4.32", "CXXABI_1.3.14"}}};
    return spec;
  }
  static ElfSpec BundledCxx() {
    ElfSpec spec;
    spec.soname = "libstdc++.so.6";
    spec.runpath = "$ORIGIN";
    spec.version_needs = {{"libc.so.6", {"GLIBC_2.14"}}, {"libstdc++.so.6", {"GLIBCXX_3.4.32", "CXXABI_1.3.14"}}};
    return spec;
  }

  // A complete release layout, mutated by each case.
  fs::path GoodAppDir(const fs::path& folder) {
    const fs::path appdir = base_ / folder;
    Write(appdir / "AppRun", "#!/bin/sh\nexec \"$(dirname \"$(readlink -f \"$0\")\")/usr/bin/iron_man_2\" \"$@\"\n");
    Write(appdir / "io.github.saulob.iron-man-2-recompiled.desktop",
          "[Desktop Entry]\nType=Application\nName=Iron Man 2 Recompiled\nExec=iron_man_2\nIcon=iron_man_2\nCategories=Game;\n"
          "Terminal=false\nStartupWMClass=io.github.saulob.iron-man-2-recompiled\n");
    Write(appdir / "iron_man_2.png", PngHeader(256, 256));
    Write(appdir / ".DirIcon", PngHeader(256, 256));
    Write(appdir / "usr/share/icons/hicolor/256x256/apps/iron_man_2.png", PngHeader(256, 256));
    Write(appdir / "usr/bin/iron_man_2", BuildElf(Program()));
    for (const std::string& lib : RuntimeLibs()) Write(appdir / "usr/bin" / lib, BuildElf(Plugin()));
    Write(appdir / "usr/bin/iron_man_2.toml", "# settings\n");
    Write(appdir / "usr/lib/libstdc++.so.6", BuildElf(BundledCxx()));
    for (const char* license : {"ReXGlue-LICENSE.txt", "THIRD-PARTY-LICENSES.txt", "THIRD-PARTY-LICENSES-LINUX.txt", "LICENSE"}) {
      Write(appdir / "usr/share/doc/iron_man_2" / license, "license text\n");
    }
    Write(appdir / "usr/share/doc/iron_man_2/README.txt", "Iron Man 2 Recompiled 0.1.0\n");
    return appdir;
  }

  void Add(const std::string& name, int expected_exit, const fs::path& root) {
    fixtures_.push_back({name, expected_exit, root});
  }

  void WriteAll() {
    {
      const fs::path appdir = GoodAppDir("good");
      Add("good", 0, appdir);
    }
    {
      const fs::path appdir = GoodAppDir(fs::path(u8"space and unicode éü"));
      Add("good-path-with-spaces-and-unicode", 0, appdir);
    }
    auto bad = [&](const std::string& name, auto&& mutate) {
      const fs::path appdir = GoodAppDir(name);
      mutate(appdir);
      Add(name, 1, appdir);
    };
    bad("missing-program", [&](const fs::path& a) { fs::remove(a / "usr/bin/iron_man_2"); });
    bad("missing-gpu-plugin", [&](const fs::path& a) { fs::remove(a / "usr/bin/librexgpu-xenos-vulkan.so"); });
    bad("missing-runtime-module", [&](const fs::path& a) { fs::remove(a / "usr/bin/librexkernel.so"); });
    bad("stock-monolithic-runtime", [&](const fs::path& a) { Write(a / "usr/bin/librexruntime.so", BuildElf(Plugin())); });
    bad("missing-licenses", [&](const fs::path& a) { fs::remove(a / "usr/share/doc/iron_man_2/THIRD-PARTY-LICENSES-LINUX.txt"); });
    bad("missing-port-license", [&](const fs::path& a) { fs::remove(a / "usr/share/doc/iron_man_2/LICENSE"); });
    bad("missing-readme", [&](const fs::path& a) { fs::remove(a / "usr/share/doc/iron_man_2/README.txt"); });
    bad("unversioned-readme", [&](const fs::path& a) { Write(a / "usr/share/doc/iron_man_2/README.txt", "@VERSION@\n"); });
    bad("missing-icon", [&](const fs::path& a) { fs::remove(a / "iron_man_2.png"); });
    bad("missing-hicolor-icon", [&](const fs::path& a) { fs::remove(a / "usr/share/icons/hicolor/256x256/apps/iron_man_2.png"); });
    bad("icon-not-png", [&](const fs::path& a) { Write(a / "iron_man_2.png", "GIF89a not a png"); });
    bad("icon-wrong-size", [&](const fs::path& a) {
      Write(a / "usr/share/icons/hicolor/256x256/apps/iron_man_2.png", PngHeader(128, 128));
    });
    bad("icon-not-square", [&](const fs::path& a) { Write(a / ".DirIcon", PngHeader(256, 192)); });
    bad("icon-sixteen-bit", [&](const fs::path& a) { Write(a / "iron_man_2.png", PngHeader(256, 256, 16)); });
    bad("icon-palette", [&](const fs::path& a) { Write(a / "iron_man_2.png", PngHeader(256, 256, 8, 3)); });
    bad("wrong-wm-class", [&](const fs::path& a) {
      Write(a / "io.github.saulob.iron-man-2-recompiled.desktop",
            "[Desktop Entry]\nType=Application\nName=X\nExec=iron_man_2\nIcon=iron_man_2\nStartupWMClass=other\n");
    });
    bad("game-executable", [&](const fs::path& a) { Write(a / "usr/bin/default.xex", "XEX2"); });
    bad("game-folder", [&](const fs::path& a) { Write(a / "usr/bin/game/media/file.bin", "x"); });
    bad("iso-image", [&](const fs::path& a) { Write(a / "usr/share/disc.iso", "x"); });
    bad("title-update", [&](const fs::path& a) { Write(a / "usr/share/update.xexp", "x"); });
    bad("user-data", [&](const fs::path& a) { Write(a / "usr/bin/user_data/saves/slot.sav", "x"); });
    bad("profiles-and-achievements", [&](const fs::path& a) {
      Write(a / "usr/bin/profiles/p1.bin", "x");
      Write(a / "usr/bin/achievements/a.db", "x");
    });
    bad("logs-and-dumps", [&](const fs::path& a) {
      Write(a / "usr/bin/logs/session.log", "x");
      Write(a / "usr/bin/crash.dmp", "x");
    });
    bad("caches", [&](const fs::path& a) { Write(a / "usr/bin/cache/shaders/1.vkpc", "x"); });
    bad("settings-file", [&](const fs::path& a) { Write(a / "usr/bin/settings.toml", "x"); });
    bad("renderdoc-library", [&](const fs::path& a) { Write(a / "usr/lib/librenderdoc.so", "x"); });
    bad("validation-layer", [&](const fs::path& a) { Write(a / "usr/lib/libVkLayer_khronos_validation.so", "x"); });
    bad("layer-manifest", [&](const fs::path& a) { Write(a / "usr/share/vulkan/implicit_layer.d/layer.json", "{}"); });
    bad("links-renderdoc", [&](const fs::path& a) {
      ElfSpec spec = Plugin();
      spec.needed.push_back("librenderdoc.so");
      Write(a / "usr/bin/librexgpu-xenos-vulkan.so", BuildElf(spec));
    });
    bad("windows-binary", [&](const fs::path& a) { Write(a / "usr/bin/tool.bin", std::string("MZ\x90\0\x03\0\0\0", 8)); });
    bad("xbox-package", [&](const fs::path& a) { Write(a / "usr/share/pack.bin", "LIVE0000"); });
    bad("temporary-diagnostics", [&](const fs::path& a) { Write(a / "usr/share/notes.txt", "DEBUG_SAULO trace\n"); });
    bad("developer-path", [&](const fs::path& a) { Write(a / "usr/share/build-info.txt", "built in /home/builder/im2-build\n"); });
    bad("unexpected-root-entry", [&](const fs::path& a) { Write(a / "extras/readme.txt", "x"); });
    bad("absolute-runpath", [&](const fs::path& a) {
      ElfSpec spec = Plugin();
      spec.runpath = "/home/builder/im2/out/build/lib";
      Write(a / "usr/bin/librexbase.so", BuildElf(spec));
    });
    bad("mixed-runpath", [&](const fs::path& a) {
      ElfSpec spec = Plugin();
      spec.runpath = "$ORIGIN:/opt/local/lib";
      Write(a / "usr/bin/librexgpu-xenos-vulkan.so", BuildElf(spec));
    });
    bad("program-without-runpath", [&](const fs::path& a) {
      ElfSpec spec = Program();
      spec.runpath.clear();
      Write(a / "usr/bin/iron_man_2", BuildElf(spec));
    });
    bad("glibc-too-new", [&](const fs::path& a) {
      ElfSpec spec = Program();
      spec.version_needs[0].second.push_back("GLIBC_2.35");
      Write(a / "usr/bin/iron_man_2", BuildElf(spec));
    });
    bad("glibc-runtime-bundled", [&](const fs::path& a) {
      ElfSpec spec;
      spec.soname = "libc.so.6";
      Write(a / "usr/lib/libc.so.6", BuildElf(spec));
    });
    bad("bundled-cxx-too-old", [&](const fs::path& a) {
      ElfSpec spec = BundledCxx();
      spec.version_needs = {{"libc.so.6", {"GLIBC_2.14"}}, {"libstdc++.so.6", {"GLIBCXX_3.4.28", "CXXABI_1.3.12"}}};
      Write(a / "usr/lib/libstdc++.so.6", BuildElf(spec));
    });

    std::string manifest;
    for (const Fixture& fixture : fixtures_) {
      manifest += fixture.name + "\t" + std::to_string(fixture.expected_exit) + "\t" + isolation::Utf8(fixture.root) + "\n";
    }
    Write(base_ / "manifest.tsv", manifest);
    std::printf("  wrote %zu AppDir fixtures\n", fixtures_.size());
  }

 private:
  fs::path base_;
  std::vector<Fixture> fixtures_;
};

int WriteFixtures(const fs::path& directory) {
  std::error_code error;
  const fs::path absolute = fs::weakly_canonical(directory, error);
  fs::path validated;
  if (error || !isolation::ValidateIsolatedTestRoot(absolute, isolation::RepoRoot(), &validated) || !fs::is_directory(absolute) ||
      !fs::is_empty(absolute)) {
    std::printf("  FAIL: the fixture folder must be an empty folder outside the repository\n");
    return 1;
  }
  FixtureWriter(validated).WriteAll();
  return 0;
}

void TestElfFixtureWriter() {
  ElfSpec spec = FixtureWriter::Program();
  const std::string elf = BuildElf(spec);
  EXPECT(elf.size() > 64 && elf.compare(0, 4, "\x7f" "ELF", 4) == 0);
  EXPECT(elf.find("GLIBC_2.31") != std::string::npos && elf.find("$ORIGIN") != std::string::npos);
  EXPECT(ElfHash("GLIBC_2.2.5") == 0x09691a75u);
}

// ---------------------------------------------------------------------------------------------------------------------
// Vulkan layer policy

using iron_man_2::vulkan_layers::ClassifyLayer;
using iron_man_2::vulkan_layers::EnvironmentChange;
using iron_man_2::vulkan_layers::LayerKind;
using Environment = std::map<std::string, std::string>;

std::vector<EnvironmentChange> PlanFor(const Environment& environment, bool renderdoc_loaded = false) {
  return iron_man_2::vulkan_layers::PlanLayerEnvironment(
      [&](const std::string& name) -> std::optional<std::string> {
        const auto found = environment.find(name);
        return found == environment.end() ? std::nullopt : std::optional<std::string>(found->second);
      },
      renderdoc_loaded);
}

Environment ApplyChanges(Environment environment, const std::vector<EnvironmentChange>& changes) {
  for (const EnvironmentChange& change : changes) {
    if (change.value) {
      environment[change.name] = *change.value;
    } else {
      environment.erase(change.name);
    }
  }
  return environment;
}

const EnvironmentChange* FindChange(const std::vector<EnvironmentChange>& changes, const std::string& name) {
  for (const EnvironmentChange& change : changes) {
    if (change.name == name) return &change;
  }
  return nullptr;
}

void TestVulkanLayerPolicy() {
  namespace layers = iron_man_2::vulkan_layers;
  for (const char* name : {"VK_LAYER_VALVE_steam_overlay_64", "VK_LAYER_VALVE_steam_fossilize_32", "VK_LAYER_FROG_gamescope_wsi_x86_64",
                           "VK_LAYER_MESA_device_select", "VK_LAYER_MESA_overlay", "VK_LAYER_MANGOHUD_overlay_64",
                           "VK_LAYER_KHRONOS_synchronization2", "VK_LAYER_KHRONOS_shader_object", "VK_LAYER_OBS_HOOK"}) {
    EXPECT(ClassifyLayer(name) == LayerKind::kOther);
  }
  EXPECT(ClassifyLayer("VK_LAYER_RENDERDOC_Capture") == LayerKind::kRenderDoc);
  EXPECT(ClassifyLayer("*renderdoc*") == LayerKind::kRenderDoc);
  for (const char* name : {"VK_LAYER_KHRONOS_validation", "VK_LAYER_LUNARG_api_dump", "VK_LAYER_LUNARG_gfxreconstruct",
                           "VK_LAYER_GOOGLE_threading", "VK_LAYER_LUNARG_core_validation"}) {
    EXPECT(ClassifyLayer(name) == LayerKind::kDiagnostic);
  }

  // A clean environment: only the loader's own filter is added, and it names no legitimate layer.
  const auto clean = PlanFor({});
  EXPECT(clean.size() == 1);
  const EnvironmentChange* disable = FindChange(clean, layers::kLoaderLayersDisable);
  EXPECT(disable && disable->value);
  if (disable && disable->value) {
    EXPECT(*disable->value ==
           "VK_LAYER_KHRONOS_validation,VK_LAYER_LUNARG_*,VK_LAYER_GOOGLE_*,VK_LAYER_RENDERDOC_Capture");
    for (const std::string& name : layers::SplitList(*disable->value, ',')) EXPECT(ClassifyLayer(name) != LayerKind::kOther);
  }

  // The RenderDoc layer is enabled by a variable that outlives the capture that set it.
  const auto leftover = PlanFor({{layers::kRenderDocCapture, "1"}});
  const EnvironmentChange* capture = FindChange(leftover, layers::kRenderDocCapture);
  EXPECT(capture && !capture->value);

  // A capture the developer started has RenderDoc loaded into the process: nothing of it is touched.
  const auto attached = PlanFor({{layers::kRenderDocCapture, "1"}, {layers::kInstanceLayers, "VK_LAYER_RENDERDOC_Capture"}}, true);
  EXPECT(FindChange(attached, layers::kRenderDocCapture) == nullptr);
  EXPECT(FindChange(attached, layers::kInstanceLayers) == nullptr);
  const EnvironmentChange* attached_disable = FindChange(attached, layers::kLoaderLayersDisable);
  EXPECT(attached_disable && attached_disable->value && attached_disable->value->find("RENDERDOC") == std::string::npos);
  // ...while the other diagnostic layers stay out of that run.
  EXPECT(attached_disable && attached_disable->value && attached_disable->value->find("VK_LAYER_KHRONOS_validation") != std::string::npos);

  // Layers requested by name: the diagnostic ones go, the others stay in order.
  const auto requested = PlanFor({{layers::kInstanceLayers,
                                   "VK_LAYER_VALVE_steam_overlay_64:VK_LAYER_KHRONOS_validation:VK_LAYER_MESA_device_select:VK_LAYER_RENDERDOC_Capture"}});
  const EnvironmentChange* instance_layers = FindChange(requested, layers::kInstanceLayers);
  EXPECT(instance_layers && instance_layers->value && *instance_layers->value == "VK_LAYER_VALVE_steam_overlay_64:VK_LAYER_MESA_device_select");
  const auto only_diagnostic = PlanFor({{layers::kInstanceLayers, "VK_LAYER_KHRONOS_validation:VK_LAYER_LUNARG_api_dump"}});
  const EnvironmentChange* emptied = FindChange(only_diagnostic, layers::kInstanceLayers);
  EXPECT(emptied && !emptied->value);
  EXPECT(FindChange(PlanFor({{layers::kInstanceLayers, "VK_LAYER_VALVE_steam_overlay_64"}}), layers::kInstanceLayers) == nullptr);

  // The loader's enable list keeps legitimate layers and drops patterns that name a diagnostic one.
  const auto enabled = PlanFor({{layers::kLoaderLayersEnable, "*validation*,VK_LAYER_FROG_gamescope_wsi_x86_64,*RenderDoc*"}});
  const EnvironmentChange* enable = FindChange(enabled, layers::kLoaderLayersEnable);
  EXPECT(enable && enable->value && *enable->value == "VK_LAYER_FROG_gamescope_wsi_x86_64");

  // The player's own disable entries stay first and nothing is listed twice.
  const auto disabled = PlanFor({{layers::kLoaderLayersDisable, "VK_LAYER_MESA_overlay,VK_LAYER_KHRONOS_validation"}});
  const EnvironmentChange* merged = FindChange(disabled, layers::kLoaderLayersDisable);
  EXPECT(merged && merged->value &&
         *merged->value == "VK_LAYER_MESA_overlay,VK_LAYER_KHRONOS_validation,VK_LAYER_LUNARG_*,VK_LAYER_GOOGLE_*,VK_LAYER_RENDERDOC_Capture");

  // The layer search paths are the player's: never read, never changed.
  const auto paths = PlanFor({{"VK_LAYER_PATH", "/opt/layers"}, {"VK_ADD_LAYER_PATH", "/home/player/layers"}});
  EXPECT(FindChange(paths, "VK_LAYER_PATH") == nullptr && FindChange(paths, "VK_ADD_LAYER_PATH") == nullptr);

  // The same process asking twice, as a relaunched child does, changes nothing the second time.
  Environment environment = {{layers::kRenderDocCapture, "1"}, {layers::kInstanceLayers, "VK_LAYER_KHRONOS_validation:VK_LAYER_VALVE_steam_overlay_64"}};
  environment = ApplyChanges(environment, PlanFor(environment));
  EXPECT(environment.count(layers::kRenderDocCapture) == 0);
  EXPECT(environment[layers::kInstanceLayers] == "VK_LAYER_VALVE_steam_overlay_64");
  EXPECT(PlanFor(environment).empty());

  // A developer who wants a capture or validation says so for the run.
  EXPECT(PlanFor({{layers::kAllowDiagnosticLayers, "1"}, {layers::kRenderDocCapture, "1"}}).empty());
  EXPECT(!PlanFor({{layers::kAllowDiagnosticLayers, "0"}, {layers::kRenderDocCapture, "1"}}).empty());
  EXPECT(!PlanFor({{layers::kAllowDiagnosticLayers, ""}}).empty());

  // The real process: the Windows build has no Vulkan backend and keeps its environment as it is.
#if defined(_WIN32)
  const std::string before = isolation::GetEnvironment(layers::kRenderDocCapture);
  EXPECT(iron_man_2::ApplyVulkanLayerPolicy().empty());
  EXPECT(isolation::GetEnvironment(layers::kRenderDocCapture) == before);
#endif
}

void TestRelaunchCommand() {
  using iron_man_2::MakeRelaunchCommand;
  const std::string mounted = "/tmp/.mount_IronMa1x2y3/usr/bin/iron_man_2";
  const std::string image = "/home/player/Games/IronMan2Recompiled-v0.1.0-x86_64.AppImage";
  const std::vector<std::string> args = {mounted, "--user_data_root=/home/player/dados \xC3\xA9", "--fullscreen"};

  const auto inside = MakeRelaunchCommand(args, image.c_str(), mounted, "--restarted");
  EXPECT(inside && inside->executable == image);
  EXPECT(inside && inside->argv.size() == 4 && inside->argv[0] == image && inside->argv[1] == args[1] &&
         inside->argv[2] == args[2] && inside->argv[3] == "--restarted");

  const auto outside = MakeRelaunchCommand(args, nullptr, "/opt/im2/iron_man_2", "--restarted");
  EXPECT(outside && outside->executable == "/opt/im2/iron_man_2" && outside->argv[0] == "/opt/im2/iron_man_2");
  const auto blank = MakeRelaunchCommand(args, "", "/opt/im2/iron_man_2", "--restarted");
  EXPECT(blank && blank->executable == "/opt/im2/iron_man_2");

  EXPECT(!MakeRelaunchCommand({}, image.c_str(), mounted, "--restarted"));
  EXPECT(!MakeRelaunchCommand(args, nullptr, "", "--restarted"));
}

// ---------------------------------------------------------------------------------------------------------------------
// Application icon and desktop entry

struct PngFacts {
  bool valid = false;
  uint32_t width = 0, height = 0;
  int depth = 0, color_type = -1;
  size_t size = 0;
  bool has_data = false, has_text = false;
};

PngFacts ReadPngFacts(const fs::path& path) {
  PngFacts facts;
  std::ifstream in(path, std::ios::binary);
  std::ostringstream stream;
  stream << in.rdbuf();
  const std::string bytes = stream.str();
  facts.size = bytes.size();
  static constexpr char kSignature[] = "\x89PNG\r\n\x1a\n";
  if (bytes.size() < 8 + 25 || bytes.compare(0, 8, kSignature, 8) != 0) return facts;
  auto big_endian = [&](size_t at) {
    return (uint32_t(uint8_t(bytes[at])) << 24) | (uint32_t(uint8_t(bytes[at + 1])) << 16) |
           (uint32_t(uint8_t(bytes[at + 2])) << 8) | uint32_t(uint8_t(bytes[at + 3]));
  };
  size_t at = 8;
  bool first = true, ended = false;
  while (at + 12 <= bytes.size()) {
    const uint32_t length = big_endian(at);
    if (length > bytes.size() || at + 12 + length > bytes.size()) return facts;
    const std::string type = bytes.substr(at + 4, 4);
    const uint32_t crc = blob::pipeline_cache_blob::Crc32(reinterpret_cast<const uint8_t*>(bytes.data() + at + 4), 4 + length);
    if (crc != big_endian(at + 8 + length)) return facts;
    if (first) {
      if (type != "IHDR" || length != 13) return facts;
      facts.width = big_endian(at + 8);
      facts.height = big_endian(at + 12);
      facts.depth = uint8_t(bytes[at + 16]);
      facts.color_type = uint8_t(bytes[at + 17]);
      first = false;
    }
    facts.has_data = facts.has_data || type == "IDAT";
    facts.has_text = facts.has_text || type == "tEXt" || type == "iTXt" || type == "zTXt";
    at += 12 + length;
    if (type == "IEND") {
      ended = true;
      break;
    }
  }
  facts.valid = ended && at == bytes.size();
  return facts;
}

void TestApplicationIcon() {
  const fs::path root(IM2_REPO_ROOT);
  const fs::path icon_path = root / "packaging/icons/app-icon-256.png";
  EXPECT(fs::is_regular_file(icon_path));
  const PngFacts icon = ReadPngFacts(icon_path);
  EXPECT(icon.valid);
  EXPECT(icon.width == 256 && icon.height == 256);
  EXPECT(icon.depth == 8 && (icon.color_type == 2 || icon.color_type == 6));
  EXPECT(icon.has_data && !icon.has_text);
  EXPECT(icon.size > 1024 && icon.size <= 512 * 1024);
  {
    std::ifstream in(icon_path, std::ios::binary);
    std::ostringstream stream;
    stream << in.rdbuf();
    const std::string bytes = stream.str();
    for (const char* local : {"/home/", "C:\\", "Users", "S:\\", "VisualStudio"}) EXPECT(!Has(bytes, local));
  }

  // The checker rejects what the real icon is not.
  EXPECT(!ReadPngFacts(root / "packaging/linux/AppRun").valid);
  EXPECT(!ReadPngFacts(root / "packaging/icons/missing.png").valid);

  const std::string desktop = ReadText(root / "packaging/linux/io.github.saulob.iron-man-2-recompiled.desktop");
  const std::string platform = ReadText(root / "src/platform.cpp");
  const std::string window = ReadText(root / "src/window_host.h");
  EXPECT(Has(desktop, "\nIcon=iron_man_2\n"));
  EXPECT(Has(desktop, "\nExec=iron_man_2\n"));
  EXPECT(Has(desktop, "\nName=Iron Man 2 Recompiled\n"));
  EXPECT(Has(window, "kWindowTitle[] = \"Iron Man 2 Recompiled\""));
  EXPECT(Has(desktop, "\nStartupWMClass=io.github.saulob.iron-man-2-recompiled\n"));
  EXPECT(Has(platform, "constexpr char kApplicationId[] = \"io.github.saulob.iron-man-2-recompiled\";"));
  EXPECT(Has(desktop, "\nCategories=Game;\n") && Has(desktop, "\nTerminal=false\n") && Has(desktop, "\nType=Application\n"));
  EXPECT(!Has(desktop, "applications-games"));
  for (const char* local : {"/home/", "C:\\", "/mnt/", "Users"}) EXPECT(!Has(desktop, local));

  // The program looks for its window icon where the AppDir puts it, and the packaging and the gate agree.
  EXPECT(Has(platform, "\"hicolor\" / \"256x256\" / \"apps\" / \"iron_man_2.png\""));
  const std::string package = ReadText(root / "tools/package-linux.sh");
  const std::string gate = ReadText(root / "tools/check-appdir.sh");
  EXPECT(Has(package, "usr/share/icons/hicolor/256x256/apps\"") && Has(package, "\"$ICON_DIR/$EXE.png\""));
  EXPECT(Has(package, "packaging/icons/app-icon-256.png"));
  EXPECT(Has(package, "sed \"s/@VERSION@/$VERSION/g\" \"$ROOT/packaging/linux/README.txt\""));
  EXPECT(Has(ReadText(root / "packaging/linux/README.txt"), "IronMan2Recompiled-v@VERSION@-x86_64.AppImage"));
  EXPECT(Has(gate, "usr/share/icons/hicolor/256x256/apps/$EXE.png"));
  EXPECT(Has(gate, "check_png"));
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string(argv[1]) == "--write-fixtures") {
    return WriteFixtures(argv[2]);
  }
  std::printf("Pipeline cache blob\n");
  TestBlobFormat();
  TestBlobFiles();
  std::printf("Patch series\n");
  TestPatchSeries();
  std::printf("AppImage runtime pin\n");
  TestAppImageRuntimePin();
  std::printf("Prepared Linux tree\n");
  TestPreparedLinuxTree();
#if defined(_WIN32)
  std::printf("RenderDoc detection\n");
  TestRenderDocDetectionPolicy();
  TestLoadExistingTakesAReference();
#endif
  std::printf("Vulkan layer policy\n");
  TestVulkanLayerPolicy();
  std::printf("Relaunch command\n");
  TestRelaunchCommand();
  std::printf("Application icon\n");
  TestApplicationIcon();
  std::printf("AppDir fixtures\n");
  TestElfFixtureWriter();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
