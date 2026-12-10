#pragma once

#include <array>
#include <string_view>

namespace iron_man_2::localization {

struct QolLanguageText {
  const char* key;
  const char* exit_game;
};

// The port's own Exit Game label for the six supported languages. It is not part of the disc string table.
inline constexpr std::array<QolLanguageText, 6> kQolLanguageTexts = {{
    {"en", "Exit Game"},
    {"pt-BR", "Sair do jogo"},
    {"fr", "Quitter le jeu"},
    {"de", "Spiel beenden"},
    {"it", "Esci dal gioco"},
    {"es", "Salir del juego"},
}};

inline const QolLanguageText& QolTextFor(std::string_view language) {
  for (const QolLanguageText& text : kQolLanguageTexts) {
    if (language == text.key) {
      return text;
    }
  }
  return kQolLanguageTexts[0];
}

}  // namespace iron_man_2::localization
