// The launcher's controller path on real SDL virtual devices: only the gamepad subsystem (joystick and events)
// starts, so there is no video, audio or window. Linux only: SDL's Windows joystick driver always creates a
// device-notification window. HIDAPI is off and every device but the virtual ones is ignored, so no physical
// controller is opened, lit or vibrated.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "controller_db.h"
#include "controller_glyphs.h"
#include "imgui_gamepad.h"
#include "runtime_sdl.h"
#include "sdl_pads.h"
#include "test_isolation.h"

#if defined(IM2_SDL_DEVICE_TESTS_STANDALONE)
// Built without the ReXGlue runtime: these stand in for controller_db.cpp's logging wrappers only.
namespace iron_man_2 {
std::vector<std::string> g_logged;
ControllerDbLoadResult LoadConfiguredControllerDatabaseIntoSdlOnce() {
  return {};
}
void LogUnmappedSdlJoysticks(const RuntimeSdl& sdl, UnmappedJoystickTracker& tracker) {
  for (const UnmappedJoystick& joystick : ListUnmappedJoysticks(sdl)) {
    if (tracker.FirstSight(joystick.guid)) {
      g_logged.push_back(joystick.name);
    }
  }
}
void LogLauncherControllerBackend(std::string_view backend) {
  g_logged.emplace_back(backend);
}
}  // namespace iron_man_2
#endif

namespace {

using namespace iron_man_2;
namespace fs = std::filesystem;
namespace isolation = iron_man_2::test_isolation;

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

constexpr Uint16 kMicrosoft = 0x045e, kXboxOne = 0x02ea;
constexpr Uint16 kSony = 0x054c, kDualShock4 = 0x09cc, kDualSense = 0x0ce6;
constexpr Uint16 kNintendo = 0x057e, kSwitchPro = 0x2009;
constexpr Uint16 kTestVendor = 0x1234, kTestStick = 0x5678;
constexpr char kAllowed[] = "0x045e/0x02ea,0x054c/0x09cc,0x054c/0x0ce6,0x057e/0x2009,0x1234/0x5678";

int g_rumbles = 0;

struct VirtualPad {
  SDL_JoystickID id = 0;
  SDL_Joystick* joystick = nullptr;

  VirtualPad(const char* name, Uint16 vendor, Uint16 product, SDL_JoystickType type = SDL_JOYSTICK_TYPE_GAMEPAD) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = Uint16(type);
    desc.vendor_id = vendor;
    desc.product_id = product;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = type == SDL_JOYSTICK_TYPE_GAMEPAD ? SDL_GAMEPAD_BUTTON_COUNT : 8;
    desc.name = name;
    desc.Rumble = [](void*, Uint16, Uint16) {
      ++g_rumbles;
      return true;
    };
    id = SDL_AttachVirtualJoystick(&desc);
    joystick = id ? SDL_OpenJoystick(id) : nullptr;
  }
  ~VirtualPad() { Detach(); }
  VirtualPad(const VirtualPad&) = delete;
  VirtualPad& operator=(const VirtualPad&) = delete;

  void Detach() {
    if (joystick) {
      SDL_CloseJoystick(joystick);
      joystick = nullptr;
    }
    if (id) {
      SDL_DetachVirtualJoystick(id);
      id = 0;
    }
  }
  void Press(SDL_GamepadButton button, bool down) { SDL_SetJoystickVirtualButton(joystick, int(button), down); }
  void Axis(SDL_GamepadAxis axis, Sint16 value) { SDL_SetJoystickVirtualAxis(joystick, int(axis), value); }
  std::string Guid() const {
    char text[33] = "";
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), text, int(sizeof(text)));
    return text;
  }
};

size_t IndexOf(SDL_GamepadButton button) {
  return size_t(std::find(kNavButtons.begin(), kNavButtons.end(), button) - kNavButtons.begin());
}

ControllerFamily FamilyOf(SDL_JoystickID id) {
  SDL_Gamepad* pad = SDL_GetGamepadFromID(id);
  const char* name = pad ? SDL_GetGamepadName(pad) : nullptr;
  return pad ? ControllerFamilyFromSdlType(int(SDL_GetGamepadType(pad)), name ? name : "")
             : ControllerFamily::kUnknown;
}

