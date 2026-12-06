#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "internal_render_scale.h"

namespace iron_man_2 {

enum class GraphicsBackend { kDirect3D12, kVulkan };

#if defined(_WIN32)
inline constexpr GraphicsBackend kHostBackend = GraphicsBackend::kDirect3D12;
#else
inline constexpr GraphicsBackend kHostBackend = GraphicsBackend::kVulkan;
#endif

// The spatial upscalers the presenter runs on the finished guest picture (patches 0201 to 0204). None of them is
// temporal: they use one frame and no motion vectors or depth.
enum class Upscaler { kOff, kFsr1, kCas, kNis };

inline constexpr char kUpscalerSetting[] = "iron_man_2_upscaler";
inline constexpr char kUpscalerSharpnessSetting[] = "iron_man_2_upscaler_sharpness";

struct UpscalerInfo {
  Upscaler upscaler;
  const char* key;             // the iron_man_2_upscaler value
  const char* label;
  const char* present_effect;  // the SDK's present_effect value
  bool d3d12_only;
};

inline constexpr UpscalerInfo kUpscalers[] = {
    {Upscaler::kOff, "off", "Off", "bilinear", false},
    {Upscaler::kFsr1, "fsr", "AMD FSR 1", "fsr", false},
    {Upscaler::kCas, "cas", "AMD CAS", "cas", false},
    {Upscaler::kNis, "nis", "NVIDIA NIS", "nis", true},
};

using UpscalerMask = uint32_t;

constexpr UpscalerMask UpscalerBit(Upscaler upscaler) {
  return UpscalerMask(1) << unsigned(upscaler);
}

inline const UpscalerInfo& UpscalerInfoFor(Upscaler upscaler) {
  for (const UpscalerInfo& info : kUpscalers) {
    if (info.upscaler == upscaler) {
      return info;
    }
  }
  return kUpscalers[0];
}

// What the installed runtime can run: Off always, and a method when the backend has it and the runtime's present_effect
// accepts its value (a stock runtime accepts only bilinear).
inline UpscalerMask AvailableUpscalers(GraphicsBackend backend, std::span<const std::string_view> present_effects) {
  UpscalerMask available = UpscalerBit(Upscaler::kOff);
  for (const UpscalerInfo& info : kUpscalers) {
    if (info.upscaler == Upscaler::kOff || (info.d3d12_only && backend != GraphicsBackend::kDirect3D12)) {
      continue;
    }
    if (std::find(present_effects.begin(), present_effects.end(), std::string_view(info.present_effect)) !=
        present_effects.end()) {
      available |= UpscalerBit(info.upscaler);
    }
  }
  return available;
}

// Why the method in use is not the one the player asked for.
enum class UpscalerFallback {
  kNone,
  kUnrecognizedValue,     // a name no version of this port offered
  kTemporalNotSupported,  // dlss, fsr2 or fsr3: their game inputs are not validated (see TemporalUpscalerAvailable)
  kUnavailable,           // a real method this backend or runtime does not have
};

struct UpscalerChoice {
  Upscaler requested = Upscaler::kOff;
  Upscaler effective = Upscaler::kOff;
  UpscalerFallback fallback = UpscalerFallback::kNone;
};

inline bool IsTemporalUpscalerKey(std::string_view value) {
  return value == "dlss" || value == "fsr2" || value == "fsr3";
}

// The saved value is never rewritten: an unknown, temporal or unavailable one only means Off for this run, and a method
// that becomes available again is used again.
inline UpscalerChoice ResolveUpscaler(std::string_view saved, UpscalerMask available) {
  if (saved.empty()) {
    return {};
  }
  for (const UpscalerInfo& info : kUpscalers) {
    if (saved == info.key) {
      const bool usable = (available & UpscalerBit(info.upscaler)) != 0;
      return {info.upscaler, usable ? info.upscaler : Upscaler::kOff,
              usable ? UpscalerFallback::kNone : UpscalerFallback::kUnavailable};
    }
  }
  return {Upscaler::kOff, Upscaler::kOff,
          IsTemporalUpscalerKey(saved) ? UpscalerFallback::kTemporalNotSupported : UpscalerFallback::kUnrecognizedValue};
}

inline const char* UpscalerFallbackText(UpscalerFallback fallback) {
  switch (fallback) {
    case UpscalerFallback::kUnrecognizedValue:
      return "unrecognized value";
    case UpscalerFallback::kTemporalNotSupported:
      return "temporal upscalers need game inputs that are not validated";
    case UpscalerFallback::kUnavailable:
      return "not available on this backend or runtime";
    default:
      return "";
  }
}

// Temporal upscaling (DLSS, FSR 3.1) needs every one of these from the game's own frame. None is established: the
// guest's swap texture is the finished picture with the HUD in it, no motion vector or jitter source is identified, and
// no depth target is tied to a resolve. An entry turns true only with evidence from the game's real data.
struct TemporalInput {
  const char* name;
  bool validated;
  const char* evidence;
};

inline constexpr TemporalInput kTemporalInputs[] = {
    {"scene color without HUD", false, "the swap texture is the composed front buffer"},
    {"motion vectors", false, "no motion vector render target is identified"},
    {"depth", false, "the depth buffer is not tied to the scene resolve"},
    {"jitter", false, "the projection is not accessible without guest hooks"},
    {"exposure", false, "no exposure value is identified"},
    {"history reset signals", false, "camera cuts and loads are not identified"},
};

constexpr bool TemporalUpscalerAvailable() {
  for (const TemporalInput& input : kTemporalInputs) {
    if (!input.validated) {
      return false;
    }
  }
  return true;
}

// Sharpness is one launcher slider whose value 0 to 100 each method reads on its own scale. -1 (unset) keeps the
// method's own default.
inline constexpr int kSharpnessUnset = -1;

inline int ParseSharpness(std::string_view value) {
  int sharpness = kSharpnessUnset;
  const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), sharpness);
  const bool valid = error == std::errc() && end == value.data() + value.size() && sharpness >= 0 && sharpness <= 100;
  return valid ? sharpness : kSharpnessUnset;
}

