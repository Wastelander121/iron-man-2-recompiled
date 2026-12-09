// The SDK's input system and SDL3 input driver, compiled from the patched source, against stand-ins for SDL and for the
// window's UI thread: no window, device, audio or SDL subsystem is opened. IM2_EXPECT_DEADLOCK builds the same scenario
// against the driver without patch 0207, which has to stop.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include <rex/hid/pad.h>
#include <rex/logging/logger.h>
#include <rex/settings_registry.h>
#include <rex/ui_thread.h>

#include "base/driver_context.h"
#include "hid/input_system.h"
#include "hid/sdl3/sdl3_input_driver.h"

namespace {

using namespace std::chrono_literals;

constexpr auto kStuck = 5s;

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

class Signal {
 public:
  void Set() {
    {
      std::lock_guard lock(mutex_);
      set_ = true;
    }
    changed_.notify_all();
  }
  bool Wait(std::chrono::milliseconds limit = kStuck) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, limit, [this] { return set_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool set_ = false;
};

// Stuck threads cannot be joined, so the process ends here.
[[noreturn]] void Stuck(const char* what) {
#if defined(IM2_EXPECT_DEADLOCK)
  std::printf("PASS the unpatched driver deadlocks: %s did not finish in 5 s\n", what);
  std::_Exit(0);
#else
  std::printf("FAIL deadlock: %s did not finish in 5 s\n", what);
  std::_Exit(1);
#endif
}

void Within(Signal& signal, const char* what) {
  if (!signal.Wait()) {
    Stuck(what);
  }
}

// The window's UI thread: runs posted work in order, as rex::ui::UISystem does between frames.
class UiThread final : public rex::IUIThread {
 public:
  UiThread() : thread_([this] { Run(); }) {}
  ~UiThread() {
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    changed_.notify_all();
    thread_.join();
  }

  bool IsUIThread() const override { return std::this_thread::get_id() == thread_.get_id(); }

  void PostTask(rex::MoveOnlyFunction<void()> fn) override {
    Signal* notify = nullptr;
    {
      std::lock_guard lock(mutex_);
      tasks_.push_back(std::move(fn));
      if (!IsUIThread()) {
        notify = std::exchange(on_request_, nullptr);
        ++requests_;
      }
    }
    changed_.notify_all();
    if (notify) {
      notify->Set();
    }
  }

  bool RunSynchronous(rex::MoveOnlyFunction<void()> fn) override {
    if (IsUIThread()) {
      fn();
      return true;
    }
    auto done = std::make_shared<Signal>();
    PostTask([done, fn = std::move(fn)]() mutable {
      fn();
      done->Set();
    });
    while (!done->Wait(100ms)) {
    }
    return true;
  }

  // The next work another thread asks of the UI thread sets `signal`.
  void NotifyNextRequest(Signal& signal) {
    std::lock_guard lock(mutex_);
    on_request_ = &signal;
  }

  int requests() {
    std::lock_guard lock(mutex_);
    return requests_;
  }

  // Runs `fn` after everything already queued.
  void Call(std::function<void()> fn, const char* what) {
    auto done = std::make_shared<Signal>();
    PostTask([done, fn = std::move(fn)] {
      fn();
      done->Set();
    });
    Within(*done, what);
  }

  void Drain() {
    Call([] {}, "draining the UI queue");
  }

 private:
  void Run() {
    std::unique_lock lock(mutex_);
    for (;;) {
      changed_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
      if (tasks_.empty()) {
        return;
      }
      rex::MoveOnlyFunction<void()> task = std::move(tasks_.front());
      tasks_.pop_front();
      lock.unlock();
      task();
      lock.lock();
    }
  }

  std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<rex::MoveOnlyFunction<void()>> tasks_;
  Signal* on_request_ = nullptr;
  int requests_ = 0;
  bool stopping_ = false;
  std::thread thread_;
};

struct FakePad {
  SDL_JoystickID id = 0;
  std::atomic<int> player_index{-1};
};

struct FakeSdl {
  std::mutex mutex;
  SDL_EventFilter watch = nullptr;
  void* watch_data = nullptr;
  std::vector<SDL_Event> queued;
  std::map<SDL_JoystickID, std::unique_ptr<FakePad>> pads;
  SDL_JoystickID next_id = 1;
  const UiThread* ui = nullptr;
  std::atomic<int> pumps{0};
  std::atomic<int> off_thread_pumps{0};
  std::atomic<int> pumps_after_quit{0};
  std::atomic<bool> events_up{false};

