// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dev/dx11/dx11_content_digest.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <limits>

namespace wuwa_tfr::dev {

std::optional<Dx11ContentDigest> DigestDx11Content(
    std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() > std::numeric_limits<ULONG>::max()) return std::nullopt;
  Dx11ContentDigest digest{};
  if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
          const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()),
          digest.data(), static_cast<ULONG>(digest.size())) < 0)
    return std::nullopt;
  return digest;
}

}
