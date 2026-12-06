#include "graphics_adapters.h"

#include "graphics_detection.h"

#if defined(_WIN32)

#include <windows.h>
#include <winternl.h>

#include <climits>
#include <cwchar>
#include <iterator>
#include <map>
#include <utility>

#include <d3d12.h>
#include <d3dkmthk.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace iron_man_2 {
namespace {

using CreateDeviceFunction = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);

std::string Utf8Name(const wchar_t* text) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1) {
    return {};
  }
  std::string name(size_t(size - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, name.data(), size, nullptr, nullptr);
  return name;
}

// The player's choice for this program in the Windows graphics settings: 1 power saving, 2 high performance.
uint32_t UserGpuPreference() {
  wchar_t path[1024];
  const DWORD length = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
  if (length == 0 || length >= std::size(path)) {
    return 0;
  }
  wchar_t value[256];
  DWORD value_size = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", path, RRF_RT_REG_SZ,
                   nullptr, value, &value_size) != ERROR_SUCCESS) {
    return 0;
  }
  const wchar_t* preference = wcsstr(value, L"GpuPreference=");
  return preference != nullptr ? uint32_t(wcstoul(preference + 14, nullptr, 10)) : 0;
}

// The adapter's place on the PCI bus. Its LUID is renewed at every restart.
std::string PciLocation(const LUID& luid) {
  const HMODULE gdi = LoadLibraryExW(L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (gdi == nullptr) {
    return {};
  }
  const auto open = reinterpret_cast<PFND3DKMT_OPENADAPTERFROMLUID>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
  const auto query = reinterpret_cast<PFND3DKMT_QUERYADAPTERINFO>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
  const auto close = reinterpret_cast<PFND3DKMT_CLOSEADAPTER>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
  std::string location;
  D3DKMT_OPENADAPTERFROMLUID opened{};
  opened.AdapterLuid = luid;
  if (open != nullptr && query != nullptr && close != nullptr && open(&opened) >= 0) {
    D3DKMT_ADAPTERADDRESS address{};
    D3DKMT_QUERYADAPTERINFO info{};
    info.hAdapter = opened.hAdapter;
    info.Type = KMTQAITYPE_ADAPTERADDRESS;
    info.pPrivateDriverData = &address;
    info.PrivateDriverDataSize = sizeof(address);
    if (query(&info) >= 0 && address.BusNumber != UINT_MAX) {
      location = "pci-" + std::to_string(address.BusNumber) + "." + std::to_string(address.DeviceNumber) + "." +
                 std::to_string(address.FunctionNumber);
    }
    D3DKMT_CLOSEADAPTER closing{opened.hAdapter};
    close(&closing);
  }
  FreeLibrary(gdi);
  return location;
}

struct AdapterTraitsRecord {
  std::string location;
  int max_resolution_scale;
  bool pixel_shader_edram;
};

int ResolutionLimit(IDXGIAdapter1* adapter, CreateDeviceFunction create_device, bool& rov_supported) {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(create_device(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
    return kMaxResolutionScale;
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
  const bool options_known =
      SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)));
  rov_supported = options_known && options.ROVsSupported != FALSE;
  const bool tiled = options_known && options.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_1;
  D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT addresses{};
  const bool known = SUCCEEDED(
      device->CheckFeatureSupport(D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &addresses, sizeof(addresses)));
  return MaxD3D12ResolutionScale(tiled, known ? addresses.MaxGPUVirtualAddressBitsPerResource : 0);
}

// Feature queries need a real device, so each adapter is asked once per run.
AdapterTraitsRecord AdapterTraits(IDXGIAdapter1* adapter, const LUID& luid, CreateDeviceFunction create_device) {
  static std::map<std::pair<LONG, DWORD>, AdapterTraitsRecord> known;
  const std::pair<LONG, DWORD> id{luid.HighPart, luid.LowPart};
  auto found = known.find(id);
  if (found == known.end()) {
    bool rov = false;
    const int limit = ResolutionLimit(adapter, create_device, rov);
    found = known.emplace(id, AdapterTraitsRecord{PciLocation(luid), limit, rov}).first;
  }
  return found->second;
}

}  // namespace

