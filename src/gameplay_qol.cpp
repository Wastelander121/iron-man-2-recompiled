#include "gameplay_qol.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>

#include <rex/app/app.h>
#include <rex/filesystem/file_system.h>
#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include <rex/memory/mapped_ptr.h>
#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>

#include "frame_rate.h"
#include "localization/qol_text.h"
#include "session_lifecycle.h"
#include "settings_file.h"
#include "updater/third_party/miniz/miniz.h"

namespace iron_man_2 {
namespace {

constexpr uint32_t kDirectoryCount = 0x20;
constexpr uint32_t kDirectoryStart = 0x24;
constexpr uint32_t kDirectoryEntrySize = 0x24;
constexpr int kCompressionLevel = 6;
constexpr size_t kMaxResource = 16u << 20;
constexpr uint64_t kMaxPackageSize = 64ull << 20;
constexpr char kCorePackage[] = "DVD_CoreGameCode_ReleaseFinal.pkg";
constexpr char kCorePackagePath[] = "\\Device\\Harddisk0\\Partition1\\DVD_CoreGameCode_ReleaseFinal.pkg";
constexpr char kCoreMountPath[] = "\\Device\\IronMan2GameplayQoL";
constexpr std::string_view kFinalPauseMarker =
    "local FinalPauseMenu = { }; FinalPauseMenu.__index = FinalPauseMenu";
constexpr std::string_view kFrontEndMarker =
    "local FrontEndMenu = { }; FrontEndMenu.__index = FrontEndMenu";

std::atomic<bool> g_exit_overlay_active{false};
std::atomic<bool> g_exit_requested{false};
std::atomic<GameplayQoLHostExit> g_exit_host{nullptr};

uint32_t ReadU32(std::span<const uint8_t> data, size_t at) {
  return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | data[at + 3];
}

void WriteU32(std::vector<uint8_t>& data, size_t at, uint32_t value) {
  data[at] = uint8_t(value >> 24);
  data[at + 1] = uint8_t(value >> 16);
  data[at + 2] = uint8_t(value >> 8);
  data[at + 3] = uint8_t(value);
}

bool ReplaceOnce(std::string& text, std::string_view from, std::string_view to, std::string& error,
                 std::string_view what) {
  const size_t at = text.find(from);
  if (at == std::string::npos) {
    error = "missing ";
    error += what;
    return false;
  }
  text.replace(at, from.size(), to);
  return true;
}

std::string QolStringsLua(const GameplayQoLStrings& strings) {
  std::string out;
  out.reserve(256);
  out += "_G.QoLStrings = {\n";
  out += "  exit_game = [[" + strings.exit_game + "]],\n";
  out += "}\n\n";
  return out;
}

std::string QolFinalPauseLua() {
  return R"LUA(function FinalPauseMenu:QoLAddExitGameToHQPauseMenu()
	if debugTool.isBuildDVD() == false then
		return
	end
	local tab = self.pauseMenu:findChild("Tab_6")
	if tab == nil then
		return
	end
	if self.qolHQExitButton == nil then
		self.qolHQExitButton = _createEntity("MainPauseMenuButton", "MainPauseMenuButton_QoLExitHQ")
		self.qolHQExitButton.self:init()
		self.qolHQExitButton.self:addChangeListener("ButtonEvent")
		self.qolHQExitButton.self:setButtonEvent("Up", "Up", self.qolHQExitButton)
		self.qolHQExitButton.self:setButtonEvent("Down", "Down", self.qolHQExitButton)
		self.qolHQExitButton.self:setButtonEntity(tab)
		self.qolHQExitButton.self:setButtonText(_G.QoLStrings.exit_game)
		self.qolHQExitButton.self:setButtonEvent("Fire", "QoLExitGameHeadquarters", self.qolHQExitButton)
		self.mainPauseMenu.self:addMenuItem(self.qolHQExitButton)
	end
	self.qolHQExitButton.self:setButtonText(_G.QoLStrings.exit_game)
	tab.properties.Color = _G.UI_ON
end

function FinalPauseMenu:QoLAddExitGameToInGamePauseMenu()
	if self.qolExitInGameButton ~= nil then
		if self.qolExitTabRoot ~= nil then
			self.qolExitTabRoot.properties.Color = _G.UI_ON
		end
		self.qolExitInGameButton.self:setButtonText(_G.QoLStrings.exit_game)
		return
	end
	local tab1 = self.pauseMenu:findChild("Tab_1")
	local tab6 = self.pauseMenu:findChild("Tab_6")
	if tab1 == nil or tab6 == nil then
		_G._print("Gameplay QoL: pause menu tabs not found; Exit Game not added")
		return
	end
	local p1 = tab1.properties.Position
	local p6 = tab6.properties.Position
	local root = self.pauseMenu.properties.Position
	local dx = (p6.x - p1.x) / 5
	local dy = (p6.y - p1.y) / 5
	local extra = sidecarMgr.createSidecarUI("UI_PauseMenu_BoxDesign", "QoLExitPauseTab")
	if extra == nil then
		_G._print("Gameplay QoL: extra pause row not created; Exit Game not added")
		return
	end
	sidecarMgr.addSidecarUI(extra, false)
	extra.properties.Position = float2.new(root.x + dx * 6, root.y + dy * 6)
	local hidden = {"Base", "Black_Top", "Black_Bot", "Tab_2", "Tab_3", "Tab_4", "Tab_5", "Tab_6"}
	for i = 1, #hidden, 1 do
		local child = extra:findChild(hidden[i])
		if child ~= nil then
			child.properties.Color = _G.UI_OFF
		end
	end
	local tab = extra:findChild("Tab_1")
	if tab == nil then
		sidecarMgr.removeSidecarUI(extra)
		sidecarMgr.destroySidecarUI(extra)
		_G._print("Gameplay QoL: extra pause row has no Tab_1; Exit Game not added")
		return
	end
	tab.properties.Color = _G.UI_ON
	self.qolExitTabRoot = extra
	self.qolExitInGameButton = _createEntity("MainPauseMenuButton", "MainPauseMenuButton_QoLExitInGame")
	self.qolExitInGameButton.self:init()
	self.qolExitInGameButton.self:addChangeListener("ButtonEvent")
	self.qolExitInGameButton.self:setButtonEvent("Up", "Up", self.qolExitInGameButton)
	self.qolExitInGameButton.self:setButtonEvent("Down", "Down", self.qolExitInGameButton)
	self.qolExitInGameButton.self:setButtonEntity(tab)
	self.qolExitInGameButton.self:setButtonText(_G.QoLStrings.exit_game)
	self.qolExitInGameButton.self:setButtonEvent("Fire", "QoLExitGamePause", self.qolExitInGameButton)
	self.mainInGamePauseMenu.self:addMenuItem(self.qolExitInGameButton)
end

)LUA";
}

std::optional<std::vector<uint8_t>> ReadHostFile(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return std::nullopt;
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  return in.bad() ? std::nullopt : std::optional(std::move(bytes));
}

std::optional<std::vector<uint8_t>> ReadGuestFile(rex::filesystem::IFileSystem& file_system, std::string_view path,
                                                  std::string& error) {
  auto opened = file_system.Open(path, rex::filesystem::OpenOptions{});
  if (!opened) {
    error = std::string(path) + ": " + opened.error().GetDescription();
    return std::nullopt;
  }
  const uint64_t size = opened->file->GetInfo().size;
  if (size == 0 || size > kMaxPackageSize) {
    error = std::string(path) + " has an unexpected size";
    return std::nullopt;
  }
  std::vector<uint8_t> bytes(size);
  for (uint64_t done = 0; done < size;) {
    auto read = opened->file->Read(std::span<rex::u8>(bytes.data() + done, size - done), done);
    if (!read || *read == 0) {
      error = std::string(path) + " could not be read";
      return std::nullopt;
    }
    done += *read;
  }
  return bytes;
}

}  // namespace

