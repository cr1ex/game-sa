// SPDX-License-Identifier: GPL-3.0-or-later
#include "assets/scene_pack.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace game_sa
{
namespace
{
constexpr std::string_view magic = "GSASCENE";
constexpr std::uint32_t version = 1;
constexpr std::size_t header_bytes = 40;
constexpr std::uint32_t camera_bytes = 7 * 4;
constexpr std::uint32_t vertex_bytes = 14 * 4;
constexpr std::uint64_t max_payload_bytes = 128 * 1024 * 1024;
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);

[[noreturn]] void reject(const char* reason)
{
    throw std::runtime_error(std::string("Invalid scene pack: ") + reason);
}

class Reader
{
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    std::uint32_t u32()
    {
        if (bytes_.size() - position_ < 4)
            reject("truncated record");
        std::uint32_t value = 0;
        for (int shift = 0; shift < 32; shift += 8)
            value |= static_cast<std::uint32_t>(bytes_[position_++]) << shift;
        return value;
    }

    std::uint64_t u64()
    {
        const auto low = u32();
        const auto high = u32();
        return low | (static_cast<std::uint64_t>(high) << 32);
    }

    float f32() { return std::bit_cast<float>(u32()); }

    Vec3 vec3() { return {f32(), f32(), f32()}; }

private:
    std::span<const std::uint8_t> bytes_;
    std::size_t position_ = 0;
};

std::uint32_t crc32(std::span<const std::uint8_t> bytes)
{
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t i = 0; i < values.size(); ++i)
        {
            auto value = i;
            for (int bit = 0; bit < 8; ++bit)
                value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0u);
            values[i] = value;
        }
        return values;
    }();

    std::uint32_t state = 0xffffffffu;
    for (const auto byte : bytes)
        state = (state >> 8) ^ table[(state ^ byte) & 0xffu];
    return state ^ 0xffffffffu;
}

bool within(float value, float low, float high)
{
    return value >= low && value <= high;
}

bool within(Vec3 value, float low, float high)
{
    return within(value.x, low, high) && within(value.y, low, high) && within(value.z, low, high);
}

Camera read_camera(Reader& reader)
{
    const Camera camera{reader.vec3(), reader.vec3(), reader.f32()};
    const float dx = camera.target.x - camera.eye.x;
    const float dz = camera.target.z - camera.eye.z;
    if (!within(camera.eye, -1e6f, 1e6f) || !within(camera.target, -1e6f, 1e6f) ||
        !within(camera.vertical_fov_degrees, 5, 170) || dx * dx + dz * dz < 1e-8f)
        reject("invalid camera");
    return camera;
}

Vertex read_vertex(Reader& reader)
{
    const Vertex vertex{reader.vec3(), reader.vec3(), reader.vec3(), reader.f32(), reader.f32(), reader.vec3()};
    const auto normal = vertex.normal;
    const float normal_squared = normal.x * normal.x + normal.y * normal.y + normal.z * normal.z;
    if (!within(vertex.position, -1e6f, 1e6f) || !within(normal_squared, 0.98f, 1.02f) ||
        !within(vertex.base_color, 0, 1) || !within(vertex.roughness, 0, 1) ||
        !within(vertex.metallic, 0, 1) || !within(vertex.emissive, 0, 1))
        reject("invalid vertex");
    return vertex;
}
}

Scene load_scene_pack(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("Cannot open scene pack: " + path.string());

    const auto size = input.tellg();
    if (size < static_cast<std::streamoff>(header_bytes) ||
        size > static_cast<std::streamoff>(header_bytes + max_payload_bytes))
        reject("file size outside the supported range");

    std::array<std::uint8_t, header_bytes> header{};
    if (!input.seekg(0) || !input.read(reinterpret_cast<char*>(header.data()), header.size()))
        reject("could not read header");
    if (!std::equal(magic.begin(), magic.end(), header.begin()))
        reject("unrecognized signature");

    Reader fields(std::span<const std::uint8_t>(header).subspan(magic.size()));
    if (fields.u32() != version)
        reject("unsupported version");
    const auto vertices = fields.u32();
    const auto indices = fields.u32();
    if (fields.u32() != vertex_bytes)
        reject("unsupported vertex stride");
    const auto payload_size = fields.u64();
    const auto checksum = fields.u32();
    if (fields.u32() != 0)
        reject("unsupported flags");

    const auto expected = camera_bytes + static_cast<std::uint64_t>(vertices) * vertex_bytes
        + static_cast<std::uint64_t>(indices) * sizeof(std::uint32_t);
    if (vertices == 0 || indices == 0 || indices % 3 != 0 || payload_size != expected ||
        payload_size != static_cast<std::uint64_t>(size) - header_bytes)
        reject("inconsistent payload size or counts");

    std::vector<std::uint8_t> payload(static_cast<std::size_t>(payload_size));
    if (!input.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size())) ||
        input.peek() != std::char_traits<char>::eof())
        reject("file changed while reading");
    if (crc32(payload) != checksum)
        reject("checksum mismatch");

    Scene scene;
    Reader records(payload);
    scene.camera = read_camera(records);
    scene.vertices.reserve(vertices);
    for (std::uint32_t i = 0; i < vertices; ++i)
        scene.vertices.push_back(read_vertex(records));
    scene.indices.reserve(indices);
    for (std::uint32_t i = 0; i < indices; ++i)
    {
        const auto index = records.u32();
        if (index >= vertices)
            reject("index out of range");
        scene.indices.push_back(index);
    }
    return scene;
}
}
