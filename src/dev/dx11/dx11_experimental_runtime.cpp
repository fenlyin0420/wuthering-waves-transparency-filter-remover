// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dev/dx11/dx11_experimental_runtime.hpp"

#include <Windows.h>
#include <imgui.h>
#include <dxc/DxilHash/DxilHash.h>
#include <dxc/Support/d3d12TokenizedProgramFormat.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <vector>

#include "addon_shared.hpp"
#include "dx11/dxbc_fade_evidence.hpp"
#include "dx11/dxbc_program.hpp"
#include "dev/dev_runtime.hpp"
#include "dev/dx11/dx11_replacement_state.hpp"

namespace wuwa_tfr::dev {
namespace {

using namespace reshade::api;

Dx11ReplacementState g_replacements;
bool g_enabled = false;
std::atomic<std::uint64_t> g_matched{0}, g_created{0}, g_failed{0};
std::atomic<std::uint64_t> g_replaced_draws{0}, g_unmatched_draws{0};
std::atomic<std::uint64_t> g_deferred_draws{0}, g_destroyed{0};

constexpr std::size_t kMaxShaderBytes = 64 * 1024 * 1024;
constexpr std::size_t kMaxCacheEntries = 16384;
thread_local std::vector<std::uint8_t> g_pending_patched, g_pending_original;

using Digest = std::array<std::uint32_t, 4>;
struct DigestHash {
  std::size_t operator()(const Digest& value) const noexcept {
    std::size_t result = 1469598103934665603ull;
    for (const auto word : value) result = (result ^ word) * 1099511628211ull;
    return result;
  }
};
std::mutex g_cache_mutex;
std::unordered_map<Digest, std::shared_ptr<const std::vector<std::uint8_t>>, DigestHash> g_cache;
std::atomic<std::uint64_t> g_cache_hits{0}, g_analyzed{0};

struct InternalEvent {
  bool previous = g_dev_runtime_internal_pipeline_event;
  InternalEvent() { g_dev_runtime_internal_pipeline_event = true; }
  ~InternalEvent() { g_dev_runtime_internal_pipeline_event = previous; }
};

std::uint32_t Read32(const std::uint8_t* data) {
  std::uint32_t value = 0;
  std::memcpy(&value, data, sizeof(value));
  return value;
}

void Write32(std::uint8_t* data, std::uint32_t value) {
  std::memcpy(data, &value, sizeof(value));
}

bool PatchMin(std::vector<std::uint8_t>& bytes, const dxbc::Program& program,
    std::size_t instruction) {
  const auto it = std::find_if(program.instructions.begin(), program.instructions.end(),
      [instruction](const auto& value) { return value.offset == instruction; });
  if (it == program.instructions.end() || it->word_count != 9 ||
      it->opcode != D3D10_SB_OPCODE_MIN || it->operands.size() != 3)
    return false;
  const auto at = program.shader_offset + it->offset;
  if (at + 36 > bytes.size()) return false;
  std::array<std::uint64_t, 2> address{};
  for (std::size_t i = 1; i < 3; ++i) {
    const auto& source = it->operands[i];
    if (source.type != D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER || source.indices.size() != 2 ||
        source.selection != 2 || !source.indices[0].relative.empty() ||
        !source.indices[1].relative.empty())
      return false;
    if (source.indices[0].immediate != it->operands[1].indices[0].immediate) return false;
    address[i - 1] = source.indices[1].immediate * 16 + source.swizzle[0] * 4;
  }
  if (address[0] == address[1]) return false;
  const auto* words = bytes.data() + at;
  if (Read32(words) != (ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(9) | D3D10_SB_OPCODE_MIN)) return false;
  Write32(bytes.data() + at, ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(8) | D3D10_SB_OPCODE_MIN);
  if (address[0] < address[1]) {
    const std::array<std::uint32_t, 3> retained{
        Read32(words + 24), Read32(words + 28), Read32(words + 32)};
    Write32(bytes.data() + at + 12, 0x00004001);
    Write32(bytes.data() + at + 16, 0x3f800000);
    for (std::size_t i = 0; i < retained.size(); ++i)
      Write32(bytes.data() + at + 20 + i * 4, retained[i]);
  } else {
    Write32(bytes.data() + at + 24, 0x00004001);
    Write32(bytes.data() + at + 28, 0x3f800000);
  }
  Write32(bytes.data() + at + 32,
      ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(1) | D3D10_SB_OPCODE_NOP);
  return true;
}

bool Analyze(std::vector<std::uint8_t>& output) {
  const auto parsed = dxbc::ParseProgram(output);
  if (!parsed.program) return false;
  if (parsed.program->immediate_constants.size() != 9) return false;
  const auto graph = dxbc::BuildFlowGraph(*parsed.program);
  if (!graph.error.empty()) return false;
  std::vector<std::size_t> sites;
  for (const auto& evidence : dxbc::AnalyzeFadeEvidence(*parsed.program, graph))
    if (evidence.rejection.empty() && evidence.coverage_shape_verified && evidence.source_slice_complete &&
        evidence.consumer_slice_complete && evidence.constant_min_instructions.size() == 1 &&
        evidence.constant_min_instructions.front() < parsed.program->instructions.size()) {
      sites.push_back(parsed.program->instructions[evidence.constant_min_instructions.front()].offset);
    }
  std::sort(sites.begin(), sites.end());
  sites.erase(std::unique(sites.begin(), sites.end()), sites.end());
  if (sites.empty()) return false;
  for (const auto site : sites) if (!PatchMin(output, *parsed.program, site)) return false;
  ComputeHashRetail(output.data() + 20, static_cast<UINT32>(output.size() - 20), output.data() + 4);
  return true;
}

bool Prepare(const shader_desc& original, std::vector<std::uint8_t>& output) {
  const auto* bytes = static_cast<const std::uint8_t*>(original.code);
  if (original.code_size < 20) return false;
  Digest digest{};
  std::memcpy(digest.data(), bytes + 4, sizeof(digest));
  {
    std::lock_guard lock(g_cache_mutex);
    if (const auto it = g_cache.find(digest); it != g_cache.end()) {
      ++g_cache_hits;
      if (!it->second) return false;
      output = *it->second;
      ++g_matched;
      return true;
    }
  }
  ++g_analyzed;
  output.assign(bytes, bytes + original.code_size);
  const bool matched = Analyze(output);
  {
    std::lock_guard lock(g_cache_mutex);
    if (g_cache.size() < kMaxCacheEntries)
      g_cache.emplace(digest, matched
          ? std::make_shared<const std::vector<std::uint8_t>>(output)
          : std::shared_ptr<const std::vector<std::uint8_t>>{});
  }
  if (matched) ++g_matched;
  return matched;
}


bool OnCreate(device* owner, pipeline_layout, std::uint32_t count,
    const pipeline_subobject* subobjects) {
  g_pending_original.clear();
  if (g_dev_runtime_internal_pipeline_event || !g_enabled || !owner ||
      owner->get_api() != device_api::d3d11 || count != 1 || !subobjects ||
      subobjects[0].count != 1 ||
      subobjects[0].type != pipeline_subobject_type::pixel_shader || !subobjects[0].data)
    return false;
  auto& desc = *const_cast<shader_desc*>(static_cast<const shader_desc*>(subobjects[0].data));
  if (!desc.code || !desc.code_size || desc.code_size > kMaxShaderBytes) return false;
  try {
    std::vector<std::uint8_t> patched;
    if (!Prepare(desc, patched)) return false;
    const auto* begin = static_cast<const std::uint8_t*>(desc.code);
    g_pending_original.assign(begin, begin + desc.code_size);
    g_pending_patched = std::move(patched);
    desc.code = g_pending_patched.data();
    desc.code_size = g_pending_patched.size();
    return true;
  } catch (...) {
    g_pending_original.clear();
    ++g_failed;
    return false;
  }
}

void OnInit(device* owner, pipeline_layout layout, std::uint32_t,
    const pipeline_subobject*, pipeline application) {
  std::vector<std::uint8_t> original;
  original.swap(g_pending_original);
  if (g_dev_runtime_internal_pipeline_event || !g_enabled || !owner ||
      owner->get_api() != device_api::d3d11 || !application.handle || original.empty()) return;
  InternalEvent internal;
  const Dx11ReplacementState::Key key{reinterpret_cast<std::uintptr_t>(owner),
      reinterpret_cast<ID3D11PixelShader*>(application.handle)};
  g_replacements.Erase(key);
  try {
    shader_desc original_shader{};
    original_shader.code = original.data();
    original_shader.code_size = original.size();
    const pipeline_subobject original_subobject{
        pipeline_subobject_type::pixel_shader, 1, &original_shader};
    pipeline retained{};
    if (!owner->create_pipeline(layout, 1, &original_subobject, &retained) ||
        !retained.handle) { ++g_failed; return; }
    if (retained.handle & 1) {
      owner->destroy_pipeline(retained);
      ++g_failed;
      return;
    }
    Dx11ReplacementState::Shader shader;
    shader.Attach(reinterpret_cast<ID3D11PixelShader*>(retained.handle));
    g_replacements.Set(key, std::move(shader));
    ++g_created;
  } catch (...) {
    ++g_failed;
  }
}

void OnDestroy(device* owner, pipeline application) {
  if (g_dev_runtime_internal_pipeline_event || !g_enabled || !owner ||
      owner->get_api() != device_api::d3d11) return;
  InternalEvent internal;
  g_replacements.Erase({reinterpret_cast<std::uintptr_t>(owner),
      reinterpret_cast<ID3D11PixelShader*>(application.handle)});
  ++g_destroyed;
}

void OnDestroyDevice(device* owner) {
  if (!g_enabled || !owner || owner->get_api() != device_api::d3d11) return;
  InternalEvent internal;
  g_replacements.EraseDevice(reinterpret_cast<std::uintptr_t>(owner));
}

template<class Draw>
bool ReplaceDraw(command_list* list, Draw&& draw) {
  if (g_dev_runtime_internal_pipeline_event || !g_enabled || !list ||
      list->get_device()->get_api() != device_api::d3d11 ||
      g_dev_antifade_runtime.enabled()) return false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(list->get_native());
  if (!context) return false;
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    ++g_deferred_draws;
    return false;
  }
  InternalEvent internal;
  const bool replaced = DrawWithDx11Replacement(context,
      reinterpret_cast<std::uintptr_t>(list->get_device()), g_replacements,
      std::forward<Draw>(draw));
  if (replaced) ++g_replaced_draws;
  else ++g_unmatched_draws;
  return replaced;
}

bool OnDraw(command_list* list, uint32_t vertices, uint32_t instances,
    uint32_t first_vertex, uint32_t first_instance) {
  if (!vertices || !instances) return false;
  return ReplaceDraw(list, [=](ID3D11DeviceContext* context) {
    context->DrawInstanced(vertices, instances, first_vertex, first_instance);
  });
}

bool OnDrawIndexed(command_list* list, uint32_t indices, uint32_t instances,
    uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  if (!indices || !instances) return false;
  return ReplaceDraw(list, [=](ID3D11DeviceContext* context) {
    context->DrawIndexedInstanced(indices, instances, first_index, vertex_offset, first_instance);
  });
}

bool OnIndirect(command_list* list, indirect_command type, resource buffer,
    uint64_t offset, uint32_t count, uint32_t stride) {
  if ((type != indirect_command::draw && type != indirect_command::draw_indexed) ||
      count != 1 || !buffer.handle || offset > std::numeric_limits<UINT>::max() ||
      offset % 4 != 0) return false;
  return ReplaceDraw(list, [=](ID3D11DeviceContext* context) {
    auto* arguments = reinterpret_cast<ID3D11Buffer*>(buffer.handle);
    if (type == indirect_command::draw)
      context->DrawInstancedIndirect(arguments, static_cast<UINT>(offset));
    else
      context->DrawIndexedInstancedIndirect(arguments, static_cast<UINT>(offset));
  });
}

}

