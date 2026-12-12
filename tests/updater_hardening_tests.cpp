// Updater hardening: release metadata, strict checksums, address policy, ZIP safety, staging, the install
// transaction with its journal, lock, preflight, rollback and recovery. Headless; every file lives in an isolated
// temporary directory, and the temporary folder the updater sees is redirected into it.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <map>
#include <string>
#include <thread>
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
#include <winioctl.h>
#endif

#include "runtime_package_fixture.h"
#include "test_isolation.h"
#include "updater/github_release.h"
#include "updater/install_transaction.h"
#include "updater/sha256.h"
#include "updater/third_party/miniz/miniz.h"
#include "updater/update_job.h"
#include "updater/update_journal.h"
#include "updater/update_paths.h"
#include "updater/update_zip.h"
#include "updater/url_policy.h"

using namespace trg::update;
namespace isolation = iron_man_2::test_isolation;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

isolation::TestSandbox g_sandbox;
std::filesystem::path g_root;
std::filesystem::path g_temp;

void WriteFile(const std::filesystem::path& path, const std::string& content) {
  if (!g_sandbox.Owns(path)) {
    std::printf("BLOCKED: write outside the sandbox\n");
    std::exit(isolation::kBlockedExitCode);
  }
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(content.data(), std::streamsize(content.size()));
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

std::filesystem::path NewDir(const std::string& name) {
  const std::filesystem::path path = g_root / name;
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  return path;
}

struct ZipEntry {
  std::string name;
  std::string content;
  int level = MZ_BEST_COMPRESSION;
};

std::string MakeZip(const std::vector<ZipEntry>& entries) {
  mz_zip_archive archive{};
  if (mz_zip_writer_init_heap(&archive, 0, 0) == MZ_FALSE) {
    return {};
  }
  for (const ZipEntry& entry : entries) {
    if (mz_zip_writer_add_mem(&archive, entry.name.c_str(), entry.content.data(), entry.content.size(),
                              mz_uint(entry.level)) == MZ_FALSE) {
      mz_zip_writer_end(&archive);
      return {};
    }
  }
  void* data = nullptr;
  size_t size = 0;
  std::string result;
  if (mz_zip_writer_finalize_heap_archive(&archive, &data, &size) != MZ_FALSE) {
    result.assign(static_cast<const char*>(data), size);
    mz_free(data);
  }
  mz_zip_writer_end(&archive);
  return result;
}

// Rewrites a 32-bit field of the index-th central directory header (external attributes at 38, uncompressed size
// at 24), as a hand-made archive would carry it.
bool PatchCentral(std::string& zip, size_t index, size_t offset, std::uint32_t value) {
  size_t at = 0;
  for (size_t found = 0;; ++found) {
    at = zip.find(std::string("PK\x01\x02", 4), at);
    if (at == std::string::npos || at + offset + 4 > zip.size()) {
      return false;
    }
    if (found == index) {
      break;
    }
    at += 4;
  }
  for (int i = 0; i < 4; ++i) {
    zip[at + offset + size_t(i)] = char((value >> (8 * i)) & 0xff);
  }
  return true;
}

bool Extracts(const std::string& bytes, const ZipLimits& limits = {}, std::string* reason = nullptr,
              const std::function<bool()>& cancelled = {}) {
  static int counter = 0;
  const std::filesystem::path base = NewDir("zip-" + std::to_string(++counter));
  WriteFile(base / "archive.zip", bytes);
  std::string error;
  const bool ok = ExtractZip(base / "archive.zip", base / "staging", limits, error, cancelled);
  if (reason) {
    *reason = error;
  }
  return ok;
}

void TestReleases() {
  std::printf("release metadata, notes and assets\n");
  std::string json = "{\"tag_name\":\"v0.0.2\",\"draft\":false,\"prerelease\":false,\"html_url\":\"https://github.com/x\","
                     "\"body\":\"Line one\\r\\nLine\\ttwo\\u0001\\n" + std::string(5000, 'x') + "\\u00e9\","
                     "\"assets\":[{\"name\":\"a.zip\",\"browser_download_url\":\"https://github.com/a\",\"size\":10},"
                     "{\"name\":\"a.zip\",\"browser_download_url\":\"https://github.com/b\",\"size\":10},"
                     "{\"name\":\"a.zip.sha256\",\"browser_download_url\":\"https://github.com/c\",\"size\":10}]}";
  std::string error;
  const std::optional<Release> release = ParseRelease(json, &error);
  CHECK(release.has_value());
  if (release) {
    CHECK(release->notes.starts_with("Line one\nLine two \n"));
    CHECK(release->notes.size() <= kMaxReleaseNotesBytes);
    CHECK(release->notes.find('\r') == std::string::npos && release->notes.find('\x01') == std::string::npos);
    CHECK(CountAssets(*release, "a.zip") == 2);
    CHECK(FindAsset(*release, "a.zip") == nullptr);
    CHECK(FindAsset(*release, "a.zip.sha256") != nullptr);
    CHECK(FindAsset(*release, "A.ZIP.sha256") == nullptr);
    CHECK(FindAsset(*release, "") == nullptr);
    CHECK(IsInstallableRelease(*release));
  }
  const std::optional<Release> pre =
      ParseRelease("{\"tag_name\":\"v0.0.2\",\"prerelease\":true,\"assets\":[]}", &error);
  CHECK(pre && !IsInstallableRelease(*pre));
  const std::optional<Release> draft = ParseRelease("{\"tag_name\":\"v0.0.2\",\"draft\":true}", &error);
  CHECK(draft && !IsInstallableRelease(*draft));
  const std::optional<Release> suffix = ParseRelease("{\"tag_name\":\"v0.0.2-beta.1\"}", &error);
  CHECK(suffix && !IsInstallableRelease(*suffix));
  CHECK(!ParseRelease("{\"tag_name\":\"latest\"}", &error));
}

void TestChecksumFiles() {
  std::printf("SHA-256 files bound to the asset name\n");
  const std::string hash = Sha256Hex("package");
  const std::string other = Sha256Hex("other");
  const std::string name = "IronMan2Recompiled-v0.0.2-windows-x64.zip";
  CHECK(ParseSha256File(hash + "  " + name + "\n", name) == hash);
  CHECK(ParseSha256File(hash + " *" + name + "\r\n", name) == hash);
  CHECK(ParseSha256File("\xEF\xBB\xBF" + hash + "  " + name, name) == hash);
  std::string upper = hash;
  std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return char(std::toupper(c)); });
  CHECK(ParseSha256File(upper + "  " + name + "\n", name) == hash);
  CHECK(ParseSha256File(other + "  other.zip\n" + hash + "  " + name + "\n\n", name) == hash);
  CHECK(!ParseSha256File(hash + "\n", name));
  CHECK(!ParseSha256File(hash, name));
  CHECK(!ParseSha256File(hash + "  other.zip\n", name));
  CHECK(!ParseSha256File(hash + "  " + name + ".bak\n", name));
  CHECK(!ParseSha256File(hash + "  IRONMAN2RECOMPILED-v0.0.2-windows-x64.zip\n", name));
  CHECK(!ParseSha256File(hash + "  " + name + "\n" + hash + "  " + name + "\n", name));
  CHECK(!ParseSha256File(hash + "  " + name + "\n" + other + "  " + name + "\n", name));
  CHECK(!ParseSha256File(hash.substr(1) + "  " + name + "\n", name));
  CHECK(!ParseSha256File("garbage\n" + hash + "  " + name + "\n", name));
  CHECK(!ParseSha256File(hash + "  " + name, ""));
  CHECK(!ParseSha256File("", name));
  CHECK(ParseSha256Digest("sha256:" + hash) == hash);
  CHECK(!ParseSha256Digest("sha1:" + hash));
}