std::vector<GraphicsAdapter> ListGraphicsAdapters() {
  std::vector<GraphicsAdapter> adapters;
  const HMODULE d3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  const auto create_device =
      d3d12 ? reinterpret_cast<CreateDeviceFunction>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (!create_device || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    return adapters;
  }
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, &adapter) == S_OK; ++index, adapter.Reset()) {
    DXGI_ADAPTER_DESC1 desc;
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        FAILED(create_device(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
      continue;
    }
    const AdapterTraitsRecord traits = AdapterTraits(adapter.Get(), desc.AdapterLuid, create_device);
    adapters.push_back({int(index), Utf8Name(desc.Description), desc.VendorId, desc.DeviceId, desc.SubSysId,
                        traits.location, traits.max_resolution_scale, traits.pixel_shader_edram});
  }
  return adapters;
}

GraphicsAdapterDetails EffectiveGraphicsAdapter(int configured_index) {
  GraphicsAdapterDetails details;
  const HMODULE d3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  const auto create_device =
      d3d12 ? reinterpret_cast<CreateDeviceFunction>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  Microsoft::WRL::ComPtr<IDXGIFactory6> preferred_factory;
  if (!create_device || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    if (d3d12) {
      FreeLibrary(d3d12);
    }
    return details;
  }

  const bool by_preference = configured_index == -1 && SUCCEEDED(factory.As(&preferred_factory));
  const DXGI_GPU_PREFERENCE preference =
      UserGpuPreference() == 1 ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;

  UINT index = 0;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (;; ++index, adapter.Reset()) {
    const HRESULT result =
        by_preference ? preferred_factory->EnumAdapterByGpuPreference(index, preference, IID_PPV_ARGS(&adapter))
                      : factory->EnumAdapters1(index, &adapter);
    if (result != S_OK) {
      break;
    }
    DXGI_ADAPTER_DESC1 desc;
    if (FAILED(adapter->GetDesc1(&desc))) {
      continue;
    }
    const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
    const bool supported =
        SUCCEEDED(create_device(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr));
    const bool chosen = configured_index >= 0 ? int(index) == configured_index && supported
                        : configured_index == -2 ? software && supported
                                                 : !software && supported;
    if (!chosen) {
      continue;
    }
    details.index = int(index);
    details.name = Utf8Name(desc.Description);
    details.vendor_id = desc.VendorId;
    details.device_id = desc.DeviceId;
    details.known = true;
    break;
  }
  if (d3d12) {
    FreeLibrary(d3d12);
  }
  return details;
}

}  // namespace iron_man_2

#else

#include <dlfcn.h>

#include <algorithm>
#include <iterator>

#include <vulkan/vulkan_core.h>

