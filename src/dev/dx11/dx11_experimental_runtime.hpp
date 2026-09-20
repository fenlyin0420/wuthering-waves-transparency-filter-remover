// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <reshade.hpp>

#include <cstdint>
#include <span>

namespace wuwa_tfr::dev {

void InitializeDx11ExperimentalRuntime();
void RegisterDx11ExperimentalRuntimeEvents();
void DrawDx11ExperimentalRuntimeOverlay();
std::span<const std::uint8_t> Dx11OriginalShaderForCapture(
    reshade::api::device* owner) noexcept;

}
