// CPU runtime, thread and synchronization tests against the patched ReXGlue runtime (no GPU, window or audio).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

#include <gpu/xenos/vblank_pacing.h>
#include <rex/chrono.h>
#include <rex/kernel/heap.h>
#include <rex/platform/sync.h>
#include <rex/platform/timer.h>
#include <rex/ppc/mmio.h>

#include "cpu_runtime_guest_lock.h"

using namespace std::chrono_literals;
using rex::Clock;
using rex::platform::Event;
using rex::platform::WaitHandle;
using rex::platform::WaitResult;

namespace {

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

constexpr auto kBound = 5000ms;

double ProcessCpuMs() {
#if defined(_WIN32)
  FILETIME creation, exit, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
    return 0.0;
  }
  auto ticks = [](const FILETIME& t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
  return double(ticks(kernel) + ticks(user)) / 1e4;
#else
  timespec ts{};
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
  return double(ts.tv_sec) * 1e3 + double(ts.tv_nsec) / 1e6;
#endif
}

struct Bench {
  const char* name;
  std::chrono::steady_clock::time_point wall0 = std::chrono::steady_clock::now();
  double cpu0 = ProcessCpuMs();
  void Report(uint64_t operations, unsigned threads) const {
    const double wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wall0).count();
    const double cpu_ms = ProcessCpuMs() - cpu0;
    std::printf("  [bench] %s: %llu ops, %u threads, wall %.2f ms, process cpu %.2f ms, %.3f us/op\n", name,
                static_cast<unsigned long long>(operations), threads, wall_ms, cpu_ms,
                operations ? wall_ms * 1000.0 / double(operations) : 0.0);
  }
};

bool WaitOk(Event* event, std::chrono::milliseconds timeout = kBound) {
  return rex::platform::Wait(event, false, timeout) == WaitResult::kSuccess;
}

void TestGuestClock() {
  std::printf("[clock] lock-free guest clock (0039)\n");
  EXPECT(Clock::GetGuestTickFrequency() != 0);
  EXPECT(Clock::GetHostTickFrequency() != 0);

  EXPECT(Clock::ScaleGuestDurationMillis(0) == 0);
  EXPECT(Clock::ScaleGuestDurationMillis(UINT32_MAX) == UINT32_MAX);
  EXPECT(Clock::ScaleGuestDurationMillis(100) == 100);

  // Monotonic per reader while another thread keeps re-segmenting the clock.
  constexpr unsigned kReaders = 3;
  constexpr int kReads = 1000000;
  std::atomic<bool> go{false};
  std::atomic<bool> done{false};
  std::atomic<int> regressions{0};
  std::vector<std::thread> readers;
  for (unsigned r = 0; r < kReaders; ++r) {
    readers.emplace_back([&] {
      while (!go.load(std::memory_order_acquire)) {
      }
      uint64_t last = 0;
      for (int i = 0; i < kReads; ++i) {
        const uint64_t now = Clock::QueryGuestTickCount();
        if (now < last) {
          regressions.fetch_add(1, std::memory_order_relaxed);
        }
        last = now;
      }
    });
  }
  std::thread scaler([&] {
    const double scalars[] = {0.5, 2.0, 1.0, 4.0, 0.25};
    size_t i = 0;
    // Segments are never freed, so the number of re-segmentations stays bounded.
    while (!done.load(std::memory_order_acquire) && i < 4000) {
      Clock::SetGuestTimeScalar(scalars[i++ % std::size(scalars)]);
      std::this_thread::yield();
    }
  });
  Bench bench{"QueryGuestTickCount under re-segmentation"};
  go.store(true, std::memory_order_release);
  for (auto& t : readers) {
    t.join();
  }
  bench.Report(uint64_t(kReaders) * kReads, kReaders + 1);
  done.store(true, std::memory_order_release);
  scaler.join();
  EXPECT(regressions.load() == 0);

  Clock::SetGuestTimeScalar(2.0);
  EXPECT(Clock::GetGuestTimeScalar() == 2.0);
  EXPECT(Clock::ScaleGuestDurationMillis(100) == 200);
  const auto ratio2 = Clock::GetGuestTickRatio();
  Clock::SetGuestTimeScalar(0.5);
  EXPECT(Clock::ScaleGuestDurationMillis(100) == 50);
  const auto ratio05 = Clock::GetGuestTickRatio();
  EXPECT(ratio2.first * ratio05.second > ratio05.first * ratio2.second);

  // A guest clock running at 2x advances about twice as fast as host time.
  auto idle = Event::CreateManualResetEvent(false);
  Clock::SetGuestTimeScalar(2.0);
  const uint64_t g0 = Clock::QueryGuestTickCount();
  const auto h0 = std::chrono::steady_clock::now();
  rex::platform::Wait(idle.get(), false, 40ms);
  const uint64_t g1 = Clock::QueryGuestTickCount();
  const double host_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - h0).count();
  const double guest_s = double(g1 - g0) / double(Clock::GetGuestTickFrequency());
  EXPECT(guest_s > host_s * 1.5 && guest_s < host_s * 2.5);
  Clock::SetGuestTimeScalar(1.0);
  EXPECT(Clock::ScaleGuestDurationMillis(100) == 100);

  const uint64_t s0 = Clock::QueryGuestSystemTime();
  const uint64_t s1 = Clock::QueryGuestSystemTime();
  EXPECT(s1 >= s0);
}

