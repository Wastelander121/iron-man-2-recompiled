#include "build_locators.h"

#include <algorithm>
#include <cstdio>

#include "frame_rate.h"
#include "skip_intro.h"
#include "ultrawide_diagnostics.h"

namespace iron_man_2::locators {
namespace {

using Clock = std::chrono::steady_clock;
constexpr size_t kCheckEvery = 1u << 14;

uint32_t Be32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

template <size_t N>
Spec FromFingerprint(const char* name, const char* feature, const std::array<GuestWord, N>& words, const char* abi) {
  Spec spec{name, feature, words.front().address, {}, abi};
  for (const GuestWord& word : words) {
    spec.words.push_back({word.address - spec.address, word.value, RelocationMask(word.value)});
  }
  return spec;
}

std::string Hex(uint32_t value) {
  char text[16];
  std::snprintf(text, sizeof(text), "0x%08X", value);
  return text;
}

bool Inside(std::span<const Range> ranges, uint32_t address, uint32_t size) {
  return std::any_of(ranges.begin(), ranges.end(), [&](const Range& r) {
    return address >= r.begin && address <= r.end && size <= r.end - address;
  });
}

}  // namespace

const char* StatusName(Status status) {
  switch (status) {
    case Status::kExactMatch: return "EXACT_MATCH";
    case Status::kUniqueCandidate: return "UNIQUE_CANDIDATE";
    case Status::kAbiUnverified: return "ABI_UNVERIFIED";
    case Status::kAmbiguous: return "AMBIGUOUS";
    case Status::kMissing: return "MISSING";
    case Status::kFingerprintMismatch: return "FINGERPRINT_MISMATCH";
    case Status::kNotAnalyzable: return "NOT_ANALYZABLE";
  }
  return "NOT_ANALYZABLE";
}

uint32_t RelocationMask(uint32_t instruction) {
  const uint32_t opcode = instruction >> 26;
  const uint32_t ra = (instruction >> 16) & 0x1F;
  if (opcode == 18) {
    return 0xFC000003u;
  }
  if (opcode == 16) {
    return 0xFFFF0003u;
  }
  if ((opcode == 14 || opcode == 15) && ra > 1) {
    return 0xFFFF0000u;
  }
  return 0xFFFFFFFFu;
}

const std::vector<Spec>& ProductionSpecs() {
  static const std::vector<Spec> specs = {
      FromFingerprint("flip callback", "Experimental frame rate", kFlipCallbackFingerprint,
                      "r3: flip argument, interval in bits 8-11; only those bits change"),
      FromFingerprint("movie play", "Skip Intro", kMoviePlayFingerprint,
                      "r3 movie, r4 request (+0 name, +4 width, +8 height); r3 = 0 is the not-started path"),
      FromFingerprint("back buffer creation", "Ultrawide diagnostics", kBackBufferFingerprint, "r3 width, r4 height"),
      FromFingerprint("render target", "Ultrawide diagnostics", kRenderTargetFingerprint, "r3 width, r4 height"),
      FromFingerprint("perspective projection", "Ultrawide diagnostics", kProjectionFingerprint,
                      "r3 matrix, f1 vertical FOV, f2 inverse aspect, f3 near, f4 far"),
      FromFingerprint("2D canvas", "Ultrawide diagnostics", kCanvasFingerprint, "size floats at +48 and +52"),
  };
  return specs;
}

std::vector<Range> ExecutableRanges(const xex::Header& header, const xex::Pe& pe, uint32_t base) {
  std::vector<Range> ranges;
  if (pe.valid) {
    for (const xex::Section& section : pe.sections) {
      const uint64_t begin = uint64_t(base) + section.virtual_address;
      const uint64_t end = begin + section.virtual_size;
      if (section.Executable() && section.virtual_size > 0 && end <= 0xFFFFFFFFull) {
        ranges.push_back({uint32_t(begin), uint32_t(end)});
      }
    }
    return ranges;
  }
  const uint64_t page = header.PageSize();
  for (const xex::PageRun& run : header.pages) {
    const uint64_t begin = base + uint64_t(run.first_page) * page;
    const uint64_t end = begin + uint64_t(run.pages) * page;
    if (run.type == 1 && end <= 0xFFFFFFFFull) {
      ranges.push_back({uint32_t(begin), uint32_t(end)});
    }
  }
  return ranges;
}

Scan Locate(const xex::Image& image, std::span<const Range> executable, std::span<const Spec> specs,
            std::span<const xex::FunctionEntry> functions, const Limits& limits, const xex::Cancelled& cancelled) {
  Scan scan;
  const auto not_analyzable = [&](const std::string& reason) {
    for (const Spec& spec : specs) {
      scan.results.push_back({&spec, Status::kNotAnalyzable, 0, 0, {}, reason});
    }
    return scan;
  };
  if (!image.ok) {
    return not_analyzable("no decoded image: " + (image.error.empty() ? std::string("not decoded") : image.error));
  }
  if (specs.size() > limits.max_specs) {
    return not_analyzable("more locators than the limit");
  }
  const uint64_t image_end = uint64_t(image.base) + image.bytes.size();
  std::vector<Range> ranges;
  for (const Range& range : executable) {
    const uint64_t begin = std::max<uint64_t>(range.begin, image.base);
    const uint64_t end = std::min<uint64_t>(range.end, image_end);
    if (begin < end) {
      ranges.push_back({uint32_t(begin), uint32_t(end)});
    }
  }
  const auto word_at = [&](uint32_t address) { return Be32(&image.bytes[address - image.base]); };
  const Clock::time_point deadline = Clock::now() + limits.budget;

  for (const Spec& spec : specs) {
    Result result{&spec, Status::kNotAnalyzable, 0, 0, {}, {}};
    if (spec.words.empty() || spec.words.front().offset != 0) {
      result.reason = "the locator has no first word";
      scan.results.push_back(std::move(result));
      continue;
    }
    uint32_t span_bytes = 0;
    for (const Word& word : spec.words) {
      span_bytes = std::max(span_bytes, word.offset + 4);
    }
    const bool aligned = spec.address % 4 == 0;
    bool stopped = false;
    size_t steps = 0;
    for (const Range& range : ranges) {
      for (uint64_t at = (uint64_t(range.begin) + 3) & ~uint64_t(3); at + span_bytes <= range.end; at += 4) {
        if (++steps % kCheckEvery == 0) {
          if (cancelled && cancelled()) {
            scan.cancelled = stopped = true;
          } else if (Clock::now() > deadline || scan.bytes_scanned > limits.max_bytes) {
            scan.limited = stopped = true;
          }
          if (stopped) {
            break;
          }
        }
        scan.bytes_scanned += 4;
        const uint32_t address = uint32_t(at);
        const bool masked = std::all_of(spec.words.begin(), spec.words.end(), [&](const Word& word) {
          return ((word_at(address + word.offset) ^ word.value) & word.mask) == 0;
        });
        if (!masked) {
          continue;
        }
        Candidate candidate{address, std::all_of(spec.words.begin(), spec.words.end(), [&](const Word& word) {
                              return word_at(address + word.offset) == word.value;
                            })};
        if (!functions.empty()) {
          const auto entry = std::lower_bound(functions.begin(), functions.end(), address,
                                              [](const xex::FunctionEntry& f, uint32_t a) { return f.begin < a; });
          if (entry == functions.end() || entry->begin != address || entry->length < span_bytes) {
            ++result.rejected;
            continue;
          }
          candidate.extent = entry->length;
        }
        if (result.candidates.size() < limits.max_kept) {
          result.candidates.push_back(candidate);
        }
        ++result.count;
      }
      if (stopped) {
        break;
      }
    }
    if (stopped) {
      const std::string reason = scan.cancelled ? "cancelled" : "scan limit reached";
      for (size_t i = scan.results.size(); i < specs.size(); ++i) {
        scan.results.push_back({&specs[i], Status::kNotAnalyzable, 0, 0, {}, reason});
      }
      return scan;
    }
    if (result.count == 0) {
      const bool code = aligned && Inside(ranges, spec.address, span_bytes);
      result.status = code ? Status::kFingerprintMismatch : Status::kMissing;
      result.reason = !aligned ? "the supported address is not instruction-aligned"
                      : code   ? "the code at " + Hex(spec.address) + " differs and no other function matches"
                               : Hex(spec.address) + " is not code in this image and no function matches";
    } else if (result.count > 1) {
      result.status = Status::kAmbiguous;
      const bool known = std::any_of(result.candidates.begin(), result.candidates.end(),
                                     [&](const Candidate& c) { return c.exact && c.address == spec.address; });
      result.reason = std::to_string(result.count) + " functions match" +
                      (known ? ", the supported address among them; the fingerprint is too short to tell them apart"
                             : "");
    } else {
      const Candidate& only = result.candidates.front();
      if (only.exact && only.address == spec.address) {
        result.status = Status::kExactMatch;
        result.reason = "every word matches at the supported address";
      } else if (only.exact) {
        result.status = Status::kUniqueCandidate;
        result.reason = "every word matches, moved from " + Hex(spec.address) + " to " + Hex(only.address);
      } else {
        result.status = Status::kAbiUnverified;
        result.reason = "matches only with branch targets and address immediates masked";
      }
    }
    if (result.rejected > 0) {
      result.reason += "; " + std::to_string(result.rejected) + " match(es) outside a .pdata function rejected";
    }
    scan.results.push_back(std::move(result));
  }
  return scan;
}

}  // namespace iron_man_2::locators
