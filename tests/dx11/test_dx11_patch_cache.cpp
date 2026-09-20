// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "test_check.hpp"
#include "dx11/dx11_patch_cache.hpp"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using namespace wuwa_tfr::dx11;

namespace {

Dx11ContentDigest DigestOf(std::uint8_t seed) {
  const std::vector<std::uint8_t> bytes(64, seed);
  const auto digest = DigestDx11Content(bytes);
  CHECK(digest.has_value());
  return *digest;
}

}  // namespace

int main() {
  // An unseen shader is reported as unknown, so the caller analyses it once.
  {
    Dx11ShaderPatchCache cache;
    CHECK(!cache.Find(DigestOf(1)).has_value());
    CHECK(cache.stats().misses == 1);
    CHECK(cache.stats().hits == 0);
    CHECK(cache.size() == 0);
  }

  // An accepted shader serves its patched bytecode without re-analysis.
  {
    Dx11ShaderPatchCache cache;
    const auto digest = DigestOf(2);
    cache.Store(digest, Dx11ShaderPatchCache::Accepted({1, 2, 3, 4}));
    const auto found = cache.Find(digest);
    CHECK(found.has_value());
    CHECK(*found != nullptr);
    CHECK(**found == std::vector<std::uint8_t>({1, 2, 3, 4}));
    CHECK(cache.stats().hits == 1);
    CHECK(cache.size() == 1);
  }

  // A rejection is memoised as an engaged, null result: known, and not
  // patchable. Distinguishing it from "unknown" is what keeps an unsupported
  // shader from being analysed on every creation.
  {
    Dx11ShaderPatchCache cache;
    const auto digest = DigestOf(3);
    cache.Store(digest, Dx11ShaderPatchCache::Rejected());
    const auto found = cache.Find(digest);
    CHECK(found.has_value());
    CHECK(*found == nullptr);
    CHECK(cache.stats().hits == 1);
    CHECK(cache.stats().misses == 0);
  }

  // The digest determines the result, so a second store for the same digest
  // does not displace the first.
  {
    Dx11ShaderPatchCache cache;
    const auto digest = DigestOf(4);
    cache.Store(digest, Dx11ShaderPatchCache::Accepted({7}));
    cache.Store(digest, Dx11ShaderPatchCache::Accepted({8}));
    const auto found = cache.Find(digest);
    CHECK(found.has_value());
    CHECK(**found == std::vector<std::uint8_t>({7}));
    CHECK(cache.size() == 1);
  }

  // Distinct shader bodies do not share an entry.
  {
    Dx11ShaderPatchCache cache;
    cache.Store(DigestOf(5), Dx11ShaderPatchCache::Accepted({5}));
    cache.Store(DigestOf(6), Dx11ShaderPatchCache::Accepted({6}));
    CHECK(**cache.Find(DigestOf(5)) == std::vector<std::uint8_t>({5}));
    CHECK(**cache.Find(DigestOf(6)) == std::vector<std::uint8_t>({6}));
    CHECK(cache.size() == 2);
  }

  // At the bound the cache stops admitting rather than evicting: a served
  // entry never expires under its reader, and memory stays bounded. A refused
  // shader is analysed again next time, which is a cost, not a defect.
  {
    Dx11ShaderPatchCache cache(2);
    cache.Store(DigestOf(10), Dx11ShaderPatchCache::Accepted({10}));
    cache.Store(DigestOf(11), Dx11ShaderPatchCache::Accepted({11}));
    const auto retained = cache.Find(DigestOf(10));
    cache.Store(DigestOf(12), Dx11ShaderPatchCache::Accepted({12}));
    CHECK(cache.size() == 2);
    CHECK(cache.stats().admissions_refused == 1);
    CHECK(!cache.Find(DigestOf(12)).has_value());
    CHECK(cache.Find(DigestOf(10)).has_value());
    CHECK(**retained == std::vector<std::uint8_t>({10}));
  }

  // Concurrent creations on several shader-loading threads observe one
  // consistent result per digest.
  {
    Dx11ShaderPatchCache cache;
    constexpr int kThreads = 8;
    constexpr int kDigests = 16;
    std::atomic<int> disagreements{0};
    std::vector<std::thread> workers;
    for (int worker = 0; worker < kThreads; ++worker) {
      workers.emplace_back([&, worker] {
        for (int index = 0; index < kDigests; ++index) {
          const auto digest = DigestOf(static_cast<std::uint8_t>(100 + index));
          if (!cache.Find(digest))
            cache.Store(digest, Dx11ShaderPatchCache::Accepted(
                {static_cast<std::uint8_t>(index)}));
          const auto found = cache.Find(digest);
          if (found && *found &&
              (*found)->front() != static_cast<std::uint8_t>(index))
            ++disagreements;
          (void)worker;
        }
      });
    }
    for (auto& worker : workers) worker.join();
    CHECK(disagreements.load() == 0);
    CHECK(cache.size() == kDigests);
  }

  return 0;
}
