// Title shutdown ordering on the v0.13.1 kernel, headless. A guest thread that waits for GPU progress stands in for
// ThreadRender: the title's graphics interrupt handler is the only thing that releases it, as the guest Direct3D
// library's WAIT_REG_MEM waits on the interrupt mask and the swap stall flag are released only by that handler. The
// runtime is a real tool-mode TitleRuntime over an isolated folder. Every wait has a bound; a missed bound fails the
// test and ends the process.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gpu/xenos/packet_cancellation.h>
#include <rex/guest.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/thread_state.h>
#include <rex/kernel/title_runtime.h>

#include "test_isolation.h"
#include "title_runtime_harness.h"

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using title_harness::Caller;
using title_harness::TitleHarness;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                              \
  do {                                                                                \
    ++g_checks;                                                                       \
    if (!(condition)) {                                                               \
      ++g_failures;                                                                   \
      std::printf("  FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);               \
    }                                                                                 \
  } while (0)

[[noreturn]] void Fatal(const char* what) {
  std::printf("  FATAL a bounded wait expired: %s\n", what);
  std::fflush(stdout);
  std::_Exit(1);
}

template <typename Predicate>
void WaitUntil(const char* what, Predicate&& predicate, std::chrono::seconds bound = 20s) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  while (!predicate()) {
    if (std::chrono::steady_clock::now() > deadline) {
      Fatal(what);
    }
    std::this_thread::yield();
  }
}

// The fixture shared by the interrupt handler thunk and the threads of one scenario.
struct Scenario {
  std::atomic<uint32_t>* stall_flag = nullptr;
  rex::kernel::TitleRuntime* runtime = nullptr;
  std::atomic<uint32_t> isr_calls{0};
  std::atomic<uint32_t> isr_calls_while_terminating{0};
  std::atomic<bool> guest_started{false};
  std::atomic<bool> guest_finished{false};
  std::atomic<bool> guest_saw_release_from_isr{false};
  std::atomic<bool> raise_interrupts{false};
  std::atomic<bool> finished{false};
};

Scenario* g_scenario = nullptr;

// Stands in for the title's interrupt service routine: it clears the stall flag a GPU wait polls.
void InterruptHandlerThunk(PPCContext& ctx, uint8_t*) {
  Scenario& s = *g_scenario;
  s.isr_calls.fetch_add(1, std::memory_order_relaxed);
  if (rex::kernel::IsTerminatingTitle(*s.runtime)) {
    s.isr_calls_while_terminating.fetch_add(1, std::memory_order_relaxed);
  }
  s.stall_flag->store(0, std::memory_order_release);
  ctx.r3.u64 = 0;
}

struct Fixture {
  explicit Fixture(const char* tag) : dir(tag) {}

  bool Start() {
    if (!dir.ok()) {
      return false;
    }
    scenario = std::make_unique<Scenario>();
    g_scenario = scenario.get();
    if (!harness.Start(dir.path())) {
      return false;
    }
    scenario->runtime = &harness.Runtime();
    auto& dispatcher = rex::kernel::GetFunctionDispatcher(harness.Runtime());
    const uint32_t handler = dispatcher.AllocateThunk(&InterruptHandlerThunk, 0);
    if (!handler) {
      return false;
    }
    dispatcher.SetGraphicsInterrupt(handler, 0);
    return true;
  }

  // The guest thread waits on guest memory the interrupt handler clears. The creating thread returns once the guest
  // thread runs, so it never touches the runtime while a later shutdown destroys it.
  void StartGuestWaiter() {
    waiter = std::thread([this] {
      rex::kernel::TitleRuntime& runtime = harness.Runtime();
      rex::kernel::ThreadState host_state(0, 0, 0, &rex::kernel::GetAddressSpace(runtime), &runtime);
      rex::kernel::ThreadState* previous = rex::kernel::ThreadState::Get();
      rex::kernel::ThreadState::Bind(&host_state);
      Caller creator(*host_state.GetContext(), rex::kernel::GetAddressSpace(runtime).GetVirtualMembase(), runtime);
      const uint32_t handle = creator.Spawn([this](Caller& caller) {
        const uint32_t flag = caller.Alloc(16);
        scenario->stall_flag = reinterpret_cast<std::atomic<uint32_t>*>(caller.Host(flag));
        scenario->stall_flag->store(1, std::memory_order_release);
        scenario->guest_started.store(true, std::memory_order_release);
        while (scenario->stall_flag->load(std::memory_order_acquire) != 0) {
          std::this_thread::yield();
        }
        scenario->guest_saw_release_from_isr.store(scenario->isr_calls.load() > 0);
        scenario->guest_finished.store(true, std::memory_order_release);
      });
      if (!handle) {
        Fatal("the guest waiter was not created");
      }
      WaitUntil("the guest waiter did not start", [this] { return scenario->guest_started.load(); });
      rex::kernel::ThreadState::Bind(previous);
    });
    WaitUntil("the guest waiter did not start", [this] { return scenario->guest_started.load(); });
  }

  // The vblank worker of a graphics driver: raises the interrupt once told to.
  rex::ScopeGuard StartInterruptSource(rex::IGuestInterrupts& interrupts) {
    auto started = interrupts.StartHostThread("GPU VSync fixture", [this, &interrupts](std::stop_token stop) {
      while (!stop.stop_requested() && !scenario->finished.load(std::memory_order_acquire) &&
             !scenario->guest_finished.load(std::memory_order_acquire)) {
        if (scenario->raise_interrupts.load(std::memory_order_acquire)) {
          (void)interrupts.RaiseGraphicsInterrupt(0, 2);
        }
        std::this_thread::yield();
      }
    });
    if (!started) {
      Fatal("the interrupt source did not start");
    }
    return std::move(*started);
  }

  void Finish() {
    scenario->finished.store(true, std::memory_order_release);
    if (waiter.joinable()) {
      waiter.join();
    }
  }

  iron_man_2::test_isolation::IsolatedTempDir dir;
  TitleHarness harness;
  std::unique_ptr<Scenario> scenario;
  std::thread waiter;
};

std::thread StartTerminator(Fixture& fixture, std::atomic<bool>& returned) {
  return std::thread([&fixture, &returned] {
    fixture.harness.Runtime().GetTitleExit().TerminateTitle();
    returned.store(true, std::memory_order_release);
  });
}

void TestInterruptsReleaseGuestWaitDuringTerminate() {
  std::printf("[shutdown] a guest thread blocked on GPU progress stops once the interrupt handler runs (0227)\n");
  Fixture fixture("im2_shutdown_release");
  CHECK(fixture.Start());
  rex::kernel::TitleRuntime& runtime = fixture.harness.Runtime();
  CHECK(rex::kernel::AreGraphicsInterruptsOpen(runtime));

  fixture.StartGuestWaiter();
  std::unique_ptr<rex::IGuestInterrupts> interrupts = rex::kernel::CreateGuestInterrupts(runtime);
  rex::ScopeGuard source = fixture.StartInterruptSource(*interrupts);

  std::atomic<bool> returned{false};
  std::thread terminator = StartTerminator(fixture, returned);
  WaitUntil("the title never started terminating",
            [&] { return rex::kernel::IsTerminatingTitle(runtime); });
  CHECK(fixture.scenario->isr_calls_while_terminating.load() == 0);
  fixture.scenario->raise_interrupts.store(true, std::memory_order_release);

  WaitUntil("TerminateTitle did not return", [&] { return returned.load(); });
  terminator.join();

  CHECK(fixture.scenario->guest_finished.load());
  CHECK(fixture.scenario->guest_saw_release_from_isr.load());
  CHECK(fixture.scenario->isr_calls_while_terminating.load() >= 1);
  CHECK(rex::kernel::GetGraphicsInterruptsDuringStop(runtime) >= 1);
  CHECK(rex::kernel::AreGraphicsInterruptsOpen(runtime));
  fixture.Finish();
  source = rex::ScopeGuard();
  interrupts.reset();
  fixture.harness.Stop();
}

// With the interrupts dropped from the start of termination, which is what the kernel did before the gate existed,
// the handler never runs and the guest thread stays blocked until the test releases it by hand.
void TestClosedGateLeavesGuestWaitBlocked() {
  std::printf("[shutdown] with the gate closed the handler does not run and the wait stays pending (control)\n");
  Fixture fixture("im2_shutdown_control");
  CHECK(fixture.Start());
  rex::kernel::TitleRuntime& runtime = fixture.harness.Runtime();

  fixture.StartGuestWaiter();
  std::unique_ptr<rex::IGuestInterrupts> interrupts = rex::kernel::CreateGuestInterrupts(runtime);
  rex::ScopeGuard source = fixture.StartInterruptSource(*interrupts);

  std::atomic<bool> returned{false};
  std::thread terminator = StartTerminator(fixture, returned);
  WaitUntil("the title never started terminating",
            [&] { return rex::kernel::IsTerminatingTitle(runtime); });
  rex::kernel::CloseGraphicsInterrupts(runtime);
  fixture.scenario->raise_interrupts.store(true, std::memory_order_release);
  WaitUntil("no interrupt reached the closed gate",
            [&] { return rex::kernel::GetGraphicsInterruptsDropped(runtime) >= 8; });

  CHECK(fixture.scenario->isr_calls.load() == 0);
  CHECK(!fixture.scenario->guest_finished.load());
  CHECK(!returned.load());

  fixture.scenario->stall_flag->store(0, std::memory_order_release);
  WaitUntil("TerminateTitle did not return after the manual release", [&] { return returned.load(); });
  terminator.join();
  CHECK(fixture.scenario->guest_finished.load());
  CHECK(!fixture.scenario->guest_saw_release_from_isr.load());
  fixture.Finish();
  source = rex::ScopeGuard();
  interrupts.reset();
  fixture.harness.Stop();
}

void TestConcurrentTerminateReleasesOnce() {
  std::printf("[shutdown] concurrent terminate requests complete without a deadlock (0227)\n");
  Fixture fixture("im2_shutdown_concurrent");
  CHECK(fixture.Start());
  rex::kernel::TitleRuntime& runtime = fixture.harness.Runtime();

  fixture.StartGuestWaiter();
  std::unique_ptr<rex::IGuestInterrupts> interrupts = rex::kernel::CreateGuestInterrupts(runtime);
  rex::ScopeGuard source = fixture.StartInterruptSource(*interrupts);

  std::atomic<bool> returned_a{false};
  std::atomic<bool> returned_b{false};
  std::thread first = StartTerminator(fixture, returned_a);
  std::thread second = StartTerminator(fixture, returned_b);
  WaitUntil("the title never started terminating",
            [&] { return rex::kernel::IsTerminatingTitle(runtime); });
  fixture.scenario->raise_interrupts.store(true, std::memory_order_release);
  WaitUntil("a terminate request did not return", [&] { return returned_a.load() && returned_b.load(); });
  first.join();
  second.join();
  CHECK(fixture.scenario->guest_finished.load());
  CHECK(fixture.scenario->guest_saw_release_from_isr.load());
  fixture.Finish();
  source = rex::ScopeGuard();
  interrupts.reset();
  fixture.harness.Stop();
}

std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool Has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

// Window close, menu exit, Alt+F4 and a failed start end in StopThreads or TerminateTitle, and both stop the guest
// threads through StopGuestThreads, the code the scenarios above run on a real runtime.
void TestEveryShutdownPathSharesTheStopSequence() {
  std::printf("[shutdown] every shutdown path reaches the stop sequence that delivers interrupts (0227)\n");
  const std::string sdk = IM2_SDK_SOURCE_DIR;
  const std::string process = ReadText(sdk + "/src/kernel/process.cpp");
  const std::string context = ReadText(sdk + "/src/kernel/title_context.cpp");
  const std::string state = ReadText(sdk + "/src/kernel/title_state.cpp");
  CHECK(!process.empty() && !context.empty() && !state.empty());
  const size_t stop_threads = process.find("void kernel::TitleState::StopThreads() {");
  CHECK(stop_threads != std::string::npos);
  CHECK(Has(process.substr(stop_threads), "StopGuestThreads(timeout);"));
  CHECK(Has(process, "  StopGuestThreads(timeout, notification_overran);"));
  const size_t raise = context.find("Result<void> TitleContext::RaiseGraphicsInterrupt(");
  CHECK(raise != std::string::npos);
  const std::string raise_body = context.substr(raise, 700);
  CHECK(Has(raise_body, "AreGraphicsInterruptsOpen()"));
  CHECK(!Has(raise_body, "if (StateOf(runtime_).IsTerminatingTitle()) {\n    return {};"));
  const size_t detach = state.find("void TitleState::DetachSystems() {");
  CHECK(detach != std::string::npos);
  CHECK(Has(state.substr(detach, 120), "CloseGraphicsInterrupts();"));
  CHECK(Has(process, "    CloseGraphicsInterrupts();\n    REXSYS_WARN(\"Guest thread"));
  const std::string inventory = ReadText(std::string(IM2_PATCH_DIR) + "/patches.txt");
  CHECK(Has(inventory, "0227-graphics-interrupts-during-title-stop.patch"));
}

// Log 034: ThreadRender overran the stop timeout while spinning in guest code. The overrun warning names the guest
// loop through lr, and only logs: the thread is never forced to stop.
void TestOverrunningThreadLogsGuestRegisters() {
  std::printf("[shutdown] a guest thread that overruns the stop timeout is logged with its guest registers (0232)\n");
  const std::string process = ReadText(std::string(IM2_SDK_SOURCE_DIR) + "/src/kernel/process.cpp");
  const size_t warning = process.find("REXSYS_WARN(\"Guest thread {:08X} '{}' entry {:08X} still running after {} ms\"");
  CHECK(warning != std::string::npos);
  const size_t lambda_end = process.find("\n  });", warning);
  CHECK(lambda_end != std::string::npos);
  const std::string overrun = process.substr(warning, lambda_end - warning);
  CHECK(Has(overrun, "thread->GetThreadState()") && Has(overrun, "GetContext()"));
  CHECK(Has(overrun, "lr={:08X} ctr={:08X} r1={:08X}"));
  CHECK(!Has(overrun, "Terminate") && !Has(overrun, "Suspend"));
  const std::string inventory = ReadText(std::string(IM2_PATCH_DIR) + "/patches.txt");
  CHECK(Has(inventory, "0232-shutdown-overrun-guest-registers.patch"));
}

void TestPacketOutcome() {
  std::printf("[shutdown] a cancelled packet is never a success and a failure while running stays one (0228)\n");
  using rex::gpu::ClassifyPacketOutcome;
  using rex::gpu::PacketOutcome;
  CHECK(ClassifyPacketOutcome(true, false, true) == PacketOutcome::kExecuted);
  CHECK(ClassifyPacketOutcome(true, false, false) == PacketOutcome::kExecuted);
  CHECK(ClassifyPacketOutcome(false, true, false) == PacketOutcome::kCancelledByShutdown);
  CHECK(ClassifyPacketOutcome(false, true, true) == PacketOutcome::kFailed);
  CHECK(ClassifyPacketOutcome(false, false, true) == PacketOutcome::kFailed);
  CHECK(ClassifyPacketOutcome(false, false, false) == PacketOutcome::kFailed);
}

}  // namespace

int main() {
  TestPacketOutcome();
  TestInterruptsReleaseGuestWaitDuringTerminate();
  TestClosedGateLeavesGuestWaitBlocked();
  TestConcurrentTerminateReleasesOnce();
  TestEveryShutdownPathSharesTheStopSequence();
  TestOverrunningThreadLogsGuestRegisters();
  g_failures += title_harness::g_harness_failures;
  std::printf("%d checks, %d failures\n%s\n", g_checks, g_failures, g_failures ? "FAIL" : "PASS");
  return g_failures ? 1 : 0;
}