void TestUrlPolicy() {
  std::printf("address policy\n");
  const std::vector<std::string> hosts = GitHubReleaseHosts();
  const std::string prefix = "https://github.com/saulob/iron-man-2-recompiled/releases/download/";
  CHECK(UrlAllowed(prefix + "v0.0.2/a.zip", hosts, prefix));
  CHECK(!UrlAllowed("http://github.com/saulob/iron-man-2-recompiled/releases/download/v0.0.2/a.zip", hosts, prefix));
  CHECK(!UrlAllowed(prefix + "../../other/releases/download/v1/a.zip", hosts, prefix));
  CHECK(!UrlAllowed(prefix + "v1/%2e%2e/%2E%2e/x.zip", hosts, prefix));
  CHECK(!UrlAllowed(prefix + "v1/./a.zip", hosts, prefix));
  CHECK(UrlAllowed(prefix + "v1/a.zip?x=../y", hosts, prefix));
  CHECK(!UrlHostAllowed("https://github.com.evil.example/x", hosts));
  CHECK(!UrlHostAllowed("https://user:pass@github.com/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com:8443/x", hosts));
  CHECK(UrlHostAllowed("https://github.com:443/x", hosts));
  CHECK(!UrlHostAllowed("https://github.com\\@evil.example/x", hosts));
  CHECK(UrlHostAllowed("https://release-assets.githubusercontent.com/x", hosts));
  CHECK(!UrlHostAllowed("ftp://github.com/x", hosts));
}

void TestProtectedPaths() {
  std::printf("protected and unsafe paths\n");
  for (const char* path : {"game", "game/default.xex", "user_data/saves/a", "USER_DATA/x", "saves/slot", "logs/a.txt",
                           "settings.toml", "content/x", "dlc/x", "53450836/x", "a.sav", "b.dmp", "c.part",
                           "default.xex", ".git/config", ".claude/x", "x.AppImage", "cache/x"}) {
    CHECK(IsProtectedRelativePath(path));
  }
  for (const char* path : {"iron_man_2.exe", "rexruntime.dll", "rexgpu-xenos.dll", "assets/launcher/a.png",
                           "licenses/LICENSE.txt", "trg-updater.exe"}) {
    CHECK(!IsProtectedRelativePath(path));
  }
  std::string normalized;
  for (const char* path : {"", "/abs", "\\abs", "\\\\server\\share\\x", "C:x", "C:/x", "a/../b", "..", "a//b",
                           "a.txt:stream", "CON", "con.txt", "LPT1.log", "CONIN$", "a./b", "a /b", "x?y", "x*y",
                           "x<y", "x|y"}) {
    CHECK(!NormalizeRelativePath(path, normalized));
  }
  CHECK(NormalizeRelativePath("./a\\b/c.dll", normalized) && normalized == "a/b/c.dll");
}

