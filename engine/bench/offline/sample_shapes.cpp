#include "sdf_cpu_api.h"
#include "sdf_bounds.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>

namespace {
constexpr int side = 97;
constexpr float step_mm = 0.25f;

float coordinate(int i) {
    return (i - side / 2) * step_mm;
}

struct CatalogShape {
    const char* file;
    sdf_engine::PrimitiveType type;
    std::array<float, 8> params;
    sdf::Vec3 offset;
};

const std::array<CatalogShape, 14> catalog_shapes = {{
    {"box", sdf_engine::PrimitiveType::Box, {8, 6, 4}, sdf::Vec3(0, 0, 0)},
    {"rounded_box", sdf_engine::PrimitiveType::RoundedBox, {8, 6, 4, 0.8f}, sdf::Vec3(0, 0, 0)},
    {"cylinder", sdf_engine::PrimitiveType::Cylinder, {3, 8}, sdf::Vec3(0, 0, 0)},
    {"rounded_cylinder", sdf_engine::PrimitiveType::RoundedCylinder, {3, 8, 0.7f}, sdf::Vec3(0, 0, 0)},
    {"cone", sdf_engine::PrimitiveType::Cone, {3, 8}, sdf::Vec3(0, 4, 0)},
    {"rounded_cone", sdf_engine::PrimitiveType::RoundedCone, {3, 1.5f, 8, 0.6f}, sdf::Vec3(0, 0, 0)},
    {"capsule", sdf_engine::PrimitiveType::Capsule, {0, -2.5f, 0, 0, 2.5f, 0, 2}, sdf::Vec3(0, 0, 0)},
    {"round_cone", sdf_engine::PrimitiveType::RoundCone, {0, -3, 0, 0, 3, 0, 3, 1.5f}, sdf::Vec3(0, 0, 0)},
    {"torus", sdf_engine::PrimitiveType::Torus, {3.5f, 1}, sdf::Vec3(0, 0, 0)},
    {"link", sdf_engine::PrimitiveType::Link, {2, 3, 0.8f}, sdf::Vec3(0, 0, 0)},
    {"hex_prism", sdf_engine::PrimitiveType::HexPrism, {4, 8}, sdf::Vec3(0, 0, 0)},
    {"coin", sdf_engine::PrimitiveType::Coin, {4, 2}, sdf::Vec3(0, 0, 0)},
    {"stretched_cylinder", sdf_engine::PrimitiveType::StretchedCylinder, {8, 2.5f, 4}, sdf::Vec3(0, 0, 0)},
    {"bicapsule", sdf_engine::PrimitiveType::Bicapsule, {3, 2, 4}, sdf::Vec3(0, 0, 2)},
}};

template <class Field>
void write_volume(const std::filesystem::path& path, Field field) {
    std::ofstream output;
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output.open(path, std::ios::binary);
    // Срез z=0 совпадает с узлами поля. X меняется быстрее Y и Z.
    std::array<float, side> row;
    for (int z = 0; z < side; ++z) {
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                row[x] = field(sdf::Vec3(coordinate(x), coordinate(y), coordinate(z)));
            }
            output.write(reinterpret_cast<const char*>(row.data()), sizeof(row));
        }
    }
    output.close();
}

template <class Field>
void write_xy_section(const std::filesystem::path& path, const Field& field) {
    std::ofstream output;
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output.open(path, std::ios::binary);
    // Как в объёмном файле, X меняется быстрее Y.
    std::array<float, side> row;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            row[x] = field(sdf::Vec3(coordinate(x), coordinate(y), 0));
        }
        output.write(reinterpret_cast<const char*>(row.data()), sizeof(row));
    }
    output.close();
}

void write_operations(const std::filesystem::path& folder) {
    using sdf_engine::BlendMode;
    using sdf_engine::Operation;
    constexpr float radius_mm = 5;
    constexpr float blend_mm = 3;
    const sdf::Vec3 center_offset(2.5f, 0, 0);
    const auto sphere_a = [&](sdf::Vec3 p) { return sdf::sphere(p + center_offset, radius_mm); };
    const auto sphere_b = [&](sdf::Vec3 p) { return sdf::sphere(p - center_offset, radius_mm); };
    write_xy_section(folder / "sphere_a.f32", sphere_a);
    write_xy_section(folder / "sphere_b.f32", sphere_b);

    struct NamedOperation {
        const char* name;
        Operation operation;
    };
    constexpr std::array<NamedOperation, 4> operations = {{
        {"union", Operation::Union},
        {"difference", Operation::Difference},
        {"intersect", Operation::Intersect},
        {"inset", Operation::Inset},
    }};
    struct NamedBlend {
        const char* suffix;
        BlendMode mode;
    };
    constexpr std::array<NamedBlend, 4> blends = {{
        {"hard", BlendMode::None},
        {"smooth", BlendMode::Smooth},
        {"chamfer", BlendMode::Chamfer},
        {"inverted_round", BlendMode::InvertedRound},
    }};
    for (const auto& [name, operation] : operations) {
        for (const auto& [suffix, mode] : blends) {
            write_xy_section(folder / (std::string(name) + "_" + suffix + ".f32"), [&](sdf::Vec3 p) {
                return sdf::apply_operation(operation, mode, sphere_a(p), sphere_b(p), blend_mm);
            });
        }
    }
}

