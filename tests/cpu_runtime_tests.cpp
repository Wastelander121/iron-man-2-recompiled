// CPU runtime, thread and synchronization tests against the patched ReXGlue runtime (no GPU, window or audio).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

#include <rex/chrono/clock.h>
#include <rex/graphics/fence_wait.h>
#include <rex/graphics/vblank_schedule.h>
#include <rex/graphics/wait_reg_mem.h>
#include <rex/logging.h>
#include <rex/system/mmio_handler.h>
#include <rex/system/xmemory.h>
#include <rex/thread.h>
#include <rex/thread/global_critical_region_polling.h>
#include <rex/thread/mutex.h>
#include <rex/thread/timer_queue.h>

#include "cpu_runtime_guest_lock.h"

using namespace std::chrono_literals;
using rex::chrono::Clock;
using rex::thread::Event;
using rex::thread::WaitHandle;
using rex::thread::WaitResult;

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
  return rex::thread::Wait(event, false, timeout) == WaitResult::kSuccess;
}

void TestGuestClock() {
  std::printf("[clock] lock-free guest clock (0039)\n");
  EXPECT(Clock::guest_tick_frequency() != 0);
  EXPECT(Clock::host_tick_frequency_platform() != 0);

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
      Clock::set_guest_time_scalar(scalars[i++ % std::size(scalars)]);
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

  Clock::set_guest_time_scalar(2.0);
  EXPECT(Clock::guest_time_scalar() == 2.0);
  EXPECT(Clock::ScaleGuestDurationMillis(100) == 200);
  const auto ratio2 = Clock::guest_tick_ratio();
  Clock::set_guest_time_scalar(0.5);
  EXPECT(Clock::ScaleGuestDurationMillis(100) == 50);
  const auto ratio05 = Clock::guest_tick_ratio();
  EXPECT(ratio2.first * ratio05.second > ratio05.first * ratio2.second);

  // A guest clock running at 2x advances about twice as fast as host time.
  auto idle = Event::CreateManualResetEvent(false);
  Clock::set_guest_time_scalar(2.0);
  const uint64_t g0 = Clock::QueryGuestTickCount();
  const auto h0 = std::chrono::steady_clock::now();
  rex::thread::Wait(idle.get(), false, 40ms);
  const uint64_t g1 = Clock::QueryGuestTickCount();
  const double host_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - h0).count();
  const double guest_s = double(g1 - g0) / double(Clock::guest_tick_frequency());
  EXPECT(guest_s > host_s * 1.5 && guest_s < host_s * 2.5);
  Clock::set_guest_time_scalar(1.0);
  EXPECT(Clock::ScaleGuestDurationMillis(100) == 100);

  const uint64_t s0 = Clock::QueryGuestSystemTime();
  const uint64_t s1 = Clock::QueryGuestSystemTime();
  EXPECT(s1 >= s0);
}

