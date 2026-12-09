// Controls, keyboard, mouse and cursor: keyboard remapping and its persistence, button prompts, the cursor and
// focus rules, the optional gamecontrollerdb.txt, the launcher gamepad's key release, and the real ReXGlue
// InputSystem with a scripted driver. Headless: no window, no SDL subsystem, no physical device, no rumble.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "settings_fixture.h"

#include "controller_db.h"
#include "controller_glyphs.h"
#include "cursor_input.h"
#include "imgui_gamepad.h"
#include "input_focus.h"
#include "keybinds.h"
#include "overlay_rules.h"
#include "pad_slot_scan.h"
#include "runtime_sdl.h"
#include "test_isolation.h"

namespace {

using namespace iron_man_2;
namespace isolation = iron_man_2::test_isolation;
namespace fs = std::filesystem;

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

std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

bool Has(const std::string& text, std::string_view needle) { return text.find(needle) != std::string::npos; }

#if defined(_WIN32)
constexpr char kSdlPlatform[] = "platform:Windows,";
#else
constexpr char kSdlPlatform[] = "platform:Linux,";
#endif

bool RemoveOwned(const isolation::TestSandbox& sandbox, const fs::path& path) {
  if (!sandbox.Owns(path)) {
    return false;
  }
  std::error_code ec;
  return fs::remove(path, ec) && !ec;
}

class MapSettings final : public trg::SettingsStore {
 public:
  std::string Get(std::string_view key, std::string_view def = {}) const override {
    const auto it = values.find(std::string(key));
    return it == values.end() || it->second.empty() ? std::string(def) : it->second;
  }
  void Set(std::string_view key, std::string value) override { values[std::string(key)] = std::move(value); }
  bool Save() override { return true; }