namespace iron_man_2 {
namespace {

struct VulkanDeviceRecord {
  int index;
  GraphicsAdapterDetails details;
  int rank;
  std::string location;
  int max_resolution_scale;
  bool fragment_shader_interlock;
};

int DeviceTypeRank(VkPhysicalDeviceType type) {
  switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
      return 3;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
      return 2;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
      return 1;
    default:
      return 0;
  }
}

// ReXGlue's Vulkan GPU emulation refuses a device without these and silently opens another one.
bool CanRunRenderer(const VkPhysicalDeviceFeatures& features) {
  return features.independentBlend && features.fragmentStoresAndAtomics && features.vertexPipelineStoresAndAtomics;
}

// ReXGlue's condition for render_target_path_vulkan = "fsi" (VulkanRenderTargetCache::Initialize), with the shared
// memory binding count of SpirvShaderTranslator::GetSharedMemoryStorageBufferCountLog2.
bool FragmentShaderInterlockPathSupported(bool interlock, const VkPhysicalDeviceFeatures& features,
                                          const VkPhysicalDeviceLimits& limits) {
  const uint32_t shared_memory_bindings = limits.maxStorageBufferRange >= (UINT32_C(512) << 20)   ? 1
                                          : limits.maxStorageBufferRange >= (UINT32_C(256) << 20) ? 2
                                                                                                   : 4;
  return interlock && features.fragmentStoresAndAtomics && features.sampleRateShading &&
         limits.standardSampleLocations && shared_memory_bindings < limits.maxPerStageDescriptorStorageBuffers;
}

bool DeviceHasFragmentShaderInterlock(PFN_vkGetPhysicalDeviceFeatures2 features_2_of,
                                      PFN_vkEnumerateDeviceExtensionProperties extensions_of, VkPhysicalDevice device,
                                      const VkPhysicalDeviceProperties& properties) {
  if (!features_2_of || !extensions_of || properties.apiVersion < VK_API_VERSION_1_1) {
    return false;
  }
  uint32_t extension_count = 0;
  if (extensions_of(device, nullptr, &extension_count, nullptr) != VK_SUCCESS) {
    return false;
  }
  std::vector<VkExtensionProperties> extensions(extension_count);
  if (extensions_of(device, nullptr, &extension_count, extensions.data()) < VK_SUCCESS) {
    return false;
  }
  if (std::none_of(extensions.begin(), extensions.end(), [](const VkExtensionProperties& extension) {
        return std::string_view(extension.extensionName) == VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME;
      })) {
    return false;
  }
  VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT interlock{};
  interlock.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT;
  VkPhysicalDeviceFeatures2 features{};
  features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.pNext = &interlock;
  features_2_of(device, &features);
  return interlock.fragmentShaderSampleInterlock || interlock.fragmentShaderPixelInterlock;
}

std::string DeviceUuid(PFN_vkGetPhysicalDeviceProperties2 properties_of, VkPhysicalDevice device) {
  VkPhysicalDeviceIDProperties ids{};
  ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
  VkPhysicalDeviceProperties2 properties{};
  properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
  properties.pNext = &ids;
  properties_of(device, &properties);
  if (std::all_of(std::begin(ids.deviceUUID), std::end(ids.deviceUUID), [](uint8_t byte) { return byte == 0; })) {
    return {};
  }
  std::string uuid = "uuid-";
  for (const uint8_t byte : ids.deviceUUID) {
    uuid += "0123456789abcdef"[byte >> 4];
    uuid += "0123456789abcdef"[byte & 15];
  }
  return uuid;
}

// The most a scaled resolve buffer can take: sparse address space, or else one device-local allocation.
uint64_t ResolveBufferBytes(const VkPhysicalDeviceFeatures& features, const VkPhysicalDeviceLimits& limits,
                            const VkPhysicalDeviceMemoryProperties& memory) {
  uint64_t bytes = features.sparseBinding && features.sparseResidencyBuffer ? limits.sparseAddressSpaceSize : 0;
  for (uint32_t heap = 0; heap < memory.memoryHeapCount; ++heap) {
    if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
      bytes = std::max<uint64_t>(bytes, memory.memoryHeaps[heap].size);
    }
  }
  return bytes;
}

