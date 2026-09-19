// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dx11/dxbc_program.hpp"

#include <Windows.h>
#include <dxc/DxilHash/DxilHash.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace wuwa_tfr::dxbc {
namespace {

void Require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}

std::uint32_t Word(std::span<const std::uint8_t> bytes, std::size_t offset) {
  Require(offset <= bytes.size() && bytes.size() - offset >= 4, "Truncated word");
  std::uint32_t value;
  std::memcpy(&value, bytes.data() + offset, 4);
  return value;
}

struct Reader {
  std::span<const std::uint8_t> bytes;
  std::size_t cursor = 0;
  std::uint32_t Next() {
    auto value = Word(bytes, cursor);
    cursor += 4;
    return value;
  }
};

Operand ReadOperand(Reader& reader, unsigned depth = 0) {
  Require(depth < 4, "Operand nesting limit");
  Operand result;
  const auto token = reader.Next();
  const auto count = DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token);
  Require(count != D3D10_SB_OPERAND_N_COMPONENT, "Unsupported component count");
  result.components = count == D3D10_SB_OPERAND_4_COMPONENT ? 4 : static_cast<unsigned>(count);
  result.type = DECODE_D3D10_SB_OPERAND_TYPE(token);
  if (result.components == 4) {
    result.selection = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(token);
    Require(result.selection <= D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE, "Invalid component selection");
    result.mask = (token >> 4) & 15;
    for (unsigned i = 0; i < 4; ++i)
      result.swizzle[i] = result.selection == D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE
          ? DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(token)
          : DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(token, i);
  }
  if (DECODE_IS_D3D10_SB_OPERAND_EXTENDED(token)) {
    const auto extension = reader.Next();
    Require((extension & 0xfffc0000u) == 0 &&
        DECODE_D3D10_SB_EXTENDED_OPERAND_TYPE(extension) == D3D10_SB_EXTENDED_OPERAND_MODIFIER,
        "Unsupported operand extension");
    result.modifier = DECODE_D3D10_SB_OPERAND_MODIFIER(extension);
    result.minimum_precision = DECODE_D3D11_SB_OPERAND_MIN_PRECISION(extension);
    Require(result.modifier <= 3 && (extension & D3D12_SB_OPERAND_NON_UNIFORM_MASK) == 0,
        "Unsupported operand modifier");
  }
  const auto dimensions = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token);
  for (unsigned i = 0; i < static_cast<unsigned>(dimensions); ++i) {
    const auto encoding = DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(i, token);
    Require(encoding <= D3D10_SB_OPERAND_INDEX_IMMEDIATE64_PLUS_RELATIVE, "Unsupported index encoding");
    OperandIndex index;
    if (encoding != D3D10_SB_OPERAND_INDEX_RELATIVE) {
      index.immediate = reader.Next();
      if (encoding == D3D10_SB_OPERAND_INDEX_IMMEDIATE64 ||
          encoding == D3D10_SB_OPERAND_INDEX_IMMEDIATE64_PLUS_RELATIVE)
        index.immediate |= static_cast<std::uint64_t>(reader.Next()) << 32;
    }
    if (encoding >= D3D10_SB_OPERAND_INDEX_RELATIVE)
      index.relative.push_back(ReadOperand(reader, depth + 1));
    result.indices.push_back(std::move(index));
  }
  if (result.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32 ||
      result.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64) {
    Require(dimensions == 0 && (result.components == 1 || result.components == 4),
        "Invalid immediate operand");
    const auto words = result.components * (result.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64 ? 2 : 1);
    for (unsigned i = 0; i < words; ++i) result.literal.push_back(reader.Next());
  }
  return result;
}

struct Shape {
  Operation operation = Operation::Opaque;
  unsigned destinations = 0;
  unsigned sources = 0;
  unsigned dot = 0;
};

