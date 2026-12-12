// The real trg-updater, copied into a sandboxed workspace: static imports, argument checks, parent wait, install,
// restart quoting, child environment, protected data and recovery of an interrupted install. The restarted program
// is a stand-in that only writes a marker file.

#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "test_isolation.h"
#include "updater/sha256.h"
#include "updater/update_job.h"

namespace isolation = iron_man_2::test_isolation;
using trg::update::Sha256Hex;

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
std::filesystem::path g_helper;
const std::filesystem::path g_marker = IM2_MARKER_EXE;

constexpr const char* kTestVariables[] = {"IM2_UPDATE_TEST", "IM2_UPDATE_TEST_CURRENT_VERSION",
                                          "IM2_UPDATE_TEST_RELEASE_JSON", "IM2_UPDATE_TEST_ASSET_SHA256"};

void Guard(const std::filesystem::path& path) {
  if (!g_sandbox.Owns(path)) {
    std::printf("BLOCKED: %s is outside the sandbox\n", isolation::Utf8(path).c_str());
    std::exit(isolation::kBlockedExitCode);
  }
}

void WriteFile(const std::filesystem::path& path, const std::string& content) {
  Guard(path);
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(content.data(), std::streamsize(content.size()));
}

void CopyFile(const std::filesystem::path& from, const std::filesystem::path& to) {
  Guard(to);
  std::error_code ec;
  std::filesystem::create_directories(to.parent_path(), ec);
  std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
  CHECK(!ec);
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// Every launcher the helper may restart must be a real program: the marker with a tag appended after its image.
std::string Launcher(const std::string& tag) {
  static const std::string marker = ReadFile(g_marker);
  return marker + "\nIM2-LAUNCHER " + tag + "\n";
}

std::wstring Quote(const std::wstring& argument) {
  if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    return argument;
  }
  std::wstring quoted = L"\"";
  size_t backslashes = 0;
  for (const wchar_t c : argument) {
    if (c == L'\\') {
      ++backslashes;
    } else if (c == L'"') {
      quoted.append(backslashes * 2 + 1, L'\\');
      quoted += L'"';
      backslashes = 0;
    } else {
      quoted.append(backslashes, L'\\');
      backslashes = 0;
      quoted += c;
    }
  }
  quoted.append(backslashes * 2, L'\\');
  quoted += L'"';
  return quoted;
}

// Runs a program with no window and waits at most 30 s; a program still running then is ended.
DWORD Run(const std::filesystem::path& program, const std::vector<std::wstring>& arguments,
          const std::filesystem::path& directory) {
  std::wstring command = Quote(program.wstring());
  for (const std::wstring& argument : arguments) {
    command += L" " + Quote(argument);
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                      directory.c_str(), &startup, &process)) {
    std::printf("  CreateProcessW failed (%lu)\n", GetLastError());
    return 0xFFFFFFFF;
  }
  DWORD code = 0xFFFFFFFF;
  if (WaitForSingleObject(process.hProcess, 30000) != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, 0xFFFFFFFE);
    WaitForSingleObject(process.hProcess, 5000);
    std::printf("  %s timed out\n", isolation::Utf8(program.filename()).c_str());
  }
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return code;
}

// The launcher the helper waits for: the marker program holding for a moment.
class Parent {
 public:
  explicit Parent(const std::filesystem::path& output) {
    std::wstring command = Quote(g_marker.wstring()) + L" --hold 750 " + Quote(output.wstring());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    CHECK(CreateProcessW(g_marker.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                         g_root.c_str(), &startup, &process_));
  }
  ~Parent() {
    if (process_.hProcess) {
      if (WaitForSingleObject(process_.hProcess, 10000) != WAIT_OBJECT_0) {
        TerminateProcess(process_.hProcess, 1);
        WaitForSingleObject(process_.hProcess, 5000);
      }
      CloseHandle(process_.hThread);
      CloseHandle(process_.hProcess);
    }
  }
  DWORD pid() const { return process_.dwProcessId; }

 private:
  PROCESS_INFORMATION process_{};
};