int KeyEvents(const ImGuiContext& ctx, ImGuiKey key, bool* last_down) {
  int count = 0;
  for (const ImGuiInputEvent& event : ctx.InputEventsQueue) {
    if (event.Type == ImGuiInputEventType_Key && event.Key.Key == key) {
      ++count;
      *last_down = event.Key.Down;
    }
  }
  return count;
}

void TestHeadlessStart() {
  const RuntimeSdl* sdl = GetRuntimeSdl();
  EXPECT(sdl != nullptr);
  SdlPadSet pads(*sdl);
  EXPECT(pads.Open());
  EXPECT(SDL_WasInit(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS) ==
         (SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS));
  EXPECT(SDL_WasInit(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_HAPTIC | SDL_INIT_CAMERA) == 0);
  int windows = -1;
  SDL_free(SDL_GetWindows(&windows));
  EXPECT(windows <= 0);
  pads.Close();
  EXPECT(SDL_WasInit(SDL_INIT_GAMEPAD) == 0);
}

// Xbox, DualShock 4, DualSense and a pad SDL maps on its own are all read natively, by position.
void TestNativeControllers() {
  SdlPadSet pads(*GetRuntimeSdl());
  EXPECT(pads.Open());
  VirtualPad xbox("IM2 Xbox One", kMicrosoft, kXboxOne);
  VirtualPad ds4("IM2 DualShock 4", kSony, kDualShock4);
  VirtualPad ds5("IM2 DualSense", kSony, kDualSense);
  VirtualPad pro("IM2 Switch Pro", kNintendo, kSwitchPro);
  EXPECT(xbox.joystick && ds4.joystick && ds5.joystick && pro.joystick);
  EXPECT(pads.Sync());
  EXPECT(pads.size() == 4);
  EXPECT(!pads.Sync());
  EXPECT(FamilyOf(xbox.id) == ControllerFamily::kXbox);
  EXPECT(FamilyOf(ds4.id) == ControllerFamily::kPlayStation);
  EXPECT(FamilyOf(ds5.id) == ControllerFamily::kPlayStation);
  EXPECT(FamilyOf(pro.id) == ControllerFamily::kGeneric);

  for (VirtualPad* pad : {&xbox, &ds4, &ds5, &pro}) {
    for (size_t i = 0; i < kNavButtons.size(); ++i) {
      pad->Press(kNavButtons[i], true);
      pads.Sync();
      bool took_over = false;
      NavState state = pads.Read(&took_over);
      for (size_t j = 0; j < kNavButtons.size(); ++j) {
        EXPECT(state.down[j] == (i == j));
      }
      EXPECT(took_over);
      EXPECT(pads.last_family() == FamilyOf(pad->id));
      pad->Press(kNavButtons[i], false);
      pads.Sync();
      state = pads.Read();
      EXPECT(std::none_of(state.down.begin(), state.down.end(), [](bool down) { return down; }));
    }
  }
  // A PlayStation pad's cross is south, which is the launcher's accept button.
  EXPECT(IndexOf(SDL_GAMEPAD_BUTTON_SOUTH) == 2 && IndexOf(SDL_GAMEPAD_BUTTON_EAST) == 3);
}

