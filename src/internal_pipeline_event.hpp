// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

namespace wuwa_tfr {

// Set while runtime code calls an API that re-enters the registered pipeline
// callbacks (creating, destroying or binding a replacement shader). Observers
// use it to tell runtime-generated events from application events. The
// callbacks it guards run synchronously on the calling thread, so the flag is
// thread-local.
inline thread_local bool g_internal_pipeline_event = false;

inline bool IsInternalPipelineEvent() noexcept {
  return g_internal_pipeline_event;
}

class ScopedInternalPipelineEvent {
 public:
  ScopedInternalPipelineEvent() noexcept
      : previous_(g_internal_pipeline_event) {
    g_internal_pipeline_event = true;
  }
  ~ScopedInternalPipelineEvent() { g_internal_pipeline_event = previous_; }

  ScopedInternalPipelineEvent(const ScopedInternalPipelineEvent&) = delete;
  ScopedInternalPipelineEvent& operator=(
      const ScopedInternalPipelineEvent&) = delete;

 private:
  bool previous_;
};

}  // namespace wuwa_tfr
