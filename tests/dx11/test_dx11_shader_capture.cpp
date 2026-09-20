// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "test_check.hpp"
#include "dev/dx11/dx11_capture_events.hpp"
#include "dx11/dx11_content_digest.hpp"

#include <Windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace wuwa_tfr::dev;
using namespace wuwa_tfr::dx11;
using namespace reshade::api;

std::string Read(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  CHECK(file.good());
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::vector<std::uint8_t> Compile(const char* source) {
  Microsoft::WRL::ComPtr<ID3DBlob> bytes, errors;
  CHECK(SUCCEEDED(D3DCompile(source, std::strlen(source), "capture_test.hlsl",
      nullptr, nullptr, "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
      &bytes, &errors)));
  const auto* start = static_cast<const std::uint8_t*>(bytes->GetBufferPointer());
  return {start, start + bytes->GetBufferSize()};
}

int main() {
  const std::array<std::uint8_t, 24> first{
      'D', 'X', 'B', 'C', 1, 2, 3, 4, 5, 6, 7, 8,
      9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
  auto changed = first;
  changed.back() ^= 1;
  CHECK(std::equal(first.begin() + 4, first.begin() + 20, changed.begin() + 4));
  const auto first_digest = DigestDx11Content(first);
  const auto changed_digest = DigestDx11Content(changed);
  CHECK(first_digest && changed_digest && *first_digest != *changed_digest);
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  const auto root = std::filesystem::current_path() / "dx11-capture-tests" /
      (std::to_string(GetCurrentProcessId()) + "-" + std::to_string(now.dwLowDateTime));
  std::filesystem::create_directories(root);
  const auto shader = Compile(
      "float4 main(float4 p : SV_Position) : SV_Target { clip(p.x - 4); return 1; }");
  const auto other = Compile("float4 main() : SV_Target { return float4(1,0,0,1); }");
  const std::string original(reinterpret_cast<const char*>(shader.data()), shader.size());
  Dx11ShaderCapture capture(root, "test-build");
  shader_desc desc{};
  desc.code = shader.data();
  desc.code_size = shader.size();
  pipeline_subobject subobject{pipeline_subobject_type::pixel_shader, 1, &desc};
  const auto observe = [&](bool target, bool internal, device_api api,
                           std::uint32_t count, const pipeline_subobject* objects) {
    return CaptureDx11Pipeline(capture, target, internal, api, 1, 2, count, objects);
  };
  CHECK(observe(false, false, device_api::d3d11, 1, &subobject) == Dx11CaptureResult::Ignored);
  CHECK(observe(true, true, device_api::d3d11, 1, &subobject) == Dx11CaptureResult::Ignored);
  CHECK(observe(true, false, device_api::d3d12, 1, &subobject) == Dx11CaptureResult::Ignored);
  CHECK(observe(true, false, device_api::d3d11, 0, &subobject) == Dx11CaptureResult::Ignored);
  CHECK(observe(true, false, device_api::d3d11, 2, &subobject) == Dx11CaptureResult::Ignored);
  CHECK(observe(true, false, device_api::d3d11, 1, nullptr) == Dx11CaptureResult::Ignored);
  subobject.type = pipeline_subobject_type::vertex_shader;
  CHECK(observe(true, false, device_api::d3d11, 1, &subobject) == Dx11CaptureResult::Ignored);
  subobject.type = pipeline_subobject_type::pixel_shader;
  subobject.count = 2;
  CHECK(observe(true, false, device_api::d3d11, 1, &subobject) == Dx11CaptureResult::Ignored);
  subobject.count = 1;
  subobject.data = nullptr;
  CHECK(observe(true, false, device_api::d3d11, 1, &subobject) == Dx11CaptureResult::Ignored);
  subobject.data = &desc;
  CHECK(capture.Capture(nullptr, shader.size(), 1, 2) == Dx11CaptureResult::Ignored);
  CHECK(capture.Capture(shader.data(), 0, 1, 2) == Dx11CaptureResult::Ignored);
  CHECK(capture.Capture(shader.data(), shader.size(), 0, 2) == Dx11CaptureResult::Ignored);
  CHECK(capture.Capture(shader.data(), shader.size(), 1, 0) == Dx11CaptureResult::Ignored);
  CHECK(capture.Snapshot().directory.empty());
  CHECK(observe(true, false, device_api::d3d11, 1, &subobject) == Dx11CaptureResult::Captured);
  Dx11ShaderCapture original_override(root, "test-build");
  desc.code = other.data();
  desc.code_size = other.size();
  CHECK(CaptureDx11Pipeline(original_override, true, false, device_api::d3d11,
      1, 2, 1, &subobject, shader) == Dx11CaptureResult::Captured);
  bool override_saved = false;
  for (const auto& entry :
      std::filesystem::directory_iterator(original_override.Snapshot().directory)) {
    if (entry.path().extension() == ".bin")
      override_saved = Read(entry.path()) == original;
  }
  CHECK(override_saved);
  desc.code = shader.data();
  desc.code_size = shader.size();
  std::vector<std::thread> threads;
  for (int i = 0; i != 12; ++i) {
    threads.emplace_back([&, i] {
      CHECK(capture.Capture(shader.data(), shader.size(), 10 + i, 20 + i) ==
          Dx11CaptureResult::Duplicate);
      const auto result = capture.Capture(other.data(), other.size(), 10 + i, 20 + i);
      CHECK(result == Dx11CaptureResult::Duplicate || result == Dx11CaptureResult::Captured);
    });
  }
  for (auto& thread : threads) thread.join();
  const auto snapshot = capture.Snapshot();
  CHECK(snapshot.captured == 2);
  CHECK(snapshot.duplicates == 23);
  CHECK(snapshot.failures == 0);
  CHECK(snapshot.disassembly_failures == 0);
  std::size_t metadata_count = 0;
  bool found_original = false;
  for (const auto& entry : std::filesystem::directory_iterator(snapshot.directory)) {
    const auto name = entry.path().filename().string();
    if (!name.ends_with(".capture.meta.txt")) continue;
    ++metadata_count;
    const auto digest = name.substr(0, 64);
    CHECK(digest.size() == 64);
    CHECK(digest.find_first_not_of("0123456789abcdef") == std::string::npos);
    const auto metadata = Read(entry.path());
    CHECK(metadata.find("mutation=none\n") != std::string::npos);
    CHECK(metadata.find("build=test-build\n") != std::string::npos);
    CHECK(metadata.find("sha256=" + digest + "\n") != std::string::npos);
    CHECK(metadata.find("disassembly=success\n") != std::string::npos);
    const auto bytes = Read(snapshot.directory / (digest + ".original.bin"));
    if (bytes == original) found_original = true;
    const auto assembly = Read(snapshot.directory / (digest + ".original.asm.txt"));
    CHECK(assembly.find("ps_5_0") != std::string::npos);
  }
  CHECK(found_original);
  CHECK(metadata_count == 2);
  CHECK(std::string(reinterpret_cast<const char*>(shader.data()), shader.size()) == original);

  Dx11ShaderCapture separate(root, "test-build");
  CHECK(separate.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Captured);
  CHECK(separate.Snapshot().directory != snapshot.directory);

  const auto blocked = root / "blocked";
  std::ofstream(blocked) << "not a directory";
  Dx11ShaderCapture retry(blocked, "test-build");
  CHECK(retry.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Failed);
  CHECK(retry.Snapshot().captured == 0);
  CHECK(retry.Snapshot().failures == 1);
  CHECK(std::filesystem::remove(blocked));
  CHECK(retry.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Captured);

  Dx11ShaderCapture unavailable(root, "test-build", [](auto) -> Dx11Disassembly {
    return {{}, "unavailable_for_test"};
  });
  CHECK(unavailable.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Captured);
  CHECK(unavailable.Snapshot().disassembly_failures == 1);
  bool saved_raw = false;
  for (const auto& entry : std::filesystem::directory_iterator(unavailable.Snapshot().directory)) {
    if (entry.path().extension() == ".bin") saved_raw = Read(entry.path()) == original;
    CHECK(!entry.path().filename().string().ends_with(".asm.txt"));
  }
  CHECK(saved_raw);

  const char known[] = "abc";
  Dx11ShaderCapture known_digest(root, "test-build", [](auto) -> Dx11Disassembly {
    return {{}, "not_shader_bytecode"};
  });
  CHECK(known_digest.Capture(known, 3, 1, 2) == Dx11CaptureResult::Captured);
  CHECK(Read(known_digest.Snapshot().directory /
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad.original.bin") == "abc");

  Dx11ShaderCapture partial(root, "test-build");
  CHECK(partial.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Captured);
  std::string other_digest;
  for (const auto& entry : std::filesystem::directory_iterator(snapshot.directory)) {
    if (entry.path().extension() == ".bin" && Read(entry.path()) != original)
      other_digest = entry.path().filename().string().substr(0, 64);
  }
  CHECK(!other_digest.empty());
  const auto blocker = partial.Snapshot().directory / (other_digest + ".capture.meta.tmp");
  CHECK(std::filesystem::create_directory(blocker));
  CHECK(partial.Capture(other.data(), other.size(), 1, 2) == Dx11CaptureResult::Failed);
  CHECK(partial.Snapshot().captured == 1);
  CHECK(partial.Snapshot().last_error.find("Cannot open capture file; errno=") == 0);
  CHECK(partial.Snapshot().last_error.find("; win32=5;") != std::string::npos);
  CHECK(partial.Snapshot().last_error.find(other_digest + ".capture.meta.tmp") != std::string::npos);
  CHECK(!std::filesystem::exists(partial.Snapshot().directory / (other_digest + ".capture.meta.txt")));
  CHECK(std::filesystem::remove(blocker));
  CHECK(partial.Capture(other.data(), other.size(), 1, 2) == Dx11CaptureResult::Captured);

  Dx11ShaderCapture removed_directory(root, "test-build");
  CHECK(removed_directory.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Captured);
  const auto removed_path = removed_directory.Snapshot().directory;
  for (const auto& entry : std::filesystem::directory_iterator(removed_path)) {
    CHECK(entry.is_regular_file());
    CHECK(std::filesystem::remove(entry.path()));
  }
  CHECK(std::filesystem::remove(removed_path));
  CHECK(removed_directory.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Captured);
  CHECK(std::filesystem::is_directory(removed_directory.Snapshot().directory));
  CHECK(removed_directory.Snapshot().directory != removed_path);
  CHECK(removed_directory.Capture(other.data(), other.size(), 1, 2) == Dx11CaptureResult::Captured);

  Dx11ShaderCapture limited(root, "test-build", DisassembleDx11Shader, 1, shader.size());
  CHECK(limited.Capture(shader.data(), shader.size() + 1, 1, 2) == Dx11CaptureResult::LimitReached);
  CHECK(limited.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Captured);
  CHECK(limited.Capture(other.data(), other.size(), 1, 2) == Dx11CaptureResult::LimitReached);
  CHECK(limited.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Duplicate);
  CHECK(limited.Snapshot().limits_reached == 2);

  Dx11ShaderCapture relative("relative", "test-build");
  CHECK(relative.Capture(shader.data(), shader.size(), 1, 2) == Dx11CaptureResult::Failed);
  std::puts("DX11 capture: isolation, exact bytes, disassembly, concurrency, retry and limits passed");
}
