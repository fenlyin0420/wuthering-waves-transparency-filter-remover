// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <unordered_set>

namespace wuwa_tfr::dev {

struct Dx11Disassembly {
  std::string text;
  std::string error;
};

Dx11Disassembly DisassembleDx11Shader(std::span<const std::uint8_t> bytes);

enum class Dx11CaptureResult { Ignored, Duplicate, Captured, Failed, LimitReached };

struct Dx11CaptureSnapshot {
  std::uint64_t captured = 0;
  std::uint64_t duplicates = 0;
  std::uint64_t disassembly_failures = 0;
  std::uint64_t failures = 0;
  std::uint64_t limits_reached = 0;
  std::filesystem::path directory;
  std::string last_error;
};

class Dx11ShaderCapture {
 public:
  using Disassembler = std::function<Dx11Disassembly(std::span<const std::uint8_t>)>;

  explicit Dx11ShaderCapture(std::filesystem::path dump_root, std::string build,
      Disassembler disassembler = DisassembleDx11Shader,
      std::size_t max_shaders = 65536, std::size_t max_shader_bytes = 64 * 1024 * 1024);

  Dx11CaptureResult Capture(const void* code, std::size_t size,
      std::uintptr_t device, std::uint64_t pipeline) noexcept;
  Dx11CaptureSnapshot Snapshot() const;

 private:
  void EnsureDirectory();
  Dx11CaptureResult CaptureLocked(std::span<const std::uint8_t> bytes,
      std::uintptr_t device, std::uint64_t pipeline);

  const std::filesystem::path dump_root_;
  const std::string build_;
  const Disassembler disassembler_;
  const std::size_t max_shaders_;
  const std::size_t max_shader_bytes_;
  mutable std::mutex mutex_;
  std::unordered_set<std::string> captured_;
  Dx11CaptureSnapshot snapshot_;
};

}
