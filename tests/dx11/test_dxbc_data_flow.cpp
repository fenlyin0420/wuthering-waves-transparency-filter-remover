// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dxbc_test_support.hpp"
#include "dx11/dxbc_data_flow.hpp"
#include "dx11/dxbc_value_slice.hpp"

#include <algorithm>

using namespace dxbc_test;
using namespace wuwa_tfr::dxbc;

Code Seed() {
  Code code;
  code.Add(D3D10_SB_OPCODE_MIN, {Destination(0), Constant(58, 2), Constant(58, 1)});
  return code;
}

DependencyAudit Audit(const Code& code) {
  auto program = code.Parse();
  return AuditDependencies(program, BuildFlowGraph(program), FindScalarConstantMins(program).front().instruction);
}

bool Has(const DependencyAudit& audit, SinkKind kind) {
  return std::any_of(audit.possible_sinks.begin(), audit.possible_sinks.end(),
      [kind](const auto& sink) { return sink.kind == kind; });
}

int main() {
  {
    auto code = Seed();
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0, 2), Literal()});
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(1, 4), Temp(0)});
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0, 8, 2), Temp(1, 2)});
    CHECK(Has(Audit(code), SinkKind::Output));
  }
  {
    auto code = Seed();
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0), Literal()});
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0, 1, 2), Temp(0)});
    CHECK(Audit(code).possible_sinks.empty());
  }
  {
    auto code = Seed();
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(1, 4), {0x00100556, 0}});
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0, 4, 2), Temp(1, 2)});
    CHECK(Audit(code).possible_sinks.empty());
  }
  for (bool both : {false, true}) {
    auto code = Seed();
    code.Add(D3D10_SB_OPCODE_IF, {Temp(2)});
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0), Literal()});
    if (both) {
      code.Add(D3D10_SB_OPCODE_ELSE);
      code.Add(D3D10_SB_OPCODE_MOV, {Destination(0), Literal(1)});
    }
    code.Add(D3D10_SB_OPCODE_ENDIF);
    code.Add(D3D10_SB_OPCODE_DISCARD, {Temp(0)});
    CHECK(Has(Audit(code), SinkKind::Discard) == !both);
  }
  {
    auto code = Seed();
    code.Add(D3D10_SB_OPCODE_LOOP);
    code.Add(D3D10_SB_OPCODE_MAD, {Destination(1), Temp(0), Literal(0x40000000), {0x0010900a, 0}});
    code.Add(D3D10_SB_OPCODE_BREAKC, {Temp(2)});
    code.Add(D3D10_SB_OPCODE_ENDLOOP);
    code.Add(D3D10_SB_OPCODE_DISCARD, {Temp(1)});
    const auto audit = Audit(code);
    CHECK(Has(audit, SinkKind::TableExpression) && Has(audit, SinkKind::Discard));
  }
  {
    auto code = Seed();
    code.Add(D3D10_SB_OPCODE_IF, {Temp(0)});
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0, 1, 2), Literal()});
    code.Add(D3D10_SB_OPCODE_ENDIF);
    CHECK(!Audit(code).uncertainties.empty());
  }
  for (auto opcode : {D3D10_SB_OPCODE_ELSE, D3D10_SB_OPCODE_ENDLOOP, D3D10_SB_OPCODE_BREAK}) {
    auto code = Seed(); code.Add(opcode);
    CHECK(!BuildFlowGraph(code.Parse()).error.empty());
  }
  {
    auto code = Seed(); code.Add(D3D10_SB_OPCODE_IF, {Temp(1)});
    CHECK(!BuildFlowGraph(code.Parse()).error.empty());
  }
  {
    auto code = Seed(); code.Add(0x7ff);
    CHECK(!Audit(code).uncertainties.empty());
  }
  {
    auto code = Seed();
    code.Add(D3D11_SB_OPCODE_DERIV_RTX_COARSE, {Destination(1), Temp(0)});
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(0, 1, 2), Temp(1)});
    const auto audit = Audit(code);
    CHECK(Has(audit, SinkKind::Output) && !audit.uncertainties.empty());
  }
  {
    auto program = Seed().Parse();
    auto graph = BuildFlowGraph(program);
    graph.successors[0] = {100};
    CHECK(!AuditDependencies(program, graph, FindScalarConstantMins(program).front().instruction).uncertainties.empty());
  }
  {
    Code code;
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(1), Literal(0x3f800000)});
    code.Add(D3D10_SB_OPCODE_LOOP);
    code.Add(D3D10_SB_OPCODE_IF | D3D10_SB_INSTRUCTION_TEST_BOOLEAN_MASK, {Temp(0)});
    code.Add(D3D10_SB_OPCODE_BREAK);
    code.Add(D3D10_SB_OPCODE_ENDIF);
    code.Add(D3D10_SB_OPCODE_ENDLOOP);
    code.Add(D3D10_SB_OPCODE_MOV, {Destination(2), Temp(1)});
    code.Add(D3D10_SB_OPCODE_RET);
    const auto program = code.Parse();
    const auto graph = BuildFlowGraph(program);
    CHECK(graph.error.empty());
    const auto use = program.instructions.size() - 2;
    const auto slice = ResolveValue(program, graph, use, program.instructions[use].operands[1], 0);
    CHECK(slice.error.empty() && slice.value);
  }

  return 0;
}
