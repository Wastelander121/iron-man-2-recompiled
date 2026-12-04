// Regression tests for the guard that keeps every test write and removal inside its own temporary directory.

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "log_retention.h"
#include "test_isolation.h"

namespace {

namespace isolation = iron_man_2::test_isolation;
using std::filesystem::path;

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

bool Accepted(const path& candidate, const path& repo = isolation::RepoRoot()) {
  return isolation::ValidateIsolatedTestRoot(candidate, repo);
}

// A directory junction on Windows and a directory symlink elsewhere; neither needs elevation.
bool LinkDirectory(const path& link, const path& target) {
#if defined(_WIN32)
  std::wstring command = L"cmd.exe /d /c mklink /J \"" + link.native() + L"\" \"" + target.native() + L"\" >nul";
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                      &process)) {
    return false;
  }
  DWORD code = 1;
  if (WaitForSingleObject(process.hProcess, 20000) != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, 1);
  }
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return code == 0;
#else
  std::error_code ec;
  std::filesystem::create_directory_symlink(target, link, ec);
  return !ec;
#endif
}

void TestRejectedRoots() {
  std::printf("unsafe test roots are rejected\n");
  const path repo = isolation::RepoRoot();
  CHECK(!repo.empty());
  const path dir = g_sandbox.NewDir("im2_isolation_roots");
  CHECK(Accepted(dir));
  CHECK(!Accepted({}));
  CHECK(!Accepted("logs"));
  CHECK(!Accepted("."));
  CHECK(!Accepted(".."));
  CHECK(!Accepted(dir / ".."));
  CHECK(!Accepted(dir.root_path()));
  CHECK(!Accepted(repo));
  CHECK(!Accepted(repo.parent_path()));
  CHECK(!Accepted(repo / "tests"));
  CHECK(!Accepted(repo / ".git"));
  CHECK(!Accepted(dir / "missing"));
  CHECK(g_sandbox.Write(dir / "file.txt", "x"));
  CHECK(!Accepted(dir / "file.txt"));
  CHECK(!Accepted(dir, {}));
}

void TestRepositoryLikeRoots() {
  std::printf("repositories and their ancestors are rejected\n");
  const path outer = g_sandbox.NewDir("im2_isolation_repo");
  const path repo = outer / "repo";
  CHECK(g_sandbox.Write(repo / "src" / "file.txt", "x"));
  CHECK(!g_sandbox.Write(repo / ".git" / "HEAD", "ref\n"));
  std::filesystem::create_directories(repo / ".git");
  std::filesystem::create_directories(outer / "agent" / ".claude");
  CHECK(!Accepted(repo));
  CHECK(!Accepted(repo / ".git"));
  CHECK(!Accepted(outer / "agent"));
  CHECK(!Accepted(repo, repo));
  CHECK(!Accepted(repo / "src", repo));
  CHECK(!Accepted(outer, repo));
  CHECK(!iron_man_2::ValidateRetentionDirectory(repo));
  CHECK(!iron_man_2::ValidateRetentionDirectory(repo / ".git"));

  const isolation::IsolatedTempDir inside_repo("im2_never", repo, repo);
  CHECK(!inside_repo.ok());
  size_t entries = 0;
  for (const auto& entry : std::filesystem::directory_iterator(repo)) {
    entries += entry.exists() ? 1 : 0;
  }
  CHECK(entries == 2);
}

void TestTags() {
  std::printf("directory tags cannot leave the temporary folder\n");
  for (const char* tag : {"", "..", ".", "a/b", "../escape", ".git"}) {
    const isolation::IsolatedTempDir dir(tag);
    CHECK(!dir.ok());
  }
}

void TestOutsideDestinations() {
  std::printf("destinations outside the directory are refused\n");
  const isolation::IsolatedTempDir owner("im2_isolation_owner");
  const isolation::IsolatedTempDir other("im2_isolation_other");
  CHECK(owner.ok() && other.ok());
  CHECK(owner.Child("a/b.log") == owner.path() / "a/b.log");
  CHECK(owner.Child({}).empty());
  CHECK(owner.Child("..").empty());
  CHECK(owner.Child("../b.log").empty());
  CHECK(owner.Child("a/../../b.log").empty());
  CHECK(owner.Child(".git/config").empty());
  CHECK(owner.Child(other.path()).empty());
  CHECK(!owner.Contains({}));
  CHECK(!owner.Contains("b.log"));
  CHECK(!owner.Contains(owner.path().parent_path() / "b.log"));
  CHECK(!owner.Contains(owner.path() / ".." / "b.log"));
  CHECK(!owner.Contains(isolation::RepoRoot() / "b.log"));
  CHECK(!owner.Contains(path(owner.path().native() + path("-sibling").native()) / "b.log"));

  CHECK(!isolation::WriteText(owner, other.path() / "b.log", "x"));
  CHECK(!isolation::WriteText(owner, owner.path() / ".." / "b.log", "x"));
  CHECK(!g_sandbox.Write(other.path() / "b.log", "x"));
  CHECK(std::filesystem::is_empty(other.path()));
}

void TestLinksAreNotFollowed() {
  std::printf("links out of a directory block use and cleanup\n");
  isolation::IsolatedTempDir owner("im2_isolation_link");
  isolation::IsolatedTempDir target("im2_isolation_target");
  CHECK(owner.ok() && target.ok());
  CHECK(isolation::WriteText(target, target.path() / "iron_man_2_001.log", "target log\n"));
  const path link = owner.path() / "link";
  CHECK(LinkDirectory(link, target.path()));
  CHECK(isolation::IsLinkOrReparse(link));
  CHECK(!Accepted(link));
  CHECK(!iron_man_2::ValidateRetentionDirectory(link));

  iron_man_2::RetentionPolicy none;
  none.max_normal_logs = 0;
  none.max_crash_sessions = 0;
  CHECK(iron_man_2::EnforceLogRetention(owner.path(), {}, none).removed_files == 0);

  CHECK(!owner.Cleanup());
  CHECK(std::filesystem::exists(target.path() / "iron_man_2_001.log"));

  std::error_code ec;
  if (owner.Contains(link) && isolation::IsLinkOrReparse(link)) {
    std::filesystem::remove(link, ec);
  }
  CHECK(!ec);
  CHECK(std::filesystem::exists(target.path() / "iron_man_2_001.log"));
  CHECK(owner.Cleanup());
  CHECK(target.Cleanup());
}

}  // namespace

int main() {
  TestRejectedRoots();
  TestRepositoryLikeRoots();
  TestTags();
  TestOutsideDestinations();
  TestLinksAreNotFollowed();

  CHECK(g_sandbox.CleanupAll());
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
