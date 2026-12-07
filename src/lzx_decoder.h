#pragma once

#include <cstddef>
#include <cstdint>

namespace iron_man_2 {

// The ReXGlue SDK's LZX decoder, with the signature xex::LzxDecompress expects. 0 on success.
int SdkLzxDecompress(const void* data, size_t size, void* out, size_t out_size, uint32_t window_size,
                     void* window_data, size_t window_data_size);

}  // namespace iron_man_2