bool WaitForMarker(const std::filesystem::path& path) {
  for (int attempt = 0; attempt < 200; ++attempt) {
    if (Contains(ReadFile(path), "done=1")) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return false;
}

std::vector<std::string> ImportedLibraries(const std::filesystem::path& executable) {
  std::vector<std::string> names;
  const std::string image = ReadFile(executable);
  const auto* base = reinterpret_cast<const unsigned char*>(image.data());
  if (image.size() < sizeof(IMAGE_DOS_HEADER)) {
    return names;
  }
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || size_t(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > image.size()) {
    return names;
  }
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  const IMAGE_DATA_DIRECTORY imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
  const auto to_offset = [&](DWORD rva) -> size_t {
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
      const IMAGE_SECTION_HEADER& section = sections[i];
      if (rva >= section.VirtualAddress && rva < section.VirtualAddress + section.Misc.VirtualSize) {
        return size_t(section.PointerToRawData + (rva - section.VirtualAddress));
      }
    }
    return image.size();
  };
  for (size_t at = to_offset(imports.VirtualAddress);
       imports.Size && at + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= image.size(); at += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
    const auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + at);
    if (descriptor->Name == 0) {
      break;
    }
    const size_t name = to_offset(descriptor->Name);
    if (name < image.size()) {
      names.emplace_back(image.c_str() + name);
    }
  }
  return names;
}

bool IsSystemLibrary(std::string name) {
  for (char& c : name) {
    c = char(std::tolower(static_cast<unsigned char>(c)));
  }
  if (name.rfind("api-ms-win-", 0) == 0) {
    return true;
  }
  for (const char* system : {"kernel32.dll", "shell32.dll", "user32.dll", "advapi32.dll", "ntdll.dll",
                             "shlwapi.dll", "ole32.dll", "bcrypt.dll", "crypt32.dll"}) {
    if (name == system) {
      return true;
    }
  }
  return false;
}

struct Workspace {
  std::filesystem::path root;
  std::filesystem::path install;
  std::filesystem::path marker_output;

  std::filesystem::path staging() const { return root / "staging"; }
  std::filesystem::path backup() const { return root / "backup"; }
  std::filesystem::path job() const { return root / "job.txt"; }
  std::filesystem::path log() const { return root / "trg-updater.log"; }
  std::string journal() const { return ReadFile(root / "journal.txt"); }
};

Workspace NewWorkspace(const std::string& name) {
  static int counter = 0;
  Workspace workspace;
  workspace.root = g_temp / ("iron-man-2-update-helper " + name);
  workspace.install = g_root / ("install dir " + std::to_string(++counter));
  workspace.marker_output = g_root / ("marker output " + std::to_string(counter) + ".txt");
  std::error_code ec;
  std::filesystem::create_directories(workspace.staging(), ec);
  std::filesystem::create_directories(workspace.install, ec);
  WriteFile(workspace.install / "iron_man_2.exe", Launcher("previous"));
  WriteFile(workspace.install / "user_data" / "saves" / "slot0.sav", "save data");
  WriteFile(workspace.install / "user_data" / "profiles" / "profile.bin", "profile");
  WriteFile(workspace.install / "user_data" / "achievements.json", "achievements");
  WriteFile(workspace.install / "settings.toml", "player settings");
  WriteFile(workspace.install / "game" / "default.xex", "game files");
  WriteFile(workspace.install / "logs" / "session.log", "log");
  WriteFile(workspace.install / "notes.txt", "keep me");
  return workspace;
}

void ExpectProtectedIntact(const Workspace& workspace) {
  CHECK(ReadFile(workspace.install / "user_data" / "saves" / "slot0.sav") == "save data");
  CHECK(ReadFile(workspace.install / "user_data" / "profiles" / "profile.bin") == "profile");
  CHECK(ReadFile(workspace.install / "user_data" / "achievements.json") == "achievements");
  CHECK(ReadFile(workspace.install / "settings.toml") == "player settings");
  CHECK(ReadFile(workspace.install / "game" / "default.xex") == "game files");
  CHECK(ReadFile(workspace.install / "logs" / "session.log") == "log");
  CHECK(ReadFile(workspace.install / "notes.txt") == "keep me");
}

// Written by the launcher's own serializer, as update_controller.cpp hands the job to the helper.
void WriteJob(const Workspace& workspace, DWORD parent_pid) {
  trg::update::UpdateJob job;
  job.parent_pid = parent_pid;
  job.install_dir = workspace.install;
  job.staging_dir = workspace.staging();
  job.backup_dir = workspace.backup();
  job.manifest_file = workspace.root / "manifest.txt";
  job.restart_executable = workspace.install / "iron_man_2.exe";
  job.log_file = workspace.log();
  job.restart_arguments = {isolation::Utf8(workspace.marker_output), "--flag=with space", "--launcher"};
  Guard(workspace.job());
  std::string error;
  CHECK(trg::update::WriteUpdateJob(workspace.job(), job, error));
}