// Several pads at once: one key, no alternation between them, and the last pad picked up wins the prompts.
void TestSeveralPads() {
  SdlPadSet pads(*GetRuntimeSdl());
  EXPECT(pads.Open());
  VirtualPad xbox("IM2 Xbox One", kMicrosoft, kXboxOne);
  VirtualPad ds5("IM2 DualSense", kSony, kDualSense);
  pads.Sync();
  EXPECT(pads.size() == 2);

  ds5.Press(SDL_GAMEPAD_BUTTON_SOUTH, true);
  pads.Sync();
  bool took_over = false;
  pads.Read(&took_over);
  EXPECT(took_over && pads.last_family() == ControllerFamily::kPlayStation);
  xbox.Press(SDL_GAMEPAD_BUTTON_SOUTH, true);
  pads.Sync();
  NavState state = pads.Read(&took_over);
  EXPECT(took_over && pads.last_family() == ControllerFamily::kXbox);
  EXPECT(state.down[IndexOf(SDL_GAMEPAD_BUTTON_SOUTH)]);
  for (int frame = 0; frame < 3; ++frame) {
    pads.Sync();
    pads.Read(&took_over);
    EXPECT(!took_over && pads.last_family() == ControllerFamily::kXbox);
  }
  xbox.Press(SDL_GAMEPAD_BUTTON_SOUTH, false);
  pads.Sync();
  state = pads.Read(&took_over);
  EXPECT(!took_over && state.down[IndexOf(SDL_GAMEPAD_BUTTON_SOUTH)]);
  EXPECT(pads.last_family() == ControllerFamily::kXbox);
  ds5.Press(SDL_GAMEPAD_BUTTON_SOUTH, false);

  // Through ImGui, two pads holding the same button are one key press.
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  {
    ImGuiGamepad gamepad;
    xbox.Press(SDL_GAMEPAD_BUTTON_EAST, true);
    ds5.Press(SDL_GAMEPAD_BUTTON_EAST, true);
    gamepad.Update(io, true);
    EXPECT(gamepad.backend() == ImGuiGamepad::Backend::kSdl);
    bool down = false;
    EXPECT(KeyEvents(*ctx, ImGuiKey_GamepadFaceRight, &down) == 1 && down);
    EXPECT(KeyEvents(*ctx, ImGuiKey_GamepadFaceDown, &down) == 0);
    gamepad.Release(io);
    xbox.Press(SDL_GAMEPAD_BUTTON_EAST, false);
    ds5.Press(SDL_GAMEPAD_BUTTON_EAST, false);
  }
  ImGui::DestroyContext(ctx);
}

// A pad unplugged with a button held leaves nothing pressed; plugged back it is a new device holding nothing.
void TestHotplug() {
  SdlPadSet pads(*GetRuntimeSdl());
  EXPECT(pads.Open());
  VirtualPad xbox("IM2 Xbox One", kMicrosoft, kXboxOne);
  auto ds5 = std::make_unique<VirtualPad>("IM2 DualSense", kSony, kDualSense);
  pads.Sync();
  EXPECT(pads.size() == 2);
  ds5->Press(SDL_GAMEPAD_BUTTON_EAST, true);
  xbox.Axis(SDL_GAMEPAD_AXIS_LEFTX, 32767);
  pads.Sync();
  NavState state = pads.Read();
  EXPECT(state.down[IndexOf(SDL_GAMEPAD_BUTTON_EAST)] && state.amount[1] == 1.0f);

  const SDL_JoystickID old_id = ds5->id;
  ds5.reset();
  EXPECT(pads.Sync());
  EXPECT(pads.size() == 1);
  state = pads.Read();
  EXPECT(!state.down[IndexOf(SDL_GAMEPAD_BUTTON_EAST)] && state.amount[1] == 1.0f);

  ds5 = std::make_unique<VirtualPad>("IM2 DualSense", kSony, kDualSense);
  EXPECT(ds5->id != old_id);
  // While the game runs its input driver flushes the controller events; the connected set still decides.
  SDL_FlushEvents(SDL_EVENT_JOYSTICK_AXIS_MOTION, SDL_EVENT_FINGER_DOWN - 1);
  EXPECT(pads.Sync());
  EXPECT(pads.size() == 2);
  state = pads.Read();
  EXPECT(!state.down[IndexOf(SDL_GAMEPAD_BUTTON_EAST)]);

  xbox.Detach();
  ds5->Detach();
  EXPECT(pads.Sync());
  EXPECT(pads.size() == 0);
  state = pads.Read();
  EXPECT(state.amount[1] == 0.0f);
}