// The presenter's own defaults, as a percentage of each method's range.
constexpr int DefaultSharpnessPercent(Upscaler upscaler) {
  switch (upscaler) {
    case Upscaler::kFsr1:
      return 90;  // present_fsr_sharpness_reduction 0.2 of 0 to 2 stops (AMD's sample)
    case Upscaler::kNis:
      return 50;  // NVIDIA's slider default
    default:
      return 0;  // present_cas_additional_sharpness 0 of 0 to 1
  }
}

constexpr int SharpnessPercentFor(Upscaler upscaler, int saved) {
  return saved >= 0 && saved <= 100 ? saved : DefaultSharpnessPercent(upscaler);
}

// The three present_* values for a slider position; each is read only by its own method.
struct PresentSharpness {
  double fsr_reduction_stops;  // present_fsr_sharpness_reduction: less reduction is sharper
  double cas_additional;       // present_cas_additional_sharpness
  double nis;                  // present_nis_sharpness
};

constexpr PresentSharpness PresentSharpnessFor(Upscaler upscaler, int saved) {
  const double fraction = double(SharpnessPercentFor(upscaler, saved)) / 100.0;
  return {2.0 * (1.0 - fraction), fraction, fraction};
}

// The Internal render resolution draws the host render targets smaller and the resolves bilinearly stretch them back to
// the render resolution, so an upscaler after it would scale an already scaled picture: it uses the full resolution.
constexpr int EffectiveInternalRenderScale(Upscaler effective, int requested_percent) {
  return effective == Upscaler::kOff ? NormalizeInternalRenderScale(requested_percent) : kInternalRenderScaleNative;
}

struct PixelSize {
  uint32_t width = 0;
  uint32_t height = 0;
  constexpr bool operator==(const PixelSize&) const = default;
};

// The rectangle a 16:9 guest picture takes in a window: the largest that fits, centered, so the window's remaining
// bars are never scaled (Presenter's FitGuestOutput).
inline PixelSize FitGuestOutputSize(PixelSize window) {
  if (!window.width || !window.height) {
    return {};
  }
  const uint64_t wide = uint64_t(window.height) * kPresentedWidth;
  const uint64_t tall = uint64_t(window.width) * kPresentedHeight;
  if (wide <= tall) {
    return {uint32_t(wide / kPresentedHeight), window.height};
  }
  return {window.width, uint32_t(tall / kPresentedWidth)};
}

// The presenter's render target limit; larger intermediate images are clamped to it.
inline constexpr uint32_t kMaxPresenterDimension = 16384;

// The sizes between the guest and the window. The guest draws 1280x720; the Render resolution multiplies it into the
// image the presenter receives (the resolve target), the Internal render resolution only sizes the host render targets
// inside that, and the upscaler fills the rectangle the guest picture takes in the window.
struct GraphicsSizes {
  PixelSize guest;
  PixelSize render;          // the guest output image, what an upscaler reads
  PixelSize host_internal;   // what the GPU draws before the resolve
  PixelSize upscaler_output; // the fitted guest rectangle in the window
  bool valid = false;
  bool upscaled_twice = false;
};

inline GraphicsSizes ComputeGraphicsSizes(int resolution_scale, int internal_percent, Upscaler effective,
                                          PixelSize fitted_output) {
  GraphicsSizes sizes;
  sizes.guest = {uint32_t(kPresentedWidth), uint32_t(kPresentedHeight)};
  const int scale = SupportedResolutionScale(resolution_scale);
  const int percent = EffectiveInternalRenderScale(effective, internal_percent);
  sizes.render = {uint32_t(kPresentedWidth * scale), uint32_t(kPresentedHeight * scale)};
  sizes.host_internal = {uint32_t(InternalRenderWidth(scale, percent)), uint32_t(InternalRenderHeight(scale, percent))};
  sizes.upscaler_output = fitted_output;
  sizes.valid = fitted_output.width > 0 && fitted_output.height > 0 && fitted_output.width <= kMaxPresenterDimension &&
                fitted_output.height <= kMaxPresenterDimension;
  sizes.upscaled_twice =
      effective != Upscaler::kOff && (sizes.host_internal.width < sizes.render.width || sizes.host_internal.height < sizes.render.height);
  return sizes;
}

