// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include "dx11/dxbc_data_flow.hpp"

namespace wuwa_tfr::dxbc {

struct MinOperandIdentity {
  std::size_t instruction = 0;
  std::optional<std::array<std::uint64_t, 3>> first_constant;
  std::optional<std::array<std::uint64_t, 3>> second_constant;
};

struct FadeEvidence {
  std::size_t coverage_instruction = 0;
  std::optional<std::size_t> merge_instruction;
  bool coverage_shape_verified = false;
  bool source_slice_complete = false;
  bool consumer_slice_complete = false;
  std::vector<std::size_t> constant_min_instructions;
  std::vector<MinOperandIdentity> min_operand_identities;
  std::vector<DependencySink> visibility_sinks;
  std::string rejection;
};

constexpr std::size_t kThresholdTableRows = 9;

bool MayContainFadeEvidence(const Program& program);
std::vector<FadeEvidence> AnalyzeFadeEvidence(const Program& program, const FlowGraph& graph);

}
