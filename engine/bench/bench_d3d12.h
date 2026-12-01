#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include "bench_guard.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace bench_d3d12 {

using Microsoft::WRL::ComPtr;

void check(HRESULT hr, const char* operation);
ComPtr<ID3D12Device> hardware_device();
void require_double_precision(ID3D12Device* device);
ComPtr<ID3D12Resource> resource(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
                               D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state);
ComPtr<ID3D12Resource> buffer(ID3D12Device* device, size_t bytes, D3D12_HEAP_TYPE heap,
                             D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE);
ComPtr<ID3D12RootSignature> create_root_signature(ID3D12Device* device, const D3D12_ROOT_SIGNATURE_DESC& desc);
ComPtr<ID3D12PipelineState> compute_pipeline(ID3D12Device* device, ID3D12RootSignature* root,
                                            std::span<const uint8_t> shader);

void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to);
void upload(ID3D12Resource* buffer, const void* data, size_t bytes);
void seed_output(ID3D12Resource* seed, size_t count);

struct BatchTiming {
    double gpu_ms;
    double rest_ms;
};

class GuardedComputeQueue {
public:
    explicit GuardedComputeQueue(ID3D12Device* device);
    ID3D12GraphicsCommandList* list() const { return list_.Get(); }
    void reset();
    // Copy-only этапы тоже измеряются и проходят прежний submit(budget).
    void begin_timing();
    void end_timing();
    void dispatch(UINT groups);
    BatchTiming submit(BenchGpuBudget& budget);
    double gpu_seconds() const { return double(ticks_) / double(frequency_); }

private:
    ID3D12Device* device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12CommandAllocator> allocator_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<ID3D12QueryHeap> clock_;
    ComPtr<ID3D12Resource> timestamps_;
    std::unique_ptr<void, decltype(&CloseHandle)> event_{nullptr, CloseHandle};
    UINT64 fence_value_ = 0;
    UINT64 frequency_ = 0;
    UINT64 ticks_ = 0;
};

} // namespace bench_d3d12
