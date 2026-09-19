// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dx11/dxbc_fade_evidence.hpp"
#include "dx11/dxbc_value_slice.hpp"

#include <Windows.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <stdexcept>

namespace wuwa_tfr::dxbc {
namespace {

using Node = std::shared_ptr<const ValueNode>;

void Require(bool value, const char* reason) {
  if (!value) throw std::runtime_error(reason);
}

const ValueNode& Unwrap(const ValueNode& node) {
  if (node.kind == ValueKind::Operation && node.opcode == D3D10_SB_OPCODE_MOV &&
      (node.controls & ~D3D11_SB_INSTRUCTION_PRECISE_VALUES_MASK) == 0 && node.inputs.size() == 1)
    return Unwrap(*node.inputs.front());
  return node;
}

bool Op(const ValueNode& node, unsigned opcode, unsigned inputs) {
  const auto& n = Unwrap(node);
  return n.kind == ValueKind::Operation && n.opcode == opcode && n.inputs.size() == inputs &&
      (n.controls & ~D3D11_SB_INSTRUCTION_PRECISE_VALUES_MASK) == 0;
}

bool Literal(const ValueNode& node, std::uint32_t bits) {
  const auto& n = Unwrap(node);
  return n.kind == ValueKind::Literal && n.identity[0] == bits;
}

unsigned Lane(const Operand& dst) {
  Require(dst.type == D3D10_SB_OPERAND_TYPE_TEMP && dst.components == 4 && dst.selection == 0 &&
      std::popcount(dst.mask) == 1 && dst.modifier == 0 && dst.minimum_precision == 0 &&
      dst.indices.size() == 1 && dst.indices[0].relative.empty(), "Unsupported scalar destination");
  return std::countr_zero(dst.mask);
}

bool Refers(const Operand& source, unsigned lane, const Operand& destination) {
  return source.type == destination.type && source.components == 4 &&
      (source.selection == 1 || source.selection == 2) && source.modifier == 0 && source.minimum_precision == 0 &&
      source.indices.size() == 1 && source.indices[0].relative.empty() &&
      source.indices[0].immediate == destination.indices[0].immediate && source.swizzle[lane] == Lane(destination);
}

Node Resolve(const Program& program, const FlowGraph& graph, std::size_t at, const Operand& source, unsigned lane) {
  auto result = ResolveValue(program, graph, at, source, lane);
  if (!result.value) throw std::runtime_error(result.error);
  return result.value;
}

const ValueNode& SignedRemainder(const ValueNode& node) {
  const auto& select = Unwrap(node);
  Require(Op(select, D3D10_SB_OPCODE_MOVC, 3), "Index is not signed remainder selection");
  const auto& sign = Unwrap(*select.inputs[0]);
  const auto& negative = Unwrap(*select.inputs[1]);
  const auto& remainder = Unwrap(*select.inputs[2]);
  Require(Op(sign, D3D10_SB_OPCODE_AND, 2) && Literal(*sign.inputs[1], 0x80000000u), "Incorrect sign extraction");
  Require(Op(negative, D3D10_SB_OPCODE_INEG, 1) && SameValue(Unwrap(*negative.inputs[0]), remainder), "Incorrect negative remainder");
  Require(Op(remainder, D3D10_SB_OPCODE_UDIV, 2) && remainder.destination == 1 &&
      Literal(*remainder.inputs[1], 3), "Index does not use remainder by three");
  const auto& magnitude = Unwrap(*remainder.inputs[0]);
  Require(Op(magnitude, D3D10_SB_OPCODE_IMAX, 2), "Missing signed magnitude");
  const auto& negated = *magnitude.inputs[1];
  Require(negated.kind == ValueKind::Negate && negated.inputs.size() == 1 &&
      SameValue(Unwrap(*magnitude.inputs[0]), Unwrap(*negated.inputs[0])) &&
      SameValue(Unwrap(*magnitude.inputs[0]), Unwrap(*sign.inputs[0])), "Inconsistent signed-remainder operands");
  const auto& convert = Unwrap(*magnitude.inputs[0]);
  Require(Op(convert, D3D10_SB_OPCODE_FTOI, 1), "Missing integer screen conversion");
  return Unwrap(*convert.inputs[0]);
}

std::array<std::uint64_t, 3> ScreenAxis(const Program& program, const ValueNode& coordinate, unsigned axis) {
  Require(Op(coordinate, D3D10_SB_OPCODE_ADD, 2), "Screen origin is not viewport-adjusted position");
  const auto& input = Unwrap(*coordinate.inputs[0]);
  const auto& offset = *coordinate.inputs[1];
  Require(input.kind == ValueKind::Input && input.identity[1] == axis && offset.kind == ValueKind::Negate &&
      offset.inputs.size() == 1, "Wrong screen input component or offset sign");
  const auto& constant = Unwrap(*offset.inputs[0]);
  Require(constant.kind == ValueKind::Constant && constant.identity[2] == axis, "Unsupported viewport offset");
  std::size_t declarations = 0;
  for (const auto& ins : program.instructions) {
    if (ins.opcode != D3D10_SB_OPCODE_DCL_INPUT_PS_SIV || ins.system_value != D3D10_SB_NAME_POSITION) continue;
    ++declarations;
    Require(ins.operands.size() == 1, "Invalid position declaration");
    const auto& declared = ins.operands.front();
    Require(declared.type == D3D10_SB_OPERAND_TYPE_INPUT && declared.components == 4 && declared.selection == 0 &&
        (declared.mask & 3) == 3 && declared.indices.size() == 1 && declared.indices[0].relative.empty() &&
        declared.indices[0].immediate == input.identity[0], "Screen input does not match position declaration");
  }
  Require(declarations == 1, "Position declaration is missing or ambiguous");
  return {input.identity[0], constant.identity[0], constant.identity[1]};
}

void VerifyTable(const Program& program, std::uint64_t base) {
  constexpr std::array<float, 9> values{0.f, 7.f / 9, 3.f / 9, 6.f / 9, 5.f / 9, 2.f / 9, 4.f / 9, 1.f / 9, 8.f / 9};
  Require(program.immediate_constants.size() >= values.size() &&
      base <= program.immediate_constants.size() - values.size(), "Threshold table does not fit the immediate constant buffer");
  for (std::size_t i = 0; i < values.size(); ++i)
    Require(program.immediate_constants[base + i][0] == std::bit_cast<std::uint32_t>(values[i]),
        "Threshold table values differ");
}

void VerifyIndex(const Program& program, const ValueNode& index) {
  const auto& clamp = Unwrap(index);
  Require(Op(clamp, D3D10_SB_OPCODE_IMAX, 2) && Literal(*clamp.inputs[1], 0), "Missing nonnegative index clamp");
  const auto& combine = Unwrap(*clamp.inputs[0]);
  Require(Op(combine, D3D10_SB_OPCODE_IMAD, 3) && Literal(*combine.inputs[1], 3), "Index is not three times X plus Y");
  const auto& x = SignedRemainder(*combine.inputs[0]);
  const auto& y = SignedRemainder(*combine.inputs[2]);
  Require(ScreenAxis(program, x, 0) == ScreenAxis(program, y, 1), "Screen axes have different origins");
}

std::size_t EnclosingIf(const Program& program, std::size_t anchor) {
  std::vector<std::size_t> stack;
  for (std::size_t i = 0; i < anchor; ++i) {
    const auto op = program.instructions[i].opcode;
    if (op == D3D10_SB_OPCODE_IF || op == D3D10_SB_OPCODE_LOOP) stack.push_back(i);
    else if (op == D3D10_SB_OPCODE_ENDIF || op == D3D10_SB_OPCODE_ENDLOOP) stack.pop_back();
    else if (op == D3D10_SB_OPCODE_ELSE && !stack.empty()) stack.back() = i;
  }
  Require(!stack.empty() && program.instructions[stack.back()].opcode == D3D10_SB_OPCODE_IF, "Coverage is not in a supported enabled branch");
  return stack.back();
}

void CollectMins(const ValueNode& node, const std::set<std::size_t>& candidates,
    std::set<const ValueNode*>& visited, std::set<std::size_t>& found,
    std::vector<MinOperandIdentity>& identities) {
  if (!visited.insert(&node).second) return;
  if (node.kind == ValueKind::Operation && candidates.contains(node.instruction)) {
    found.insert(node.instruction);
    MinOperandIdentity identity;
    identity.instruction = node.instruction;
    if (node.inputs.size() == 2) {
      if (node.inputs[0]->kind == ValueKind::Constant) identity.first_constant = node.inputs[0]->identity;
      if (node.inputs[1]->kind == ValueKind::Constant) identity.second_constant = node.inputs[1]->identity;
    }
    identities.push_back(std::move(identity));
  }
  for (const auto& input : node.inputs) CollectMins(*input, candidates, visited, found, identities);
}

struct UseIdentity {
  std::size_t instruction = 0;
  std::size_t source = 0;
  unsigned lane = 0;
  bool operator<(const UseIdentity& other) const {
    return std::tie(instruction, source, lane) <
        std::tie(other.instruction, other.source, other.lane);
  }
};

bool CollectAuthorizedDefinitions(const Program& program, const ValueNode& node,
    const DefinitionIdentity& target, std::map<const ValueNode*, bool>& memo,
    std::set<DefinitionIdentity>& authorized, std::set<UseIdentity>& uses) {
  if (const auto it = memo.find(&node); it != memo.end()) return it->second;
  bool depends = node.kind == ValueKind::Operation &&
      DefinitionIdentity{node.instruction, node.destination, node.component} == target;
  std::vector<bool> input_dependencies;
  for (const auto& input : node.inputs) {
    const bool input_depends = CollectAuthorizedDefinitions(
        program, *input, target, memo, authorized, uses);
    input_dependencies.push_back(input_depends);
    depends |= input_depends;
  }
  if (depends && node.kind == ValueKind::Operation) {
    authorized.insert({node.instruction, node.destination, node.component});
    const auto& instruction = program.instructions.at(node.instruction);
    std::size_t input = 0;
    for (std::size_t source = instruction.destinations;
         source < instruction.operands.size(); ++source) {
      if (instruction.operation == Operation::Dot) {
        for (unsigned lane = 0; lane < instruction.dot_components; ++lane)
          if (input_dependencies.at(input++)) uses.insert({node.instruction, source, lane});
      } else if (input_dependencies.at(input++))
        uses.insert({node.instruction, source, node.component});
    }
  }
  memo.emplace(&node, depends);
  return depends;
}

std::set<unsigned> ReadLanes(const Instruction& instruction) {
  std::set<unsigned> lanes;
  if (instruction.operation == Operation::Component) {
    for (unsigned d = 0; d < instruction.destinations; ++d) {
      const auto& destination = instruction.operands.at(d);
      if (destination.components != 4 || destination.selection != 0) continue;
      for (unsigned lane = 0; lane < 4; ++lane)
        if (destination.mask & (1u << lane)) lanes.insert(lane);
    }
  } else if (instruction.operation == Operation::Dot) {
    for (unsigned lane = 0; lane < instruction.dot_components; ++lane) lanes.insert(lane);
  } else if (instruction.operation == Operation::Control) lanes.insert(0);
  else lanes = {0, 1, 2, 3};
  if (lanes.empty()) lanes = {0, 1, 2, 3};
  return lanes;
}

void VerifyAuthorizedUses(const Program& program, const FlowGraph& graph,
    const ValueNode& fade, std::size_t min_instruction, std::size_t coverage_instruction,
    std::size_t merge_instruction) {
  const auto& min = program.instructions.at(min_instruction);
  const DefinitionIdentity target{min_instruction, 0, Lane(min.operands.at(0))};
  std::set<DefinitionIdentity> authorized;
  std::set<UseIdentity> authorized_uses;
  std::map<const ValueNode*, bool> memo;
  Require(CollectAuthorizedDefinitions(
      program, fade, target, memo, authorized, authorized_uses),
      "MIN is absent from the authorized source slice");
  std::set<std::uint64_t> registers;
  for (const auto& definition : authorized) {
    const auto& instruction = program.instructions.at(definition.instruction);
    const auto& destination = instruction.operands.at(definition.destination);
    Require(destination.type == D3D10_SB_OPERAND_TYPE_TEMP && destination.indices.size() == 1 &&
        destination.indices[0].relative.empty(), "Unsupported authorized destination");
    registers.insert(destination.indices[0].immediate);
  }
  std::set<std::size_t> reachable;
  std::vector<std::size_t> pending = graph.successors.at(min_instruction);
  while (!pending.empty()) {
    const auto instruction = pending.back();
    pending.pop_back();
    Require(instruction < program.instructions.size(), "Invalid MIN use graph edge");
    if (!reachable.insert(instruction).second) continue;
    pending.insert(pending.end(), graph.successors[instruction].begin(),
        graph.successors[instruction].end());
    Require(reachable.size() <= program.instructions.size(), "MIN use reachability limit");
  }
  std::size_t definition_queries = 0;
  auto inspect = [&](auto&& self, const Operand& operand, const std::set<unsigned>& lanes,
                     std::size_t instruction, std::size_t source) -> void {
    if (operand.type == D3D10_SB_OPERAND_TYPE_TEMP && operand.indices.size() == 1 &&
        operand.indices[0].relative.empty() && registers.contains(operand.indices[0].immediate)) {
      for (const auto lane : lanes) {
        Require(++definition_queries <= 4096, "MIN use analysis limit");
        const auto definitions = ResolveDefinitions(program, graph, instruction, operand, lane);
        Require(definitions.error.empty(), "Incomplete MIN use analysis");
        const bool reads_authorized = std::any_of(definitions.definitions.begin(),
            definitions.definitions.end(), [&](const auto& definition) {
              return authorized.contains(definition);
            });
        Require(!reads_authorized || instruction == coverage_instruction ||
            instruction == merge_instruction ||
            authorized_uses.contains({instruction, source, lane}),
            "MIN source slice has an unauthorized consumer");
      }
    }
    for (const auto& index : operand.indices)
      for (const auto& relative : index.relative)
        self(self, relative, std::set<unsigned>{0}, instruction, source);
  };
  for (const auto i : reachable) {
    const auto& instruction = program.instructions[i];
    const auto lanes = ReadLanes(instruction);
    for (std::size_t s = instruction.destinations; s < instruction.operands.size(); ++s)
      inspect(inspect, instruction.operands[s], lanes, i, s);
  }
}

FadeEvidence Analyze(const Program& program, const FlowGraph& graph, std::size_t at) {
  FadeEvidence result;
  result.coverage_instruction = at;
  try {
    Require(graph.error.empty(), "Unsupported control flow");
    const auto& ins = program.instructions[at];
    Require(ins.opcode == D3D10_SB_OPCODE_MAD && ins.operands.size() == 4 &&
        (ins.controls & ~D3D11_SB_INSTRUCTION_PRECISE_VALUES_MASK) == D3D10_SB_INSTRUCTION_SATURATE_MASK,
        "Coverage is not saturated fade times two minus threshold");
    const auto lane = Lane(ins.operands[0]);
    Require(Literal(*Resolve(program, graph, at, ins.operands[2], lane), std::bit_cast<std::uint32_t>(2.f)), "Coverage multiplier differs");
    const auto& table = ins.operands[3];
    Require(table.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER && table.components == 4 &&
        table.selection == 2 && table.swizzle[0] == 0 && table.modifier == D3D10_SB_OPERAND_MODIFIER_NEG &&
        table.minimum_precision == 0 && table.indices.size() == 1 &&
        table.indices[0].relative.size() == 1, "Unsupported threshold addressing");
    VerifyTable(program, table.indices[0].immediate);
    VerifyIndex(program, *Resolve(program, graph, at, table.indices[0].relative[0], 0));
    Require(at + 3 < program.instructions.size(), "Incomplete coverage tail");
    const auto& add = program.instructions[at + 1];
    Require(add.opcode == D3D10_SB_OPCODE_ADD && add.operands.size() == 3 &&
        (add.controls & ~D3D11_SB_INSTRUCTION_PRECISE_VALUES_MASK) == 0, "Missing coverage bias");
    const auto add_lane = Lane(add.operands[0]);
    Require(Refers(add.operands[1], add_lane, ins.operands[0]) &&
        Literal(*Resolve(program, graph, at + 1, add.operands[2], add_lane), 0x3ea87cf8u), "Coverage bias differs");
    Require(program.instructions[at + 2].opcode == D3D10_SB_OPCODE_ENDIF, "Coverage branch tail differs");
    const auto condition_at = EnclosingIf(program, at);
    const auto& branch = program.instructions[condition_at];
    Require(branch.controls == D3D10_SB_INSTRUCTION_TEST_BOOLEAN_MASK && branch.operands.size() == 1 &&
        graph.successors[condition_at] == std::vector<std::size_t>{condition_at + 1, at + 3}, "Coverage branch is not the supported nonzero gate");
    const auto gate = Resolve(program, graph, condition_at, branch.operands[0], 0);
    Require(Op(*gate, D3D10_SB_OPCODE_LT, 2) &&
        Literal(*Unwrap(*gate).inputs[0], std::bit_cast<std::uint32_t>(0.3f)) &&
        Unwrap(*Unwrap(*gate).inputs[1]).kind == ValueKind::Constant, "Gate predicate differs");
    const auto& merge = program.instructions[at + 3];
    Require(merge.opcode == D3D10_SB_OPCODE_MOVC && merge.operands.size() == 4 &&
        (merge.controls & ~D3D11_SB_INSTRUCTION_PRECISE_VALUES_MASK) == 0, "Missing enabled-disabled merge");
    const auto merge_lane = Lane(merge.operands[0]);
    Require(SameValue(*gate, *Resolve(program, graph, at + 3, merge.operands[1], merge_lane)) &&
        Refers(merge.operands[2], merge_lane, add.operands[0]) &&
        Literal(*Resolve(program, graph, at + 3, merge.operands[3], merge_lane), std::bit_cast<std::uint32_t>(1.f)), "Coverage merge differs");
    result.coverage_shape_verified = true;
    result.merge_instruction = at + 3;
    const auto fade = Resolve(program, graph, at, ins.operands[1], lane);
    result.source_slice_complete = true;
    std::set<std::size_t> candidates, found;
    for (const auto& candidate : FindScalarConstantMins(program)) candidates.insert(candidate.instruction);
    std::set<const ValueNode*> visited;
    CollectMins(*fade, candidates, visited, found, result.min_operand_identities);
    result.constant_min_instructions.assign(found.begin(), found.end());
    Require(found.size() == 1, "Pre-coverage constant MIN is absent or ambiguous");
    VerifyAuthorizedUses(program, graph, *fade, *found.begin(), at, *result.merge_instruction);
    const auto consumers = AuditDependencies(program, graph, *result.merge_instruction);
    for (const auto& sink : consumers.possible_sinks)
      if (sink.kind == SinkKind::Discard || sink.kind == SinkKind::Output) result.visibility_sinks.push_back(sink);
    Require(consumers.uncertainties.empty(), "Incomplete visibility consumer analysis");
    result.consumer_slice_complete = true;
    Require(!result.visibility_sinks.empty(), "No visibility or output dependency");
  } catch (const std::exception& error) { result.rejection = error.what(); }
  return result;
}
}

bool MayContainFadeEvidence(const Program& program) {
  return program.immediate_constants.size() >= kThresholdTableRows;
}

std::vector<FadeEvidence> AnalyzeFadeEvidence(const Program& program, const FlowGraph& graph) {
  std::vector<FadeEvidence> result;
  for (std::size_t i = 0; i < program.instructions.size(); ++i) {
    const auto& ins = program.instructions[i];
    if (std::any_of(ins.operands.begin(), ins.operands.end(), [](const Operand& operand) {
        return operand.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER;
      })) result.push_back(Analyze(program, graph, i));
  }
  return result;
}

}
