// Shader storage integrity: the checks the Direct3D 12 and Vulkan loaders run on the guest shader file (.xsh) and the
// pipeline description file (.xpso) before they read or allocate, on the helper exactly as patch 0198 ships it, on real
// files in an isolated folder, and on the sources the Windows and Linux patch series produce.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include "gpu/xenos/shader_storage_validation.h"

#include "test_isolation.h"

namespace {

namespace storage = rex::gpu::shader_storage;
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

bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

using Bytes = std::vector<uint8_t>;

void Append(Bytes& bytes, const void* data, size_t size) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  bytes.insert(bytes.end(), p, p + size);
}

bool WriteFile(const fs::path& path, const Bytes& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  return bool(out);
}

Bytes ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// What the loaders pass: the Vulkan and the Direct3D 12 values of the two versions that were folded into one with max().
constexpr uint32_t kD3d12Description = 0x20210425, kD3d12Translator = 0x20260226;
constexpr uint32_t kVulkanDescription = 0x20260228, kVulkanTranslator = 12;
constexpr size_t kDescriptionSize = 200, kStoredDescriptionSize = 208;

storage::PipelineStorageHeader Expected(uint32_t api = 0x4F525844, uint32_t description = kD3d12Description,
                                        uint32_t translator = kD3d12Translator) {
  return storage::MakePipelineStorageHeader(api, description, translator, kDescriptionSize, kStoredDescriptionSize);
}

storage::PipelineStorageStatus Check(const storage::PipelineStorageHeader& stored,
                                     const storage::PipelineStorageHeader& expected, uint64_t size = 4096) {
  return storage::CheckPipelineStorageHeader(stored, expected, size);
}

// ---------------------------------------------------------------------------------------------------------------------

void TestStoredShaderBounds() {
  using S = storage::StoredShaderStatus;
  const uint64_t big = uint64_t(1) << 40;
  EXPECT(storage::kMaxUcodeDwordCount == 0xFFFF);
  EXPECT(storage::CheckStoredShader(0, 100, 100) == S::kOk);
  EXPECT(storage::CheckStoredShader(1, 104, 100) == S::kOk);
  EXPECT(storage::CheckStoredShader(1, 103, 100) == S::kTruncated);
  EXPECT(storage::CheckStoredShader(storage::kMaxUcodeDwordCount, big, 12) == S::kOk);
  EXPECT(storage::CheckStoredShader(storage::kMaxUcodeDwordCount + 1, big, 12) == S::kTooLarge);
  // The count is a 31-bit field: the largest value a file can hold would have been a 8 GiB allocation.
  EXPECT(storage::CheckStoredShader(0x7FFFFFFFu, big, 12) == S::kTooLarge);
  EXPECT(storage::CheckStoredShader(std::numeric_limits<uint64_t>::max(), big, 12) == S::kTooLarge);
  // Nothing wraps: a record that starts past the end of the file, or a huge offset, is truncated.
  EXPECT(storage::CheckStoredShader(storage::kMaxUcodeDwordCount, 10, 12) == S::kTruncated);
  EXPECT(storage::CheckStoredShader(0, 10, 12) == S::kTruncated);
  const uint64_t top = std::numeric_limits<uint64_t>::max();
  const uint64_t max_bytes = uint64_t(storage::kMaxUcodeDwordCount) * sizeof(uint32_t);
  EXPECT(storage::CheckStoredShader(storage::kMaxUcodeDwordCount, top, top - max_bytes) == S::kOk);
  EXPECT(storage::CheckStoredShader(storage::kMaxUcodeDwordCount, top, top - max_bytes + 1) == S::kTruncated);
  EXPECT(storage::CheckStoredShader(2, top, top) == S::kTruncated);
  EXPECT(storage::CheckStoredShader(0, top, top) == S::kOk);
  EXPECT(std::strlen(storage::StoredShaderStatusName(S::kTooLarge)) > 0);
  EXPECT(std::string(storage::StoredShaderStatusName(S::kTruncated)) != storage::StoredShaderStatusName(S::kTooLarge));
}

