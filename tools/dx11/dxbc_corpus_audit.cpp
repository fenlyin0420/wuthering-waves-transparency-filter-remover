// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dx11/dxbc_program.hpp"
#include "dx11/dxbc_data_flow.hpp"
#include "dx11/dxbc_fade_evidence.hpp"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

std::vector<std::uint8_t> Read(const std::filesystem::path& path) {
  auto size = std::filesystem::file_size(path);
  if (size > 64 * 1024 * 1024) throw std::runtime_error("Input size limit");
  std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
  std::ifstream stream(path, std::ios::binary);
  if (!stream.read(reinterpret_cast<char*>(data.data()), data.size())) throw std::runtime_error("Read failed");
  return data;
}

std::string Digest(const std::vector<std::uint8_t>& data) {
  std::array<unsigned char, 32> hash{};
  if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data.data()),
      static_cast<ULONG>(data.size()), hash.data(), 32) < 0) throw std::runtime_error("Hash failed");
  std::string result;
  for (auto byte : hash) { result += "0123456789abcdef"[byte >> 4]; result += "0123456789abcdef"[byte & 15]; }
  return result;
}

}

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc != 3) throw std::runtime_error("Usage: dxbc_corpus_audit capture_directory new_report_directory");
    const std::filesystem::path output(argv[2]);
    if (!std::filesystem::create_directory(output)) throw std::runtime_error("Report directory must be new");
    std::ofstream shaders(output / "shaders.tsv"), sites(output / "sites.tsv"), sinks(output / "sinks.tsv");
    std::ofstream evidence(output / "evidence.tsv");
    if (!shaders || !sites || !sinks || !evidence) throw std::runtime_error("Cannot open reports");
    shaders << "sha256\tparse_error\tflow_error\topaque_opcodes\tinstructions\n";
    sites << "sha256\toffset\tdelta_bytes\tmay_reach_table\tuncertainties\n";
    sinks << "sha256\tsource_offset\tsink_offset\tkind\n";
    evidence << "sha256\tcoverage_offset\tcoverage_shape\tcomplete_source_slice\tconstant_min_offsets\tcomplete_consumer_slice\tvisibility_sink_count\trejection\n";
    std::vector<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator(argv[1]))
      if (entry.is_regular_file() && entry.path().filename().string().ends_with(".original.bin")) paths.push_back(entry.path());
    std::sort(paths.begin(), paths.end());
    std::size_t parsed = 0, failed = 0, graphs = 0, candidates = 0, tables = 0, uncertain = 0, shapes = 0, unique_sources = 0;
    for (const auto& path : paths) {
      const auto bytes = Read(path);
      const auto digest = Digest(bytes);
      if (path.filename().string() != digest + ".original.bin") throw std::runtime_error("Capture identity mismatch");
      auto result = wuwa_tfr::dxbc::ParseProgram(bytes);
      if (!result.program) { ++failed; shaders << digest << '\t' << result.error << "\t\t\t0\n"; continue; }
      ++parsed;
      const auto& program = *result.program;
      const auto graph = wuwa_tfr::dxbc::BuildFlowGraph(program);
      for (const auto& item : wuwa_tfr::dxbc::AnalyzeFadeEvidence(program, graph)) {
        shapes += item.coverage_shape_verified;
        unique_sources += item.source_slice_complete && item.constant_min_instructions.size() == 1;
        evidence << digest << '\t' << program.instructions[item.coverage_instruction].offset << '\t'
            << item.coverage_shape_verified << '\t' << item.source_slice_complete << '\t';
        for (auto source : item.constant_min_instructions) evidence << program.instructions[source].offset << ',';
        evidence << '\t' << item.consumer_slice_complete << '\t' << item.visibility_sinks.size() << '\t' << item.rejection << '\n';
      }
      if (graph.error.empty()) ++graphs;
      shaders << digest << "\t\t" << graph.error << '\t';
      for (const auto& ins : program.instructions)
        if (ins.operation == wuwa_tfr::dxbc::Operation::Opaque) shaders << ins.opcode << ',';
      shaders << '\t' << program.instructions.size() << '\n';
      for (const auto& candidate : wuwa_tfr::dxbc::FindScalarConstantMins(program)) {
        ++candidates;
        const auto audit = wuwa_tfr::dxbc::AuditDependencies(program, graph, candidate.instruction);
        const bool table = std::any_of(audit.possible_sinks.begin(), audit.possible_sinks.end(), [](const auto& sink) {
          return sink.kind == wuwa_tfr::dxbc::SinkKind::TableExpression;
        });
        tables += table;
        uncertain += !audit.uncertainties.empty();
        const auto offset = program.instructions[candidate.instruction].offset;
        sites << digest << '\t' << offset << '\t'
            << static_cast<std::int64_t>(candidate.second_byte) - static_cast<std::int64_t>(candidate.first_byte)
            << '\t' << table << '\t';
        for (const auto& reason : audit.uncertainties) sites << reason << ';';
        sites << '\n';
        for (const auto& sink : audit.possible_sinks)
          sinks << digest << '\t' << offset << '\t' << program.instructions[sink.instruction].offset
              << '\t' << static_cast<unsigned>(sink.kind) << '\n';
      }
    }
    shaders.close(); sites.close(); sinks.close(); evidence.close();
    if (!shaders || !sites || !sinks || !evidence) throw std::runtime_error("Report write failed");
    std::cout << "shaders=" << paths.size() << " parsed=" << parsed << " parse_failures=" << failed
        << " supported_flow_graphs=" << graphs << " scalar_cb_mins=" << candidates
        << " may_reach_table=" << tables << " uncertain_sites=" << uncertain
        << " verified_coverage_shapes=" << shapes << " unique_pre_coverage_sources=" << unique_sources
        << "\nsemantic_authorization=none\n";
    return failed ? 1 : 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
