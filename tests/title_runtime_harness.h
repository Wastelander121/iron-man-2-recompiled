#pragma once

// A tool-mode TitleRuntime over an isolated folder, with guest threads that call the real XAM and kernel exports.
// It follows the SDK's own kernel fixture (tests/unit/kernel/kernel_fixture.cpp) without Catch2.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <rex/cli.h>
#include <rex/kernel/export.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>

#include "codegen/tool_runtime.h"
#include "kernel/test_access.h"

namespace title_harness {

inline int g_harness_failures = 0;

inline std::mutex& FailureMutex() {
  static std::mutex mutex;
  return mutex;
}

inline void NoteFailure(const std::string& text) {
  std::lock_guard lock(FailureMutex());
  ++g_harness_failures;
  std::printf("  FAIL %s\n", text.c_str());
}

class Caller {
 public:
  Caller(PPCContext& ctx, uint8_t* base, rex::kernel::TitleRuntime& runtime)
      : ctx_(ctx), base_(base), runtime_(runtime) {}

  uint32_t Kernel(std::string_view name, std::initializer_list<uint64_t> args = {}) {
    return Call(rex::kernel::ExportModule::kXboxkrnl, name, args);
  }

  uint32_t XAM(std::string_view name, std::initializer_list<uint64_t> args = {}) {
    return Call(rex::kernel::ExportModule::kXAM, name, args);
  }

  uint32_t Alloc(uint32_t size) {
    rex::kernel::GuestAddressSpace& memory = rex::kernel::GetAddressSpace(runtime_);
    const uint32_t address = memory.SystemHeapAlloc(size);
    std::memset(memory.TranslateVirtual(address), 0, size);
    return address;
  }

  uint8_t* Host(uint32_t address) const { return rex::kernel::GetAddressSpace(runtime_).TranslateVirtual(address); }

  void Store32(uint32_t address, uint32_t value) {
    uint8_t* p = Host(address);
    p[0] = uint8_t(value >> 24);
    p[1] = uint8_t(value >> 16);
    p[2] = uint8_t(value >> 8);
    p[3] = uint8_t(value);
  }

  void Store64(uint32_t address, uint64_t value) {
    Store32(address, uint32_t(value >> 32));
    Store32(address + 4, uint32_t(value));
  }

  uint32_t Load32(uint32_t address) const {
    const uint8_t* p = Host(address);
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
  }

  uint64_t Load64(uint32_t address) const { return (uint64_t(Load32(address)) << 32) | Load32(address + 4); }

  uint32_t AllocString(std::string_view text) {
    const uint32_t address = Alloc(static_cast<uint32_t>(text.size()) + 1);
    std::memcpy(Host(address), text.data(), text.size());
    return address;
  }

  uint32_t AllocBytes(const void* bytes, uint32_t size) {
    const uint32_t address = Alloc(size + 8);
    std::memcpy(Host(address), bytes, size);
    return address;
  }

  uint32_t AllocQuad(uint64_t value) {
    const uint32_t address = Alloc(8);
    Store64(address, value);
    return address;
  }

  uint32_t AllocAttributes(std::string_view name) {
    const uint32_t text = AllocString(name);
    const uint32_t ansi = Alloc(8);
    Store32(ansi, (uint32_t(name.size()) << 16) | uint32_t(name.size() + 1));
    Store32(ansi + 4, text);
    const uint32_t attributes = Alloc(16);
    Store32(attributes + 4, ansi);
    return attributes;
  }

  uint32_t Spawn(std::function<void(Caller&)> body);

  static inline uint32_t start_thunk = 0;

  rex::kernel::TitleRuntime& GetRuntime() const { return runtime_; }

 private:
  uint32_t Call(rex::kernel::ExportModule module, std::string_view name, std::initializer_list<uint64_t> args) {
    const auto table = rex::kernel::GetExports(module);
    const auto it = std::ranges::find(table, name, &rex::kernel::ExportEntry::name);
    if (it == table.end() || !it->fn) {
      NoteFailure("no export named " + std::string(name));
      return 0xFFFFFFFF;
    }
    return Run(it->fn, args);
  }

  uint32_t Run(::PPCFunc* fn, std::initializer_list<uint64_t> args) {
    PPCRegister* registers[] = {&ctx_.r3, &ctx_.r4, &ctx_.r5, &ctx_.r6, &ctx_.r7, &ctx_.r8, &ctx_.r9, &ctx_.r10};
    const uint64_t saved_r1 = ctx_.r1.u64;
    if (args.size() > 8) {
      ctx_.r1.u64 = Alloc(0x1000) + 0x800;
    }
    size_t index = 0;
    for (const uint64_t value : args) {
      if (index < 8) {
        registers[index]->u64 = value;
      } else {
        Store64(ctx_.r1.u32 + 0x50 + static_cast<uint32_t>((index - 8) * 8), value);
      }
      ++index;
    }
    fn(ctx_, base_);
    ctx_.r1.u64 = saved_r1;
    return ctx_.r3.u32;
  }

