// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dev/dx11/dx11_replacement_events.hpp"

#include <imgui.h>

#include "addon_shared.hpp"
#include "dx11/dx11_replacement_runtime.hpp"

namespace wuwa_tfr::dev {

void InitializeDx11Replacement() {
  auto& runtime = dx11::ReplacementRuntime();
  runtime.set_active(g_target_process);
  runtime.set_enabled(ConfigFlag(L"EnableTFR", true));
}

void RegisterDx11ReplacementEvents() { dx11::RegisterReplacementEvents(); }

void DrawDx11ReplacementOverlay() {
  const auto& runtime = dx11::ReplacementRuntime();
  const auto snapshot = runtime.snapshot();
  ImGui::Text("DX11 replacement: %s",
      !runtime.active() ? "inactive"
                        : (runtime.enabled() ? "patching" : "restoring"));
  ImGui::Text("patched at creation=%llu originals retained=%llu failed=%llu "
              "live=%llu",
      static_cast<unsigned long long>(snapshot.matched),
      static_cast<unsigned long long>(snapshot.published),
      static_cast<unsigned long long>(snapshot.failed),
      static_cast<unsigned long long>(snapshot.live_replacements));
  ImGui::Text("restore draws while off: restored=%llu other=%llu "
              "deferred skipped=%llu",
      static_cast<unsigned long long>(snapshot.restored_draws),
      static_cast<unsigned long long>(snapshot.unmatched_draws),
      static_cast<unsigned long long>(snapshot.deferred_draws));
  ImGui::Text("analyzed=%llu cache hits=%llu cached=%llu",
      static_cast<unsigned long long>(snapshot.analyzed),
      static_cast<unsigned long long>(snapshot.cache_hits),
      static_cast<unsigned long long>(snapshot.cache_entries));
  ImGui::Text("destruction events=%llu",
      static_cast<unsigned long long>(snapshot.destroyed));
  ImGui::TextDisabled(
      "Patched at shader creation. Per-draw work only while disabled.");
}

}  // namespace wuwa_tfr::dev
