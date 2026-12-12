// Updater network tests: the controller and the TRG transport against a scripted loopback HTTP server on a free
// port. Nothing reaches the network; the temporary folder the updater uses is redirected into a sandbox.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "test_loopback.h"

#ifndef _WIN32
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#endif

#include <trg/download.h>

#include "port_version.h"
#include "runtime_package_fixture.h"
#include "test_isolation.h"
#include "update_config.h"
#include "updater/sha256.h"
#include "updater/third_party/miniz/miniz.h"
#include "updater/update_controller.h"
#include "updater/update_job.h"
#include "updater/update_journal.h"
#include "updater/update_paths.h"
#include "updater/update_platform.h"

using namespace trg::update;
namespace isolation = iron_man_2::test_isolation;

#ifndef _WIN32
namespace {

enum class PollFault { kNone, kFail, kInterrupt };
std::atomic<PollFault> g_poll_fault{PollFault::kNone};
std::atomic<int> g_poll_interrupts{0};
std::filesystem::path g_poll_fail_after;

}  // namespace

// Replaces the C library's poll in this test program, so the curl transport can be given poll() errors.
extern "C" int poll(pollfd* fds, nfds_t count, int timeout) {
  using Poll = int (*)(pollfd*, nfds_t, int);
  static const Poll real = reinterpret_cast<Poll>(dlsym(RTLD_NEXT, "poll"));
  const PollFault fault = g_poll_fault.load();
  if (fault == PollFault::kFail && std::filesystem::exists(g_poll_fail_after)) {
    errno = ENOMEM;
    return -1;
  }
  if (fault == PollFault::kInterrupt && g_poll_interrupts.fetch_sub(1) > 0) {
    errno = EINTR;
    return -1;
  }
  return real(fds, count, timeout);
}
#endif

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

using iron_man_2::test_loopback::CloseSocket;
using iron_man_2::test_loopback::kNoSignal;
using iron_man_2::test_loopback::kNoSocket;
using iron_man_2::test_loopback::Listener;
using iron_man_2::test_loopback::Readable;
using iron_man_2::test_loopback::Socket;

struct Step {
  enum class Kind { kBody, kStatus, kRedirect, kCutShort, kStall, kNoLength, kChunked, kChunkedCut, kDrip, kSilent };
  Kind kind = Kind::kBody;
  int status = 200;
  std::string body;
  std::string location;
  std::string headers;
};

Step Body(std::string body) { return {Step::Kind::kBody, 200, std::move(body), {}, {}}; }
Step Status(int status) { return {Step::Kind::kStatus, status, "unavailable", {}, {}}; }
Step RetryAfter(int status, const std::string& value) {
  return {Step::Kind::kStatus, status, "busy", {}, "Retry-After: " + value + "\r\n"};
}
Step Redirect(std::string location) { return {Step::Kind::kRedirect, 302, {}, std::move(location), {}}; }
Step CutShort(std::string body) { return {Step::Kind::kCutShort, 200, std::move(body), {}, {}}; }
Step Stall(std::string body) { return {Step::Kind::kStall, 200, std::move(body), {}, {}}; }
Step RedirectWithBody(std::string location, std::string body) {
  return {Step::Kind::kRedirect, 302, std::move(body), std::move(location), {}};
}
Step NoLength(std::string body) { return {Step::Kind::kNoLength, 200, std::move(body), {}, {}}; }
Step Chunked(std::string body) { return {Step::Kind::kChunked, 200, std::move(body), {}, {}}; }
Step ChunkedCut(std::string body) { return {Step::Kind::kChunkedCut, 200, std::move(body), {}, {}}; }
// One byte every 100 ms, each well inside the receive timeout.
Step Drip(std::string body) { return {Step::Kind::kDrip, 200, std::move(body), {}, {}}; }
// Reads the request and never answers.
Step Silent() { return {Step::Kind::kSilent, 200, {}, {}, {}}; }

// Serves one connection at a time on 127.0.0.1 and a port the system picks. A path's steps answer its requests
// in order; the last one repeats.
class Server {
 public:
  Server() {
    thread_ = std::thread([this] { Run(); });
  }
  ~Server() {
    stop_ = true;
    thread_.join();
  }

  std::string Url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(listener_.port()) + path; }
  bool Allows(const std::string& url) const { return url.rfind(Url("/"), 0) == 0; }

  void Script(const std::string& path, std::vector<Step> steps) {
    std::lock_guard<std::mutex> lock(mutex_);
    scripts_[path] = std::move(steps);
    counts_[path] = 0;
  }
  int Requests(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    return counts_[path];
  }
  std::string LastRequest(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_[path];
  }

 private:
  void Run() {
    while (!stop_) {
      if (!Readable(listener_.socket_handle(), 50)) {
        continue;
      }
      const Socket client = accept(listener_.socket_handle(), nullptr, nullptr);
      if (client != kNoSocket) {
        Serve(client);
        CloseSocket(client);
      }
    }
  }

  void Send(Socket client, const std::string& text) { send(client, text.data(), int(text.size()), kNoSignal); }

  void Serve(Socket client) {
    std::string request;
    char buffer[2048];
    while (request.find("\r\n\r\n") == std::string::npos && Readable(client, 2000)) {
      const int count = recv(client, buffer, sizeof(buffer), 0);
      if (count <= 0) {
        return;
      }
      request.append(buffer, size_t(count));
    }
    const size_t start = request.find(' ');
    const size_t end = request.find(' ', start + 1);
    if (start == std::string::npos || end == std::string::npos) {
      return;
    }
    const std::string path = request.substr(start + 1, end - start - 1);

    Step step = Status(404);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto script = scripts_.find(path);
      requests_[path] = request;
      if (script != scripts_.end()) {
        const int index = counts_[path]++;
        step = script->second[std::min<size_t>(size_t(index), script->second.size() - 1)];
      }
    }

    const auto head = [&](int status, size_t length, const std::string& extra) {
      return "HTTP/1.1 " + std::to_string(status) + " Scripted\r\nContent-Length: " + std::to_string(length) +
             "\r\nConnection: close\r\n" + extra + "\r\n";
    };
    switch (step.kind) {
      case Step::Kind::kBody:
      case Step::Kind::kStatus:
        Send(client, head(step.status, step.body.size(), step.headers) + step.body);
        break;
      case Step::Kind::kRedirect:
        Send(client, head(step.status, step.body.size(), "Location: " + step.location + "\r\n") + step.body);
        break;
      case Step::Kind::kCutShort:
        Send(client, head(200, step.body.size(), "") + step.body.substr(0, step.body.size() / 2));
        break;
      case Step::Kind::kStall:
        Send(client, head(200, step.body.size(), "") + step.body.substr(0, step.body.size() / 2));
        while (!stop_ && Readable(client, 50) == false) {
        }
        break;
      case Step::Kind::kNoLength:
        Send(client, "HTTP/1.1 200 Scripted\r\nConnection: close\r\n\r\n" + step.body);
        break;
      case Step::Kind::kChunked:
      case Step::Kind::kChunkedCut: {
        char size[32];
        std::snprintf(size, sizeof(size), "%zx\r\n", step.body.size());
        std::string text = "HTTP/1.1 200 Scripted\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n" +
                           std::string(size) + step.body;
        if (step.kind == Step::Kind::kChunked) {
          text += "\r\n0\r\n\r\n";
        } else {
          text.resize(text.size() - step.body.size() / 2);
        }
        Send(client, text);
        break;
      }
      case Step::Kind::kDrip:
        Send(client, head(200, step.body.size(), ""));
        for (size_t i = 0; i < step.body.size() && !stop_ && !Readable(client, 100); ++i) {
          Send(client, step.body.substr(i, 1));
        }
        break;
      case Step::Kind::kSilent:
        while (!stop_ && !Readable(client, 50)) {
        }
        break;
    }
  }

  Listener listener_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::map<std::string, std::vector<Step>> scripts_;
  std::map<std::string, int> counts_;
  std::map<std::string, std::string> requests_;
};

std::filesystem::path NewDir(const std::string& tag) {
  static int counter = 0;
  const std::filesystem::path path = g_root / (tag + "-" + std::to_string(++counter));
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  return path;
}

void WriteText(const std::filesystem::path& path, const std::string& text) {
  if (!g_sandbox.Owns(path)) {
    std::printf("BLOCKED: write outside the sandbox\n");
    std::exit(isolation::kBlockedExitCode);
  }
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << text;
}

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