  std::map<std::string, std::string> values;
};

const KeyboardAction& Action(std::string_view key) {
  for (const KeyboardAction& action : kKeyboardActions) {
    if (key == action.key) {
      return action;
    }
  }
  return kKeyboardActions.front();
}

void TestKeyboardRemapping() {
  MapSettings settings;
  for (const KeyboardAction& action : kKeyboardActions) {
    EXPECT(KeyboardBindingIsValid(action.default_binding));
    EXPECT(SavedKeyboardBinding(settings, action) == action.default_binding);
  }
  for (size_t i = 0; i < kKeyboardActions.size(); ++i) {
    for (size_t j = i + 1; j < kKeyboardActions.size(); ++j) {
      EXPECT(std::string_view(kKeyboardActions[i].key) != kKeyboardActions[j].key);
    }
  }

  EXPECT(KeyboardBindingFor(ImGuiKey_Space, false, false, false) == "Space");
  EXPECT(KeyboardBindingFor(ImGuiKey_K, true, true, false) == "Shift+Ctrl+K");
  for (ImGuiKey reserved : {ImGuiKey_Escape, ImGuiKey_F11, ImGuiKey_F4, ImGuiKey_F12}) {
    EXPECT(KeyboardBindingFor(reserved, false, false, false).empty());
  }
  EXPECT(KeyboardBindingFor(ImGuiKey_MouseLeft, false, false, false).empty());
  EXPECT(KeyboardBindingFor(ImGuiKey_GamepadFaceDown, false, false, false).empty());
  EXPECT(KeyboardBindingFor(ImGuiKey_LeftShift, false, false, false).empty());

  // Unusable saved values fall back to the pinned default, never to an empty binding.
  const KeyboardAction& a = Action("keybind_a");
  for (const char* bad : {"Banana", "Shift+", "Escape", "F11", "Hyper+K", "K,,L", ","}) {
    settings.Set(a.key, bad);
    EXPECT(!KeyboardBindingIsValid(bad));
    EXPECT(SavedKeyboardBinding(settings, a) == a.default_binding);
  }
  settings.Set(a.key, "K");
  EXPECT(SavedKeyboardBinding(settings, a) == "K");

  // Duplicate keys are reported against the other action, never against the action being edited.
  settings.values.clear();
  const KeyboardAction* conflict = FindConflictingKeyboardAction(settings, "keybind_x", "Space");
  EXPECT(conflict && std::string_view(conflict->key) == "keybind_a");
  EXPECT(FindConflictingKeyboardAction(settings, "keybind_a", "Space") == nullptr);
  EXPECT(FindConflictingKeyboardAction(settings, "keybind_x", "J") == nullptr);
  conflict = FindConflictingKeyboardAction(settings, "keybind_dpad_up", "Up");
  EXPECT(conflict && std::string_view(conflict->key) == "keybind_rstick_up");
  conflict = FindConflictingKeyboardAction(settings, "keybind_rstick_up", "Shift+Up");
  EXPECT(conflict && std::string_view(conflict->key) == "keybind_dpad_up");
  settings.Set("keybind_y", "Ctrl+Shift+K");
  conflict = FindConflictingKeyboardAction(settings, "keybind_x", "Shift+Control+K");
  EXPECT(conflict && std::string_view(conflict->key) == "keybind_y");
  EXPECT(FindConflictingKeyboardAction(settings, "keybind_x", "Shift+K") == nullptr);
  settings.Set("keybind_y", "Banana");
  EXPECT(FindConflictingKeyboardAction(settings, "keybind_x", "Banana") == nullptr);
  EXPECT(FindConflictingKeyboardAction(settings, "keybind_x", "") == nullptr);

  // Reset restores every control and leaves unrelated settings alone.
  settings.values.clear();
  settings.Set("keybind_start", "J");
  settings.Set("mnk_mode", "false");
  ResetKeyboardDefaults(settings);
  for (const KeyboardAction& action : kKeyboardActions) {
    EXPECT(settings.Get(action.key) == action.default_binding);
  }
  EXPECT(settings.Get("mnk_mode") == "false");

  EXPECT(KeyboardBindingLabel("Semicolon,Space") == "Semicolon or Space");
  EXPECT(KeyboardBindingSlashLabel("Q,I") == "Q / I");
  EXPECT(std::string_view(kSpinAttackKeyAction.key) == "keybind_b");
}

// The keybind_* settings are the SDK's own cvars, so a saved file is read back through the real registry.
void TestKeyboardPersistence() {
  isolation::TestSandbox sandbox;
  const fs::path dir = sandbox.NewDir("im2_input_bindings");
  const fs::path file = dir / "settings.toml";
  const std::string before_a = im2_test::GetFlag("keybind_a");
  const std::string before_b = im2_test::GetFlag("keybind_b");
  const std::string before_start = im2_test::GetFlag("keybind_start");
  EXPECT(before_a == Action("keybind_a").default_binding);

  EXPECT(sandbox.Write(file, "keybind_a = \"K\"\nkeybind_b = \"Banana\"\n"));
  im2_test::LoadFile(file);
  EXPECT(im2_test::GetFlag("keybind_a") == "K");
  EXPECT(UsableKeyboardBinding(im2_test::GetFlag("keybind_b"), Action("keybind_b")) ==
         Action("keybind_b").default_binding);

  // A settings file from before remapping existed leaves every binding as it was.
  EXPECT(sandbox.Write(file, "mnk_mode = true\n"));
  im2_test::LoadFile(file);
  EXPECT(im2_test::GetFlag("keybind_a") == "K");
  EXPECT(im2_test::GetFlag("keybind_start") == before_start);

  im2_test::SetFlag("keybind_a", before_a);
  im2_test::SetFlag("keybind_b", before_b);
  EXPECT(im2_test::GetFlag("keybind_a") == before_a);
  EXPECT(sandbox.CleanupAll());
}

void TestButtonPrompts() {
  static_assert(kSdlGamepadTypeUnknown == SDL_GAMEPAD_TYPE_UNKNOWN);
  static_assert(kSdlGamepadTypeStandard == SDL_GAMEPAD_TYPE_STANDARD);
  static_assert(kSdlGamepadTypeXbox360 == SDL_GAMEPAD_TYPE_XBOX360);
  static_assert(kSdlGamepadTypeXboxOne == SDL_GAMEPAD_TYPE_XBOXONE);
  static_assert(kSdlGamepadTypePS3 == SDL_GAMEPAD_TYPE_PS3);
  static_assert(kSdlGamepadTypePS4 == SDL_GAMEPAD_TYPE_PS4);
  static_assert(kSdlGamepadTypePS5 == SDL_GAMEPAD_TYPE_PS5);
  static_assert(kSdlGamepadTypeNintendoSwitchPro == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO);
  static_assert(kSdlGamepadTypeNintendoSwitchJoyConPair == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR);
  static_assert(kSdlGamepadTypeNintendoSwitchJoyConLeft == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT);
  static_assert(kSdlGamepadTypeNintendoSwitchJoyConRight == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT);
  static_assert(kSdlGamepadTypeGameCube == SDL_GAMEPAD_TYPE_GAMECUBE);

  EXPECT(ParseButtonPromptPreference("auto") == ButtonPromptPreference::kAuto);
  EXPECT(ParseButtonPromptPreference("Xbox") == ButtonPromptPreference::kXbox);
  EXPECT(ParseButtonPromptPreference("PLAYSTATION") == ButtonPromptPreference::kPlayStation);
  EXPECT(ParseButtonPromptPreference("ps") == ButtonPromptPreference::kPlayStation);
  EXPECT(ParseButtonPromptPreference("") == ButtonPromptPreference::kAuto);
  EXPECT(ParseButtonPromptPreference("nintendo") == ButtonPromptPreference::kAuto);
  for (auto pref : {ButtonPromptPreference::kAuto, ButtonPromptPreference::kXbox, ButtonPromptPreference::kPlayStation}) {
    EXPECT(ParseButtonPromptPreference(ButtonPromptPreferenceValue(pref)) == pref);
  }
  EXPECT(kButtonPromptsSetting == "iron_man_2_button_prompts");

  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_PS5) == ControllerFamily::kPlayStation);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_PS3) == ControllerFamily::kPlayStation);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_XBOXONE) == ControllerFamily::kXbox);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO) == ControllerFamily::kGeneric);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_PS4) == ControllerFamily::kPlayStation);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_XBOX360) == ControllerFamily::kXbox);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_GAMECUBE) == ControllerFamily::kGeneric);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_STANDARD, "DualSense Wireless Controller") ==
         ControllerFamily::kPlayStation);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_UNKNOWN, "Generic USB Pad") == ControllerFamily::kUnknown);
  EXPECT(ControllerFamilyFromSdlType(SDL_GAMEPAD_TYPE_STANDARD, "Generic USB Pad") == ControllerFamily::kGeneric);

  ButtonPromptResolver resolver;
  EXPECT(resolver.Resolve() == ButtonPromptStyle::kXbox);
  resolver.NoteActiveController(ControllerFamily::kPlayStation);
  EXPECT(resolver.Resolve() == ButtonPromptStyle::kPlayStation);
  resolver.NoteActiveController(ControllerFamily::kUnknown);
  EXPECT(resolver.Resolve() == ButtonPromptStyle::kPlayStation);
  resolver.SetPreference(ButtonPromptPreference::kXbox);
  EXPECT(resolver.Resolve() == ButtonPromptStyle::kXbox);

  SetButtonPromptPreference(ButtonPromptPreference::kAuto);
  NoteActiveControllerFamily(ControllerFamily::kXbox);
  EXPECT(CurrentButtonPromptStyle() == ButtonPromptStyle::kXbox);
  NoteActiveControllerFamily(ControllerFamily::kPlayStation);
  EXPECT(CurrentButtonPromptStyle() == ButtonPromptStyle::kPlayStation);
  NoteActiveControllerFamily(ControllerFamily::kUnknown);
  EXPECT(CurrentButtonPromptStyle() == ButtonPromptStyle::kPlayStation);
  SetButtonPromptPreference(ButtonPromptPreference::kXbox);
  EXPECT(CurrentButtonPromptStyle() == ButtonPromptStyle::kXbox);
  SetButtonPromptPreference(ButtonPromptPreference::kPlayStation);
  NoteActiveControllerFamily(ControllerFamily::kXbox);
  EXPECT(CurrentButtonPromptStyle() == ButtonPromptStyle::kPlayStation);
  SetButtonPromptPreference(ButtonPromptPreference::kAuto);
  NoteActiveControllerFamily(ControllerFamily::kXbox);

  const ButtonPromptStyle ps = ButtonPromptStyle::kPlayStation;
  EXPECT(std::string_view(PromptButtonLabel(PromptButton::kA, ps)) == "Cross");
  EXPECT(std::string_view(PromptButtonLabel(PromptButton::kB, ps)) == "Circle");
  EXPECT(std::string_view(PromptButtonLabel(PromptButton::kStart, ps)) == "Options");
  EXPECT(std::string_view(PromptButtonLabel(PromptButton::kB, ButtonPromptStyle::kXbox)) == "B");
  EXPECT(std::string_view(KeyboardActionLabel(Action("keybind_a"), ps)) == "Cross");
  EXPECT(std::string_view(KeyboardActionLabel(Action("keybind_left_trigger"), ps)) == "L2");
  EXPECT(std::string_view(KeyboardActionLabel(Action("keybind_rstick_press"), ps)) == "R3");
  EXPECT(std::string_view(KeyboardActionLabel(Action("keybind_back"), ps)) == "Share");
  EXPECT(std::string_view(KeyboardActionLabel(Action("keybind_lstick_up"), ps)) == "Left stick up");
  for (const KeyboardAction& action : kKeyboardActions) {
    EXPECT(std::string_view(KeyboardActionLabel(action, ButtonPromptStyle::kXbox)) == action.label);
  }
}

