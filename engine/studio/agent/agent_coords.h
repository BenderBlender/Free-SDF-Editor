#pragma once

#include "../doc/scene_document.h"
#include "../doc/document_compiler.h"
#include "../studio_camera.h"
#include "engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace sdf_studio::agent {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kDegToRad = kPi / 180.0;
inline constexpr double kRadToDeg = 180.0 / kPi;

inline std::array<float, 9> mat3_mul(const std::array<float, 9>& a, const std::array<float, 9>& b) noexcept {
    std::array<float, 9> r{};
    for (int col = 0; col < 3; ++col) {
        for (int row = 0; row < 3; ++row) {
            r[col * 3 + row] = a[0 * 3 + row] * b[col * 3 + 0] +
                               a[1 * 3 + row] * b[col * 3 + 1] +
                               a[2 * 3 + row] * b[col * 3 + 2];
        }
    }
    return r;
}

inline std::array<float, 9> mat3_transpose(const std::array<float, 9>& m) noexcept {
    return {
        m[0], m[3], m[6],
        m[1], m[4], m[7],
        m[2], m[5], m[8],
    };
}

inline std::array<float, 3> mat3_mul_vec(const std::array<float, 9>& m, const std::array<float, 3>& v) noexcept {
    return {
        m[0] * v[0] + m[3] * v[1] + m[6] * v[2],
        m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
        m[2] * v[0] + m[5] * v[1] + m[8] * v[2],
    };
}

// Column-major Y-up <-> Z-up conversions matching DocumentCompiler::compile_document (z2y: (x,y,z)->(x,z,-y))
inline constexpr std::array<float, 9> kZupToYup{1,0,0, 0,0,-1, 0,1,0};
inline constexpr std::array<float, 9> kYupToZup{1,0,0, 0,0,1, 0,-1,0};

inline std::array<float, 3> yup_to_doc_pos(const std::array<float, 3>& p_yup, bool doc_z_up) noexcept {
    return doc_z_up ? mat3_mul_vec(kYupToZup, p_yup) : p_yup;
}

inline std::array<float, 3> doc_to_yup_pos(const std::array<float, 3>& p_doc, bool doc_z_up) noexcept {
    return doc_z_up ? mat3_mul_vec(kZupToYup, p_doc) : p_doc;
}

inline std::array<float, 3> yup_to_doc_extents(const std::array<float, 3>& e_yup, bool doc_z_up) noexcept {
    return doc_z_up ? std::array<float, 3>{e_yup[0], e_yup[2], e_yup[1]} : e_yup;
}

inline std::array<float, 3> doc_to_yup_extents(const std::array<float, 3>& e_doc, bool doc_z_up) noexcept {
    return doc_z_up ? std::array<float, 3>{e_doc[0], e_doc[2], e_doc[1]} : e_doc;
}

// Extrinsic XYZ Euler: R = Rz * Ry * Rx (column-major)
inline std::array<float, 9> euler_deg_to_basis(const std::array<float, 3>& deg, bool mirror_x_det = false) noexcept {
    const double rx = double(deg[0]) * kDegToRad;
    const double ry = double(deg[1]) * kDegToRad;
    const double rz = double(deg[2]) * kDegToRad;
    const double cx = std::cos(rx), sx = std::sin(rx);
    const double cy = std::cos(ry), sy = std::sin(ry);
    const double cz = std::cos(rz), sz = std::sin(rz);
    const double sgn = mirror_x_det ? -1.0 : 1.0;
    return {
        static_cast<float>(cz * cy * sgn),
        static_cast<float>(sz * cy * sgn),
        static_cast<float>(-sy * sgn),
        static_cast<float>(cz * sy * sx - sz * cx),
        static_cast<float>(sz * sy * sx + cz * cx),
        static_cast<float>(cy * sx),
        static_cast<float>(cz * sy * cx + sz * sx),
        static_cast<float>(sz * sy * cx - cz * sx),
        static_cast<float>(cy * cx),
    };
}