void TestPipelineStorageIdentity() {
  using P = storage::PipelineStorageStatus;
  const storage::PipelineStorageHeader expected = Expected();
  EXPECT(sizeof(storage::PipelineStorageHeader) == 32);
  EXPECT(Check(expected, expected) == P::kOk);

  // Each component decides alone.
  storage::PipelineStorageHeader other = expected;
  other.description_version += 1;
  EXPECT(Check(other, expected) == P::kOtherDescriptionVersion);
  other = expected;
  other.translator_version += 1;
  EXPECT(Check(other, expected) == P::kOtherTranslatorVersion);
  other = expected;
  other.magic_api ^= 1;
  EXPECT(Check(other, expected) == P::kOtherApi);
  other = expected;
  other.magic ^= 1;
  EXPECT(Check(other, expected) == P::kNotStorage);
  other = expected;
  other.format_version += 1;
  EXPECT(Check(other, expected) == P::kOtherFormat);
  other = expected;
  other.reserved = 1;
  EXPECT(Check(other, expected) == P::kOtherFormat);
  other = expected;
  other.description_size += 4;
  EXPECT(Check(other, expected) == P::kOtherLayout);
  other = expected;
  other.stored_description_size += 4;
  EXPECT(Check(other, expected) == P::kOtherLayout);
  EXPECT(Check(expected, expected, storage::kMaxPipelineStorageBytes) == P::kOk);
  EXPECT(Check(expected, expected, storage::kMaxPipelineStorageBytes + 1) == P::kTooLarge);

  // The failure of the folded identity: a translator version raised below the description version changed nothing,
  // and neither did the other way round, because only the larger of the two was stored.
  for (const auto& versions : {std::make_pair(kVulkanDescription, kVulkanTranslator),
                               std::make_pair(kD3d12Description, kD3d12Translator)}) {
    const uint32_t description = versions.first, translator = versions.second;
    const storage::PipelineStorageHeader now = Expected(1, description, translator);
    const storage::PipelineStorageHeader translator_raised = Expected(1, description, translator + 1);
    const storage::PipelineStorageHeader description_raised = Expected(1, description + 1, translator);
    EXPECT(Check(translator_raised, now) == P::kOtherTranslatorVersion);
    EXPECT(Check(description_raised, now) == P::kOtherDescriptionVersion);
  }
  EXPECT(std::max(kVulkanDescription, kVulkanTranslator) == std::max(kVulkanDescription, kVulkanTranslator + 1));
  EXPECT(Check(Expected(1, kVulkanDescription, kVulkanTranslator + 1), Expected(1, kVulkanDescription, kVulkanTranslator)) ==
         P::kOtherTranslatorVersion);
  EXPECT(std::max(kD3d12Description, kD3d12Translator) == std::max(kD3d12Description - 1, kD3d12Translator));
  EXPECT(Check(Expected(0x4F525844, kD3d12Description - 1, kD3d12Translator), Expected()) == P::kOtherDescriptionVersion);

  const char* names[] = {storage::PipelineStorageStatusName(P::kOk),
                         storage::PipelineStorageStatusName(P::kNotStorage),
                         storage::PipelineStorageStatusName(P::kOtherFormat),
                         storage::PipelineStorageStatusName(P::kOtherApi),
                         storage::PipelineStorageStatusName(P::kOtherDescriptionVersion),
                         storage::PipelineStorageStatusName(P::kOtherTranslatorVersion),
                         storage::PipelineStorageStatusName(P::kOtherLayout),
                         storage::PipelineStorageStatusName(P::kTooLarge)};
  for (size_t i = 0; i < std::size(names); ++i) {
    for (size_t j = i + 1; j < std::size(names); ++j) EXPECT(std::string(names[i]) != names[j]);
  }
}

void TestPipelineStorageEntryCount() {
  const size_t header = sizeof(storage::PipelineStorageHeader), entry = 208;
  EXPECT(storage::PipelineStorageEntryCount(0, header, entry) == 0);
  EXPECT(storage::PipelineStorageEntryCount(uint64_t(header) - 1, header, entry) == 0);
  EXPECT(storage::PipelineStorageEntryCount(uint64_t(header), header, entry) == 0);
  EXPECT(storage::PipelineStorageEntryCount(uint64_t(header + entry), header, entry) == 1);
  EXPECT(storage::PipelineStorageEntryCount(uint64_t(header + entry * 3 + entry - 1), header, entry) == 3);
  EXPECT(storage::PipelineStorageEntryCount(uint64_t(header + entry), header, 0) == 0);
}

