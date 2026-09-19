// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dxbc_test_support.hpp"

using namespace dxbc_test;
using namespace wuwa_tfr::dxbc;

int main() {
  Code code;
  code.Add(D3D10_SB_OPCODE_MIN, {Destination(0), Constant(58, 2), Constant(58, 1)});
  code.Add(D3D10_SB_OPCODE_RET);
  const auto original = Container(code.words);
  const auto parsed = ParseProgram(original);
  CHECK(parsed.program && parsed.program->instructions.size() == 2);
  auto sites = FindScalarConstantMins(*parsed.program);
  CHECK(sites.size() == 1 && sites[0].first_byte == 936 && sites[0].second_byte == 932);
  Code forward;
  forward.Add(D3D10_SB_OPCODE_MIN, {Destination(0), Constant(58, 3), Constant(59, 0)});
  const auto forward_sites = FindScalarConstantMins(forward.Parse());
  CHECK(forward_sites.size() == 1 && forward_sites[0].second_byte - forward_sites[0].first_byte == 4);
  Code separated;
  separated.Add(D3D10_SB_OPCODE_MIN, {Destination(0), Constant(58, 0), Constant(58, 3)});
  const auto separated_sites = FindScalarConstantMins(separated.Parse());
  CHECK(separated_sites.size() == 1 && separated_sites[0].second_byte - separated_sites[0].first_byte == 12);
  for (std::size_t n = 0; n < original.size(); ++n)
    CHECK(!ParseProgram(std::span(original).first(n)).program);
  auto corrupt = original;
  corrupt[4] ^= 1;
  CHECK(!ParseProgram(corrupt).program);
  for (const auto [at, value] : std::vector<std::pair<unsigned, unsigned>>{
      {28, 0xffffffffu}, {32, 0xfffffffcu}, {40, 0xffffffffu}, {44, 0x51},
      {48, 1}, {52, D3D10_SB_OPCODE_MIN}, {52, 0x7f000033}, {56, 3},
      {52, 0x80000033u | (9u << 24)}}) {
    auto invalid = original;
    Set(invalid, at, value); Sign(invalid);
    CHECK(!ParseProgram(invalid).program);
  }
  auto extra = code.words;
  extra[0] += 1u << 24;
  extra.insert(extra.begin() + 9, 0);
  CHECK(!ParseProgram(Container(extra)).program);
  Bytes duplicate(original.size() * 2 - 28);
  std::memcpy(duplicate.data(), original.data(), 32);
  Set(duplicate, 24, static_cast<unsigned>(duplicate.size()));
  Set(duplicate, 28, 2); Set(duplicate, 32, 40);
  Set(duplicate, 36, static_cast<unsigned>(40 + original.size() - 36));
  std::memcpy(duplicate.data() + 40, original.data() + 36, original.size() - 36);
  std::memcpy(duplicate.data() + 40 + original.size() - 36, original.data() + 36, original.size() - 36);
  Sign(duplicate);
  CHECK(!ParseProgram(duplicate).program);
  Set(duplicate, 36, 40); Sign(duplicate);
  CHECK(!ParseProgram(duplicate).program);
  Code relative;
  relative.Add(D3D10_SB_OPCODE_MOV, {Destination(0), {0x00d0900a, 0, 0x0010000a, 1}});
  auto relative_program = relative.Parse();
  CHECK(relative_program.instructions[0].operands[1].indices[0].relative.size() == 1);
  Words deep{0x0010000a, 1};
  for (unsigned i = 0; i < 5; ++i) deep.insert(deep.begin(), {0x00d0900a, 0});
  Code nested;
  nested.Add(D3D10_SB_OPCODE_MOV, {Destination(0), deep});
  CHECK(!ParseProgram(Container(nested.words)).program);
  Code modified;
  modified.Add(D3D10_SB_OPCODE_MIN, {Destination(0), {0x8020802a, 0x81, 2, 58}, Constant(58, 1)});
  CHECK(FindScalarConstantMins(modified.Parse()).empty());
  Code opaque;
  opaque.Add(0x7ff);
  CHECK(opaque.Parse().instructions[0].operation == Operation::Opaque);
  CHECK(!ParseProgram(Container({D3D10_SB_OPCODE_CUSTOMDATA, 1})).program);
  CHECK(!ParseProgram(Container({D3D10_SB_OPCODE_CUSTOMDATA, 100})).program);
  return 0;
}