std::string MakeZip(const std::vector<std::pair<std::string, std::string>>& entries) {
  mz_zip_archive archive{};
  if (mz_zip_writer_init_heap(&archive, 0, 0) == MZ_FALSE) {
    return {};
  }
  for (const auto& [name, content] : entries) {
    if (mz_zip_writer_add_mem(&archive, name.c_str(), content.data(), content.size(), MZ_BEST_COMPRESSION) ==
        MZ_FALSE) {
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

constexpr const char* kPackageName = "IronMan2Recompiled-v0.0.2-windows-x64.zip";
constexpr const char* kChecksumName = "IronMan2Recompiled-v0.0.2-windows-x64.zip.sha256";

struct Fixture {
  Server server;
  std::filesystem::path install = NewDir("install");
  std::string package = MakeZip({{"iron_man_2.exe", "new launcher"}, {"rexruntime.dll", "runtime"}});

  std::string ReleaseJson(bool with_digest, const std::string& extra_asset = {}) {
    const std::string digest = with_digest ? ",\"digest\":\"sha256:" + Sha256Hex(package) + "\"" : std::string();
    const std::string checksum = "{\"name\":\"" + std::string(kChecksumName) + "\",\"browser_download_url\":\"" +
                                 server.Url("/checksum") + "\",\"size\":100}";
    return "{\"tag_name\":\"v0.0.2\",\"draft\":false,\"prerelease\":false,\"html_url\":\"" + server.Url("/page") +
           "\",\"body\":\"Fixes.\",\"assets\":[{\"name\":\"" + kPackageName + "\",\"browser_download_url\":\"" +
           server.Url("/package") + "\",\"size\":" + std::to_string(package.size()) + digest + "}," + checksum +
           extra_asset + "]}";
  }

  UpdateConfig Config() {
    UpdateConfig config;
    config.current_version = "0.0.1";
    config.releases_url = server.Url("/release");
    config.user_agent = "updater-network-tests";
    config.asset_name = [](const SemanticVersion&) { return std::string(kPackageName); };
    config.checksum_asset_name = [](const SemanticVersion&) { return std::string(kChecksumName); };
    config.install_dir = install;
    config.restart_executable = install / "iron_man_2.exe";
    config.required_staged_files = {"iron_man_2.exe"};
    config.install_supported = true;
    config.url_filter = [this](const std::string& url) { return server.Allows(url); };
    config.connect_timeout_ms = 2000;
    config.receive_timeout_ms = 400;
    // Each failure stops at once and offers Retry; the automatic retries have their own test.
    config.max_attempts = 1;
    config.retry_base_delay_ms = 10;
    config.retry_max_delay_ms = 2000;
    return config;
  }

  void ServeRelease(bool with_digest) { server.Script("/release", {Body(ReleaseJson(with_digest))}); }
};

bool Working(UpdateState state) {
  return state == UpdateState::kChecking || state == UpdateState::kDownloading ||
         state == UpdateState::kVerifying || state == UpdateState::kPreparing;
}

// Polls like the launcher does until the controller leaves its working states, or the deadline passes.
UpdateSnapshot Settle(UpdateController& controller, int limit_ms = 15000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);
  do {
    controller.Poll();
    if (!Working(controller.snapshot().state) && !controller.Busy()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  } while (std::chrono::steady_clock::now() < deadline);
  const UpdateSnapshot snapshot = controller.snapshot();
  if (snapshot.state == UpdateState::kFailed) {
    std::printf("    (failed: %s)\n", snapshot.error.c_str());
  }
  return snapshot;
}

UpdateSnapshot CheckAndSettle(UpdateController& controller) {
  controller.StartCheck(true);
  return Settle(controller);
}

UpdateSnapshot DownloadAndSettle(UpdateController& controller) {
  controller.StartDownload();
  return Settle(controller);
}

UpdateSnapshot RetryAndSettle(UpdateController& controller) {
  controller.Retry();
  return Settle(controller);
}

int Workspaces() {
  int count = 0;
  const std::string prefix = std::string(kWorkspacePrefix) + std::to_string(CurrentProcessId()) + "-";
  std::error_code ec;
  for (std::filesystem::directory_iterator it(std::filesystem::temp_directory_path(), ec), end; !ec && it != end;
       it.increment(ec)) {
    if (Utf8Path(it->path().filename()).rfind(prefix, 0) == 0) {
      ++count;
    }
  }
  return count;
}

void ExpectFailedWithRetry(const UpdateSnapshot& snapshot) {
  CHECK(snapshot.state == UpdateState::kFailed);
  CHECK(snapshot.retry_available);
  CHECK(!snapshot.error.empty());
}

long long MillisecondsSince(std::chrono::steady_clock::time_point started) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
}

bool WaitForRequest(Server& server, const std::string& path, int count = 1) {
  for (int i = 0; i < 500 && server.Requests(path) < count; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return server.Requests(path) >= count;
}

class LogLines {
 public:
  std::function<void(std::string_view)> Sink() {
    return [this](std::string_view text) {
      std::lock_guard<std::mutex> lock(mutex_);
      lines_.emplace_back(text);
    };
  }
  bool Contains(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(lines_.begin(), lines_.end(),
                       [&](const std::string& line) { return line.find(text) != std::string::npos; });
  }

 private:
  std::mutex mutex_;
  std::vector<std::string> lines_;
};

void TestReleaseCheckFailures() {
  std::printf("release check failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.server.Script("/release", {Status(504), Body(fixture.ReleaseJson(true))});
  UpdateSnapshot snapshot = CheckAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.retry_check);
  CHECK(snapshot.error.find("504") != std::string::npos);
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kAvailable);
  CHECK(snapshot.latest_version == "0.0.2");
  CHECK(snapshot.current_version == "0.0.1");
  CHECK(snapshot.release_notes == "Fixes.");
  CHECK(snapshot.stable_channel);
  CHECK(snapshot.bytes_total == fixture.package.size());
  CHECK(fixture.server.Requests("/release") == 2);

  Fixture closed;
  UpdateController closed_controller(closed.Config());
  closed.server.Script("/release", {CutShort(closed.ReleaseJson(true)), Body(closed.ReleaseJson(true))});
  ExpectFailedWithRetry(CheckAndSettle(closed_controller));
  CHECK(RetryAndSettle(closed_controller).state == UpdateState::kAvailable);

  Fixture stalled;
  UpdateController stalled_controller(stalled.Config());
  stalled.server.Script("/release", {Stall(stalled.ReleaseJson(true)), Body(stalled.ReleaseJson(true))});
  const auto started = std::chrono::steady_clock::now();
  ExpectFailedWithRetry(CheckAndSettle(stalled_controller));
  CHECK(MillisecondsSince(started) < 10000);
  CHECK(RetryAndSettle(stalled_controller).state == UpdateState::kAvailable);

  Fixture large;
  UpdateController large_controller(large.Config());
  large.server.Script("/release", {Body(std::string(size_t(5) << 20, ' '))});
  ExpectFailedWithRetry(CheckAndSettle(large_controller));

  Fixture duplicated;
  UpdateController duplicated_controller(duplicated.Config());
  const std::string copy = ",{\"name\":\"" + std::string(kPackageName) + "\",\"browser_download_url\":\"" +
                           duplicated.server.Url("/other") + "\",\"size\":10}";
  duplicated.server.Script("/release", {Body(duplicated.ReleaseJson(true, copy))});
  snapshot = CheckAndSettle(duplicated_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("more than once") != std::string::npos);

  Fixture prerelease;
  UpdateController prerelease_controller(prerelease.Config());
  std::string json = prerelease.ReleaseJson(true);
  json.replace(json.find("\"prerelease\":false"), 18, "\"prerelease\":true");
  prerelease.server.Script("/release", {Body(json)});
  CHECK(CheckAndSettle(prerelease_controller).state == UpdateState::kNoUpdate);
}

void TestChecksumFailures() {
  std::printf("checksum requests and strict checksum files\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(false);
  fixture.server.Script("/package", {Body(fixture.package)});
  fixture.server.Script("/checksum", {Status(504), Body(Sha256Hex(fixture.package) + "  " + kPackageName + "\n")});
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  const int workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(!snapshot.retry_check);
  CHECK(snapshot.error.find("504") != std::string::npos);
  CHECK(fixture.server.Requests("/package") == 0);
  CHECK(Workspaces() == workspaces);
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(fixture.server.Requests("/checksum") == 2);

  const std::string hash = Sha256Hex(fixture.package);
  for (const std::string& text : {hash + "\n", hash + "  other.zip\n",
                                  hash + "  " + kPackageName + "\n" + hash + "  " + kPackageName + "\n",
                                  Sha256Hex("other") + "  other.zip\n" + "garbage line\n"}) {
    Fixture strict;
    UpdateController strict_controller(strict.Config());
    strict.ServeRelease(false);
    strict.server.Script("/package", {Body(strict.package)});
    strict.server.Script("/checksum", {Body(text)});
    CHECK(CheckAndSettle(strict_controller).state == UpdateState::kAvailable);
    snapshot = DownloadAndSettle(strict_controller);
    ExpectFailedWithRetry(snapshot);
    CHECK(snapshot.error.find("no single SHA-256") != std::string::npos);
    CHECK(strict.server.Requests("/package") == 0);
  }

  Fixture other_first;
  UpdateController other_controller(other_first.Config());
  other_first.ServeRelease(false);
  other_first.server.Script("/package", {Body(other_first.package)});
  other_first.server.Script("/checksum", {Body(Sha256Hex("x") + "  IronMan2Recompiled-v0.0.2-x86_64.AppImage\n" +
                                               Sha256Hex(other_first.package) + " *" + kPackageName + "\n")});
  CHECK(CheckAndSettle(other_controller).state == UpdateState::kAvailable);
  CHECK(DownloadAndSettle(other_controller).state == UpdateState::kReadyToRestart);
}

void TestPackageFailures() {
  std::printf("package download failures\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  fixture.server.Script("/package", {Status(504), Body(fixture.package)});
  const int workspaces = Workspaces();
  UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("504") != std::string::npos);
  CHECK(snapshot.progress < 0.0f);
  CHECK(Workspaces() == workspaces);
  snapshot = RetryAndSettle(controller);
  CHECK(snapshot.state == UpdateState::kReadyToRestart);
  CHECK(snapshot.bytes_received == fixture.package.size());

  Fixture closed;
  UpdateController closed_controller(closed.Config());
  closed.ServeRelease(true);
  CHECK(CheckAndSettle(closed_controller).state == UpdateState::kAvailable);
  closed.server.Script("/package", {CutShort(closed.package), CutShort(closed.package), Body(closed.package)});
  const int closed_workspaces = Workspaces();
  ExpectFailedWithRetry(DownloadAndSettle(closed_controller));
  CHECK(Workspaces() == closed_workspaces);
  ExpectFailedWithRetry(RetryAndSettle(closed_controller));
  CHECK(RetryAndSettle(closed_controller).state == UpdateState::kReadyToRestart);
  CHECK(closed.server.Requests("/package") == 3);

  Fixture stalled;
  UpdateController stalled_controller(stalled.Config());
  stalled.ServeRelease(true);
  CHECK(CheckAndSettle(stalled_controller).state == UpdateState::kAvailable);
  stalled.server.Script("/package", {Stall(stalled.package), Body(stalled.package)});
  const auto started = std::chrono::steady_clock::now();
  ExpectFailedWithRetry(DownloadAndSettle(stalled_controller));
  CHECK(!stalled_controller.Busy());
  CHECK(MillisecondsSince(started) < 10000);
  CHECK(RetryAndSettle(stalled_controller).state == UpdateState::kReadyToRestart);

  Fixture oversized;
  UpdateController oversized_controller(oversized.Config());
  oversized.ServeRelease(true);
  CHECK(CheckAndSettle(oversized_controller).state == UpdateState::kAvailable);
  oversized.server.Script("/package", {Body(std::string(size_t(2) << 20, 'x'))});
  ExpectFailedWithRetry(DownloadAndSettle(oversized_controller));

  Fixture corrupt;
  UpdateController corrupt_controller(corrupt.Config());
  corrupt.ServeRelease(true);
  CHECK(CheckAndSettle(corrupt_controller).state == UpdateState::kAvailable);
  std::string altered = corrupt.package;
  altered.back() = static_cast<char>(altered.back() ^ 0x55);
  corrupt.server.Script("/package", {Body(altered)});
  snapshot = DownloadAndSettle(corrupt_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("SHA-256") != std::string::npos);
}

// The package must be a ZIP whose files pass every staging check; the workspace is removed whenever it is refused.
void TestPackageContent() {
  std::printf("package signature, content and disk space\n");
  const auto attempt = [](const std::string& body, const std::function<void(UpdateConfig&)>& adjust = {}) {
    Fixture fixture;
    fixture.package = body;
    UpdateConfig config = fixture.Config();
    if (adjust) {
      adjust(config);
    }
    UpdateController controller(config);
    fixture.ServeRelease(true);
    fixture.server.Script("/package", {Body(body)});
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    const int workspaces = Workspaces();
    const UpdateSnapshot snapshot = DownloadAndSettle(controller);
    CHECK(Workspaces() == workspaces);
    return snapshot;
  };
  UpdateSnapshot snapshot = attempt("this is not an archive");
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("not an update package") != std::string::npos);
  snapshot = attempt(MakeZip({{"iron_man_2.exe", "x"}, {"../escape.dll", "x"}}));
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("unsafe path") != std::string::npos);
  snapshot = attempt(MakeZip({{"iron_man_2.exe", "x"}, {"user_data/saves/a", "x"}}));
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("protected") != std::string::npos);
  snapshot = attempt(MakeZip({{"readme.txt", "x"}}));
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("iron_man_2.exe") != std::string::npos);
  snapshot = attempt(MakeZip({{"iron_man_2.exe", "x"}}), [](UpdateConfig& config) {
    config.free_space = [](const std::filesystem::path&) { return std::optional<std::uintmax_t>(4096); };
  });
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("disk space") != std::string::npos);

  // The manifest the helper reads names each prepared file with its hash.
  Fixture good;
  UpdateController controller(good.Config());
  good.ServeRelease(true);
  good.server.Script("/package", {Body(good.package)});
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  CHECK(DownloadAndSettle(controller).state == UpdateState::kReadyToRestart);
  std::filesystem::path manifest;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(std::filesystem::temp_directory_path(), ec), end; !ec && it != end;
       it.increment(ec)) {
    if (std::filesystem::exists(it->path() / "manifest.txt")) {
      manifest = it->path() / "manifest.txt";
    }
  }
  const std::string text = ReadText(manifest);
  CHECK(text.starts_with(std::string(kManifestFormat) + "\n"));
  CHECK(text.find(Sha256Hex("new launcher") + " iron_man_2.exe\n") != std::string::npos);
  CHECK(text.find(Sha256Hex("runtime") + " rexruntime.dll\n") != std::string::npos);

  // Cancel on a prepared update discards it and offers the download again.
  const int workspaces = Workspaces();
  controller.Cancel();
  CHECK(controller.snapshot().state == UpdateState::kAvailable);
  CHECK(Workspaces() == workspaces - 1);