GameplayQoLStrings GameplayQoLStringsFor(std::string_view language) {
  const localization::QolLanguageText& text = localization::QolTextFor(language);
  return {text.exit_game};
}

uint32_t ReadU32(const std::string& data, size_t at) {
  return uint32_t(uint8_t(data[at])) << 24 | uint32_t(uint8_t(data[at + 1])) << 16 |
         uint32_t(uint8_t(data[at + 2])) << 8 | uint8_t(data[at + 3]);
}

void WriteU32(std::string& data, size_t at, uint32_t value) {
  data[at] = char(uint8_t(value >> 24));
  data[at + 1] = char(uint8_t(value >> 16));
  data[at + 2] = char(uint8_t(value >> 8));
  data[at + 3] = char(uint8_t(value));
}

// The game's script index stores the offset of each 20-byte record header. The header is followed by the
// source, then the NUL-terminated path, then padding; the next header starts at align16(name_end + 4).
struct LuaBundleRecord {
  uint32_t header = 0;
  uint32_t source = 0;
  uint32_t span = 0;
  uint32_t length = 0;
  uint32_t name = 0;
  uint32_t name_end = 0;
};

uint32_t Align4(uint32_t value) { return (value + 3u) & ~3u; }
uint32_t Align16(uint32_t value) { return (value + 15u) & ~15u; }

