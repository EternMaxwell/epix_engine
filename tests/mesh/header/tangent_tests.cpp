#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdlib>
#include <epix/mesh.hpp>
#include <future>
#include <glm/gtc/quaternion.hpp>
#include <print>

namespace {
namespace mesh   = epix::mesh;
using Mesh       = mesh::Mesh;
using Values     = mesh::VertexAttributeValues;
namespace errors = mesh::generate_tangents_error;

static_assert(!std::default_initializable<errors::MikktspaceError>);
static_assert(std::same_as<decltype(std::declval<Mesh&>().generate_tangents()),
                           std::expected<void, mesh::GenerateTangentsError>>);
static_assert(std::same_as<decltype(std::declval<Mesh&&>().with_generated_tangents()),
                           std::expected<Mesh, mesh::GenerateTangentsError>>);
template <typename T>
concept LvalueTangentBuilder = requires(T& value) { value.with_generated_tangents(); };
static_assert(!LvalueTangentBuilder<Mesh>);

Mesh quad() { return mesh::Rectangle{2.0f, 2.0f}.mesh().build(); }
auto tangent_values(const Mesh& value) {
    return *value.attribute(Mesh::ATTRIBUTE_TANGENT)->get().get_if<Values::Float32x4>();
}
std::vector<std::uint32_t> copied_indices(const Mesh& value) {
    return value.indices()->get().iter() |
           std::views::transform([](std::size_t index) { return static_cast<std::uint32_t>(index); }) |
           std::ranges::to<std::vector<std::uint32_t>>();
}
std::expected<std::vector<std::array<float, 4>>, mesh::GenerateTangentsError> generated_tangents(Mesh value) {
    const auto result = value.generate_tangents();
    if (!result) return std::unexpected(result.error());
    return tangent_values(value);
}
template <typename Error>
const Error& error_as(const mesh::GenerateTangentsError& value) {
    return std::get<Error>(static_cast<const mesh::GenerateTangentsError::Base&>(value));
}

TEST(MeshTangents, GeneratesExpectedQuadTangents) {
    auto value = quad();
    ASSERT_TRUE(value.generate_tangents());
    for (const auto& tangent : tangent_values(value)) {
        EXPECT_FLOAT_EQ(tangent[0], 1.0f);
        EXPECT_FLOAT_EQ(tangent[1], 0.0f);
        EXPECT_FLOAT_EQ(tangent[2], 0.0f);
        EXPECT_FLOAT_EQ(tangent[3], 1.0f);
    }
}

TEST(MeshTangents, CopyCanGenerateWithoutChangingSource) {
    const auto value  = quad();
    const auto result = generated_tangents(value);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->size(), 4u);
    EXPECT_FALSE(value.contains_attribute(Mesh::ATTRIBUTE_TANGENT));
}

TEST(MeshTangents, ConsumingBuilderPreservesOtherAttributes) {
    const auto source    = quad();
    const auto positions = source.attribute(Mesh::ATTRIBUTE_POSITION)->get();
    const auto result    = quad().with_generated_tangents();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->attribute(Mesh::ATTRIBUTE_POSITION)->get(), positions);
    EXPECT_EQ(tangent_values(*result).size(), 4u);
}

TEST(MeshTangents, ReplacesOldTangentsOnlyOnSuccess) {
    auto value = quad();
    const std::vector<glm::vec4> old(4, glm::vec4{42.0f});
    value.insert_attribute(Mesh::ATTRIBUTE_TANGENT, old);
    ASSERT_TRUE(value.generate_tangents());
    EXPECT_NE(tangent_values(value)[0][0], 42.0f);
    value.insert_attribute(Mesh::ATTRIBUTE_TANGENT, old);
    value.remove_attribute(Mesh::ATTRIBUTE_UV_0);
    const auto failed = value.generate_tangents();
    ASSERT_FALSE(failed);
    EXPECT_EQ(error_as<errors::MissingVertexAttribute>(failed.error()).name, Mesh::ATTRIBUTE_UV_0.name);
    EXPECT_FLOAT_EQ(tangent_values(value)[0][0], 42.0f);
}