void TestZipSafety() {
  std::printf("ZIP safety\n");
  std::string reason;
  const std::string good = MakeZip({{"iron_man_2.exe", "launcher"}, {"assets/launcher/a.png", "art"}});
  CHECK(Extracts(good));

  int rejected = 0;
  const std::vector<std::string> unsafe = {
      "../evil",       "C:/evil",          "C:\\evil",      "\\\\server\\share\\evil", "//server/share/evil",
      "a/../../b",     "a\\..\\b",         "a//b",          "a.txt:stream",            "CON",
      "aux.dll",       "conout$",          "a/b.",          "C:evil",                  "/rooted",
      "game/x.bin",    "user_data/x.json", "saves/slot.sav", "settings.toml",          "logs/session.log",
      "default.xex",   "save.sav",         "dump.dmp",      "53450836/x",              "x.part"};
  for (const std::string& name : unsafe) {
    const std::string bytes = MakeZip({{"iron_man_2.exe", "launcher"}, {name, "payload"}});
    if (bytes.empty()) {
      ++rejected;
      continue;
    }
    if (!Extracts(bytes)) {
      ++rejected;
    } else {
      std::printf("  accepted %s\n", name.c_str());
    }
  }
  CHECK(rejected == int(unsafe.size()));
  CHECK(!std::filesystem::exists(g_root / "evil"));

  CHECK(!Extracts(MakeZip({{"Iron_Man_2.exe", "a"}, {"iron_man_2.exe", "b"}}), {}, &reason));
  CHECK(reason.find("twice") != std::string::npos);
  CHECK(!Extracts(MakeZip({{"bin", "file"}, {"bin/a.dll", "nested"}}), {}, &reason));
  CHECK(reason.find("file and a folder") != std::string::npos);
  CHECK(!Extracts(MakeZip({{"bin/", ""}, {"BIN", "file"}}), {}, &reason));

  std::string deep_name;
  for (int i = 0; i < 17; ++i) {
    deep_name += "d/";
  }
  CHECK(!Extracts(MakeZip({{deep_name + "x.dll", "deep"}}), {}, &reason));
  CHECK(reason.find("deeply") != std::string::npos);

  std::string link = MakeZip({{"iron_man_2.exe", "launcher"}, {"link.dll", "target"}});
  CHECK(PatchCentral(link, 1, 38, 0120777u << 16));
  CHECK(!Extracts(link, {}, &reason) && reason.find("symbolic link") != std::string::npos);
  std::string fifo = MakeZip({{"iron_man_2.exe", "launcher"}, {"pipe", ""}});
  CHECK(PatchCentral(fifo, 1, 38, 0010644u << 16));
  CHECK(!Extracts(fifo, {}, &reason) && reason.find("special") != std::string::npos);
  std::string reparse = MakeZip({{"iron_man_2.exe", "launcher"}, {"junction", ""}});
  CHECK(PatchCentral(reparse, 1, 38, 0x400 | 0x10));
  CHECK(!Extracts(reparse, {}, &reason) && reason.find("special") != std::string::npos);
  CHECK(IsSymlinkZipEntry(0120000u << 16) && !IsSymlinkZipEntry(0100644u << 16) && !IsSymlinkZipEntry(0));
  CHECK(!IsSpecialZipEntry(0100644u << 16) && !IsSpecialZipEntry(0040755u << 16) && !IsSpecialZipEntry(0x20));

  ZipLimits limits;
  limits.max_entries = 2;
  CHECK(!Extracts(MakeZip({{"a", "1"}, {"b", "2"}, {"c", "3"}}), limits, &reason));
  limits = {};
  limits.max_entry_bytes = 4;
  CHECK(!Extracts(MakeZip({{"a", "12345"}}), limits, &reason));
  limits = {};
  limits.max_total_bytes = 8;
  CHECK(!Extracts(MakeZip({{"a", "12345"}, {"b", "12345"}}), limits, &reason));
  limits = {};
  limits.max_archive_bytes = 16;
  CHECK(!Extracts(good, limits, &reason));

  const std::string zeros(size_t(16) << 20, '\0');
  const std::string bomb = MakeZip({{"zeros.bin", zeros}});
  limits = {};
  limits.max_ratio = 100;
  CHECK(!Extracts(bomb, limits, &reason) && reason.find("suspiciously") != std::string::npos);
  std::string noise(size_t(2) << 20, '\0');
  std::uint32_t seed = 12345;
  for (char& c : noise) {
    seed = seed * 1103515245u + 12345u;
    c = char(seed >> 24);
  }
  CHECK(Extracts(MakeZip({{"noise.bin", noise}})));

  // A declared size smaller than the data is cut off, not trusted.
  std::string lying = MakeZip({{"a.dll", std::string(4096, 'a'), 0}});
  CHECK(PatchCentral(lying, 0, 24, 16));
  CHECK(!Extracts(lying, {}, &reason));

  std::string corrupt = MakeZip({{"a.dll", "stored data that will be damaged", 0}});
  const size_t data = 30 + size_t(std::uint8_t(corrupt[26])) + size_t(std::uint8_t(corrupt[28]));
  corrupt[data + 3] = char(corrupt[data + 3] ^ 0x5a);
  CHECK(!Extracts(corrupt, {}, &reason) && reason.find("damaged") != std::string::npos);
  CHECK(!Extracts("not a zip at all", {}, &reason));

  std::atomic<int> polls{0};
  CHECK(!Extracts(MakeZip({{"a.dll", noise + noise}, {"b.dll", "b"}}), {}, &reason,
                  [&polls] { return ++polls > 1; }));
  CHECK(reason.find("cancelled") != std::string::npos);

  const std::filesystem::path signatures = NewDir("signatures");
  WriteFile(signatures / "a.zip", good);
  WriteFile(signatures / "text", "plain text");
  std::string elf(64, '\0');
  elf[0] = 0x7f;
  elf[1] = 'E';
  elf[2] = 'L';
  elf[3] = 'F';
  elf[4] = 2;
  elf[5] = 1;
  elf[18] = 0x3e;
  WriteFile(signatures / "elf", elf);
  std::string arm = elf;
  arm[18] = 0x28;
  WriteFile(signatures / "arm", arm);
  std::string elf32 = elf;
  elf32[4] = 1;
  WriteFile(signatures / "elf32", elf32);
  CHECK(HasZipSignature(signatures / "a.zip") && !HasZipSignature(signatures / "text") &&
        !HasZipSignature(signatures / "missing"));
  CHECK(HasElfX86_64Signature(signatures / "elf") && !HasElfX86_64Signature(signatures / "arm") &&
        !HasElfX86_64Signature(signatures / "elf32") && !HasElfX86_64Signature(signatures / "a.zip"));
}

#if defined(_WIN32)
bool MakeDirectoryLink(const std::filesystem::path& link, const std::filesystem::path& target) {
  std::filesystem::create_directory(link);
  HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  struct {
    DWORD tag;
    WORD length, reserved, sub_offset, sub_length, print_offset, print_length;
    wchar_t text[2048];
  } data{};
  const std::wstring print = std::filesystem::absolute(target).make_preferred().wstring();
  const std::wstring sub = std::wstring(L"\\??\\") + print;
  data.tag = IO_REPARSE_TAG_MOUNT_POINT;
  data.sub_length = WORD(sub.size() * 2);
  data.print_offset = WORD((sub.size() + 1) * 2);
  data.print_length = WORD(print.size() * 2);
  std::memcpy(data.text, sub.c_str(), (sub.size() + 1) * 2);
  std::memcpy(reinterpret_cast<char*>(data.text) + data.print_offset, print.c_str(), (print.size() + 1) * 2);
  data.length = WORD(8 + data.print_offset + data.print_length + 2);
  DWORD done = 0;
  const bool ok =
      DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, DWORD(8 + data.length), nullptr, 0, &done, nullptr);
  CloseHandle(handle);
  return ok;
}
#else
bool MakeDirectoryLink(const std::filesystem::path& link, const std::filesystem::path& target) {
  std::error_code ec;
  std::filesystem::create_directory_symlink(target, link, ec);
  return !ec;
}
#endif

void RemoveLink(const std::filesystem::path& link) {
#if defined(_WIN32)
  RemoveDirectoryW(link.c_str());
#else
  std::error_code ec;
  std::filesystem::remove(link, ec);
#endif
}

