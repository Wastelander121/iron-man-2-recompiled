// Guest interrupt lock (mfmsr/mtmsrd) and PPCContext layout, compiled against the generated guest pch.

#include "iron_man_2_pch.h"

#include <cstddef>
#include <cstdio>
#include <thread>
#include <vector>

#include <rex/kernel/heap.h>
#include <rex/platform/sync.h>

#include "cpu_runtime_guest_lock.h"

using namespace std::chrono_literals;
using rex::platform::Event;
using rex::platform::WaitResult;

namespace {

int g_failures = 0;
int* g_checks = nullptr;

void Expect(bool ok, const char* expr, int line) {
  ++*g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL guest_lock line %d: %s\n", line, expr);
  }
}
#define EXPECT(cond) Expect(static_cast<bool>(cond), #cond, __LINE__)

constexpr auto kBound = 5000ms;
constexpr u64 kInterruptsEnabled = 0x8000;

bool WaitOk(Event* event, std::chrono::milliseconds timeout = kBound) {
  return rex::platform::Wait(event, false, timeout) == WaitResult::kSuccess;
}

// Each guest thread has its own context: the generated code keeps the interrupt bit in ctx.msr.
PPCContext& ThreadContext() {
  thread_local PPCContext context = [] {
    PPCContext created{};
    created.msr = kInterruptsEnabled;
    return created;
  }();
  return context;
}

int Depth() {
  return ppc_interrupt_depth_().depth;
}

// The sequences generated for `mtmsrd r13` / `mtmsrd rX` / `mfmsr rD`.
void GuestDisableInterrupts() {
  PPCContext& ctx = ThreadContext();
  REX_ENTER_GLOBAL_LOCK();
}
void GuestEnableInterrupts() {
  PPCContext& ctx = ThreadContext();
  ctx.msr |= kInterruptsEnabled;
  REX_LEAVE_GLOBAL_LOCK();
}
u64 GuestReadMsr() {
  PPCContext& ctx = ThreadContext();
  return REX_CHECK_GLOBAL_LOCK();
}

void TestNestingAndThreadState() {
  std::printf("[guest-lock] generated interrupt lock thread state (0132)\n");
  EXPECT(GuestReadMsr() == kInterruptsEnabled);
  GuestDisableInterrupts();
  EXPECT(GuestReadMsr() == 0 && Depth() == 1);
  GuestDisableInterrupts();
  EXPECT(GuestReadMsr() == 0 && Depth() == 2);
  GuestEnableInterrupts();
  EXPECT(Depth() == 1);
  GuestEnableInterrupts();
  EXPECT(GuestReadMsr() == kInterruptsEnabled && Depth() == 0);

  // Another thread's section is invisible to this thread's MSR but excludes it.
  auto entered = Event::CreateManualResetEvent(false);
  auto release = Event::CreateManualResetEvent(false);
  auto acquired = Event::CreateManualResetEvent(false);
  std::thread holder([&] {
    GuestDisableInterrupts();
    entered->Set();
    WaitOk(release.get());
    GuestEnableInterrupts();
  });
  EXPECT(WaitOk(entered.get()));
  EXPECT(GuestReadMsr() == kInterruptsEnabled);
  std::thread waiter([&] {
    GuestDisableInterrupts();
    acquired->Set();
    GuestEnableInterrupts();
  });
  EXPECT(rex::platform::Wait(acquired.get(), false, 20ms) == WaitResult::kTimeout);
  release->Set();
  EXPECT(WaitOk(acquired.get()));
  holder.join();
  waiter.join();

  // A new thread starts with interrupts enabled even if its creator is inside a section.
  GuestDisableInterrupts();
  u64 child_msr = 0;
  std::thread child([&] { child_msr = GuestReadMsr(); });
  child.join();
  GuestEnableInterrupts();
  EXPECT(child_msr == kInterruptsEnabled);
}

void TestHostInterplay() {
  std::printf("[guest-lock] interplay with the host watch lock (0132, 0168)\n");
  rex::kernel::GuestAddressSpace memory;
  EXPECT(memory.Initialize());
  // A guest section inside a host watch lock on the same thread.
  {
    auto host = memory.LockWatches();
    GuestDisableInterrupts();
    EXPECT(GuestReadMsr() == 0);
    GuestEnableInterrupts();
  }
  // The two locks are independent: a host watch lock held by another thread never blocks a guest section.
  {
    auto held = Event::CreateManualResetEvent(false);
    auto release = Event::CreateManualResetEvent(false);
    auto acquired = Event::CreateManualResetEvent(false);
    std::thread host([&] {
      auto lock = memory.LockWatches();
      held->Set();
      WaitOk(release.get());
    });
    EXPECT(WaitOk(held.get()));
    std::thread guest([&] {
      GuestDisableInterrupts();
      acquired->Set();
      GuestEnableInterrupts();
    });
    EXPECT(WaitOk(acquired.get()));
    release->Set();
    host.join();
    guest.join();
  }
  // And a guest section never blocks the host: a write-watch fault takes the watch lock from inside a section.
  {
    auto entered = Event::CreateManualResetEvent(false);
    auto release = Event::CreateManualResetEvent(false);
    auto acquired = Event::CreateManualResetEvent(false);
    std::thread guest([&] {
      GuestDisableInterrupts();
      entered->Set();
      WaitOk(release.get());
      GuestEnableInterrupts();
    });
    EXPECT(WaitOk(entered.get()));
    std::thread host([&] {
      auto lock = memory.LockWatches();
      acquired->Set();
    });
    EXPECT(WaitOk(acquired.get()));
    release->Set();
    guest.join();
    host.join();
  }
}

