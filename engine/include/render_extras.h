#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace sdf_engine {

// Pure C++ Radiance .hdr (RGBE, RLE & uncompressed) -> linear RGBA32F equirectangular loader.
bool load_radiance_hdr(const std::filesystem::path& path,
                       uint32_t& out_width,
                       uint32_t& out_height,
                       std::vector<float>& out_rgba32f,
                       std::string* out_error = nullptr);

// Dynamic runtime wrapper for Intel OpenImageDenoise 1.x (OpenImageDenoise.dll + sibling tbb.dll / tbbmalloc.dll).
// Never links statically and never touches C:; falls back gracefully when DLL is absent.
class OidnDenoiser {
public:
    OidnDenoiser();
    ~OidnDenoiser();

    OidnDenoiser(const OidnDenoiser&) = delete;
    OidnDenoiser& operator=(const OidnDenoiser&) = delete;

    bool ensure_loaded(std::string* out_info = nullptr);
    bool is_available() const noexcept { return loaded_ok_; }
    const std::string& status_text() const noexcept { return status_; }

    // Runs 1.x RT filter with optional HDR albedo and normal auxiliary buffers.
    // Input/output buffers use tightly packed RGB32F (3 floats/pixel), matching oidnSetSharedFilterImage format=3.
    bool denoise_rgb32f(uint32_t width,
                        uint32_t height,
                        std::span<const float> color_rgb32f,
                        std::span<const float> albedo_rgb32f,
                        std::span<const float> normal_rgb32f,
                        std::vector<float>& out_rgb32f,
                        std::string* out_error = nullptr);

private:
    bool try_load_from_dir(const std::filesystem::path& dir, std::string* out_err);

    mutable std::mutex mutex_;
    bool attempted_load_ = false;
    bool loaded_ok_ = false;
    void* mod_tbbmalloc_ = nullptr;
    void* mod_tbb_ = nullptr;
    void* mod_oidn_ = nullptr;
    void* device_ = nullptr;
    std::string status_ = "OIDN not loaded";

    using FnNewDevice = void* (*)(int);
    using FnCommitDevice = void (*)(void*);
    using FnReleaseDevice = void (*)(void*);
    using FnGetDeviceError = int (*)(void*, const char**);
    using FnNewFilter = void* (*)(void*, const char*);
    using FnSetSharedImg = void (*)(void*, const char*, void*, int, size_t, size_t, size_t, size_t, size_t);
    using FnSetFilter1b = void (*)(void*, const char*, bool);
    using FnCommitFilter = void (*)(void*);
    using FnExecuteFilter = void (*)(void*);
    using FnReleaseFilter = void (*)(void*);

    FnNewDevice fn_new_device_ = nullptr;
    FnCommitDevice fn_commit_device_ = nullptr;
    FnReleaseDevice fn_release_device_ = nullptr;
    FnGetDeviceError fn_get_device_error_ = nullptr;
    FnNewFilter fn_new_filter_ = nullptr;
    FnSetSharedImg fn_set_shared_img_ = nullptr;
    FnSetFilter1b fn_set_filter_1b_ = nullptr;
    FnCommitFilter fn_commit_filter_ = nullptr;
    FnExecuteFilter fn_execute_filter_ = nullptr;
    FnReleaseFilter fn_release_filter_ = nullptr;
};

} // namespace sdf_engine
