// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include "test_check.hpp"
#include "dx11/dxbc_program.hpp"

#include <Windows.h>
#include <dxc/DxilHash/DxilHash.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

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
}