std::string Hex32(uint32_t value) {
  char text[11];
  std::snprintf(text, sizeof(text), "0x%08X", value);
  return text;
}

uint32_t ReadBundleU32(std::string_view data, size_t at) {
  return uint32_t(uint8_t(data[at])) << 24 | uint32_t(uint8_t(data[at + 1])) << 16 |
         uint32_t(uint8_t(data[at + 2])) << 8 | uint8_t(data[at + 3]);
}

bool ParseLuaBundle(std::string_view text, std::vector<LuaBundleRecord>& records, std::string& error) {
  records.clear();
  uint32_t header = 0x10;
  while (header + 20 <= text.size()) {
    if (records.size() >= 65536) {
      error = "too many Lua records";
      return false;
    }
    const uint32_t w0 = ReadBundleU32(text, header);
    const uint32_t w1 = ReadBundleU32(text, header + 4);
    const uint32_t w2 = ReadBundleU32(text, header + 8);
    const uint32_t w3 = ReadBundleU32(text, header + 12);
    const uint32_t w4 = ReadBundleU32(text, header + 16);
    if (w0 != 0 || w1 != 4 || w2 != 4 || w3 < 4) {
      error = "bad Lua record header";
      return false;
    }
    const uint32_t span = w3 - 4;
    const uint32_t source = header + 20;
    if (source > text.size() || span > text.size() - source) {
      error = "Lua record source is outside the bundle";
      return false;
    }
    const uint32_t name = source + span;
    const size_t nul = text.find('\0', name);
    if (nul == std::string_view::npos || nul == name || nul - name > 512 || w4 > span) {
      error = "bad Lua record name";
      return false;
    }
    records.push_back({header, source, span, w4, name, uint32_t(nul + 1)});
    header = Align16(uint32_t(nul + 1) + 4);
  }
  if (records.empty()) {
    error = "no Lua records";
    return false;
  }
  if (records.back().name_end != text.size()) {
    error = "trailing bytes after the Lua records";
    return false;
  }
  return true;
}

bool ValidatePatchedLuaBundle(std::string_view original, std::string_view patched,
                              const std::vector<LuaBundleRecord>& records, size_t final_index, size_t front_index,
                              const GameplayQoLLuaGrowth& growth, std::string& error) {
  uint32_t shift = 0;
  for (size_t i = 0; i < records.size(); ++i) {
    const uint32_t ins = uint32_t(i == final_index ? growth.final_pause : 0) +
                         uint32_t(i == front_index ? growth.front_end : 0);
    const LuaBundleRecord& record = records[i];
    const uint32_t header = record.header + shift;
    const uint32_t span = record.span + ins;
    const uint32_t length = record.length + ins;
    if (header > patched.size() || patched.size() - header < 20 || span > patched.size() - (header + 20)) {
      error = "patched Lua record " + std::to_string(i) + " is outside the bundle at " + Hex32(header);
      return false;
    }
    if (ReadBundleU32(patched, header) != 0 || ReadBundleU32(patched, header + 4) != 4 ||
        ReadBundleU32(patched, header + 8) != 4 || ReadBundleU32(patched, header + 12) != span + 4 ||
        ReadBundleU32(patched, header + 16) != length) {
      error = "patched Lua record " + std::to_string(i) + " header is inconsistent at " + Hex32(header);
      return false;
    }
    const uint32_t name = header + 20 + span;
    const uint32_t name_length = record.name_end - record.name;
    if (name > patched.size() || name_length > patched.size() - name ||
        std::memcmp(patched.data() + name, original.data() + record.name, name_length) != 0) {
      const std::string expected(original.substr(record.name, name_length - 1));
      const std::string found = name <= patched.size()
                                    ? std::string(patched.substr(name, std::min<size_t>(name_length - 1, 64)))
                                    : std::string();
      error = "patched Lua record " + std::to_string(i) + " name is inconsistent at " + Hex32(name) +
              " (header " + Hex32(header) + ", span " + Hex32(span) + ", shift " + Hex32(shift) + ", ins " +
              Hex32(ins) + "): expected '" + expected + "', found '" + found + "'";
      return false;
    }
    shift += ins;
  }
  if (records.back().name_end + shift != patched.size()) {
    error = "patched Lua bundle has trailing bytes at " + Hex32(uint32_t(patched.size())) + ", expected " +
            Hex32(records.back().name_end + shift);
    return false;
  }
  return true;
}

