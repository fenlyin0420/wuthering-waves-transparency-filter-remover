// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 WuwaTFR contributors

#include "test_check.hpp"
#include "dev/dx11/dx11_replacement_state.hpp"
#include <d3dcompiler.h>
#include <cstring>
#include <stdexcept>
#include <thread>

using Microsoft::WRL::ComPtr;
using namespace wuwa_tfr::dev;

int main() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
  auto shader = [&](const char* source) {
    ComPtr<ID3DBlob> bytes, errors;
    CHECK(SUCCEEDED(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr,
        "main", "ps_5_0", 0, 0, &bytes, &errors)));
    ComPtr<ID3D11PixelShader> result;
    CHECK(SUCCEEDED(device->CreatePixelShader(bytes->GetBufferPointer(),
        bytes->GetBufferSize(), nullptr, &result)));
    return result;
  };
  auto original = shader("float4 main():SV_Target{return float4(1,0,0,1);}");
  auto replacement = shader("float4 main():SV_Target{return float4(0,1,0,1);}");
  auto bound = [&](ID3D11DeviceContext* ctx) {
    ComPtr<ID3D11PixelShader> result;
    ctx->PSGetShader(&result, nullptr, nullptr);
    return result.Get();
  };
  Dx11ReplacementState state;
  const Dx11ReplacementState::Key key{1, original.Get()};
  bool failed_factory_called = false;
  auto failed_preparation = state.PrepareWith(
      [&](Dx11ReplacementState::Shader&) {
        failed_factory_called = true;
        return false;
      });
  CHECK(failed_factory_called && failed_preparation.empty() && !state.Find(key));
  auto canceled = state.PrepareWith(
      [&](Dx11ReplacementState::Shader& value) {
        value = replacement;
        return true;
      });
  CHECK(!canceled.empty() && !state.Find(key));
  canceled = {};
  CHECK(!state.Find(key));
  auto prepared = state.Prepare(replacement);
  CHECK(!prepared.empty() && !state.Find(key));
  state.Publish(key, std::move(prepared));
  CHECK(prepared.empty());
  context->PSSetShader(original.Get(), nullptr, 0);
  unsigned calls = 0;
  auto draw = [&](ID3D11DeviceContext* ctx) {
    ++calls;
    CHECK(bound(ctx) == replacement.Get());
  };
  for (unsigned i = 0; i < 4; ++i) {
    CHECK(DrawWithDx11Replacement(context.Get(), 1, state, draw));
    CHECK(bound(context.Get()) == original.Get());
  }
  CHECK(calls == 4);
  CHECK(!DrawWithDx11Replacement(context.Get(), 2, state, draw));
  context->PSSetShader(nullptr, nullptr, 0);
  CHECK(!DrawWithDx11Replacement(context.Get(), 1, state, draw));
  CHECK(calls == 4);
  context->PSSetShader(original.Get(), nullptr, 0);
  try {
    DrawWithDx11Replacement(context.Get(), 1, state,
        [](ID3D11DeviceContext*) { throw std::runtime_error("test"); });
    CHECK(false);
  } catch (const std::runtime_error&) {}
  CHECK(bound(context.Get()) == original.Get());
  ComPtr<ID3D11DeviceContext> deferred;
  CHECK(SUCCEEDED(device->CreateDeferredContext(0, &deferred)));
  deferred->PSSetShader(original.Get(), nullptr, 0);
  CHECK(!DrawWithDx11Replacement(deferred.Get(), 1, state, draw));
  CHECK(bound(deferred.Get()) == original.Get());
  state.Set({2, original.Get()}, replacement);
  auto lease = state.Find(key);
  state.EraseDevice(1);
  CHECK(!state.Find(key) && state.Find({2, original.Get()}));
  CHECK(lease.Get() == replacement.Get());
  state.Set(key, replacement);
  CHECK(DrawWithDx11Replacement(context.Get(), 1, state, [&](ID3D11DeviceContext* ctx) {
    std::thread destroy([&] { state.Erase(key); });
    destroy.join();
    CHECK(bound(ctx) == replacement.Get());
  }));
  CHECK(bound(context.Get()) == original.Get());
  CHECK(!DrawWithDx11Replacement(context.Get(), 1, state, draw));
  state.Set(key, replacement);
  state.Set(key, original);
  CHECK(state.Find(key).Get() == original.Get());
  state.Erase(key);
  state.EraseDevice(2);
  CHECK(state.Size() == 0);
  context->ClearState();
  deferred->ClearState();
}