#if !defined(_WIN32)
  CHECK(!controller.BeginInstall());
#endif
}

// The Release modules as baseline.env of the active stack lists them, read the way cmake/Sdk.cmake reads it.
std::vector<std::string> BaselineReleaseModules() {
  const auto value = [](const std::filesystem::path& file, const std::string& key) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      if (line.starts_with(key + "=")) {
        return line.substr(key.size() + 1);
      }
    }
    return std::string();
  };
  const auto split = [](const std::string& text) {
    std::vector<std::string> items;
    size_t start = 0;
    while (start <= text.size() && !text.empty()) {
      const size_t comma = std::min(text.find(',', start), text.size());
      if (comma > start) {
        items.push_back(text.substr(start, comma - start));
      }
      start = comma + 1;
    }
    return items;
  };
  const std::filesystem::path patches = std::filesystem::path(IM2_REPO_ROOT) / "patches";
  const std::string stack = value(patches / "rexglue-sdk-stack.env", "ACTIVE_SDK_STACK");
  const std::filesystem::path baseline = patches / stack / "baseline.env";
  const std::vector<std::string> omits = split(value(baseline, "SDK_RELEASE_OMITS"));
  std::vector<std::string> modules;
  for (const std::string& module : split(value(baseline, "SDK_WINDOWS_MODULES"))) {
    if (std::find(omits.begin(), omits.end(), module) == omits.end()) {
      modules.push_back(module + ".dll");
    }
  }
  return modules;
}

// The Windows package rules. Linux ships an AppImage instead, but the rules are the same code and are checked there
// too.
void UseModularPackageRules(UpdateConfig& config) {
#ifdef _WIN32
  const UpdateConfig production = iron_man_2::MakeUpdateConfig(config.install_dir);
  config.required_staged_files = production.required_staged_files;
  config.retired_files = production.retired_files;
  config.validate_staging = production.validate_staging;
#else
  const std::vector<std::string> modules = iron_man_2::ReleaseRuntimeModules();
  config.required_staged_files = {std::string(iron_man_2::kProgramName), "trg-updater.exe",
                                  std::string(iron_man_2::kRuntimeStampName)};
  config.required_staged_files.insert(config.required_staged_files.end(), modules.begin(), modules.end());
  config.retired_files = iron_man_2::RetiredRuntimeFiles();
  config.validate_staging = [modules](const std::filesystem::path& root) {
    return iron_man_2::RuntimePackageProblem(root, modules, iron_man_2::RetiredRuntimeFiles());
  };
#endif
}

void TestModularPackage() {
  std::printf("modular runtime package: modules, stamp, program and the old layout\n");
  namespace fixture = runtime_package_fixture;
  const std::vector<std::string> modules = iron_man_2::ReleaseRuntimeModules();
  CHECK(modules == BaselineReleaseModules());
  CHECK(std::find(modules.begin(), modules.end(), "rexgpu-xenos-vulkan.dll") != modules.end());
  const fixture::Files valid = fixture::Package(modules);

  struct Result {
    UpdateSnapshot snapshot;
    std::string manifest;
  };
  const auto attempt = [](const fixture::Files& files, const std::function<void(UpdateConfig&)>& rules) {
    Fixture server;
    server.package = MakeZip(files);
    UpdateConfig config = server.Config();
    rules(config);
    Result result;
    {
      UpdateController controller(config);
      server.ServeRelease(true);
      server.server.Script("/package", {Body(server.package)});
      CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
      const int workspaces = Workspaces();
      result.snapshot = DownloadAndSettle(controller);
      if (result.snapshot.state == UpdateState::kReadyToRestart) {
        std::error_code ec;
        for (std::filesystem::directory_iterator it(std::filesystem::temp_directory_path(), ec), end;
             !ec && it != end; it.increment(ec)) {
          if (std::filesystem::exists(it->path() / "manifest.txt")) {
            result.manifest = ReadText(it->path() / "manifest.txt");
          }
        }
        controller.Cancel();
      } else {
        CHECK(Workspaces() == workspaces);
      }
    }
    // Nothing reaches the installation before the helper runs.
    CHECK(std::filesystem::is_empty(server.install));
    return result;
  };
  const auto refused = [&](const char* label, const fixture::Files& files, const std::string& reason) {
    const Result result = attempt(files, UseModularPackageRules);
    ExpectFailedWithRetry(result.snapshot);
    if (result.snapshot.error.find(reason) == std::string::npos) {
      std::printf("  %s: expected \"%s\", got \"%s\"\n", label, reason.c_str(), result.snapshot.error.c_str());
      CHECK(false);
    }
  };

  const Result accepted = attempt(valid, UseModularPackageRules);
  CHECK(accepted.snapshot.state == UpdateState::kReadyToRestart);
  CHECK(accepted.manifest.starts_with(std::string(kManifestFormat) + "\n"));
  for (const auto& [path, content] : valid) {
    CHECK(accepted.manifest.find(Sha256Hex(content) + " " + path + "\n") != std::string::npos);
  }
  for (const std::string& name : iron_man_2::RetiredRuntimeFiles()) {
    CHECK(accepted.manifest.find(std::string(kManifestRetirePrefix) + name + "\n") != std::string::npos);
  }

  refused("missing module", fixture::Without(valid, "rexkernel.dll"), "does not contain rexkernel.dll");
  refused("missing GPU plugin", fixture::Without(valid, "rexgpu-xenos-vulkan.dll"),
          "does not contain rexgpu-xenos-vulkan.dll");
  refused("missing runtime stamp", fixture::Without(valid, std::string(iron_man_2::kRuntimeStampName)),
          "does not contain " + std::string(iron_man_2::kRuntimeStampName));
  refused("damaged runtime stamp",
          fixture::With(valid, std::string(iron_man_2::kRuntimeStampName), "sdk_version=0.13.1\n"),
          "runtime stamp is damaged");
  refused("stale module", fixture::With(valid, "rexgpu.dll", fixture::ModuleBytes("rexgpu.dll", "older patched")),
          "rexgpu.dll in the update is not the library its runtime stamp records");
  refused("stock module", fixture::With(valid, "rexkernel.dll", fixture::ModuleBytes("rexkernel.dll", "stock v0.13.1")),
          "rexkernel.dll in the update is not the library its runtime stamp records");
  refused("incompatible runtime",
          fixture::With(fixture::Package(modules, fixture::kOtherFingerprint), std::string(iron_man_2::kProgramName),
                        "MZ program built against " + fixture::kFingerprint),
          "was not built against the runtime it carries");
  refused("hybrid runtime", fixture::With(valid, "rexruntime.dll", "MZ v0.10 runtime"),
          "mixes the old runtime file rexruntime.dll");
  refused("hybrid GPU plugin", fixture::With(valid, "rexgpu-xenos.dll", "MZ v0.10 GPU plugin"),
          "mixes the old runtime file rexgpu-xenos.dll");
  refused("debug module", fixture::With(valid, "rexbaserd.dll", fixture::ModuleBytes("rexbaserd.dll")),
          "does not use: rexbaserd.dll");
  refused("v0.10 package", fixture::MonolithicPackage(), "does not contain");

  // An installed v0.10 launcher demands its own runtime files, so it refuses the modular package and installs nothing.
  const Result old_launcher = attempt(valid, [](UpdateConfig& config) {
    config.required_staged_files = fixture::MonolithicRequiredFiles();
  });
  ExpectFailedWithRetry(old_launcher.snapshot);
  CHECK(old_launcher.snapshot.error.find("does not contain") != std::string::npos);
}

