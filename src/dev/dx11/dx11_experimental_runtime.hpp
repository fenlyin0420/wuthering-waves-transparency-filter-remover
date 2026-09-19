// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <reshade.hpp>

namespace wuwa_tfr::dev {

void InitializeDx11ExperimentalRuntime();
void RegisterDx11ExperimentalRuntimeEvents();
void DrawDx11ExperimentalRuntimeOverlay();

}