void TestTimerQueue() {
  std::printf("[timer] blocking timer queue (0006)\n");
  using rex::platform::QueueTimerOnce;
  using rex::platform::QueueTimerRecurring;
  using clock = rex::platform::TimerQueueWaitItem::clock;

  // Earlier deadline queued after a far one fires first.
  {
    std::atomic<int> order{0};
    std::atomic<int> far_seq{0}, near_seq{0};
    auto far_done = Event::CreateManualResetEvent(false);
    auto near_done = Event::CreateManualResetEvent(false);
    QueueTimerOnce([&](void*) { far_seq = ++order; far_done->Set(); }, nullptr, clock::now() + 150ms);
    QueueTimerOnce([&](void*) { near_seq = ++order; near_done->Set(); }, nullptr, clock::now() + 10ms);
    EXPECT(WaitOk(near_done.get()));
    EXPECT(WaitOk(far_done.get()));
    EXPECT(near_seq.load() == 1 && far_seq.load() == 2);
  }

  // A disarmed timer never runs; a later timer proves the queue moved past its deadline.
  {
    std::atomic<bool> cancelled_ran{false};
    auto sentinel = Event::CreateManualResetEvent(false);
    auto item = QueueTimerOnce([&](void*) { cancelled_ran = true; }, nullptr, clock::now() + 30ms);
    QueueTimerOnce([&](void*) { sentinel->Set(); }, nullptr, clock::now() + 80ms);
    if (auto locked = item.lock()) {
      locked->Disarm();
    }
    EXPECT(WaitOk(sentinel.get()));
    EXPECT(!cancelled_ran.load());
  }

  // Recurring timer: fires repeatedly, stops after Disarm.
  {
    std::atomic<int> fired{0};
    auto five = Event::CreateManualResetEvent(false);
    auto item = QueueTimerRecurring([&](void*) { if (++fired == 5) five->Set(); }, nullptr, clock::now() + 1ms, 2ms);
    EXPECT(WaitOk(five.get()));
    if (auto locked = item.lock()) {
      locked->Disarm();
    }
    const int after_disarm = fired.load();
    auto sentinel = Event::CreateManualResetEvent(false);
    QueueTimerOnce([&](void*) { sentinel->Set(); }, nullptr, clock::now() + 20ms);
    EXPECT(WaitOk(sentinel.get()));
    EXPECT(fired.load() == after_disarm);
    EXPECT(after_disarm >= 5);
  }

  // A recurring callback that disarms itself runs exactly once.
  {
    std::atomic<int> fired{0};
    auto holder = std::make_shared<std::weak_ptr<rex::platform::TimerQueueWaitItem>>();
    auto first = Event::CreateManualResetEvent(false);
    auto armed = Event::CreateManualResetEvent(false);
    auto item = QueueTimerRecurring(
        [&, holder](void*) {
          WaitOk(armed.get());
          ++fired;
          if (auto self = holder->lock()) {
            self->Disarm();
          }
          first->Set();
        },
        nullptr, clock::now() + 5ms, 2ms);
    *holder = item;
    armed->Set();
    EXPECT(WaitOk(first.get()));
    auto sentinel = Event::CreateManualResetEvent(false);
    QueueTimerOnce([&](void*) { sentinel->Set(); }, nullptr, clock::now() + 20ms);
    EXPECT(WaitOk(sentinel.get()));
    EXPECT(fired.load() == 1);
  }

  // Disarm from another thread waits for a running callback to return.
  {
    auto entered = Event::CreateManualResetEvent(false);
    auto release = Event::CreateManualResetEvent(false);
    auto disarmed = Event::CreateManualResetEvent(false);
    std::atomic<bool> callback_returned{false};
    auto item = QueueTimerOnce(
        [&](void*) {
          entered->Set();
          WaitOk(release.get());
          callback_returned = true;
        },
        nullptr, clock::now() + 1ms);
    EXPECT(WaitOk(entered.get()));
    std::thread disarmer([&] {
      if (auto locked = item.lock()) {
        locked->Disarm();
      }
      disarmed->Set();
    });
    EXPECT(rex::platform::Wait(disarmed.get(), false, 30ms) == WaitResult::kTimeout || callback_returned.load());
    release->Set();
    EXPECT(WaitOk(disarmed.get()));
    disarmer.join();
    EXPECT(callback_returned.load());
  }

  // Many timers with shuffled deadlines all fire, each once.
  {
    constexpr int kTimers = 64;
    std::atomic<int> fired{0};
    auto all = Event::CreateManualResetEvent(false);
    for (int i = 0; i < kTimers; ++i) {
      const auto due = clock::now() + std::chrono::milliseconds((i * 7) % 23);
      QueueTimerOnce([&](void*) { if (++fired == kTimers) all->Set(); }, nullptr, due);
    }
    EXPECT(WaitOk(all.get()));
    EXPECT(fired.load() == kTimers);
  }
}