Shape Describe(std::uint32_t opcode) {
  switch (opcode) {
    case D3D10_SB_OPCODE_MOV: case D3D10_SB_OPCODE_EXP: case D3D10_SB_OPCODE_FRC:
    case D3D10_SB_OPCODE_FTOI: case D3D10_SB_OPCODE_FTOU: case D3D10_SB_OPCODE_INEG:
    case D3D10_SB_OPCODE_ITOF: case D3D10_SB_OPCODE_LOG: case D3D10_SB_OPCODE_NOT:
    case D3D10_SB_OPCODE_ROUND_NE: case D3D10_SB_OPCODE_ROUND_NI:
    case D3D10_SB_OPCODE_ROUND_PI: case D3D10_SB_OPCODE_ROUND_Z:
    case D3D10_SB_OPCODE_RSQ: case D3D10_SB_OPCODE_SQRT: case D3D10_SB_OPCODE_UTOF:
    case D3D11_SB_OPCODE_RCP: case D3D11_SB_OPCODE_F32TOF16: case D3D11_SB_OPCODE_F16TOF32:
    case D3D11_SB_OPCODE_COUNTBITS: case D3D11_SB_OPCODE_FIRSTBIT_HI:
    case D3D11_SB_OPCODE_FIRSTBIT_LO: case D3D11_SB_OPCODE_FIRSTBIT_SHI:
    case D3D11_SB_OPCODE_BFREV:
      return {Operation::Component, 1, 1};
    case D3D10_SB_OPCODE_ADD: case D3D10_SB_OPCODE_AND: case D3D10_SB_OPCODE_DIV:
    case D3D10_SB_OPCODE_EQ: case D3D10_SB_OPCODE_GE: case D3D10_SB_OPCODE_IADD:
    case D3D10_SB_OPCODE_IEQ: case D3D10_SB_OPCODE_IGE: case D3D10_SB_OPCODE_ILT:
    case D3D10_SB_OPCODE_IMAX: case D3D10_SB_OPCODE_IMIN: case D3D10_SB_OPCODE_INE:
    case D3D10_SB_OPCODE_ISHL: case D3D10_SB_OPCODE_ISHR: case D3D10_SB_OPCODE_LT:
    case D3D10_SB_OPCODE_MIN: case D3D10_SB_OPCODE_MAX: case D3D10_SB_OPCODE_MUL:
    case D3D10_SB_OPCODE_NE: case D3D10_SB_OPCODE_OR: case D3D10_SB_OPCODE_ULT:
    case D3D10_SB_OPCODE_UGE: case D3D10_SB_OPCODE_UMAX: case D3D10_SB_OPCODE_UMIN:
    case D3D10_SB_OPCODE_USHR: case D3D10_SB_OPCODE_XOR:
      return {Operation::Component, 1, 2};
    case D3D10_SB_OPCODE_MAD: case D3D10_SB_OPCODE_IMAD: case D3D10_SB_OPCODE_UMAD:
    case D3D10_SB_OPCODE_MOVC: case D3D11_SB_OPCODE_UBFE: case D3D11_SB_OPCODE_IBFE:
      return {Operation::Component, 1, 3};
    case D3D11_SB_OPCODE_BFI: return {Operation::Component, 1, 4};
    case D3D10_SB_OPCODE_UDIV: case D3D10_SB_OPCODE_IMUL: case D3D10_SB_OPCODE_UMUL:
    case D3D11_SB_OPCODE_UADDC: case D3D11_SB_OPCODE_USUBB:
      return {Operation::Component, 2, 2};
    case D3D10_SB_OPCODE_SINCOS: return {Operation::Component, 2, 1};
    case D3D10_SB_OPCODE_DP2: return {Operation::Dot, 1, 2, 2};
    case D3D10_SB_OPCODE_DP3: return {Operation::Dot, 1, 2, 3};
    case D3D10_SB_OPCODE_DP4: return {Operation::Dot, 1, 2, 4};
    case D3D10_SB_OPCODE_DERIV_RTX: case D3D10_SB_OPCODE_DERIV_RTY:
    case D3D11_SB_OPCODE_DERIV_RTX_COARSE: case D3D11_SB_OPCODE_DERIV_RTX_FINE:
    case D3D11_SB_OPCODE_DERIV_RTY_COARSE: case D3D11_SB_OPCODE_DERIV_RTY_FINE:
      return {Operation::CrossLane, 1, 1};
    case D3D10_SB_OPCODE_SAMPLE: case D3D10_1_SB_OPCODE_GATHER4:
      return {Operation::Resource, 1, 3};
    case D3D10_SB_OPCODE_SAMPLE_B: case D3D10_SB_OPCODE_SAMPLE_C:
    case D3D10_SB_OPCODE_SAMPLE_C_LZ: case D3D10_SB_OPCODE_SAMPLE_L:
      return {Operation::Resource, 1, 4};
    case D3D10_SB_OPCODE_SAMPLE_D: return {Operation::Resource, 1, 5};
    case D3D10_SB_OPCODE_LD: case D3D11_SB_OPCODE_LD_RAW:
    case D3D10_SB_OPCODE_RESINFO: return {Operation::Resource, 1, 2};
    case D3D10_SB_OPCODE_LD_MS: case D3D11_SB_OPCODE_LD_STRUCTURED:
      return {Operation::Resource, 1, 3};
    case D3D10_SB_OPCODE_IF: case D3D10_SB_OPCODE_BREAKC: case D3D10_SB_OPCODE_CONTINUEC:
    case D3D10_SB_OPCODE_DISCARD: case D3D10_SB_OPCODE_RETC:
      return {Operation::Control, 0, 1};
    case D3D10_SB_OPCODE_ELSE: case D3D10_SB_OPCODE_ENDIF: case D3D10_SB_OPCODE_LOOP:
    case D3D10_SB_OPCODE_ENDLOOP: case D3D10_SB_OPCODE_BREAK:
    case D3D10_SB_OPCODE_CONTINUE: case D3D10_SB_OPCODE_RET: case D3D10_SB_OPCODE_NOP:
      return {Operation::Control, 0, 0};
    default: return {};
  }
}