void TestAutomaticRetries() {
  std::printf("automatic retries, Retry-After and the deadline\n");
  {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.max_attempts = 3;
    LogLines log;
    config.log = log.Sink();
    UpdateController controller(config);
    fixture.server.Script("/release", {Status(503), Status(502), Body(fixture.ReleaseJson(true))});
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    CHECK(fixture.server.Requests("/release") == 3);
    CHECK(log.Contains("retrying in"));

    fixture.server.Script("/package", {RetryAfter(429, "1"), Body(fixture.package)});
    const auto started = std::chrono::steady_clock::now();
    CHECK(DownloadAndSettle(controller).state == UpdateState::kReadyToRestart);
    CHECK(fixture.server.Requests("/package") == 2);
#ifdef _WIN32
    CHECK(MillisecondsSince(started) >= 900);
#else
    (void)started;
#endif
  }
  {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.max_attempts = 5;
    UpdateController controller(config);
    fixture.server.Script("/release", {Status(404)});
    CHECK(CheckAndSettle(controller).state == UpdateState::kNoUpdate);
    CHECK(fixture.server.Requests("/release") == 1);
  }
  {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.max_attempts = 5;
    UpdateController controller(config);
    fixture.ServeRelease(true);
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    fixture.server.Script("/package", {Status(403)});
    ExpectFailedWithRetry(DownloadAndSettle(controller));
    CHECK(fixture.server.Requests("/package") == 1);
    fixture.server.Script("/package", {RetryAfter(503, "3600"), Body(fixture.package)});
    const UpdateSnapshot snapshot = RetryAndSettle(controller);
    ExpectFailedWithRetry(snapshot);
    CHECK(snapshot.error.find("503") != std::string::npos);
    CHECK(fixture.server.Requests("/package") == 1);
  }
  {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.max_attempts = 10;
    config.retry_base_delay_ms = 1000;
    config.check_deadline_ms = 600;
    UpdateController controller(config);
    fixture.server.Script("/release", {Status(503)});
    const auto started = std::chrono::steady_clock::now();
    ExpectFailedWithRetry(CheckAndSettle(controller));
    CHECK(fixture.server.Requests("/release") == 1);
    CHECK(MillisecondsSince(started) < 3000);
  }
  {
    // Cancel during the wait between attempts ends it at once.
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.max_attempts = 3;
    config.retry_base_delay_ms = 1500;
    config.retry_max_delay_ms = 5000;
    UpdateController controller(config);
    fixture.ServeRelease(true);
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    fixture.server.Script("/package", {Status(503)});
    const int workspaces = Workspaces();
    controller.StartDownload();
    CHECK(WaitForRequest(fixture.server, "/package"));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto started = std::chrono::steady_clock::now();
    controller.Cancel();
    const UpdateSnapshot snapshot = Settle(controller, 5000);
    CHECK(MillisecondsSince(started) < 1000);
    CHECK(snapshot.state == UpdateState::kCancelled);
    CHECK(fixture.server.Requests("/package") == 1);
    CHECK(Workspaces() == workspaces);
  }
}

void TestRedirects() {
  std::printf("redirects\n");
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  fixture.server.Script("/package", {Redirect(fixture.server.Url("/asset"))});
  fixture.server.Script("/asset", {Body(fixture.package)});
  CHECK(DownloadAndSettle(controller).state == UpdateState::kReadyToRestart);

  Fixture foreign;
  UpdateController foreign_controller(foreign.Config());
  foreign.ServeRelease(true);
  CHECK(CheckAndSettle(foreign_controller).state == UpdateState::kAvailable);
  foreign.server.Script("/package", {Redirect("http://localhost:1/package")});
  UpdateSnapshot snapshot = DownloadAndSettle(foreign_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("not allowed") != std::string::npos);

  Fixture loop;
  UpdateController loop_controller(loop.Config());
  loop.ServeRelease(true);
  CHECK(CheckAndSettle(loop_controller).state == UpdateState::kAvailable);
  loop.server.Script("/package", {Redirect(loop.server.Url("/package"))});
  snapshot = DownloadAndSettle(loop_controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("redirected too many times") != std::string::npos);
  CHECK(loop.server.Requests("/package") == 6);

  Fixture malformed;
  UpdateController malformed_controller(malformed.Config());
  malformed.ServeRelease(true);
  CHECK(CheckAndSettle(malformed_controller).state == UpdateState::kAvailable);
  malformed.server.Script("/package", {Redirect("::not a url")});
  ExpectFailedWithRetry(DownloadAndSettle(malformed_controller));
}

void TestAddressPolicyInController() {
  std::printf("address policy in the controller\n");
  Fixture fixture;
  UpdateConfig config = fixture.Config();
  config.url_filter = nullptr;
  config.releases_url = "https://example.com/releases/latest";
  config.download_url_prefix = "https://github.com/saulob/iron-man-2-recompiled/releases/download/";
  UpdateController controller(config);
  const UpdateSnapshot snapshot = CheckAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.retry_check);

  UpdateConfig http_config = fixture.Config();
  http_config.url_filter = nullptr;
  UpdateController http_controller(http_config);
  fixture.ServeRelease(true);
  ExpectFailedWithRetry(CheckAndSettle(http_controller));
  CHECK(fixture.server.Requests("/release") == 0);
}

// GitHub's latest-release address answers 404 until the first stable release is published.
void TestNoReleasePublished() {
  std::printf("no release published yet\n");
  for (const bool manual : {false, true}) {
    Fixture fixture;
    fixture.server.Script("/release", {Status(404)});
    LogLines log;
    UpdateConfig config = fixture.Config();
    config.log = log.Sink();
    UpdateController controller(config);
    controller.StartCheck(manual);
    UpdateSnapshot snapshot = Settle(controller);
    CHECK(snapshot.state == UpdateState::kNoUpdate);
    CHECK(snapshot.no_release);
    CHECK(snapshot.error.empty());
    CHECK(!snapshot.retry_available);
    CHECK(fixture.server.Requests("/release") == 1);
    CHECK(log.Contains("No release has been published yet"));
    CHECK(!log.Contains("Update check failed"));
    controller.StartCheck(true);
    snapshot = Settle(controller);
    CHECK(snapshot.state == UpdateState::kNoUpdate);
    CHECK(fixture.server.Requests("/release") == 1);
  }

  for (const int status : {403, 500}) {
    Fixture limited;
    limited.server.Script("/release", {Status(status)});
    LogLines log;
    UpdateConfig config = limited.Config();
    config.log = log.Sink();
    UpdateController quiet(config);
    quiet.StartCheck(false);
    const UpdateSnapshot automatic = Settle(quiet);
    CHECK(automatic.state == UpdateState::kIdle);
    CHECK(!automatic.no_release);
    CHECK(log.Contains("Update check failed"));
    CHECK(log.Contains(std::to_string(status)));
    UpdateController asked(limited.Config());
    const UpdateSnapshot requested = CheckAndSettle(asked);
    ExpectFailedWithRetry(requested);
    CHECK(!requested.no_release);
  }

  Fixture missing;
  missing.ServeRelease(true);
  missing.server.Script("/package", {Status(404)});
  UpdateController package_controller(missing.Config());
  CHECK(CheckAndSettle(package_controller).state == UpdateState::kAvailable);
  const UpdateSnapshot download = DownloadAndSettle(package_controller);
  ExpectFailedWithRetry(download);
  CHECK(download.error.find("404") != std::string::npos);
}