void TestWaits() {
  std::printf("[wait] WaitMultiple / blocking waits (0021, 0167 on Linux)\n");
  auto a = Event::CreateAutoResetEvent(false);
  auto b = Event::CreateManualResetEvent(false);
  WaitHandle* handles[] = {a.get(), b.get()};

  EXPECT(rex::platform::WaitAny(handles, 2, false, 0ms).first == WaitResult::kTimeout);
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT(rex::platform::WaitAny(handles, 2, false, 20ms).first == WaitResult::kTimeout);
  const auto waited = std::chrono::steady_clock::now() - t0;
  EXPECT(waited >= 15ms && waited < 2000ms);

  b->Set();
  auto any = rex::platform::WaitAny(handles, 2, false, 0ms);
  EXPECT(any.first == WaitResult::kSuccess && any.second == 1);
  EXPECT(rex::platform::WaitAll(handles, 2, false, 0ms) == WaitResult::kTimeout);
  a->Set();
  EXPECT(rex::platform::WaitAll(handles, 2, false, 0ms) == WaitResult::kSuccess);
  // WaitAll consumed the auto-reset event, the manual one stays signaled.
  EXPECT(rex::platform::Wait(a.get(), false, 0ms) == WaitResult::kTimeout);
  EXPECT(rex::platform::Wait(b.get(), false, 0ms) == WaitResult::kSuccess);
  b->Reset();

  // A waiter blocked in WaitAny wakes when another thread signals.
  {
    std::atomic<int> index{-1};
    std::atomic<int> result{-1};
    std::thread waiter([&] {
      auto r = rex::platform::WaitAny(handles, 2, false, kBound);
      result = int(r.first);
      index = int(r.second);
    });
    std::this_thread::yield();
    a->Set();
    waiter.join();
    EXPECT(result.load() == int(WaitResult::kSuccess) && index.load() == 0);
  }

  // WaitAll completes only when the last handle is signaled from other threads.
  {
    std::atomic<bool> finished{false};
    std::thread waiter([&] {
      finished = rex::platform::WaitAll(handles, 2, false, kBound) == WaitResult::kSuccess;
    });
    std::thread s1([&] { a->Set(); });
    s1.join();
    std::thread s2([&] { b->Set(); });
    s2.join();
    waiter.join();
    EXPECT(finished.load());
    b->Reset();
  }

  // Semaphore counts and mutant ownership.
  {
    auto sem = rex::platform::Semaphore::Create(0, 2);
    int previous = -1;
    EXPECT(sem->Release(2, &previous) && previous == 0);
    EXPECT(!sem->Release(1, &previous));
    EXPECT(rex::platform::Wait(sem.get(), false, 0ms) == WaitResult::kSuccess);
    EXPECT(rex::platform::Wait(sem.get(), false, 0ms) == WaitResult::kSuccess);
    EXPECT(rex::platform::Wait(sem.get(), false, 0ms) == WaitResult::kTimeout);

    auto mutant = rex::platform::Mutant::Create(true);
    std::atomic<int> other{-1};
    std::thread t([&] { other = int(rex::platform::Wait(mutant.get(), false, 0ms)); });
    t.join();
    EXPECT(other.load() == int(WaitResult::kTimeout));
    EXPECT(rex::platform::Wait(mutant.get(), false, 0ms) == WaitResult::kSuccess);
    EXPECT(mutant->Release());
    EXPECT(mutant->Release());
    EXPECT(!mutant->Release());
  }

  // Ping-pong through WaitAny: every signal must wake the peer (no lost wakeups).
  {
    constexpr int kRounds = 20000;
    auto ping = Event::CreateAutoResetEvent(false);
    auto pong = Event::CreateAutoResetEvent(false);
    auto never = Event::CreateManualResetEvent(false);
    std::atomic<int> failures{0};
    Bench bench{"WaitAny ping-pong round trip"};
    std::thread peer([&] {
      WaitHandle* in[] = {never.get(), ping.get()};
      for (int i = 0; i < kRounds; ++i) {
        if (rex::platform::WaitAny(in, 2, false, kBound).first != WaitResult::kSuccess) {
          ++failures;
          return;
        }
        pong->Set();
      }
    });
    WaitHandle* in[] = {never.get(), pong.get()};
    for (int i = 0; i < kRounds && !failures.load(); ++i) {
      ping->Set();
      if (rex::platform::WaitAny(in, 2, false, kBound).first != WaitResult::kSuccess) {
        ++failures;
      }
    }
    peer.join();
    bench.Report(kRounds, 2);
    EXPECT(failures.load() == 0);
  }

  // Many waiters on one manual event all wake on a single Set.
  {
    constexpr int kWaiters = 4;
    auto gate = Event::CreateManualResetEvent(false);
    auto other = Event::CreateManualResetEvent(false);
    std::atomic<int> woke{0};
    std::vector<std::thread> waiters;
    for (int i = 0; i < kWaiters; ++i) {
      waiters.emplace_back([&] {
        WaitHandle* in[] = {other.get(), gate.get()};
        if (rex::platform::WaitAny(in, 2, false, kBound).first == WaitResult::kSuccess) {
          ++woke;
        }
      });
    }
    gate->Set();
    for (auto& t : waiters) {
      t.join();
    }
    EXPECT(woke.load() == kWaiters);
  }
}

