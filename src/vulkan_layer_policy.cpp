#include "vulkan_layer_policy.h"

#if !defined(_WIN32)
#include <dlfcn.h>

#include <cstdlib>
#endif

namespace iron_man_2 {

#if defined(_WIN32)

// The Windows build has no Vulkan backend, so there is no layer to filter.
std::string ApplyVulkanLayerPolicy() {
  return {};
}

#else

std::string ApplyVulkanLayerPolicy() {
  bool renderdoc_loaded = false;
  if (void* handle = dlopen("librenderdoc.so", RTLD_NOLOAD | RTLD_LAZY)) {
    renderdoc_loaded = true;
    dlclose(handle);
  }
  const auto read = [](const std::string& name) -> std::optional<std::string> {
    const char* value = std::getenv(name.c_str());
    return value ? std::optional<std::string>(value) : std::nullopt;
  };
  const auto changes = vulkan_layers::PlanLayerEnvironment(read, renderdoc_loaded);
  for (const vulkan_layers::EnvironmentChange& change : changes) {
    if (change.value) {
      setenv(change.name.c_str(), change.value->c_str(), 1);
    } else {
      unsetenv(change.name.c_str());
    }
  }
  return vulkan_layers::DescribeChanges(changes);
}

#endif

}  // namespace iron_man_2
