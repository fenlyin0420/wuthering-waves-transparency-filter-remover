// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wuwa_tfr::dev {

class Dx11ReplacementState {
 public:
  using Shader = Microsoft::WRL::ComPtr<ID3D11PixelShader>;
  struct Key {
    std::uintptr_t device;
    ID3D11PixelShader* original;
    bool operator==(const Key&) const = default;
  };
  struct Hash {
    std::size_t operator()(const Key& key) const noexcept {
      return std::hash<std::uintptr_t>{}(key.device) ^
          (std::hash<ID3D11PixelShader*>{}(key.original) << 1);
    }
  };

  void Set(Key key, Shader replacement) {
    Shader retired;
    {
      std::lock_guard lock(mutex_);
      auto& value = shaders_[key];
      retired.Swap(value);
      value = std::move(replacement);
    }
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
  std::unordered_map<Key, Shader, Hash> shaders_;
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