rex::hid::PadState Pad(uint16_t buttons = 0, int16_t lx = 0, uint8_t lt = 0) {
  rex::hid::PadState pad{};
  pad.buttons = buttons;
  pad.thumb_lx = lx;
  pad.left_trigger = lt;
  return pad;
}

void TestCursorAndActivity() {
  CursorHider cursor;
  EXPECT(cursor.visible());
  EXPECT(cursor.ControllerActivity() == std::optional<bool>(false));
  EXPECT(!cursor.visible());
  EXPECT(cursor.MouseActivity() == std::optional<bool>(true));
  EXPECT(cursor.KeyboardActivity() == std::optional<bool>(false));
  EXPECT(cursor.KeyboardActivity() == std::nullopt);

  // Overlays show the cursor; closing the last one restores the device in use before the first opened.
  cursor.ControllerActivity();
  EXPECT(cursor.PushOverlay() == std::optional<bool>(true));
  cursor.MouseActivity();
  EXPECT(cursor.PushOverlay() == std::nullopt);
  EXPECT(cursor.overlay_depth() == 2);
  EXPECT(cursor.PopOverlay() == std::nullopt);
  EXPECT(cursor.visible());
  EXPECT(cursor.PopOverlay() == std::optional<bool>(false));
  EXPECT(cursor.last_device() == CursorInputDevice::kController);
  EXPECT(cursor.PopOverlay() == std::nullopt);
  EXPECT(cursor.overlay_depth() == 0);
  cursor.MouseActivity();
  cursor.SetOverlayOpen(true);
  cursor.SetOverlayOpen(true);
  EXPECT(cursor.overlay_depth() == 1);
  cursor.KeyboardActivity();
  EXPECT(cursor.SetOverlayOpen(false) == std::nullopt);
  EXPECT(cursor.visible() && cursor.last_device() == CursorInputDevice::kMouse);

  // While unfocused the cursor stays shown, and background input does not pick the device.
  cursor.ControllerActivity();
  EXPECT(cursor.SetFocused(false) == std::optional<bool>(true));
  cursor.MouseActivity();
  EXPECT(cursor.last_device() == CursorInputDevice::kController);
  EXPECT(cursor.SetFocused(true) == std::optional<bool>(false));

  EXPECT(!MouseMotionIsActivity(0.0f, 0.0f));
  EXPECT(MouseMotionIsActivity(0.5f, 0.0f));
  EXPECT(MouseMotionIsActivity(0.0f, -1.0f));

  ControllerActivityFilter filter;
  EXPECT(!filter.Update(Pad()));
  EXPECT(filter.Update(Pad(rex::hid::kPadA)));
  EXPECT(!filter.Update(Pad(rex::hid::kPadA)));
  EXPECT(filter.Update(Pad(rex::hid::kPadA | rex::hid::kPadB)));
  EXPECT(!filter.Update(Pad()));

  // Drift wandering around the dead zone edge reports one start, not one per crossing.
  const int16_t press = int16_t(kThumbDeadzone);
  const int16_t hover = int16_t(kThumbReleaseDeadzone + 200);
  const int16_t rest = int16_t(kThumbReleaseDeadzone - 200);
  EXPECT(!filter.Update(Pad(0, hover)));
  EXPECT(filter.Update(Pad(0, press)));
  EXPECT(!filter.Update(Pad(0, hover)));
  EXPECT(!filter.Update(Pad(0, press)));
  EXPECT(!filter.Update(Pad(0, int16_t(-press))));
  EXPECT(!filter.Update(Pad(0, rest)));
  EXPECT(filter.Update(Pad(0, press)));
  EXPECT(!filter.Update(Pad(0, 0)));
  EXPECT(filter.Update(Pad(0, 0, kTriggerThreshold)));
  EXPECT(!filter.Update(Pad(0, 0, uint8_t(kTriggerReleaseThreshold + 1))));
  EXPECT(!filter.Update(Pad(0, 0, kTriggerThreshold)));
  EXPECT(!filter.Update(Pad(0, 0, uint8_t(kTriggerReleaseThreshold - 1))));
  EXPECT(filter.Update(Pad(0, 0, kTriggerThreshold)));
  EXPECT(kThumbReleaseDeadzone < kThumbDeadzone);
  EXPECT(kTriggerReleaseThreshold < kTriggerThreshold);
}