void InitializeDx11ExperimentalRuntime() {
  g_enabled = g_target_process;
  if (g_enabled) g_dev_antifade_runtime.set_enabled(ConfigFlag(L"EnableTFR", true));
}

void RegisterDx11ExperimentalRuntimeEvents() {
  reshade::register_event<reshade::addon_event::create_pipeline>(OnCreate);
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInit);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroy);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::draw>(OnDraw);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnIndirect);
}

void DrawDx11ExperimentalRuntimeOverlay() {
  bool enabled = g_dev_antifade_runtime.enabled();
  if (ImGui::Checkbox("EnableTFR (DX11 experiment)", &enabled)) {
    g_dev_antifade_runtime.set_enabled(enabled);
    SaveConfigFlag(L"EnableTFR", enabled);
  }
  ImGui::Text("DX11 experimental patch: %s",
      g_enabled && g_dev_antifade_runtime.enabled() ? "ON" : "OFF");
  ImGui::Text("patched at creation=%llu originals retained=%llu failed=%llu live=%llu",
      static_cast<unsigned long long>(g_matched.load()), static_cast<unsigned long long>(g_created.load()),
      static_cast<unsigned long long>(g_failed.load()), static_cast<unsigned long long>(g_replacements.Size()));
  ImGui::Text("restore draws while off: restored=%llu other=%llu deferred skipped=%llu",
      static_cast<unsigned long long>(g_replaced_draws.load()),
      static_cast<unsigned long long>(g_unmatched_draws.load()),
      static_cast<unsigned long long>(g_deferred_draws.load()));
  ImGui::Text("analyzed=%llu cache hits=%llu cached=%llu",
      static_cast<unsigned long long>(g_analyzed.load()),
      static_cast<unsigned long long>(g_cache_hits.load()),
      [] { std::lock_guard lock(g_cache_mutex); return static_cast<unsigned long long>(g_cache.size()); }());
  ImGui::Text("destruction events=%llu", static_cast<unsigned long long>(g_destroyed.load()));
  ImGui::TextDisabled("Patched at shader creation. Per-draw work only while disabled.");
}

}
