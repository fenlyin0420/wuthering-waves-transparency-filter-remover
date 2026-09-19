// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dev/dx11/dx11_shader_capture.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace wuwa_tfr::dev {
namespace {

struct SystemCompiler {
  HMODULE module = LoadLibraryExW(
      L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  ~SystemCompiler() { if (module) FreeLibrary(module); }
};

std::string Digest(std::span<const std::uint8_t> bytes) {
  std::array<unsigned char, 32> digest{};
  if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
          const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()),
          digest.data(), static_cast<ULONG>(digest.size())) < 0)
    throw std::runtime_error("SHA-256 failed");
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(64);
  for (const auto value : digest) {
    result.push_back(hex[value >> 4]);
    result.push_back(hex[value & 15]);
  }
  return result;
}

[[noreturn]] void ThrowCaptureFileError(const char* operation,
    const std::filesystem::path& path) {
  const int crt_error = errno;
  unsigned long windows_error = 0;
  _get_doserrno(&windows_error);
  const auto utf8 = path.u8string();
  throw std::runtime_error(std::string(operation) +
      "; errno=" + std::to_string(crt_error) +
      "; win32=" + std::to_string(windows_error) +
      "; path=" + std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()));
}

void WriteFile(const std::filesystem::path& path, const void* data, std::size_t size) {
  errno = 0;
  _set_doserrno(0);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) ThrowCaptureFileError("Cannot open capture file", path);
  file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  if (!file) ThrowCaptureFileError("Cannot write capture file", path);
  file.close();
  if (!file) ThrowCaptureFileError("Cannot finish capture file", path);
}

}

Dx11Disassembly DisassembleDx11Shader(std::span<const std::uint8_t> bytes) {
  SystemCompiler compiler;
  if (!compiler.module) return {{}, "system_d3dcompiler_47_unavailable"};
  const auto disassemble = reinterpret_cast<pD3DDisassemble>(
      GetProcAddress(compiler.module, "D3DDisassemble"));
  if (!disassemble) return {{}, "D3DDisassemble_unavailable"};
  Microsoft::WRL::ComPtr<ID3DBlob> blob;
  const HRESULT result = disassemble(bytes.data(), bytes.size(),
      D3D_DISASM_ENABLE_INSTRUCTION_NUMBERING | D3D_DISASM_ENABLE_INSTRUCTION_OFFSET,
      nullptr, &blob);
  if (FAILED(result) || !blob)
    return {{}, "D3DDisassemble_failed_" + std::to_string(result)};
  const auto* text = static_cast<const char*>(blob->GetBufferPointer());
  std::size_t size = blob->GetBufferSize();
  while (size && text[size - 1] == '\0') --size;
  if (!size) return {{}, "empty_disassembly"};
  return {std::string(text, size), {}};
}

Dx11ShaderCapture::Dx11ShaderCapture(std::filesystem::path dump_root,
    std::string build, Disassembler disassembler, std::size_t max_shaders,
    std::size_t max_shader_bytes)
    : dump_root_(std::move(dump_root)), build_(std::move(build)),
      disassembler_(std::move(disassembler)), max_shaders_(max_shaders),
      max_shader_bytes_(max_shader_bytes) {}