bool PatchLuaScriptDirectory(std::vector<uint8_t>& package, size_t offset, uint32_t size,
                             const std::vector<LuaBundleRecord>& records, size_t final_index,
                             size_t front_index, const GameplayQoLLuaGrowth& growth, std::string& error) {
  if (offset > package.size() || size > package.size() - offset || size < 12 ||
      (size - 12) / 32 < size_t(records.size())) {
    error = "bad Lua script directory";
    return false;
  }
  const std::span<const uint8_t> bytes(package);
  if (ReadU32(bytes, offset) != 2 || ReadU32(bytes, offset + 4) != 0 ||
      ReadU32(bytes, offset + 8) != uint32_t(records.size())) {
    error = "the Lua script directory does not match the bundle";
    return false;
  }
  uint32_t shift = 0;
  for (size_t i = 0; i < records.size(); ++i) {
    const size_t entry = offset + 12 + i * 32;
    if (entry + 32 > offset + size) {
      error = "the Lua script directory is truncated";
      return false;
    }
    const uint32_t name_end = ReadU32(bytes, entry + 8);
    const uint32_t header = ReadU32(bytes, entry + 12);
    const uint32_t length = ReadU32(bytes, entry + 16);
    const uint32_t duplicate = ReadU32(bytes, entry + 24);
    const uint32_t expected_name_end = i == 0 ? 0 : Align4(records[i - 1].name_end);
    if (header != records[i].header || length != records[i].name_end - records[i].header ||
        duplicate != length || name_end != expected_name_end) {
      error = "the Lua script directory does not match the bundle";
      return false;
    }
    const uint32_t ins = uint32_t(i == final_index ? growth.final_pause : 0) +
                         uint32_t(i == front_index ? growth.front_end : 0);
    WriteU32(package, entry + 8, i == 0 ? 0 : name_end + shift);
    WriteU32(package, entry + 12, header + shift);
    WriteU32(package, entry + 16, length + ins);
    WriteU32(package, entry + 24, length + ins);
    shift += ins;
  }
  return true;
}

struct LuaRecord {
  size_t text = 0;
  size_t meta = 0;
  uint32_t word2 = 0;
  size_t next = 0;
};

bool FindLuaRecord(const std::string& text, std::string_view marker, LuaRecord& record, std::string& error) {
  record.text = text.find(marker);
  if (record.text == std::string::npos || record.text < 16) {
    error = "missing ";
    error += marker;
    return false;
  }
  record.meta = record.text - 16;
  record.word2 = ReadU32(text, record.meta + 12);
  record.next = text.find("Script\\", record.text);
  if (record.next == std::string::npos) {
    error = "missing next record after ";
    error += marker;
    return false;
  }
  return true;
}

bool UpdateLuaRecord(const std::string& text, const LuaRecord& old, size_t source_start, size_t meta, std::string& out,
                     std::string& error, uint32_t* growth = nullptr) {
  if (source_start >= text.size()) {
    error = "record source is outside the bundle";
    return false;
  }
  if (meta + 16 > out.size()) {
    error = "record metadata is outside the bundle";
    return false;
  }
  const size_t next = text.find("Script\\", source_start);
  if (next == std::string::npos) {
    error = "missing next record";
    return false;
  }
  const uint32_t length = uint32_t(next - source_start);
  const uint32_t old_length = uint32_t(old.next - old.text);
  if (length < old_length) {
    error = "record shrank";
    return false;
  }
  if (growth) *growth = length - old_length;
  WriteU32(out, meta + 8, length + 4);
  WriteU32(out, meta + 12, old.word2 + (length - old_length));
  return true;
}