void TestDeadZones() {
  SdlPadSet pads(*GetRuntimeSdl());
  EXPECT(pads.Open());
  VirtualPad ds4("IM2 DualShock 4", kSony, kDualShock4);
  pads.Sync();
  const auto read_with = [&](SDL_GamepadAxis axis, Sint16 value) {
    ds4.Axis(axis, value);
    pads.Sync();
    NavState state = pads.Read();
    ds4.Axis(axis, 0);
    return state;
  };
  NavState state = read_with(SDL_GAMEPAD_AXIS_LEFTX, 7000);
  EXPECT(state.amount[0] == 0.0f && state.amount[1] == 0.0f);
  state = read_with(SDL_GAMEPAD_AXIS_LEFTX, 20000);
  EXPECT(state.amount[0] == 0.0f && state.amount[1] > 0.4f && state.amount[1] < 0.6f);
  state = read_with(SDL_GAMEPAD_AXIS_LEFTX, -32768);
  EXPECT(state.amount[0] == 1.0f && state.amount[1] == 0.0f);
  state = read_with(SDL_GAMEPAD_AXIS_LEFTY, -20000);
  EXPECT(state.amount[2] > 0.4f && state.amount[3] == 0.0f);
  state = read_with(SDL_GAMEPAD_AXIS_LEFTY, 32767);
  EXPECT(state.amount[2] == 0.0f && state.amount[3] == 1.0f);
  // Stick drift inside the dead zone neither navigates nor takes over the prompts.
  bool took_over = true;
  ds4.Axis(SDL_GAMEPAD_AXIS_LEFTX, 6000);
  pads.Sync();
  pads.Read(&took_over);
  EXPECT(!took_over);
  ds4.Axis(SDL_GAMEPAD_AXIS_LEFTX, 0);
  EXPECT(NavStickAmount(7849) == 0.0f && NavStickAmount(32767) == 1.0f);
}

// An unmapped joystick is reported once, a gamecontrollerdb.txt line makes it a gamepad without a restart of the
// launcher's pads, and SDL_GAMECONTROLLERCONFIG still outranks any file.
void TestMappings() {
  isolation::TestSandbox sandbox;
  const fs::path folder = sandbox.NewDir("im2_sdl_mappings");
  const fs::path db = folder / "gamecontrollerdb.txt";
  const RuntimeSdl& sdl = *GetRuntimeSdl();

  std::string hint_guid;
  {
    SdlPadSet pads(sdl);
    EXPECT(pads.Open());
    VirtualPad stick("IM2 Arcade Stick", kTestVendor, kTestStick, SDL_JOYSTICK_TYPE_UNKNOWN);
    EXPECT(stick.joystick != nullptr);
    pads.Sync();
    EXPECT(pads.size() == 0 && !SDL_IsGamepad(stick.id));
    const auto unmapped = ListUnmappedJoysticks(sdl);
    const auto it = std::find_if(unmapped.begin(), unmapped.end(),
                                 [&](const UnmappedJoystick& j) { return j.guid == stick.Guid(); });
    EXPECT(it != unmapped.end() && it->name == "IM2 Arcade Stick" && it->vendor == kTestVendor &&
           it->product == kTestStick);
    UnmappedJoystickTracker tracker;
    EXPECT(tracker.FirstSight(stick.Guid()) && !tracker.FirstSight(stick.Guid()));

    const std::string line = stick.Guid() +
                             ",IM2 Mapped Stick,a:b0,b:b1,x:b2,y:b3,back:b6,start:b7,leftx:a0,lefty:a1,platform:Linux,\n";
    EXPECT(sandbox.Write(db, "# test\n" + line));
    std::string error;
    EXPECT(LoadGamepadMappings(sdl, db.string().c_str(), &error) == 1);
    EXPECT(SDL_IsGamepad(stick.id));
    EXPECT(pads.Sync() && pads.size() == 1);
    SDL_Gamepad* pad = SDL_GetGamepadFromID(stick.id);
    EXPECT(pad && std::string_view(SDL_GetGamepadName(pad)) == "IM2 Mapped Stick");
    stick.Press(SDL_GamepadButton(0), true);
    pads.Sync();
    EXPECT(pads.Read().down[IndexOf(SDL_GAMEPAD_BUTTON_SOUTH)]);
    // The runtime's driver loads the same file again: nothing changes.
    EXPECT(LoadGamepadMappings(sdl, db.string().c_str(), &error) == 0);
    const auto still_unmapped = ListUnmappedJoysticks(sdl);
    EXPECT(std::none_of(still_unmapped.begin(), still_unmapped.end(),
                        [&](const UnmappedJoystick& j) { return j.guid == stick.Guid(); }));
    EXPECT(LoadGamepadMappings(sdl, (folder / "absent.txt").string().c_str(), &error) < 0 && !error.empty());
    hint_guid = stick.Guid();
  }
  EXPECT(SDL_WasInit(SDL_INIT_JOYSTICK) == 0);

  // SDL reads SDL_GAMECONTROLLERCONFIG when the subsystem starts.
  const std::string hint = hint_guid + ",IM2 Hint Stick,a:b1,b:b0,platform:Linux,";
  EXPECT(SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG, hint.c_str()));
  {
    SdlPadSet pads(sdl);
    EXPECT(pads.Open());
    VirtualPad stick("IM2 Arcade Stick", kTestVendor, kTestStick, SDL_JOYSTICK_TYPE_UNKNOWN);
    EXPECT(stick.Guid() == hint_guid);
    std::string error;
    EXPECT(LoadGamepadMappings(sdl, db.string().c_str(), &error) >= 0);
    pads.Sync();
    SDL_Gamepad* pad = SDL_GetGamepadFromID(stick.id);
    EXPECT(pad && std::string_view(SDL_GetGamepadName(pad)) == "IM2 Hint Stick");
  }
  SDL_ResetHint(SDL_HINT_GAMECONTROLLERCONFIG);
  EXPECT(sandbox.CleanupAll());
}

