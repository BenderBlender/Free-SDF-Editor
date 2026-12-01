#include "render_extras.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace sdf_engine {

namespace {

inline void rgbe_to_rgb32f(uint8_t r, uint8_t g, uint8_t b, uint8_t e, float out[4]) noexcept {
    if (e == 0u) {
        out[0] = out[1] = out[2] = 0.0f;
        out[3] = 1.0f;
        return;
    }
    const float f = std::ldexp(1.0f, static_cast<int>(e) - (128 + 8));
    out[0] = (static_cast<float>(r) + 0.5f) * f;
    out[1] = (static_cast<float>(g) + 0.5f) * f;
    out[2] = (static_cast<float>(b) + 0.5f) * f;
    out[3] = 1.0f;
}

std::filesystem::path exe_directory() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0u || len >= MAX_PATH) return {};
    return std::filesystem::path(buf).parent_path();
}

} // namespace

bool load_radiance_hdr(const std::filesystem::path& path,
                       uint32_t& out_width,
                       uint32_t& out_height,
                       std::vector<float>& out_rgba32f,
                       std::string* out_error) {
    out_width = 0u;
    out_height = 0u;
    out_rgba32f.clear();

    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (out_error) *out_error = "Failed to open HDR file: " + path.string();
        return false;
    }

    std::string line;
    bool header_ok = false;
    bool format_ok = false;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("#?", 0) == 0) header_ok = true;
        else if (line.rfind("FORMAT=32-bit_rle_rgbe", 0) == 0 ||
                 line.rfind("FORMAT=32-bit_rle_xyze", 0) == 0) {
            format_ok = true;
        }
        if (line.empty()) break;
    }
    if (!header_ok && !format_ok) {
        if (out_error) *out_error = "Not a valid Radiance RGBE .hdr header: " + path.string();
        return false;
    }

    std::string res_line;
    if (!std::getline(f, res_line)) {
        if (out_error) *out_error = "Missing HDR resolution line";
        return false;
    }
    if (!res_line.empty() && res_line.back() == '\r') res_line.pop_back();

    int w = 0, h = 0;
    bool flip_y = false;
    if (std::sscanf(res_line.c_str(), "-Y %d +X %d", &h, &w) == 2) {
        flip_y = false;
    } else if (std::sscanf(res_line.c_str(), "+Y %d +X %d", &h, &w) == 2) {
        flip_y = true;
    } else {
        if (out_error) *out_error = "Unsupported HDR orientation: " + res_line;
        return false;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 8192) {
        if (out_error) *out_error = "Invalid HDR dimensions";
        return false;
    }

    out_width = static_cast<uint32_t>(w);
    out_height = static_cast<uint32_t>(h);
    out_rgba32f.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0.0f);
    std::vector<uint8_t> scanline(static_cast<size_t>(w) * 4u, 0u);

    for (int y = 0; y < h; ++y) {
        uint8_t hdr4[4]{};
        if (!f.read(reinterpret_cast<char*>(hdr4), 4)) {
            if (out_error) *out_error = "Unexpected EOF reading HDR scanline";
            return false;
        }
        const bool new_rle = (hdr4[0] == 2u && hdr4[1] == 2u && ((hdr4[2] & 0x80u) == 0u) &&
                              (((static_cast<int>(hdr4[2]) << 8) | hdr4[3]) == w));
        if (!new_rle || w < 8 || w > 32767) {
            // Flat uncompressed RGBE scanline
            scanline[0] = hdr4[0];
            scanline[w] = hdr4[1];
            scanline[2 * w] = hdr4[2];
            scanline[3 * w] = hdr4[3];
            for (int x = 1; x < w; ++x) {
                uint8_t px[4]{};
                if (!f.read(reinterpret_cast<char*>(px), 4)) {
                    if (out_error) *out_error = "Unexpected EOF in uncompressed HDR pixels";
                    return false;
                }
                scanline[x] = px[0];
                scanline[w + x] = px[1];
                scanline[2 * w + x] = px[2];
                scanline[3 * w + x] = px[3];
            }
        } else {
            for (int ch = 0; ch < 4; ++ch) {
                int x = 0;
                while (x < w) {
                    uint8_t code = 0u;
                    if (!f.read(reinterpret_cast<char*>(&code), 1)) {
                        if (out_error) *out_error = "Unexpected EOF in RLE stream";
                        return false;
                    }
                    if (code > 128u) {
                        const int count = static_cast<int>(code) - 128;
                        uint8_t val = 0u;
                        if (!f.read(reinterpret_cast<char*>(&val), 1) || x + count > w) {
                            if (out_error) *out_error = "Invalid RLE run in HDR";
                            return false;
                        }
                        std::memset(&scanline[static_cast<size_t>(ch) * w + x], val, static_cast<size_t>(count));
                        x += count;
                    } else {
                        const int count = static_cast<int>(code);
                        if (count == 0 || x + count > w ||
                            !f.read(reinterpret_cast<char*>(&scanline[static_cast<size_t>(ch) * w + x]), count)) {
                            if (out_error) *out_error = "Invalid literal run in HDR";
                            return false;
                        }
                        x += count;
                    }
                }
            }
        }

        const int dst_y = flip_y ? (h - 1 - y) : y;
        float* row = out_rgba32f.data() + static_cast<size_t>(dst_y) * static_cast<size_t>(w) * 4u;
        for (int x = 0; x < w; ++x) {
            rgbe_to_rgb32f(scanline[x], scanline[w + x], scanline[2 * w + x], scanline[3 * w + x], row + x * 4);
        }
    }
    return true;
}

