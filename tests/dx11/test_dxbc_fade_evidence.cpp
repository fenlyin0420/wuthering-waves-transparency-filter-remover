// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dxbc_test_support.hpp"
#include "dx11/dxbc_fade_evidence.hpp"
#include "dx11/dxbc_value_slice.hpp"

#include <algorithm>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace dxbc_test;
using namespace wuwa_tfr::dxbc;

Words Vector(unsigned reg, std::array<unsigned, 4> swizzle = {0, 1, 0, 0}, unsigned type = 0) {
  unsigned token = 0x00100006 | (type << 12);
  for (unsigned i = 0; i < 4; ++i) token |= swizzle[i] << (4 + 2 * i);
  return {token, reg};
}

Words Negate(Words operand) {
  operand[0] |= 0x80000000;
  operand.insert(operand.begin() + 1, 0x41);
  return operand;
}

Program Fixture(bool ambiguous = false, unsigned table_base = 0, bool unreachable_endif = false) {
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
  code.Add(D3D10_SB_OPCODE_MIN, {Destination(1), Constant(58, 2), Constant(58, 1)});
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
  return code.Parse();
}

FadeEvidence Inspect(const Program& program) {
  auto result = AnalyzeFadeEvidence(program, BuildFlowGraph(program));
  CHECK(result.size() == 1);
  return result.front();
}

Instruction& Find(Program& program, unsigned opcode) {
  auto it = std::find_if(program.instructions.begin(), program.instructions.end(),
      [opcode](const Instruction& ins) { return ins.opcode == opcode; });
  CHECK(it != program.instructions.end());
  return *it;
}

void CheckRealCorpus(const std::filesystem::path& directory) {
  std::size_t positives = 0, negatives = 0;
  for (const auto& file : std::filesystem::directory_iterator(directory)) {
    if (!file.is_regular_file() || !file.path().filename().string().ends_with(".original.bin")) continue;
    const auto size = std::filesystem::file_size(file.path());
    CHECK(size <= 64 * 1024 * 1024);
    Bytes bytes(static_cast<std::size_t>(size));
    std::ifstream stream(file.path(), std::ios::binary);
    CHECK(static_cast<bool>(stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size())));
    auto parsed = ParseProgram(bytes);
    CHECK(parsed.program.has_value());
    const auto& original = *parsed.program;
    const auto evidence = AnalyzeFadeEvidence(original, BuildFlowGraph(original));
    for (const auto& accepted : evidence) {
      if (!accepted.rejection.empty()) continue;
      CHECK(MayContainFadeEvidence(original));
      ++positives;
      for (unsigned mutation = 0; mutation < 8; ++mutation) {
        auto changed = original;
        switch (mutation) {
          case 0: {
            const auto base = original.instructions[accepted.coverage_instruction]
                .operands[3].indices[0].immediate;
            changed.immediate_constants[base + 1][0] ^= 1;
            break;
          }
          case 1:
            for (auto& ins : changed.instructions)
              if (ins.system_value == D3D10_SB_NAME_POSITION) ins.system_value = 0;
            break;
          case 2: changed.instructions[accepted.coverage_instruction].controls = 0; break;
          case 3: {
            auto& source = changed.instructions[accepted.coverage_instruction].operands[2];
            CHECK(!source.literal.empty());
            for (auto& value : source.literal) value = 0x3f800000;
            break;
          }
          case 4:
            for (auto& ins : changed.instructions)
              if (ins.opcode == D3D10_SB_OPCODE_UDIV)
                for (auto& value : ins.operands[3].literal) if (value == 3) value = 4;
            break;
          case 5: changed.instructions[accepted.constant_min_instructions.front()].opcode = D3D10_SB_OPCODE_ADD; break;
          case 6:
            for (auto& value : changed.instructions[*accepted.merge_instruction].operands[3].literal) value = 0;
            break;
          case 7:
            for (auto& value : changed.instructions[accepted.coverage_instruction + 1].operands[2].literal) value ^= 1;
            break;
        }
        const auto altered = AnalyzeFadeEvidence(changed, BuildFlowGraph(changed));
        auto target = std::find_if(altered.begin(), altered.end(), [&accepted](const FadeEvidence& item) {
          return item.coverage_instruction == accepted.coverage_instruction;
        });
        CHECK(target != altered.end() && !target->rejection.empty());
        ++negatives;
      }
    }
  }
  CHECK(positives > 0);
  std::cout << "real_structural_evidence=" << positives << " rejected_real_mutations=" << negatives << '\n';
}

