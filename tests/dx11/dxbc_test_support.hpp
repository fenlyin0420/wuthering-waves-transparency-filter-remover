// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include "test_check.hpp"
#include "dx11/dxbc_program.hpp"

#include <Windows.h>
#include <dxc/DxilHash/DxilHash.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include <array>
#include <bit>
#include <cstring>
#include <vector>

namespace dxbc_test {
using Words = std::vector<std::uint32_t>;
using Bytes = std::vector<std::uint8_t>;

inline void Set(Bytes& bytes, std::size_t at, std::uint32_t word) {
  CHECK(at + 4 <= bytes.size());
  std::memcpy(bytes.data() + at, &word, 4);
}

inline void Sign(Bytes& bytes) {
  ComputeHashRetail(bytes.data() + 20, static_cast<UINT32>(bytes.size() - 20), bytes.data() + 4);
}

inline Bytes Container(const Words& instructions) {
  Bytes bytes(52 + instructions.size() * 4);
  std::memcpy(bytes.data(), "DXBC", 4);
  Set(bytes, 20, 1); Set(bytes, 24, static_cast<std::uint32_t>(bytes.size()));
  Set(bytes, 28, 1); Set(bytes, 32, 36);
  std::memcpy(bytes.data() + 36, "SHEX", 4);
  Set(bytes, 40, static_cast<std::uint32_t>(8 + instructions.size() * 4));
  Set(bytes, 44, 0x50); Set(bytes, 48, static_cast<std::uint32_t>(2 + instructions.size()));
  std::memcpy(bytes.data() + 52, instructions.data(), instructions.size() * 4);
  Sign(bytes);
  return bytes;
}

inline Words Destination(unsigned reg, unsigned mask = 1, unsigned type = 0) {
  return {2u | (mask << 4) | (type << 12) | (1u << 20), reg};
}

inline Words Temp(unsigned reg, unsigned component = 0) {
  return {0x0010000au | (component << 4), reg};
}

inline Words Literal(std::uint32_t value = 0) { return {0x00004001, value}; }

inline Words Constant(unsigned row, unsigned component) {
  return {0x0020800au | (component << 4), 2, row};
}

struct Code {
  Words words;
  void Add(unsigned opcode, std::initializer_list<Words> operands = {}) {
    std::size_t length = 1;
    for (const auto& operand : operands) length += operand.size();
    words.push_back(opcode | (static_cast<unsigned>(length) << 24));
    for (const auto& operand : operands) words.insert(words.end(), operand.begin(), operand.end());
  }
  wuwa_tfr::dxbc::Program Parse() const {
    auto result = wuwa_tfr::dxbc::ParseProgram(Container(words));
    CHECK(result.program.has_value());
    return std::move(*result.program);
  }
};

inline Words Vector(unsigned reg, std::array<unsigned, 4> swizzle = {0, 1, 0, 0}, unsigned type = 0) {
  unsigned token = 0x00100006 | (type << 12);
  for (unsigned i = 0; i < 4; ++i) token |= swizzle[i] << (4 + 2 * i);
  return {token, reg};
}

inline Words Negate(Words operand) {
  operand[0] |= 0x80000000;
  operand.insert(operand.begin() + 1, 0x41);
  return operand;
}

inline Code FixtureCode(bool ambiguous = false, unsigned table_base = 0,
    bool unreachable_endif = false, bool swap_min_operands = false) {
  Code code;
  code.Add(D3D10_SB_OPCODE_DCL_INPUT_PS_SIV, {Destination(0, 3, 1), {D3D10_SB_NAME_POSITION}});
  code.words.push_back(D3D10_SB_OPCODE_CUSTOMDATA | (D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER << 11));
  code.words.push_back(2 + (table_base + 9) * 4);
  for (unsigned i = 0; i < table_base; ++i)
    code.words.insert(code.words.end(), {0x3f800000u, 0, 0, 0});
  for (float value : {0.f, 7.f / 9, 3.f / 9, 6.f / 9, 5.f / 9, 2.f / 9, 4.f / 9, 1.f / 9, 8.f / 9})
    code.words.insert(code.words.end(), {std::bit_cast<std::uint32_t>(value), 0, 0, 0});
  auto cb = Vector(0, {0, 1, 0, 0}, 8);
  cb[0] += 1u << 20; cb.push_back(10);
  code.Add(D3D10_SB_OPCODE_ADD, {Destination(0, 3), Vector(0, {0, 1, 0, 0}, 1), Negate(cb)});
  code.Add(D3D10_SB_OPCODE_MIN, swap_min_operands
      ? std::initializer_list<Words>{Destination(1), Constant(58, 1), Constant(58, 2)}
      : std::initializer_list<Words>{Destination(1), Constant(58, 2), Constant(58, 1)});
  if (ambiguous) {
    code.Add(D3D10_SB_OPCODE_MIN, {Destination(1, 4), Constant(60, 2), Constant(60, 1)});
    code.Add(D3D10_SB_OPCODE_MIN, {Destination(1), Temp(1), Temp(1, 2)});
  }
  if (unreachable_endif) {
    code.Add(D3D10_SB_OPCODE_LOOP);
    code.Add(D3D10_SB_OPCODE_IF | D3D10_SB_INSTRUCTION_TEST_BOOLEAN_MASK, {Temp(9)});
    code.Add(D3D10_SB_OPCODE_BREAK);
    code.Add(D3D10_SB_OPCODE_ENDIF);
    code.Add(D3D10_SB_OPCODE_ENDLOOP);
  }
  code.Add(D3D10_SB_OPCODE_LT, {Destination(1, 2), Literal(std::bit_cast<std::uint32_t>(0.3f)), Constant(58, 3)});
  code.Add(D3D10_SB_OPCODE_IF | D3D10_SB_INSTRUCTION_TEST_BOOLEAN_MASK, {Temp(1, 1)});
  code.Add(D3D10_SB_OPCODE_FTOI, {Destination(2, 3), Vector(0)});
  code.Add(D3D10_SB_OPCODE_AND, {Destination(3, 3), Vector(2), {0x4002, 0x80000000, 0x80000000, 0, 0}});
  code.Add(D3D10_SB_OPCODE_IMAX, {Destination(2, 3), Vector(2), Negate(Vector(2))});
  code.Add(D3D10_SB_OPCODE_UDIV, {{0xd000}, Destination(4, 3), Vector(2), {0x4002, 3, 3, 0, 0}});
  code.Add(D3D10_SB_OPCODE_INEG, {Destination(5, 3), Vector(4)});
  code.Add(D3D10_SB_OPCODE_MOVC, {Destination(4, 3), Vector(3), Vector(5), Vector(4)});
  code.Add(D3D10_SB_OPCODE_IMAD, {Destination(4), Temp(4), Literal(3), Temp(4, 1)});
  code.Add(D3D10_SB_OPCODE_IMAX, {Destination(4), Temp(4), Literal()});
  code.Add(D3D10_SB_OPCODE_MAD | D3D10_SB_INSTRUCTION_SATURATE_MASK,
      {Destination(5), Temp(1), Literal(0x40000000), {0x80d0900a, 0x41, table_base, 0x0010000a, 4}});
  code.Add(D3D10_SB_OPCODE_ADD, {Destination(5), Temp(5), Literal(0x3ea87cf8)});
  code.Add(D3D10_SB_OPCODE_ENDIF);
  code.Add(D3D10_SB_OPCODE_MOVC, {Destination(6), Temp(1, 1), Temp(5), Literal(0x3f800000)});
  code.Add(D3D10_SB_OPCODE_DISCARD | D3D10_SB_INSTRUCTION_TEST_BOOLEAN_MASK, {Temp(6)});
  code.Add(D3D10_SB_OPCODE_RET);
  return code;
}

inline wuwa_tfr::dxbc::Program Fixture(bool ambiguous = false, unsigned table_base = 0,
    bool unreachable_endif = false, bool swap_min_operands = false) {
  return FixtureCode(ambiguous, table_base, unreachable_endif, swap_min_operands).Parse();
}

inline Bytes FixtureBytes(bool ambiguous = false, unsigned table_base = 0,
    bool unreachable_endif = false, bool swap_min_operands = false) {
  return Container(FixtureCode(ambiguous, table_base, unreachable_endif, swap_min_operands).words);
}
}
