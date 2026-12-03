#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace iron_man_2 {

struct LanguageSetting {
  const char* key;
  const char* label;
  uint32_t xbox_language;
};

inline constexpr char kLanguageSetting[] = "iron_man_2_language";
inline constexpr char kUiLanguageSetting[] = "iron_man_2_ui_language";
inline constexpr char kLanguageDefault[] = "en";
inline constexpr char kLanguageHelp[] = "Sets the Xbox 360 system language when the game starts.";

inline constexpr char kPortugueseBrazilKey[] = "pt-BR";

inline constexpr std::array<LanguageSetting, 5> kLanguages = {{
    {"en", "English", 1},
    {"fr", "French", 4},
    {"de", "German", 3},
    {"it", "Italian", 6},
    {"es", "Spanish", 5},
}};

// An unknown or missing key (an old settings.toml, a hand-edited value) falls back to English.
inline const LanguageSetting& LanguageFor(std::string_view key) {
  for (const LanguageSetting& language : kLanguages) {
    if (key == language.key) {
      return language;
    }
  }
  return kLanguages[0];
}

}  // namespace iron_man_2