void TestStaging() {
  std::printf("staging folders, links and existing files\n");
  std::string error;
  const std::filesystem::path base = NewDir("staging");
  WriteFile(base / "wrapped.zip", MakeZip({{"IronMan2Recompiled-v0.0.2-windows-x64/iron_man_2.exe", "launcher"},
                                           {"IronMan2Recompiled-v0.0.2-windows-x64/rexruntime.dll", "runtime"},
                                           {"IronMan2Recompiled-v0.0.2-windows-x64/rexgpu-xenos.dll", "gpu"}}));
  CHECK(ExtractZip(base / "wrapped.zip", base / "wrapped", {}, error));
  std::filesystem::path root;
  const std::vector<std::string> required = {"iron_man_2.exe", "rexruntime.dll", "rexgpu-xenos.dll"};
  CHECK(ResolveStagingRoot(base / "wrapped", required, root, error));
  CHECK(root == base / "wrapped" / "IronMan2Recompiled-v0.0.2-windows-x64");
  CHECK(ValidateStaging(root, required, error));
  CHECK(ListStagingFiles(root, error).size() == 3);
  CHECK(!ValidateStaging(root, {"iron_man_2.exe", "missing.dll"}, error));

  WriteFile(base / "partial.zip", MakeZip({{"iron_man_2.exe", "launcher"}, {"rexruntime.dll", "runtime"}}));
  CHECK(ExtractZip(base / "partial.zip", base / "partial", {}, error));
  CHECK(!ResolveStagingRoot(base / "partial", required, root, error));

  WriteFile(base / "occupied" / "iron_man_2.exe", "old");
  CHECK(!ExtractZip(base / "partial.zip", base / "occupied", {}, error));
  CHECK(ReadFile(base / "occupied" / "iron_man_2.exe") == "old");

  const std::filesystem::path elsewhere = NewDir("elsewhere");
  WriteFile(elsewhere / "sentinel.txt", "keep");
  WriteFile(base / "linked.zip", MakeZip({{"iron_man_2.exe", "launcher"}, {"bin/payload.dll", "payload"}}));
  std::filesystem::create_directories(base / "linked");
  if (MakeDirectoryLink(base / "linked" / "bin", elsewhere)) {
    CHECK(!ExtractZip(base / "linked.zip", base / "linked", {}, error));
    CHECK(!std::filesystem::exists(elsewhere / "payload.dll"));
    CHECK(!ValidateStaging(base / "linked", {}, error));
    CHECK(ListStagingFiles(base / "linked", error).empty() && !error.empty());
    RemoveLink(base / "linked" / "bin");
    CHECK(ReadFile(elsewhere / "sentinel.txt") == "keep");
  } else {
    std::printf("  link fixture unavailable; link checks not run\n");
  }

  WriteFile(base / "flat" / "iron_man_2.exe", "x");
  WriteFile(base / "flat" / "user_data" / "a.json", "x");
  CHECK(!ValidateStaging(base / "flat", {"iron_man_2.exe"}, error));
  CHECK(ListStagingFiles(base / "flat", error).empty() && !error.empty());
}

struct Install {
  std::filesystem::path workspace;
  std::filesystem::path install;
  UpdateJob job;
  std::vector<std::string> files;
};

const std::vector<std::pair<std::string, std::string>> kProtected = {
    {"user_data/saves/53450836/slot0", "save data"},
    {"user_data/achievements/a.bin", "achievements"},
    {"user_data/settings.toml", "profile settings"},
    {"settings.toml", "launcher settings"},
    {"game/default.xex", "game image"},
    {"logs/session.log", "log"},
    {"custom-notes.txt", "keep me"},
};

// A workspace under the redirected temporary folder, an install with old program files and player data, and a
// staged update with its manifest.
Install MakeInstall(const std::string& name, bool write_manifest = true) {
  static int counter = 0;
  Install result;
  result.workspace = g_temp / (std::string(kWorkspacePrefix) + "test-" + std::to_string(++counter));
  result.install = NewDir("install-" + name);
  std::filesystem::create_directories(result.workspace / "staging");
  std::filesystem::create_directories(result.workspace / "backup");
  WriteFile(result.install / "iron_man_2.exe", "old launcher");
  WriteFile(result.install / "rexruntime.dll", "old runtime");
  WriteFile(result.install / "rexgpu-xenos.dll", "old gpu");
  for (const auto& [path, content] : kProtected) {
    WriteFile(result.install / PathFromUtf8(path), content);
  }
  const std::vector<std::pair<std::string, std::string>> staged = {
      {"iron_man_2.exe", "new launcher"},
      {"rexruntime.dll", "new runtime"},
      {"rexgpu-xenos.dll", "new gpu"},
      {"trg-updater.exe", "new helper"},
      {"assets/launcher/new.png", "new art"}};
  std::vector<std::string> hashes;
  for (const auto& [path, content] : staged) {
    WriteFile(result.workspace / "staging" / PathFromUtf8(path), content);
    result.files.push_back(path);
    hashes.push_back(Sha256Hex(content));
  }
  std::string error;
  if (write_manifest) {
    CHECK(WriteManifest(result.workspace / "manifest.txt", result.files, hashes, {}, error));
  }
  result.job.parent_pid = 1234;
  result.job.install_dir = result.install;
  result.job.staging_dir = result.workspace / "staging";
  result.job.backup_dir = result.workspace / "backup";
  result.job.manifest_file = result.workspace / "manifest.txt";
  result.job.restart_executable = result.install / "iron_man_2.exe";
  result.job.log_file = result.workspace / "trg-updater.log";
  return result;
}

bool ProtectedIntact(const Install& install) {
  return std::all_of(kProtected.begin(), kProtected.end(), [&](const auto& entry) {
    return ReadFile(install.install / PathFromUtf8(entry.first)) == entry.second;
  });
}

bool OldVersion(const Install& install) {
  return ReadFile(install.install / "iron_man_2.exe") == "old launcher" &&
         ReadFile(install.install / "rexruntime.dll") == "old runtime" &&
         ReadFile(install.install / "rexgpu-xenos.dll") == "old gpu" &&
         !std::filesystem::exists(install.install / "trg-updater.exe") &&
         !std::filesystem::exists(install.install / "assets" / "launcher" / "new.png");
}

bool NoTemporaries(const std::filesystem::path& folder) {
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    if (Utf8Path(it->path().filename()).starts_with(".trg-update-")) {
      return false;
    }
  }
  return true;
}

void TestInstallSuccess() {
  std::printf("install transaction: success, journal and protected data\n");
  Install install = MakeInstall("success");
  std::vector<std::string> log;
  InstallOptions options;
  options.log = [&log](std::string_view line) { log.emplace_back(line); };
  const InstallOutcome outcome = InstallFiles(install.job, options, false);
  CHECK(outcome.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install.install / "iron_man_2.exe") == "new launcher");
  CHECK(ReadFile(install.install / "rexgpu-xenos.dll") == "new gpu");
  CHECK(ReadFile(install.install / "assets" / "launcher" / "new.png") == "new art");
  CHECK(ProtectedIntact(install));
  CHECK(NoTemporaries(install.install));
  CHECK(ReadJournalState(install.workspace) == JournalState::kCommitted);
  CHECK(!std::filesystem::exists(install.job.staging_dir) && !std::filesystem::exists(install.job.backup_dir));
  CHECK(std::find(log.begin(), log.end(), "backup complete") != log.end());

  // A job runs once: a second helper on the same workspace changes nothing.
  CHECK(InstallFiles(install.job, {}, false).status != InstallStatus::kSuccess);
}