void TestContention() {
  std::printf("[guest-lock] contended nested guest sections\n");
  constexpr int kThreads = 4;
  constexpr int kIterations = 20000;
  int counter = 0;
  std::atomic<int> msr_errors{0};
  std::vector<std::thread> workers;
  const auto wall0 = std::chrono::steady_clock::now();
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&] {
      for (int i = 0; i < kIterations; ++i) {
        GuestDisableInterrupts();
        GuestDisableInterrupts();
        ++counter;
        GuestEnableInterrupts();
        if (Depth() != 1) {
          ++msr_errors;
        }
        GuestEnableInterrupts();
      }
      if (GuestReadMsr() != kInterruptsEnabled) {
        ++msr_errors;
      }
    });
  }
  for (auto& w : workers) {
    w.join();
  }
  const double wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall0).count();
  std::printf("  [bench] nested guest section: %d ops, %d threads, wall %.2f ms, %.3f us/op\n", kThreads * kIterations,
              kThreads, wall_ms, wall_ms * 1000.0 / (kThreads * kIterations));
  EXPECT(counter == kThreads * kIterations);
  EXPECT(msr_errors.load() == 0);
}

void TestContextLayout() {
  std::printf("[abi] PPCContext layout used by generated code and SaveNonVolatiles\n");
  EXPECT(sizeof(PPCRegister) == 8);
  EXPECT(sizeof(PPCVRegister) == 16);
  EXPECT(alignof(PPCContext) == 0x40);
  EXPECT(offsetof(PPCContext, r3) == 0);
  EXPECT(offsetof(PPCContext, r31) - offsetof(PPCContext, r14) == 17 * sizeof(PPCRegister));
  EXPECT(offsetof(PPCContext, f31) - offsetof(PPCContext, f14) == 17 * sizeof(PPCRegister));
  EXPECT(offsetof(PPCContext, v31) - offsetof(PPCContext, v14) == 17 * sizeof(PPCVRegister));
  EXPECT(offsetof(PPCContext, v127) - offsetof(PPCContext, v64) == 63 * sizeof(PPCVRegister));
  EXPECT(offsetof(PPCContext, cr4) - offsetof(PPCContext, cr2) == 2 * sizeof(PPCCRRegister));
  EXPECT(offsetof(PPCContext, v0) % 16 == 0);
  EXPECT(PPCContext::kNonVolatileSaveSize == 1620);
  std::printf("  sizeof(PPCContext)=%zu lr=%zu xer=%zu msr=%zu cr0=%zu fpscr=%zu f0=%zu v0=%zu\n", sizeof(PPCContext),
              offsetof(PPCContext, lr), offsetof(PPCContext, xer), offsetof(PPCContext, msr),
              offsetof(PPCContext, cr0), offsetof(PPCContext, fpscr), offsetof(PPCContext, f0),
              offsetof(PPCContext, v0));

  // Non-volatile save/restore round trip keeps the guest FPSCR rounding mode.
  PPCContext a{};
  a.r14.u64 = 0x1000;
  a.r31.u64 = 0x1000 + 17;
  a.f14.u64 = 0x2000;
  a.v31.u64[0] = 0x3000 + 17;
  a.v127.u64[1] = 0x4000;
  a.cr3.eq = 1;
  std::vector<uint8_t> saved(PPCContext::kNonVolatileSaveSize);
  a.SaveNonVolatiles(saved.data());
  PPCContext b{};
  b.RestoreNonVolatiles(saved.data());
  EXPECT(b.r31.u64 == 0x1000 + 17 && b.f14.u64 == 0x2000 && b.v31.u64[0] == 0x3000 + 17 && b.v127.u64[1] == 0x4000 &&
         b.r14.u64 == 0x1000 && b.cr3.eq == 1);
}

}  // namespace

int RunGuestLockTests(int& checks) {
  g_checks = &checks;
  TestNestingAndThreadState();
  TestHostInterplay();
  TestContention();
  TestContextLayout();
  return g_failures;
}