std::string BuildGameplayQoLLua(std::string_view lua, const GameplayQoLStrings& strings, std::string& error,
                                GameplayQoLLuaGrowth* growth) {
  std::string text(lua);
  const std::string strings_block = QolStringsLua(strings);
  const std::string pause_block = QolFinalPauseLua();
  LuaRecord final_record;
  LuaRecord front_record;
  if (!FindLuaRecord(text, kFinalPauseMarker, final_record, error) ||
      !FindLuaRecord(text, kFrontEndMarker, front_record, error)) {
    return {};
  }
  if (!ReplaceOnce(text, kFinalPauseMarker,
                   strings_block + std::string(kFinalPauseMarker) + "\r\n" + pause_block, error, "FinalPauseMenu") ||
      !ReplaceOnce(text, "local buttons = 2", "local buttons = 3", error, "title menu button count") ||
      !ReplaceOnce(text,
                   "self.frontEndMenuButton[2].self:setButtonText(stringTable.lookup(\"sUI_PAUSE_OPTIONS\"))\r\n",
                   "self.frontEndMenuButton[2].self:setButtonText(stringTable.lookup(\"sUI_PAUSE_OPTIONS\"))\r\n"
                   "\t\tself.frontEndMenuButton[3].self:setButtonEvent(\"Fire\",\"QoLExitGameTitle\","
                   "self.frontEndMenuButton[3])\r\n"
                   "\t\tself.frontEndMenuButton[3].self:setButtonText(_G.QoLStrings.exit_game)\r\n",
                   error, "title menu rows") ||
      !ReplaceOnce(text, "function FinalPauseMenu:showPauseMenu( b )\r\n\tif self.pauseMenu.isValid == true then",
                   "function FinalPauseMenu:showPauseMenu( b )\r\n"
                   "\tif self.qolExitTabRoot ~= nil then\r\n"
                   "\t\tlocal group = _G.MenuManager.self.menuGroups[\"PauseMenus\"].self\r\n"
                   "\t\tlocal current = group ~= nil and self.mainInGamePauseMenu ~= nil and "
                   "group:getMenuIndex(self.mainInGamePauseMenu) ~= -1\r\n"
                   "\t\tself.qolExitTabRoot.properties.Color = ((b ~= false) and current) and _G.UI_ON or _G.UI_OFF\r\n"
                   "\tend\r\n"
                   "\tif self.pauseMenu.isValid == true then",
                   error, "pause menu visibility") ||
      !ReplaceOnce(text, "\tself.mainPauseMenu.self:selectItemByNumber(0)\r\n\t_G.MenuManager.self:addMenu(self.mainPauseMenu,\"PauseMenus\")",
                   "\tself:QoLAddExitGameToHQPauseMenu()\r\n"
                   "\tself.mainPauseMenu.self:selectItemByNumber(0)\r\n\t_G.MenuManager.self:addMenu(self.mainPauseMenu,\"PauseMenus\")",
                   error, "HQ pause menu") ||
      !ReplaceOnce(text, "\tself.mainInGamePauseMenu.self:selectItemByNumber(0)\r\n\t_G.MenuManager.self:addMenu(self.mainInGamePauseMenu,\"PauseMenus\")",
                   "\tself:QoLAddExitGameToInGamePauseMenu()\r\n"
                   "\tself.mainInGamePauseMenu.self:selectItemByNumber(0)\r\n\t_G.MenuManager.self:addMenu(self.mainInGamePauseMenu,\"PauseMenus\")",
                   error, "gameplay pause menu")) {
    return {};
  }
  std::string patched = text;
  uint32_t final_growth = 0;
  uint32_t front_growth = 0;
  if (!UpdateLuaRecord(text, final_record, final_record.text, final_record.meta, patched, error, &final_growth)) {
    return {};
  }
  const size_t front_start = text.find(kFrontEndMarker);
  if (front_start == std::string::npos || front_start < 16) {
    error = "missing FrontEndMenu record";
    return {};
  }
  if (!UpdateLuaRecord(text, front_record, front_start, front_start - 16, patched, error, &front_growth)) {
    return {};
  }
  if (growth) {
    growth->final_pause = final_growth;
    growth->front_end = front_growth;
  }
  return patched;
}