TEST(MeshTangents, IndexedU16AndU32HaveSameResults) {
    auto small         = quad();
    auto large         = quad();
    const auto indices = copied_indices(large);
    large.insert_indices(mesh::Indices{indices});
    small.insert_indices(mesh::Indices{std::vector<std::uint16_t>(indices.begin(), indices.end())});
    EXPECT_EQ(generated_tangents(small), generated_tangents(large));
}

TEST(MeshTangents, UnindexedTriangleListsAreSupported) {
    auto value = quad();
    value.duplicate_vertices();
    ASSERT_FALSE(value.indices());
    const auto result = generated_tangents(value);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->size(), 6u);
    EXPECT_FLOAT_EQ((*result)[5][0], 1.0f);
}

TEST(MeshTangents, MirroringUvsChangesTangentAndHandedness) {
    auto value = quad();
    auto uvs   = *value.attribute(Mesh::ATTRIBUTE_UV_0)->get().get_if<Values::Float32x2>();
    for (auto& uv : uvs) uv[0] = -uv[0];
    value.insert_attribute(Mesh::ATTRIBUTE_UV_0, std::move(uvs));
    ASSERT_TRUE(value.generate_tangents());
    for (const auto& tangent : tangent_values(value)) {
        EXPECT_FLOAT_EQ(tangent[0], -1.0f);
        EXPECT_FLOAT_EQ(tangent[3], -1.0f);
    }
}

TEST(MeshTangents, RotatedGroundQuadRetainsWorldXTangent) {
    auto value = quad().rotated_by(glm::angleAxis(-std::numbers::pi_v<float> * 0.5f, glm::vec3{1, 0, 0}));
    ASSERT_TRUE(value.generate_tangents());
    for (const auto& tangent : tangent_values(value)) EXPECT_FLOAT_EQ(tangent[0], 1.0f);
}

TEST(MeshTangents, UnsupportedTopologyPrecedesAttributeAccess) {
    Mesh value{wgpu::PrimitiveTopology::eTriangleStrip, epix::assets::RenderAssetUsages::RENDER_WORLD};
    ASSERT_TRUE(value.take_gpu_data());
    const auto result = value.generate_tangents();
    ASSERT_FALSE(result);
    EXPECT_EQ(error_as<errors::UnsupportedTopology>(result.error()).topology, wgpu::PrimitiveTopology::eTriangleStrip);
    EXPECT_EQ(result.error().to_string(), "cannot generate tangents for TriangleStrip");
}

TEST(MeshTangents, MissingAttributesFollowNativeOrder) {
    auto value = quad();
    value.remove_attribute(Mesh::ATTRIBUTE_POSITION);
    value.remove_attribute(Mesh::ATTRIBUTE_NORMAL);
    value.remove_attribute(Mesh::ATTRIBUTE_UV_0);
    for (const auto attribute : {Mesh::ATTRIBUTE_POSITION, Mesh::ATTRIBUTE_NORMAL, Mesh::ATTRIBUTE_UV_0}) {
        const auto result = value.generate_tangents();
        ASSERT_FALSE(result);
        EXPECT_EQ(error_as<errors::MissingVertexAttribute>(result.error()).name, attribute.name);
        EXPECT_EQ(result.error().to_string(), std::format("missing vertex attributes '{}'", attribute.name));
        value.insert_attribute(attribute, quad().attribute(attribute)->get());
    }
    EXPECT_TRUE(value.generate_tangents());
}

TEST(MeshTangents, WrongFormatsReportExpectedNativeFormats) {
    for (const auto attribute : {Mesh::ATTRIBUTE_POSITION, Mesh::ATTRIBUTE_NORMAL, Mesh::ATTRIBUTE_UV_0}) {
        auto value   = quad();
        auto wrong   = attribute;
        wrong.format = wgpu::VertexFormat::eFloat32;
        value.insert_attribute(wrong, std::vector<float>(4, 1.0f));
        const auto result = value.generate_tangents();
        ASSERT_FALSE(result);
        const auto error = error_as<errors::InvalidVertexAttributeFormat>(result.error());
        EXPECT_EQ(error.name, attribute.name);
        EXPECT_EQ(error.format, attribute.format);
    }
}

