// A stand-in for libvulkan.so.1 that the graphics card tests load through the production enumeration code. The devices
// come from IM2_FAKE_VULKAN, "type:vendor:device:name[@uuid]" entries separated by ';' (ids and the repeated uuid
// byte in hex) with type discrete, integrated, virtual, cpu, limited (a discrete card without vertex pipeline stores)
// or small (2 GiB and no sparse buffers). IM2_FAKE_VULKAN_FAIL=create makes vkCreateInstance fail.

#include <vulkan/vulkan_core.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct FakeDevice {
  VkPhysicalDeviceType type;
  uint32_t vendor;
  uint32_t device;
  std::string name;
  bool limited = false;
  bool small = false;
  uint8_t uuid = 0;
};

std::vector<FakeDevice> Devices() {
  std::vector<FakeDevice> devices;
  const char* spec = std::getenv("IM2_FAKE_VULKAN");
  std::istringstream entries(spec ? spec : "");
  for (std::string entry; std::getline(entries, entry, ';');) {
    std::istringstream fields(entry);
    std::string kind, vendor, device, name;
    if (!std::getline(fields, kind, ':') || !std::getline(fields, vendor, ':') || !std::getline(fields, device, ':') ||
        !std::getline(fields, name)) {
      continue;
    }
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    if (kind == "discrete" || kind == "limited" || kind == "small") type = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    if (kind == "integrated") type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    if (kind == "virtual") type = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU;
    if (kind == "cpu") type = VK_PHYSICAL_DEVICE_TYPE_CPU;
    uint8_t uuid = 0;
    if (const size_t at = name.find('@'); at != std::string::npos) {
      uuid = uint8_t(std::strtoul(name.c_str() + at + 1, nullptr, 16));
      name.erase(at);
    }
    devices.push_back({type, uint32_t(std::strtoul(vendor.c_str(), nullptr, 16)),
                       uint32_t(std::strtoul(device.c_str(), nullptr, 16)), name, kind == "limited", kind == "small",
                       uuid});
  }
  return devices;
}

VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance* instance) {
  const char* fail = std::getenv("IM2_FAKE_VULKAN_FAIL");
  if (fail != nullptr && std::strcmp(fail, "create") == 0) {
    return VK_ERROR_INCOMPATIBLE_DRIVER;
  }
  *instance = reinterpret_cast<VkInstance>(std::uintptr_t(1));
  return VK_SUCCESS;
}

void VKAPI_CALL DestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VkResult VKAPI_CALL EnumeratePhysicalDevices(VkInstance, uint32_t* count, VkPhysicalDevice* out) {
  const std::vector<FakeDevice> devices = Devices();
  if (out == nullptr) {
    *count = uint32_t(devices.size());
    return VK_SUCCESS;
  }
  const uint32_t written = *count < devices.size() ? *count : uint32_t(devices.size());
  for (uint32_t i = 0; i < written; ++i) {
    out[i] = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t(i + 1));
  }
  *count = written;
  return written < devices.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

void VKAPI_CALL GetPhysicalDeviceProperties(VkPhysicalDevice handle, VkPhysicalDeviceProperties* properties) {
  const std::vector<FakeDevice> devices = Devices();
  const size_t index = reinterpret_cast<std::uintptr_t>(handle) - 1;
  *properties = {};
  if (index >= devices.size()) {
    return;
  }
  properties->apiVersion = devices[index].uuid != 0 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
  properties->limits.sparseAddressSpaceSize = VkDeviceSize(1) << 40;
  properties->deviceType = devices[index].type;
  properties->vendorID = devices[index].vendor;
  properties->deviceID = devices[index].device;
  std::strncpy(properties->deviceName, devices[index].name.c_str(), VK_MAX_PHYSICAL_DEVICE_NAME_SIZE - 1);
}

void VKAPI_CALL GetPhysicalDeviceFeatures(VkPhysicalDevice handle, VkPhysicalDeviceFeatures* features) {
  const std::vector<FakeDevice> devices = Devices();
  const size_t index = reinterpret_cast<std::uintptr_t>(handle) - 1;
  *features = {};
  if (index >= devices.size()) {
    return;
  }
  features->independentBlend = VK_TRUE;
  features->fragmentStoresAndAtomics = VK_TRUE;
  features->vertexPipelineStoresAndAtomics = devices[index].limited ? VK_FALSE : VK_TRUE;
  features->sparseBinding = features->sparseResidencyBuffer = devices[index].small ? VK_FALSE : VK_TRUE;
}

void VKAPI_CALL GetPhysicalDeviceMemoryProperties(VkPhysicalDevice handle, VkPhysicalDeviceMemoryProperties* memory) {
  const std::vector<FakeDevice> devices = Devices();
  const size_t index = reinterpret_cast<std::uintptr_t>(handle) - 1;
  *memory = {};
  if (index >= devices.size()) {
    return;
  }
  memory->memoryHeapCount = 1;
  memory->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
  memory->memoryHeaps[0].size = VkDeviceSize(devices[index].small ? 2 : 24) << 30;
}

VkResult VKAPI_CALL EnumerateInstanceVersion(uint32_t* version) {
  *version = VK_MAKE_VERSION(1, 3, 0);
  return VK_SUCCESS;
}

void VKAPI_CALL GetPhysicalDeviceProperties2(VkPhysicalDevice handle, VkPhysicalDeviceProperties2* properties) {
  GetPhysicalDeviceProperties(handle, &properties->properties);
  const std::vector<FakeDevice> devices = Devices();
  const size_t index = reinterpret_cast<std::uintptr_t>(handle) - 1;
  auto* ids = static_cast<VkPhysicalDeviceIDProperties*>(properties->pNext);
  if (index < devices.size() && ids && ids->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES) {
    std::memset(ids->deviceUUID, devices[index].uuid, VK_UUID_SIZE);
  }
}

}  // namespace

extern "C" __attribute__((visibility("default"))) PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance,
                                                                                          const char* name) {
  const std::string function = name;
  if (function == "vkCreateInstance") return reinterpret_cast<PFN_vkVoidFunction>(CreateInstance);
  if (function == "vkDestroyInstance") return reinterpret_cast<PFN_vkVoidFunction>(DestroyInstance);
  if (function == "vkGetPhysicalDeviceFeatures") return reinterpret_cast<PFN_vkVoidFunction>(GetPhysicalDeviceFeatures);
  if (function == "vkEnumeratePhysicalDevices") return reinterpret_cast<PFN_vkVoidFunction>(EnumeratePhysicalDevices);
  if (function == "vkGetPhysicalDeviceProperties")
    return reinterpret_cast<PFN_vkVoidFunction>(GetPhysicalDeviceProperties);
  if (function == "vkEnumerateInstanceVersion")
    return reinterpret_cast<PFN_vkVoidFunction>(EnumerateInstanceVersion);
  if (function == "vkGetPhysicalDeviceMemoryProperties")
    return reinterpret_cast<PFN_vkVoidFunction>(GetPhysicalDeviceMemoryProperties);
  if (function == "vkGetPhysicalDeviceProperties2")
    return reinterpret_cast<PFN_vkVoidFunction>(GetPhysicalDeviceProperties2);
  return nullptr;
}