DWORD RunHelper(const Workspace& workspace, bool recover = false) {
  std::vector<std::wstring> arguments = {L"--job", workspace.job().wstring()};
  if (recover) {
    arguments.emplace_back(L"--recover");
  }
  return Run(g_helper, arguments, workspace.root);
}

void TestImports() {
  std::printf("helper imports only system libraries\n");
  const std::vector<std::string> imports = ImportedLibraries(g_helper);
  CHECK(!imports.empty());
  for (const std::string& library : imports) {
    if (!IsSystemLibrary(library)) {
      std::printf("  helper imports %s\n", library.c_str());
    }
    CHECK(IsSystemLibrary(library));
  }
}

void TestArguments() {
  std::printf("helper arguments\n");
  const Workspace workspace = NewWorkspace("arguments");
  const std::wstring job = workspace.job().wstring();
  CHECK(Run(g_helper, {}, workspace.root) == 2);
  CHECK(Run(g_helper, {L"--job"}, workspace.root) == 2);
  CHECK(Run(g_helper, {L"--job", job, L"--extra"}, workspace.root) == 2);
  CHECK(Run(g_helper, {L"--job", job, L"--job", job}, workspace.root) == 2);
  CHECK(Run(g_helper, {L"--recover", L"--job", job, L"--recover"}, workspace.root) == 2);
  // A job outside a temporary update workspace is refused before anything is written.
  const std::filesystem::path outside = g_root / "outside";
  std::error_code ec;
  std::filesystem::create_directories(outside, ec);
  WriteFile(outside / "job.txt", "format=1\n");
  CHECK(Run(g_helper, {L"--job", (outside / "job.txt").wstring()}, outside) == 2);
  CHECK(!std::filesystem::exists(outside / "trg-updater.log"));
  CHECK(Run(g_helper, {L"--job", (workspace.root / "other.txt").wstring()}, workspace.root) == 2);
  // Inside a workspace a missing job is logged.
  CHECK(RunHelper(workspace) == 2);
  const std::string log = ReadFile(workspace.log());
  CHECK(Contains(log, "trg-updater starting"));
  CHECK(Contains(log, "job read failed"));
  CHECK(Contains(log, "exit code: 2"));
  CHECK(ReadFile(workspace.install / "iron_man_2.exe") == Launcher("previous"));
}

// The restarted stand-in has written its marker; give it a moment to exit before its program file is touched.
bool WaitForRestart(const std::filesystem::path& output) {
  const bool written = WaitForMarker(output);
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  return written;
}

void TestInstall() {
  std::printf("install and restart\n");
  const Workspace workspace = NewWorkspace("install");
  WriteFile(workspace.staging() / "iron_man_2.exe", Launcher("new"));
  WriteFile(workspace.staging() / "rexruntime.dll", "new runtime");
  WriteFile(workspace.root / "manifest.txt", "format=2\n" + Sha256Hex(Launcher("new")) + " iron_man_2.exe\n" +
                                                 Sha256Hex("new runtime") + " rexruntime.dll\n");
  Parent parent(g_root / "parent install.txt");
  WriteJob(workspace, parent.pid());
  const DWORD code = RunHelper(workspace);
  CHECK(code == 0);
  CHECK(WaitForRestart(workspace.marker_output));
  CHECK(ReadFile(workspace.install / "iron_man_2.exe") == Launcher("new"));
  CHECK(ReadFile(workspace.install / "rexruntime.dll") == "new runtime");
  ExpectProtectedIntact(workspace);

  const std::string marker = ReadFile(workspace.marker_output);
  CHECK(Contains(marker, "arg1=" + isolation::Utf8(workspace.marker_output) + "\n"));
  CHECK(Contains(marker, "arg2=--flag=with space\n"));
  CHECK(Contains(marker, "arg3=--launcher\n"));
  CHECK(Contains(marker, "argc=4\n"));
  CHECK(Contains(marker, "cwd=" + isolation::Utf8(workspace.install)));
  for (const char* name : kTestVariables) {
    CHECK(Contains(marker, std::string("env_") + name + "=absent"));
  }

  const std::string log = ReadFile(workspace.log());
  CHECK(Contains(log, "install root: " + isolation::Utf8(workspace.install)));
  CHECK(Contains(log, "waiting for parent pid "));
  CHECK(Contains(log, "parent exited"));
  CHECK(Contains(log, "manifest entries: 2"));
  CHECK(Contains(log, "backup complete"));
  CHECK(Contains(log, "replacement complete"));
  CHECK(Contains(log, "verification complete"));
  CHECK(Contains(log, "restart complete"));
  CHECK(Contains(log, "exit code: 0"));
  CHECK(Contains(workspace.journal(), "committed"));
  CHECK(!std::filesystem::exists(workspace.job()));
  CHECK(!std::filesystem::exists(workspace.backup()));
  CHECK(!std::filesystem::exists(workspace.staging()));
  int leftovers = 0;
  for (const auto& entry : std::filesystem::directory_iterator(workspace.install)) {
    leftovers += Contains(isolation::Utf8(entry.path().filename()), ".trg-update-");
  }
  CHECK(leftovers == 0);
}

