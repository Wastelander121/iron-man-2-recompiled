#include "lzx_decoder.h"

#include <span>

#include "filesystem/lzx.h"

namespace iron_man_2 {

int SdkLzxDecompress(const void* data, size_t size, void* out, size_t out_size, uint32_t window_size,
                     void* window_data, size_t window_data_size) {
  return rex::filesystem::detail::LZXDecompress(
      {static_cast<const uint8_t*>(data), size}, {static_cast<uint8_t*>(out), out_size}, window_size,
      {static_cast<const uint8_t*>(window_data), window_data ? window_data_size : 0});
}

}  // namespace iron_man_2