struct FakePad {
  std::array<bool, ImGuiGamepad::kButtonCount> buttons{};
  std::array<float, ImGuiGamepad::kStickCount> sticks{};
};

void TestFocusAndNavigation() {
  InputFocus focus;
  EXPECT(!focus.accepted());
  EXPECT(focus.Update(true));
  EXPECT(!focus.Update(true));
  EXPECT(focus.accepted());
  EXPECT(focus.Update(false));
  EXPECT(!focus.accepted());

  EXPECT(GameReadsInput(true, false));
  EXPECT(!GameReadsInput(false, false));
  EXPECT(!GameReadsInput(true, true));
  EXPECT(!GameReadsInput(false, true, true));
  EXPECT(GameReadsInput(false, false, true));

  std::vector<FakePad> pads(2);
  pads[0].buttons[2] = true;
  pads[0].sticks[1] = 0.25f;
  pads[1].buttons[5] = true;
  pads[1].sticks[1] = 0.75f;
  const auto button = [](const FakePad& pad, size_t i) { return pad.buttons[i]; };
  const auto stick = [](const FakePad& pad, size_t i) { return pad.sticks[i]; };
  const auto nav = CombinePads<ImGuiGamepad::kButtonCount, ImGuiGamepad::kStickCount>(true, pads, button, stick);
  EXPECT(nav.down[2] && nav.down[5] && !nav.down[0]);
  EXPECT(nav.amount[1] == 0.75f);
  const auto idle = CombinePads<ImGuiGamepad::kButtonCount, ImGuiGamepad::kStickCount>(false, pads, button, stick);
  EXPECT(!idle.down[2] && !idle.down[5] && idle.amount[1] == 0.0f);
  const auto none = CombinePads<ImGuiGamepad::kButtonCount, ImGuiGamepad::kStickCount>(
      true, std::vector<FakePad>{}, button, stick);
  EXPECT(!none.down[2] && none.amount[1] == 0.0f);

  EXPECT(ImGuiGamepad::StickAmount(0) == 0.0f);
  EXPECT(ImGuiGamepad::StickAmount(7849) == 0.0f);
  EXPECT(ImGuiGamepad::StickAmount(-32768) == 0.0f);
  EXPECT(ImGuiGamepad::StickAmount(32767) == 1.0f);
  const float mid = ImGuiGamepad::StickAmount((7849 + 32767) / 2);
  EXPECT(mid > 0.45f && mid < 0.55f);

  PadSlotScan scan;
  int reads = 0;
  scan.Poll(0.0, [&](int slot) { ++reads; return slot == 1; });
  EXPECT(reads == PadSlotScan::kSlots && scan.connected(1) && !scan.connected(0));
  reads = 0;
  scan.Poll(0.5, [&](int slot) { ++reads; return slot == 1; });
  EXPECT(reads == 1);
  scan.Poll(1.0, [&](int) { ++reads; return false; });
  EXPECT(reads == 1 + PadSlotScan::kSlots && !scan.connected(1));

  CloseGate gate;
  gate.Request();
  EXPECT(!gate.Step(true, 0.0));
  EXPECT(gate.Step(false, 0.1));
}

bool LastKeyDown(const ImGuiContext& ctx, ImGuiKey key, bool* down) {
  bool found = false;
  for (const ImGuiInputEvent& event : ctx.InputEventsQueue) {
    if (event.Type == ImGuiInputEventType_Key && event.Key.Key == key) {
      *down = event.Key.Down;
      found = true;
    }
  }
  return found;
}