  void Queue(Uint32 type, SDL_JoystickID which, Uint8 button = 0, bool down = false) {
    SDL_Event event{};
    event.type = type;
    if (type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
      event.gbutton.which = which;
      event.gbutton.button = button;
      event.gbutton.down = down;
    } else {
      event.gdevice.which = which;
    }
    std::lock_guard lock(mutex);
    queued.push_back(event);
  }

  SDL_JoystickID Plug() {
    SDL_JoystickID id = 0;
    {
      std::lock_guard lock(mutex);
      id = next_id++;
      auto pad = std::make_unique<FakePad>();
      pad->id = id;
      pads[id] = std::move(pad);
    }
    Queue(SDL_EVENT_GAMEPAD_ADDED, id);
    return id;
  }
  void Unplug(SDL_JoystickID id) { Queue(SDL_EVENT_GAMEPAD_REMOVED, id); }
  void Press(SDL_JoystickID id, bool down) {
    Queue(down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP, id, SDL_GAMEPAD_BUTTON_SOUTH, down);
  }
};

FakeSdl g_sdl;

FakePad* PadOf(SDL_Gamepad* gamepad) { return reinterpret_cast<FakePad*>(gamepad); }

}  // namespace

extern "C" {

bool SDL_SetHint(const char*, const char*) { return true; }
bool SDL_InitSubSystem(SDL_InitFlags flags) {
  if (flags & SDL_INIT_EVENTS) {
    g_sdl.events_up = true;
  }
  return true;
}
void SDL_QuitSubSystem(SDL_InitFlags flags) {
  if (flags & SDL_INIT_EVENTS) {
    g_sdl.events_up = false;
  }
}
bool SDL_AddEventWatch(SDL_EventFilter filter, void* userdata) {
  std::lock_guard lock(g_sdl.mutex);
  g_sdl.watch = filter;
  g_sdl.watch_data = userdata;
  return true;
}
void SDL_RemoveEventWatch(SDL_EventFilter, void*) {
  std::lock_guard lock(g_sdl.mutex);
  g_sdl.watch = nullptr;
  g_sdl.watch_data = nullptr;
}
void SDL_PumpEvents(void) {
  ++g_sdl.pumps;
  if (!g_sdl.ui || !g_sdl.ui->IsUIThread()) {
    ++g_sdl.off_thread_pumps;
  }
  if (!g_sdl.events_up) {
    ++g_sdl.pumps_after_quit;
    return;
  }
  std::vector<SDL_Event> events;
  SDL_EventFilter watch = nullptr;
  void* data = nullptr;
  {
    std::lock_guard lock(g_sdl.mutex);
    events.swap(g_sdl.queued);
    watch = g_sdl.watch;
    data = g_sdl.watch_data;
  }
  for (SDL_Event& event : events) {
    if (watch) {
      watch(data, &event);
    }
  }
}
void SDL_FlushEvents(Uint32, Uint32) {}
int SDL_AddGamepadMappingsFromFile(const char*) { return 0; }
const char* SDL_GetError(void) { return ""; }

SDL_Gamepad* SDL_OpenGamepad(SDL_JoystickID id) {
  std::lock_guard lock(g_sdl.mutex);
  const auto found = g_sdl.pads.find(id);
  return found == g_sdl.pads.end() ? nullptr : reinterpret_cast<SDL_Gamepad*>(found->second.get());
}
void SDL_CloseGamepad(SDL_Gamepad*) {}
SDL_Joystick* SDL_GetGamepadJoystick(SDL_Gamepad* gamepad) { return reinterpret_cast<SDL_Joystick*>(gamepad); }
SDL_JoystickID SDL_GetJoystickID(SDL_Joystick* joystick) { return reinterpret_cast<FakePad*>(joystick)->id; }
SDL_JoystickType SDL_GetJoystickType(SDL_Joystick*) { return SDL_JOYSTICK_TYPE_GAMEPAD; }
const char* SDL_GetGamepadName(SDL_Gamepad*) { return "Test pad"; }
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad*) { return SDL_GAMEPAD_TYPE_XBOXONE; }
Uint16 SDL_GetGamepadVendor(SDL_Gamepad*) { return 0x1234; }
Uint16 SDL_GetGamepadProduct(SDL_Gamepad*) { return 0x5678; }
const char* SDL_GetGamepadSerial(SDL_Gamepad*) { return nullptr; }
const char* SDL_GetGamepadPath(SDL_Gamepad*) { return nullptr; }
int SDL_GetGamepadPlayerIndex(SDL_Gamepad* gamepad) { return PadOf(gamepad)->player_index; }
bool SDL_SetGamepadPlayerIndex(SDL_Gamepad* gamepad, int index) {
  PadOf(gamepad)->player_index = index;
  return true;
}
bool SDL_RumbleGamepad(SDL_Gamepad*, Uint16, Uint16, Uint32) { return true; }
bool SDL_GamepadHasButton(SDL_Gamepad*, SDL_GamepadButton) { return true; }
SDL_JoystickConnectionState SDL_GetJoystickConnectionState(SDL_Joystick*) { return SDL_JOYSTICK_CONNECTION_WIRED; }
SDL_PowerState SDL_GetJoystickPowerInfo(SDL_Joystick*, int*) { return SDL_POWERSTATE_NO_BATTERY; }
bool SDL_IsGamepad(SDL_JoystickID) { return true; }
const char* SDL_GetJoystickNameForID(SDL_JoystickID) { return "Test pad"; }
Uint16 SDL_GetJoystickVendorForID(SDL_JoystickID) { return 0x1234; }
Uint16 SDL_GetJoystickProductForID(SDL_JoystickID) { return 0x5678; }
SDL_GUID SDL_GetJoystickGUIDForID(SDL_JoystickID) { return SDL_GUID{}; }
void SDL_GUIDToString(SDL_GUID, char* text, int size) {
  if (size > 0) {
    text[0] = '\0';
  }
}

}  // extern "C"