// Real files: a header written by one build is read back and judged by another.
void TestPipelineStorageFiles(const isolation::IsolatedTempDir& dir) {
  using P = storage::PipelineStorageStatus;
  const auto read_header = [](const fs::path& path, storage::PipelineStorageHeader& header) {
    std::ifstream in(path, std::ios::binary);
    in.read(reinterpret_cast<char*>(&header), std::streamsize(sizeof(header)));
    return size_t(in.gcount()) == sizeof(header);
  };
  const auto judge = [&](const fs::path& path, const storage::PipelineStorageHeader& expected) {
    storage::PipelineStorageHeader stored = {};
    if (!read_header(path, stored)) return P::kNotStorage;
    return Check(stored, expected, fs::file_size(path));
  };

  const Bytes entries(kStoredDescriptionSize * 3, 0x5A);
  const fs::path current = dir.Child("current.xpso");
  Bytes file;
  const storage::PipelineStorageHeader written = Expected(0x54525844);
  Append(file, &written, sizeof(written));
  Append(file, entries.data(), entries.size());
  EXPECT(WriteFile(current, file));
  EXPECT(judge(current, Expected(0x54525844)) == P::kOk);
  EXPECT(storage::PipelineStorageEntryCount(int64_t(fs::file_size(current)), sizeof(written), kStoredDescriptionSize) == 3);

  // Raising either version, or building for another renderer path, invalidates the file; nothing else changes.
  EXPECT(judge(current, Expected(0x54525844, kD3d12Description + 1)) == P::kOtherDescriptionVersion);
  EXPECT(judge(current, Expected(0x54525844, kD3d12Description, kD3d12Translator + 1)) == P::kOtherTranslatorVersion);
  EXPECT(judge(current, Expected(0x4F525844)) == P::kOtherApi);
  EXPECT(judge(current, storage::MakePipelineStorageHeader(0x54525844, kD3d12Description, kD3d12Translator,
                                                          kDescriptionSize + 8, kStoredDescriptionSize + 8)) ==
         P::kOtherLayout);

  // A file cut inside the header is not a cache; one cut inside the last record keeps the whole records before it.
  Bytes cut_header(file.begin(), file.begin() + 17);
  const fs::path cut_header_file = dir.Child("cut-header.xpso");
  EXPECT(WriteFile(cut_header_file, cut_header));
  EXPECT(judge(cut_header_file, Expected(0x54525844)) == P::kNotStorage);
  Bytes cut_record(file.begin(), file.end() - 40);
  const fs::path cut_record_file = dir.Child("cut-record.xpso");
  EXPECT(WriteFile(cut_record_file, cut_record));
  EXPECT(judge(cut_record_file, Expected(0x54525844)) == P::kOk);
  EXPECT(storage::PipelineStorageEntryCount(int64_t(fs::file_size(cut_record_file)), sizeof(written),
                                            kStoredDescriptionSize) == 2);

  // The file the old loaders wrote: three words, the third being max() of both versions. It is never reused.
  Bytes legacy;
  const uint32_t legacy_words[3] = {storage::kPipelineStorageMagic, 0x54525844, 0x26022620u};
  Append(legacy, legacy_words, sizeof(legacy_words));
  Append(legacy, entries.data(), entries.size());
  const fs::path legacy_file = dir.Child("legacy.xpso");
  EXPECT(WriteFile(legacy_file, legacy));
  EXPECT(judge(legacy_file, Expected(0x54525844)) == P::kOtherFormat);
  const fs::path legacy_empty = dir.Child("legacy-empty.xpso");
  EXPECT(WriteFile(legacy_empty, Bytes(reinterpret_cast<const uint8_t*>(legacy_words),
                                       reinterpret_cast<const uint8_t*>(legacy_words) + sizeof(legacy_words))));
  EXPECT(judge(legacy_empty, Expected(0x54525844)) == P::kNotStorage);

  // Garbage of the size of a header, and an empty file.
  const fs::path garbage = dir.Child("garbage.xpso");
  EXPECT(WriteFile(garbage, Bytes(64, 0xFF)));
  EXPECT(judge(garbage, Expected()) == P::kNotStorage);
  const fs::path empty = dir.Child("empty.xpso");
  EXPECT(WriteFile(empty, Bytes()));
  EXPECT(judge(empty, Expected()) == P::kNotStorage);
  EXPECT(ReadFile(current) == file);
}

// The guest shader file: what the loaders keep when a record is forged or cut. The walk is the loaders' loop.
struct StoredRecord {
  uint64_t hash;
  uint32_t count_and_type;
};