// Unfocused, the launcher gamepad reads no device and queues nothing; Release lets go of what was held, so
// nothing navigates on its own after focus returns.
void TestLauncherGamepadRelease() {
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  {
    ImGuiGamepad gamepad;
    gamepad.Update(io, false);
    EXPECT(ctx->InputEventsQueue.Size == 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, true, 0.8f);
    gamepad.Update(io, false);
    bool down = true;
    EXPECT(LastKeyDown(*ctx, ImGuiKey_GamepadFaceDown, &down) && down);
    gamepad.Release(io);
    EXPECT(LastKeyDown(*ctx, ImGuiKey_GamepadFaceDown, &down) && !down);
    EXPECT(LastKeyDown(*ctx, ImGuiKey_GamepadLStickUp, &down) && !down);
  }
#if !defined(_WIN32)
  EXPECT(SDL_WasInit(SDL_INIT_GAMEPAD) == 0);
#endif
  ImGui::DestroyContext(ctx);
}

void TestControllerDatabase() {
  isolation::TestSandbox sandbox;
  const fs::path user = sandbox.NewDir("im2_input_user");
  const fs::path port = sandbox.NewDir("im2_input_port");
  const fs::path user_db = user / "gamecontrollerdb.txt";
  const fs::path port_db = port / "gamecontrollerdb.txt";

  auto candidates = ResolveControllerDbCandidates(user, port);
  EXPECT(candidates.size() == 2 && candidates[0] == user_db.lexically_normal() &&
         candidates[1] == port_db.lexically_normal());
  EXPECT(ResolveControllerDbCandidates(user, user).size() == 1);
  EXPECT(ResolveControllerDbCandidates({}, port).size() == 1);
  EXPECT(ResolveControllerDbCandidates({}, {}).empty());
  EXPECT(!FindFirstExistingControllerDb(candidates));

  // A folder named like the database is not a database.
  std::error_code ec;
  EXPECT(sandbox.Owns(user_db) && fs::create_directory(user_db, ec));
  EXPECT(sandbox.Write(port_db, "# port\n"));
  EXPECT(FindFirstExistingControllerDb(candidates) == port_db.lexically_normal());
  EXPECT(RemoveOwned(sandbox, user_db));
  EXPECT(sandbox.Write(user_db, "# user\n"));
  EXPECT(FindFirstExistingControllerDb(candidates) == user_db.lexically_normal());

  const std::string original = im2_test::GetFlag(kHidMappingsFileSetting);
  im2_test::SetFlag(kHidMappingsFileSetting, "");
  ControllerDbChoice choice = ConfigureHidMappingsFile(user, port);
  EXPECT(choice.source == ControllerDbSource::kUserData && choice.path == user_db.lexically_normal());
  EXPECT(fs::path(im2_test::GetFlag(kHidMappingsFileSetting)).lexically_normal() == user_db.lexically_normal());
  im2_test::SetFlag(kHidMappingsFileSetting, "");
  EXPECT(RemoveOwned(sandbox, user_db));
  choice = ConfigureHidMappingsFile(user, port);
  EXPECT(choice.source == ControllerDbSource::kPortFolder);
  im2_test::SetFlag(kHidMappingsFileSetting, "");
  EXPECT(RemoveOwned(sandbox, port_db));
  choice = ConfigureHidMappingsFile(user, port);
  EXPECT(choice.source == ControllerDbSource::kNone && choice.path.empty());
  EXPECT(im2_test::GetFlag(kHidMappingsFileSetting).empty());
  im2_test::SetFlag(kHidMappingsFileSetting, "custom/mappings.txt");
  EXPECT(sandbox.Write(user_db, "# user\n"));
  choice = ConfigureHidMappingsFile(user, port);
  EXPECT(choice.source == ControllerDbSource::kCustom);
  EXPECT(im2_test::GetFlag(kHidMappingsFileSetting) == "custom/mappings.txt");
  im2_test::SetFlag(kHidMappingsFileSetting, original);
  EXPECT(ControllerDbSourceName(ControllerDbSource::kUserData) == std::string_view("user data folder"));

  // SDL's mapping table is filled without starting its joystick subsystem, so no device is opened. This program's
  // own SDL is used here, so its table can be read back.
  const RuntimeSdl linked = BindLinkedSdl();
  EXPECT(SDL_WasInit(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD) == 0);
  EXPECT(!LoadControllerDatabaseIntoSdl(linked, user / "absent.txt").attempted);
  EXPECT(!LoadControllerDatabaseIntoSdl(linked, user).attempted);
  EXPECT(!LoadControllerDatabaseIntoSdl(linked, {}).attempted);
  EXPECT(sandbox.Write(user_db, ""));
  ControllerDbLoadResult loaded = LoadControllerDatabaseIntoSdl(linked, user_db);
  EXPECT(loaded.attempted && loaded.succeeded && loaded.mappings_added == 0);

  const char* kGuid = "03000000feeb0000c0de000001000000";
  const std::string valid = std::string(kGuid) +
                            ",IM2 Test Pad,a:b0,b:b1,x:b2,y:b3,back:b6,start:b7,leftx:a0,lefty:a1," + kSdlPlatform + "\n";
  EXPECT(sandbox.Write(user_db, "# comment\nthis line is not a mapping\n,,,\n" + valid + valid + kGuid +
                                    ",No Platform Pad,a:b0,\n" +
                                    "03000000feeb0000c0de000002000000,Other OS Pad,a:b0,platform:NoSuchOS,\n"));
  loaded = LoadControllerDatabaseIntoSdl(linked, user_db);
  EXPECT(loaded.attempted && loaded.succeeded && loaded.mappings_added >= 1);
  char* mapping = SDL_GetGamepadMappingForGUID(SDL_StringToGUID(kGuid));
  EXPECT(mapping && Has(mapping, "IM2 Test Pad") && !Has(mapping, "No Platform Pad"));
  SDL_free(mapping);
  mapping = SDL_GetGamepadMappingForGUID(SDL_StringToGUID("03000000feeb0000c0de000002000000"));
  EXPECT(!mapping || !Has(mapping, "Other OS Pad"));
  SDL_free(mapping);

  // The configured file goes into the runtime's SDL, once per path; a new GUID counts as one added mapping.
  const char* kRuntimeGuid = "03000000feeb0000c0de000003000000";
  im2_test::SetFlag(kHidMappingsFileSetting, "");
  ConfigureHidMappingsFile(user, port);
  EXPECT(sandbox.Write(user_db, std::string(kRuntimeGuid) + ",IM2 Renamed Pad,a:b0,b:b1," + kSdlPlatform + "\n"));
  loaded = LoadConfiguredControllerDatabaseIntoSdlOnce();
  EXPECT(loaded.attempted && loaded.succeeded && loaded.mappings_added == 1);
  EXPECT(sandbox.Write(user_db, std::string(kRuntimeGuid) + ",IM2 Not Reloaded,a:b0," + kSdlPlatform + "\n"));
  EXPECT(!LoadConfiguredControllerDatabaseIntoSdlOnce().attempted);
#if !defined(_WIN32)
  mapping = SDL_GetGamepadMappingForGUID(SDL_StringToGUID(kRuntimeGuid));
  EXPECT(mapping && Has(mapping, "IM2 Renamed Pad"));
  SDL_free(mapping);
#endif
  im2_test::SetFlag(kHidMappingsFileSetting, "");
  EXPECT(sandbox.Write(port_db, std::string(kRuntimeGuid) + ",IM2 Port Pad,a:b0," + kSdlPlatform + "\n"));
  EXPECT(RemoveOwned(sandbox, user_db));
  EXPECT(ConfigureHidMappingsFile(user, port).source == ControllerDbSource::kPortFolder);
  loaded = LoadConfiguredControllerDatabaseIntoSdlOnce();
  EXPECT(loaded.attempted && loaded.succeeded && loaded.mappings_added == 0);
  im2_test::SetFlag(kHidMappingsFileSetting, original);
  EXPECT(SDL_WasInit(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD) == 0);

  const std::string line = FormatUnmappedJoystickDiagnostic("Arcade\nStick\x7f", "0300abcd", 0x0f0d, 0x00c1, "sdl3",
                                                            "no gamepad mapping");
  EXPECT(Has(line, "Arcade Stick "));
  EXPECT(!Has(line, "\n"));
  EXPECT(Has(line, "guid 0300abcd") && Has(line, "vid:pid 0f0d:00c1") && Has(line, "backend sdl3") &&
         Has(line, "reason: no gamepad mapping"));
  const std::string bare = FormatUnmappedJoystickDiagnostic("", "", 0, 0, "sdl3", "no gamepad mapping");
  EXPECT(Has(bare, "(unnamed)") && Has(bare, "guid unknown") && !Has(bare, "vid:pid"));
  EXPECT(SanitizeDeviceName(std::string(300, 'x')).size() == 95);

  UnmappedJoystickTracker tracker;
  EXPECT(tracker.FirstSight("guid-a"));
  EXPECT(!tracker.FirstSight("guid-a"));
  EXPECT(tracker.FirstSight("guid-b"));
  for (int i = 0; i < 40; ++i) {
    tracker.FirstSight("guid-" + std::to_string(i + 100));
  }
  EXPECT(tracker.count() == UnmappedJoystickTracker::kMaxTracked);

  // When hid.sdl.mappings_file is not yet registered (OnConfigure before rexhid-sdl3 loads), queuing at kTitle clears
  // the SDK's default path when absent and preserves found files while still allowing kFile/kCommandLine overrides.
  struct DeferredHidOwner final : rex::SettingOwner {
    explicit DeferredHidOwner(const char* scope) : rex::SettingOwner(scope) {}
    REX_SETTING(std::string, mappings_file, "{app.root}/gamecontrollerdb.txt", "Deferred mappings file");
  };
  rex::SettingsRegistry& registry = rex::GetSettingsRegistry();
  EXPECT(QueueSettingText("im2_hid_deferred_empty.mappings_file", "", rex::SettingLayer::kTitle));
  {
    DeferredHidOwner owner("im2_hid_deferred_empty");
    EXPECT(registry.Register(owner).has_value());
    EXPECT(owner.mappings_file.Get().empty());
    EXPECT(owner.mappings_file.SetText(rex::SettingLayer::kFile, "player/custom.txt").has_value());
    EXPECT(owner.mappings_file.Get() == "player/custom.txt");
    registry.Unregister(owner);
  }
  EXPECT(QueueSettingText("im2_hid_deferred_port.mappings_file", "port/gamecontrollerdb.txt", rex::SettingLayer::kTitle));
  {
    DeferredHidOwner owner("im2_hid_deferred_port");
    EXPECT(registry.Register(owner).has_value());
    EXPECT(owner.mappings_file.Get() == "port/gamecontrollerdb.txt");
    registry.Unregister(owner);
  }
  EXPECT(sandbox.CleanupAll());
}