// Unfocused, the launcher opens nothing and queues nothing; focused, it navigates; closed, it lets every key and
// handle go. It never vibrates a controller.
void TestLauncherFocus() {
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  VirtualPad* ds5 = nullptr;
  {
    EXPECT(SDL_InitSubSystem(SDL_INIT_JOYSTICK));
    VirtualPad pad("IM2 DualSense", kSony, kDualSense);
    ds5 = &pad;
    ds5->Press(SDL_GAMEPAD_BUTTON_SOUTH, true);
    ImGuiGamepad gamepad;
    gamepad.Update(io, false);
    EXPECT(ctx->InputEventsQueue.Size == 0);
    EXPECT(gamepad.backend() == ImGuiGamepad::Backend::kNone);
    EXPECT(SDL_GetGamepadFromID(ds5->id) == nullptr);

    SetButtonPromptPreference(ButtonPromptPreference::kAuto);
    NoteActiveControllerFamily(ControllerFamily::kXbox);
    gamepad.Update(io, true);
    EXPECT(gamepad.backend() == ImGuiGamepad::Backend::kSdl);
    bool down = false;
    EXPECT(KeyEvents(*ctx, ImGuiKey_GamepadFaceDown, &down) == 1 && down);
    EXPECT(SDL_GetGamepadFromID(ds5->id) != nullptr);
    EXPECT(CurrentButtonPromptStyle() == ButtonPromptStyle::kPlayStation);
    SetButtonPromptPreference(ButtonPromptPreference::kXbox);
    EXPECT(CurrentButtonPromptStyle() == ButtonPromptStyle::kXbox);
    SetButtonPromptPreference(ButtonPromptPreference::kAuto);

    gamepad.Update(io, false);
    EXPECT(KeyEvents(*ctx, ImGuiKey_GamepadFaceDown, &down) == 2 && !down);
    gamepad.Update(io, true);
    gamepad.Release(io);
    EXPECT(KeyEvents(*ctx, ImGuiKey_GamepadFaceDown, &down) >= 3 && !down);
    EXPECT(SDL_GetGamepadFromID(ds5->id) == nullptr);
    EXPECT(SDL_WasInit(SDL_INIT_GAMEPAD) == 0);
    ds5->Press(SDL_GAMEPAD_BUTTON_SOUTH, false);
  }
  SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
  ImGui::DestroyContext(ctx);
  EXPECT(g_rumbles == 0);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
  SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, kAllowed);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"gamepad subsystem only: no video, audio or window", TestHeadlessStart},
                          {"Xbox, DualShock 4, DualSense and SDL-mapped pads, by position", TestNativeControllers},
                          {"several pads: one key, no alternation, last used wins", TestSeveralPads},
                          {"hotplug, disconnect with a button held, reconnect, flushed events", TestHotplug},
                          {"stick dead zones and drift", TestDeadZones},
                          {"unmapped devices, gamecontrollerdb.txt and SDL_GAMECONTROLLERCONFIG precedence", TestMappings},
                          {"launcher focus, navigation, prompts, release and no rumble", TestLauncherFocus}};
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run();
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
  EXPECT(SDL_WasInit(0) == 0);
  SDL_Quit();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