TEST(MeshTangents, RenderWorldExtractionReturnsAccessError) {
    auto value        = quad();
    value.asset_usage = epix::assets::RenderAssetUsages::RENDER_WORLD;
    ASSERT_TRUE(value.take_gpu_data());
    const auto result = value.generate_tangents();
    ASSERT_FALSE(result);
    EXPECT_EQ(error_as<mesh::MeshAccessError>(result.error()), mesh::MeshAccessError::ExtractedToRenderWorld);
}

TEST(MeshTangents, EmptyAndIncompleteMeshesSucceedWithUnusedNegativeZeroHandedness) {
    for (std::size_t count : {0u, 1u, 2u}) {
        Mesh value{wgpu::PrimitiveTopology::eTriangleList, epix::assets::RenderAssetUsages::MAIN_WORLD};
        value.insert_attribute(Mesh::ATTRIBUTE_POSITION, std::vector<glm::vec3>(count, glm::vec3{0.0f}));
        value.insert_attribute(Mesh::ATTRIBUTE_NORMAL, std::vector<glm::vec3>(count, glm::vec3{0, 0, 1}));
        value.insert_attribute(Mesh::ATTRIBUTE_UV_0, std::vector<glm::vec2>(count, glm::vec2{0.0f}));
        const auto result = generated_tangents(value);
        ASSERT_TRUE(result);
        ASSERT_EQ(result->size(), count);
        for (const auto& tangent : *result) {
            EXPECT_FLOAT_EQ(tangent[0], 0.0f);
            EXPECT_EQ(std::bit_cast<std::uint32_t>(tangent[3]), 0x80000000u);
        }
    }
}

TEST(MeshTangents, TrailingIncompleteIndicesAreNotDereferenced) {
    auto value   = quad();
    auto indices = copied_indices(value);
    indices.push_back(9999);
    const auto expected = generated_tangents(value);
    value.insert_indices(mesh::Indices{std::move(indices)});
    EXPECT_EQ(generated_tangents(value), expected);
}

TEST(MeshTangents, MalformedReferencedArraysThrowInsteadOfEnteringCWithBadPointers) {
    auto value = quad();
    value.insert_indices(mesh::Indices{std::vector<std::uint32_t>{0, 1, 99}});
    EXPECT_THROW((void)value.generate_tangents(), std::out_of_range);
    value = quad();
    value.insert_attribute(Mesh::ATTRIBUTE_NORMAL, std::vector<glm::vec3>{{0, 0, 1}});
    EXPECT_THROW((void)value.generate_tangents(), std::out_of_range);
    value = quad();
    value.insert_attribute(Mesh::ATTRIBUTE_UV_0, std::vector<glm::vec2>{{0, 0}});
    EXPECT_THROW((void)value.generate_tangents(), std::out_of_range);
}