std::atomic<int> g_watch_hits{0};

std::pair<uint32_t, uint32_t> CountWatch(void*, uint32_t, uint32_t, bool) {
  g_watch_hits.fetch_add(1, std::memory_order_acq_rel);
  return {0, UINT32_MAX};
}

struct MmioRegisters {
  std::atomic<uint32_t> last_write{0};
  std::atomic<uint32_t> last_write_addr{0};
  std::atomic<int> writes{0};
  std::atomic<int> reads{0};
};

uint32_t MmioRead(void* context, uint32_t addr) {
  auto* regs = static_cast<MmioRegisters*>(context);
  regs->reads.fetch_add(1, std::memory_order_relaxed);
  return 0x11223344u ^ (addr & 0xFFFF);
}

void MmioWrite(void* context, uint32_t addr, uint32_t value) {
  auto* regs = static_cast<MmioRegisters*>(context);
  regs->last_write_addr.store(addr, std::memory_order_relaxed);
  regs->last_write.store(value, std::memory_order_relaxed);
  regs->writes.fetch_add(1, std::memory_order_relaxed);
}

void TestMmioBlocks() {
  std::printf("[mmio] register blocks route to the attached recipient\n");
  using rex::ppc::MMIOBlock;
  constexpr uint32_t kGpuBase = 0x7FC80000;
  constexpr uint32_t kApuBase = 0x7FEA0000;
  EXPECT(rex::ppc::IsMMIOBlockAddress(kGpuBase) && rex::ppc::IsMMIOBlockAddress(kGpuBase + 0xFFFF));
  EXPECT(!rex::ppc::IsMMIOBlockAddress(kGpuBase - 4) && !rex::ppc::IsMMIOBlockAddress(kGpuBase + 0x10000));
  EXPECT(rex::ppc::IsMMIOBlockAddress(kApuBase) && !rex::ppc::IsMMIOBlockAddress(0x80000000));

  MmioRegisters regs;
  rex::ppc::AttachMMIO(MMIOBlock::kGPU, {&regs, MmioRead, MmioWrite});
  rex::ppc::MMIOStore32(kGpuBase + 0x10, 0xAABBCCDDu);
  EXPECT(regs.writes.load() == 1 && regs.last_write.load() == 0xAABBCCDDu);
  EXPECT(regs.last_write_addr.load() == kGpuBase + 0x10);
  EXPECT(rex::ppc::MMIOLoad32(kGpuBase + 0x20) == (0x11223344u ^ 0x20u));
  EXPECT(rex::ppc::MMIOLoad8(kGpuBase + 0x20) == uint8_t((0x11223344u ^ 0x20u) >> 24));
  EXPECT(rex::ppc::MMIOLoad16(kGpuBase + 0x22) == uint16_t(0x11223344u ^ 0x20u));
  rex::ppc::MMIOStore32(kApuBase, 1);
  rex::ppc::MMIOStore32(0x1000, 1);
  EXPECT(regs.writes.load() == 1);
  EXPECT(rex::ppc::MMIOLoad32(0x1000) == 0);

  constexpr unsigned kThreads = 4;
  constexpr int kAccesses = 500;
  std::vector<std::thread> threads;
  for (unsigned t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kAccesses; ++i) {
        rex::ppc::MMIOStore32(kGpuBase + 4 * t, uint32_t(i));
      }
    });
  }
  for (auto& t : threads) {
    t.join();
  }
  EXPECT(regs.writes.load() == 1 + int(kThreads) * kAccesses);
  rex::ppc::DetachMMIO(MMIOBlock::kGPU, &regs);
  rex::ppc::MMIOStore32(kGpuBase, 5);
  EXPECT(regs.writes.load() == 1 + int(kThreads) * kAccesses);
}