bool IsDeclaration(std::uint32_t opcode) {
  return (opcode >= D3D10_SB_OPCODE_DCL_RESOURCE && opcode <= D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS) ||
      opcode == D3D11_SB_OPCODE_DCL_RESOURCE_RAW || opcode == D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED;
}

Program Parse(std::span<const std::uint8_t> bytes) {
  Require(bytes.size() >= 32 && bytes.size() <= 64 * 1024 * 1024, "Container size outside limit");
  Require(std::memcmp(bytes.data(), "DXBC", 4) == 0 && Word(bytes, 20) == 1 &&
      Word(bytes, 24) == bytes.size(), "Invalid DXBC header");
  const auto count = Word(bytes, 28);
  Require(count > 0 && count <= (bytes.size() - 32) / 4 && count <= 4096, "Invalid chunk count");
  Program program;
  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  for (unsigned i = 0; i < count; ++i) {
    const std::size_t start = Word(bytes, 32 + i * 4);
    Require(start >= 32 + count * 4 && start <= bytes.size() - 8 && start % 4 == 0,
        "Invalid chunk offset");
    const auto size = Word(bytes, start + 4);
    Require(size <= bytes.size() - start - 8, "Truncated chunk");
    const auto end = start + 8 + size;
    for (const auto& [a, b] : ranges) Require(start >= b || end <= a, "Overlapping chunks");
    ranges.emplace_back(start, end);
    Require(std::memcmp(bytes.data() + start, "DXIL", 4) != 0, "DXIL is unsupported");
    if (std::memcmp(bytes.data() + start, "SHEX", 4) == 0 ||
        std::memcmp(bytes.data() + start, "SHDR", 4) == 0) {
      Require(program.shader_offset == 0, "Ambiguous code chunks");
      program.shader_offset = start + 8;
      program.shader_size = size;
    }
  }
  Require(program.shader_offset != 0 && program.shader_size >= 8 && program.shader_size % 4 == 0,
      "Missing or malformed code chunk");
  std::array<std::uint8_t, 16> checksum{};
  ComputeHashRetail(bytes.data() + 20, static_cast<UINT32>(bytes.size() - 20), checksum.data());
  Require(std::memcmp(bytes.data() + 4, checksum.data(), 16) == 0, "DXBC checksum mismatch");
  auto code = bytes.subspan(program.shader_offset, program.shader_size);
  Require(Word(code, 0) == 0x50 && Word(code, 4) == code.size() / 4, "Only valid ps_5_0 supported");
  for (std::size_t offset = 8; offset < code.size();) {
    Require(program.instructions.size() < 262144, "Instruction count limit");
    const auto token = Word(code, offset);
    Instruction instruction;
    instruction.offset = static_cast<std::uint32_t>(offset);
    instruction.opcode = DECODE_D3D10_SB_OPCODE_TYPE(token);
    instruction.controls = token & 0x00fff800u;
    instruction.word_count = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(token);
    if (instruction.opcode == D3D10_SB_OPCODE_CUSTOMDATA) {
      instruction.word_count = Word(code, offset + 4);
      Require(instruction.word_count >= 2, "Invalid custom data length");
      instruction.operation = Operation::Declaration;
    }
    Require(instruction.word_count > 0 && instruction.word_count <= (code.size() - offset) / 4,
        "Invalid instruction length");
    if (instruction.opcode == D3D10_SB_OPCODE_CUSTOMDATA &&
        DECODE_D3D10_SB_CUSTOMDATA_CLASS(token) == D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER) {
      Require(program.immediate_constants.empty() && instruction.word_count > 2 &&
          (instruction.word_count - 2) % 4 == 0, "Ambiguous or malformed immediate buffer");
      for (unsigned row = 0; row < (instruction.word_count - 2) / 4; ++row) {
        std::array<std::uint32_t, 4> values{};
        for (unsigned lane = 0; lane < 4; ++lane) values[lane] = Word(code, offset + 8 + row * 16 + lane * 4);
        program.immediate_constants.push_back(values);
      }
    }
    const auto shape = Describe(instruction.opcode);
    if (instruction.opcode != D3D10_SB_OPCODE_CUSTOMDATA) {
      Reader reader{code.subspan(offset, instruction.word_count * 4), 4};
      auto extended = token >> 31;
      for (unsigned n = 0; extended; ++n) {
        Require(n < 3, "Opcode extension limit");
        const auto extension = reader.Next();
        Require((extension & 63) <= D3D11_SB_EXTENDED_OPCODE_RESOURCE_RETURN_TYPE,
            "Unsupported opcode extension");
        extended = extension >> 31;
      }
      instruction.operation = IsDeclaration(instruction.opcode) ? Operation::Declaration : shape.operation;
      instruction.destinations = shape.destinations;
      instruction.dot_components = shape.dot;
      if (instruction.opcode == D3D10_SB_OPCODE_DCL_INPUT_PS_SIV) {
        instruction.operands.push_back(ReadOperand(reader));
        instruction.system_value = reader.Next();
        Require(reader.cursor == reader.bytes.size(), "Invalid system input declaration");
      } else if (shape.operation != Operation::Opaque) {
        for (unsigned i = 0; i < shape.destinations + shape.sources; ++i)
          instruction.operands.push_back(ReadOperand(reader));
        Require(reader.cursor == reader.bytes.size(), "Unexpected instruction payload");
      }
    }
    program.instructions.push_back(std::move(instruction));
    offset += program.instructions.back().word_count * 4;
  }
  return program;
}