int wmain(int argc, wchar_t** argv) {
  const auto original = Fixture();
  const auto evidence = Inspect(original);
  CHECK(evidence.coverage_shape_verified && evidence.source_slice_complete && evidence.consumer_slice_complete && evidence.rejection.empty());
  CHECK(evidence.visibility_sinks.size() == 1 && evidence.visibility_sinks[0].kind == SinkKind::Discard);
  CHECK(evidence.constant_min_instructions.size() == 1 && evidence.merge_instruction.has_value());
  for (unsigned mutation = 0; mutation < 9; ++mutation) {
    auto program = original;
    switch (mutation) {
      case 0: program.immediate_constants[1][0] ^= 1; break;
      case 1: program.immediate_constants.insert(program.immediate_constants.begin(), {{1, 0, 0, 0}}); break;
      case 2: Find(program, D3D10_SB_OPCODE_DCL_INPUT_PS_SIV).system_value = 0; break;
      case 3: Find(program, D3D10_SB_OPCODE_UDIV).operands[3].literal[0] = 4; break;
      case 4: Find(program, D3D10_SB_OPCODE_AND).operands[2].literal[0] = 0x40000000; break;
      case 5: Find(program, D3D10_SB_OPCODE_IF).controls = 0; break;
      case 6: program.instructions[*evidence.merge_instruction].operands[3].literal[0] = 0; break;
      case 7: Find(program, D3D10_SB_OPCODE_MAD).controls = 0; break;
      case 8: Find(program, D3D10_SB_OPCODE_FTOI).operands[1].swizzle = {1, 0, 0, 0}; break;
    }
    const auto rejected = Inspect(program);
    CHECK(!rejected.coverage_shape_verified && !rejected.rejection.empty());
  }
  auto padded = original;
  padded.immediate_constants.insert(padded.immediate_constants.begin(), {{1, 0, 0, 0}});
  ++Find(padded, D3D10_SB_OPCODE_MAD).operands[3].indices[0].immediate;
  const auto shifted = Inspect(padded);
  CHECK(shifted.coverage_shape_verified && shifted.source_slice_complete &&
      shifted.consumer_slice_complete && shifted.rejection.empty());

  for (const auto& shape : {Fixture(false, 3), Fixture(false, 0, true), Fixture(false, 3, true)}) {
    const auto accepted = Inspect(shape);
    CHECK(MayContainFadeEvidence(shape));
    CHECK(accepted.coverage_shape_verified && accepted.source_slice_complete &&
        accepted.consumer_slice_complete && accepted.rejection.empty());
    CHECK(accepted.constant_min_instructions.size() == 1 && accepted.merge_instruction.has_value());
  }

  const auto ambiguous = Inspect(Fixture(true));
  CHECK(ambiguous.coverage_shape_verified && ambiguous.source_slice_complete &&
      ambiguous.constant_min_instructions.size() == 2 && !ambiguous.rejection.empty());
  auto undefined = original;
  Find(undefined, D3D10_SB_OPCODE_MAD).operands[1].indices[0].immediate = 99;
  const auto incomplete = Inspect(undefined);
  CHECK(incomplete.coverage_shape_verified && !incomplete.source_slice_complete && !incomplete.rejection.empty());
  auto unused = original;
  Find(unused, D3D10_SB_OPCODE_DISCARD).operands[0].indices[0].immediate = 99;
  CHECK(Inspect(unused).rejection == "No visibility or output dependency");
  auto duplicate_position = original;
  duplicate_position.instructions.push_back(duplicate_position.instructions.front());
  CHECK(!Inspect(duplicate_position).coverage_shape_verified);
  Code cyclic;
  cyclic.Add(D3D10_SB_OPCODE_MIN, {Destination(0), Constant(58, 2), Constant(58, 1)});
  cyclic.Add(D3D10_SB_OPCODE_LOOP);
  cyclic.Add(D3D10_SB_OPCODE_ADD, {Destination(0), Temp(0), Literal(0x3f800000)});
  cyclic.Add(D3D10_SB_OPCODE_BREAKC, {Temp(2)});
  cyclic.Add(D3D10_SB_OPCODE_ENDLOOP);
  cyclic.Add(D3D10_SB_OPCODE_MOV, {Destination(1), Temp(0)});
  const auto loop_program = cyclic.Parse();
  const auto loop_graph = BuildFlowGraph(loop_program);
  const auto cycle = ResolveValue(loop_program, loop_graph, 5, loop_program.instructions[5].operands[1], 0);
  CHECK(!cycle.value && !cycle.error.empty());
  if (argc == 2) CheckRealCorpus(argv[1]);
  else CHECK(argc == 1);
  return 0;
}