void TestProductionConfig() {
  std::printf("production update address and asset names\n");
  const std::filesystem::path install = NewDir("production");
  const UpdateConfig config = iron_man_2::MakeUpdateConfig(install);
  CHECK(config.releases_url == "https://api.github.com/repos/saulob/iron-man-2-recompiled/releases/latest");
  CHECK(config.download_url_prefix == "https://github.com/saulob/iron-man-2-recompiled/releases/download/");
  CHECK(config.current_version == iron_man_2::PortVersion());
  CHECK(config.user_agent == "IronMan2Recompiled-Updater/" + iron_man_2::PortVersion());
  CHECK(!config.url_filter);
  CHECK(config.max_attempts > 1 && config.check_deadline_ms > 0 && config.download_deadline_ms > 0);
  CHECK(UrlHostAllowed(config.releases_url, config.allowed_hosts));
  const std::optional<SemanticVersion> current = ParseVersion(iron_man_2::PortVersion());
  CHECK(current && current->stable());
  const SemanticVersion next = *ParseVersion("0.0.2");
#ifdef _WIN32
  CHECK(config.package_kind == UpdatePackageKind::kZip);
  CHECK(config.asset_name(next) == "IronMan2Recompiled-v0.0.2-windows-x64.zip");
  CHECK(config.checksum_asset_name(next) == "IronMan2Recompiled-v0.0.2-windows-x64.zip.sha256");
  CHECK(config.restart_executable == install / "iron_man_2.exe");
  std::vector<std::string> required = {"iron_man_2.exe", "trg-updater.exe", "rexruntime-patch.txt"};
  for (const std::string& module : BaselineReleaseModules()) {
    required.push_back(module);
  }
  CHECK(config.required_staged_files == required);
  CHECK((config.retired_files == std::vector<std::string>{"rexruntime.dll", "rexgpu-xenos.dll"}));
  CHECK(static_cast<bool>(config.validate_staging));
  CHECK(!config.install_supported);
#else
  CHECK(config.retired_files.empty() && !config.validate_staging);
  CHECK(config.package_kind == UpdatePackageKind::kAppImage);
  CHECK(config.asset_name(next) == "IronMan2Recompiled-v0.0.2-x86_64.AppImage");
  CHECK(config.checksum_asset_name(next) == "IronMan2Recompiled-v0.0.2-x86_64.AppImage.sha256");
#endif
  const std::string asset = config.download_url_prefix + "v0.0.2/" + config.asset_name(next);
  CHECK(UrlAllowed(asset, config.allowed_hosts, config.download_url_prefix));
  CHECK(!UrlAllowed("https://github.com/saulob/other/releases/download/v0.0.2/" + config.asset_name(next),
                    config.allowed_hosts, config.download_url_prefix));
  CHECK(!UrlAllowed(config.download_url_prefix + "../../../other/x.zip", config.allowed_hosts,
                    config.download_url_prefix));
}

struct Fetched {
  std::string error;
  std::string body;
  trg::HttpReport report;
  long long elapsed_ms = 0;
};

Fetched Fetch(const std::string& url, trg::HttpOptions options) {
  Fetched result;
  options.report = &result.report;
  const auto started = std::chrono::steady_clock::now();
  result.error = trg::HttpGet(url, result.body, nullptr, options);
  result.elapsed_ms = MillisecondsSince(started);
  return result;
}

trg::HttpOptions LoopbackOptions(Server& server) {
  trg::HttpOptions options;
  options.connect_timeout_ms = 2000;
  options.receive_timeout_ms = 400;
  options.total_timeout_ms = 10000;
  options.allow_url = [&server](const std::string& url) { return server.Allows(url); };
  return options;
}

std::string LowerText(std::string text) {
  for (char& c : text) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return text;
}

void TestTransportTimeouts() {
  std::printf("transport timeouts\n");
  Server server;
  trg::HttpOptions options;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 3000;
  options.allow_url = [&](const std::string& url) { return server.Allows(url); };
  std::string out;
  server.Script("/slow", {Stall("0123456789")});
  const auto started = std::chrono::steady_clock::now();
  CHECK(!trg::HttpGet(server.Url("/slow"), out, nullptr, options).empty());
  CHECK(out.empty());
  CHECK(MillisecondsSince(started) < 3000);
  server.Script("/ok", {Body("hello")});
  CHECK(trg::HttpGet(server.Url("/ok"), out, nullptr, options).empty());
  CHECK(out == "hello");
  CHECK(!trg::HttpGet("http://127.0.0.1:1/ok", out, nullptr, options).empty());
  // TLS is never relaxed: a plain HTTP listener addressed as https fails the handshake.
  trg::HttpOptions secure = options;
  secure.allow_url = {};
  const std::string https = "https://127.0.0.1:" + server.Url("/").substr(17);
  CHECK(!trg::HttpGet(https.substr(0, https.size() - 1) + "/ok", out, nullptr, secure).empty());
}

void TestStatusClassification() {
  std::printf("HTTP status classification and Retry-After\n");
  Server server;
  for (const int status : {408, 429, 500, 502, 503, 504, 400, 401, 403, 404, 410}) {
    const std::string path = "/status" + std::to_string(status);
    server.Script(path, {Status(status)});
    const Fetched fetched = Fetch(server.Url(path), LoopbackOptions(server));
    const bool transient = status == 408 || status == 429 || status >= 500;
    CHECK(fetched.error.find(std::to_string(status)) != std::string::npos);
    CHECK(fetched.report.status == status);
    CHECK(fetched.report.transient == transient);
    CHECK(fetched.report.retry_after_ms == -1);
    CHECK(!fetched.report.timed_out && !fetched.report.cancelled && !fetched.report.interrupted);
    CHECK(fetched.body.empty());
    CHECK(server.Requests(path) == 1);
  }
  server.Script("/after-date", {RetryAfter(503, "Wed, 21 Oct 2015 07:28:00 GMT")});
  CHECK(Fetch(server.Url("/after-date"), LoopbackOptions(server)).report.retry_after_ms == -1);
  server.Script("/after", {RetryAfter(429, "7")});
  CHECK(Fetch(server.Url("/after"), LoopbackOptions(server)).report.retry_after_ms == 7000);
  server.Script("/after-huge", {RetryAfter(503, "99999999")});
  CHECK(Fetch(server.Url("/after-huge"), LoopbackOptions(server)).report.retry_after_ms == 24ll * 3600 * 1000);

  // With one attempt a transient answer offers Retry and is never repeated on its own.
  Fixture fixture;
  UpdateController controller(fixture.Config());
  fixture.ServeRelease(true);
  CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
  fixture.server.Script("/package", {Status(429), Body(fixture.package)});
  const UpdateSnapshot snapshot = DownloadAndSettle(controller);
  ExpectFailedWithRetry(snapshot);
  CHECK(snapshot.error.find("429") != std::string::npos);
  CHECK(fixture.server.Requests("/package") == 1);
  CHECK(RetryAndSettle(controller).state == UpdateState::kReadyToRestart);
  CHECK(controller.snapshot().error.empty());
  CHECK(fixture.server.Requests("/package") == 2);
}

void TestContentLength() {
  std::printf("content length and size limits\n");
  Server server;
  const auto get = [&server](const std::string& path, Step step, long long max_bytes = 0) {
    server.Script(path, {std::move(step)});
    trg::HttpOptions options = LoopbackOptions(server);
    options.max_bytes = max_bytes;
    return Fetch(server.Url(path), options);
  };
  const Fetched exact = get("/exact", Body("hello"));
  CHECK(exact.error.empty() && exact.body == "hello" && exact.report.bytes == 5);
  const Fetched empty = get("/empty", Body(""));
  CHECK(empty.error.empty() && empty.body.empty() && empty.report.bytes == 0);
  const Fetched unsized = get("/unsized", NoLength("no length"));
  CHECK(unsized.error.empty() && unsized.body == "no length");
  const Fetched chunked = get("/chunked", Chunked("chunked body"));
  CHECK(chunked.error.empty() && chunked.body == "chunked body");
  const Fetched cut = get("/cut", CutShort("0123456789"));
  CHECK(!cut.error.empty() && cut.body.empty());
  CHECK(cut.report.interrupted && cut.report.transient && !cut.report.timed_out);
  const Fetched chunk_cut = get("/chunk-cut", ChunkedCut("0123456789abcdef"));
  CHECK(!chunk_cut.error.empty() && chunk_cut.body.empty());
  CHECK(get("/limit", Body("12345"), 5).error.empty());
  const Fetched over = get("/over", Body("123456"), 5);
  CHECK(over.error.find("more data") != std::string::npos && over.body.empty() && over.report.bytes == 0);
  const Fetched unsized_over = get("/unsized-over", NoLength(std::string(200000, 'x')), 100000);
  CHECK(unsized_over.error.find("more data") != std::string::npos && unsized_over.body.empty());
  CHECK(unsized_over.report.bytes <= 100000);
  const Fetched chunked_over = get("/chunked-over", Chunked(std::string(200000, 'x')), 100000);
  CHECK(chunked_over.error.find("more data") != std::string::npos && chunked_over.body.empty());
  CHECK(chunked_over.report.bytes <= 100000);
}

