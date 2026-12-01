#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <filesystem>

class BenchGpuBudget;

namespace edit_demo {
inline constexpr unsigned frame_width = 1280, frame_height = 720;
inline constexpr int window_width = 1280, window_height = 720;

struct Options {
    unsigned width = frame_width;
    unsigned height = frame_height;
    bool chamfer = false;
};

struct Display {
    ID3D12Device* device;
    ID3D12CommandQueue* queue;
    IDXGISwapChain3* swapchain;
};

LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp);
int run_window(HWND window, Display display, const std::filesystem::path& capture,
               BenchGpuBudget* capture_budget, const Options& options = {});
}