// The input merge, the shared player, rumble routing and hotplug are the SDK's own hid module now; the port
// reaches them only through its settings and the patches below.
void TestSdkInputContract() {
  const fs::path root(IM2_REPO_ROOT);
  const fs::path sdk_include(IM2_SDK_INCLUDE_DIR);
  const std::string input_system = ReadText(sdk_include / "rex/hid/input_system.h");
  EXPECT(Has(input_system, "REX_DECLARE_INTERFACE(IInputSystem, 8)"));
  EXPECT(Has(input_system, "REX_SETTING(bool, shared_pads, false, \"Every pad feeds user 0\", kInitOnly);"));
  EXPECT(Has(input_system, "REX_SETTING(bool, vibration, true, \"Allow vibration\");"));
  EXPECT(Has(input_system, "using InputActivityCallback ="));
  EXPECT(Has(input_system, "REX_HID_API void SetInputActivityCallback(InputActivityCallback callback);"));
  EXPECT(Has(input_system, "virtual void AcquireUIBlock() = 0;") && Has(input_system, "virtual void ReleaseUIBlock() = 0;"));
  const std::string driver = ReadText(sdk_include / "rex/hid/input_driver.h");
  EXPECT(Has(driver, "virtual void EnumerateDevices(std::vector<PadDevice>& out) = 0;"));
  EXPECT(Has(driver, "virtual Result<void> SetDeviceVibration("));

  const std::string host = ReadText(root / "src/launcher_host.cpp");
  EXPECT(Has(host, "GetInput().GetSettings().shared_pads.SetText(rex::SettingLayer::kTitle, \"true\")"));
  const std::string window = ReadText(root / "src/window_host.cpp");
  EXPECT(Has(window, "rex::hid::SetInputActivityCallback("));
  EXPECT(Has(window, "AcquireUIBlock") && Has(window, "ReleaseUIBlock"));
  EXPECT(Has(window, "const bool want = !g_input_focus.accepted() || launcher_open_;"));

  EXPECT(GameReadsInput(true, false) && !GameReadsInput(false, false) && !GameReadsInput(true, true));
  EXPECT(GameReadsInput(false, false, true) && !GameReadsInput(false, true, true));
  InputFocus focus;
  EXPECT(!focus.accepted());
  focus.Update(true);
  EXPECT(focus.accepted());
  focus.Update(false);
  EXPECT(!focus.accepted());
}