OidnDenoiser::OidnDenoiser() = default;

OidnDenoiser::~OidnDenoiser() {
    std::lock_guard<std::mutex> lk(mutex_);
    if (device_ && fn_release_device_) {
        fn_release_device_(device_);
        device_ = nullptr;
    }
    if (mod_oidn_) { FreeLibrary(reinterpret_cast<HMODULE>(mod_oidn_)); mod_oidn_ = nullptr; }
    if (mod_tbb_) { FreeLibrary(reinterpret_cast<HMODULE>(mod_tbb_)); mod_tbb_ = nullptr; }
    if (mod_tbbmalloc_) { FreeLibrary(reinterpret_cast<HMODULE>(mod_tbbmalloc_)); mod_tbbmalloc_ = nullptr; }
}

bool OidnDenoiser::try_load_from_dir(const std::filesystem::path& dir, std::string* out_err) {
    const auto oidn_p = dir / "OpenImageDenoise.dll";
    if (!std::filesystem::exists(oidn_p)) return false;

    const DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    const auto tbbm_p = dir / "tbbmalloc.dll";
    if (std::filesystem::exists(tbbm_p)) {
        mod_tbbmalloc_ = LoadLibraryExW(tbbm_p.c_str(), nullptr, flags);
    }
    const auto tbb_p = dir / "tbb.dll";
    if (std::filesystem::exists(tbb_p)) {
        mod_tbb_ = LoadLibraryExW(tbb_p.c_str(), nullptr, flags);
    }
    HMODULE h_oidn = LoadLibraryExW(oidn_p.c_str(), nullptr, flags);
    if (!h_oidn) {
        if (out_err) *out_err = "LoadLibraryExW(OpenImageDenoise.dll) failed err=" + std::to_string(GetLastError());
        return false;
    }
    mod_oidn_ = h_oidn;

    auto gp = [&](const char* name) -> FARPROC { return GetProcAddress(h_oidn, name); };
    fn_new_device_ = reinterpret_cast<FnNewDevice>(gp("oidnNewDevice"));
    fn_commit_device_ = reinterpret_cast<FnCommitDevice>(gp("oidnCommitDevice"));
    fn_release_device_ = reinterpret_cast<FnReleaseDevice>(gp("oidnReleaseDevice"));
    fn_get_device_error_ = reinterpret_cast<FnGetDeviceError>(gp("oidnGetDeviceError"));
    fn_new_filter_ = reinterpret_cast<FnNewFilter>(gp("oidnNewFilter"));
    fn_set_shared_img_ = reinterpret_cast<FnSetSharedImg>(gp("oidnSetSharedFilterImage"));
    fn_set_filter_1b_ = reinterpret_cast<FnSetFilter1b>(gp("oidnSetFilter1b"));
    fn_commit_filter_ = reinterpret_cast<FnCommitFilter>(gp("oidnCommitFilter"));
    fn_execute_filter_ = reinterpret_cast<FnExecuteFilter>(gp("oidnExecuteFilter"));
    fn_release_filter_ = reinterpret_cast<FnReleaseFilter>(gp("oidnReleaseFilter"));

    if (!fn_new_device_ || !fn_commit_device_ || !fn_new_filter_ || !fn_set_shared_img_ ||
        !fn_commit_filter_ || !fn_execute_filter_ || !fn_release_filter_ || !fn_release_device_) {
        if (out_err) *out_err = "Missing OIDN 1.x C exports in " + oidn_p.string();
        FreeLibrary(h_oidn);
        mod_oidn_ = nullptr;
        return false;
    }

    device_ = fn_new_device_(0); // OIDN_DEVICE_TYPE_DEFAULT (CPU AVX/SSE)
    if (!device_) {
        if (out_err) *out_err = "oidnNewDevice returned null";
        FreeLibrary(h_oidn);
        mod_oidn_ = nullptr;
        return false;
    }
    fn_commit_device_(device_);
    status_ = "Intel OIDN 1.x loaded (" + dir.filename().string() + ")";
    return true;
}

