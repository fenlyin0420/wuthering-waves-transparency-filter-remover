// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dx11/dxbc_value_slice.hpp"

#include <Windows.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace wuwa_tfr::dxbc {
namespace {
using Node = std::shared_ptr<const ValueNode>;
using Key = std::tuple<std::size_t, unsigned, unsigned>;

void Require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}

bool Direct(const Operand& operand, unsigned dimensions) {
  if (operand.indices.size() != dimensions) return false;
  for (const auto& index : operand.indices)
    if (!index.relative.empty()) return false;
  return true;
}

class Resolver {
 public:
  Resolver(const Program& program, const FlowGraph& graph) : program_(program) {
    Require(graph.error.empty() && graph.successors.size() == program.instructions.size(), "Unsupported flow graph");
    predecessors_.resize(program.instructions.size());
    for (std::size_t i = 0; i < graph.successors.size(); ++i)
      for (auto next : graph.successors[i]) {
        Require(next < predecessors_.size(), "Invalid graph edge");
        predecessors_[next].push_back(i);
      }
  }

  Node Read(std::size_t before, const Operand& operand, unsigned lane, unsigned depth = 0) {
    Require(depth < 128 && lane < 4 && before < predecessors_.size(), "Value slice bounds or depth limit");
    Require(operand.minimum_precision == 0, "Minimum precision value unsupported");
    ValueNode value;
    Node result;
    if (operand.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32) {
      Require((operand.literal.size() == 1 || operand.literal.size() == 4) && operand.indices.empty(), "Invalid scalar literal");
      value.kind = ValueKind::Literal;
      value.identity[0] = operand.literal[operand.literal.size() == 1 ? 0 : lane];
      result = Make(std::move(value));
    } else {
      Require(operand.components == 4 && (operand.selection == 1 || operand.selection == 2), "Unsupported source selection");
      const auto component = operand.swizzle[lane];
      if (operand.type == D3D10_SB_OPERAND_TYPE_TEMP) {
        Require(Direct(operand, 1) && operand.indices[0].immediate < 4096, "Unsupported temporary index");
        const auto definitions = Definitions(before, static_cast<unsigned>(operand.indices[0].immediate), component);
        for (const auto& [instruction, destination] : definitions)
          value.inputs.push_back(Definition(instruction, destination, component, depth + 1));
        if (value.inputs.size() == 1) result = value.inputs.front();
        else { value.kind = ValueKind::Merge; result = Make(std::move(value)); }
      } else if (operand.type == D3D10_SB_OPERAND_TYPE_INPUT) {
        Require(Direct(operand, 1), "Unsupported input index");
        value.kind = ValueKind::Input;
        value.identity = {operand.indices[0].immediate, component, 0};
        result = Make(std::move(value));
      } else if (operand.type == D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) {
        Require(Direct(operand, 2), "Dynamic constant source unsupported");
        value.kind = ValueKind::Constant;
        value.identity = {operand.indices[0].immediate, operand.indices[1].immediate, component};
        result = Make(std::move(value));
      } else throw std::runtime_error("Unsupported value source");
    }
    if (operand.modifier == D3D10_SB_OPERAND_MODIFIER_ABS || operand.modifier == D3D10_SB_OPERAND_MODIFIER_ABSNEG) {
      ValueNode modifier; modifier.kind = ValueKind::Absolute; modifier.inputs = {result}; result = Make(std::move(modifier));
    }
    if (operand.modifier == D3D10_SB_OPERAND_MODIFIER_NEG || operand.modifier == D3D10_SB_OPERAND_MODIFIER_ABSNEG) {
      ValueNode modifier; modifier.kind = ValueKind::Negate; modifier.inputs = {result}; result = Make(std::move(modifier));
    }
    return result;
  }

  std::vector<DefinitionIdentity> Reach(
      std::size_t before, const Operand& operand, unsigned lane) {
    Require(lane < 4 && before < predecessors_.size(), "Definition slice bounds");
    Require(operand.type == D3D10_SB_OPERAND_TYPE_TEMP && operand.components == 4 &&
        (operand.selection == 1 || operand.selection == 2) && Direct(operand, 1) &&
        operand.indices[0].immediate < 4096, "Unsupported temporary source");
    std::vector<DefinitionIdentity> result;
    for (const auto& [instruction, destination] : Definitions(before,
        static_cast<unsigned>(operand.indices[0].immediate), operand.swizzle[lane]))
      result.push_back({instruction, destination, operand.swizzle[lane]});
    return result;
  }

