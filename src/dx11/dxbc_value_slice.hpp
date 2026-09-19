// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include "dx11/dxbc_data_flow.hpp"

#include <memory>
#include <tuple>

namespace wuwa_tfr::dxbc {

enum class ValueKind { Literal, Input, Constant, Operation, Negate, Absolute, Merge };

struct DefinitionIdentity {
  std::size_t instruction = 0;
  unsigned destination = 0;
  unsigned component = 0;
  bool operator==(const DefinitionIdentity&) const = default;
  bool operator<(const DefinitionIdentity& other) const {
    return std::tie(instruction, destination, component) <
        std::tie(other.instruction, other.destination, other.component);
  }
};

struct ValueNode {
  ValueKind kind = ValueKind::Operation;
  std::array<std::uint64_t, 3> identity{};
  std::uint32_t opcode = 0;
  std::uint32_t controls = 0;
  std::size_t instruction = 0;
  unsigned destination = 0;
  unsigned component = 0;
  std::vector<std::shared_ptr<const ValueNode>> inputs;
};

struct ValueSlice {
  std::shared_ptr<const ValueNode> value;
  std::string error;
};

struct DefinitionSlice {
  std::vector<DefinitionIdentity> definitions;
  std::string error;
};

ValueSlice ResolveValue(const Program& program, const FlowGraph& graph,
    std::size_t before, const Operand& source, unsigned lane);
DefinitionSlice ResolveDefinitions(const Program& program, const FlowGraph& graph,
    std::size_t before, const Operand& source, unsigned lane);
bool SameValue(const ValueNode& a, const ValueNode& b);

}
