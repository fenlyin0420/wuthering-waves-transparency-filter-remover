// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace wuwa_tfr::dx11 {

using Dx11ContentDigest = std::array<std::uint8_t, 32>;

std::optional<Dx11ContentDigest> DigestDx11Content(
    std::span<const std::uint8_t> bytes) noexcept;

}
