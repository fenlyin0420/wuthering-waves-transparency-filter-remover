// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <reshade.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

#include "dx11/dx11_patch_cache.hpp"
#include "dx11/dx11_replacement_state.hpp"

namespace wuwa_tfr::dx11 {

struct Dx11ReplacementSnapshot {
  std::uint64_t matched = 0;            // shaders the analysis accepted
  std::uint64_t published = 0;          // originals retained and named
  std::uint64_t failed = 0;             // accepted, but recovery unavailable
  std::uint64_t analyzed = 0;           // full analyses performed
  std::uint64_t cache_hits = 0;
  std::uint64_t restored_draws = 0;     // draws issued with the original
  std::uint64_t unmatched_draws = 0;
  std::uint64_t deferred_draws = 0;     // draws that cannot be restored
  std::uint64_t destroyed = 0;
  std::size_t live_replacements = 0;
  std::size_t cache_entries = 0;
};

// Canonical DX11 pixel-shader replacement runtime, shared by Production and
// Dev. It patches the fade out of a matching shader inside `create_pipeline`,
// so the shader object the application receives is already modified, and keeps
// the original so the feature can be turned off again.
//
// Ownership: the replacement map and the patch cache belong to this object.
// The per-creation hand-off between `OnCreatePipeline` and `OnInitPipeline`
// lives in one thread-local slot, because those two callbacks run
// synchronously on the application's shader-loading thread.
class Dx11FadeReplacementRuntime {
 public:
  // Process gate. False leaves every callback inert.
  void set_active(bool value) noexcept { active_ = value; }
  bool active() const noexcept { return active_; }

  // User-facing EnableTFR toggle. Patching happens at creation regardless,
  // because creation happens once; while disabled the original is substituted
  // per draw.
  void set_enabled(bool value) noexcept { enabled_ = value; }
  bool enabled() const noexcept { return enabled_; }

  bool OnCreatePipeline(reshade::api::device* owner,
      reshade::api::pipeline_layout layout, std::uint32_t subobject_count,
      const reshade::api::pipeline_subobject* subobjects);
  void OnInitPipeline(reshade::api::device* owner,
      reshade::api::pipeline application_pipeline);
  void OnDestroyPipeline(reshade::api::device* owner,
      reshade::api::pipeline application_pipeline);
  void OnDestroyDevice(reshade::api::device* owner);

  bool OnDraw(reshade::api::command_list* list, std::uint32_t vertices,
      std::uint32_t instances, std::uint32_t first_vertex,
      std::uint32_t first_instance);
  bool OnDrawIndexed(reshade::api::command_list* list, std::uint32_t indices,
      std::uint32_t instances, std::uint32_t first_index,
      std::int32_t vertex_offset, std::uint32_t first_instance);
  bool OnDrawOrDispatchIndirect(reshade::api::command_list* list,
      reshade::api::indirect_command type, reshade::api::resource buffer,
      std::uint64_t offset, std::uint32_t count, std::uint32_t stride);

  // The unmodified bytecode of the creation currently in flight on this
  // thread, for observers that must not record our own output as the game's.
  // Empty outside a patched creation.
  std::span<const std::uint8_t> original_bytecode_for_capture(
      reshade::api::device* owner) const noexcept;

  Dx11ReplacementSnapshot snapshot() const;

 private:
  template <class Draw>
  bool ReplaceDraw(reshade::api::command_list* list, Draw&& draw);

  bool active_ = false;
  bool enabled_ = true;
  Dx11ReplacementState replacements_;
  Dx11ShaderPatchCache cache_;
  std::atomic<std::uint64_t> matched_{0}, published_{0}, failed_{0};
  std::atomic<std::uint64_t> analyzed_{0};
  std::atomic<std::uint64_t> restored_draws_{0}, unmatched_draws_{0};
  std::atomic<std::uint64_t> deferred_draws_{0}, destroyed_{0};
};

// The module's single instance, and the callbacks bound to it. One add-on
// module owns exactly one runtime.
Dx11FadeReplacementRuntime& ReplacementRuntime() noexcept;
void RegisterReplacementEvents();

}  // namespace wuwa_tfr::dx11
