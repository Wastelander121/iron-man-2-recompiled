#pragma once

#include <string>
#include <vector>

namespace iron_man_2 {

// What is known when the renderer could not start; every field is optional.
struct GraphicsFailureFacts {
  std::string backend;            // "Direct3D 12" or "Vulkan"
  std::string gpu_plugin;         // the gpu_plugin cvar
  std::string config_file;        // the shipped config that selects it
  bool config_found = false;
  bool config_names_plugin = false;
  std::string saved_card;         // iron_man_2_graphics_adapter, empty when no card was chosen
  std::string selected_card;      // the card the selection resolves to, empty when none was found
  int usable_cards = 0;
  std::string settings_file;
  std::string log_file;
};

struct GraphicsFailure {
  std::string component;
  std::string reason;
  std::vector<std::string> actions;
};

inline constexpr char kResetGraphicsCardQuestion[] =
    "Reset only the saved Graphics card choice? Saves, achievements, installed game files and other settings are "
    "kept.";

// The card a start without a saved choice uses: ApplyGraphicsAdapter takes the first one on Windows and leaves Vulkan
// to choose on Linux.
inline std::string FallbackCardText(const std::string& backend) {
  return backend == "Vulkan" ? "the system's default Vulkan graphics card" : "the first compatible graphics card";
}

inline GraphicsFailure DescribeGraphicsFailure(const GraphicsFailureFacts& facts) {
  GraphicsFailure failure;
  if (facts.gpu_plugin.empty()) {
    failure.component = "GPU plugin";
    if (!facts.config_found) {
      failure.reason = facts.config_file + " was not found next to the program, so no GPU plugin was selected.";
    } else if (!facts.config_names_plugin) {
      failure.reason = facts.config_file + " does not select a GPU plugin.";
    } else {
      failure.reason = facts.config_file + " could not be applied, so no GPU plugin was selected.";
    }
    failure.actions.push_back("Extract the whole game folder again.");
  } else if (facts.usable_cards == 0) {
    failure.component = "Graphics card";
    failure.reason = "No graphics card can run " + facts.backend + ".";
    failure.actions.push_back("Update or reinstall the graphics driver.");
  } else {
    failure.component = facts.backend + " renderer";
    failure.reason = facts.backend + " could not start on " +
                     (facts.selected_card.empty() ? std::string("the selected graphics card") : facts.selected_card) +
                     ".";
    failure.actions.push_back("Update the graphics driver.");
    if (!facts.saved_card.empty()) {
      failure.actions.push_back("Reset the saved Graphics card choice when asked, or remove the "
                                "iron_man_2_graphics_adapter line from " + facts.settings_file + ". The next start "
                                "then uses " + FallbackCardText(facts.backend) + "; choose another card in the "
                                "launcher's Graphics page once it opens.");
    }
  }
  if (!facts.log_file.empty()) {
    failure.actions.push_back("Details are in " + facts.log_file + ".");
  }
  return failure;
}

inline std::string GraphicsFailureText(const GraphicsFailure& failure) {
  std::string text = "Graphics could not start.\n\nFailed: " + failure.component + "\n" + failure.reason + "\n";
  for (const std::string& action : failure.actions) {
    text += "\n- " + action;
  }
  return text;
}

}  // namespace iron_man_2
