// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace wuwa_tfr::dxbc {

enum class Operation { Opaque, Declaration, Component, Dot, Resource, CrossLane, Control };

struct Operand;

struct OperandIndex {
  std::uint64_t immediate = 0;
  std::vector<Operand> relative;
};

struct Operand {
  std::uint32_t type = 0;
  std::uint32_t components = 0;
  std::uint32_t selection = 0;
  std::uint32_t mask = 0;
  std::array<std::uint32_t, 4> swizzle{};
  std::uint32_t modifier = 0;
  std::uint32_t minimum_precision = 0;
  std::vector<OperandIndex> indices;
  std::vector<std::uint32_t> literal;
};

struct Instruction {
  std::uint32_t offset = 0;
  std::uint32_t word_count = 0;
  std::uint32_t opcode = 0;
  std::uint32_t controls = 0;
  Operation operation = Operation::Opaque;
  std::uint32_t destinations = 0;
  std::uint32_t dot_components = 0;
  std::optional<std::uint32_t> system_value;
  std::vector<Operand> operands;
};

struct Program {
  std::size_t shader_offset = 0;
  std::size_t shader_size = 0;
  std::vector<Instruction> instructions;
  std::vector<std::array<std::uint32_t, 4>> immediate_constants;
};

struct ParseResult {
  std::optional<Program> program;
  std::string error;
};

ParseResult ParseProgram(std::span<const std::uint8_t> bytes);

struct ConstantMin {
  std::size_t instruction = 0;
  std::uint32_t buffer = 0;
  std::uint64_t first_byte = 0;
  std::uint64_t second_byte = 0;
};

std::vector<ConstantMin> FindScalarConstantMins(const Program& program);

}
