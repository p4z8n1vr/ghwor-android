/**
 * @file        tests/unit/gpu/gpu_adapter_test.cpp
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md).
 */

#include "rex_test.h"

#include "gpu/xenos/host/gpu_adapter.h"

REX_TEST_CASE("gpu.adapter reads a PCI vendor and device ID pair", "[gpu]") {
  const auto ids = rex::gpu::ParseGpuAdapter("10DE:2782");
  REQUIRE(ids);
  CHECK(ids->vendor == 0x10DE);
  CHECK(ids->device == 0x2782);
  const auto lower = rex::gpu::ParseGpuAdapter("1002:73df");
  REQUIRE(lower);
  CHECK(lower->device == 0x73DF);
  CHECK_FALSE(rex::gpu::ParseGpuAdapter(""));
  CHECK_FALSE(rex::gpu::ParseGpuAdapter("10DE"));
  CHECK_FALSE(rex::gpu::ParseGpuAdapter("10DE:"));
  CHECK_FALSE(rex::gpu::ParseGpuAdapter(":2782"));
  CHECK_FALSE(rex::gpu::ParseGpuAdapter("10DE:2782x"));
  CHECK_FALSE(rex::gpu::ParseGpuAdapter("NVIDIA"));
}
