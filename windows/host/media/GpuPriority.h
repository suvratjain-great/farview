#pragma once
#include <d3d11.h>
#include <dxgi.h>

namespace tv {

// Copying and converting a frame is a sliver of GPU time, but by default it
// queues behind whatever else is drawing, such as a game at full load. This puts
// the device's work first among equals (IDXGIDevice::SetGPUThreadPriority, 7 is
// the highest; no privilege needed). Best effort: a refusal changes nothing.
inline void raiseGpuPriority(ID3D11Device* device) noexcept {
    IDXGIDevice* dxgi = nullptr;
    if (!device || FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi)))) return;
    dxgi->SetGPUThreadPriority(7);
    dxgi->Release();
}

}  // namespace tv