void TestWriteWatch() {
  std::printf("[watch] physical write watches fire callback first and survive lock contention (0125, 0168)\n");
  rex::kernel::GuestAddressSpace memory;
  EXPECT(memory.Initialize());
  auto* heap = memory.LookupHeap(0xA0000000);
  EXPECT(heap != nullptr);
  if (!heap) {
    return;
  }
  uint32_t guest = 0;
  EXPECT(heap->Alloc(0x10000, 0x10000,
                     rex::kernel::kMemoryAllocationReserve | rex::kernel::kMemoryAllocationCommit,
                     rex::kernel::kMemoryProtectRead | rex::kernel::kMemoryProtectWrite, false, &guest));
  const uint32_t physical = memory.GetPhysicalAddress(guest);
  EXPECT(physical != UINT32_MAX);
  uint8_t* host = memory.TranslateVirtual(guest);
  EXPECT(host != nullptr);
  void* watch = memory.RegisterPhysicalMemoryInvalidationCallback(CountWatch, nullptr);
  EXPECT(watch != nullptr);

  // Every write to a watched page notifies once, then the page is writable again.
  constexpr int kFaults = 2000;
  g_watch_hits = 0;
  {
    Bench bench{"write-watch fault"};
    for (int i = 0; i < kFaults; ++i) {
      memory.EnablePhysicalMemoryAccessCallbacks(physical, 0x1000, true, false);
      host[0] = uint8_t(i);
      host[1] = uint8_t(i);
    }
    bench.Report(kFaults, 1);
  }
  EXPECT(g_watch_hits.load() == kFaults);
  EXPECT(host[0] == uint8_t(kFaults - 1));

  // Write faults keep completing while other threads take short holds of the watch lock.
  std::atomic<bool> stop{false};
  std::vector<std::thread> contenders;
  for (int c = 0; c < 2; ++c) {
    contenders.emplace_back([&] {
      while (!stop.load(std::memory_order_acquire)) {
        auto lock = memory.LockWatches();
        std::this_thread::yield();
      }
    });
  }
  const int before = g_watch_hits.load();
  constexpr int kContended = 100;
  {
    Bench bench{"write-watch fault, contended watch lock"};
    for (int i = 0; i < kContended; ++i) {
      memory.EnablePhysicalMemoryAccessCallbacks(physical, 0x1000, true, false);
      host[4] = uint8_t(i);
    }
    bench.Report(kContended, 3);
  }
  stop.store(true, std::memory_order_release);
  for (auto& c : contenders) {
    c.join();
  }
  EXPECT(g_watch_hits.load() == before + kContended);
  EXPECT(host[4] == uint8_t(kContended - 1));

  memory.UnregisterPhysicalMemoryInvalidationCallback(watch);
  EXPECT(heap->Release(guest, nullptr));
}