Bytes ShaderFile(const std::vector<std::pair<uint32_t, uint32_t>>& records /* count in the header, dwords written */) {
  Bytes bytes;
  const uint32_t header[2] = {0x48534558, 0x20201219};
  Append(bytes, header, sizeof(header));
  for (const auto& record : records) {
    StoredRecord stored = {0x1234567890ABCDEFull, record.first};
    Append(bytes, &stored.hash, 8);
    Append(bytes, &stored.count_and_type, 4);
    Bytes ucode(size_t(record.second) * 4, 0x11);
    Append(bytes, ucode.data(), ucode.size());
  }
  return bytes;
}

struct Walk {
  uint64_t valid_bytes = 0;
  int loaded = 0;
  storage::StoredShaderStatus stopped = storage::StoredShaderStatus::kOk;
};

Walk WalkShaderFile(const Bytes& file) {
  Walk walk;
  walk.valid_bytes = 8;
  constexpr uint64_t kRecordHeader = 12;
  while (walk.valid_bytes + kRecordHeader <= file.size()) {
    uint32_t count_and_type;
    std::memcpy(&count_and_type, file.data() + walk.valid_bytes + 8, 4);
    const uint32_t count = count_and_type & 0x7FFFFFFFu;
    const storage::StoredShaderStatus status =
        storage::CheckStoredShader(count, file.size(), walk.valid_bytes + kRecordHeader);
    if (status != storage::StoredShaderStatus::kOk) {
      walk.stopped = status;
      break;
    }
    walk.valid_bytes += kRecordHeader + uint64_t(count) * 4;
    ++walk.loaded;
  }
  return walk;
}

void TestShaderStorageRecords(const isolation::IsolatedTempDir& dir) {
  using S = storage::StoredShaderStatus;
  const fs::path path = dir.Child("records.xsh");

  Bytes good = ShaderFile({{4, 4}, {0, 0}, {300, 300}, {storage::kMaxUcodeDwordCount, storage::kMaxUcodeDwordCount}});
  EXPECT(WriteFile(path, good));
  Walk walk = WalkShaderFile(ReadFile(path));
  EXPECT(walk.loaded == 4 && walk.valid_bytes == good.size() && walk.stopped == S::kOk);

  // A forged count never reaches an allocation, and the records before it are kept.
  for (uint32_t forged : {storage::kMaxUcodeDwordCount + 1, 0x00100000u, 0x7FFFFFFFu}) {
    Bytes bad = ShaderFile({{4, 4}, {8, 8}});
    const uint64_t first_end = 8 + 12 + 16;
    const uint32_t forged_field = forged;
    std::memcpy(bad.data() + first_end + 8, &forged_field, 4);
    walk = WalkShaderFile(bad);
    EXPECT(walk.loaded == 1 && walk.valid_bytes == first_end && walk.stopped == S::kTooLarge);
  }

  // A record cut by a crash while it was written: the whole ones before it are kept, and the tail is dropped.
  Bytes cut = ShaderFile({{4, 4}, {500, 500}});
  cut.resize(cut.size() - 7);
  walk = WalkShaderFile(cut);
  EXPECT(walk.loaded == 1 && walk.valid_bytes == 8 + 12 + 16 && walk.stopped == S::kTruncated);

  // Declared larger than the bytes that follow, but within the limit: truncated, not read.
  Bytes short_record = ShaderFile({{4, 4}, {1000, 3}});
  walk = WalkShaderFile(short_record);
  EXPECT(walk.loaded == 1 && walk.stopped == S::kTruncated);

  // A header cut inside the record header is the end of the file, not a record.
  Bytes cut_record_header = ShaderFile({{4, 4}});
  cut_record_header.insert(cut_record_header.end(), 5, 0);
  walk = WalkShaderFile(cut_record_header);
  EXPECT(walk.loaded == 1 && walk.valid_bytes == 8 + 12 + 16 && walk.stopped == S::kOk);

  // The loaders read at most this much for any record.
  EXPECT(uint64_t(storage::kMaxUcodeDwordCount) * sizeof(uint32_t) < (uint64_t(1) << 19));
}

// ---------------------------------------------------------------------------------------------------------------------
// The patches and the sources they produce

std::string NewFileFromPatch(const std::string& patch, const std::string& path) {
  const std::string marker = "+++ b/" + path + "\n";
  size_t at = patch.find(marker);
  if (at == std::string::npos) return {};
  at = patch.find('\n', patch.find("@@", at)) + 1;
  size_t end = patch.find("\ndiff --git", at);
  std::string body = patch.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
  std::string out;
  std::istringstream lines(body);
  for (std::string line; std::getline(lines, line);) {
    if (!line.empty() && line[0] == '+') out += line.substr(1) + "\n";
  }
  return out;
}