namespace {

// One input system over one SDL3 driver, served by its own UI thread through the SDK's driver context.
struct Rig {
  UiThread ui;
  rex::AppDriverContext context{REX_SETTINGS(), REX_LOGGER()};
  std::unique_ptr<rex::hid::sdl3::SDL3InputDriver> driver = std::make_unique<rex::hid::sdl3::SDL3InputDriver>();
  rex::hid::InputSystem input;
  bool running = false;

  Rig() {
    g_sdl.ui = &ui;
    context.SetUI(&ui);
    EXPECT(driver->Initialize(context).has_value());
    rex::hid::IInputDriver* const drivers[] = {driver.get()};
    EXPECT(input.Start(drivers).has_value());
    running = true;
    ui.Drain();
  }
  ~Rig() {
    Shutdown();
    g_sdl.ui = nullptr;
  }
  void Shutdown() {
    if (!std::exchange(running, false)) {
      return;
    }
    input.Stop();
    driver->Shutdown();
    ui.Drain();
  }

  // The title asks, the queued pump runs, the title asks again.
  rex::u16 Buttons() {
    (void)input.GetState(0);
    ui.Drain();
    const auto reading = input.GetState(0);
    return reading ? reading->state.buttons : 0;
  }
  bool HasPad() {
    (void)input.GetState(0);
    ui.Drain();
    return input.GetPadInfo(0).has_value();
  }
};

struct TitleCall {
  const char* name;
  std::function<void(rex::hid::InputSystem&)> call;
};

std::vector<TitleCall> TitleCalls() {
  return {
      {"GetKeystroke", [](auto& input) { (void)input.GetKeystroke(0, rex::hid::KeystrokeSource::kPad); }},
      {"GetState", [](auto& input) { (void)input.GetState(0); }},
      {"TakePadPresses", [](auto& input) { (void)input.TakePadPresses(0); }},
      {"GetCapabilities", [](auto& input) { (void)input.GetCapabilities(0); }},
      {"SetVibration", [](auto& input) { (void)input.SetVibration(0, rex::hid::PadVibration{100, 100}); }},
      {"GetPadInfo", [](auto& input) { (void)input.GetPadInfo(0); }},
  };
}

// The hang report's order: the UI thread is inside a focus event, the title thread takes the input lock and asks the UI
// thread for a pump, then the UI thread releases the UI block, and the present thread waits to draw its overlays.
void ReleaseBlockDuring(const TitleCall& title) {
  Rig rig;
  const SDL_JoystickID pad = g_sdl.Plug();
  EXPECT(rig.HasPad());
  rig.ui.Call([&] { rig.input.AcquireUIBlock(); }, "AcquireUIBlock");
  rig.ui.Drain();

  Signal ui_busy;
  Signal title_asked;
  Signal released;
  Signal title_done;
  Signal overlays_drawn;
  rig.ui.PostTask([&] {
    ui_busy.Set();
    title_asked.Wait();
    rig.input.ReleaseUIBlock();
    released.Set();
  });
  Within(ui_busy, "the UI event");
  rig.ui.NotifyNextRequest(title_asked);
  std::thread guest([&] {
    title.call(rig.input);
    title_asked.Set();
    title_done.Set();
  });
  Within(title_asked, title.name);
  std::thread present([&] {
    (void)rig.ui.RunSynchronous([&] { (void)rig.input.GetState(0); });
    overlays_drawn.Set();
  });
  Within(released, "ReleaseUIBlock on the UI thread");
  Within(title_done, title.name);
  Within(overlays_drawn, "the present thread's overlay draw");
  guest.join();
  present.join();
  g_sdl.Unplug(pad);
}

void TestLockOrder() {
  for (const TitleCall& title : TitleCalls()) {
    ReleaseBlockDuring(title);
  }
  EXPECT(g_sdl.off_thread_pumps == 0);
}

#if !defined(IM2_EXPECT_DEADLOCK)

// Title calls never wait for the UI thread, and a busy UI thread holds at most one queued pump.
void TestPumpDoesNotWait() {
  Rig rig;
  Signal ui_busy;
  Signal let_go;
  rig.ui.PostTask([&] {
    ui_busy.Set();
    let_go.Wait();
  });
  Within(ui_busy, "the busy UI task");
  const int requests = rig.ui.requests();
  Signal done;
  std::thread guest([&] {
    for (int i = 0; i < 100; ++i) {
      for (const TitleCall& title : TitleCalls()) {
        title.call(rig.input);
      }
    }
    done.Set();
  });
  Within(done, "title calls while the UI thread is busy");
  guest.join();
  EXPECT(rig.ui.requests() == requests + 1);
  let_go.Set();
  rig.ui.Drain();
  (void)rig.input.GetState(0);
  EXPECT(rig.ui.requests() >= requests + 2);
}

void TestHotplugAndFocus() {
  Rig rig;
  std::atomic<int> connects{0};
  std::atomic<int> disconnects{0};
  auto watch = rig.input.OnConnectionChange([&](rex::u32 user, bool connected) {
    if (user == 0) {
      ++(connected ? connects : disconnects);
    }
  });
  const SDL_JoystickID pad = g_sdl.Plug();
  EXPECT(rig.HasPad());
  g_sdl.Press(pad, true);
  EXPECT((rig.Buttons() & rex::hid::kPadA) != 0);

  // Focus lost: the host blocks the title, which reads a neutral pad.
  rig.ui.Call([&] {
    rex::InputEvent lost{};
    lost.type = rex::InputEvent::Type::kFocusLost;
    rig.input.OnInputEvent(lost);
    rig.input.AcquireUIBlock();
  }, "focus lost");
  EXPECT(rig.Buttons() == 0);
  rig.ui.Call([&] {
    rex::InputEvent gained{};
    gained.type = rex::InputEvent::Type::kFocusGained;
    rig.input.OnInputEvent(gained);
    rig.input.ReleaseUIBlock();
  }, "focus gained");
  EXPECT(rig.Buttons() == 0);  // held through the block, so it stays consumed until released
  g_sdl.Press(pad, false);
  EXPECT(rig.Buttons() == 0);
  g_sdl.Press(pad, true);
  EXPECT((rig.Buttons() & rex::hid::kPadA) != 0);

  g_sdl.Unplug(pad);
  EXPECT(!rig.HasPad());
  const SDL_JoystickID again = g_sdl.Plug();
  EXPECT(rig.HasPad());
  EXPECT(rig.Buttons() == 0);
  g_sdl.Unplug(again);
  (void)rig.Buttons();
  EXPECT(connects >= 1);
}

void TestConcurrentLoad() {
  Rig rig;
  std::atomic<int> finished{0};
  Signal all_done;
  const auto finish = [&] {
    if (++finished == 4) {
      all_done.Set();
    }
  };
  std::vector<std::thread> threads;
  for (int worker = 0; worker < 3; ++worker) {
    threads.emplace_back([&, worker] {
      const std::vector<TitleCall> calls = TitleCalls();
      for (int i = 0; i < 1500; ++i) {
        calls[size_t(i + worker) % calls.size()].call(rig.input);
      }
      finish();
    });
  }
  // Overlays opening and closing from the present thread.
  threads.emplace_back([&] {
    for (int i = 0; i < 200; ++i) {
      (void)rig.ui.RunSynchronous([&] {
        rig.input.AcquireUIBlock();
        (void)rig.input.GetState(0);
        rig.input.ReleaseUIBlock();
      });
    }
    finish();
  });
  for (int i = 0; i < 200; ++i) {
    const SDL_JoystickID pad = g_sdl.Plug();
    rig.ui.PostTask([&] {
      rig.input.AcquireUIBlock();
      rig.input.ReleaseUIBlock();
    });
    g_sdl.Unplug(pad);
  }
  if (!all_done.Wait(20s)) {
    Stuck("the concurrent load");
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  EXPECT(g_sdl.off_thread_pumps == 0);
}

void TestShutdown() {
  for (int round = 0; round < 20; ++round) {
    Rig rig;
    std::atomic<bool> stop{false};
    Signal polling;
    std::thread guest([&] {
      while (!stop) {
        (void)rig.input.GetState(0);
        polling.Set();
        std::this_thread::yield();
      }
    });
    Within(polling, "the polling title thread");
    // The app stops the input system before its drivers, with title threads still polling.
    rig.input.Stop();
    stop = true;
    guest.join();
    rig.Shutdown();
  }

  // A pump still queued when the driver goes away does nothing.
  Rig rig;
  Signal ui_busy;
  Signal let_go;
  rig.ui.PostTask([&] {
    ui_busy.Set();
    let_go.Wait();
  });
  Within(ui_busy, "the busy UI task");
  (void)rig.input.GetState(0);
  rig.input.Stop();
  Signal shut_down;
  std::thread closer([&] {
    rig.driver->Shutdown();
    rig.driver.reset();
    shut_down.Set();
  });
  const int pumps = g_sdl.pumps;
  let_go.Set();
  Within(shut_down, "the driver shutdown");
  closer.join();
  rig.ui.Drain();
  rig.running = false;
  EXPECT(g_sdl.pumps_after_quit == 0);
  EXPECT(g_sdl.pumps <= pumps + 1);
}

#endif

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {
      {"focus release while a title thread is inside the input system", TestLockOrder},
#if !defined(IM2_EXPECT_DEADLOCK)
      {"title calls do not wait for the UI thread", TestPumpDoesNotWait},
      {"hotplug, focus changes and the UI block", TestHotplugAndFocus},
      {"title threads, overlays, focus and hotplug together", TestConcurrentLoad},
      {"shutdown with title threads polling and a pump queued", TestShutdown},
#endif
  };
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run();
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
#if defined(IM2_EXPECT_DEADLOCK)
  std::printf("FAIL the unpatched driver did not deadlock\n");
  return 1;
#else
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
#endif
}
