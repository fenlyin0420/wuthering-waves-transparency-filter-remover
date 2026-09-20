// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

namespace wuwa_tfr::dev {

// Dev composition of the canonical DX11 replacement runtime: configuration,
// event registration and the diagnostic overlay. The runtime itself lives in
// src/dx11 and is shared with Production.
void InitializeDx11Replacement();
void RegisterDx11ReplacementEvents();
void DrawDx11ReplacementOverlay();

}  // namespace wuwa_tfr::dev
