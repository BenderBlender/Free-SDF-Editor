#include "bench_d3d12.h"

#include <dxgi1_6.h>
#include <d3d12sdklayers.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace bench_d3d12 {

void check(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        char message[180];
        std::snprintf(message, sizeof(message), "%s: HRESULT 0x%08lX", operation, static_cast<unsigned long>(hr));
        throw std::runtime_error(message);
    }
}

ComPtr<ID3D12Device> hardware_device() {
    // Диагностика включается явно: сообщает причину отказа PSO, не меняя
    // защитные лимиты или вычисления обычных аппаратных прогонов.
    wchar_t diagnostic[2]{};
    if (GetEnvironmentVariableW(L"SDF_BENCH_D3D_DEBUG", diagnostic, 2) == 1 && diagnostic[0] == L'1') {
        ComPtr<ID3D12Debug> debug;
        const HRESULT hr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
        if (FAILED(hr)) {
            std::fprintf(stderr, "D3D_DIAGNOSTIC_UNAVAILABLE HRESULT=0x%08lX\n", static_cast<unsigned long>(hr));
            std::fflush(stderr);
            check(hr, "D3D12GetDebugInterface(diagnostic requested)");
        }
        debug->EnableDebugLayer();
    }
    ComPtr<IDXGIFactory6> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr = factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        check(hr, "EnumAdapterByGpuPreference");
        DXGI_ADAPTER_DESC1 desc{};
        check(adapter->GetDesc1(&desc), "GetDesc1");
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        ComPtr<ID3D12Device> device;
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
            std::printf("GPU: %ls\n", desc.Description);
            return device;
        }
    }
    throw std::runtime_error("D3D12 hardware adapter unavailable");
}

void require_double_precision(ID3D12Device* device) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    check(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)),
          "CheckFeatureSupport(double precision)");
    if (!options.DoublePrecisionFloatShaderOps)
        throw std::runtime_error("S2 interval benchmark requires GPU double precision");
}

ComPtr<ID3D12Resource> resource(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
                               D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES props{};
    props.Type = heap;
    props.CreationNodeMask = props.VisibleNodeMask = 1;
    ComPtr<ID3D12Resource> result;
    check(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                          IID_PPV_ARGS(&result)), "CreateCommittedResource");
    return result;
}

ComPtr<ID3D12Resource> buffer(ID3D12Device* device, size_t bytes, D3D12_HEAP_TYPE heap,
                             D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    return resource(device, desc, heap, state);
}

ComPtr<ID3D12RootSignature> create_root_signature(ID3D12Device* device, const D3D12_ROOT_SIGNATURE_DESC& desc) {
    ComPtr<ID3DBlob> blob;
    check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr),
          "D3D12SerializeRootSignature");
    ComPtr<ID3D12RootSignature> root;
    check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)), "CreateRootSignature");
    return root;
}

ComPtr<ID3D12PipelineState> compute_pipeline(ID3D12Device* device, ID3D12RootSignature* root,
                                            std::span<const uint8_t> shader) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root;
    desc.CS = {shader.data(), shader.size()};
    ComPtr<ID3D12PipelineState> pipeline;
    const HRESULT hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline));
    if (FAILED(hr)) {
        ComPtr<ID3D12InfoQueue> messages;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&messages)))) {
            const UINT64 count = messages->GetNumStoredMessagesAllowedByRetrievalFilter();
            for (UINT64 index = count > 12 ? count - 12 : 0; index < count; ++index) {
                SIZE_T bytes = 0;
                if (FAILED(messages->GetMessage(index, nullptr, &bytes)) || bytes == 0 || bytes > 16384) continue;
                std::vector<std::byte> storage(bytes);
                auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
                if (SUCCEEDED(messages->GetMessage(index, message, &bytes)))
                    std::fprintf(stderr, "D3D_DIAGNOSTIC id=%u severity=%u %s\n",
                        unsigned(message->ID), unsigned(message->Severity), message->pDescription);
            }
            std::fflush(stderr);
        }
    }
    check(hr, "CreateComputePipelineState");
    return pipeline;
}

