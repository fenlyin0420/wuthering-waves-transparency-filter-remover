// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dx11/dxbc_data_flow.hpp"

#include <Windows.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include <algorithm>
#include <deque>
#include <set>

namespace wuwa_tfr::dxbc {
namespace {

using State = std::set<std::uint32_t>;

std::optional<std::uint32_t> Register(const Operand& operand) {
  if (operand.indices.size() != 1 || !operand.indices[0].relative.empty() ||
      operand.indices[0].immediate >= 4096) return std::nullopt;
  return static_cast<std::uint32_t>(operand.indices[0].immediate);
}

bool Reads(const Operand& operand, unsigned lane, const State& state, bool& incomplete) {
  bool result = false;
  for (const auto& index : operand.indices)
    for (const auto& relative : index.relative) {
      bool dependency = Reads(relative, 0, state, incomplete);
      if (dependency) incomplete = true;
      result |= dependency;
    }
  if (operand.type != D3D10_SB_OPERAND_TYPE_TEMP) return result;
  const auto reg = Register(operand);
  if (!reg || operand.components != 4 || (operand.selection != 1 && operand.selection != 2)) {
    incomplete = true;
    return !state.empty();
  }
  return result || state.contains(*reg * 4 + operand.swizzle[lane]);
}

void Uncertain(DependencyAudit& audit, std::string reason) {
  if (std::find(audit.uncertainties.begin(), audit.uncertainties.end(), reason) == audit.uncertainties.end())
    audit.uncertainties.push_back(std::move(reason));
}

void Sink(DependencyAudit& audit, std::size_t i, SinkKind kind) {
  DependencySink sink{i, kind};
  if (std::find(audit.possible_sinks.begin(), audit.possible_sinks.end(), sink) == audit.possible_sinks.end())
    audit.possible_sinks.push_back(sink);
}

}

FlowGraph BuildFlowGraph(const Program& program) {
  const auto count = program.instructions.size();
  FlowGraph result;
  result.successors.resize(count);
  struct Block { unsigned opcode; std::size_t start; std::optional<std::size_t> alternative; };
  std::vector<Block> stack;
  std::vector<std::size_t> ends(count, count), loop_owner(count, count);
  std::vector<std::optional<std::size_t>> alternatives(count);
  auto fail = [&result](const char* message) { result.error = message; result.successors.clear(); return result; };
  for (std::size_t i = 0; i < count; ++i) {
    const auto& ins = program.instructions[i];
    const auto op = ins.opcode;
    if (ins.operation == Operation::Opaque) return fail("Unsupported instruction semantics");
    if (op == D3D10_SB_OPCODE_IF || op == D3D10_SB_OPCODE_LOOP) stack.push_back({op, i, {}});
    else if (op == D3D10_SB_OPCODE_ELSE) {
      if (stack.empty() || stack.back().opcode != D3D10_SB_OPCODE_IF || stack.back().alternative)
        return fail("Invalid else");
      stack.back().alternative = i;
    } else if (op == D3D10_SB_OPCODE_ENDIF || op == D3D10_SB_OPCODE_ENDLOOP) {
      if (stack.empty() || (op == D3D10_SB_OPCODE_ENDLOOP) != (stack.back().opcode == D3D10_SB_OPCODE_LOOP))
        return fail("Mismatched control flow");
      const auto block = stack.back();
      stack.pop_back();
      ends[block.start] = i;
      alternatives[block.start] = block.alternative;
    } else if (op == D3D10_SB_OPCODE_BREAK || op == D3D10_SB_OPCODE_BREAKC ||
        op == D3D10_SB_OPCODE_CONTINUE || op == D3D10_SB_OPCODE_CONTINUEC) {
      for (auto it = stack.rbegin(); it != stack.rend(); ++it)
        if (it->opcode == D3D10_SB_OPCODE_LOOP) { loop_owner[i] = it->start; break; }
      if (loop_owner[i] == count) return fail("Loop jump outside loop");
    }
  }
  if (!stack.empty()) return fail("Unclosed control flow");
  for (std::size_t i = 0; i < count; ++i) result.successors[i] = {i + 1};
  for (std::size_t i = 0; i < count; ++i) {
    const auto op = program.instructions[i].opcode;
    auto& edges = result.successors[i];
    if (op == D3D10_SB_OPCODE_IF) {
      edges = {i + 1, alternatives[i] ? *alternatives[i] + 1 : ends[i] + 1};
      if (alternatives[i]) result.successors[*alternatives[i]] = {ends[i] + 1};
    } else if (op == D3D10_SB_OPCODE_LOOP) result.successors[ends[i]] = {i + 1};
    else if (loop_owner[i] != count) {
      const auto owner = loop_owner[i];
      edges = {(op == D3D10_SB_OPCODE_CONTINUE || op == D3D10_SB_OPCODE_CONTINUEC) ? owner + 1 : ends[owner] + 1};
      if (op == D3D10_SB_OPCODE_BREAKC || op == D3D10_SB_OPCODE_CONTINUEC) edges.push_back(i + 1);
    } else if (op == D3D10_SB_OPCODE_RET) edges.clear();
  }
  for (auto& edges : result.successors) std::erase_if(edges, [count](auto i) { return i >= count; });
  return result;
}

DependencyAudit AuditDependencies(const Program& program, const FlowGraph& graph, std::size_t source_instruction) {
  DependencyAudit audit;
  const auto count = program.instructions.size();
  if (!graph.error.empty() || graph.successors.size() != count || source_instruction >= count) {
    Uncertain(audit, graph.error.empty() ? "Invalid audit input" : graph.error);
    return audit;
  }
  const auto& seed_instruction = program.instructions[source_instruction];
  if (seed_instruction.destinations != 1 || seed_instruction.operands.empty()) { Uncertain(audit, "Missing single source destination"); return audit; }
  const auto& destination = seed_instruction.operands.front();
  const auto seed_register = Register(destination);
  if (!seed_register || destination.type != D3D10_SB_OPERAND_TYPE_TEMP || destination.components != 4 ||
      destination.selection != 0 || destination.mask == 0) { Uncertain(audit, "Unsupported source destination"); return audit; }
  State seed;
  for (unsigned lane = 0; lane < 4; ++lane)
    if (destination.mask & (1u << lane)) seed.insert(*seed_register * 4 + lane);
  std::vector<State> states(count);
  std::deque<std::size_t> queue;
  std::size_t state_entries = 0;
  for (auto next : graph.successors[source_instruction]) {
    if (next >= count) { Uncertain(audit, "Invalid graph edge"); return audit; }
    states[next] = seed;
    state_entries += seed.size();
    queue.push_back(next);
  }
  std::size_t iterations = 0;
  while (!queue.empty()) {
    if (++iterations > 1000000) { Uncertain(audit, "Data-flow iteration limit"); break; }
    const auto i = queue.front();
    queue.pop_front();
    const auto& ins = program.instructions[i];
    const auto& state = states[i];
    auto out = state;
    bool incomplete = false;
    if (ins.operation == Operation::Control) {
      if (!ins.operands.empty() && Reads(ins.operands.front(), 0, state, incomplete)) {
        const bool discard = ins.opcode == D3D10_SB_OPCODE_DISCARD;
        Sink(audit, i, discard ? SinkKind::Discard : SinkKind::Control);
        if (!discard) Uncertain(audit, "Control dependency is not propagated");
      }
    } else if (ins.operation != Operation::Declaration) {
      bool table = false;
      for (std::size_t s = ins.destinations; s < ins.operands.size(); ++s)
        table |= ins.operands[s].type == D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER;
      for (unsigned d = 0; d < ins.destinations; ++d) {
        const auto& dst = ins.operands[d];
        if (dst.type == D3D10_SB_OPERAND_TYPE_NULL) continue;
        const auto reg = Register(dst);
        if (!reg || dst.components != 4 || dst.selection != 0 ||
            (dst.type != D3D10_SB_OPERAND_TYPE_TEMP && dst.type != D3D10_SB_OPERAND_TYPE_OUTPUT)) {
          Uncertain(audit, "Unsupported destination");
          continue;
        }
        for (unsigned lane = 0; lane < 4; ++lane) {
          if (!(dst.mask & (1u << lane))) continue;
          bool depends = false;
          for (std::size_t s = ins.destinations; s < ins.operands.size(); ++s) {
            if (ins.operation == Operation::Dot || ins.operation == Operation::Resource) {
              const auto lanes = ins.operation == Operation::Dot ? ins.dot_components : 4;
              for (unsigned j = 0; j < lanes; ++j) depends |= Reads(ins.operands[s], j, state, incomplete);
            } else depends |= Reads(ins.operands[s], lane, state, incomplete);
          }
          if (depends && table) Sink(audit, i, SinkKind::TableExpression);
          if (depends && ins.operation == Operation::Resource) Uncertain(audit, "Resource dependency is overapproximated");
          if (depends && ins.operation == Operation::CrossLane) Uncertain(audit, "Cross-invocation dependency is overapproximated");
          if (dst.type == D3D10_SB_OPERAND_TYPE_OUTPUT) {
            if (depends) Sink(audit, i, SinkKind::Output);
          } else {
            const auto component = *reg * 4 + lane;
            out.erase(component);
            if (depends || (i == source_instruction && seed.contains(component))) out.insert(component);
          }
        }
      }
    }
    if (incomplete) Uncertain(audit, "Unsupported or dynamic operand dependency");
    for (auto next : graph.successors[i]) {
      if (next >= count) { Uncertain(audit, "Invalid graph edge"); return audit; }
      bool changed = false;
      for (auto component : out) {
        const bool inserted = states[next].insert(component).second;
        changed |= inserted;
        state_entries += inserted;
        if (state_entries > 262144) { Uncertain(audit, "Data-flow state limit"); return audit; }
      }
      if (changed) queue.push_back(next);
    }
  }
  return audit;
}

}