void TestSdkDeveloperOverlayKeys() {
  EXPECT(KeyboardBindingFor(ImGuiKey_GraveAccent, false, false, false) == "Backtick");
  EXPECT(KeyboardBindingIsValid("Backtick"));
  MapSettings settings;
  ResetKeyboardDefaults(settings);
  EXPECT(FindConflictingKeyboardAction(settings, "keybind_x", "Backtick") == nullptr);
  settings.Set("keybind_x", "Backtick");
  EXPECT(SavedKeyboardBinding(settings, Action("keybind_x")) == "Backtick");
  for (const ImGuiKey key : {ImGuiKey_F2, ImGuiKey_F7, ImGuiKey_F11}) {
    EXPECT(KeyboardBindingIsReserved(key));
  }

  const std::string ui = ReadText(fs::path(IM2_SDK_SOURCE_DIR) / "src/ui/ui_system.cpp");
  for (const char* entry : {"{\"debug\", {}, nullptr}", "{\"console\", {}, nullptr}", "{\"settings\", {}, nullptr}",
                            "{\"achievements\", {VirtualKey::kF7}, nullptr}"}) {
    EXPECT(Has(ui, entry));
  }
  const std::string registry = ReadText(fs::path(IM2_SDK_SOURCE_DIR) / "src/ui/overlay/overlay_registry.cpp");
  EXPECT(Has(registry, "if (config.default_key.key != VirtualKey::kNone) {"));

  const fs::path patches(IM2_PATCH_DIR);
  const std::string inventory = ReadText(patches / "patches.txt");
  EXPECT(Has(inventory, "0222-ui-developer-overlays-without-hotkeys.patch"));
  const std::string patch = ReadText(patches / "0222-ui-developer-overlays-without-hotkeys.patch");
  EXPECT(Has(patch, "-    {\"debug\", {VirtualKey::kF3}, nullptr},") && Has(patch, "+    {\"debug\", {}, nullptr},"));
  EXPECT(Has(patch, "-    {\"console\", {VirtualKey::kOem3}, nullptr},") && Has(patch, "+    {\"console\", {}, nullptr},"));
  EXPECT(Has(patch, "-    {\"settings\", {VirtualKey::kF4}, nullptr},") && Has(patch, "+    {\"settings\", {}, nullptr},"));
}

void TestRuntimeSdlInstance() {
  const RuntimeSdl* runtime = GetRuntimeSdl();
  EXPECT(runtime != nullptr);
  const auto names = RuntimeSdlFunctionNames();
  EXPECT(names.size() == 22);
  if (!runtime) {
    return;
  }
  const RuntimeSdl linked = BindLinkedSdl();
  EXPECT(runtime->OpenGamepad == &SDL_OpenGamepad && runtime->InitSubSystem == &SDL_InitSubSystem);
  EXPECT(runtime->OpenGamepad == linked.OpenGamepad && runtime->GetGamepads == linked.GetGamepads);
  EXPECT(runtime->AddGamepadMappingsFromFile == &SDL_AddGamepadMappingsFromFile);
}

