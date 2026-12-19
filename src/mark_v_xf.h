#pragma once

#include <string>
#include <string_view>

namespace iron_man_2 {

// Mark V XF (IronManMark5Walmart) is already in the HQ suit list and its package ships on the disc. Every suit menu
// check reads the gameplay parameter WalmartSuitUnlocked, which HQFrontEndMenuFlow sets once at start-up from the
// Xbox 360 DLC check platformFeatures.isWalMartSuitUnlocked. That check never succeeds on this port, so the function
// is rewritten to set the parameter to true and continue the menu flow. The new function is padded with spaces to the
// original length, so no Lua record, header or script directory offset moves.
inline constexpr std::string_view kMarkVXFCheckHead =
    "function HQFrontEndMenuFlow:OnHQFrontEndMenuFlow_WalmartSuitCheckEnter( event )";
inline constexpr std::string_view kMarkVXFUnlockLine =
    "\tdebugTool.getGameplayParametersRegTree():getChild( \"WalmartSuitUnlocked\" ):setValue( true )\r\n";
inline constexpr std::string_view kMarkVXFDoneLine = "\t_G.director:postEvent( \"WalmartSuitCheckDone\" )\r\n";

enum class MarkVXFResult {
  kUnlocked,         // the check was rewritten
  kAlreadyUnlocked,  // the bundle already holds the rewritten check
  kMissing,          // the check is not in this bundle, or is not the expected one; the bundle is unchanged
};

// Rewrites the start-up check in place. The text keeps its length whatever the result.
inline MarkVXFResult UnlockMarkVXF(std::string& text) {
  const size_t head = text.find(kMarkVXFCheckHead);
  if (head == std::string::npos || text.find(kMarkVXFCheckHead, head + 1) != std::string::npos) {
    return MarkVXFResult::kMissing;
  }
  // The function ends at the first unindented "end" after its header.
  constexpr std::string_view kClose = "\r\nend\r\n";
  const size_t close = text.find(kClose, head);
  if (close == std::string::npos) return MarkVXFResult::kMissing;
  const size_t end = close + kClose.size();
  const std::string_view body(text.data() + head, end - head);
  if (body.find('\0') != std::string_view::npos || body.find("WalmartSuitCheckDone") == std::string_view::npos) {
    return MarkVXFResult::kMissing;
  }
  if (body.find(kMarkVXFUnlockLine) != std::string_view::npos &&
      body.find("isWalMartSuitUnlocked") == std::string_view::npos) {
    return MarkVXFResult::kAlreadyUnlocked;
  }
  if (body.find("isWalMartSuitUnlocked") == std::string_view::npos ||
      body.find("\"WalmartSuitUnlocked\"") == std::string_view::npos) {
    return MarkVXFResult::kMissing;
  }
  constexpr std::string_view kEnd = "end\r\n";
  std::string replacement(kMarkVXFCheckHead);
  replacement += "\r\n";
  replacement += kMarkVXFUnlockLine;
  replacement += kMarkVXFDoneLine;
  if (replacement.size() + kEnd.size() > body.size()) return MarkVXFResult::kMissing;
  replacement.append(body.size() - replacement.size() - kEnd.size(), ' ');
  replacement += kEnd;
  text.replace(head, body.size(), replacement);
  return MarkVXFResult::kUnlocked;
}

}  // namespace iron_man_2
