/**
 * @file        gpu/xenos/host/gpu_adapter.h
 * @brief       The GPU to draw with by its PCI vendor and device IDs (gpu.adapter)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#pragma once

#include <charconv>
#include <optional>
#include <string_view>

#include <rex/types.h>

namespace rex::gpu {

/**
 * A GPU's PCI vendor and device IDs, the same in DXGI and Vulkan (unlike their adapter indices,
 * which the two APIs number differently).
 */
struct GpuAdapterIds {
  u32 vendor = 0;
  u32 device = 0;
};

/**
 * Reads gpu.adapter's text, "10DE:2782" (hexadecimal vendor and device IDs).
 *
 * @return The IDs, or nothing for an empty or malformed text.
 */
inline std::optional<GpuAdapterIds> ParseGpuAdapter(std::string_view text) {
  const size_t colon = text.find(':');
  if (colon == std::string_view::npos) {
    return std::nullopt;
  }
  GpuAdapterIds ids;
  const std::string_view vendor = text.substr(0, colon);
  const std::string_view device = text.substr(colon + 1);
  const auto vendor_parsed =
      std::from_chars(vendor.data(), vendor.data() + vendor.size(), ids.vendor, 16);
  const auto device_parsed =
      std::from_chars(device.data(), device.data() + device.size(), ids.device, 16);
  if (vendor.empty() || device.empty() || vendor_parsed.ec != std::errc{} ||
      vendor_parsed.ptr != vendor.data() + vendor.size() || device_parsed.ec != std::errc{} ||
      device_parsed.ptr != device.data() + device.size()) {
    return std::nullopt;
  }
  return ids;
}

}  // namespace rex::gpu