std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool Has(const std::string& text, const char* needle) {
  return text.find(needle) != std::string::npos;
}

void TestGpuWaitSources() {
  std::printf("[gpu-wait] WAIT_REG_MEM and fence waits stay bounded and stoppable (0025, 0146, 0171)\n");
  const std::string sdk = IM2_SDK_SOURCE_DIR;
  const std::string command = ReadText(sdk + "/src/gpu/xenos/command_processor.cpp");
  EXPECT(!command.empty());
  const size_t wait = command.find("bool CommandProcessor::ExecutePacketType3_WAIT_REG_MEM(");
  const size_t next = command.find("bool CommandProcessor::ExecutePacketType3_REG_RMW(");
  EXPECT(wait != std::string::npos && next != std::string::npos && wait < next);
  const std::string body = command.substr(wait, next - wait);
  EXPECT(Has(body, "if (!worker_running_) {"));
  EXPECT(Has(body, "packet_cancelled_ = true;\n        return false;"));
  EXPECT(Has(body, "constexpr u32 kLongestSleepMicroseconds = 1000;"));
  EXPECT(Has(body, "rex::platform::Wait(guest_progress_event_.get(), false, std::chrono::milliseconds(1));"));
  EXPECT(Has(command, "if (guest_progress_event_) {\n    guest_progress_event_->Set();"));
  EXPECT(Has(command, "ClassifyPacketOutcome(false, packet_cancelled_, worker_running_) =="));
  EXPECT(Has(command, "PacketOutcome::kCancelledByShutdown"));
  EXPECT(Has(command, "indirect buffer failed to execute a packet"));

  const std::string d3d12 = ReadText(sdk + "/src/gpu/xenos/d3d12/command_processor.cpp");
  EXPECT(Has(d3d12, "bool D3D12CommandProcessor::AwaitFenceEvent(const char* site) {"));
  EXPECT(Has(d3d12, "WaitForSingleObject(fence_completion_event_, 100)"));
  EXPECT(Has(d3d12, "FAILED(removed) || IsDeviceLost()"));

  const std::string inventory = ReadText(IM2_PATCH_DIR "/patches.txt");
  for (const char* name : {"0025-wait-reg-mem-vblank-wake.patch", "0146-command-processor-wait-reg-mem-shutdown.patch",
                           "0171-d3d12-fence-wait-slices.windows.patch", "0227-graphics-interrupts-during-title-stop.patch",
                           "0228-command-processor-shutdown-cancellation.patch"}) {
    EXPECT(Has(inventory, name));
  }
}

