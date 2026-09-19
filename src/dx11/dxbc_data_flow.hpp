// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include "dx11/dxbc_program.hpp"

namespace wuwa_tfr::dxbc {

struct FlowGraph {
  std::vector<std::vector<std::size_t>> successors;
  std::string error;
};

enum class SinkKind { TableExpression, Discard, Output, Control };

struct DependencySink {
  std::size_t instruction;
  SinkKind kind;
  bool operator==(const DependencySink&) const = default;
};

struct DependencyAudit {
  std::vector<DependencySink> possible_sinks;
  std::vector<std::string> uncertainties;
};

FlowGraph BuildFlowGraph(const Program& program);
DependencyAudit AuditDependencies(const Program& program, const FlowGraph& graph,
    std::size_t source_instruction);

}