void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    list->ResourceBarrier(1, &barrier);
}

void upload(ID3D12Resource* buffer, const void* data, size_t bytes) {
    void* mapped = nullptr;
    const D3D12_RANGE no_read{0, 0};
    check(buffer->Map(0, &no_read, &mapped), "Map(upload)");
    std::memcpy(mapped, data, bytes);
    buffer->Unmap(0, nullptr);
}

void seed_output(ID3D12Resource* seed, size_t count) {
    void* mapped = nullptr;
    const D3D12_RANGE no_read{0, 0};
    check(seed->Map(0, &no_read, &mapped), "Map(seed)");
    std::fill_n(static_cast<float*>(mapped), count, std::numeric_limits<float>::quiet_NaN());
    seed->Unmap(0, nullptr);
}

GuardedComputeQueue::GuardedComputeQueue(ID3D12Device* device) : device_(device) {
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    check(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
    check(device_->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(&allocator_)), "CreateCommandAllocator");
    check(device_->CreateCommandList(0, queue_desc.Type, allocator_.Get(), nullptr, IID_PPV_ARGS(&list_)),
          "CreateCommandList");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "CreateFence");
    check(queue_->GetTimestampFrequency(&frequency_), "GetTimestampFrequency");
    if (!frequency_) throw std::runtime_error("Invalid GPU clock");
    D3D12_QUERY_HEAP_DESC clock_desc{};
    clock_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    clock_desc.Count = 2;
    check(device_->CreateQueryHeap(&clock_desc, IID_PPV_ARGS(&clock_)), "CreateQueryHeap");
    timestamps_ = buffer(device_, 2 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!event_) throw std::runtime_error("Cannot create GPU fence event");
}

void GuardedComputeQueue::reset() {
    check(allocator_->Reset(), "Reset(allocator)");
    check(list_->Reset(allocator_.Get(), nullptr), "Reset(list)");
}

void GuardedComputeQueue::begin_timing() {
    list_->EndQuery(clock_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
}

void GuardedComputeQueue::end_timing() {
    list_->EndQuery(clock_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
    list_->ResolveQueryData(clock_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, timestamps_.Get(), 0);
}

void GuardedComputeQueue::dispatch(UINT groups) {
    begin_timing();
    list_->Dispatch(groups, 1, 1);
    end_timing();
}

BatchTiming GuardedComputeQueue::submit(BenchGpuBudget& budget) {
    check(list_->Close(), "Close");
    ID3D12CommandList* lists[] = {list_.Get()};
    const auto started = std::chrono::steady_clock::now();
    queue_->ExecuteCommandLists(1, lists);
    check(queue_->Signal(fence_.Get(), ++fence_value_), "Signal");
    check(fence_->SetEventOnCompletion(fence_value_, event_.get()), "SetEventOnCompletion");
    wait_for_bench_fence(event_.get());
    check(device_->GetDeviceRemovedReason(), "GetDeviceRemovedReason");
    void* clock_data = nullptr;
    const D3D12_RANGE clock_range{0, 2 * sizeof(UINT64)};
    const D3D12_RANGE no_write{0, 0};
    check(timestamps_->Map(0, &clock_range, &clock_data), "Map(timestamps)");
    const auto* pair = static_cast<const UINT64*>(clock_data);
    const UINT64 batch_ticks = pair[1] - pair[0];
    timestamps_->Unmap(0, &no_write);
    const double gpu_ms = 1000.0 * double(batch_ticks) / double(frequency_);
    const double wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    const double rest_ms = budget.after_batch(gpu_ms, wall_ms);
    ticks_ += batch_ticks;
    return {gpu_ms, rest_ms};
}

} // namespace bench_d3d12
