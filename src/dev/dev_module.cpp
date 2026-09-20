// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "addon_variant.hpp"

#include <imgui.h>
#include <reshade.hpp>

#include <string>

#include "addon_shared.hpp"
#include "dev/capture/fade_control_runtime.hpp"
#include "dev/capture/manual_capture.hpp"
#include "dev/dev_events.hpp"
#include "dev/dev_inspection.hpp"
#include "dev/dev_overlay.hpp"
#include "dev/dev_runtime.hpp"
#include "dev/dx11/dx11_capture_events.hpp"
#include "dev/dx11/dx11_replacement_events.hpp"
#include "dev/diagnostics/dev_diagnostics.hpp"
#include "dx11/dx11_replacement_runtime.hpp"

extern "C" __declspec(dllexport) const char* NAME =
    "WuwaTFR Dev (diagnostics build)";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "Developer diagnostics build: runs the same replacement runtime as "
    "Production plus read-only trace/capture tools.";

namespace wuwa_tfr::variant {

void InitializeVariant() {
  dev::InitializeInspectionConfig();
  dev::InitializeDx11Capture();
  dev::InitializeDx11Replacement();
  dev::InitializeDevRuntime();
  dev::g_dev_antifade_runtime.set_enabled(ConfigFlag(L"EnableTFR", true));
}

void RegisterVariantEvents() {
  // Capture is registered first so it reads the retained original before the
  // replacement runtime consumes it.
  dev::RegisterDx11CaptureEvents();
  dev::RegisterDx11ReplacementEvents();
  dev::RegisterDevEvents();
  dev::RegisterManualCaptureEvents();
  dev::RegisterFadeControlRuntimeEvents();
}

void DrawVariantOverlay() {
  ImGui::TextUnformatted("Dev: FadePrimitiveRuntime + diagnostics/trace tools");
  ImGui::TextDisabled(
      "Dev runs its own instance of the same replacement runtime as Production, "
      "plus read-only diagnostics and trace/capture tools.");

  ImGui::Separator();
  bool enabled = dev::g_dev_antifade_runtime.enabled();
  if (ImGui::Checkbox("Remove Transparency Filter", &enabled)) {
    dev::g_dev_antifade_runtime.set_enabled(enabled);
    dx11::ReplacementRuntime().set_enabled(enabled);
    SaveConfigFlag(L"EnableTFR", enabled);
  }
  ImGui::TextDisabled("One toggle for both backends: DX12 DXIL and DX11 DXBC.");

  ImGui::Separator();
  dev::DrawDx11CaptureOverlay();
  ImGui::Separator();
  dev::DrawDx11ReplacementOverlay();
  ImGui::Separator();
  ImGui::Text("DXIL callbacks: %llu",
      static_cast<unsigned long long>(
          dev::g_seen_shader_callbacks.load(std::memory_order_relaxed)));
  ImGui::Text("Unique DXIL shaders: %llu",
      static_cast<unsigned long long>(
          dev::g_unique_dxil_shaders.load(std::memory_order_relaxed)));
  ImGui::Text("Disassembly: success=%llu failure=%llu",
      static_cast<unsigned long long>(
          dev::g_disassembly_successes.load(std::memory_order_relaxed)),
      static_cast<unsigned long long>(
          dev::g_disassembly_failures.load(std::memory_order_relaxed)));
  ImGui::Text("Original IR dumps: %llu",
      static_cast<unsigned long long>(
          dev::g_dumped_shaders.load(std::memory_order_relaxed)));

  ImGui::Separator();
  dev::DrawFadePrimitiveTargetModes();
  ImGui::Separator();
  dev::DrawTraceOverlay();
  ImGui::Separator();
  dev::DrawManualCaptureOverlay();
}

void LogVariantStartup() {
  Log(reshade::log::level::info,
      std::string("loaded Dev research build") +
      "; version=" WUWA_TFR_VERSION +
      "; build=" WUWA_TFR_BUILD_COMMIT +
      (dev::g_dump ? "; dump=dx12-dxil-and-dx11-pixel-bytecode" : "; dump=off") +
      (dev::g_dump ? "; dump-path=" + dev::g_dump_path.string() : "") +
      "; devtools=compiled" +
      "; config=" + ConfigPath().string());
}

void OnLastDeviceDestroyed() {}

}  // namespace wuwa_tfr::variant
