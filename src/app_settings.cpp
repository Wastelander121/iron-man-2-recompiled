#include "app_settings.h"

namespace iron_man_2 {

IronMan2Settings& Settings() {
  static IronMan2Settings settings;
  return settings;
}

}  // namespace iron_man_2