void TestInstallRollback() {
  std::printf("install transaction: failure mid-way rolls back\n");
  Install install = MakeInstall("rollback");
  int replacements = 0;
  InstallOptions fail;
  fail.replace = [&replacements](const std::filesystem::path& from, const std::filesystem::path& to) {
    if (++replacements == 3) {
      return false;
    }
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    return !ec;
  };
  const InstallOutcome outcome = InstallFiles(install.job, fail, false);
  CHECK(outcome.status == InstallStatus::kInstallFailedRolledBack);
  CHECK(OldVersion(install));
  CHECK(ProtectedIntact(install));
  CHECK(NoTemporaries(install.install));
  CHECK(ReadJournalState(install.workspace) == JournalState::kRolledBack);
}

#if defined(_WIN32)
void TestTransientLock() {
  std::printf("install transaction: a file held for a moment is retried\n");
  Install install = MakeInstall("transient");
  HANDLE held = INVALID_HANDLE_VALUE;
  std::thread releaser;
  InstallOptions options;
  // After preflight, so the replacement itself meets the lock.
  options.log = [&](std::string_view line) {
    if (!line.starts_with("replacing ")) {
      return;
    }
    held = CreateFileW((install.install / "rexruntime.dll").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    releaser = std::thread([&held] {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      CloseHandle(held);
    });
  };
  const InstallOutcome outcome = InstallFiles(install.job, options, false);
  if (releaser.joinable()) {
    releaser.join();
  }
  CHECK(held != INVALID_HANDLE_VALUE);
  CHECK(outcome.status == InstallStatus::kSuccess);
  CHECK(ReadFile(install.install / "rexruntime.dll") == "new runtime");
  CHECK(NoTemporaries(install.install));
}

void TestPermanentLock() {
  std::printf("install transaction: a file that stays held rolls back after bounded retries\n");
  Install install = MakeInstall("permanent");
  HANDLE held = INVALID_HANDLE_VALUE;
  InstallOptions options;
  options.log = [&](std::string_view line) {
    if (line.starts_with("replacing ")) {
      held = CreateFileW((install.install / "rexruntime.dll").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
  };
  const auto start = std::chrono::steady_clock::now();
  const InstallOutcome outcome = InstallFiles(install.job, options, false);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  CHECK(held != INVALID_HANDLE_VALUE);
  CloseHandle(held);
  CHECK(outcome.status == InstallStatus::kInstallFailedRolledBack);
  CHECK(elapsed >= std::chrono::milliseconds(1900) && elapsed < std::chrono::seconds(20));
  CHECK(OldVersion(install) && ProtectedIntact(install));
  CHECK(NoTemporaries(install.install));
  CHECK(ReadJournalState(install.workspace) == JournalState::kRolledBack);
}

// A read-only file cannot be opened for writing, so flushing it fails.
void SetReadOnly(const std::filesystem::path& path, bool read_only) {
  CHECK(SetFileAttributesW(path.c_str(), read_only ? FILE_ATTRIBUTE_READONLY : FILE_ATTRIBUTE_NORMAL) != 0);
}

void TestFlushFailure() {
  std::printf("install transaction: a file that cannot be flushed is never swapped in\n");
  Install staged = MakeInstall("flush-staged");
  SetReadOnly(staged.job.staging_dir / "rexruntime.dll", true);
  InstallOutcome outcome = InstallFiles(staged.job, {}, false);
  CHECK(outcome.status == InstallStatus::kInstallFailedRolledBack);
  CHECK(outcome.error.find("rexruntime.dll") != std::string::npos);
  CHECK(OldVersion(staged) && ProtectedIntact(staged));
  CHECK(NoTemporaries(staged.install));

  Install backup = MakeInstall("flush-backup");
  InstallOptions after_preflight;
  after_preflight.free_space = [&](const std::filesystem::path&) {
    SetReadOnly(backup.install / "rexruntime.dll", true);
    return std::optional<std::uintmax_t>(1ull << 40);
  };
  outcome = InstallFiles(backup.job, after_preflight, false);
  SetReadOnly(backup.install / "rexruntime.dll", false);
  CHECK(outcome.status == InstallStatus::kBackupFailed);
  CHECK(outcome.error.find("Cannot back up rexruntime.dll") != std::string::npos);
  CHECK(OldVersion(backup) && ProtectedIntact(backup));
  CHECK(ReadJournalState(backup.workspace) == JournalState::kNone);
}

void TestRestoreWithoutFlush() {
  std::printf("rollback and recovery restore even when the flush fails\n");
  Install rolled = MakeInstall("flush-rollback");
  int replacements = 0;
  InstallOptions fail;
  fail.log = [&](std::string_view line) {
    if (line.starts_with("replacing ")) {
      SetReadOnly(rolled.job.backup_dir / "rexruntime.dll", true);
    }
  };
  fail.replace = [&replacements](const std::filesystem::path& from, const std::filesystem::path& to) {
    if (++replacements == 3) {
      return false;
    }
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    return !ec;
  };
  CHECK(InstallFiles(rolled.job, fail, false).status == InstallStatus::kInstallFailedRolledBack);
  CHECK(OldVersion(rolled) && ProtectedIntact(rolled));
  CHECK(NoTemporaries(rolled.install));
  SetReadOnly(rolled.install / "rexruntime.dll", false);

  Install recovered = MakeInstall("flush-recovery");
  InstallOptions stop;
  stop.interrupt = [](std::string_view at) { return at == "verified"; };
  CHECK(InstallFiles(recovered.job, stop, false).status == InstallStatus::kInterrupted);
  SetReadOnly(recovered.job.backup_dir / "rexruntime.dll", true);
  CHECK(RecoverInstall(recovered.job, {}).status == InstallStatus::kRecovered);
  CHECK(OldVersion(recovered) && ProtectedIntact(recovered));
  CHECK(NoTemporaries(recovered.install));
  SetReadOnly(recovered.install / "rexruntime.dll", false);
}
#endif

void TestPreflight() {
  std::printf("install transaction: preflight refuses before touching anything\n");
  Install tampered = MakeInstall("tampered");
  WriteFile(tampered.job.staging_dir / "rexruntime.dll", "changed after verification");
  InstallOutcome outcome = InstallFiles(tampered.job, {}, false);
  CHECK(outcome.status == InstallStatus::kPreflightFailed);
  CHECK(outcome.error.find("changed after it was verified") != std::string::npos);
  CHECK(OldVersion(tampered) && ProtectedIntact(tampered));
  CHECK(ReadJournalState(tampered.workspace) == JournalState::kNone);

  Install full = MakeInstall("full");
  InstallOptions no_space;
  no_space.free_space = [](const std::filesystem::path&) { return std::optional<std::uintmax_t>(1024); };
  outcome = InstallFiles(full.job, no_space, false);
  CHECK(outcome.status == InstallStatus::kPreflightFailed);
  CHECK(outcome.error.find("disk space") != std::string::npos);
  CHECK(OldVersion(full) && ProtectedIntact(full));

  Install locked = MakeInstall("locked");
  std::promise<void> held;
  std::promise<void> release;
  std::thread holder([&] {
    const UpdateInstallLock lock(locked.install);
    CHECK(lock.held());
    held.set_value();
    release.get_future().wait();
  });
  held.get_future().wait();
  outcome = InstallFiles(locked.job, {}, false);
  release.set_value();
  holder.join();
  CHECK(outcome.status == InstallStatus::kLocked);
  CHECK(OldVersion(locked));
  CHECK(InstallFiles(locked.job, {}, false).status == InstallStatus::kSuccess);

#if defined(_WIN32)
  Install busy = MakeInstall("busy");
  const HANDLE running = CreateFileW((busy.install / "rexruntime.dll").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(running != INVALID_HANDLE_VALUE);
  outcome = InstallFiles(busy.job, {}, false);
  CloseHandle(running);
  CHECK(outcome.status == InstallStatus::kPreflightFailed);
  CHECK(outcome.error.find("still using") != std::string::npos);
  CHECK(OldVersion(busy) && ProtectedIntact(busy));
#endif
}

void TestInvalidJobs() {
  std::printf("install transaction: invalid jobs and manifests\n");
  std::string error;
  Install install = MakeInstall("invalid", false);
  WriteFile(install.job.manifest_file, std::string(kManifestFormat) + "\n" + Sha256Hex("x") + " ../outside.dll\n");
  CHECK(InstallFiles(install.job, {}, false).status == InstallStatus::kInvalidJob);
  WriteFile(install.job.manifest_file, std::string(kManifestFormat) + "\n" + Sha256Hex("x") + " user_data/a.json\n");
  CHECK(InstallFiles(install.job, {}, false).status == InstallStatus::kInvalidJob);
  WriteFile(install.job.manifest_file, "iron_man_2.exe\n");
  CHECK(InstallFiles(install.job, {}, false).status == InstallStatus::kInvalidJob);
  WriteFile(install.job.manifest_file, std::string(kManifestFormat) + "\n" + Sha256Hex("new runtime") +
                                           " rexruntime.dll\n");
  CHECK(InstallFiles(install.job, {}, false).status == InstallStatus::kInvalidJob);
  CHECK(OldVersion(install) && ProtectedIntact(install));

  UpdateJob job = install.job;
  job.restart_executable = g_root / "elsewhere.exe";
  CHECK(!ValidateInstallJob(job, error));
  job = install.job;
  job.staging_dir = install.install / "staging";
  CHECK(!ValidateInstallJob(job, error));
  job = install.job;
  job.backup_dir = install.install / "backup";
  CHECK(!ValidateInstallJob(job, error));
  job = install.job;
  job.manifest_file = g_root / "manifest.txt";
  CHECK(!ValidateInstallJob(job, error));
  job = install.job;
  job.parent_pid = 0;
  CHECK(!ValidateInstallJob(job, error));
  job = install.job;
  job.install_dir = "relative";
  CHECK(!ValidateInstallJob(job, error));
  CHECK(ValidateInstallJob(install.job, error));

  install.job.restart_arguments = {"--flag=with space", "--launcher"};
  CHECK(WriteUpdateJob(install.workspace / "job.txt", install.job, error));
  const std::optional<UpdateJob> read = ReadUpdateJob(install.workspace / "job.txt", error);
  CHECK(read && read->restart_arguments == install.job.restart_arguments && read->install_dir == install.install);
  UpdateJob broken = install.job;
  broken.restart_arguments = {"line\nbreak"};
  CHECK(!WriteUpdateJob(install.workspace / "job2.txt", broken, error));
}

void TestRecovery() {
  std::printf("interrupted install: journal and one recovery\n");
  for (const char* point : {"replace", "verified"}) {
    Install install = MakeInstall(std::string("interrupted-") + point);
    int replaces = 0;
    InstallOptions options;
    options.interrupt = [&](std::string_view at) {
      if (at == "replace") {
        ++replaces;
      }
      return at == point && (at != "replace" || replaces == 3);
    };
    CHECK(InstallFiles(install.job, options, false).status == InstallStatus::kInterrupted);
    CHECK(ReadFile(install.install / "iron_man_2.exe") == "new launcher");
    CHECK(ReadJournalState(install.workspace) == JournalState::kOpen);
    CHECK(!IsTerminal(JournalState::kOpen));

    const InstallOutcome recovered = RecoverInstall(install.job, {});
    CHECK(recovered.status == InstallStatus::kRecovered);
    CHECK(OldVersion(install) && ProtectedIntact(install));
    CHECK(ReadJournalState(install.workspace) == JournalState::kRecovered);
    CHECK(!std::filesystem::exists(install.job.backup_dir));
    CHECK(RecoverInstall(install.job, {}).status != InstallStatus::kRecovered);
  }

  Install lost = MakeInstall("lost-backup");
  InstallOptions options;
  options.interrupt = [](std::string_view at) { return at == "verified"; };
  CHECK(InstallFiles(lost.job, options, false).status == InstallStatus::kInterrupted);
  std::error_code ec;
  std::filesystem::remove(lost.job.backup_dir / "rexruntime.dll", ec);
  const InstallOutcome failed = RecoverInstall(lost.job, {});
  CHECK(failed.status == InstallStatus::kRecoveryFailed);
  CHECK(ReadJournalState(lost.workspace) == JournalState::kRecoveryAttempted);
  CHECK(std::filesystem::exists(lost.job.backup_dir / "iron_man_2.exe"));
  const InstallOutcome again = RecoverInstall(lost.job, {});
  CHECK(again.status == InstallStatus::kRecoveryFailed);
  CHECK(again.error.find("already") != std::string::npos);
  CHECK(ProtectedIntact(lost));

  Install damaged = MakeInstall("damaged-journal");
  CHECK(InstallFiles(damaged.job, options, false).status == InstallStatus::kInterrupted);
  CHECK(AppendJournal(damaged.workspace, "replace\t1\t../../outside.dll"));
  CHECK(RecoverInstall(damaged.job, {}).status == InstallStatus::kRecoveryFailed);
  CHECK(ProtectedIntact(damaged));
}

void TestJournalStates() {
  std::printf("journal states\n");
  const std::filesystem::path workspace = NewDir("journal");
  CHECK(ReadJournalState(workspace) == JournalState::kNone);
  CHECK(AppendJournal(workspace, "begin"));
  CHECK(ReadJournalState(workspace) == JournalState::kOpen);
  CHECK(AppendJournal(workspace, "replace\t1\ta.dll"));
  CHECK(AppendJournal(workspace, "rollback-failed"));
  CHECK(ReadJournalState(workspace) == JournalState::kOpen);
  CHECK(AppendJournal(workspace, "recovery"));
  CHECK(ReadJournalState(workspace) == JournalState::kRecoveryAttempted);
  CHECK(AppendJournal(workspace, "recovered"));
  CHECK(ReadJournalState(workspace) == JournalState::kRecovered);
  CHECK(IsTerminal(JournalState::kNone) && IsTerminal(JournalState::kCommitted) &&
        IsTerminal(JournalState::kRolledBack) && IsTerminal(JournalState::kRecovered));
  CHECK(!IsTerminal(JournalState::kRecoveryAttempted));
  std::string error;
  CHECK(!WriteManifest(workspace / "m.txt", {"a"}, {"zz"}, {}, error));
  CHECK(!WriteManifest(workspace / "m.txt", {}, {}, {}, error));
  CHECK(!WriteManifest(workspace / "m.txt", {"a"}, {Sha256Hex("a")}, {"b\nc"}, error));
  CHECK(WriteManifest(workspace / "m.txt", {"a"}, {Sha256Hex("a")}, {"b.dll"}, error));
  CHECK(ReadFile(workspace / "m.txt") ==
        std::string(kManifestFormat) + "\n" + Sha256Hex("a") + " a\n" + std::string(kManifestRetirePrefix) + "b.dll\n");
}

using runtime_package_fixture::Files;

// Files a player may keep beside the program; an update never touches them, DLLs included.
const Files kUserFiles = {{"custom.dll", "a library the player added"},
                          {"mods/extra.dll", "a mod"},
                          {"rexruntime.dll.bak", "the player's own copy"},
                          {"user-notes/rexgpu-xenos.dll", "a copy in a folder of the player's"}};

std::map<std::string, std::string> Tree(const std::filesystem::path& root) {
  std::map<std::string, std::string> tree;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec)) {
      std::string relative = Utf8Path(it->path().lexically_relative(root));
      std::replace(relative.begin(), relative.end(), '\\', '/');
      tree[relative] = ReadFile(it->path());
    }
  }
  return tree;
}

// An install laid out as `installed` plus player data, and a staged update of `staged` that retires `retired`.
Install MakeLayoutInstall(const std::string& name, const Files& installed, const Files& staged,
                          const std::vector<std::string>& retired) {
  static int counter = 0;
  Install result;
  result.workspace = g_temp / (std::string(kWorkspacePrefix) + "layout-" + std::to_string(++counter));
  result.install = NewDir("layout-" + name);
  std::filesystem::create_directories(result.workspace / "staging");
  std::filesystem::create_directories(result.workspace / "backup");
  for (const Files* files : {&installed, &kUserFiles}) {
    for (const auto& [path, content] : *files) {
      WriteFile(result.install / PathFromUtf8(path), content);
    }
  }
  for (const auto& [path, content] : kProtected) {
    WriteFile(result.install / PathFromUtf8(path), content);
  }
  std::vector<std::string> hashes;
  for (const auto& [path, content] : staged) {
    WriteFile(result.workspace / "staging" / PathFromUtf8(path), content);
    result.files.push_back(path);
    hashes.push_back(Sha256Hex(content));
  }
  std::string error;
  CHECK(WriteManifest(result.workspace / "manifest.txt", result.files, hashes, retired, error));
  result.job.parent_pid = 1234;
  result.job.install_dir = result.install;
  result.job.staging_dir = result.workspace / "staging";
  result.job.backup_dir = result.workspace / "backup";
  result.job.manifest_file = result.workspace / "manifest.txt";
  result.job.restart_executable = result.install / "iron_man_2.exe";
  result.job.log_file = result.workspace / "trg-updater.log";
  return result;
}

// The install after a committed update: the staged files, the player's files, and nothing that was retired.
std::map<std::string, std::string> Expected(const std::map<std::string, std::string>& before, const Files& staged,
                                            const std::vector<std::string>& retired) {
  std::map<std::string, std::string> expected = before;
  for (const std::string& name : retired) {
    expected.erase(name);
  }
  for (const auto& [path, content] : staged) {
    expected[path] = content;
  }
  return expected;
}

bool HasJournalLine(const Install& install, const std::string& line) {
  const std::vector<std::string> lines = JournalLines(install.workspace);
  return std::find(lines.begin(), lines.end(), line) != lines.end();
}

void TestRetiredRuntime() {
  std::printf("install transaction: v0.10 install to the modular runtime\n");
  const std::vector<std::string> modules = iron_man_2::ReleaseRuntimeModules();
  const std::vector<std::string> retired = iron_man_2::RetiredRuntimeFiles();
  const Files v010 = runtime_package_fixture::MonolithicPackage();
  const Files modular = runtime_package_fixture::Package(modules);
  CHECK(!modules.empty() && retired.size() == 2);

  Install old = MakeLayoutInstall("from-v010", v010, modular, retired);
  const std::map<std::string, std::string> before = Tree(old.install);
  std::vector<std::string> log;
  InstallOptions options;
  options.log = [&log](std::string_view line) { log.emplace_back(line); };
  CHECK(InstallFiles(old.job, options, false).status == InstallStatus::kSuccess);
  CHECK(Tree(old.install) == Expected(before, modular, retired));
  for (const std::string& name : retired) {
    CHECK(!std::filesystem::exists(old.install / name));
    CHECK(HasJournalLine(old, "retire\t" + name));
    CHECK(std::find(log.begin(), log.end(), "retired " + name) != log.end());
  }
  CHECK(ReadFile(old.install / "custom.dll") == "a library the player added");
  CHECK(ReadFile(old.install / "user-notes" / "rexgpu-xenos.dll") == "a copy in a folder of the player's");
  CHECK(ProtectedIntact(old) && NoTemporaries(old.install));
  CHECK(ReadJournalState(old.workspace) == JournalState::kCommitted);

  // A modular install has nothing to retire; a retired name that is absent is skipped, not an error.
  Files next = modular;
  for (auto& [path, content] : next) {
    if (path != std::string(iron_man_2::kRuntimeStampName)) {
      content += " (next)";
    }
  }
  Install current = MakeLayoutInstall("modular", modular, next, retired);
  const std::map<std::string, std::string> current_before = Tree(current.install);
  CHECK(InstallFiles(current.job, {}, false).status == InstallStatus::kSuccess);
  CHECK(Tree(current.install) == Expected(current_before, next, retired));
  CHECK(!HasJournalLine(current, "retire\trexruntime.dll"));
  CHECK(ProtectedIntact(current));

  std::printf("install transaction: interrupted retirement restores the whole previous install\n");
  for (const char* point : {"retire", "verified"}) {
    Install install = MakeLayoutInstall(std::string("retire-interrupted-") + point, v010, modular, retired);
    const std::map<std::string, std::string> original = Tree(install.install);
    int retires = 0;
    InstallOptions interrupt;
    interrupt.interrupt = [&](std::string_view at) {
      if (at == "retire") {
        ++retires;
      }
      return at == point && (at != "retire" || retires == 2);
    };
    CHECK(InstallFiles(install.job, interrupt, false).status == InstallStatus::kInterrupted);
    CHECK(!std::filesystem::exists(install.install / retired.front()));
    CHECK(ReadJournalState(install.workspace) == JournalState::kOpen);
    CHECK(RecoverInstall(install.job, {}).status == InstallStatus::kRecovered);
    CHECK(Tree(install.install) == original);
    CHECK(ReadJournalState(install.workspace) == JournalState::kRecovered);
  }

#if defined(_WIN32)
  std::printf("install transaction: a retired file that cannot be removed rolls everything back\n");
  Install held = MakeLayoutInstall("retire-held", v010, modular, retired);
  const std::map<std::string, std::string> held_before = Tree(held.install);
  HANDLE holder = INVALID_HANDLE_VALUE;
  size_t replaced = 0;
  InstallOptions hold;
  hold.replace = [&](const std::filesystem::path& from, const std::filesystem::path& to) {
    // After preflight, a program opens the second retired file the way a loaded DLL is held.
    if (++replaced == modular.size()) {
      holder = CreateFileW((held.install / retired.back()).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
  };
  const InstallOutcome failed = InstallFiles(held.job, hold, false);
  CHECK(holder != INVALID_HANDLE_VALUE);
  if (holder != INVALID_HANDLE_VALUE) {
    CloseHandle(holder);
  }
  CHECK(failed.status == InstallStatus::kInstallFailedRolledBack);
  CHECK(failed.error.find("Cannot remove " + retired.back()) != std::string::npos);
  CHECK(HasJournalLine(held, "retire\t" + retired.front()));
  CHECK(Tree(held.install) == held_before);
  CHECK(ReadJournalState(held.workspace) == JournalState::kRolledBack);

  Install busy = MakeLayoutInstall("retire-busy", v010, modular, retired);
  const std::map<std::string, std::string> busy_before = Tree(busy.install);
  const HANDLE running = CreateFileW((busy.install / retired.back()).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(running != INVALID_HANDLE_VALUE);
  const InstallOutcome refused = InstallFiles(busy.job, {}, false);
  CloseHandle(running);
  CHECK(refused.status == InstallStatus::kPreflightFailed);
  CHECK(refused.error.find("still using " + retired.back()) != std::string::npos);
  CHECK(Tree(busy.install) == busy_before);
  CHECK(ReadJournalState(busy.workspace) == JournalState::kNone);
#endif
}

void TestRetireManifest() {
  std::printf("install transaction: retire lines in the manifest\n");
  const Files staged = {{"iron_man_2.exe", "new launcher"}};
  const std::string file_line = Sha256Hex("new launcher") + " iron_man_2.exe\n";
  const std::string retire = std::string(kManifestRetirePrefix);
  const std::vector<std::pair<std::string, std::string>> refused = {
      {"format 2 has no retire lines", std::string(kManifestFormatWithoutRetired) + "\n" + file_line + retire +
                                           "rexruntime.dll\n"},
      {"retires a file it installs", std::string(kManifestFormat) + "\n" + file_line + retire + "iron_man_2.exe\n"},
      {"retires player data", std::string(kManifestFormat) + "\n" + file_line + retire + "user_data/a.dll\n"},
      {"retires outside the install", std::string(kManifestFormat) + "\n" + file_line + retire + "../a.dll\n"},
      {"retires and installs nothing", std::string(kManifestFormat) + "\n" + retire + "rexruntime.dll\n"},
  };
  int index = 0;
  for (const auto& [label, manifest] : refused) {
    Install install = MakeLayoutInstall("retire-manifest-" + std::to_string(++index),
                                        runtime_package_fixture::MonolithicPackage(), staged, {});
    const std::map<std::string, std::string> before = Tree(install.install);
    WriteFile(install.job.manifest_file, manifest);
    const InstallOutcome outcome = InstallFiles(install.job, {}, false);
    if (outcome.status != InstallStatus::kInvalidJob) {
      std::printf("  manifest accepted: %s\n", label.c_str());
    }
    CHECK(outcome.status == InstallStatus::kInvalidJob);
    CHECK(Tree(install.install) == before);
  }

  // A manifest an older launcher wrote is still installed.
  Install older = MakeLayoutInstall("format-2", runtime_package_fixture::MonolithicPackage(), staged, {});
  WriteFile(older.job.manifest_file, std::string(kManifestFormatWithoutRetired) + "\n" + file_line);
  CHECK(InstallFiles(older.job, {}, false).status == InstallStatus::kSuccess);
  CHECK(ReadFile(older.install / "iron_man_2.exe") == "new launcher");
  CHECK(ReadFile(older.install / "rexruntime.dll") == "MZ v0.10 runtime");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  g_root = g_sandbox.NewDir("im2_updater_hardening");
  g_temp = g_root / "temp";
  std::filesystem::create_directories(g_temp);
  for (const char* name : {"TMP", "TEMP", "TMPDIR"}) {
    isolation::SetEnvironment(name, isolation::Utf8(g_temp).c_str());
  }
  std::error_code ec;
  const std::filesystem::path seen = std::filesystem::temp_directory_path(ec);
  if (ec || !isolation::IsSameOrChildPath(std::filesystem::weakly_canonical(seen, ec), g_root)) {
    std::printf("BLOCKED: the temporary folder could not be redirected into the sandbox\n");
    return isolation::kBlockedExitCode;
  }

  TestReleases();
  TestChecksumFiles();
  TestUrlPolicy();
  TestProtectedPaths();
  TestZipSafety();
  TestStaging();
  TestJournalStates();
  TestInstallSuccess();
  TestInstallRollback();
#if defined(_WIN32)
  TestTransientLock();
  TestPermanentLock();
  TestFlushFailure();
  TestRestoreWithoutFlush();
#endif
  TestPreflight();
  TestInvalidJobs();
  TestRecovery();
  TestRetiredRuntime();
  TestRetireManifest();

  if (!g_sandbox.CleanupAll()) {
    std::printf("FAIL: the sandbox could not be removed\n");
    ++g_failures;
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