GameplayQoLPackage PatchCoreGameCodePackage(std::span<const uint8_t> package, std::string_view language) {
  GameplayQoLPackage result;
  if (package.size() < kDirectoryStart) {
    result.error = "package too small";
    return result;
  }
  const uint32_t count = ReadU32(package, kDirectoryCount);
  if (count == 0 || count > 4096 || kDirectoryStart + size_t(count) * kDirectoryEntrySize > package.size()) {
    result.error = "bad package directory";
    return result;
  }
  const GameplayQoLStrings strings = GameplayQoLStringsFor(language);
  for (size_t i = 0; i < count; ++i) {
    const size_t entry = kDirectoryStart + i * kDirectoryEntrySize;
    const uint32_t offset = ReadU32(package, entry);
    const uint32_t raw_size = ReadU32(package, entry + 4);
    const uint32_t capacity = ReadU32(package, entry + 16);
    if (offset == 0 || capacity == 0 || raw_size == 0 || raw_size > kMaxResource || offset > package.size() ||
        capacity > package.size() - offset) {
      continue;
    }
    std::vector<uint8_t> raw(raw_size);
    mz_ulong raw_length = raw_size;
    if (mz_uncompress(raw.data(), &raw_length, package.data() + offset, capacity) != MZ_OK || raw_length != raw_size) {
      continue;
    }
    const std::string_view text(reinterpret_cast<const char*>(raw.data()), raw.size());
    if (text.find(kFinalPauseMarker) == std::string_view::npos || text.find(kFrontEndMarker) == std::string_view::npos) {
      continue;
    }
    if (text.find("QoLAddExitGameToInGamePauseMenu") != std::string_view::npos) {
      result.package.assign(package.begin(), package.end());
      result.compressed = capacity;
      result.capacity = capacity;
      return result;
    }
    std::string error;
    std::vector<LuaBundleRecord> records;
    if (!ParseLuaBundle(text, records, error)) {
      result.error = error;
      return result;
    }
    const size_t final_source = text.find(kFinalPauseMarker);
    const size_t front_source = text.find(kFrontEndMarker);
    size_t final_index = records.size();
    size_t front_index = records.size();
    for (size_t r = 0; r < records.size(); ++r) {
      if (records[r].source == final_source) final_index = r;
      if (records[r].source == front_source) front_index = r;
    }
    if (final_index == records.size() || front_index == records.size()) {
      result.error = "the Lua menu records are not in the bundle";
      return result;
    }
    GameplayQoLLuaGrowth growth;
    const std::string patched = BuildGameplayQoLLua(text, strings, error, &growth);
    if (patched.empty()) {
      result.error = error;
      return result;
    }
    if (!ValidatePatchedLuaBundle(text, patched, records, final_index, front_index, growth, error)) {
      result.error = error;
      return result;
    }
    std::optional<size_t> directory_entry;
    for (size_t j = 0; j < count && !directory_entry; ++j) {
      const size_t candidate = kDirectoryStart + j * kDirectoryEntrySize;
      const uint32_t dir_offset = ReadU32(package, candidate);
      const uint32_t dir_size = ReadU32(package, candidate + 4);
      const uint32_t dir_count = ReadU32(package, candidate + 12);
      if (dir_offset == 0 || dir_size < 12 || dir_count != uint32_t(records.size()) || dir_offset > package.size() ||
          dir_size > package.size() - dir_offset || dir_size < 12 + records.size() * 32) {
        continue;
      }
      if (ReadU32(package, dir_offset) != 2 || ReadU32(package, dir_offset + 4) != 0 ||
          ReadU32(package, dir_offset + 24) != records[0].header) {
        continue;
      }
      directory_entry = candidate;
    }
    if (!directory_entry) {
      result.error = "the Lua script directory is not in this package";
      return result;
    }
    mz_ulong packed_size = mz_compressBound(mz_ulong(patched.size()));
    std::vector<uint8_t> packed(packed_size);
    if (mz_compress2(packed.data(), &packed_size, reinterpret_cast<const unsigned char*>(patched.data()),
                     mz_ulong(patched.size()), kCompressionLevel) != MZ_OK) {
      result.error = "the patched Lua bundle does not compress";
      return result;
    }
    if (packed_size > capacity) {
      result.error = "the patched Lua bundle takes " + std::to_string(packed_size) + " bytes, the slot holds " +
                     std::to_string(capacity);
      return result;
    }
    result.package.assign(package.begin(), package.end());
    WriteU32(result.package, entry + 4, uint32_t(patched.size()));
    std::fill(result.package.begin() + offset, result.package.begin() + offset + capacity, uint8_t(0));
    std::copy(packed.begin(), packed.begin() + packed_size, result.package.begin() + offset);
    const size_t dir_entry = *directory_entry;
    if (!PatchLuaScriptDirectory(result.package, ReadU32(package, dir_entry), ReadU32(package, dir_entry + 4), records,
                                 final_index, front_index, growth, error)) {
      result.error = error;
      return result;
    }
#ifdef IM2_DEV_QOL_DIAGNOSTICS
    const uint32_t directory_count = ReadU32(package, dir_entry + 12);
    const std::string final_name(
        text.substr(records[final_index].name, records[final_index].name_end - records[final_index].name - 1));
    const std::string front_name(
        text.substr(records[front_index].name, records[front_index].name_end - records[front_index].name - 1));
    REXLOG_INFO("[DEBUG_SAULO][QoL] package prepared: {} Lua records and {} directory entries validated, {} of {} "
                "compressed",
                records.size(), directory_count, packed_size, capacity);
    REXLOG_INFO("[DEBUG_SAULO][QoL] modified Lua records {} at {} (+{} bytes) and {} at {} (+{} bytes)",
                final_name, Hex32(records[final_index].header), growth.final_pause, front_name,
                Hex32(records[front_index].header), growth.front_end);
#endif
    result.compressed = packed_size;
    result.capacity = capacity;
    return result;
  }
  result.error = "the Lua menu bundle is not in this package";
  return result;
}

