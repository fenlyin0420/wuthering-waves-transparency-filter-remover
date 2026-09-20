// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace wuwa_tfr::dx11 {

class Dx11ReplacementState {
 public:
  using Shader = Microsoft::WRL::ComPtr<ID3D11PixelShader>;
  struct Key {
    std::uintptr_t device;
    ID3D11PixelShader* original;
    bool operator==(const Key&) const = default;
    bool operator<(const Key& other) const noexcept {
      if (device != other.device) return device < other.device;
      return std::less<ID3D11PixelShader*>{}(original, other.original);
    }
  };

  using Map = std::map<Key, Shader>;
  using Prepared = Map::node_type;

  Prepared Prepare(Shader replacement) {
    Map staging;
    const auto entry = staging.emplace(Key{}, std::move(replacement));
    return staging.extract(entry.first);
  }

  template<class Factory>
  Prepared PrepareWith(Factory&& factory) {
    Shader replacement;
    if (!std::forward<Factory>(factory)(replacement) || !replacement) return {};
    return Prepare(std::move(replacement));
  }

  void Publish(Key key, Prepared prepared) noexcept {
    if (prepared.empty()) return;
    Shader retired;
    std::lock_guard lock(mutex_);
    if (const auto it = shaders_.find(key); it != shaders_.end()) {
      retired = std::move(it->second);
      shaders_.erase(it);
    }
    prepared.key() = key;
    shaders_.insert(std::move(prepared));
  }

  void Set(Key key, Shader replacement) {
    Publish(key, Prepare(std::move(replacement)));
  }

  Shader Find(Key key) const {
    std::lock_guard lock(mutex_);
    const auto it = shaders_.find(key);
    return it == shaders_.end() ? Shader{} : it->second;
  }

  void Erase(Key key) {
    Shader retired;
    {
      std::lock_guard lock(mutex_);
      const auto it = shaders_.find(key);
      if (it == shaders_.end()) return;
      retired = std::move(it->second);
      shaders_.erase(it);
    }
  }

  void EraseDevice(std::uintptr_t device) {
    std::vector<Shader> retired;
    {
      std::lock_guard lock(mutex_);
      for (auto it = shaders_.begin(); it != shaders_.end();) {
        if (it->first.device != device) { ++it; continue; }
        retired.push_back(std::move(it->second));
        it = shaders_.erase(it);
      }
    }
  }

  std::size_t Size() const {
    std::lock_guard lock(mutex_);
    return shaders_.size();
  }

 private:
  mutable std::mutex mutex_;
  Map shaders_;
};

template<class Draw>
bool DrawWithDx11Replacement(ID3D11DeviceContext* context,
    std::uintptr_t device, const Dx11ReplacementState& state, Draw&& draw) {
  if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  Dx11ReplacementState::Shader original;
  UINT classes = 0;
  context->PSGetShader(&original, nullptr, &classes);
  if (!original || classes != 0) return false;
  auto replacement = state.Find({device, original.Get()});
  if (!replacement) return false;
  struct Restore {
    ID3D11DeviceContext* context;
    ID3D11PixelShader* original;
    ~Restore() { context->PSSetShader(original, nullptr, 0); }
  } restore{context, original.Get()};
  context->PSSetShader(replacement.Get(), nullptr, 0);
  std::forward<Draw>(draw)(context);
  return true;
}

}