bool ImmediateIndices(const Operand& operand, unsigned count) {
  return operand.indices.size() == count && std::all_of(operand.indices.begin(), operand.indices.end(),
      [](const OperandIndex& index) { return index.relative.empty() && index.immediate <= 0xffffffffu; });
}

}

ParseResult ParseProgram(std::span<const std::uint8_t> bytes) {
  try { return {Parse(bytes), {}}; }
  catch (const std::exception& error) { return {std::nullopt, error.what()}; }
}

std::vector<ConstantMin> FindScalarConstantMins(const Program& program) {
  std::vector<ConstantMin> result;
  for (std::size_t i = 0; i < program.instructions.size(); ++i) {
    const auto& ins = program.instructions[i];
    if (ins.opcode != D3D10_SB_OPCODE_MIN || ins.operands.size() != 3 || (ins.controls & 0x2000) != 0) continue;
    const auto& dst = ins.operands[0];
    const auto& a = ins.operands[1];
    const auto& b = ins.operands[2];
    if (dst.type != D3D10_SB_OPERAND_TYPE_TEMP || dst.components != 4 || dst.selection != 0 ||
        std::popcount(dst.mask) != 1 || !ImmediateIndices(dst, 1)) continue;
    if (a.type != D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER || b.type != a.type ||
        a.components != 4 || b.components != 4 || a.selection != 2 || b.selection != 2 ||
        a.modifier || b.modifier || a.minimum_precision || b.minimum_precision ||
        !ImmediateIndices(a, 2) || !ImmediateIndices(b, 2) ||
        a.indices[0].immediate != b.indices[0].immediate) continue;
    result.push_back({i, static_cast<std::uint32_t>(a.indices[0].immediate),
        a.indices[1].immediate * 16 + a.swizzle[0] * 4,
        b.indices[1].immediate * 16 + b.swizzle[0] * 4});
  }
  return result;
}

}
