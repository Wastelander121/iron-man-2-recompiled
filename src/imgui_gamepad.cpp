#include "imgui_gamepad.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

#include <imgui.h>

#include "controller_glyphs.h"
#include "runtime_sdl.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>
#endif

namespace iron_man_2 {
namespace {

// In the order of kNavButtons.
constexpr ImGuiKey kButtonKeys[] = {
    ImGuiKey_GamepadStart,     ImGuiKey_GamepadBack,      ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight,
    ImGuiKey_GamepadFaceLeft,  ImGuiKey_GamepadFaceUp,    ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
    ImGuiKey_GamepadDpadUp,    ImGuiKey_GamepadDpadDown,
};
constexpr ImGuiKey kStickKeys[] = {
    ImGuiKey_GamepadLStickLeft,
    ImGuiKey_GamepadLStickRight,
    ImGuiKey_GamepadLStickUp,
    ImGuiKey_GamepadLStickDown,
};
static_assert(std::size(kButtonKeys) == ImGuiGamepad::kButtonCount);
static_assert(std::size(kStickKeys) == ImGuiGamepad::kStickCount);

#if defined(_WIN32)

constexpr WORD kXInputMasks[] = {
    XINPUT_GAMEPAD_START,     XINPUT_GAMEPAD_BACK,       XINPUT_GAMEPAD_A,       XINPUT_GAMEPAD_B,
    XINPUT_GAMEPAD_X,         XINPUT_GAMEPAD_Y,          XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_RIGHT,
    XINPUT_GAMEPAD_DPAD_UP,   XINPUT_GAMEPAD_DPAD_DOWN,
};
static_assert(std::size(kXInputMasks) == ImGuiGamepad::kButtonCount);

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

XInputGetStateFn LoadXInput() {
  for (const wchar_t* name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
    if (HMODULE dll = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
      if (FARPROC proc = GetProcAddress(dll, "XInputGetState")) {
        return reinterpret_cast<XInputGetStateFn>(reinterpret_cast<void*>(proc));
      }
    }
  }
  return nullptr;
}

XInputGetStateFn XInput() {
  static const XInputGetStateFn get_state = LoadXInput();
  return get_state;
}

#endif

// XInput and SDL read controllers whichever program is in front.
bool ProgramInForeground() {
#if defined(_WIN32)
  DWORD process = 0;
  const HWND window = GetForegroundWindow();
  return window != nullptr && GetWindowThreadProcessId(window, &process) != 0 && process == GetCurrentProcessId();
#else
  return true;
#endif
}

}  // namespace

float ImGuiGamepad::StickAmount(int value) {
  return NavStickAmount(value);
}

const char* ImGuiGamepad::BackendName(Backend backend) {
  switch (backend) {
    case Backend::kSdl:
      return "SDL (runtime instance)";
    case Backend::kXInput:
      return "XInput (SDL unavailable)";
    case Backend::kNone:
      break;
  }
  return "none";
}

ImGuiGamepad::~ImGuiGamepad() {
  Close();
}

void ImGuiGamepad::Start() {
  started_ = true;
  backend_ = Backend::kNone;
  if (const RuntimeSdl* sdl = GetRuntimeSdl()) {
    auto pads = std::make_unique<SdlPadSet>(*sdl);
    if (pads->Open()) {
      LoadConfiguredControllerDatabaseIntoSdlOnce();
      pads_ = std::move(pads);
      backend_ = Backend::kSdl;
    }
  }
#if defined(_WIN32)
  if (backend_ == Backend::kNone && XInput()) {
    backend_ = Backend::kXInput;
  }
#endif
  static bool logged = false;
  if (!logged) {
    logged = true;
    LogLauncherControllerBackend(BackendName(backend_));
  }
}

void ImGuiGamepad::Close() {
  pads_.reset();
#if defined(_WIN32)
  scan_.Reset();
#endif
  started_ = false;
  backend_ = Backend::kNone;
}

void ImGuiGamepad::Update(ImGuiIO& io, bool focused) {
  // Unfocused, no pad is read at all, so a second instance in the background never polls or navigates.
  if (!focused || !ProgramInForeground()) {
    if (!keys_released_) {
      ReleaseKeys(io);
    }
    return;
  }
  if (!started_) {
    Start();
  }
  // All-false when no pad is connected, which is what releases the keys of a pad that was unplugged.
  NavState input;
  if (!Read(input)) {
    return;
  }
  io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
  for (size_t i = 0; i < kButtonCount; ++i) {
    io.AddKeyEvent(kButtonKeys[i], input.down[i]);
  }
  for (size_t i = 0; i < kStickCount; ++i) {
    io.AddKeyAnalogEvent(kStickKeys[i], input.amount[i] > 0.1f, input.amount[i]);
  }
  keys_released_ = false;
}

void ImGuiGamepad::ReleaseKeys(ImGuiIO& io) {
  for (ImGuiKey key : kButtonKeys) {
    io.AddKeyEvent(key, false);
  }
  for (ImGuiKey key : kStickKeys) {
    io.AddKeyAnalogEvent(key, false, 0.0f);
  }
  keys_released_ = true;
}

void ImGuiGamepad::Release(ImGuiIO& io) {
  ReleaseKeys(io);
  Close();
}

bool ImGuiGamepad::Read(NavState& input) {
  switch (backend_) {
    case Backend::kSdl: {
      if (pads_->Sync()) {
        LogUnmappedSdlJoysticks(*GetRuntimeSdl(), unmapped_);
      }
      bool took_over = false;
      input = pads_->Read(&took_over);
      if (took_over) {
        NoteActiveControllerFamily(pads_->last_family());
      }
      return true;
    }
#if defined(_WIN32)
    case Backend::kXInput:
      return ReadXInput(input);
#endif
    default:
      return false;
  }
}

#if defined(_WIN32)

bool ImGuiGamepad::ReadXInput(NavState& input) {
  const XInputGetStateFn get_state = XInput();
  bool used = false;
  scan_.Poll(ImGui::GetTime(), [&](int slot) {
    XINPUT_STATE state{};
    if (get_state(DWORD(slot), &state) != ERROR_SUCCESS) {
      return false;
    }
    const XINPUT_GAMEPAD& pad = state.Gamepad;
    for (size_t i = 0; i < kButtonCount; ++i) {
      const bool down = (pad.wButtons & kXInputMasks[i]) != 0;
      used = used || down;
      input.down[i] = input.down[i] || down;
    }
    // XInput's Y axis points up.
    const int sticks[kStickCount] = {-pad.sThumbLX, pad.sThumbLX, pad.sThumbLY, -pad.sThumbLY};
    for (size_t i = 0; i < kStickCount; ++i) {
      const float amount = StickAmount(sticks[i]);
      used = used || amount > 0.0f;
      input.amount[i] = std::max(input.amount[i], amount);
    }
    return true;
  });
  if (used) {
    // XInput reports only Xbox-layout pads.
    NoteActiveControllerFamily(ControllerFamily::kXbox);
  }
  return true;
}

#endif

}  // namespace iron_man_2
