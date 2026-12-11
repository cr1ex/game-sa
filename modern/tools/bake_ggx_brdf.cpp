// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/ggx_constants.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <string>
#include <system_error>

namespace
{
constexpr std::size_t extent = GAME_SA_BRDF_LUT_SIZE;
constexpr std::size_t sample_count = 2'048;
using LutBytes = std::array<std::uint8_t, extent * extent * 4>;

struct DiskSample
{
    double x;
    double y;
    double edge_y;
};

double radical_inverse(std::size_t index)
{
    double result = 0;
    for (double weight = 0.5; index != 0; weight *= 0.5, index >>= 1)
        result += static_cast<double>(index & 1) * weight;
    return result;
}

std::array<DiskSample, sample_count> make_disk_samples()
{
    std::array<DiskSample, sample_count> samples{};
    for (std::size_t index = 0; index < samples.size(); ++index)
    {
        const double radius = std::sqrt((index + 0.5) / samples.size());
        const double phi = 2 * std::numbers::pi * radical_inverse(index);
        const double x = radius * std::cos(phi);
        samples[index] = {x, radius * std::sin(phi), std::sqrt(1 - x * x)};
    }
    return samples;
}

double smith_root(double cosine, double alpha_squared)
{
    return std::sqrt(cosine * cosine * (1 - alpha_squared) + alpha_squared);
}

std::array<double, 2> integrate(double n_dot_v, double alpha, const std::array<DiskSample, sample_count>& samples)
{
    const double v_x = std::sqrt(1 - n_dot_v * n_dot_v);
    const double alpha_squared = alpha * alpha;
    const double view_root = smith_root(n_dot_v, alpha_squared);
    const double stretched_x = alpha * v_x / view_root;
    const double stretched_z = n_dot_v / view_root;
    const double disk_blend = 0.5 * (1 + stretched_z);

    double scale = 0;
    double bias = 0;
    // Heitz (2018) visible-normal sampling for an isotropic lobe with the view in the xz plane.
    for (const auto& disk : samples)
    {
        const double y = std::lerp(disk.edge_y, disk.y, disk_blend);
        const double z = std::sqrt(std::max(0.0, 1 - disk.x * disk.x - y * y));
        const double half_x = alpha * (z * stretched_x - y * stretched_z);
        const double half_y = alpha * disk.x;
        const double half_z = std::max(0.0, z * stretched_z + y * stretched_x);
        const double inverse_length = 1 / std::sqrt(half_x * half_x + half_y * half_y + half_z * half_z);
        const double v_dot_h = (v_x * half_x + n_dot_v * half_z) * inverse_length;
        const double n_dot_l = 2 * v_dot_h * (half_z * inverse_length) - n_dot_v;
        if (n_dot_l <= 0)
            continue;

        // The visible-normal PDF cancels the GGX distribution and leaves G2 / G1(V).
        const double light_root = smith_root(n_dot_l, alpha_squared);
        const double weight = n_dot_l * (n_dot_v + view_root) / (n_dot_l * view_root + n_dot_v * light_root);
        const double one_minus_cosine = std::clamp(1 - v_dot_h, 0.0, 1.0);
        const double square = one_minus_cosine * one_minus_cosine;
        const double fresnel = square * square * one_minus_cosine;
        scale += (1 - fresnel) * weight;
        bias += fresnel * weight;
    }
    return {scale / samples.size(), bias / samples.size()};
}

std::uint16_t encode_binary16(double value)
{
    // Both channels are nonnegative and at most one, including subnormal values near zero.
    if (value < 0x1p-14)
        return static_cast<std::uint16_t>(std::lround(value * 0x1p24));
    int exponent;
    const double fraction = std::frexp(value, &exponent);
    const long mantissa = std::lround((2 * fraction - 1) * 1024);
    return static_cast<std::uint16_t>((exponent + 14) * 1024 + mantissa);
}

LutBytes bake_lut()
{
    const auto samples = make_disk_samples();
    LutBytes bytes{};
    for (std::size_t row = 0; row < extent; ++row)
    {
        const double roughness = (row + 0.5) / extent;
        const double alpha = std::max(roughness * roughness, GAME_SA_GGX_MIN_ALPHA);
        for (std::size_t column = 0; column < extent; ++column)
        {
            const double n_dot_v = (column + 0.5) / extent;
            const auto coefficients = integrate(n_dot_v, alpha, samples);
            for (std::size_t channel = 0; channel < coefficients.size(); ++channel)
            {
                const auto half = encode_binary16(coefficients[channel]);
                const auto offset = 4 * (row * extent + column) + 2 * channel;
                bytes[offset] = static_cast<std::uint8_t>(half & 255);
                bytes[offset + 1] = static_cast<std::uint8_t>(half >> 8);
            }
        }
    }
    return bytes;
}

bool write_table(const std::filesystem::path& path, const LutBytes& bytes)
{
    // Stage in the same directory so a failed write leaves the previous table intact.
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto staging = path.parent_path() / (".ggx-brdf-" + std::to_string(nonce));
    std::error_code error;
    if (!std::filesystem::create_directory(staging, error))
        return false;

    const auto temporary = staging / "table.rg16f";
    std::ofstream output(temporary, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (output)
        std::filesystem::rename(temporary, path, error);
    const bool written = output && !error;

    std::error_code cleanup_error;
    std::filesystem::remove(temporary, cleanup_error);
    std::filesystem::remove(staging, cleanup_error);
    return written;
}
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::cerr << "Usage: bake_ggx_brdf output.rg16f\n";
        return 2;
    }

    const auto bytes = bake_lut();
    if (!write_table(argv[1], bytes))
    {
        std::cerr << "Could not write the GGX BRDF table to " << argv[1] << '\n';
        return 1;
    }

    std::cout << "Wrote " << extent << " x " << extent << " RG16F GGX BRDF table to " << argv[1] << '\n';
    return 0;
}
