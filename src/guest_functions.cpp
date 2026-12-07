#include "guest_functions.h"

#include <cstdint>
#include <cstdio>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <rex/ppc/context.h>
#include <rex/kernel/thread_state.h>
#include <rex/ppc/recompiled_code.h>

#include "crash_report.h"

namespace iron_man_2 {
namespace {

const PPCFuncMapping* g_mappings = nullptr;

void NameGuestFunction(uint32_t guest_address, CrashGuestRef* out) {
  out->address = guest_address;
  std::snprintf(out->name, sizeof(out->name), "sub_%08X", guest_address);
  out->known = true;
}

void DescribeIndirectTarget(CrashPpcState* out) {
  const uint32_t target = out->last_indirect_target;
  if (target == 0 || g_mappings == nullptr) {
    return;
  }
  uint32_t previous = 0;
  uint32_t next = 0;
  for (const PPCFuncMapping* mapping = g_mappings; mapping->address != 0 || mapping->host != nullptr; ++mapping) {
    if (mapping->host == nullptr) {
      continue;
    }
    const uint32_t guest = static_cast<uint32_t>(mapping->address);
    if (guest == target) {
      out->last_indirect_registered = true;
      return;
    }
    if (guest < target && guest > previous) {
      previous = guest;
    } else if (guest > target && (next == 0 || guest < next)) {
      next = guest;
    }
  }
  if (previous != 0) {
    NameGuestFunction(previous, &out->target_previous);
  }
  if (next != 0) {
    NameGuestFunction(next, &out->target_next);
  }
}

void CapturePpcState(CrashPpcState* out) {
  if (out == nullptr) {
    return;
  }
  auto* thread_state = rex::kernel::ThreadState::Get();
  if (thread_state == nullptr) {
    return;
  }
  PPCContext* ctx = thread_state->GetContext();
  if (ctx == nullptr) {
    return;
  }
  const PPCRegister* const regs[kCrashReportMaxGprs] = {
      &ctx->r0,  &ctx->r1,  &ctx->r2,  &ctx->r3,  &ctx->r4,  &ctx->r5,  &ctx->r6,  &ctx->r7,
      &ctx->r8,  &ctx->r9,  &ctx->r10, &ctx->r11, &ctx->r12, &ctx->r13, &ctx->r14, &ctx->r15,
      &ctx->r16, &ctx->r17, &ctx->r18, &ctx->r19, &ctx->r20, &ctx->r21, &ctx->r22, &ctx->r23,
      &ctx->r24, &ctx->r25, &ctx->r26, &ctx->r27, &ctx->r28, &ctx->r29, &ctx->r30, &ctx->r31};
  out->valid = true;
  for (size_t i = 0; i < kCrashReportMaxGprs; ++i) {
    out->gpr[i] = regs[i]->u32;
  }
  out->lr = static_cast<uint32_t>(ctx->lr);
  out->ctr = ctx->ctr.u32;
  out->cr = (ctx->cr0.GetRaw() << 28) | (ctx->cr1.GetRaw() << 24) | (ctx->cr2.GetRaw() << 20) |
            (ctx->cr3.GetRaw() << 16) | (ctx->cr4.GetRaw() << 12) | (ctx->cr5.GetRaw() << 8) |
            (ctx->cr6.GetRaw() << 4) | ctx->cr7.GetRaw();
  out->xer = (uint32_t(ctx->xer.so) << 31) | (uint32_t(ctx->xer.ov) << 30) |
             (uint32_t(ctx->xer.ca) << 29);
  out->fpscr = ctx->fpscr.csr;
  out->f31 = ctx->f31.u64;
  out->last_indirect_target = ctx->last_indirect_target;
  DescribeIndirectTarget(out);
}

void ResolveGuestFunction(uint64_t host_address, CrashGuestRef* out) {
  if (out == nullptr || g_mappings == nullptr || host_address == 0) {
    return;
  }
  uint64_t function_start = host_address;
#if defined(_WIN32) && defined(_M_X64)
  DWORD64 image_base = 0;
  if (const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(host_address, &image_base, nullptr); entry != nullptr) {
    function_start = image_base + entry->BeginAddress;
  }
#endif
  const PPCFuncMapping* match = nullptr;
  bool ambiguous = false;
  for (const PPCFuncMapping* mapping = g_mappings; mapping->address != 0 || mapping->host != nullptr; ++mapping) {
    if (mapping->host == nullptr || reinterpret_cast<uint64_t>(mapping->host) != function_start) {
      continue;
    }
    if (match != nullptr) {
      ambiguous = true;
      break;
    }
    match = mapping;
  }
  if (match == nullptr || ambiguous) {
    return;
  }
  NameGuestFunction(static_cast<uint32_t>(match->address), out);
}

}  // namespace

void InstallGuestFunctionTable(const PPCFuncMapping* mappings) {
  g_mappings = mappings;
  SetCrashGuestFunctionResolver(&ResolveGuestFunction);
  SetCrashPpcStateProvider(&CapturePpcState);
}

}  // namespace iron_man_2
