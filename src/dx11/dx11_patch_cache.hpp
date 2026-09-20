// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dx11/dx11_content_digest.hpp"

namespace wuwa_tfr::dx11 {

// Memoises the structural analysis result for one pixel shader body, keyed by a
// digest computed over that body. A stored null payload records a rejection, so
// an unsupported shader is analysed once per process rather than once per
// creation. Entries are immutable and shared; a reader holds its own reference
// and never observes eviction, because entries are never evicted: once the
// bound is reached the cache stops admitting, which keeps memory bounded
// without making a served pointer expire.
class Dx11ShaderPatchCache {
 public:
  using Bytecode = std::vector<std::uint8_t>;
  using Entry = std::shared_ptr<const Bytecode>;

  struct Stats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t admissions_refused = 0;
    std::size_t entries = 0;
  };

  explicit Dx11ShaderPatchCache(std::size_t max_entries = 16384) noexcept
      : max_entries_(max_entries) {}

  // Returns nothing when the digest has not been analysed yet; an engaged
  // result holds the patched bytecode, or null when the shader was rejected.
  std::optional<Entry> Find(const Dx11ContentDigest& digest) const {
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(digest);
    if (it == entries_.end()) {
      ++stats_.misses;
      return std::nullopt;
    }
    ++stats_.hits;
    return it->second;
  }

  // Records an analysis result. A null entry records a rejection. Storing over
  // an existing digest keeps the first result: the digest determines it.
  void Store(const Dx11ContentDigest& digest, Entry entry) {
    std::lock_guard lock(mutex_);
    if (entries_.find(digest) != entries_.end()) return;
    if (entries_.size() >= max_entries_) {
      ++stats_.admissions_refused;
      return;
    }
    entries_.emplace(digest, std::move(entry));
  }

  static Entry Accepted(Bytecode patched) {
    return std::make_shared<const Bytecode>(std::move(patched));
  }

  static Entry Rejected() noexcept { return Entry{}; }

  std::size_t size() const {
    std::lock_guard lock(mutex_);
    return entries_.size();
  }

  std::size_t max_entries() const noexcept { return max_entries_; }

  Stats stats() const {
    std::lock_guard lock(mutex_);
    Stats copy = stats_;
    copy.entries = entries_.size();
    return copy;
  }

 private:
  struct DigestHash {
    std::size_t operator()(const Dx11ContentDigest& value) const noexcept {
      std::size_t result = 1469598103934665603ull;
      for (const auto byte : value) result = (result ^ byte) * 1099511628211ull;
      return result;
    }
  };

  const std::size_t max_entries_;
  mutable std::mutex mutex_;
  mutable Stats stats_;
  std::unordered_map<Dx11ContentDigest, Entry, DigestHash> entries_;
};

}  // namespace wuwa_tfr::dx11