void Dx11ShaderCapture::EnsureDirectory() {
  if (!snapshot_.directory.empty()) {
    if (std::filesystem::is_directory(snapshot_.directory)) return;
    snapshot_.directory.clear();
    captured_.clear();
  }
  if (dump_root_.empty() || !dump_root_.is_absolute())
    throw std::runtime_error("DumpPath must be an absolute path");
  const auto parent = dump_root_ / "dx11";
  std::filesystem::create_directories(parent);
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  const std::uint64_t timestamp =
      (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
  static std::atomic<std::uint64_t> serial{0};
  for (unsigned attempt = 0; attempt != 16; ++attempt) {
    const auto directory = parent / ("session-" + std::to_string(timestamp) + "-" +
        std::to_string(GetCurrentProcessId()) + "-" + std::to_string(serial++));
    if (std::filesystem::create_directory(directory)) {
      snapshot_.directory = directory;
      return;
    }
  }
  throw std::runtime_error("Cannot create an exclusive capture session");
}

Dx11CaptureResult Dx11ShaderCapture::Capture(const void* code, std::size_t size,
    std::uintptr_t device, std::uint64_t pipeline) noexcept {
  try {
    std::lock_guard lock(mutex_);
    if (!code || !size || !device || !pipeline) return Dx11CaptureResult::Ignored;
    try {
      if (size > max_shader_bytes_ || size > std::numeric_limits<ULONG>::max()) {
        ++snapshot_.limits_reached;
        snapshot_.last_error = "Shader byte-size limit reached; capture incomplete";
        return Dx11CaptureResult::LimitReached;
      }
      return CaptureLocked({static_cast<const std::uint8_t*>(code), size}, device, pipeline);
    } catch (const std::exception& error) {
      ++snapshot_.failures;
      snapshot_.last_error = error.what();
    } catch (...) {
      ++snapshot_.failures;
      snapshot_.last_error = "Unexpected capture failure";
    }
  } catch (...) {
  }
  return Dx11CaptureResult::Failed;
}

Dx11CaptureResult Dx11ShaderCapture::CaptureLocked(std::span<const std::uint8_t> bytes,
    std::uintptr_t device, std::uint64_t pipeline) {
  EnsureDirectory();
  const std::string digest = Digest(bytes);
  if (captured_.contains(digest)) {
    ++snapshot_.duplicates;
    return Dx11CaptureResult::Duplicate;
  }
  if (captured_.size() >= max_shaders_) {
    ++snapshot_.limits_reached;
    snapshot_.last_error = "Shader count limit reached; capture incomplete";
    return Dx11CaptureResult::LimitReached;
  }
  const std::string base = digest + ".original";
  WriteFile(snapshot_.directory / (base + ".bin"), bytes.data(), bytes.size());
  Dx11Disassembly disassembly;
  try {
    disassembly = disassembler_(bytes);
  } catch (...) {
    disassembly.error = "disassembler_exception";
  }
  const bool disassembled = !disassembly.text.empty() && disassembly.error.empty();
  if (disassembled) {
    WriteFile(snapshot_.directory / (base + ".asm.txt"),
        disassembly.text.data(), disassembly.text.size());
  }
  std::ostringstream metadata;
  metadata << "format=wuwa_tfr_dx11_capture_v1\n"
           << "source=reshade_runtime_init_pipeline_observed_bytecode\n"
           << "api=d3d11\nstage=pixel\nselection=all_observed_pixel_shaders\n"
           << "analysis=none\nmutation=none\n"
           << "build=" << build_ << '\n'
           << "sha256=" << digest << '\n'
           << "bytecode_size=" << bytes.size() << '\n'
           << "first_device_observation=" << device << '\n'
           << "first_pipeline_observation=" << pipeline << '\n'
           << "bytecode_file=" << base << ".bin\n"
           << "disassembly=" << (disassembled ? "success" : "failed") << '\n';
  if (disassembled) metadata << "disassembly_file=" << base << ".asm.txt\n";
  else metadata << "disassembly_error=" << disassembly.error << '\n';
  const std::string contents = metadata.str();
  const auto pending = snapshot_.directory / (digest + ".capture.meta.tmp");
  WriteFile(pending, contents.data(), contents.size());
  const auto [entry, inserted] = captured_.insert(digest);
  try {
    std::filesystem::rename(pending, snapshot_.directory / (digest + ".capture.meta.txt"));
  } catch (...) {
    if (inserted) captured_.erase(entry);
    throw;
  }
  ++snapshot_.captured;
  if (!disassembled) ++snapshot_.disassembly_failures;
  return Dx11CaptureResult::Captured;
}

Dx11CaptureSnapshot Dx11ShaderCapture::Snapshot() const {
  std::lock_guard lock(mutex_);
  return snapshot_;
}

}