inline std::array<float, 3> basis_to_euler_deg(const std::array<float, 9>& r) noexcept {
    const double det =
        double(r[0]) * (double(r[4]) * double(r[8]) - double(r[5]) * double(r[7])) -
        double(r[3]) * (double(r[1]) * double(r[8]) - double(r[2]) * double(r[7])) +
        double(r[6]) * (double(r[1]) * double(r[5]) - double(r[2]) * double(r[4]));
    const double sgn = (det < 0.0) ? -1.0 : 1.0;
    const double c00 = double(r[0]) * sgn;
    const double c01 = double(r[1]) * sgn;
    const double c02 = double(r[2]) * sgn;
    const double sy = std::clamp(-c02, -1.0, 1.0);
    const double ry = std::asin(sy);
    const double cy = std::cos(ry);
    double rx = 0.0, rz = 0.0;
    if (std::abs(cy) > 1e-4) {
        rx = std::atan2(double(r[5]), double(r[8]));
        rz = std::atan2(c01, c00);
    } else {
        rx = std::atan2(-double(r[7]), double(r[4]));
    }
    return {
        static_cast<float>(rx * kRadToDeg),
        static_cast<float>(ry * kRadToDeg),
        static_cast<float>(rz * kRadToDeg),
    };
}

// World Y-up rotation matrix R_w <-> doc rotation matrix R_doc (preserving neutral Z-up upright alignment when R_w = I)
inline std::array<float, 9> yup_rot_to_doc(const std::array<float, 9>& R_yup, bool doc_z_up) noexcept {
    if (!doc_z_up) return R_yup;
    return mat3_mul(mat3_mul(kYupToZup, R_yup), kZupToYup);
}

inline std::array<float, 9> doc_rot_to_yup(const std::array<float, 9>& R_doc, bool doc_z_up) noexcept {
    if (!doc_z_up) return R_doc;
    return mat3_mul(mat3_mul(kZupToYup, R_doc), kYupToZup);
}

inline bool write_rgba_png_file(const std::filesystem::path& path,
                                uint32_t w,
                                uint32_t h,
                                std::span<const uint8_t> rgba,
                                std::string* out_error = nullptr) {
    if (w == 0u || h == 0u || rgba.size() < size_t(w) * h * 4u) {
        if (out_error) *out_error = "Invalid RGBA image buffer";
        return false;
    }
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);

    auto write_be32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(uint8_t((v >> 24) & 0xffu));
        out.push_back(uint8_t((v >> 16) & 0xffu));
        out.push_back(uint8_t((v >> 8) & 0xffu));
        out.push_back(uint8_t(v & 0xffu));
    };
    auto crc32 = [](const uint8_t* p, size_t n) -> uint32_t {
        uint32_t c = 0xffffffffu;
        for (size_t i = 0; i < n; ++i) {
            c ^= p[i];
            for (int b = 0; b < 8; ++b) {
                c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
            }
        }
        return c ^ 0xffffffffu;
    };
    auto add_chunk = [&](std::vector<uint8_t>& out, const char tag[4], const uint8_t* data, size_t n) {
        write_be32(out, uint32_t(n));
        const size_t s = out.size();
        out.insert(out.end(), tag, tag + 4);
        if (n > 0u) out.insert(out.end(), data, data + n);
        write_be32(out, crc32(out.data() + s, 4u + n));
    };

    const size_t raw_row = 1u + size_t(w) * 4u;
    std::vector<uint8_t> raw(raw_row * size_t(h), 0u);
    for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(&raw[size_t(y) * raw_row + 1u], &rgba[size_t(y) * size_t(w) * 4u], size_t(w) * 4u);
    }
    std::vector<uint8_t> z{0x78u, 0x01u};
    uint32_t s1 = 1u, s2 = 0u;
    size_t pos = 0u;
    while (pos < raw.size()) {
        const size_t blk = std::min<size_t>(65535u, raw.size() - pos);
        const bool last = (pos + blk >= raw.size());
        z.push_back(last ? 1u : 0u);
        z.push_back(uint8_t(blk & 0xffu));
        z.push_back(uint8_t((blk >> 8) & 0xffu));
        const uint16_t nlen = static_cast<uint16_t>(~blk);
        z.push_back(uint8_t(nlen & 0xffu));
        z.push_back(uint8_t((nlen >> 8) & 0xffu));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + blk);
        for (size_t i = 0; i < blk; ++i) {
            s1 = (s1 + raw[pos + i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        pos += blk;
    }
    write_be32(z, (s2 << 16) | s1);

    std::vector<uint8_t> png{0x89u, 'P', 'N', 'G', 0x0du, 0x0au, 0x1au, 0x0au};
    std::vector<uint8_t> ihdr;
    write_be32(ihdr, w);
    write_be32(ihdr, h);
    ihdr.insert(ihdr.end(), {8u, 6u, 0u, 0u, 0u});
    add_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    add_chunk(png, "IDAT", z.data(), z.size());
    add_chunk(png, "IEND", nullptr, 0u);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        if (out_error) *out_error = "Cannot open file for writing: " + path.string();
        return false;
    }
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

} // namespace sdf_studio::agent