GameplayQoLLink LinkGameplayQoLPackage(rex::filesystem::IFileSystem& file_system, const std::filesystem::path& cache_dir,
                                       std::string_view language) {
  GameplayQoLLink link;
  std::string error;
  g_exit_overlay_active = false;
  g_exit_requested = false;
  const auto original = ReadGuestFile(file_system, "game:\\DVD_CoreGameCode_ReleaseFinal.pkg", error);
  if (!original) {
    link.summary = error;
    return link;
  }
  const GameplayQoLPackage patched = PatchCoreGameCodePackage(*original, language);
  if (!patched.error.empty()) {
    link.summary = patched.error;
    return link;
  }
  if (cache_dir.empty() || !cache_dir.is_absolute()) {
    link.summary = "no absolute cache folder";
    return link;
  }
  std::error_code ec;
  std::filesystem::create_directories(cache_dir, ec);
  if (ec) {
    link.summary = "cannot create the cache folder: " + ec.message();
    return link;
  }
  const std::filesystem::path file = cache_dir / kCorePackage;
  const std::optional<std::vector<uint8_t>> existing = ReadHostFile(file);
  if (!existing || *existing != patched.package) {
    const std::string_view bytes(reinterpret_cast<const char*>(patched.package.data()), patched.package.size());
    if (!WriteFileAtomic(file, bytes, &error)) {
      link.summary = "cannot write the patched package: " + error;
      return link;
    }
  }
#ifdef IM2_DEV_QOL_DIAGNOSTICS
  REXLOG_INFO("[DEBUG_SAULO][QoL] patched package {} bytes, script directory updated, {} of {} compressed",
              patched.package.size(), patched.compressed, patched.capacity);
#endif
  rex::filesystem::MountEntry mount;
  mount.path = kCoreMountPath;  mount.type = rex::filesystem::ProviderType::kHostDirectory;
  mount.source = cache_dir;
  mount.flags = rex::filesystem::MountFlags::kNone;
  if (auto mounted = file_system.Mount(mount); !mounted) {
    link.summary = "could not mount the overlay: " + mounted.error().GetDescription();
    return link;
  }
  const std::string target = std::string(kCoreMountPath) + "\\" + kCorePackage;
  if (auto linked = file_system.Link(kCorePackagePath, target); !linked) {
    (void)file_system.Unmount(kCoreMountPath);
    link.summary = "could not link the overlay: " + linked.error().GetDescription();
    return link;
  }
  const auto served = ReadGuestFile(file_system, "game:\\DVD_CoreGameCode_ReleaseFinal.pkg", error);
  if (!served || *served != patched.package) {
    (void)file_system.Unlink(kCorePackagePath);
    (void)file_system.Unmount(kCoreMountPath);
    link.summary = served ? "the game's path does not return the patched package" : error;
    return link;
  }
  link.active = true;
  g_exit_overlay_active = true;
#ifdef IM2_DEV_QOL_DIAGNOSTICS
  REXLOG_INFO("[DEBUG_SAULO][QoL] package installed: VFS readback matches the patched package");
  REXLOG_INFO("[DEBUG_SAULO][QoL] Exit Game overlay active: postEvent selection hook and menus enabled");
#endif
  link.summary = "Lua menus extended, " + std::to_string(patched.compressed) + " of " +
                 std::to_string(patched.capacity) + " bytes";
  return link;
}

bool GameplayQoLExitActive() { return g_exit_overlay_active.load(); }

GameplayQoLMenu GameplayQoLExitEventMenu(std::string_view event_name) {
  if (event_name == kExitGameTitleEvent) return GameplayQoLMenu::kTitle;
  if (event_name == kExitGamePauseEvent) return GameplayQoLMenu::kPause;
  if (event_name == kExitGameHeadquartersEvent) return GameplayQoLMenu::kHeadquarters;
  return GameplayQoLMenu::kNone;
}

