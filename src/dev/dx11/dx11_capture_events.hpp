// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <reshade.hpp>
#include <span>
#include "dev/dx11/dx11_shader_capture.hpp"

namespace wuwa_tfr::dev {

inline Dx11CaptureResult CaptureDx11Pipeline(Dx11ShaderCapture& capture,
    bool target_process, bool internal_event, reshade::api::device_api api,
    std::uintptr_t device, std::uint64_t pipeline, std::uint32_t count,
    const reshade::api::pipeline_subobject* subobjects,
    std::span<const std::uint8_t> original = {}) noexcept {
  if (!target_process || internal_event || api != reshade::api::device_api::d3d11 ||
      !device || !pipeline || count != 1 || !subobjects ||
      subobjects[0].type != reshade::api::pipeline_subobject_type::pixel_shader ||
      subobjects[0].count != 1 || !subobjects[0].data)
    return Dx11CaptureResult::Ignored;
  const auto& shader = *static_cast<const reshade::api::shader_desc*>(subobjects[0].data);
  if (!original.empty())
    return capture.Capture(original.data(), original.size(), device, pipeline);
  return capture.Capture(shader.code, shader.code_size, device, pipeline);
}

void InitializeDx11Capture();
void RegisterDx11CaptureEvents();
void DrawDx11CaptureOverlay();

}
