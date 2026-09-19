// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dxbc_test_support.hpp"
#include "dx11/dxbc_fade_patch.hpp"

#include <d3d11.h>
#include <dxc/DxilHash/DxilHash.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>
#include <wrl/client.h>

#include <filesystem>
#include <fstream>
#include <iostream>

using namespace dxbc_test;
using namespace wuwa_tfr::dxbc;
using Microsoft::WRL::ComPtr;

std::uint32_t Word(const Bytes& bytes, std::size_t at) {
  CHECK(at + 4 <= bytes.size());
  std::uint32_t value = 0;
  std::memcpy(&value, bytes.data() + at, 4);
  return value;
}

struct Case {
  Bytes original;
  Bytes patched;
  std::size_t at = 0;
};

Case Patch(const Bytes& source) {
  Case result;
  result.original = source;
  const auto patched = PatchFadeEvidence(source);
  CHECK(patched.has_value());
  CHECK(patched->instruction_offsets.size() == 1);
  result.patched = patched->bytecode;
  const auto parsed = ParseProgram(source);
  CHECK(parsed.program.has_value());
  result.at = parsed.program->shader_offset + patched->instruction_offsets.front();
  CHECK(result.original.size() == result.patched.size());
  for (std::size_t i = 0; i < result.original.size(); ++i)
    CHECK(result.original[i] == result.patched[i] || (i >= 4 && i < 20) ||
        (i >= result.at && i < result.at + 36));
  auto verified = result.patched;
  ComputeHashRetail(verified.data() + 20, static_cast<UINT32>(verified.size() - 20), verified.data() + 4);
  CHECK(verified == result.patched);
  CHECK(Word(result.patched, result.at) ==
      (ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(8) | D3D10_SB_OPCODE_MIN));
  CHECK(Word(result.patched, result.at + 32) ==
      (ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) | D3D10_SB_OPCODE_NOP));
  return result;
}

void CheckRealCorpus(const std::filesystem::path& directory) {
  ComPtr<ID3D11Device> device;
  const D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
  CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, requested, 1,
      D3D11_SDK_VERSION, &device, nullptr, nullptr)));
  std::size_t patched_shaders = 0, patched_sites = 0;
  for (const auto& file : std::filesystem::directory_iterator(directory)) {
    if (!file.is_regular_file() || !file.path().filename().string().ends_with(".original.bin")) continue;
    std::ifstream stream(file.path(), std::ios::binary);
    const Bytes source((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    CHECK(!source.empty());
    const auto patched = PatchFadeEvidence(source);
    if (!patched) continue;
    ++patched_shaders;
    patched_sites += patched->instruction_offsets.size();
    ComPtr<ID3D11PixelShader> shader;
    CHECK(SUCCEEDED(device->CreatePixelShader(source.data(), source.size(), nullptr, &shader)) && shader);
    ComPtr<ID3D11PixelShader> replacement;
    CHECK(SUCCEEDED(device->CreatePixelShader(patched->bytecode.data(), patched->bytecode.size(),
        nullptr, &replacement)) && replacement);
  }
  CHECK(patched_shaders > 0);
  std::cout << "patched_shaders=" << patched_shaders << " patched_sites=" << patched_sites
            << " warp_create_pixel_shader=passed\n";
}

int main(int argc, char** argv) {
  {
    const Case lower_operand_two = Patch(FixtureBytes());
    const auto at = lower_operand_two.at;
    CHECK(Word(lower_operand_two.patched, at + 24) == 0x00004001);
    CHECK(Word(lower_operand_two.patched, at + 28) == 0x3f800000);
    for (std::size_t word = 1; word < 6; ++word)
      CHECK(Word(lower_operand_two.patched, at + word * 4) ==
          Word(lower_operand_two.original, at + word * 4));
  }
  {
    const Case lower_operand_one = Patch(FixtureBytes(false, 0, false, true));
    const auto at = lower_operand_one.at;
    CHECK(Word(lower_operand_one.patched, at + 12) == 0x00004001);
    CHECK(Word(lower_operand_one.patched, at + 16) == 0x3f800000);
    for (std::size_t word = 0; word < 3; ++word)
      CHECK(Word(lower_operand_one.patched, at + 20 + word * 4) ==
          Word(lower_operand_one.original, at + 24 + word * 4));
    for (std::size_t word = 1; word < 3; ++word)
      CHECK(Word(lower_operand_one.patched, at + word * 4) ==
          Word(lower_operand_one.original, at + word * 4));
  }
  Patch(FixtureBytes(false, 3));
  Patch(FixtureBytes(false, 0, true));
  Patch(FixtureBytes(false, 3, true));
  Patch(FixtureBytes(false, 3, true, true));

  {
    CHECK(!PatchFadeEvidence(FixtureBytes(true)).has_value());
  }
  {
    auto shared = FixtureCode();
    shared.words.pop_back();
    shared.Add(D3D10_SB_OPCODE_MOV,
        {Destination(0, 1, D3D10_SB_OPERAND_TYPE_OUTPUT), Temp(1)});
    shared.Add(D3D10_SB_OPCODE_RET);
    CHECK(!PatchFadeEvidence(Container(shared.words)).has_value());
  }
  {
    auto shared = FixtureCode();
    shared.words.pop_back();
    shared.Add(D3D10_SB_OPCODE_ADD,
        {Destination(0, 1, D3D10_SB_OPERAND_TYPE_OUTPUT), Temp(6), Temp(1)});
    shared.Add(D3D10_SB_OPCODE_RET);
    CHECK(!PatchFadeEvidence(Container(shared.words)).has_value());
  }
  {
    auto overwritten = FixtureCode();
    overwritten.words.pop_back();
    overwritten.Add(D3D10_SB_OPCODE_MOV, {Destination(1), Literal()});
    overwritten.Add(D3D10_SB_OPCODE_MOV,
        {Destination(0, 1, D3D10_SB_OPERAND_TYPE_OUTPUT), Temp(1)});
    overwritten.Add(D3D10_SB_OPCODE_RET);
    CHECK(PatchFadeEvidence(Container(overwritten.words)).has_value());
  }
  CHECK(!PatchFadeEvidence(Bytes{}).has_value());
  CHECK(!PatchFadeEvidence(Bytes(19, 0)).has_value());

  if (argc > 1) CheckRealCorpus(argv[1]);
  return 0;
}