std::vector<std::string> FilesOfPatch(const std::string& patch) {
  std::vector<std::string> files;
  std::istringstream lines(patch);
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind("diff --git a/", 0) == 0) files.push_back(line.substr(13, line.find(" b/") - 13));
  }
  return files;
}

size_t Find(const std::string& text, const std::string& part) { return text.find(part); }

bool ChangedLinesHave(const std::string& patch, const std::string& part) {
  std::istringstream lines(patch);
  for (std::string line; std::getline(lines, line);) {
    if (line.size() > 1 && (line[0] == '+' || line[0] == '-') && line[1] != line[0] && line.find(part) != std::string::npos) {
      return true;
    }
  }
  return false;
}

// The loader of one renderer: validated before it reads, allocates or loads, and with nothing left of the folded identity.
void ExpectLoader(const std::string& source, const std::string& translator, const char* name) {
  const size_t check = Find(source, "shader_storage::CheckStoredShader(");
  const size_t resize = Find(source, "ucode_dwords.resize(shader_header.ucode_dword_count)");
  const size_t load = Find(source, "LoadShader(shader_header.type, ucode_dwords.data()");
  std::printf("  %s: loader order check %zu < %zu < %zu\n", name, check, resize, load);
  EXPECT(check != std::string::npos && resize != std::string::npos && load != std::string::npos);
  EXPECT(check < resize && resize < load);
  EXPECT(source.find("break;", check) < resize);
  EXPECT(Has(source, "shader_storage::MakePipelineStorageHeader("));
  EXPECT(Has(source, "PipelineDescription::kVersion"));
  EXPECT(Has(source, translator));
  EXPECT(Has(source, "sizeof(PipelineDescription)"));
  EXPECT(Has(source, "sizeof(PipelineStoredDescription)"));
  EXPECT(Has(source, "shader_storage::CheckPipelineStorageHeader("));
  EXPECT(Has(source, "shader_storage::PipelineStorageEntryCount("));
  EXPECT(Has(source, "pipeline_storage_file_header = pipeline_storage_expected_header;"));
  EXPECT(Has(source, "shader_storage::PipelineStorageStatusName(pipeline_storage_status)"));
  EXPECT(Has(source, "shader_storage::StoredShaderStatusName(shader_status)"));
  EXPECT(!Has(source, "std::max(PipelineDescription::kVersion"));
  EXPECT(!Has(source, "pipeline_storage_version_swapped"));
  EXPECT(!Has(source, "pipeline_storage_magic ="));
  // The shader file keeps its own format version: a translator change must not discard guest microcode.
  EXPECT(Has(source, "shader_storage_file_header.version == ShaderStoredHeader::kVersion"));
}

