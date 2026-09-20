// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "dx11/dx11_replacement_runtime.hpp"

#include <Windows.h>
#include <d3d11.h>

#include <limits>
#include <utility>
#include <vector>

#include "dx11/dxbc_fade_patch.hpp"
#include "internal_pipeline_event.hpp"

namespace wuwa_tfr::dx11 {
namespace {

using namespace reshade::api;

constexpr std::size_t kMaxShaderBytes = 64 * 1024 * 1024;
constexpr std::size_t kMinShaderBytes = 20;

// Hand-off between the two callbacks of one creation. Both run synchronously on
// the shader-loading thread of the application, so one thread-local slot is
// enough and no entry can be attributed to the wrong creation.
struct PendingPatch {
  const Dx11FadeReplacementRuntime* runtime = nullptr;
  std::uintptr_t device = 0;
  std::vector<std::uint8_t> original;
  // Shared, immutable patched bytecode; the reference keeps it alive while the
  // creation reads from it.
  Dx11ShaderPatchCache::Entry patched;
  Dx11ReplacementState::Prepared recovery;
};

thread_local PendingPatch g_pending;

bool IsDx11(device* owner) noexcept {
  return owner != nullptr && owner->get_api() == device_api::d3d11;
}

const shader_desc* PixelShaderSubobject(std::uint32_t subobject_count,
    const pipeline_subobject* subobjects) noexcept {
  if (subobject_count != 1 || subobjects == nullptr) return nullptr;
  if (subobjects[0].type != pipeline_subobject_type::pixel_shader ||
      subobjects[0].count != 1 || subobjects[0].data == nullptr)
    return nullptr;
  return static_cast<const shader_desc*>(subobjects[0].data);
}

}  // namespace

bool Dx11FadeReplacementRuntime::OnCreatePipeline(device* owner,
    pipeline_layout layout, std::uint32_t subobject_count,
    const pipeline_subobject* subobjects) {
  if (IsInternalPipelineEvent()) return false;
  g_pending = {};
  if (!active_ || !IsDx11(owner)) return false;
  const auto* pixel_shader = PixelShaderSubobject(subobject_count, subobjects);
  if (pixel_shader == nullptr) return false;
  auto& desc = *const_cast<shader_desc*>(pixel_shader);
  if (desc.code == nullptr || desc.code_size < kMinShaderBytes ||
      desc.code_size > kMaxShaderBytes)
    return false;

  try {
    const std::span<const std::uint8_t> bytes{
        static_cast<const std::uint8_t*>(desc.code), desc.code_size};
    // Identity of an untrusted input is computed, never read from the input.
    const auto digest = DigestDx11Content(bytes);
    if (!digest) return false;

    Dx11ShaderPatchCache::Entry entry;
    if (auto cached = cache_.Find(*digest)) {
      entry = std::move(*cached);
    } else {
      analyzed_.fetch_add(1, std::memory_order_relaxed);
      const auto patched = dxbc::PatchFadeEvidence(bytes);
      entry = patched ? Dx11ShaderPatchCache::Accepted(patched->bytecode)
                      : Dx11ShaderPatchCache::Rejected();
      cache_.Store(*digest, entry);
    }
    if (!entry) return false;
    matched_.fetch_add(1, std::memory_order_relaxed);

    // Everything that can fail happens before the patch is published: the
    // original is recreated and its map entry reserved here, so the disabled
    // state always has something to bind, or the shader was never patched.
    auto recovery = replacements_.PrepareWith(
        [&](Dx11ReplacementState::Shader& shader) {
          const pipeline_subobject original_subobject{
              pipeline_subobject_type::pixel_shader, 1, &desc};
          pipeline retained{};
          {
            ScopedInternalPipelineEvent internal;
            if (!owner->create_pipeline(layout, 1, &original_subobject,
                    &retained) || !retained.handle)
              return false;
          }
          if (retained.handle & 1) {
            ScopedInternalPipelineEvent internal;
            owner->destroy_pipeline(retained);
            return false;
          }
          shader.Attach(reinterpret_cast<ID3D11PixelShader*>(retained.handle));
          return true;
        });
    if (recovery.empty()) {
      failed_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }

    PendingPatch pending;
    pending.runtime = this;
    pending.device = reinterpret_cast<std::uintptr_t>(owner);
    pending.original.assign(bytes.begin(), bytes.end());
    pending.patched = std::move(entry);
    pending.recovery = std::move(recovery);
    g_pending = std::move(pending);
    desc.code = g_pending.patched->data();
    desc.code_size = g_pending.patched->size();
    return true;
  } catch (...) {
    g_pending = {};
    failed_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
}

void Dx11FadeReplacementRuntime::OnInitPipeline(
    device* owner, pipeline application_pipeline) {
  if (IsInternalPipelineEvent() || !active_ || !IsDx11(owner)) return;
  PendingPatch pending = std::move(g_pending);
  g_pending = {};
  if (pending.runtime != this || pending.recovery.empty() ||
      !application_pipeline.handle ||
      pending.device != reinterpret_cast<std::uintptr_t>(owner))
    return;
  replacements_.Publish(
      {reinterpret_cast<std::uintptr_t>(owner),
          reinterpret_cast<ID3D11PixelShader*>(application_pipeline.handle)},
      std::move(pending.recovery));
  published_.fetch_add(1, std::memory_order_relaxed);
}

void Dx11FadeReplacementRuntime::OnDestroyPipeline(
    device* owner, pipeline application_pipeline) {
  if (IsInternalPipelineEvent() || !active_ || !IsDx11(owner)) return;
  ScopedInternalPipelineEvent internal;
  replacements_.Erase(
      {reinterpret_cast<std::uintptr_t>(owner),
          reinterpret_cast<ID3D11PixelShader*>(application_pipeline.handle)});
  destroyed_.fetch_add(1, std::memory_order_relaxed);
}

void Dx11FadeReplacementRuntime::OnDestroyDevice(device* owner) {
  if (!active_ || !IsDx11(owner)) return;
  ScopedInternalPipelineEvent internal;
  replacements_.EraseDevice(reinterpret_cast<std::uintptr_t>(owner));
}

template <class Draw>
bool Dx11FadeReplacementRuntime::ReplaceDraw(command_list* list, Draw&& draw) {
  if (IsInternalPipelineEvent() || !active_ || enabled_ || list == nullptr)
    return false;
  auto* owner = list->get_device();
  if (!IsDx11(owner)) return false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(list->get_native());
  if (context == nullptr) return false;
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    deferred_draws_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  ScopedInternalPipelineEvent internal;
  const bool replaced = DrawWithDx11Replacement(context,
      reinterpret_cast<std::uintptr_t>(owner), replacements_,
      std::forward<Draw>(draw));
  if (replaced) restored_draws_.fetch_add(1, std::memory_order_relaxed);
  else unmatched_draws_.fetch_add(1, std::memory_order_relaxed);
  return replaced;
}

bool Dx11FadeReplacementRuntime::OnDraw(command_list* list,
    std::uint32_t vertices, std::uint32_t instances,
    std::uint32_t first_vertex, std::uint32_t first_instance) {
  if (!vertices || !instances) return false;
  return ReplaceDraw(list, [=](ID3D11DeviceContext* context) {
    context->DrawInstanced(vertices, instances, first_vertex, first_instance);
  });
}

bool Dx11FadeReplacementRuntime::OnDrawIndexed(command_list* list,
    std::uint32_t indices, std::uint32_t instances, std::uint32_t first_index,
    std::int32_t vertex_offset, std::uint32_t first_instance) {
  if (!indices || !instances) return false;
  return ReplaceDraw(list, [=](ID3D11DeviceContext* context) {
    context->DrawIndexedInstanced(
        indices, instances, first_index, vertex_offset, first_instance);
  });
}

bool Dx11FadeReplacementRuntime::OnDrawOrDispatchIndirect(command_list* list,
    indirect_command type, resource buffer, std::uint64_t offset,
    std::uint32_t count, std::uint32_t stride) {
  (void)stride;
  if ((type != indirect_command::draw &&
          type != indirect_command::draw_indexed) ||
      count != 1 || !buffer.handle ||
      offset > std::numeric_limits<UINT>::max() || offset % 4 != 0)
    return false;
  return ReplaceDraw(list, [=](ID3D11DeviceContext* context) {
    auto* arguments = reinterpret_cast<ID3D11Buffer*>(buffer.handle);
    if (type == indirect_command::draw)
      context->DrawInstancedIndirect(arguments, static_cast<UINT>(offset));
    else
      context->DrawIndexedInstancedIndirect(
          arguments, static_cast<UINT>(offset));
  });
}

std::span<const std::uint8_t>
Dx11FadeReplacementRuntime::original_bytecode_for_capture(
    device* owner) const noexcept {
  if (owner == nullptr || g_pending.runtime != this ||
      g_pending.device != reinterpret_cast<std::uintptr_t>(owner))
    return {};
  return g_pending.original;
}

Dx11ReplacementSnapshot Dx11FadeReplacementRuntime::snapshot() const {
  const auto cache = cache_.stats();
  Dx11ReplacementSnapshot result;
  result.matched = matched_.load(std::memory_order_relaxed);
  result.published = published_.load(std::memory_order_relaxed);
  result.failed = failed_.load(std::memory_order_relaxed);
  result.analyzed = analyzed_.load(std::memory_order_relaxed);
  result.cache_hits = cache.hits;
  result.restored_draws = restored_draws_.load(std::memory_order_relaxed);
  result.unmatched_draws = unmatched_draws_.load(std::memory_order_relaxed);
  result.deferred_draws = deferred_draws_.load(std::memory_order_relaxed);
  result.destroyed = destroyed_.load(std::memory_order_relaxed);
  result.live_replacements = replacements_.Size();
  result.cache_entries = cache.entries;
  return result;
}

namespace {

Dx11FadeReplacementRuntime g_runtime;

bool OnCreatePipelineEvent(device* owner, pipeline_layout layout,
    std::uint32_t subobject_count, const pipeline_subobject* subobjects) {
  return g_runtime.OnCreatePipeline(
      owner, layout, subobject_count, subobjects);
}

void OnInitPipelineEvent(device* owner, pipeline_layout, std::uint32_t,
    const pipeline_subobject*, pipeline application_pipeline) {
  g_runtime.OnInitPipeline(owner, application_pipeline);
}

void OnDestroyPipelineEvent(device* owner, pipeline application_pipeline) {
  g_runtime.OnDestroyPipeline(owner, application_pipeline);
}

void OnDestroyDeviceEvent(device* owner) { g_runtime.OnDestroyDevice(owner); }

bool OnDrawEvent(command_list* list, std::uint32_t vertices,
    std::uint32_t instances, std::uint32_t first_vertex,
    std::uint32_t first_instance) {
  return g_runtime.OnDraw(
      list, vertices, instances, first_vertex, first_instance);
}

bool OnDrawIndexedEvent(command_list* list, std::uint32_t indices,
    std::uint32_t instances, std::uint32_t first_index,
    std::int32_t vertex_offset, std::uint32_t first_instance) {
  return g_runtime.OnDrawIndexed(list, indices, instances, first_index,
      vertex_offset, first_instance);
}

bool OnIndirectEvent(command_list* list, indirect_command type,
    resource buffer, std::uint64_t offset, std::uint32_t count,
    std::uint32_t stride) {
  return g_runtime.OnDrawOrDispatchIndirect(
      list, type, buffer, offset, count, stride);
}

}  // namespace

Dx11FadeReplacementRuntime& ReplacementRuntime() noexcept { return g_runtime; }

void RegisterReplacementEvents() {
  reshade::register_event<reshade::addon_event::create_pipeline>(
      OnCreatePipelineEvent);
  reshade::register_event<reshade::addon_event::init_pipeline>(
      OnInitPipelineEvent);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(
      OnDestroyPipelineEvent);
  reshade::register_event<reshade::addon_event::destroy_device>(
      OnDestroyDeviceEvent);
  reshade::register_event<reshade::addon_event::draw>(OnDrawEvent);
  reshade::register_event<reshade::addon_event::draw_indexed>(
      OnDrawIndexedEvent);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(
      OnIndirectEvent);
}

}  // namespace wuwa_tfr::dx11