Mesh reference_mesh(std::uint32_t seed) {
    std::vector<std::array<float, 3>> positions;
    std::vector<std::array<float, 3>> normals;
    std::vector<std::array<float, 2>> uvs;
    for (std::uint32_t i = 0; i < 9; ++i) {
        const float x = static_cast<float>(i % 3) * 0.5f;
        const float y = static_cast<float>(i / 3) * 0.5f;
        const float z = static_cast<float>((i * 17 + seed * 7) % 13) * 0.0625f;
        positions.push_back({x, y, z});
        normals.push_back({0, 0, 1});
        std::array<float, 2> uv{x + static_cast<float>(seed % 3) * 0.125f * y, y};
        if (seed & 1) uv[0] = -uv[0];
        if (seed & 2) std::swap(uv[0], uv[1]);
        uvs.push_back(uv);
    }
    if (seed % 5 == 0) positions[3] = positions[0];
    if (seed % 7 == 0) uvs[1] = uvs[0];
    if (seed % 13 == 0) normals[1] = {0, 0, -1};
    if (seed % 11 == 0) {
        positions.push_back({9, 9, 9});
        normals.push_back({0, 0, 1});
        uvs.push_back({0, 0});
    }
    if (seed == 64) std::ranges::fill(positions, std::array<float, 3>{0, 0, 0});
    if (seed == 65) std::ranges::fill(uvs, std::array<float, 2>{0, 0});
    if (seed == 66) std::ranges::fill(normals, std::array<float, 3>{0, 0, 0});
    if (seed == 67)
        for (auto& p : positions) p[1] = p[2] = 0;
    if (seed == 68) std::ranges::fill(normals, std::array<float, 3>{1, 0, 0});
    if (seed == 69)
        for (auto& p : positions)
            for (auto& component : p) component *= 1e-12f;
    if (seed == 70)
        for (auto& uv : uvs)
            for (auto& component : uv) component *= 1e-20f;
    if (seed == 71)
        for (auto& p : positions) {
            p[0] *= 4;
            p[1] *= 0.25f;
            p[2] *= -2;
        }
    Mesh value{wgpu::PrimitiveTopology::eTriangleList, epix::assets::RenderAssetUsages::MAIN_WORLD};
    value.insert_attribute(Mesh::ATTRIBUTE_POSITION, std::move(positions));
    value.insert_attribute(Mesh::ATTRIBUTE_NORMAL, std::move(normals));
    value.insert_attribute(Mesh::ATTRIBUTE_UV_0, std::move(uvs));
    const std::vector<std::uint32_t> indices{0, 1, 3, 1, 4, 3, 1, 2, 4, 2, 5, 4, 3, 4, 6, 4, 7, 6, 4, 5, 7, 5, 8, 7};
    if (seed & 4)
        value.insert_indices(mesh::Indices{std::vector<std::uint16_t>(indices.begin(), indices.end())});
    else
        value.insert_indices(mesh::Indices{indices});
    if (seed >= 48) value.duplicate_vertices();
    return value;
}

TEST(MeshTangents, ReferenceMatrixCoversMirrorsDegeneratesSeamsAndUnindexedMeshes) {
    for (std::uint32_t seed = 0; seed < 72; ++seed) {
        SCOPED_TRACE(seed);
        const auto value  = reference_mesh(seed);
        const auto result = generated_tangents(value);
        ASSERT_TRUE(result);
        ASSERT_EQ(result->size(), value.count_vertices());
        for (std::size_t vertex = 0; vertex < result->size(); ++vertex) {
            const auto& t = (*result)[vertex];
            EXPECT_TRUE(std::ranges::all_of(t, [](float value) { return std::isfinite(value); }));
            if (std::getenv("EPIX_TANGENT_REFERENCE"))
                std::println("TANGENT|{}|{}|{:08x}|{:08x}|{:08x}|{:08x}", seed, vertex,
                             std::bit_cast<std::uint32_t>(t[0]), std::bit_cast<std::uint32_t>(t[1]),
                             std::bit_cast<std::uint32_t>(t[2]), std::bit_cast<std::uint32_t>(t[3]));
        }
    }
}

TEST(MeshTangents, IndependentWorkersUseIndependentCallbackState) {
    std::vector<std::vector<std::array<float, 4>>> expected;
    for (std::uint32_t seed = 0; seed < 72; ++seed)
        expected.push_back(generated_tangents(reference_mesh(seed)).value());
    std::vector<std::future<bool>> workers;
    for (std::uint32_t worker = 0; worker < 8; ++worker) {
        workers.push_back(std::async(std::launch::async, [&, worker] {
            for (std::uint32_t i = 0; i < 72; ++i) {
                const auto seed   = (i + worker) % 72;
                const auto actual = generated_tangents(reference_mesh(seed));
                if (!actual || *actual != expected[seed]) return false;
            }
            return true;
        }));
    }
    for (auto& worker : workers) EXPECT_TRUE(worker.get());
}
}  // namespace
