// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include <Windows.h>
#include <bcrypt.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <dxc/DxilHash/DxilHash.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include "dx11/dxbc_program.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;
using Microsoft::WRL::ComPtr;

void Require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

std::uint32_t U32(std::span<const std::uint8_t> bytes, std::size_t offset) {
  Require(offset <= bytes.size() && bytes.size() - offset >= 4, "Truncated word");
  std::uint32_t word;
  std::memcpy(&word, bytes.data() + offset, 4);
  return word;
}

void Set32(Bytes& bytes, std::size_t offset, std::uint32_t word) {
  Require(offset <= bytes.size() && bytes.size() - offset >= 4, "Invalid write offset");
  std::memcpy(bytes.data() + offset, &word, 4);
}

std::string Sha256(std::span<const std::uint8_t> bytes) {
  std::array<std::uint8_t, 32> digest{};
  Require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
      const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()),
      digest.data(), static_cast<ULONG>(digest.size())) >= 0, "SHA-256 failed");
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  for (auto value : digest) { result += hex[value >> 4]; result += hex[value & 15]; }
  return result;
}

Bytes Read(const std::filesystem::path& path) {
  const auto size = std::filesystem::file_size(path);
  Require(size >= 32 && size <= 64 * 1024 * 1024, "Input size outside probe limit");
  Bytes bytes(static_cast<std::size_t>(size));
  std::ifstream file(path, std::ios::binary);
  Require(static_cast<bool>(file.read(reinterpret_cast<char*>(bytes.data()), bytes.size())),
      "Cannot read input");
  return bytes;
}

std::string Disassemble(const Bytes& bytes) {
  ComPtr<ID3DBlob> text;
  Require(SUCCEEDED(D3DDisassemble(bytes.data(), bytes.size(),
      D3D_DISASM_ENABLE_INSTRUCTION_NUMBERING | D3D_DISASM_ENABLE_INSTRUCTION_OFFSET,
      nullptr, &text)) && text, "Disassembly rejected bytecode");
  return std::string(static_cast<const char*>(text->GetBufferPointer()));
}

Bytes Patch(const Bytes& original, std::size_t relative_offset) {
  const auto parsed = wuwa_tfr::dxbc::ParseProgram(original);
  Require(parsed.program.has_value(), parsed.error.c_str());
  const auto start = parsed.program->shader_offset;
  const auto instruction = std::find_if(parsed.program->instructions.begin(), parsed.program->instructions.end(),
      [relative_offset](const auto& ins) { return ins.offset == relative_offset; });
  Require(instruction != parsed.program->instructions.end() && instruction->word_count == 9,
      "Not a complete nine-word instruction boundary");
  const auto at = start + relative_offset;
  std::array<std::uint32_t, 9> words{};
  for (std::size_t i = 0; i != words.size(); ++i) words[i] = U32(original, at + i * 4);
  Require(words[0] == (ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(9) | D3D10_SB_OPCODE_MIN),
      "Expected unmodified scalar MIN instruction");
  const auto mask = (words[1] >> 4) & 15;
  Require(mask != 0 && (mask & (mask - 1)) == 0 &&
      words[1] == (0x00100002u | (mask << 4)), "Unsupported destination operand");
  const auto c1 = (words[3] >> 4) & 3;
  const auto c2 = (words[6] >> 4) & 3;
  Require(words[3] == (0x0020800au | (c1 << 4)) &&
      words[6] == (0x0020800au | (c2 << 4)), "Unsupported constant buffer operand");
  Require(words[4] == words[7] &&
      static_cast<std::uint64_t>(words[5]) * 4 + c1 ==
      static_cast<std::uint64_t>(words[8]) * 4 + c2 + 1,
      "Outside reverse-order encoding experiment");
  Bytes output = original;
  Set32(output, at, ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(8) | D3D10_SB_OPCODE_MIN);
  Set32(output, at + 12, 0x00004001);
  Set32(output, at + 16, 0x3f800000);
  Set32(output, at + 20, words[6]);
  Set32(output, at + 24, words[7]);
  Set32(output, at + 28, words[8]);
  Set32(output, at + 32, ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) | D3D10_SB_OPCODE_NOP);
  ComputeHashRetail(output.data() + 20, static_cast<UINT32>(output.size() - 20), output.data() + 4);
  for (std::size_t i = 0; i < output.size(); ++i)
    Require(output[i] == original[i] || (i >= 4 && i < 20) || (i >= at && i < at + 36),
        "Unexpected byte change");
  return output;
}