void write_transforms(const std::filesystem::path& folder) {
    constexpr std::array<float, 8> params = {8, 4, 5, 0.5f};
    constexpr float half_angle_rad = 3.14159265358979323846f / 8;
    const sdf::Vec3 moved_center(2, 1, 0);
    const hlslpp::float4 rotation(0, 0, std::sin(half_angle_rad), std::cos(half_angle_rad));
    const auto write_shape = [&](const char* file, sdf::Vec3 center, hlslpp::float4 orientation, float scale) {
        const auto transform = sdf::make_transform(center, orientation, scale);
        write_xy_section(folder / file, [&](sdf::Vec3 p) {
            return sdf::eval_primitive_world(sdf_engine::PrimitiveType::RoundedBox, p, transform, params.data());
        });
    };
    write_shape("original.f32", sdf::Vec3(0, 0, 0), hlslpp::float4(0, 0, 0, 1), 1.0f);
    write_shape("rotated.f32", moved_center, rotation, 1.0f);
    write_shape("scaled.f32", moved_center, rotation, 1.5f);
}

void write_bounds(const std::filesystem::path& folder) {
    using sdf_engine::PrimitiveType;
    const auto write_shape = [&](const char* name, PrimitiveType type, sdf::Vec3 center,
                                 hlslpp::float4 rotation, const std::array<float, 8>& params) {
        const auto transform = sdf::make_transform(center, rotation, 1.0f);
        const std::string stem(name);
        write_xy_section(folder / (stem + ".f32"), [&](sdf::Vec3 p) {
            return sdf::eval_primitive_world(type, p, transform, params.data());
        });
        const auto bounds = sdf::primitive_bounds(type, transform, params.data());
        std::ofstream output;
        output.exceptions(std::ios::badbit | std::ios::failbit);
        output.open(folder / (stem + ".aabb"));
        output << std::setprecision(std::numeric_limits<float>::max_digits10)
               << bounds.lower[0] << ' ' << bounds.lower[1] << ' ' << bounds.lower[2] << '\n'
               << bounds.upper[0] << ' ' << bounds.upper[1] << ' ' << bounds.upper[2] << '\n';
        output.close();
    };
    const float diagonal = std::sqrt(0.5f);
    constexpr float eighth_turn_half_angle = 3.14159265358979323846f / 8;
    write_shape("cone", PrimitiveType::Cone, sdf::Vec3(0, 0, 0),
                hlslpp::float4(0, 0, 0, 1), {3, 6});
    write_shape("bicapsule", PrimitiveType::Bicapsule, sdf::Vec3(-2, 0, 0),
                hlslpp::float4(0, diagonal, 0, diagonal), {3, 1.5f, 5});
    write_shape("rounded_box", PrimitiveType::RoundedBox, sdf::Vec3(1, -1, 0),
                hlslpp::float4(0, 0, std::sin(eighth_turn_half_angle), std::cos(eighth_turn_half_angle)),
                {8, 4, 5, 0.5f});
}
}

int main(int argc, char** argv) {
    const std::string mode = argc == 3 ? argv[2] : "";
    if (argc < 2 || argc > 3 ||
        (argc == 3 && mode != "--catalog" && mode != "--operations" && mode != "--transform" &&
         mode != "--bounds")) {
        std::cerr << "Usage: sdf_sample_shapes <output-directory> [--catalog | --operations | --transform | --bounds]\n";
        return 1;
    }
    try {
        const std::filesystem::path folder(argv[1]);
        std::filesystem::create_directories(folder);
        if (mode == "--bounds") {
            const auto bounds_dir = folder / "bounds";
            std::filesystem::create_directories(bounds_dir);
            write_bounds(bounds_dir);
            return 0;
        }
        if (mode == "--transform") {
            const auto transform_dir = folder / "transform";
            std::filesystem::create_directories(transform_dir);
            write_transforms(transform_dir);
            return 0;
        }
        if (mode == "--operations") {
            const auto operations_dir = folder / "operations";
            std::filesystem::create_directories(operations_dir);
            write_operations(operations_dir);
            return 0;
        }
        if (mode == "--catalog") {
            const auto catalog_dir = folder / "catalog";
            std::filesystem::create_directories(catalog_dir);
            for (const auto& shape : catalog_shapes) {
                write_volume(catalog_dir / (std::string(shape.file) + ".f32"), [&shape](sdf::Vec3 p) {
                    return sdf::eval_primitive(shape.type, p + shape.offset, shape.params.data());
                });
            }
            return 0;
        }
        write_volume(folder / "link.f32", [](sdf::Vec3 p) { return sdf::link(p, 4, 3, 1); });
        write_volume(folder / "hex.f32", [](sdf::Vec3 p) { return sdf::hex_prism_z(p, 6, 4); });
        write_volume(folder / "coin.f32", [](sdf::Vec3 p) { return sdf::coin_z(p, 6, 1.5f); });
        write_volume(folder / "stretched.f32", [](sdf::Vec3 p) {
            return sdf::stretched_cylinder_z(p, 7, 3, 2.5f);
        });
        write_volume(folder / "frustum.f32", [](sdf::Vec3 p) {
            return sdf::rounded_frustum_z(p, 4.5f, 6, 2.5f, 1.0f);
        });
        write_volume(folder / "bicapsule.f32", [](sdf::Vec3 p) {
            return sdf::bicapsule_z(p + sdf::Vec3(0, 0, 3), 4, 2, 6);
        });
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