bool OidnDenoiser::ensure_loaded(std::string* out_info) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (attempted_load_) {
        if (out_info) *out_info = status_;
        return loaded_ok_;
    }
    attempted_load_ = true;

    std::vector<std::filesystem::path> candidates;
    const auto ed = exe_directory();
    if (!ed.empty()) {
        candidates.push_back(ed);
        candidates.push_back(ed.parent_path());
    }
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    const std::filesystem::path rel_magic = "Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo";
    if (!cwd.empty()) {
        candidates.push_back(cwd / rel_magic);
        candidates.push_back(cwd.parent_path() / rel_magic);
        candidates.push_back(cwd.parent_path().parent_path() / rel_magic);
    }
    candidates.push_back(std::filesystem::path("M:/Neyrosety/Conept-Art-3D-Modeler") / rel_magic);

    std::string last_err;
    for (const auto& dir : candidates) {
        if (dir.empty()) continue;
        if (try_load_from_dir(dir, &last_err)) {
            loaded_ok_ = true;
            if (out_info) *out_info = status_;
            return true;
        }
    }

    status_ = last_err.empty() ? "OpenImageDenoise.dll not found (using GPU Bilateral)" : last_err;
    if (out_info) *out_info = status_;
    return false;
}

bool OidnDenoiser::denoise_rgb32f(uint32_t width,
                                  uint32_t height,
                                  std::span<const float> color_rgb32f,
                                  std::span<const float> albedo_rgb32f,
                                  std::span<const float> normal_rgb32f,
                                  std::vector<float>& out_rgb32f,
                                  std::string* out_error) {
    if (!ensure_loaded(out_error)) return false;
    const size_t n3 = static_cast<size_t>(width) * static_cast<size_t>(height) * 3u;
    if (width == 0u || height == 0u || color_rgb32f.size() < n3) {
        if (out_error) *out_error = "Invalid OIDN input dimensions";
        return false;
    }

    std::lock_guard<std::mutex> lk(mutex_);
    if (!loaded_ok_ || !device_) return false;

    std::vector<float> color_copy(color_rgb32f.begin(), color_rgb32f.begin() + static_cast<ptrdiff_t>(n3));
    std::vector<float> albedo_copy;
    std::vector<float> normal_copy;
    out_rgb32f.assign(n3, 0.0f);

    void* flt = fn_new_filter_(device_, "RT");
    if (!flt) {
        if (out_error) *out_error = "oidnNewFilter(RT) failed";
        return false;
    }

    constexpr int kOidnFormatFloat3 = 3; // OIDN_FORMAT_FLOAT3
    fn_set_shared_img_(flt, "color", color_copy.data(), kOidnFormatFloat3, width, height, 0, 0, 0);
    if (albedo_rgb32f.size() >= n3) {
        albedo_copy.assign(albedo_rgb32f.begin(), albedo_rgb32f.begin() + static_cast<ptrdiff_t>(n3));
        fn_set_shared_img_(flt, "albedo", albedo_copy.data(), kOidnFormatFloat3, width, height, 0, 0, 0);
    }
    if (normal_rgb32f.size() >= n3) {
        normal_copy.assign(normal_rgb32f.begin(), normal_rgb32f.begin() + static_cast<ptrdiff_t>(n3));
        fn_set_shared_img_(flt, "normal", normal_copy.data(), kOidnFormatFloat3, width, height, 0, 0, 0);
    }
    fn_set_shared_img_(flt, "output", out_rgb32f.data(), kOidnFormatFloat3, width, height, 0, 0, 0);
    if (fn_set_filter_1b_) {
        fn_set_filter_1b_(flt, "hdr", true);
    }
    fn_commit_filter_(flt);
    fn_execute_filter_(flt);

    bool ok = true;
    if (fn_get_device_error_) {
        const char* emsg = nullptr;
        const int err_code = fn_get_device_error_(device_, &emsg);
        if (err_code != 0) {
            ok = false;
            if (out_error) *out_error = emsg ? emsg : "OIDN execution error";
        }
    }
    fn_release_filter_(flt);
    return ok;
}

} // namespace sdf_engine