void Validate(ID3D11Device* device, const Bytes& bytes) {
  ComPtr<ID3D11PixelShader> shader;
  Require(SUCCEEDED(device->CreatePixelShader(bytes.data(), bytes.size(), nullptr, &shader)) && shader,
      "D3D11 CreatePixelShader rejected bytecode");
}

void Write(const std::filesystem::path& path, const void* data, std::size_t size) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  Require(static_cast<bool>(file), "Cannot create output");
  file.write(static_cast<const char*>(data), size);
  file.close();
  Require(static_cast<bool>(file), "Cannot finish output");
}

}

int wmain(int argc, wchar_t** argv) {
  try {
    Require(argc == 5, "Usage: dx11_operand_probe input.bin expected_sha256 instruction_offset new_output_directory");
    const auto input = Read(argv[1]);
    const auto expected = std::filesystem::path(argv[2]).string();
    Require(expected.size() == 64 && Sha256(input) == expected, "Research sample SHA-256 mismatch");
    std::size_t consumed = 0;
    const std::wstring offset_text(argv[3]);
    const auto offset = std::stoull(offset_text, &consumed, 0);
    Require(consumed == offset_text.size() && offset <= input.size(), "Invalid instruction offset");
    const auto before = Disassemble(input);
    const auto output = Patch(input, static_cast<std::size_t>(offset));
    const auto after = Disassemble(output);
    ComPtr<ID3D11Device> device;
    D3D_FEATURE_LEVEL level{};
    const D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
    Require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        requested, 1, D3D11_SDK_VERSION, &device, &level, nullptr)), "Cannot create D3D11 WARP device");
    Validate(device.Get(), input);
    Validate(device.Get(), output);
    auto tampered = input;
    tampered[4] ^= 1;
    bool rejected = false;
    try { Patch(tampered, offset); } catch (const std::exception&) { rejected = true; }
    Require(rejected, "Checksum negative control failed");
    rejected = false;
    try { Patch(input, offset + 4); } catch (const std::exception&) { rejected = true; }
    Require(rejected, "Instruction boundary negative control failed");
    rejected = false;
    try { Patch(output, offset); } catch (const std::exception&) { rejected = true; }
    Require(rejected, "Already-patched negative control failed");
    const std::filesystem::path directory(argv[4]);
    Require(std::filesystem::create_directory(directory), "Output directory must not already exist");
    Write(directory / "patched.bin", output.data(), output.size());
    Write(directory / "original.asm.txt", before.data(), before.size());
    Write(directory / "patched.asm.txt", after.data(), after.size());
    const std::string report = "mode=offline_explicit_sample_experiment\n"
        "semantic_matcher=none\nin_game_validation=pending\n"
        "operand_orientation=reverse_of_dx12_gate\nsemantic_authorization=none\n"
        "original_sha256=" + expected + "\npatched_sha256=" + Sha256(output) +
        "\ninstruction_offset=" + std::to_string(offset) +
        "\nbyte_changes=container_checksum_and_selected_36_byte_instruction_only\n"
        "patch=min_operand_one_to_float_one_plus_nop\n"
        "other_chunks=byte_identical\noriginal_create_pixel_shader=passed\n"
        "patched_create_pixel_shader=passed\nvalidation_device=D3D11_WARP_FL11_0\n"
        "negative_controls=checksum_instruction_boundary_already_patched_passed\n";
    Write(directory / "probe.txt", report.data(), report.size());
    std::cout << report;
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