 private:
  Node Make(ValueNode node) {
    Require(++nodes_ <= 2048, "Value slice node limit");
    return std::make_shared<const ValueNode>(std::move(node));
  }

  std::set<std::pair<std::size_t, unsigned>> Definitions(std::size_t before, unsigned reg, unsigned component) {
    std::vector<std::size_t> pending = predecessors_[before];
    std::set<std::size_t> visited;
    std::set<std::pair<std::size_t, unsigned>> found;
    Require(!pending.empty(), "Undefined temporary at entry");
    while (!pending.empty()) {
      Require(++visits_ <= 200000, "Reaching-definition work limit");
      const auto i = pending.back(); pending.pop_back();
      if (!visited.insert(i).second) continue;
      const auto& ins = program_.instructions[i];
      bool writes = false;
      for (unsigned d = 0; d < ins.destinations; ++d) {
        const auto& dst = ins.operands.at(d);
        if (dst.type != D3D10_SB_OPERAND_TYPE_TEMP) continue;
        Require(Direct(dst, 1) && dst.components == 4 && dst.selection == 0, "Unsupported temporary write");
        if (dst.indices[0].immediate == reg && (dst.mask & (1u << component))) {
          found.emplace(i, d); writes = true;
        }
      }
      if (!writes) {
        if (predecessors_[i].empty()) {
          Require(i != 0, "Undefined temporary at entry");
          continue;
        }
        pending.insert(pending.end(), predecessors_[i].begin(), predecessors_[i].end());
      }
    }
    Require(!found.empty() && found.size() <= 16, "Missing or excessive reaching definitions");
    return found;
  }

  Node Definition(std::size_t instruction, unsigned destination, unsigned component, unsigned depth) {
    const Key key{instruction, destination, component};
    if (auto it = cache_.find(key); it != cache_.end()) return it->second;
    Require(active_.insert(key).second, "Cyclic value dependency unsupported");
    const auto& ins = program_.instructions[instruction];
    Require(ins.operation == Operation::Component || ins.operation == Operation::Dot, "Opaque value operation unsupported");
    ValueNode node;
    node.opcode = ins.opcode; node.controls = ins.controls;
    node.instruction = instruction; node.destination = destination; node.component = component;
    for (std::size_t s = ins.destinations; s < ins.operands.size(); ++s) {
      if (ins.operation == Operation::Dot)
        for (unsigned lane = 0; lane < ins.dot_components; ++lane) node.inputs.push_back(Read(instruction, ins.operands[s], lane, depth));
      else node.inputs.push_back(Read(instruction, ins.operands[s], component, depth));
    }
    Node result = Make(std::move(node));
    active_.erase(key); cache_[key] = result;
    return result;
  }

  const Program& program_;
  std::vector<std::vector<std::size_t>> predecessors_;
  std::map<Key, Node> cache_;
  std::set<Key> active_;
  std::size_t nodes_ = 0, visits_ = 0;
};
}

ValueSlice ResolveValue(const Program& program, const FlowGraph& graph,
    std::size_t before, const Operand& source, unsigned lane) {
  try { Resolver resolver(program, graph); return {resolver.Read(before, source, lane), {}}; }
  catch (const std::exception& error) { return {{}, error.what()}; }
}

DefinitionSlice ResolveDefinitions(const Program& program, const FlowGraph& graph,
    std::size_t before, const Operand& source, unsigned lane) {
  try { return {Resolver(program, graph).Reach(before, source, lane), {}}; }
  catch (const std::exception& error) { return {{}, error.what()}; }
}

bool SameValue(const ValueNode& a, const ValueNode& b) {
  std::set<std::pair<const ValueNode*, const ValueNode*>> seen;
  auto compare = [&seen](auto&& self, const ValueNode& x, const ValueNode& y, unsigned depth) -> bool {
    if (&x == &y) return true;
    if (depth > 128 || seen.size() >= 4096) return false;
    if (x.kind != y.kind || x.identity != y.identity || x.opcode != y.opcode ||
        x.controls != y.controls || x.destination != y.destination ||
        x.component != y.component || x.inputs.size() != y.inputs.size()) return false;
    if (!seen.emplace(&x, &y).second) return true;
    for (std::size_t i = 0; i < x.inputs.size(); ++i)
      if (!self(self, *x.inputs[i], *y.inputs[i], depth + 1)) return false;
    return true;
  };
  return compare(compare, a, b, 0);
}

}