void TestTimerQueue() {
  std::printf("[timer] blocking timer queue (0006)\n");
  using rex::thread::QueueTimerOnce;
  using rex::thread::QueueTimerRecurring;
  using clock = rex::thread::TimerQueueWaitItem::clock;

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
    auto holder = std::make_shared<std::weak_ptr<rex::thread::TimerQueueWaitItem>>();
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
    EXPECT(rex::thread::Wait(disarmed.get(), false, 30ms) == WaitResult::kTimeout || callback_returned.load());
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

  EXPECT(rex::thread::WaitAny(handles, 2, false, 0ms).first == WaitResult::kTimeout);
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT(rex::thread::WaitAny(handles, 2, false, 20ms).first == WaitResult::kTimeout);
  const auto waited = std::chrono::steady_clock::now() - t0;
  EXPECT(waited >= 15ms && waited < 2000ms);

  b->Set();
  auto any = rex::thread::WaitAny(handles, 2, false, 0ms);
  EXPECT(any.first == WaitResult::kSuccess && any.second == 1);
  EXPECT(rex::thread::WaitAll(handles, 2, false, 0ms) == WaitResult::kTimeout);
  a->Set();
  EXPECT(rex::thread::WaitAll(handles, 2, false, 0ms) == WaitResult::kSuccess);
  // WaitAll consumed the auto-reset event, the manual one stays signaled.
  EXPECT(rex::thread::Wait(a.get(), false, 0ms) == WaitResult::kTimeout);
  EXPECT(rex::thread::Wait(b.get(), false, 0ms) == WaitResult::kSuccess);
  b->Reset();

  // A waiter blocked in WaitAny wakes when another thread signals.
  {
    std::atomic<int> index{-1};
    std::atomic<int> result{-1};
    std::thread waiter([&] {
      auto r = rex::thread::WaitAny(handles, 2, false, kBound);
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
      finished = rex::thread::WaitAll(handles, 2, false, kBound) == WaitResult::kSuccess;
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
    auto sem = rex::thread::Semaphore::Create(0, 2);
    int previous = -1;
    EXPECT(sem->Release(2, &previous) && previous == 0);
    EXPECT(!sem->Release(1, &previous));
    EXPECT(rex::thread::Wait(sem.get(), false, 0ms) == WaitResult::kSuccess);
    EXPECT(rex::thread::Wait(sem.get(), false, 0ms) == WaitResult::kSuccess);
    EXPECT(rex::thread::Wait(sem.get(), false, 0ms) == WaitResult::kTimeout);

    auto mutant = rex::thread::Mutant::Create(true);
    std::atomic<int> other{-1};
    std::thread t([&] { other = int(rex::thread::Wait(mutant.get(), false, 0ms)); });
    t.join();
    EXPECT(other.load() == int(WaitResult::kTimeout));
    EXPECT(rex::thread::Wait(mutant.get(), false, 0ms) == WaitResult::kSuccess);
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
        if (rex::thread::WaitAny(in, 2, false, kBound).first != WaitResult::kSuccess) {
          ++failures;
          return;
        }
        pong->Set();
      }
    });
    WaitHandle* in[] = {never.get(), pong.get()};
    for (int i = 0; i < kRounds && !failures.load(); ++i) {
      ping->Set();
      if (rex::thread::WaitAny(in, 2, false, kBound).first != WaitResult::kSuccess) {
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
        if (rex::thread::WaitAny(in, 2, false, kBound).first == WaitResult::kSuccess) {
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

void TestGlobalLockPolling() {
  std::printf("[lock] global critical region polling acquire (0168)\n");
  auto& mutex = rex::thread::global_critical_region::mutex();
  {
    auto lock = rex::thread::AcquireGlobalCriticalRegionPolling();
    EXPECT(lock.owns_lock());
    auto nested = rex::thread::AcquireGlobalCriticalRegionPolling();
    EXPECT(nested.owns_lock());
  }

  // Excluded while another thread holds the region, acquired once it is released.
  {
    auto held = Event::CreateManualResetEvent(false);
    auto release = Event::CreateManualResetEvent(false);
    auto acquired = Event::CreateManualResetEvent(false);
    std::thread holder([&] {
      std::unique_lock<std::recursive_mutex> lock(mutex);
      held->Set();
      WaitOk(release.get());
    });
    EXPECT(WaitOk(held.get()));
    std::thread poller([&] {
      auto lock = rex::thread::AcquireGlobalCriticalRegionPolling();
      acquired->Set();
    });
    EXPECT(rex::thread::Wait(acquired.get(), false, 20ms) == WaitResult::kTimeout);
    release->Set();
    EXPECT(WaitOk(acquired.get()));
    holder.join();
    poller.join();
  }

  // Short contended holds: mutual exclusion and progress.
  {
    constexpr unsigned kThreads = 4;
    constexpr int kIterations = 100000;
    int counter = 0;
    std::vector<std::thread> workers;
    Bench bench{"contended AcquireGlobalCriticalRegionPolling"};
    for (unsigned t = 0; t < kThreads; ++t) {
      workers.emplace_back([&] {
        for (int i = 0; i < kIterations; ++i) {
          auto lock = rex::thread::AcquireGlobalCriticalRegionPolling();
          ++counter;
        }
      });
    }
    for (auto& w : workers) {
      w.join();
    }
    bench.Report(uint64_t(kThreads) * kIterations, kThreads);
    EXPECT(counter == int(kThreads) * kIterations);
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

uint32_t MmioRead(void*, void* context, uint32_t addr) {
  auto* regs = static_cast<MmioRegisters*>(context);
  regs->reads.fetch_add(1, std::memory_order_relaxed);
  return 0x11223344u ^ (addr & 0xFFFF);
}

void MmioWrite(void*, void* context, uint32_t addr, uint32_t value) {
  auto* regs = static_cast<MmioRegisters*>(context);
  regs->last_write_addr.store(addr, std::memory_order_relaxed);
  regs->last_write.store(value, std::memory_order_relaxed);
  regs->writes.fetch_add(1, std::memory_order_relaxed);
}

uint32_t ByteSwap32(uint32_t v) {
  return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

void TestMmio() {
  std::printf("[mmio] MMIO dispatch and physical write watches (0125, 0168)\n");
  rex::memory::Memory memory;
  EXPECT(memory.Initialize());

  // MMIO range: host accesses fault into the handler, values are guest big-endian.
  MmioRegisters regs;
  constexpr uint32_t kMmioBase = 0x7FC80000;
  EXPECT(memory.AddVirtualMappedRange(kMmioBase, 0xFFFF0000, 0x0000FFFF, &regs, MmioRead, MmioWrite));
  auto* mmio = memory.TranslateVirtual<volatile uint32_t*>(kMmioBase);
  // A register store is byte-swapped to guest order; immediates are not (the guest code already swapped them).
  volatile uint32_t source = 0xAABBCCDDu;
  const uint32_t value = source;
  mmio[4] = value;
  EXPECT(regs.writes.load() == 1);
  EXPECT(regs.last_write.load() == ByteSwap32(0xAABBCCDDu));
  EXPECT((regs.last_write_addr.load() & 0xFFFF) == 0x10);
  const uint32_t read = mmio[8];
  EXPECT(regs.reads.load() == 1);
  EXPECT(read == ByteSwap32(0x11223344u ^ 0x20u));
  {
    constexpr unsigned kThreads = 4;
    constexpr int kAccesses = 500;
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < kThreads; ++t) {
      threads.emplace_back([&, t] {
        for (int i = 0; i < kAccesses; ++i) {
          mmio[t] = uint32_t(i);
        }
      });
    }
    for (auto& t : threads) {
      t.join();
    }
    EXPECT(regs.writes.load() == 1 + int(kThreads) * kAccesses);
  }

  auto* heap = memory.LookupHeap(0xA0000000);
  EXPECT(heap != nullptr);
  if (!heap) {
    return;
  }
  uint32_t guest = 0;
  EXPECT(heap->Alloc(0x10000, 0x10000,
                     rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                     rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite, false, &guest));
  const uint32_t physical = memory.GetPhysicalAddress(guest);
  EXPECT(physical != UINT32_MAX);
  auto* host = memory.TranslateVirtual<uint8_t*>(guest);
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

  // Write faults keep completing while other threads take short holds of the global critical region.
  std::atomic<bool> stop{false};
  std::vector<std::thread> contenders;
  for (int c = 0; c < 2; ++c) {
    contenders.emplace_back([&] {
      while (!stop.load(std::memory_order_acquire)) {
        auto lock = rex::thread::global_critical_region::AcquireDirect();
        std::this_thread::yield();
      }
    });
  }
  const int before = g_watch_hits.load();
  constexpr int kContended = 100;
  {
    Bench bench{"write-watch fault, contended global lock"};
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

// Scripted host for the production WAIT_REG_MEM loop: the value changes from another thread or after N reads.
struct WaitRegMemHost {
  std::atomic<uint32_t> value{0};
  std::atomic<bool> running{true};
  bool vsync = true;
  Event* progress = nullptr;
  int reads = 0, background = 0, prepares = 0, yields = 0, blocks = 0, syncs = 0, returns = 0;
  int set_after_reads = -1;
  uint32_t set_value = 0;
  int stop_after_reads = -1;

  uint32_t ReadValue() {
    ++reads;
    if (reads == set_after_reads) {
      value = set_value;
    }
    if (reads == stop_after_reads) {
      running = false;
    }
    return value.load();
  }
  void PollBackgroundWork() { ++background; }
  bool Vsync() const { return vsync; }
  void PrepareForWait() { ++prepares; }
  void YieldThread() { ++yields; }
  void Block(uint32_t ms) {
    ++blocks;
    if (progress) {
      rex::thread::Wait(progress, false, std::chrono::milliseconds(ms));
    }
  }
  void SyncMemory() { ++syncs; }
  void ReturnFromWait() { ++returns; }
  bool Running() const { return running.load(); }
};

void TestWaitRegMem() {
  std::printf("[wrm] WAIT_REG_MEM loop (0025, 0146, 0169)\n");
  using rex::graphics::WaitRegMem;
  using rex::graphics::WaitRegMemMatches;

  EXPECT(!WaitRegMemMatches(0, 5, ~0u, 5));
  EXPECT(WaitRegMemMatches(1, 4, ~0u, 5) && !WaitRegMemMatches(1, 5, ~0u, 5));
  EXPECT(WaitRegMemMatches(2, 5, ~0u, 5) && !WaitRegMemMatches(2, 6, ~0u, 5));
  EXPECT(WaitRegMemMatches(3, 5, ~0u, 5) && !WaitRegMemMatches(3, 6, ~0u, 5));
  EXPECT(WaitRegMemMatches(4, 6, ~0u, 5) && !WaitRegMemMatches(4, 5, ~0u, 5));
  EXPECT(WaitRegMemMatches(5, 5, ~0u, 5) && !WaitRegMemMatches(5, 4, ~0u, 5));
  EXPECT(WaitRegMemMatches(6, 6, ~0u, 5) && !WaitRegMemMatches(6, 5, ~0u, 5));
  EXPECT(WaitRegMemMatches(7, 0, 0, 1));
  EXPECT(WaitRegMemMatches(3 | 0x10, 0xABCD0005, 0xFF, 5));
  EXPECT(!WaitRegMemMatches(3, 0xABCD0005, 0xFFFF0000, 5));
  EXPECT(WaitRegMemMatches(6, 0x80000000u, ~0u, 0x7FFFFFFFu));

  {
    WaitRegMemHost host;
    host.value = 5;
    EXPECT(WaitRegMem(host, 3, 5, ~0u, 0x100));
    EXPECT(host.reads == 1 && host.yields == 0 && host.blocks == 0);
  }
  {
    WaitRegMemHost host;
    host.set_after_reads = 4;
    host.set_value = 1;
    EXPECT(WaitRegMem(host, 3, 1, ~0u, 0x10));
    EXPECT(host.reads == 4 && host.yields == 3 && host.prepares == 0 && host.blocks == 0);
  }
  {
    // Long waits poll kWaitRegMemYieldPolls times, then block in bounded slices.
    WaitRegMemHost host;
    host.set_after_reads = int(rex::graphics::kWaitRegMemYieldPolls) + 4;
    host.set_value = 1;
    EXPECT(WaitRegMem(host, 3, 1, ~0u, 0x100));
    EXPECT(host.yields == int(rex::graphics::kWaitRegMemYieldPolls));
    EXPECT(host.blocks == 3);
    EXPECT(host.prepares == host.syncs && host.syncs == host.returns && host.returns == host.reads - 1);
  }
  {
    WaitRegMemHost host;
    host.vsync = false;
    host.set_after_reads = 40;
    host.set_value = 1;
    EXPECT(WaitRegMem(host, 3, 1, ~0u, 0x100));
    EXPECT(host.blocks == 0 && host.yields == 39);
  }
  {
    // Shutdown ends an unsatisfiable wait.
    WaitRegMemHost host;
    host.stop_after_reads = 30;
    EXPECT(!WaitRegMem(host, 3, 1, ~0u, 0x100));
    EXPECT(host.reads == 30);
  }
  {
    // Another thread publishes the value and the progress event wakes the blocked waiter.
    auto progress = Event::CreateAutoResetEvent(false);
    WaitRegMemHost host;
    host.progress = progress.get();
    std::atomic<bool> result{false};
    auto started = std::chrono::steady_clock::now();
    std::thread waiter([&] { result = WaitRegMem(host, 3, 7, ~0u, 0x100); });
    std::thread writer([&] {
      for (int i = 0; i < 20; ++i) {
        std::this_thread::yield();
      }
      host.value = 7;
      progress->Set();
    });
    writer.join();
    waiter.join();
    EXPECT(result.load());
    EXPECT(std::chrono::steady_clock::now() - started < kBound);
  }
  {
    // Shutdown from another thread while the waiter is blocked.
    auto progress = Event::CreateAutoResetEvent(false);
    WaitRegMemHost host;
    host.progress = progress.get();
    std::atomic<int> result{-1};
    std::thread waiter([&] { result = WaitRegMem(host, 3, 7, ~0u, 0x100) ? 1 : 0; });
    host.running = false;
    progress->Set();
    waiter.join();
    EXPECT(result.load() == 0);
  }
}

void TestFenceWait() {
  std::printf("[fence] host GPU fence waits in bounded slices (0170, 0171)\n");
  using rex::graphics::AwaitFence;
  using rex::graphics::FenceSlice;
  using rex::graphics::FenceWait;

  auto fence = Event::CreateManualResetEvent(false);
  auto slice = [&](std::chrono::milliseconds ms) {
    switch (rex::thread::Wait(fence.get(), false, ms)) {
      case WaitResult::kSuccess:
        return FenceSlice::kSignaled;
      case WaitResult::kTimeout:
        return FenceSlice::kTimedOut;
      default:
        return FenceSlice::kFailed;
    }
  };

  fence->Set();
  int slices = 0;
  EXPECT(AwaitFence([&] { ++slices; return slice(1ms); }, [] { return false; }) == FenceWait::kCompleted);
  EXPECT(slices == 1);

  // Pending fence completed by another thread after a few timed-out slices.
  fence->Reset();
  slices = 0;
  std::thread completer([&] {
    std::this_thread::sleep_for(15ms);
    fence->Set();
  });
  EXPECT(AwaitFence([&] { ++slices; return slice(2ms); }, [] { return false; }) == FenceWait::kCompleted);
  completer.join();
  EXPECT(slices >= 1);

  // Device loss observed between slices ends a fence that never completes.
  fence->Reset();
  std::atomic<bool> lost{false};
  slices = 0;
  std::thread loser([&] {
    std::this_thread::sleep_for(10ms);
    lost = true;
  });
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT(AwaitFence([&] { ++slices; return slice(2ms); }, [&] { return lost.load(); }) == FenceWait::kDeviceLost);
  loser.join();
  EXPECT(std::chrono::steady_clock::now() - t0 < kBound);

  // Device lost before the first slice: no wait at all.
  slices = 0;
  EXPECT(AwaitFence([&] { ++slices; return slice(2ms); }, [] { return true; }) == FenceWait::kDeviceLost);
  EXPECT(slices == 0);

  // A failed wait is reported, never treated as completion.
  EXPECT(AwaitFence([] { return FenceSlice::kFailed; }, [] { return false; }) == FenceWait::kFailed);
  int timeouts = 0;
  EXPECT(AwaitFence([&] { return ++timeouts < 5 ? FenceSlice::kTimedOut : FenceSlice::kFailed; },
                    [] { return false; }) == FenceWait::kFailed);
  EXPECT(timeouts == 5);
}

void TestVblank() {
  std::printf("[vblank] vblank schedule (0006, 0147, 0169)\n");
  using namespace rex::graphics;
  constexpr uint64_t kFreq = 10000000;
  constexpr uint64_t kInterval = VblankIntervalTicks(kFreq, 60.0);
  static_assert(kInterval == 166666);
  static_assert(VblankIntervalTicks(kFreq, 0.0) == kFreq);
  static_assert(VblankIntervalTicks(1, 1000.0) == 1);

  auto step = AdvanceVblank(1000 + kInterval - 1, 1000, kInterval);
  EXPECT(!step.fire && step.last_frame_time == 1000);
  step = AdvanceVblank(1000 + kInterval, 1000, kInterval);
  EXPECT(step.fire && step.last_frame_time == 1000 + kInterval);
  step = AdvanceVblank(1000 + kInterval + 5, 1000, kInterval);
  EXPECT(step.fire && step.last_frame_time == 1000 + kInterval);
  // A long stall fires once and drops the backlog.
  step = AdvanceVblank(1000 + 10 * kInterval + 7, 1000, kInterval);
  EXPECT(step.fire && step.last_frame_time == 1000 + 10 * kInterval + 7);

  // Simulated 1 s of host time woken every 4 ms: about 60 vblanks, never more than one per wake.
  uint64_t last = 0;
  int fired = 0;
  for (uint64_t now = 0; now <= kFreq; now += kFreq / 250) {
    const auto wake = AdvanceVblank(now, last, kInterval);
    fired += wake.fire ? 1 : 0;
    last = wake.last_frame_time;
  }
  EXPECT(fired >= 58 && fired <= 61);

  EXPECT(VblankSleepMicros(kInterval, 0, kInterval, kFreq, 1.0) == 0);
  EXPECT(VblankSleepMicros(0, 0, kInterval, kFreq, 1.0) == 16666);
  EXPECT(VblankSleepMicros(0, 0, kInterval, kFreq, 2.0) == 8333);
  EXPECT(VblankSleepMicros(kInterval - 100, 0, kInterval, kFreq, 1.0) == 1000);
  EXPECT(VblankSleepMicros(0, 0, kInterval, kFreq, 0.0) == 100000);
}

}  // namespace

int main() {
  rex::InitLogging();
  TestGuestClock();
  TestTimerQueue();
  TestWaits();
  TestGlobalLockPolling();
  TestMmio();
  TestWaitRegMem();
  TestFenceWait();
  TestVblank();
  g_failures += RunGuestLockTests(g_checks);
  std::printf("%d checks, %d failures\n%s\n", g_checks, g_failures, g_failures ? "FAIL" : "PASS");
  return g_failures ? 1 : 0;
}