void TestSourceIntegration() {
  const fs::path root(IM2_REPO_ROOT);
  const std::string host = ReadText(root / "src/launcher_host.cpp");
  EXPECT(Has(host, "    ConfigureHidMappingsFile(user_root, port_folder);"));
  EXPECT(Has(host, "LoadPlayerSettings(player_file);"));
  EXPECT(host.find("ConfigureHidMappingsFile(user_root, port_folder);") > host.find("LoadPlayerSettings(player_file);"));

  const std::string window = ReadText(root / "src/window_host.cpp");
  EXPECT(Has(window, "!g_input_focus.accepted()"));
  EXPECT(Has(window, "g_input_focus.Update(focused);"));
  EXPECT(Has(window, "MouseMotionIsActivity(dx, dy)"));
  const std::string dialog = ReadText(root / "src/modal_dialog.cpp");
  EXPECT(Has(dialog, "::PushCursorOverlay();") && Has(dialog, "::PopCursorOverlay();"));
  EXPECT(Has(dialog, "gamepad_.Update(io, LocalInputAccepted());"));
  const std::string launcher = ReadText(root / "src/launcher.cpp");
  EXPECT(Has(launcher, "gamepad_.Update(io, LocalInputAccepted());"));
  const std::string pages = ReadText(root / "src/launcher_pages.cpp");
  EXPECT(Has(pages, "FindConflictingKeyboardAction(ui.settings(), action.key, binding)"));
  EXPECT(Has(pages, "kButtonPromptsSetting.data(), \"auto\""));
  const std::string settings = ReadText(root / "src/settings.cpp");
  EXPECT(Has(settings, "std::string(kButtonPromptsSetting),"));
  EXPECT(Has(settings, "ApplyButtonPrompts();"));
  const std::string gamepad = ReadText(root / "src/imgui_gamepad.cpp");
  EXPECT(Has(gamepad, "if (!focused || !ProgramInForeground()) {"));
  EXPECT(Has(gamepad, "LoadConfiguredControllerDatabaseIntoSdlOnce();"));
  const std::string pads = ReadText(root / "src/sdl_pads.cpp");
  for (const char* direct : {"SDL_InitSubSystem(", "SDL_OpenGamepad(", "SDL_GetGamepads(", "SDL_PeepEvents("}) {
    EXPECT(!Has(gamepad, direct) && !Has(pads, direct));
  }
  EXPECT(Has(gamepad, "if (backend_ == Backend::kNone && XInput()) {"));
  const std::string db = ReadText(root / "src/controller_db.cpp");
  EXPECT(!Has(db, "SDL_AddGamepadMappingsFromFile(") && !Has(db, "SDL_GetJoysticks("));
  const std::string shipped = ReadText(root / "config/iron_man_2.toml");
  EXPECT(Has(shipped, "mnk_mode = true"));

  const fs::path patches(IM2_PATCH_DIR);
  const std::string inventory = ReadText(patches / "patches.txt");
  EXPECT(Has(inventory, "0184-sdl-unmapped-controller-diagnostics.patch") && Has(inventory, "rexhid-sdl3"));
  EXPECT(Has(inventory, "0185-input-rumble-follows-active-pad.patch"));
  const std::string patch = ReadText(patches / "0184-sdl-unmapped-controller-diagnostics.patch");
  EXPECT(Has(patch, "reason: no gamepad mapping"));
  EXPECT(Has(patch, "+  unmapped_guids.emplace_back(guid);"));
  EXPECT(Has(patch, "+          if (!std::filesystem::is_regular_file(path, exists_ec)) {"));
  EXPECT(Has(patch, "built-in mappings only."));
  const std::string rumble = ReadText(patches / "0185-input-rumble-follows-active-pad.patch");
  EXPECT(Has(rumble, "RouteVibrationLocked") && Has(rumble, "rumble_device"));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  struct Group {
    const char* name;
    void (*run)();
  };
  const Group groups[] = {{"keyboard remapping, invalid and duplicate bindings, reset", TestKeyboardRemapping},
                          {"keyboard bindings persisted through the runtime settings", TestKeyboardPersistence},
                          {"Xbox and PlayStation button prompts", TestButtonPrompts},
                          {"smart cursor, overlays, focus and drift hysteresis", TestCursorAndActivity},
                          {"window focus, pad union and launcher stick", TestFocusAndNavigation},
                          {"launcher gamepad releases its keys", TestLauncherGamepadRelease},
                          {"optional gamecontrollerdb.txt and unrecognised devices", TestControllerDatabase},
                          {"SDK hid input system contract and the port's wiring", TestSdkInputContract},
                          {"developer overlays have no hotkey, Backtick stays bindable", TestSdkDeveloperOverlayKeys},
                          {"launcher reads pads through the runtime's SDL instance", TestRuntimeSdlInstance},
                          {"host wiring and SDK patch", TestSourceIntegration}};
  for (const Group& group : groups) {
    const int failures_before = g_failures;
    const int checks_before = g_checks;
    group.run();
    std::printf("%s %s (%d checks)\n", g_failures == failures_before ? "PASS" : "FAIL", group.name,
                g_checks - checks_before);
  }
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