void TestRefusedJobs() {
  std::printf("refused jobs restart the previous launcher\n");
  // A staged file changed after it was verified: nothing is replaced.
  const Workspace changed = NewWorkspace("changed");
  WriteFile(changed.staging() / "iron_man_2.exe", Launcher("new"));
  WriteFile(changed.root / "manifest.txt", "format=2\n" + Sha256Hex("something else") + " iron_man_2.exe\n");
  {
    Parent parent(g_root / "parent changed.txt");
    WriteJob(changed, parent.pid());
    CHECK(RunHelper(changed) == 11);
  }
  CHECK(WaitForRestart(changed.marker_output));
  CHECK(Contains(ReadFile(changed.log()), "previous launcher restarted"));
  CHECK(ReadFile(changed.install / "iron_man_2.exe") == Launcher("previous"));
  CHECK(!std::filesystem::exists(changed.install / "rexruntime.dll"));
  CHECK(Contains(ReadFile(changed.log()), "preflight failed"));
  ExpectProtectedIntact(changed);

  // A job is applied once only.
  const Workspace repeated = NewWorkspace("repeated");
  WriteFile(repeated.staging() / "iron_man_2.exe", Launcher("new"));
  WriteFile(repeated.root / "manifest.txt", "format=2\n" + Sha256Hex(Launcher("new")) + " iron_man_2.exe\n");
  WriteFile(repeated.root / "journal.txt", "begin\ncommitted\n");
  {
    Parent parent(g_root / "parent repeated.txt");
    WriteJob(repeated, parent.pid());
    CHECK(RunHelper(repeated) == 4);
  }
  CHECK(WaitForRestart(repeated.marker_output));
  CHECK(ReadFile(repeated.install / "iron_man_2.exe") == Launcher("previous"));

  // Protected data in the manifest is refused.
  const Workspace protected_entry = NewWorkspace("protected");
  WriteFile(protected_entry.staging() / "iron_man_2.exe", Launcher("new"));
  WriteFile(protected_entry.staging() / "settings.toml", "replaced");
  WriteFile(protected_entry.root / "manifest.txt", "format=2\n" + Sha256Hex(Launcher("new")) +
                                                       " iron_man_2.exe\n" + Sha256Hex("replaced") +
                                                       " settings.toml\n");
  {
    Parent parent(g_root / "parent protected.txt");
    WriteJob(protected_entry, parent.pid());
    CHECK(RunHelper(protected_entry) == 4);
  }
  CHECK(WaitForRestart(protected_entry.marker_output));
  ExpectProtectedIntact(protected_entry);
  CHECK(ReadFile(protected_entry.install / "iron_man_2.exe") == Launcher("previous"));

  // A manifest path that leaves the installation is refused.
  const Workspace escaping = NewWorkspace("escaping");
  WriteFile(escaping.staging() / "iron_man_2.exe", Launcher("new"));
  WriteFile(escaping.root / "manifest.txt", "format=2\n" + Sha256Hex(Launcher("new")) + " iron_man_2.exe\n" +
                                                Sha256Hex("escaped") + " ../escaped.dll\n");
  {
    Parent parent(g_root / "parent escaping.txt");
    WriteJob(escaping, parent.pid());
    CHECK(RunHelper(escaping) == 4);
  }
  CHECK(WaitForRestart(escaping.marker_output));
  CHECK(!std::filesystem::exists(escaping.install.parent_path() / "escaped.dll"));
  CHECK(ReadFile(escaping.install / "iron_man_2.exe") == Launcher("previous"));
  ExpectProtectedIntact(escaping);
}

