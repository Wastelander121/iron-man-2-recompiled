#pragma once

#include <string>

namespace iron_man_2 {

// What the output could do, as a launcher or test supplies it. Nothing here reads or changes the system's HDR setting.
struct DisplayCapabilities {
  bool hdr10_output = false;
  bool float_render_targets = false;
};

enum class HdrBlocker {
  kNone,
  kNoGameEvidence,   // the guest's render targets are 8 bit: no HDR scene data exists to present
  kNoOutputSupport,  // the display or swap chain cannot take HDR10
  kNotImplemented,   // no tone mapping or swap chain path is in the runtime
};

// The game renders to 8-bit RGBA and 10-bit 2_10_10_10 targets; no scene-referred values are available to tone map, so
// HDR output would only be an SDR picture in an HDR container. The verdict stays SDR until runtime evidence says
// otherwise (patch 0197 keeps 2_10_10_10 exact, which is not HDR).
struct HdrDecision {
  bool enabled = false;
  HdrBlocker blocker = HdrBlocker::kNoGameEvidence;
};

inline constexpr bool kGameHdrEvidence = false;
inline constexpr bool kRuntimeHdrPath = false;

inline HdrDecision DecideHdr(const DisplayCapabilities& capabilities, bool requested) {
  if (!kGameHdrEvidence) {
    return {false, HdrBlocker::kNoGameEvidence};
  }
  if (!capabilities.hdr10_output) {
    return {false, HdrBlocker::kNoOutputSupport};
  }
  if (!kRuntimeHdrPath) {
    return {false, HdrBlocker::kNotImplemented};
  }
  return {requested, HdrBlocker::kNone};
}

inline const char* HdrBlockerText(HdrBlocker blocker) {
  switch (blocker) {
    case HdrBlocker::kNoGameEvidence:
      return "the game renders 8-bit and 10-bit SDR targets";
    case HdrBlocker::kNoOutputSupport:
      return "the output has no HDR10 support";
    case HdrBlocker::kNotImplemented:
      return "no HDR presentation path in this runtime";
    default:
      return "";
  }
}

inline std::string HdrLogText(const HdrDecision& decision) {
  return decision.enabled ? "HDR10" : std::string("SDR sRGB (") + HdrBlockerText(decision.blocker) + ")";
}

}  // namespace iron_man_2