// The presenter's pass chain for a guest output image and the rectangle it fills (Presenter::GetGuestOutputPaintFlow of
// patches 0201 and 0204): EASU, NVScaler and CAS only scale 2x per pass.
enum class PassKind { kBilinear, kCasSharpen, kCasResample, kFsrEasu, kFsrRcas, kNisScale, kNisSharpen };

struct Pass {
  PassKind kind = PassKind::kBilinear;
  PixelSize size;
};

inline constexpr size_t kMaxFsrPasses = 4;
inline constexpr size_t kMaxChainPasses = kMaxFsrPasses + 2;

struct PassChain {
  std::array<Pass, kMaxChainPasses> passes{};
  size_t count = 0;
  bool valid = false;
};

inline const char* PassKindText(PassKind kind) {
  switch (kind) {
    case PassKind::kBilinear:
      return "bilinear";
    case PassKind::kCasSharpen:
      return "cas sharpen";
    case PassKind::kCasResample:
      return "cas resample";
    case PassKind::kFsrEasu:
      return "fsr easu";
    case PassKind::kFsrRcas:
      return "fsr rcas";
    case PassKind::kNisScale:
      return "nis scale";
    case PassKind::kNisSharpen:
      return "nis sharpen";
  }
  return "";
}

namespace detail {

constexpr uint32_t DoubledUpTo(uint32_t size, uint32_t limit) {
  return uint32_t(std::min<uint64_t>(uint64_t(size) * 2, limit));
}

inline void Push(PassChain& chain, PassKind kind, PixelSize size) {
  chain.passes[chain.count++] = {kind, size};
}

}  // namespace detail

inline PassChain PlanPassChain(Upscaler upscaler, PixelSize input, PixelSize output) {
  PassChain chain;
  if (!input.width || !input.height || !output.width || !output.height) {
    return chain;
  }
  const PixelSize clamped{std::min(output.width, kMaxPresenterDimension), std::min(output.height, kMaxPresenterDimension)};
  PixelSize last = input;
  const bool upscales = last.width < clamped.width || last.height < clamped.height;
  switch (upscaler) {
    case Upscaler::kNis: {
      size_t scale_passes = 0;
      while (scale_passes < kMaxFsrPasses && (last.width < clamped.width || last.height < clamped.height)) {
        last = {std::max(last.width, detail::DoubledUpTo(last.width, clamped.width)),
                std::max(last.height, detail::DoubledUpTo(last.height, clamped.height))};
        detail::Push(chain, PassKind::kNisScale, last);
        ++scale_passes;
      }
      if (!scale_passes) {
        detail::Push(chain, PassKind::kNisSharpen, last);
      }
      detail::Push(chain, PassKind::kBilinear, output);
      chain.valid = true;
      return chain;
    }
    case Upscaler::kFsr1:
      if (upscales) {
        size_t easu_passes = 0;
        while (easu_passes < kMaxFsrPasses && (last.width < clamped.width || last.height < clamped.height)) {
          last = {detail::DoubledUpTo(last.width, clamped.width), detail::DoubledUpTo(last.height, clamped.height)};
          detail::Push(chain, PassKind::kFsrEasu, last);
          ++easu_passes;
        }
        detail::Push(chain, PassKind::kFsrRcas, last);
        break;
      }
      [[fallthrough]];  // nothing to upscale: the presenter's CAS branch sharpens or downsamples
    case Upscaler::kCas: {
      const PixelSize before = last;
      last = {detail::DoubledUpTo(last.width, output.width), detail::DoubledUpTo(last.height, output.height)};
      detail::Push(chain, last == before ? PassKind::kCasSharpen : PassKind::kCasResample, last);
      break;
    }
    case Upscaler::kOff:
      break;
  }
  if (!chain.count || chain.passes[chain.count - 1].size != output) {
    if (chain.count) {
      PixelSize& stretched = chain.passes[chain.count - 1].size;
      stretched = {std::min(stretched.width, kMaxPresenterDimension), std::min(stretched.height, kMaxPresenterDimension)};
    }
    detail::Push(chain, PassKind::kBilinear, output);
  }
  chain.valid = true;
  return chain;
}

inline std::string SizeText(PixelSize size) {
  return std::to_string(size.width) + "x" + std::to_string(size.height);
}

inline std::string UpscalingText(const UpscalerChoice& choice) {
  std::string text = UpscalerInfoFor(choice.effective).label;
  if (choice.requested != choice.effective) {
    text += " (requested " + std::string(UpscalerInfoFor(choice.requested).label) + ", " +
            UpscalerFallbackText(choice.fallback) + ")";
  } else if (choice.fallback == UpscalerFallback::kUnrecognizedValue ||
             choice.fallback == UpscalerFallback::kTemporalNotSupported) {
    text += std::string(" (saved value: ") + UpscalerFallbackText(choice.fallback) + ")";
  }
  return text;
}

}  // namespace iron_man_2