  PPCContext& ctx_;
  uint8_t* base_;
  rex::kernel::TitleRuntime& runtime_;
};

namespace detail {

inline std::mutex g_bodies_mutex;
inline std::unordered_map<uint32_t, std::function<void(Caller&)>> g_bodies;
inline uint32_t g_next_body = 1;

inline void StartRoutine(PPCContext& ctx, uint8_t* base) {
  std::function<void(Caller&)> body;
  {
    std::lock_guard lock(g_bodies_mutex);
    auto it = g_bodies.find(ctx.r3.u32);
    body = std::move(it->second);
    g_bodies.erase(it);
  }
  Caller caller(ctx, base, rex::kernel::GetCurrent());
  body(caller);
  ctx.r3.u64 = 0;
}

}  // namespace detail

inline uint32_t Caller::Spawn(std::function<void(Caller&)> body) {
  const uint32_t handle_ptr = Alloc(4);
  uint32_t id;
  {
    std::lock_guard lock(detail::g_bodies_mutex);
    id = detail::g_next_body++;
    detail::g_bodies.emplace(id, std::move(body));
  }
  const uint32_t status = Kernel("ExCreateThread", {handle_ptr, 0x10000, 0, 0, start_thunk, id, 0});
  if (status != 0) {
    NoteFailure("ExCreateThread returned " + std::to_string(status));
    return 0;
  }
  return Load32(handle_ptr);
}

class ToolHost final : public rex::codegen::ToolApp {
 public:
  using ToolApp::ToolApp;
};

// One runtime on `root`: the game folder holds the content, and nothing outside `root` is touched.
class TitleHarness {
 public:
  bool Start(const std::filesystem::path& root) {
    root_ = root;
    game_ = root / "game";
    std::error_code ec;
    std::filesystem::create_directories(game_, ec);
    std::filesystem::create_directories(root / "app", ec);
    app_ = std::make_unique<ToolHost>("save_persistence_tests", root / "app");
    auto opened = app_->Open(game_);
    if (!opened) {
      std::printf("  runtime did not open: %s\n", opened.error().message.c_str());
      return false;
    }
    tool_ = std::make_unique<rex::codegen::ToolRuntime>(std::move(*opened));
    rex::kernel::FunctionDispatcher& dispatcher = rex::kernel::GetFunctionDispatcher(Runtime());
    constexpr uint32_t kCodeBase = 0x8F000000;
    if (!dispatcher.InitializeFunctionTable(kCodeBase, 0x10000, kCodeBase, 0x100000, true)) {
      return false;
    }
    Caller::start_thunk = dispatcher.AllocateThunk(&detail::StartRoutine, 0);
    rex::kernel::StartDPCQueue(Runtime());
    return Caller::start_thunk != 0;
  }

  void Stop() {
    tool_.reset();
    if (app_) {
      app_->Shutdown();
    }
    app_.reset();
  }

  ~TitleHarness() { Stop(); }

  rex::kernel::TitleRuntime& Runtime() { return tool_->GetRuntime(); }
  const std::filesystem::path& Game() const { return game_; }

  // Runs `body` on a guest thread created through ExCreateThread, and waits for it.
  bool RunOnGuestThread(const std::function<void(Caller&)>& body, std::chrono::seconds timeout = std::chrono::seconds(30)) {
    auto done = std::make_shared<std::promise<void>>();
    auto finished = done->get_future();
    auto thrown = std::make_shared<std::exception_ptr>();

    rex::kernel::ThreadState host_state(0, 0, 0, &rex::kernel::GetAddressSpace(Runtime()), &Runtime());
    rex::kernel::ThreadState* previous = rex::kernel::ThreadState::Get();
    rex::kernel::ThreadState::Bind(&host_state);
    uint8_t* base = rex::kernel::GetAddressSpace(Runtime()).GetVirtualMembase();
    Caller main_caller(*host_state.GetContext(), base, Runtime());
    const uint32_t handle = main_caller.Spawn([body, done, thrown](Caller& caller) {
      try {
        body(caller);
      } catch (...) {
        *thrown = std::current_exception();
      }
      done->set_value();
    });
    const bool in_time = handle && finished.wait_for(timeout) == std::future_status::ready;
    if (!in_time) {
      NoteFailure("the guest thread did not finish in time");
    } else {
      main_caller.Kernel("NtClose", {handle});
    }
    rex::kernel::ThreadState::Bind(previous);
    if (in_time && *thrown) {
      std::rethrow_exception(*thrown);
    }
    return in_time;
  }

 private:
  std::filesystem::path root_;
  std::filesystem::path game_;
  std::unique_ptr<ToolHost> app_;
  std::unique_ptr<rex::codegen::ToolRuntime> tool_;
};

}  // namespace title_harness
