// Locators for the guest functions the port's hooks depend on, built from the hooks' own fingerprints. They read a
// decoded image only: nothing is patched, hooked, registered or executed, and a match never makes a build supported.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "xex_info.h"

namespace iron_man_2::locators {

enum class Status {
  kExactMatch,           // every word, at the supported build's address, and nowhere else
  kUniqueCandidate,      // every word, once, at another address
  kAbiUnverified,        // once, but only with branch targets and address immediates masked
  kAmbiguous,            // more than one candidate
  kMissing,              // no candidate, and the supported address is not code in this image
  kFingerprintMismatch,  // no candidate, and the supported address is code that differs
  kNotAnalyzable,        // no decoded image, or the scan stopped
};
const char* StatusName(Status status);

struct Word {
  uint32_t offset = 0;  // from the function start
  uint32_t value = 0;
  uint32_t mask = 0;  // the bits compared when looking for a moved function
};

struct Spec {
  std::string name;
  std::string feature;
  uint32_t address = 0;  // in the supported build
  std::vector<Word> words;
  std::string abi;  // what the hook relies on, for the report
};

// The bits of a PowerPC instruction that do not move with the code and data around it: branch displacements and
// addi/addis immediates on registers other than r0 and r1 are masked.
uint32_t RelocationMask(uint32_t instruction);

// One spec per production fingerprint: frame rate, Skip Intro and the ultrawide diagnostics.
const std::vector<Spec>& ProductionSpecs();

struct Range {
  uint32_t begin = 0;  // guest address
  uint32_t end = 0;    // exclusive
};

struct Limits {
  uint64_t max_bytes = 256ull << 20;  // all specs together
  size_t max_specs = 32;
  size_t max_kept = 8;  // candidate addresses listed per spec
  std::chrono::milliseconds budget{10000};
};

struct Candidate {
  uint32_t address = 0;
  bool exact = false;           // the unmasked words match too
  uint32_t extent = 0;          // .pdata length in bytes, 0 when unknown
};

struct Result {
  const Spec* spec = nullptr;
  Status status = Status::kNotAnalyzable;
  size_t count = 0;  // valid candidates; `candidates` keeps the first Limits::max_kept
  size_t rejected = 0;  // matches that are not a .pdata function start, or whose words leave its extent
  std::vector<Candidate> candidates;
  std::string reason;
};

struct Scan {
  std::vector<Result> results;
  uint64_t bytes_scanned = 0;
  bool cancelled = false;
  bool limited = false;  // a byte or time limit stopped the scan
  std::string error;
};

// `functions` are the image's .pdata entries, sorted; when there are none no extent is checked.
Scan Locate(const xex::Image& image, std::span<const Range> executable, std::span<const Spec> specs,
            std::span<const xex::FunctionEntry> functions, const Limits& limits = {},
            const xex::Cancelled& cancelled = {});

// Executable PE sections, or the code page runs when the PE headers are unusable.
std::vector<Range> ExecutableRanges(const xex::Header& header, const xex::Pe& pe, uint32_t base);

}  // namespace iron_man_2::locators