void TestVblank() {
  std::printf("[vblank] vblank schedule (0147)\n");
  using namespace rex::gpu;
  constexpr uint64_t kFreq = 10000000;
  const uint64_t interval = GetVblankIntervalTicks(0.0, 60.0, kFreq);
  EXPECT(interval == 166666);
  EXPECT(GetVblankIntervalTicks(0.0, 0.0, kFreq) == kFreq);
  EXPECT(GetVblankIntervalTicks(0.0, 1000.0, 1) == 1);

  auto deliver = [&](uint64_t now, uint64_t& last, uint32_t max) {
    return DeliverVblanks(now, last, interval, max, [] {}, [] { return true; });
  };
  uint64_t last = 1000;
  EXPECT(deliver(1000 + interval - 1, last, 1) == 0 && last == 1000);
  EXPECT(deliver(1000 + interval, last, 1) == 1 && last == 1000 + interval);
  last = 1000;
  EXPECT(deliver(1000 + interval + 5, last, 1) == 1 && last == 1000 + interval);
  // A long stall fires once and drops the backlog.
  last = 1000;
  EXPECT(deliver(1000 + 10 * interval + 7, last, 1) == 1 && last == 1000 + 10 * interval + 7);
  EXPECT(deliver(1000 + 10 * interval + 7, last, 1) == 0);
  last = 1000;
  EXPECT(deliver(1000 + 10 * interval + 7, last, kMaxVblankCatchUp) == kMaxVblankCatchUp &&
         last == 1000 + 10 * interval + 7);

  // Simulated 1 s of host time woken every 4 ms: about 60 vblanks, never more than one per wake.
  last = 0;
  int fired = 0;
  for (uint64_t now = 0; now <= kFreq; now += kFreq / 250) {
    const uint32_t wake = deliver(now, last, 1);
    EXPECT(wake <= 1);
    fired += int(wake);
  }
  EXPECT(fired >= 58 && fired <= 61);

  // A stopped worker delivers nothing.
  last = 0;
  EXPECT(DeliverVblanks(10 * interval, last, interval, 1, [] {}, [] { return false; }) == 0);
}

}  // namespace

int main() {
  TestGuestClock();
  TestTimerQueue();
  TestWaits();
  TestMmioBlocks();
  TestWriteWatch();
  TestGpuWaitSources();
  TestVblank();
  g_failures += RunGuestLockTests(g_checks);
  std::printf("%d checks, %d failures\n%s\n", g_checks, g_failures, g_failures ? "FAIL" : "PASS");
  return g_failures ? 1 : 0;
}
