// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include "dx11/dxbc_fade_evidence.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace wuwa_tfr::dxbc {

struct FadePatch {
  std::vector<std::uint8_t> bytecode;
  std::vector<std::size_t> instruction_offsets;
};

std::optional<FadePatch> PatchFadeEvidence(std::span<const std::uint8_t> bytecode);

}
