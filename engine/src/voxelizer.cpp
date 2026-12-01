// voxelizer.cpp — GPU voxelizer (S3)

#include "sdf_engine/voxelizer.h"
#include <d3d12.h>
#include <cstdio>

namespace sdf_engine {

struct Voxelizer::VoxelizerImpl {
    ID3D12Device* device = nullptr;
    ID3D12RootSignature* root_signature = nullptr;
    ID3D12PipelineState* brick_fill_pso = nullptr;
};

Voxelizer::Voxelizer() : impl_(new VoxelizerImpl()) {}
Voxelizer::~Voxelizer() = default;

bool Voxelizer::init(ID3D12Device* device) {
    impl_->device = device;

    // Root signature: [0] = constants (volume_min, volume_max, level), [1] = UAV table (hash_table, brick_data, lru_counter)
    D3D12_ROOT_PARAMETER root_params[2] = {};
    root_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    root_params[0].Constants.ShaderRegister = 0; // b0
    root_params[0].Constants.Num32BitValues = 8; // float3 + float3 + uint + padding = 8 DWORDs
    root_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_DESCRIPTOR_RANGE uav_range = {};
    uav_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uav_range.NumDescriptors = 3;
    uav_range.BaseShaderRegister = 0; // u0-u2
    uav_range.OffsetInDescriptorsFromTableStart = 0;

    root_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    root_params[1].DescriptorTable.NumDescriptorRanges = 1;
    root_params[1].DescriptorTable.pDescriptorRanges = &uav_range;
    root_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC root_sig_desc = {};
    root_sig_desc.NumParameters = 2;
    root_sig_desc.pParameters = root_params;
    root_sig_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ID3DBlob* signature_blob = nullptr;
    ID3DBlob* error_blob = nullptr;
    HRESULT hr = D3D12SerializeRootSignature(&root_sig_desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature_blob, &error_blob);
    if (FAILED(hr)) {
        if (error_blob) {
            printf("[Voxelizer] Root signature serialization failed: %s\n", (const char*)error_blob->GetBufferPointer());
            error_blob->Release();
        }
        return false;
    }

    hr = device->CreateRootSignature(0, signature_blob->GetBufferPointer(), signature_blob->GetBufferSize(),
                                      IID_PPV_ARGS(&impl_->root_signature));
    signature_blob->Release();
    if (FAILED(hr)) {
        printf("[Voxelizer] Failed to create root signature: 0x%08X\n", hr);
        return false;
    }

    // Load brick_fill.cso (relative to exe in build/Debug/)
    FILE* f = fopen("../../shaders/brick_fill.cso", "rb");
    if (!f) {
        printf("[Voxelizer] Failed to open brick_fill.cso\n");
        return false;
    }
    fseek(f, 0, SEEK_END);
    size_t shader_size = ftell(f);
    fseek(f, 0, SEEK_SET);
    void* shader_bytecode = malloc(shader_size);
    fread(shader_bytecode, 1, shader_size, f);
    fclose(f);

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = impl_->root_signature;
    pso_desc.CS.pShaderBytecode = shader_bytecode;
    pso_desc.CS.BytecodeLength = shader_size;

    hr = device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&impl_->brick_fill_pso));
    free(shader_bytecode);
    if (FAILED(hr)) {
        printf("[Voxelizer] Failed to create brick_fill PSO: 0x%08X\n", hr);
        return false;
    }

    printf("[Voxelizer] Initialized\n");
    return true;
}

void Voxelizer::voxelize(ID3D12GraphicsCommandList* cmd_list,
                         const BrickCacheResources& cache_resources,
                         const float3& volume_min,
                         const float3& volume_max,
                         uint32_t level) {
    cmd_list->SetComputeRootSignature(impl_->root_signature);
    cmd_list->SetPipelineState(impl_->brick_fill_pso);

    // Set constants
    float constants[8] = {
        volume_min.x, volume_min.y, volume_min.z, 0.0f,
        volume_max.x, volume_max.y, volume_max.z,
        static_cast<float>(level)
    };
    cmd_list->SetComputeRoot32BitConstants(0, 8, constants, 0);

    // Set UAV table
    ID3D12DescriptorHeap* heaps[] = { cache_resources.uav_heap };
    cmd_list->SetDescriptorHeaps(1, heaps);
    cmd_list->SetComputeRootDescriptorTable(1, cache_resources.uav_heap->GetGPUDescriptorHandleForHeapStart());

    // Dispatch (8x8x8 bricks covering volume)
    float volume_size = volume_max.x - volume_min.x; // Assume cube
    float brick_size = 0.5f * (1 << level); // Level spacing (0.5mm base)
    uint32_t bricks_per_axis = static_cast<uint32_t>(volume_size / brick_size) + 1;
    cmd_list->Dispatch((bricks_per_axis + 7) / 8, (bricks_per_axis + 7) / 8, (bricks_per_axis + 7) / 8);
}

void Voxelizer::shutdown() {
    if (impl_->brick_fill_pso) impl_->brick_fill_pso->Release();
    if (impl_->root_signature) impl_->root_signature->Release();
}

} // namespace sdf_engine
