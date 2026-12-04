#include "profile_fix.h"

#include <bit>
#include <cstdint>
#include <cstring>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/user_profile.h>

namespace iron_man_2 {
namespace {

// X_USER_PROFILE_SETTING layout (40 bytes, big-endian fields):
//   off 0:  from        (source)
//   off 4:  unk04
//   off 8:  xuid        (uint64)
//   off 16: setting_id
//   off 20: unk14
//   off 24: data (16 bytes)
//     off 24: type
//     off 32: binary.size
//     off 36: binary.ptr
constexpr uint32_t kXamUserReadProfileSettingsAddr = 0x8283F3B4u;
constexpr uint32_t kErrorSuccess = 0;
constexpr uint32_t kSettingSize = 0x28;  // sizeof(X_USER_PROFILE_SETTING)
constexpr uint32_t kMaxSettings = 32;
constexpr uint32_t kSourceNoValue = 0;
constexpr uint32_t kSourceDefault = 1;

using PPCFunc = void (*)(PPCContext&, uint8_t*);

template <typename T>
T LoadBE(const uint8_t* base, uint32_t addr) {
  T v;
  std::memcpy(&v, base + addr, sizeof(v));
  return std::byteswap(v);
}

template <typename T>
void StoreBE(uint8_t* base, uint32_t addr, T v) {
  v = std::byteswap(v);
  std::memcpy(base + addr, &v, sizeof(v));
}

PPCFunc g_original_xam_user_read_profile_settings = nullptr;

void XamUserReadProfileSettingsHook(PPCContext& ctx, uint8_t* base) {
  if (g_original_xam_user_read_profile_settings) {
    g_original_xam_user_read_profile_settings(ctx, base);
  }

  // Only fix complete (synchronous) responses. Async completions are handled
  // by ReXGlue's own completion path; do not modify in-flight results.
  const uint32_t result = ctx.r3.u32;
  const uint32_t buffer = ctx.r8.u32;
  if (!buffer || result != kErrorSuccess) return;

  auto* ks = rex::system::kernel_state();
  auto* profile = ks ? ks->user_profile() : nullptr;
  if (!profile) return;
  const uint64_t xuid = profile->xuid();

  const uint32_t count = LoadBE<uint32_t>(base, buffer);
  const uint32_t settings = LoadBE<uint32_t>(base, buffer + 4);
  if (!settings || count > kMaxSettings) return;

  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t entry = settings + i * kSettingSize;
    const uint32_t source = LoadBE<uint32_t>(base, entry);
    const bool title_specific = (LoadBE<uint32_t>(base, entry + 16) & 0x3F00) == 0x3F00;
    if (!title_specific) continue;

    // Fix unset title-specific settings to report as default (source).
    if (source == kSourceNoValue) {
      StoreBE<uint32_t>(base, entry, kSourceDefault);
    }

    // Fill XUID for title-specific settings that have none.
    if (LoadBE<uint64_t>(base, entry + 8) == 0) {
      StoreBE<uint64_t>(base, entry + 8, xuid);
    }
  }
}

}  // namespace

void InstallProfileFix() {
  auto* ks = rex::system::kernel_state();
  if (!ks) return;
  auto* dispatcher = ks->function_dispatcher();
  if (!dispatcher) return;

  g_original_xam_user_read_profile_settings =
      dispatcher->GetFunction(kXamUserReadProfileSettingsAddr);
  if (g_original_xam_user_read_profile_settings) {
    dispatcher->SetFunction(kXamUserReadProfileSettingsAddr, &XamUserReadProfileSettingsHook);
    REXLOG_INFO("IM2: hooked XamUserReadProfileSettings at {:08X}", kXamUserReadProfileSettingsAddr);
  }
}

}  // namespace iron_man_2
