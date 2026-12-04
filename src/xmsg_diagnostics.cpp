#include "xmsg_diagnostics.h"

#include <cstdint>
#include <cstring>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>

namespace iron_man_2 {
namespace {

constexpr uint32_t kXGIUserWriteAchievementsAddr = 0x8242FD28u;

using PPCFunc = void (*)(PPCContext&, uint8_t*);

template <typename T>
T LoadBE(const uint8_t* base, uint32_t addr) {
  T v;
  std::memcpy(&v, base + addr, sizeof(v));
  return std::byteswap(v);
}

PPCFunc g_original_sub_8242FD28 = nullptr;

void XGIUserWriteAchievementsHook(PPCContext& ctx, uint8_t* base) {
  const uint32_t buffer_ptr = ctx.r4.u32;
  uint32_t achievement_id = 0;
  if (buffer_ptr) {
    achievement_id = LoadBE<uint32_t>(base, buffer_ptr);
  }
  REXLOG_INFO("[DEBUG_SAULO][Achievement] XGIUserWriteAchievements: id={} buffer={:08X}",
              achievement_id, buffer_ptr);

  if (g_original_sub_8242FD28) {
    g_original_sub_8242FD28(ctx, base);
  }

  REXLOG_INFO("[DEBUG_SAULO][Achievement] XGIUserWriteAchievements: result={}", ctx.r3.u32);
}

}  // namespace

void InstallAchievementDiagnostics() {
  auto* ks = rex::system::kernel_state();
  if (!ks) return;
  auto* dispatcher = ks->function_dispatcher();
  if (!dispatcher) return;

  g_original_sub_8242FD28 =
      dispatcher->GetFunction(kXGIUserWriteAchievementsAddr);
  if (g_original_sub_8242FD28) {
    dispatcher->SetFunction(kXGIUserWriteAchievementsAddr, &XGIUserWriteAchievementsHook);
    REXLOG_INFO("IM2: hooked sub_8242FD28 (XGIUserWriteAchievements) at {:08X}",
                kXGIUserWriteAchievementsAddr);
  }
}

}  // namespace iron_man_2