// iron_man_2.exe is replaced before rexruntime.dll, so a failure on rexruntime.dll must restore it.
Workspace NewTwoFileUpdate(const std::string& name) {
  Workspace workspace = NewWorkspace(name);
  WriteFile(workspace.install / "rexruntime.dll", "previous runtime");
  WriteFile(workspace.staging() / "iron_man_2.exe", Launcher("new"));
  WriteFile(workspace.staging() / "rexruntime.dll", "new runtime");
  WriteFile(workspace.root / "manifest.txt", "format=2\n" + Sha256Hex(Launcher("new")) + " iron_man_2.exe\n" +
                                                 Sha256Hex("new runtime") + " rexruntime.dll\n");
  return workspace;
}

bool NoTemporaries(const Workspace& workspace) {
  for (const auto& entry : std::filesystem::directory_iterator(workspace.install)) {
    if (Contains(isolation::Utf8(entry.path().filename()), ".trg-update-")) {
      return false;
    }
  }
  return true;
}

void ExpectRolledBack(const Workspace& workspace) {
  CHECK(ReadFile(workspace.install / "iron_man_2.exe") == Launcher("previous"));
  CHECK(ReadFile(workspace.install / "rexruntime.dll") == "previous runtime");
  CHECK(Contains(workspace.journal(), "rolledback"));
  CHECK(NoTemporaries(workspace));
  ExpectProtectedIntact(workspace);
}

// Open for reading with full sharing: preflight can still open the file for writing, but replacing it fails with
// ERROR_ACCESS_DENIED, which the helper retries for about two seconds.
HANDLE HoldOpen(const std::filesystem::path& path) {
  return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void TestWriteFailures() {
  std::printf("write failures roll back\n");
  // A staged copy that cannot be flushed is never swapped in.
  const Workspace unflushed = NewTwoFileUpdate("unflushed");
  const std::filesystem::path read_only = unflushed.staging() / "rexruntime.dll";
  CHECK(SetFileAttributesW(read_only.c_str(), FILE_ATTRIBUTE_READONLY) != 0);
  {
    Parent parent(g_root / "parent unflushed.txt");
    WriteJob(unflushed, parent.pid());
    CHECK(RunHelper(unflushed) == 6);
  }
  CHECK(WaitForRestart(unflushed.marker_output));
  SetFileAttributesW(read_only.c_str(), FILE_ATTRIBUTE_NORMAL);
  ExpectRolledBack(unflushed);
  CHECK(Contains(ReadFile(unflushed.log()), "Cannot replace rexruntime.dll"));

  std::printf("a file held for a moment is retried\n");
  const Workspace transient = NewTwoFileUpdate("transient");
  HANDLE held = HoldOpen(transient.install / "rexruntime.dll");
  CHECK(held != INVALID_HANDLE_VALUE);
  {
    Parent parent(g_root / "parent transient.txt");
    WriteJob(transient, parent.pid());
    std::thread releaser([held] {
      std::this_thread::sleep_for(std::chrono::milliseconds(1500));
      CloseHandle(held);
    });
    CHECK(RunHelper(transient) == 0);
    releaser.join();
  }
  CHECK(WaitForRestart(transient.marker_output));
  CHECK(ReadFile(transient.install / "iron_man_2.exe") == Launcher("new"));
  CHECK(ReadFile(transient.install / "rexruntime.dll") == "new runtime");
  CHECK(Contains(transient.journal(), "committed"));
  CHECK(NoTemporaries(transient));
  ExpectProtectedIntact(transient);

  std::printf("a file that stays held rolls back after bounded retries\n");
  const Workspace permanent = NewTwoFileUpdate("permanent");
  held = HoldOpen(permanent.install / "rexruntime.dll");
  CHECK(held != INVALID_HANDLE_VALUE);
  {
    Parent parent(g_root / "parent permanent.txt");
    WriteJob(permanent, parent.pid());
    const auto start = std::chrono::steady_clock::now();
    CHECK(RunHelper(permanent) == 6);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed >= std::chrono::milliseconds(1900) && elapsed < std::chrono::seconds(20));
  }
  CloseHandle(held);
  CHECK(WaitForRestart(permanent.marker_output));
  ExpectRolledBack(permanent);
}