void TestStalledResponses() {
  std::printf("stalled and slow responses\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.connect_timeout_ms = 300;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 5000;
  server.Script("/silent", {Silent()});
  const Fetched silent = Fetch(server.Url("/silent"), options);
  CHECK(!silent.error.empty() && silent.report.timed_out && silent.report.transient);
  CHECK(silent.report.status == 0 && silent.body.empty());
  CHECK(silent.elapsed_ms < 3000);

  // Bytes inside the receive timeout cannot outlast the total timeout, which also covers the redirect before them.
  options.receive_timeout_ms = 1000;
  options.total_timeout_ms = 1200;
  server.Script("/to-drip", {Redirect(server.Url("/drip"))});
  server.Script("/drip", {Drip(std::string(100, 'x'))});
  const Fetched drip = Fetch(server.Url("/to-drip"), options);
  CHECK(!drip.error.empty() && drip.report.timed_out && drip.body.empty());
  CHECK(drip.report.redirects == 1);
  CHECK(drip.elapsed_ms >= 1000 && drip.elapsed_ms < 4000);
}

void TestCancellation() {
  std::printf("cancellation and shutdown\n");
  Server server;
  trg::HttpOptions options = LoopbackOptions(server);
  options.receive_timeout_ms = 20000;
  options.total_timeout_ms = 0;
  server.Script("/cancel-silent", {Silent()});
  server.Script("/cancel-stall", {Stall(std::string(1000, 'x'))});
  for (const std::string path : {"/cancel-silent", "/cancel-stall"}) {
    trg::HttpReport report;
    trg::HttpOptions cancellable = options;
    cancellable.report = &report;
    std::string body;
    const std::string url = server.Url(path);
    trg::Task task;
    CHECK(task.Start("cancel", [&](trg::Task& self) { return trg::HttpGet(url, body, &self, cancellable); }));
    CHECK(WaitForRequest(server, path));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto started = std::chrono::steady_clock::now();
    task.Cancel();
    while (task.running() && MillisecondsSince(started) < 5000) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(MillisecondsSince(started) < 2000);
    CHECK(task.Finish() == trg::Task::State::kCancelled);
    CHECK(report.cancelled && !report.timed_out);
    CHECK(body.empty());
  }

  Fixture fixture;
  UpdateConfig config = fixture.Config();
  config.receive_timeout_ms = 20000;
  fixture.ServeRelease(true);
  fixture.server.Script("/package", {Stall(fixture.package), Body(fixture.package)});
  const int workspaces = Workspaces();
  {
    UpdateController controller(config);
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    controller.StartDownload();
    CHECK(WaitForRequest(fixture.server, "/package"));
    controller.Poll();
    CHECK(controller.Busy() && controller.snapshot().state == UpdateState::kDownloading);
    CHECK(controller.snapshot().cancel_available);
    CHECK(Workspaces() == workspaces + 1);
    controller.StartDownload();
    controller.Retry();
    CHECK(!controller.BeginInstall());
    CHECK(fixture.server.Requests("/package") == 1);
    const auto started = std::chrono::steady_clock::now();
    controller.Cancel();
    controller.Cancel();
    const UpdateSnapshot cancelled = Settle(controller, 5000);
    CHECK(MillisecondsSince(started) < 2000);
    CHECK(cancelled.state == UpdateState::kCancelled);
    CHECK(cancelled.retry_available && cancelled.error.empty() && !cancelled.cancel_available);
    CHECK(Workspaces() == workspaces);
    const UpdateSnapshot retried = RetryAndSettle(controller);
    CHECK(retried.state == UpdateState::kReadyToRestart && retried.error.empty());
#ifndef _WIN32
    std::error_code ec;
    const std::string prefix = std::string(kWorkspacePrefix) + std::to_string(CurrentProcessId()) + "-";
    for (std::filesystem::directory_iterator it(std::filesystem::temp_directory_path(), ec), end; !ec && it != end;
         it.increment(ec)) {
      if (Utf8Path(it->path().filename()).rfind(prefix, 0) == 0) {
        const std::filesystem::perms others = std::filesystem::perms::group_all | std::filesystem::perms::others_all;
        CHECK((std::filesystem::symlink_status(it->path()).permissions() & others) == std::filesystem::perms::none);
      }
    }
#endif
  }
  CHECK(Workspaces() == workspaces);

  // Closing the launcher mid-download: the destructor stops the transfer and removes the workspace.
  Fixture closing;
  UpdateConfig closing_config = closing.Config();
  closing_config.receive_timeout_ms = 20000;
  closing.ServeRelease(true);
  closing.server.Script("/package", {Stall(closing.package)});
  auto started = std::chrono::steady_clock::now();
  {
    UpdateController controller(closing_config);
    CHECK(CheckAndSettle(controller).state == UpdateState::kAvailable);
    controller.StartDownload();
    CHECK(WaitForRequest(closing.server, "/package"));
    started = std::chrono::steady_clock::now();
  }
  CHECK(MillisecondsSince(started) < 2000);
  CHECK(Workspaces() == workspaces);
}

void TestDownloadFileDestination() {
  std::printf("download file, .part and the previous file\n");
  Server server;
  const std::filesystem::path temp = NewDir("download");
  trg::HttpOptions options = LoopbackOptions(server);
  const std::filesystem::path target = temp / "asset.bin";
  const std::filesystem::path part = temp / "asset.bin.part";
  const auto download = [&](const std::string& path, Step step, const std::filesystem::path& destination) {
    server.Script(path, {std::move(step)});
    trg::Task task;
    return trg::DownloadFile(task, server.Url(path), Utf8Path(destination), options);
  };
  WriteText(target, "previous");
  CHECK(!download("/cut", CutShort("replacement"), target).empty());
  CHECK(ReadText(target) == "previous" && !std::filesystem::exists(part));
  CHECK(download("/missing", Status(404), target).find("404") != std::string::npos);
  CHECK(ReadText(target) == "previous" && !std::filesystem::exists(part));
  options.max_bytes = 4;
  CHECK(!download("/large", Body("replacement"), target).empty());
  CHECK(ReadText(target) == "previous" && !std::filesystem::exists(part));
  options.max_bytes = 0;
  WriteText(part, "stale part from an earlier run");
  CHECK(download("/ok", Body("replacement"), target).empty());
  CHECK(ReadText(target) == "replacement" && !std::filesystem::exists(part));
  CHECK(!download("/ok", Body("replacement"), temp / "missing" / "asset.bin").empty());
  CHECK(!std::filesystem::exists(temp / "missing"));
  const std::filesystem::path blocked = temp / "blocked";
  std::filesystem::create_directories(blocked / "keep");
  CHECK(!download("/ok", Body("replacement"), blocked).empty());
  CHECK(std::filesystem::is_directory(blocked / "keep"));
  CHECK(!std::filesystem::exists(temp / "blocked.part"));

  options.receive_timeout_ms = 20000;
  server.Script("/stall", {Stall(std::string(1000, 'y'))});
  trg::Task task;
  std::thread canceller([&] {
    WaitForRequest(server, "/stall");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    task.Cancel();
  });
  const std::string cancelled = trg::DownloadFile(task, server.Url("/stall"), Utf8Path(target), options);
  canceller.join();
  CHECK(cancelled == "Cancelled.");
  CHECK(ReadText(target) == "replacement" && !std::filesystem::exists(part));
}

void TestRedirectTargets() {
  std::printf("redirect targets and request headers\n");
  Server first;
  Server second;
  trg::HttpOptions options = LoopbackOptions(first);
  options.allow_url = [&](const std::string& url) { return first.Allows(url) || second.Allows(url); };
  options.headers = {{"Authorization", "Bearer test-secret"}, {"X-Custom-Token", "token-value"}};
  std::vector<std::string> log;
  options.log = [&log](const std::string& line) { log.push_back(line); };

  first.Script("/dir/relative", {Redirect("target")});
  first.Script("/dir/target", {Body("target")});
  const Fetched relative = Fetch(first.Url("/dir/relative"), options);
  CHECK(relative.error.empty() && relative.body == "target" && relative.report.redirects == 1);
  first.Script("/rooted", {Redirect("/dir/target")});
  CHECK(Fetch(first.Url("/rooted"), options).body == "target");

  first.Script("/same", {Redirect(first.Url("/same-target"))});
  first.Script("/same-target", {Body("same")});
  CHECK(Fetch(first.Url("/same"), options).body == "same");
  CHECK(first.LastRequest("/same-target").find("Bearer test-secret") != std::string::npos);

  // Another origin (here another port) gets none of the caller's headers.
  first.Script("/cross", {Redirect(second.Url("/cross-target?token=query-secret"))});
  second.Script("/cross-target?token=query-secret", {Body("cross")});
  const Fetched cross = Fetch(first.Url("/cross"), options);
  CHECK(cross.error.empty() && cross.body == "cross");
  const std::string forwarded = LowerText(second.LastRequest("/cross-target?token=query-secret"));
  CHECK(!forwarded.empty());
  CHECK(forwarded.find("authorization") == std::string::npos);
  CHECK(forwarded.find("test-secret") == std::string::npos);
  CHECK(forwarded.find("x-custom-token") == std::string::npos);
  CHECK(forwarded.find("cookie") == std::string::npos);
  // The log names hosts, never tokens, headers or query strings.
  CHECK(std::none_of(log.begin(), log.end(), [](const std::string& line) {
    return line.find("secret") != std::string::npos || line.find("token") != std::string::npos;
  }));

  trg::HttpOptions first_only = options;
  first_only.allow_url = [&](const std::string& url) { return first.Allows(url); };
  first.Script("/escape", {Redirect(second.Url("/never"))});
  CHECK(Fetch(first.Url("/escape"), first_only).error.find("not allowed") != std::string::npos);
  CHECK(second.Requests("/never") == 0);

  // https may not be redirected to http.
  first.Script("/big-redirect", {RedirectWithBody(first.Url("/dir/target"), std::string(200000, 'r'))});
  const Fetched big = Fetch(first.Url("/big-redirect"), options);
  CHECK(big.error.empty() ? big.body == "target" : big.body.empty());

  options.max_redirects = 2;
  first.Script("/two", {Redirect("/one")});
  first.Script("/one", {Redirect("/dir/target")});
  CHECK(Fetch(first.Url("/two"), options).body == "target");
  first.Script("/three", {Redirect("/two")});
  const Fetched three = Fetch(first.Url("/three"), options);
  CHECK(three.error.find("redirected too many times") != std::string::npos && three.report.redirects == 2);
}

void SetTemporaryRoot(const std::filesystem::path& root) {
  for (const char* name : {"TMP", "TEMP", "TMPDIR"}) {
    isolation::SetEnvironment(name, isolation::Utf8(root).c_str());
  }
}

// A workspace left by an install that the journal says was cut short is reported, never removed.
void TestRecoveryDetection() {
  std::printf("interrupted installs found at start\n");
  const std::filesystem::path temp = NewDir("recovery-temp");
  SetTemporaryRoot(temp);
  const std::filesystem::path install = NewDir("recovery-install");
  const auto make = [&](const std::string& name, const std::filesystem::path& install_dir,
                        const std::vector<std::string>& journal) {
    const std::filesystem::path workspace = temp / (std::string(kWorkspacePrefix) + name);
    std::filesystem::create_directories(workspace / "staging");
    UpdateJob job;
    job.parent_pid = 1;
    job.install_dir = install_dir;
    job.staging_dir = workspace / "staging";
    job.backup_dir = workspace / "backup";
    job.manifest_file = workspace / "manifest.txt";
    job.restart_executable = install_dir / "iron_man_2.exe";
    job.log_file = workspace / "trg-updater.log";
    std::string error;
    CHECK(WriteUpdateJob(workspace / "job.txt", job, error));
    for (const std::string& line : journal) {
      CHECK(AppendJournal(workspace, line));
    }
    std::error_code ec;
    std::filesystem::last_write_time(workspace, std::filesystem::file_time_type::clock::now() - std::chrono::hours(48),
                                     ec);
    return workspace;
  };
  const std::filesystem::path other_install = NewDir("recovery-other");
  const std::filesystem::path open = make("open", install, {"begin", "replace\t1\tiron_man_2.exe"});
  const std::filesystem::path elsewhere = make("elsewhere", other_install, {"begin"});
  const std::filesystem::path done = make("done", install, {"begin", "committed"});
  const auto settle_recovery = [](UpdateController& controller) {
    for (int i = 0; i < 400 && controller.snapshot().state == UpdateState::kIdle; ++i) {
      controller.Poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return controller.snapshot();
  };
  {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.install_dir = install;
    UpdateController controller(config);
    const UpdateSnapshot snapshot = settle_recovery(controller);
    CHECK(snapshot.state == UpdateState::kRecoveryAvailable);
    CHECK(snapshot.error.find("interrupted") != std::string::npos);
    controller.StartCheck(true);
    CHECK(!controller.Busy() && controller.snapshot().state == UpdateState::kRecoveryAvailable);
    CHECK(fixture.server.Requests("/release") == 0);
    // No helper next to this install: recovery reports it instead of starting anything.
    CHECK(!controller.BeginRecovery());
    CHECK(controller.snapshot().state == UpdateState::kRecoveryFailed);
  }
  CHECK(std::filesystem::exists(open / "job.txt"));
  CHECK(std::filesystem::exists(elsewhere / "job.txt"));
  CHECK(!std::filesystem::exists(done));

  std::error_code ec;
  std::filesystem::remove_all(open, ec);
  make("failed", install, {"begin", "recovery"});
  {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.install_dir = install;
    UpdateController controller(config);
    const UpdateSnapshot snapshot = settle_recovery(controller);
    CHECK(snapshot.state == UpdateState::kRecoveryFailed);
    CHECK(!controller.BeginRecovery());
  }
  {
    Fixture fixture;
    UpdateConfig config = fixture.Config();
    config.install_dir = NewDir("recovery-clean");
    UpdateController controller(config);
    for (int i = 0; i < 100; ++i) {
      controller.Poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(controller.snapshot().state == UpdateState::kIdle);
  }
  SetTemporaryRoot(g_temp);
}

// The stale workspace scan runs off the caller's thread, never outlives the controller and survives exceptions.
void TestWorkspaceCleanupOffThread() {
  std::printf("stale workspace cleanup off the UI thread\n");
  {
    std::atomic<bool> ran{false};
    UpdateConfig config;
    config.current_version = "0.0.1";
    config.workspace_cleanup = [&ran] {
      std::this_thread::sleep_for(std::chrono::milliseconds(1500));
      ran = true;
    };
    const auto started = std::chrono::steady_clock::now();
    {
      UpdateController controller(config);
      CHECK(MillisecondsSince(started) < 500);
      CHECK(!ran);
    }
    CHECK(ran);
  }

  const std::filesystem::path root = NewDir("cleanup-temp");
  const std::string prefix(kWorkspacePrefix);
  std::error_code ec;
  std::filesystem::create_directories(root / (prefix + "stale") / "inner", ec);
  std::filesystem::create_directories(root / (prefix + "fresh"), ec);
  std::filesystem::create_directories(root / "other-stale", ec);
  const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(48);
  std::filesystem::last_write_time(root / (prefix + "stale"), old, ec);
  std::filesystem::last_write_time(root / "other-stale", old, ec);
  SetTemporaryRoot(root);
  {
    UpdateConfig config;
    config.current_version = "0.0.1";
    UpdateController controller(config);
    for (int i = 0; i < 100 && std::filesystem::exists(root / (prefix + "stale")); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  CHECK(!std::filesystem::exists(root / (prefix + "stale")));
  CHECK(std::filesystem::exists(root / (prefix + "fresh")) && std::filesystem::exists(root / "other-stale"));

  for (int i = 0; i < 3000; ++i) {
    const std::filesystem::path stale = root / (prefix + "many-" + std::to_string(i));
    std::filesystem::create_directories(stale, ec);
    std::filesystem::last_write_time(stale, old, ec);
  }
  const auto stale_left = [&] {
    size_t count = 0;
    std::error_code walk;
    for (std::filesystem::directory_iterator it(root, walk), end; !walk && it != end; it.increment(walk)) {
      count += Utf8Path(it->path().filename()).rfind(prefix + "many-", 0) == 0;
    }
    return count;
  };
  {
    UpdateConfig config;
    config.current_version = "0.0.1";
    UpdateController controller(config);
  }
  const size_t after_destroy = stale_left();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  CHECK(stale_left() == after_destroy);
  SetTemporaryRoot(g_temp);

  {
    std::atomic<bool> ran{false};
    UpdateConfig config;
    config.current_version = "0.0.1";
    config.workspace_cleanup = [&ran] {
      ran = true;
      throw std::runtime_error("unreadable temporary entry");
    };
    {
      UpdateController controller(config);
      CHECK(controller.snapshot().current_version == "0.0.1");
    }
    CHECK(ran);
  }
}

#ifndef _WIN32
// The AppImage updater replaces the AppImage the player started ($APPIMAGE) and starts that same file again.
void TestAppImageReplacementAndRelaunch() {
  std::printf("AppImage replacement and relaunch\n");
  const std::filesystem::path base = NewDir("appimage");
  const std::filesystem::path games = base / "Games";
  const std::filesystem::path downloads = base / "download";
  std::filesystem::create_directories(games);
  std::filesystem::create_directories(downloads);
  const std::filesystem::path installed = games / "IronMan2Recompiled-v0.0.1-x86_64.AppImage";
  const std::filesystem::path marker = games / "started.txt";
  std::error_code ec;
  std::filesystem::copy_file("/bin/sh", installed, ec);
  chmod(installed.c_str(), 0755);

  const std::string saved = isolation::GetEnvironment("APPIMAGE");
  const std::string saved_dir = isolation::GetEnvironment("APPDIR");
  setenv("APPIMAGE", installed.c_str(), 1);
  setenv("APPDIR", CurrentExecutablePath().parent_path().c_str(), 1);
  std::filesystem::path found;
  CHECK(HasOriginalAppImage(found));

  const std::filesystem::path update = downloads / "IronMan2Recompiled-v0.0.2-x86_64.AppImage";
  std::filesystem::copy_file("/bin/sh", update, ec);
  std::string error;
  const std::string hash = Sha256FileHex(update, error);
  const std::vector<std::string> arguments = {"-c", "printf '%s\\n' \"$0\" > \"$(dirname \"$0\")/started.txt\""};
  CHECK(!ApplyAppImageUpdate(update, found, arguments, Sha256Hex("other"), error));
  CHECK(ApplyAppImageUpdate(update, found, arguments, hash, error));
  for (int i = 0; i < 400 && ReadText(marker).find('\n') == std::string::npos; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(ReadText(marker) == Utf8Path(found) + "\n");
  int leftovers = 0;
  for (const auto& entry : std::filesystem::directory_iterator(games)) {
    leftovers += Utf8Path(entry.path().filename()).find(".trg-update-") != std::string::npos;
  }
  CHECK(leftovers == 0);

  const std::filesystem::path script = downloads / "script.AppImage";
  WriteText(script, "#!/bin/sh\necho not elf\n");
  const std::string before = ReadText(installed);
  CHECK(!ApplyAppImageUpdate(script, found, {}, Sha256FileHex(script, error), error));
  CHECK(error.find("x86-64") != std::string::npos);
  CHECK(ReadText(installed) == before);

  isolation::SetEnvironment("APPIMAGE", saved.empty() ? nullptr : saved.c_str());
  isolation::SetEnvironment("APPDIR", saved_dir.empty() ? nullptr : saved_dir.c_str());
}

// A .curlrc could turn off certificate checks, follow redirects or send the body elsewhere.
void TestCurlIgnoresUserConfig() {
  std::printf("curl ignores the user's .curlrc\n");
  Server server;
  const std::filesystem::path temp = NewDir("curlrc");
  const std::filesystem::path captured = temp / "captured";
  WriteText(temp / ".curlrc", "output = \"" + Utf8Path(captured) + "\"\nheader = \"X-From-Curlrc: 1\"\n");
  const std::string saved = isolation::GetEnvironment("CURL_HOME");
  setenv("CURL_HOME", temp.c_str(), 1);
  server.Script("/ok", {Body("hello")});
  const Fetched fetched = Fetch(server.Url("/ok"), LoopbackOptions(server));
  isolation::SetEnvironment("CURL_HOME", saved.empty() ? nullptr : saved.c_str());
  CHECK(fetched.error.empty() && fetched.body == "hello");
  CHECK(!std::filesystem::exists(captured));
  CHECK(server.LastRequest("/ok").find("X-From-Curlrc") == std::string::npos);
}

// A stand-in curl first on PATH: it runs through the real spawn, pipes and result-line parsing of the transport.
class FakeCurl {
 public:
  FakeCurl() : dir_(NewDir("fake-curl")) {
    WriteText(dir_ / "curl",
              "#!/bin/sh\n"
              "dir=$(dirname \"$0\")\n"
              "echo $$ > \"$dir/pid.tmp\" && mv \"$dir/pid.tmp\" \"$dir/pid\"\n"
              "case \" $* \" in *\" -f \"*) printf 'DCPHTTP 503 \\nIM2RETRY \\n' >&2; exit 22 ;; esac\n"
              "case $(cat \"$dir/mode\") in\n"
              "  ok) cat \"$dir/body\"; printf 'DCPHTTP 200 \\nIM2RETRY \\n' >&2 ;;\n"
              "  busy) printf 'DCPHTTP 503 \\nIM2RETRY 9\\n' >&2 ;;\n"
              "  oldcurl) printf 'DCPHTTP 503 \\nIM2RETRY %%header{retry-after}\\n' >&2 ;;\n"
              "  olddump) printf 'HTTP/1.1 503 Busy\\r\\nRetry-After: 12\\r\\n\\r\\n' >&2;"
              " printf 'DCPHTTP 503 \\nIM2RETRY %%header{retry-after}\\n' >&2 ;;\n"
              "  olddump2) printf 'HTTP/2 429\\r\\nretry-after:  5\\r\\n\\r\\n' >&2;"
              " printf 'DCPHTTP 429 \\nIM2RETRY %%header{retry-after}\\n' >&2 ;;\n"
              "  olddate) printf 'HTTP/1.1 503 Busy\\r\\nRetry-After: Wed, 21 Oct 2015 07:28:00 GMT\\r\\n\\r\\n' >&2;"
              " printf 'DCPHTTP 503 \\nIM2RETRY %%header{retry-after}\\n' >&2 ;;\n"
              "  errbody) cat \"$dir/body\"; printf 'DCPHTTP 404 \\nIM2RETRY \\n' >&2 ;;\n"
              "  bigerr) printf 'HTTP/1.1 503 Busy\\r\\nRetry-After: 7\\r\\n\\r\\n' >&2; cat \"$dir/body\";"
              " printf 'DCPHTTP 503 \\nIM2RETRY 7\\n' >&2 ;;\n"
              "  bigok) printf 'HTTP/1.1 200 OK\\r\\n\\r\\n' >&2; cat \"$dir/body\"; printf 'DCPHTTP 200 \\nIM2RETRY \\n' >&2 ;;\n"
              "  errcut) printf 'DCPHTTP 503 \\nIM2RETRY \\n' >&2; exit 18 ;;\n"
              "  status0) cat \"$dir/body\"; printf 'DCPHTTP 000 \\n' >&2 ;;\n"
              "  unmarked) cat \"$dir/body\" ;;\n"
              "  hang) exec sleep 5 ;;\n"
              "esac\n");
    chmod((dir_ / "curl").c_str(), 0755);
    saved_path_ = isolation::GetEnvironment("PATH");
    setenv("PATH", (Utf8Path(dir_) + ":" + saved_path_).c_str(), 1);
  }
  ~FakeCurl() { setenv("PATH", saved_path_.c_str(), 1); }

  void Mode(const std::string& mode) {
    std::error_code ec;
    std::filesystem::remove(PidFile(), ec);
    WriteText(dir_ / "mode", mode);
  }
  void Body(const std::string& body) { WriteText(dir_ / "body", body); }
  std::filesystem::path PidFile() const { return dir_ / "pid"; }
  pid_t Pid() const { return static_cast<pid_t>(std::atol(ReadText(PidFile()).c_str())); }

 private:
  std::filesystem::path dir_;
  std::string saved_path_;
};

bool Reaped(pid_t pid) { return pid > 0 && kill(pid, 0) == -1 && errno == ESRCH; }

constexpr const char* kFakeUrl = "http://127.0.0.1:9/file";

void TestCurlTransport() {
  std::printf("curl transport: status, Retry-After, poll failures and teardown\n");
  FakeCurl curl;
  curl.Body("not a response");
  trg::HttpOptions options;
  options.total_timeout_ms = 5000;
  for (const char* mode : {"status0", "unmarked"}) {
    curl.Mode(mode);
    const Fetched fetched = Fetch(kFakeUrl, options);
    CHECK(!fetched.error.empty() && fetched.body.empty());
    CHECK(fetched.report.status == 0);
    CHECK(Reaped(curl.Pid()));
  }
  curl.Mode("ok");
  const Fetched answered = Fetch(kFakeUrl, options);
  CHECK(answered.error.empty() && answered.body == "not a response" && answered.report.status == 200);
  CHECK(answered.report.retry_after_ms == -1);
  curl.Mode("busy");
  const Fetched busy = Fetch(kFakeUrl, options);
  CHECK(busy.report.status == 503 && busy.report.transient && busy.report.retry_after_ms == 9000);
  curl.Mode("oldcurl");
  CHECK(Fetch(kFakeUrl, options).report.retry_after_ms == -1);
  curl.Mode("olddump");
  CHECK(Fetch(kFakeUrl, options).report.retry_after_ms == 12000);
  curl.Mode("olddump2");
  CHECK(Fetch(kFakeUrl, options).report.retry_after_ms == 5000);
  curl.Mode("olddate");
  CHECK(Fetch(kFakeUrl, options).report.retry_after_ms == -1);
  curl.Body("not found page");
  curl.Mode("errbody");
  const Fetched missing = Fetch(kFakeUrl, options);
  CHECK(missing.report.status == 404 && !missing.report.transient && missing.body.empty());
  CHECK(missing.error.find("404") != std::string::npos);
  const std::string large(size_t(200) << 10, 'x');
  curl.Body(large);
  curl.Mode("bigerr");
  trg::HttpOptions capped = options;
  capped.max_bytes = 100 << 10;
  const Fetched busy_page = Fetch(kFakeUrl, capped);
  CHECK(busy_page.report.status == 503 && busy_page.report.transient && busy_page.report.retry_after_ms == 7000);
  CHECK(busy_page.body.empty() && busy_page.report.bytes == 0);
  CHECK(busy_page.error.find("503") != std::string::npos);
  curl.Mode("bigok");
  const Fetched large_file = Fetch(kFakeUrl, options);
  CHECK(large_file.error.empty() && large_file.body == large && large_file.report.status == 200);
  curl.Mode("errcut");
  const Fetched cut = Fetch(kFakeUrl, options);
  CHECK(cut.report.status == 503 && cut.report.transient && !cut.report.interrupted);
  CHECK(cut.error.find("503") != std::string::npos);

  curl.Body("hello");
  options.receive_timeout_ms = 20000;
  curl.Mode("hang");
  g_poll_fail_after = curl.PidFile();
  g_poll_fault = PollFault::kFail;
  const Fetched failed = Fetch(kFakeUrl, options);
  g_poll_fault = PollFault::kNone;
  CHECK(!failed.error.empty() && failed.body.empty());
  CHECK(failed.report.system_error == ENOMEM && failed.report.transient && !failed.report.timed_out);
  CHECK(failed.elapsed_ms < 2000);
  CHECK(Reaped(curl.Pid()));

  curl.Mode("ok");
  g_poll_interrupts = 3;
  g_poll_fault = PollFault::kInterrupt;
  const Fetched interrupted = Fetch(kFakeUrl, options);
  g_poll_fault = PollFault::kNone;
  CHECK(g_poll_interrupts.load() < 0);
  CHECK(interrupted.error.empty() && interrupted.body == "hello");
  CHECK(Reaped(curl.Pid()));

  curl.Mode("hang");
  options.connect_timeout_ms = 300;
  options.receive_timeout_ms = 300;
  options.total_timeout_ms = 1000;
  const Fetched stalled = Fetch(kFakeUrl, options);
  CHECK(stalled.report.timed_out && stalled.elapsed_ms < 2000);
  CHECK(Reaped(curl.Pid()));
}
#endif

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  for (const char* name : {"IM2_UPDATE_TEST", "IM2_UPDATE_TEST_CURRENT_VERSION", "IM2_UPDATE_TEST_RELEASE_JSON",
                           "IM2_UPDATE_TEST_ASSET_SHA256"}) {
    isolation::SetEnvironment(name, nullptr);
  }
  g_root = g_sandbox.NewDir("im2_updater_network");
  g_temp = g_root / "temp";
  std::filesystem::create_directories(g_temp);
  SetTemporaryRoot(g_temp);
  std::error_code ec;
  const std::filesystem::path seen = std::filesystem::temp_directory_path(ec);
  if (ec || !isolation::IsSameOrChildPath(std::filesystem::weakly_canonical(seen, ec), g_root)) {
    std::printf("BLOCKED: the temporary folder could not be redirected into the sandbox\n");
    return isolation::kBlockedExitCode;
  }

  TestReleaseCheckFailures();
  TestChecksumFailures();
  TestPackageFailures();
  TestPackageContent();
  TestModularPackage();
  TestAutomaticRetries();
  TestRedirects();
  TestAddressPolicyInController();
  TestNoReleasePublished();
  TestProductionConfig();
  TestTransportTimeouts();
  TestStatusClassification();
  TestContentLength();
  TestStalledResponses();
  TestCancellation();
  TestDownloadFileDestination();
  TestRedirectTargets();
  TestRecoveryDetection();
  TestWorkspaceCleanupOffThread();
#ifndef _WIN32
  TestAppImageReplacementAndRelaunch();
  TestCurlIgnoresUserConfig();
  TestCurlTransport();
#endif

  if (!g_sandbox.CleanupAll()) {
    std::printf("FAIL: the sandbox could not be removed\n");
    ++g_failures;
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