namespace {

const char* MenuName(GameplayQoLMenu menu) {
  switch (menu) {
    case GameplayQoLMenu::kTitle: return "title";
    case GameplayQoLMenu::kPause: return "in-game pause";
    case GameplayQoLMenu::kHeadquarters: return "headquarters";
    default: return "unknown";
  }
}

}  // namespace

bool ReserveGameplayQoLExitRequest() { return !g_exit_requested.exchange(true); }

bool GameplayQoLReadStringArgument(const uint8_t* base, uint32_t state, int argument, std::string_view* value) {
  if (base == nullptr || state == 0 || argument < 0 || argument > 8) {
    return false;
  }
  auto load = [base](uint32_t address) {
    return rex::memory::load_and_swap<uint32_t>(
        rex::memory::GuestPtr<const uint8_t*>(const_cast<uint8_t*>(base), address));
  };
  const uint32_t top = load(state + 8);
  const uint32_t stack = load(state + 12);
  const uint32_t slot = stack + uint32_t(argument) * 8u;
  if (slot < stack || top <= slot || load(slot + 4) != 4) {
    return false;
  }
  const uint32_t text = load(slot);
  if (text == 0) {
    return false;
  }
  const uint32_t length = load(text + 12);
  if (length > 4096) {
    return false;
  }
  const uint8_t* data = rex::memory::GuestPtr<const uint8_t*>(const_cast<uint8_t*>(base), text + 16);
  if (value != nullptr) {
    *value = std::string_view(reinterpret_cast<const char*>(data), length);
  }
  return true;
}

bool GameplayQoLHandleSelection(std::string_view event_name, bool hook_verified) {
  const GameplayQoLMenu menu = GameplayQoLExitEventMenu(event_name);
  if (menu == GameplayQoLMenu::kNone) {
    return false;
  }
  if (!hook_verified) {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
      REXLOG_WARN("Exit Game: the postEvent fingerprint does not match; the exit rows stay inert");
    }
    return true;
  }
  if (!g_exit_overlay_active.load()) {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
      REXLOG_WARN("Exit Game: selected while the overlay is inactive; ignored");
    }
    return true;
  }
  REXLOG_INFO("[DEBUG_SAULO][QoL] Exit Game menu recognized: {}; row selected; Fire action received",
              MenuName(menu));
  RequestGameplayQoLExit();
  return true;
}

void RequestGameplayQoLExit() {
  if (!g_exit_overlay_active.load()) {
    REXLOG_WARN("Exit Game: ignored because the overlay is not active");
    return;
  }
  if (!ReserveGameplayQoLExitRequest()) {
    return;
  }
  REXLOG_INFO("[DEBUG_SAULO][QoL] Exit Game handler executing; requesting the host exit");
  RequestExit(ExitClassification::kInGameQuit);
  const GameplayQoLHostExit host = g_exit_host.load();
  if (host != nullptr) {
    host();
    return;
  }
  rex::app::RequestShutdown(0);
}

void ConfigureGameplayQoLExitForTest(bool active, GameplayQoLHostExit host_exit) {
  g_exit_overlay_active = active;
  g_exit_host = host_exit;
  g_exit_requested = false;
}

}  // namespace iron_man_2

namespace {

bool EntityPostEventMatches(const uint8_t* base) {
  static const bool matches = MatchesFingerprint(iron_man_2::kEntityPostEventFingerprint, [base](uint32_t address) {
    return rex::memory::load_and_swap<uint32_t>(const_cast<uint8_t*>(base) + address);
  });
  static std::atomic<bool> logged{false};
  if (matches && !logged.exchange(true)) {
#ifdef IM2_DEV_QOL_DIAGNOSTICS
    REXLOG_INFO("[DEBUG_SAULO][QoL] Exit Game postEvent hook verified");
#endif
  }
  return matches;
}

}  // namespace

REX_EXTERN(__imp__sub_82229538);

REX_HOOK_RAW(sub_82229538) {
  std::string_view name;
  if (iron_man_2::GameplayQoLReadStringArgument(base, ctx.r3.u32, 1, &name) &&
      iron_man_2::GameplayQoLExitEventMenu(name) != iron_man_2::GameplayQoLMenu::kNone &&
      iron_man_2::GameplayQoLHandleSelection(name, EntityPostEventMatches(base))) {
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_82229538(ctx, base);
}