void TestPatches() {
  const fs::path patches(IM2_PATCH_DIR);
  const std::string shared = ReadText(patches / "0198-shader-storage-validation.patch");
  const std::string d3d12 = ReadText(patches / "0199-d3d12-shader-storage-integrity.windows.patch");
  const std::string vulkan = ReadText(patches / "0200-vulkan-shader-storage-integrity.linux.patch");
  const std::string inventory = ReadText(patches / "patches.txt");

  // The series are kept apart: the helper is shared, each renderer's loader is patched in its own series.
  EXPECT(FilesOfPatch(shared) == std::vector<std::string>{"src/gpu/xenos/shader_storage_validation.h"});
  EXPECT(FilesOfPatch(d3d12) == std::vector<std::string>{"src/gpu/xenos/d3d12/pipeline_cache.cpp"});
  EXPECT(FilesOfPatch(vulkan) == std::vector<std::string>{"src/gpu/xenos/vulkan/pipeline_cache.cpp"});
  EXPECT(Has(inventory, "0198-shader-storage-validation.patch") && Has(inventory, "windows,linux  rexgpu-xenos-null,rexgpu-xenos-vulkan,rexgpu-xenos-d3d12 iron-man-2 pair:0199,0200"));
  EXPECT(Has(inventory, "0199-d3d12-shader-storage-integrity.windows.patch") && Has(inventory, "windows        rexgpu-xenos-d3d12                       iron-man-2 pair:0198"));
  EXPECT(Has(inventory, "0200-vulkan-shader-storage-integrity.linux.patch") && Has(inventory, "linux          rexgpu-xenos-vulkan                      iron-man-2 pair:0198"));

  // Both loaders compare each version on its own and validate before reading.
  EXPECT(Has(d3d12, "+#include \"gpu/xenos/shader_storage_validation.h\""));
  EXPECT(Has(d3d12, "-  const u32 pipeline_storage_version =\n-      std::max(PipelineDescription::kVersion, DXBCShaderTranslator::Modification::kVersion);"));
  EXPECT(Has(d3d12, "+          DXBCShaderTranslator::Modification::kVersion, sizeof(PipelineDescription),"));
  EXPECT(Has(vulkan, "+#include \"gpu/xenos/shader_storage_validation.h\""));
  EXPECT(Has(vulkan, "-  const u32 pipeline_storage_version =\n-      std::max(PipelineDescription::kVersion, SPIRVShaderTranslator::Modification::kVersion);"));
  EXPECT(Has(vulkan, "+          SPIRVShaderTranslator::Modification::kVersion, sizeof(PipelineDescription),"));
  EXPECT(!Has(d3d12, "+  const uint32_t pipeline_storage_version_swapped"));
  EXPECT(!Has(vulkan, "+  const uint32_t pipeline_storage_version_swapped"));
  // Only the pipeline description file changes identity: the guest microcode file and the driver cache (patch 0196) do not.
  for (const std::string* patch : {&d3d12, &vulkan}) {
    EXPECT(!ChangedLinesHave(*patch, "ShaderStoredHeader::kVersion"));
    EXPECT(!ChangedLinesHave(*patch, "PipelineCacheIdentity") && !ChangedLinesHave(*patch, "driver_pipeline_cache"));
    EXPECT(!ChangedLinesHave(*patch, "shader_storage_file_header.version_swapped"));
  }

  // The helper the test compiles is the helper in the patch.
  const std::string patched_helper = NewFileFromPatch(shared, "src/gpu/xenos/shader_storage_validation.h");
  EXPECT(!patched_helper.empty());
  EXPECT(patched_helper == ReadText(IM2_SHADER_STORAGE_HEADER));
}

void TestPatchedSources() {
  const fs::path sdk(IM2_SDK_SOURCE_DIR);
  const std::string helper = ReadText(sdk / "src/gpu/xenos/shader_storage_validation.h");
  if (helper.empty()) {
    std::printf("  Patched Windows source: NOT RUN (the source tree has not received patch 0198)\n");
  } else {
    EXPECT(helper == ReadText(IM2_SHADER_STORAGE_HEADER));
    ExpectLoader(ReadText(sdk / "src/gpu/xenos/d3d12/pipeline_cache.cpp"), "DXBCShaderTranslator::Modification::kVersion",
                 "Direct3D 12");
  }

  const std::string linux_root = isolation::GetEnvironment("IM2_LINUX_PREPARED_DIR");
  if (linux_root.empty()) {
    std::printf("  Prepared Linux tree: NOT RUN (IM2_LINUX_PREPARED_DIR is not set)\n");
    return;
  }
  const fs::path tree(linux_root);
  EXPECT(ReadText(tree / "src/gpu/xenos/shader_storage_validation.h") == ReadText(IM2_SHADER_STORAGE_HEADER));
  ExpectLoader(ReadText(tree / "src/gpu/xenos/vulkan/pipeline_cache.cpp"), "SPIRVShaderTranslator::Modification::kVersion",
               "Vulkan");
  // The driver pipeline cache of patch 0196 is untouched.
  const std::string vulkan = ReadText(tree / "src/gpu/xenos/vulkan/pipeline_cache.cpp");
  EXPECT(Has(vulkan, "ReadPipelineCacheFile(driver_pipeline_cache_path_, identity, payload)"));
  EXPECT(Has(vulkan, "WritePipelineCacheFileAtomic("));
  EXPECT(Has(ReadText(tree / "src/gpu/xenos/vulkan/pipeline_cache_blob.h"), "kFormatVersion = 1;"));
}

}  // namespace

int main() {
  isolation::IsolatedTempDir dir("im2-shader-storage");
  if (!dir.ok()) {
    std::printf("BLOCKED_BY_ENVIRONMENT: no isolated temporary directory\n");
    return isolation::kBlockedExitCode;
  }
  TestStoredShaderBounds();
  TestPipelineStorageIdentity();
  TestPipelineStorageEntryCount();
  TestPipelineStorageFiles(dir);
  TestShaderStorageRecords(dir);
  TestPatches();
  TestPatchedSources();
  const bool cleaned = dir.Cleanup();
  EXPECT(cleaned);
  std::printf("shader_storage_tests: %s (%d checks, %d failed)\n", g_failures ? "FAILED" : "passed", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
