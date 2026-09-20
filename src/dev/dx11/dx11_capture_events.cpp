// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dev/dx11/dx11_capture_events.hpp"

#include <imgui.h>
#include <memory>

#include "addon_shared.hpp"
#include "internal_pipeline_event.hpp"
#include "dev/dev_inspection.hpp"
#include "dev/dev_runtime.hpp"
#include "dev/diagnostics/dev_diagnostics.hpp"
#include "dx11/dx11_replacement_runtime.hpp"

namespace wuwa_tfr::dev {
namespace {

std::unique_ptr<Dx11ShaderCapture> g_dx11_capture;

void OnInitDx11CapturePipeline(reshade::api::device* owner,
    reshade::api::pipeline_layout, std::uint32_t count,
    const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline) {
  if (!g_dx11_capture || !owner) return;
  const auto result = CaptureDx11Pipeline(*g_dx11_capture, g_target_process,
      IsInternalPipelineEvent(), owner->get_api(), DeviceKey(owner),
      pipeline.handle, count, subobjects,
      dx11::ReplacementRuntime().original_bytecode_for_capture(owner));
  if (result == Dx11CaptureResult::Failed || result == Dx11CaptureResult::LimitReached) {
    const auto snapshot = g_dx11_capture->Snapshot();
    const auto errors = snapshot.failures + snapshot.limits_reached;
    if (errors == 1 || errors % 100 == 0)
      Log(reshade::log::level::warning, "DX11 capture: " + snapshot.last_error);
  }
}

}

void InitializeDx11Capture() {
  if (g_dump && g_target_process)
    g_dx11_capture = std::make_unique<Dx11ShaderCapture>(
        g_dump_path, WUWA_TFR_BUILD_COMMIT);
}

void RegisterDx11CaptureEvents() {
  if (g_dx11_capture)
    reshade::register_event<reshade::addon_event::init_pipeline>(OnInitDx11CapturePipeline);
}

void DrawDx11CaptureOverlay() {
  ImGui::TextUnformatted("DX11: read-only pixel shader capture of the bytecode the game supplied");
  ImGui::TextDisabled("Trace, manual capture and fade-control sampling below are DX12-only.");
  if (!g_dx11_capture) {
    ImGui::TextDisabled("Set Dump=1 and an absolute DumpPath before starting the game.");
    return;
  }
  const auto snapshot = g_dx11_capture->Snapshot();
  ImGui::Text("DX11 captures: %llu | duplicates: %llu | disassembly failures: %llu",
      static_cast<unsigned long long>(snapshot.captured),
      static_cast<unsigned long long>(snapshot.duplicates),
      static_cast<unsigned long long>(snapshot.disassembly_failures));
  ImGui::Text("Capture errors: %llu | limit rejections: %llu",
      static_cast<unsigned long long>(snapshot.failures),
      static_cast<unsigned long long>(snapshot.limits_reached));
  if (!snapshot.directory.empty()) {
    const auto path = snapshot.directory.u8string();
    ImGui::TextWrapped("Output: %s", reinterpret_cast<const char*>(path.c_str()));
  }
  if (!snapshot.last_error.empty())
    ImGui::TextWrapped("Last error: %s", snapshot.last_error.c_str());
}

}