// Index = position in vkEnumeratePhysicalDevices, which is what ReXGlue's vulkan_device counts. Software
// rasterizers are left out like WARP on Windows; the best hardware device comes first.
std::vector<VulkanDeviceRecord> EnumerateVulkanDevices(const char* library_name) {
  std::vector<VulkanDeviceRecord> devices;
  void* const library = dlopen(library_name, RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr) {
    return devices;
  }
  const auto get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
  const auto create = get_proc ? reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance")) : nullptr;
  if (create == nullptr) {
    return devices;
  }
  VkApplicationInfo application{};
  application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  const auto version_of =
      reinterpret_cast<PFN_vkEnumerateInstanceVersion>(get_proc(nullptr, "vkEnumerateInstanceVersion"));
  uint32_t version = VK_API_VERSION_1_0;
  const bool has_ids = version_of != nullptr && version_of(&version) == VK_SUCCESS && version >= VK_API_VERSION_1_1;
  application.apiVersion = has_ids ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
  VkInstanceCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  info.pApplicationInfo = &application;
  VkInstance instance = VK_NULL_HANDLE;
  if (create(&info, nullptr, &instance) != VK_SUCCESS || instance == VK_NULL_HANDLE) {
    return devices;
  }
  const auto enumerate =
      reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get_proc(instance, "vkEnumeratePhysicalDevices"));
  const auto properties_of = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      get_proc(instance, "vkGetPhysicalDeviceProperties"));
  const auto features_of =
      reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(get_proc(instance, "vkGetPhysicalDeviceFeatures"));
  const auto memory_of = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
      get_proc(instance, "vkGetPhysicalDeviceMemoryProperties"));
  const auto ids_of = has_ids ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
                                    get_proc(instance, "vkGetPhysicalDeviceProperties2"))
                              : nullptr;
  const auto features_2_of = has_ids ? reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                                           get_proc(instance, "vkGetPhysicalDeviceFeatures2"))
                                     : nullptr;
  const auto extensions_of = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
      get_proc(instance, "vkEnumerateDeviceExtensionProperties"));
  const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(get_proc(instance, "vkDestroyInstance"));
  uint32_t count = 0;
  if (enumerate != nullptr && properties_of != nullptr && features_of != nullptr && memory_of != nullptr &&
      enumerate(instance, &count, nullptr) == VK_SUCCESS && count > 0) {
    std::vector<VkPhysicalDevice> physical(count);
    if (enumerate(instance, &count, physical.data()) == VK_SUCCESS || count > 0) {
      for (uint32_t index = 0; index < count && index < physical.size(); ++index) {
        VkPhysicalDeviceProperties properties;
        properties_of(physical[index], &properties);
        VkPhysicalDeviceFeatures features;
        features_of(physical[index], &features);
        if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || !CanRunRenderer(features)) {
          continue;
        }
        GraphicsAdapterDetails details;
        details.index = int(index);
        details.name = properties.deviceName;
        details.vendor_id = properties.vendorID;
        details.device_id = properties.deviceID;
        details.known = true;
        VkPhysicalDeviceMemoryProperties memory{};
        memory_of(physical[index], &memory);
        const bool identified = ids_of != nullptr && properties.apiVersion >= VK_API_VERSION_1_1;
        devices.push_back({int(index), details, DeviceTypeRank(properties.deviceType),
                           identified ? DeviceUuid(ids_of, physical[index]) : std::string(),
                           MaxResolutionScaleFor(ResolveBufferBytes(features, properties.limits, memory)),
                           FragmentShaderInterlockPathSupported(
                               DeviceHasFragmentShaderInterlock(features_2_of, extensions_of, physical[index], properties),
                               features, properties.limits)});
      }
    }
  }
  if (destroy != nullptr) {
    destroy(instance, nullptr);
  }
  std::stable_sort(devices.begin(), devices.end(),
                   [](const VulkanDeviceRecord& a, const VulkanDeviceRecord& b) { return a.rank > b.rank; });
  return devices;
}

constexpr char kVulkanLoader[] = "libvulkan.so.1";

}  // namespace

std::vector<GraphicsAdapter> ListVulkanAdapters(const char* library) {
  std::vector<GraphicsAdapter> adapters;
  for (const VulkanDeviceRecord& device : EnumerateVulkanDevices(library)) {
    adapters.push_back({device.index, device.details.name, device.details.vendor_id, device.details.device_id, 0,
                        device.location, device.max_resolution_scale, device.fragment_shader_interlock});
  }
  return adapters;
}

GraphicsAdapterDetails EffectiveVulkanAdapter(const char* library, int configured_index) {
  for (const VulkanDeviceRecord& device : EnumerateVulkanDevices(library)) {
    if (configured_index < 0 || device.index == configured_index) {
      return device.details;
    }
  }
  return {};
}

std::vector<GraphicsAdapter> ListGraphicsAdapters() {
  return ListVulkanAdapters(kVulkanLoader);
}

GraphicsAdapterDetails EffectiveGraphicsAdapter(int configured_index) {
  return EffectiveVulkanAdapter(kVulkanLoader, configured_index);
}

}  // namespace iron_man_2

#endif

namespace iron_man_2 {

GraphicsAdapterDetection& GraphicsAdapters() {
  static GraphicsAdapterDetection detection(ListGraphicsAdapters);
  return detection;
}

std::vector<GraphicsAdapter> CachedGraphicsAdapters() {
  return GraphicsAdapters().Wait().adapters;
}

}  // namespace iron_man_2