void TestRecovery() {
  std::printf("recovery of an interrupted install\n");
  const Workspace workspace = NewWorkspace("recovery");
  WriteFile(workspace.backup() / "iron_man_2.exe", Launcher("previous"));
  WriteFile(workspace.install / "iron_man_2.exe", Launcher("half written"));
  WriteFile(workspace.install / "rexruntime.dll", "new runtime");
  WriteFile(workspace.root / "manifest.txt", "format=2\n" + Sha256Hex(Launcher("new")) + " iron_man_2.exe\n" +
                                                 Sha256Hex("new runtime") + " rexruntime.dll\n");
  WriteFile(workspace.root / "journal.txt", "begin\nreplace\t1\tiron_man_2.exe\nreplace\t0\trexruntime.dll\n");
  {
    Parent parent(g_root / "parent recovery.txt");
    WriteJob(workspace, parent.pid());
    // Without --recover an open journal is never applied again.
    CHECK(RunHelper(workspace) == 4);
  }
  CHECK(WaitForRestart(workspace.marker_output));
  CHECK(ReadFile(workspace.install / "iron_man_2.exe") == Launcher("half written"));
  {
    Parent parent(g_root / "parent recovery 2.txt");
    WriteJob(workspace, parent.pid());
    std::error_code ec;
    std::filesystem::remove(workspace.marker_output, ec);
    CHECK(RunHelper(workspace, true) == 0);
  }
  CHECK(WaitForRestart(workspace.marker_output));
  CHECK(ReadFile(workspace.install / "iron_man_2.exe") == Launcher("previous"));
  CHECK(!std::filesystem::exists(workspace.install / "rexruntime.dll"));
  ExpectProtectedIntact(workspace);
  const std::string journal = workspace.journal();
  CHECK(Contains(journal, "recovery\n") && Contains(journal, "recovered\n"));
  const std::string log = ReadFile(workspace.log());
  CHECK(Contains(log, "trg-updater starting recovery"));
  CHECK(Contains(log, "recovery result: success"));

  // Recovery runs once.
  {
    Parent parent(g_root / "parent recovery 3.txt");
    WriteJob(workspace, parent.pid());
    CHECK(RunHelper(workspace, true) == 4);
  }
  CHECK(ReadFile(workspace.install / "iron_man_2.exe") == Launcher("previous"));

  // A recovery that already ran without success is not repeated; the launcher is started to report it.
  const Workspace attempted = NewWorkspace("attempted");
  WriteFile(attempted.backup() / "iron_man_2.exe", Launcher("older"));
  WriteFile(attempted.root / "manifest.txt", "format=2\n" + Sha256Hex(Launcher("new")) + " iron_man_2.exe\n");
  WriteFile(attempted.root / "journal.txt", "begin\nreplace\t1\tiron_man_2.exe\nrecovery\n");
  {
    Parent parent(g_root / "parent attempted.txt");
    WriteJob(attempted, parent.pid());
    CHECK(RunHelper(attempted, true) == 13);
  }
  CHECK(WaitForRestart(attempted.marker_output));
  CHECK(ReadFile(attempted.install / "iron_man_2.exe") == Launcher("previous"));
  CHECK(Contains(ReadFile(attempted.log()), "already recovered once"));
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  for (const char* name : kTestVariables) {
    isolation::SetEnvironment(name, "test-value");
  }
  g_root = g_sandbox.NewDir("im2_updater_helper");
  g_temp = g_root / "temp";
  std::error_code ec;
  std::filesystem::create_directories(g_temp, ec);
  for (const char* name : {"TMP", "TEMP"}) {
    isolation::SetEnvironment(name, isolation::Utf8(g_temp).c_str());
  }
  const std::filesystem::path seen = std::filesystem::temp_directory_path(ec);
  if (ec || !isolation::IsSameOrChildPath(std::filesystem::weakly_canonical(seen, ec), g_root)) {
    std::printf("BLOCKED: the temporary folder could not be redirected into the sandbox\n");
    return isolation::kBlockedExitCode;
  }

  const std::filesystem::path updater =
      argc > 1 && argv[1][0] ? std::filesystem::path(argv[1]) : std::filesystem::path(IM2_UPDATER_EXE);
  g_helper = g_root / "helper dir" / "trg-updater.exe";
  CopyFile(updater, g_helper);

  TestImports();
  TestArguments();
  TestInstall();
  TestRefusedJobs();
  TestWriteFailures();
  TestRecovery();

  for (const char* name : kTestVariables) {
    isolation::SetEnvironment(name, nullptr);
  }
  if (!g_sandbox.CleanupAll()) {
    std::printf("FAIL: the sandbox could not be removed\n");
    ++g_failures;
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
