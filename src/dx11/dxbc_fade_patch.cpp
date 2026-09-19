// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dx11/dxbc_fade_patch.hpp"

#include <Windows.h>
#include <dxc/DxilHash/DxilHash.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include <algorithm>
#include <array>
#include <cstring>

namespace wuwa_tfr::dxbc {
namespace {

std::uint32_t Read32(const std::uint8_t* data) {
  std::uint32_t value = 0;
  std::memcpy(&value, data, sizeof(value));
  return value;
}

void Write32(std::uint8_t* data, std::uint32_t value) {
  std::memcpy(data, &value, sizeof(value));
}

bool PatchMin(std::vector<std::uint8_t>& bytes, const Program& program, std::size_t instruction) {
  const auto it = std::find_if(program.instructions.begin(), program.instructions.end(),
      [instruction](const auto& value) { return value.offset == instruction; });
  if (it == program.instructions.end() || it->word_count != 9 ||
      it->opcode != D3D10_SB_OPCODE_MIN || it->operands.size() != 3)
    return false;
  const auto at = program.shader_offset + it->offset;
  if (at + 36 > bytes.size()) return false;
  std::array<std::uint64_t, 2> address{};
  for (std::size_t i = 1; i < 3; ++i) {
    const auto& source = it->operands[i];
    if (source.type != D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER || source.indices.size() != 2 ||
        source.selection != 2 || !source.indices[0].relative.empty() ||
        !source.indices[1].relative.empty())
      return false;
    if (source.indices[0].immediate != it->operands[1].indices[0].immediate) return false;
    address[i - 1] = source.indices[1].immediate * 16 + source.swizzle[0] * 4;
  }
  if (address[0] == address[1]) return false;
  const auto* words = bytes.data() + at;
  if (Read32(words) != (ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(9) | D3D10_SB_OPCODE_MIN)) return false;
  Write32(bytes.data() + at, ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(8) | D3D10_SB_OPCODE_MIN);
  if (address[0] < address[1]) {
    const std::array<std::uint32_t, 3> retained{
        Read32(words + 24), Read32(words + 28), Read32(words + 32)};
    Write32(bytes.data() + at + 12, 0x00004001);
    Write32(bytes.data() + at + 16, 0x3f800000);
    for (std::size_t i = 0; i < retained.size(); ++i)
      Write32(bytes.data() + at + 20 + i * 4, retained[i]);
  } else {
    Write32(bytes.data() + at + 24, 0x00004001);
    Write32(bytes.data() + at + 28, 0x3f800000);
  }
  Write32(bytes.data() + at + 32,
      ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) | D3D10_SB_OPCODE_NOP);
  return true;
}

}

std::optional<FadePatch> PatchFadeEvidence(std::span<const std::uint8_t> bytecode) {
  if (bytecode.size() < 20) return std::nullopt;
  FadePatch result;
  result.bytecode.assign(bytecode.begin(), bytecode.end());
  const auto parsed = ParseProgram(result.bytecode);
  if (!parsed.program) return std::nullopt;
  if (!MayContainFadeEvidence(*parsed.program)) return std::nullopt;
  const auto graph = BuildFlowGraph(*parsed.program);
  if (!graph.error.empty()) return std::nullopt;
  for (const auto& evidence : AnalyzeFadeEvidence(*parsed.program, graph))
    if (evidence.rejection.empty() && evidence.coverage_shape_verified &&
        evidence.source_slice_complete && evidence.consumer_slice_complete &&
        evidence.constant_min_instructions.size() == 1 &&
        evidence.constant_min_instructions.front() < parsed.program->instructions.size())
      result.instruction_offsets.push_back(
          parsed.program->instructions[evidence.constant_min_instructions.front()].offset);
  std::sort(result.instruction_offsets.begin(), result.instruction_offsets.end());
  result.instruction_offsets.erase(
      std::unique(result.instruction_offsets.begin(), result.instruction_offsets.end()),
      result.instruction_offsets.end());
  if (result.instruction_offsets.empty()) return std::nullopt;
  for (const auto offset : result.instruction_offsets)
    if (!PatchMin(result.bytecode, *parsed.program, offset)) return std::nullopt;
  ComputeHashRetail(result.bytecode.data() + 20,
      static_cast<UINT32>(result.bytecode.size() - 20), result.bytecode.data() + 4);
  return result;
}

}
