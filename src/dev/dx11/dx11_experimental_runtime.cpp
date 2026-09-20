// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dev/dx11/dx11_experimental_runtime.hpp"

#include <Windows.h>
#include <imgui.h>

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
#include "dx11/dxbc_fade_patch.hpp"
#include "dev/dev_runtime.hpp"
#include "dev/dx11/dx11_content_digest.hpp"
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

struct PendingPatch {
  std::uintptr_t device = 0;
  std::vector<std::uint8_t> original;
  std::vector<std::uint8_t> patched;
  Dx11ReplacementState::Prepared recovery;
};

thread_local PendingPatch g_pending;

struct DigestHash {
  std::size_t operator()(const Dx11ContentDigest& value) const noexcept {
    std::size_t result = 1469598103934665603ull;
    for (const auto byte : value) result = (result ^ byte) * 1099511628211ull;
    return result;
  }
};
std::mutex g_cache_mutex;
std::unordered_map<Dx11ContentDigest,
    std::shared_ptr<const std::vector<std::uint8_t>>, DigestHash> g_cache;
std::atomic<std::uint64_t> g_cache_hits{0}, g_analyzed{0};

struct InternalEvent {
  bool previous = g_dev_runtime_internal_pipeline_event;
  InternalEvent() { g_dev_runtime_internal_pipeline_event = true; }
  ~InternalEvent() { g_dev_runtime_internal_pipeline_event = previous; }
};

bool Prepare(const shader_desc& original, std::vector<std::uint8_t>& output) {
  const auto* bytes = static_cast<const std::uint8_t*>(original.code);
  if (original.code_size < 20) return false;
  const auto digest = DigestDx11Content({bytes, original.code_size});
  if (!digest) return false;
  {
    std::lock_guard lock(g_cache_mutex);
    if (const auto it = g_cache.find(*digest); it != g_cache.end()) {
      ++g_cache_hits;
      if (!it->second) return false;
      output = *it->second;
      ++g_matched;
      return true;
    }
  }
  ++g_analyzed;
  const auto patched = dxbc::PatchFadeEvidence({bytes, original.code_size});
  const bool matched = patched.has_value();
  if (matched) output = patched->bytecode;
  {
    std::lock_guard lock(g_cache_mutex);
    if (g_cache.size() < kMaxCacheEntries)
      g_cache.emplace(*digest, matched
          ? std::make_shared<const std::vector<std::uint8_t>>(output)
          : std::shared_ptr<const std::vector<std::uint8_t>>{});
  }
  if (matched) ++g_matched;
  return matched;
}


bool OnCreate(device* owner, pipeline_layout layout, std::uint32_t count,
    const pipeline_subobject* subobjects) {
  if (g_dev_runtime_internal_pipeline_event) return false;
  g_pending = {};
  if (!g_enabled || !owner ||
      owner->get_api() != device_api::d3d11 || count != 1 || !subobjects ||
      subobjects[0].count != 1 ||
      subobjects[0].type != pipeline_subobject_type::pixel_shader || !subobjects[0].data)
    return false;
  auto& desc = *const_cast<shader_desc*>(static_cast<const shader_desc*>(subobjects[0].data));
  if (!desc.code || !desc.code_size || desc.code_size > kMaxShaderBytes) return false;
  try {
    std::vector<std::uint8_t> patched;
    if (!Prepare(desc, patched)) return false;
    auto recovery = g_replacements.PrepareWith(
        [&](Dx11ReplacementState::Shader& shader) {
          const pipeline_subobject original_subobject{
              pipeline_subobject_type::pixel_shader, 1, &desc};
          pipeline retained{};
          {
            InternalEvent internal;
            if (!owner->create_pipeline(layout, 1, &original_subobject, &retained) ||
                !retained.handle) return false;
          }
          if (retained.handle & 1) {
            InternalEvent internal;
            owner->destroy_pipeline(retained);
            return false;
          }
          shader.Attach(reinterpret_cast<ID3D11PixelShader*>(retained.handle));
          return true;
        });
    if (recovery.empty()) { ++g_failed; return false; }
    PendingPatch pending;
    pending.device = reinterpret_cast<std::uintptr_t>(owner);
    pending.original.assign(static_cast<const std::uint8_t*>(desc.code),
        static_cast<const std::uint8_t*>(desc.code) + desc.code_size);
    pending.patched = std::move(patched);
    pending.recovery = std::move(recovery);
    g_pending = std::move(pending);
    desc.code = g_pending.patched.data();
    desc.code_size = g_pending.patched.size();
    return true;
  } catch (...) {
    g_pending = {};
    ++g_failed;
    return false;
  }
}

void OnInit(device* owner, pipeline_layout, std::uint32_t,
    const pipeline_subobject*, pipeline application) {
  if (g_dev_runtime_internal_pipeline_event || !g_enabled || !owner ||
      owner->get_api() != device_api::d3d11) return;
  PendingPatch pending = std::move(g_pending);
  g_pending = {};
  if (!application.handle || pending.recovery.empty() ||
      pending.device != reinterpret_cast<std::uintptr_t>(owner)) return;
  const Dx11ReplacementState::Key key{reinterpret_cast<std::uintptr_t>(owner),
      reinterpret_cast<ID3D11PixelShader*>(application.handle)};
  g_replacements.Publish(key, std::move(pending.recovery));
  ++g_created;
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

std::span<const std::uint8_t> Dx11OriginalShaderForCapture(
    device* owner) noexcept {
  if (!owner || g_pending.device != reinterpret_cast<std::uintptr_t>(owner)) return {};
  return g_pending.original;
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
