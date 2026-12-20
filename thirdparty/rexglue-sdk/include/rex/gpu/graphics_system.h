/**
 * @file        gpu/graphics_system.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <string>

#include <rex/module.h>
#include <rex/platform.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/types.h>

namespace rex::gpu {

struct FrameStats {
  f64 frame_time_ms = 0.0; /**< Average time between title frames over the last second. */
  f64 fps = 0.0;
  u64 frame_count = 0; /**< Title frames since launch. */
};

class REX_GPU_API GraphicsSettings final : public SettingOwner {
 public:
  GraphicsSettings();

  REX_SETTING(
      std::string, driver, "any",
      "Graphics driver within the title's family. Values are d3d12, vulkan, null, none for no "
      "driver in an app that does not require one, or any for d3d12 on Windows and vulkan "
      "elsewhere",
      kInitOnly);
  REX_SETTING(bool, vsync, true, "Wait for vertical blank when presenting");
  REX_SETTING(f64, frame_limit, 0.0, "Most presents per second, 0 for no limit",
              Range{0.0, 1000.0});
  REX_SETTING(f64, vblank_rate, 0.0,
              "Guest vblank rate in Hz, 0 for the refresh rate of the title's video mode. Ignored "
              "when vsync is off",
              Range{0.0, 1000.0});
  REX_SETTING(std::string, adapter, "",
              "The GPU to draw with by its PCI vendor and device IDs, \"10DE:2782\" (the same in "
              "Direct3D 12 and Vulkan, unlike their adapter indices), before gpu.d3d12.adapter and "
              "gpu.vulkan.device; not found, those choose, with a warning. Empty: as they choose",
              kInitOnly);
  REX_SETTING(
      bool, vblank_follows_display, false,
      "With vsync, the guest's vertical blank follows the display's (Windows: the monitor "
      "the window is on) while its rate is within 2 % of the display's refresh rate or of a "
      "whole fraction of it: the title's frames in step with the display's refreshes, where "
      "a timer's rate drifts from them (a frame dropped or shown twice every few seconds). "
      "The timer otherwise, while the display gives no vertical blank, and for a variable "
      "refresh rate display, whose timer keeps a little under its most");
  REX_SETTING(i32, vblank_timer_spin_us, 0,
              "With vsync and the vertical blank on its timer: how long before each tick the "
              "timer's thread stops sleeping and spins, in microseconds, at most a quarter of a "
              "tick, for ticks within a few of them of their time (a high resolution timer's sleep "
              "ends up to half a millisecond late). 0: the SDK's sleep. A variable refresh rate "
              "display shows each frame when it comes, so the ticks' regularity is the frames'",
              Range{0, 2000});
  REX_SETTING(i32, resolution_scale_x, 1, "Draw resolution scale X", Range{1, 8}, kRequiresRestart);
  REX_SETTING(i32, resolution_scale_y, 1, "Draw resolution scale Y", Range{1, 8}, kRequiresRestart);
  REX_SETTING(i32, anisotropic_override, 3,
              "Anisotropic filtering, -1 for the title's choice, 0 for off, 1 to 5 for 1x to 16x",
              Range{-1, 5});
};

/**
 * Runs the present thread when a driver exists and routes the guest kernel's
 * Vd calls and GPU register accesses to a Xenos driver. With no driver a project that presents
 * itself calls ReportFrame and UISystem::DrawOverlays from its own present.
 */
REX_DECLARE_INTERFACE(IGraphicsSystem, 4)
  virtual GraphicsSettings& GetSettings() = 0;

  virtual bool HasDriver() const = 0;

  /** Returns the name of the selected driver, with any resolved to d3d12 or vulkan, or none. */
  virtual std::string GetDriverName() const = 0;

  /**
   * Counts one title frame, for a project that presents with its own renderer. Any thread.
   */
  virtual void ReportFrame() = 0;

  /** Returns the frame counters. Any thread. The result is a snapshot. */
  virtual FrameStats GetFrameStats() const = 0;
};

}  // namespace rex::gpu
