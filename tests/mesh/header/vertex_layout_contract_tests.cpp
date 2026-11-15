#include <gtest/gtest.h>

// Intentionally include the standalone header, not the Mesh umbrella.
#include <array>
#include <cstdlib>
#include <epix/mesh/vertex_buffer_layout.hpp>
#include <list>
#include <print>
#include <ranges>
#include <sstream>
#include <stdexcept>

namespace {
namespace mesh = epix::mesh;
using Layout   = mesh::VertexBufferLayout;
using Format   = wgpu::VertexFormat;
using Step     = wgpu::VertexStepMode;
template <typename T>
concept LayoutFormats = requires(T&& values) {
    { Layout::from_vertex_formats(Step::eVertex, std::forward<T>(values)) } -> std::same_as<Layout>;
};
template <typename T>
concept LvalueOffset = requires(T& value) { value.offset_locations_by(1); };
static_assert(LayoutFormats<std::array<Format, 0>>);
static_assert(LayoutFormats<const std::array<Format, 2>&>);
static_assert(LayoutFormats<std::vector<Format>>);
static_assert(LayoutFormats<std::list<Format>&>);
static_assert(!LayoutFormats<int>);
static_assert(!LayoutFormats<std::vector<int>>);
static_assert(!LayoutFormats<std::vector<Step>>);
static_assert(!LvalueOffset<Layout>);
static_assert(std::same_as<decltype(std::declval<Layout&&>().offset_locations_by(1)), Layout>);
static_assert(std::is_aggregate_v<Layout>);
static_assert(std::same_as<decltype(mesh::INDEX_BUFFER_ASSET_INDEX), const std::uint64_t>);
static_assert(std::same_as<decltype(mesh::VERTEX_ATTRIBUTE_BUFFER_ID), const std::uint64_t>);
static_assert(mesh::INDEX_BUFFER_ASSET_INDEX == 0);
static_assert(mesh::VERTEX_ATTRIBUTE_BUFFER_ID == 10);

constexpr std::array all_formats{
    Format::eUint8,       Format::eUint8x2,   Format::eUint8x4,   Format::eSint8,     Format::eSint8x2,
    Format::eSint8x4,     Format::eUnorm8,    Format::eUnorm8x2,  Format::eUnorm8x4,  Format::eSnorm8,
    Format::eSnorm8x2,    Format::eSnorm8x4,  Format::eUint16,    Format::eUint16x2,  Format::eUint16x4,
    Format::eSint16,      Format::eSint16x2,  Format::eSint16x4,  Format::eUnorm16,   Format::eUnorm16x2,
    Format::eUnorm16x4,   Format::eSnorm16,   Format::eSnorm16x2, Format::eSnorm16x4, Format::eFloat16,
    Format::eFloat16x2,   Format::eFloat16x4, Format::eFloat32,   Format::eFloat32x2, Format::eFloat32x3,
    Format::eFloat32x4,   Format::eUint32,    Format::eUint32x2,  Format::eUint32x3,  Format::eUint32x4,
    Format::eSint32,      Format::eSint32x2,  Format::eSint32x3,  Format::eSint32x4,  Format::eUnorm10_10_10_2,
    Format::eUnorm8x4BGRA};
static_assert(all_formats.size() == 41);

TEST(VertexLayoutContract, EmptyFormatsRetainTheRequestedStepMode) {
    for (const auto mode : {Step::eVertex, Step::eInstance}) {
        const auto layout = Layout::from_vertex_formats(mode, std::array<Format, 0>{});
        EXPECT_EQ(layout.step_mode, mode);
        EXPECT_EQ(layout.array_stride, 0u);
        EXPECT_TRUE(layout.attributes.empty());
    }
}

TEST(VertexLayoutContract, DensePackingHasNoImplicitAlignmentPadding) {
    const auto layout = Layout::from_vertex_formats(
        Step::eInstance, std::array{Format::eUint8, Format::eFloat32x3, Format::eFloat16, Format::eUnorm10_10_10_2});
    ASSERT_EQ(layout.attributes.size(), 4u);
    EXPECT_EQ(layout.array_stride, 19u);
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_EQ(layout.attributes[i].offset, (std::array<std::uint64_t, 4>{0, 1, 13, 15})[i]);
        EXPECT_EQ(layout.attributes[i].shader_location, i);
    }
    EXPECT_EQ(layout.step_mode, Step::eInstance);
}

TEST(VertexLayoutContract, OrderedLazyRangesPreserveRepeatedFormats) {
    const std::list values{Format::eFloat32x2, Format::eUint8x4, Format::eFloat32x2};
    const auto layout = Layout::from_vertex_formats(Step::eVertex, values | std::views::reverse);
    ASSERT_EQ(layout.attributes.size(), 3u);
    EXPECT_EQ(layout.array_stride, 20u);
    EXPECT_EQ(layout.attributes[0].format, Format::eFloat32x2);
    EXPECT_EQ(layout.attributes[1].format, Format::eUint8x4);
    EXPECT_EQ(layout.attributes[2].format, Format::eFloat32x2);
    EXPECT_EQ(layout.attributes[2].offset, 12u);
}

TEST(VertexLayoutContract, SinglePassInputIsOnlyConsumedOnce) {
    std::istringstream input{"0 1 2"};
    std::size_t reads = 0;
    auto formats      = std::views::istream<unsigned>(input) | std::views::transform([&](unsigned i) {
                       ++reads;
                       return (std::array{Format::eFloat32x3, Format::eFloat32x3, Format::eFloat32x2})[i];
                        });
    static_assert(std::ranges::input_range<decltype(formats)>);
    static_assert(!std::ranges::forward_range<decltype(formats)>);
    const auto layout = Layout::from_vertex_formats(Step::eVertex, formats);
    EXPECT_EQ(reads, 3u);
    EXPECT_EQ(layout.array_stride, 32u);
    ASSERT_EQ(layout.attributes.size(), 3u);
    EXPECT_EQ(layout.attributes[2].offset, 24u);
}

TEST(VertexLayoutContract, OffsetPreservesEveryOtherLayoutField) {
    const auto original = Layout::from_vertex_formats(Step::eInstance, all_formats);
    const auto shifted  = Layout{original}.offset_locations_by(17);
    EXPECT_EQ(shifted.array_stride, original.array_stride);
    EXPECT_EQ(shifted.step_mode, original.step_mode);
    ASSERT_EQ(shifted.attributes.size(), original.attributes.size());
    for (std::size_t i = 0; i < shifted.attributes.size(); ++i) {
        EXPECT_EQ(shifted.attributes[i].shader_location, original.attributes[i].shader_location + 17);
        EXPECT_EQ(shifted.attributes[i].offset, original.attributes[i].offset);
        EXPECT_EQ(shifted.attributes[i].format, original.attributes[i].format);
    }
}

TEST(VertexLayoutContract, ZeroOffsetAndOffsetCompositionMatch) {
    const auto original = Layout::from_vertex_formats(Step::eVertex, all_formats);
    EXPECT_EQ(Layout{original}.offset_locations_by(0), original);
    EXPECT_EQ(Layout{original}.offset_locations_by(3).offset_locations_by(5), Layout{original}.offset_locations_by(8));
    EXPECT_TRUE(Layout{}.offset_locations_by(42).attributes.empty());
}

TEST(VertexLayoutContract, ConsumingAStoredLayoutDoesNotCopyItsAttributes) {
    auto original          = Layout::from_vertex_formats(Step::eVertex, all_formats);
    const auto* allocation = original.attributes.data();
    const auto moved       = std::move(original).offset_locations_by(2);
    EXPECT_EQ(moved.attributes.data(), allocation);
    EXPECT_EQ(moved.attributes[0].shader_location, 2u);
}

TEST(VertexLayoutContract, ThrowingInputPropagatesWithoutReturningAPartialLayout) {
    std::size_t reads = 0;
    auto formats      = std::views::iota(0, 3) | std::views::transform([&](int i) -> Format {
                       ++reads;
                       if (i == 1) throw std::runtime_error("format input failure");
                       return Format::eFloat32;
                        });
    EXPECT_THROW((void)Layout::from_vertex_formats(Step::eVertex, formats), std::runtime_error);
    EXPECT_EQ(reads, 2u);
}

void reference_layout(unsigned id, Step step_mode, std::vector<Format> formats, std::uint32_t shift) {
    const auto layout = Layout::from_vertex_formats(step_mode, formats).offset_locations_by(shift);
    ASSERT_EQ(layout.attributes.size(), formats.size());
    if (!std::getenv("EPIX_LAYOUT_REFERENCE")) return;
    std::println("LAYOUT|{}|{}|{}|{}", id, step_mode == Step::eVertex ? "vertex" : "instance", layout.array_stride,
                 layout.attributes.size());
    for (const auto& attribute : layout.attributes)
        std::println("ATTR|{}|{}|{}|{}", id, wgpu::to_string(attribute.format), attribute.offset,
                     attribute.shader_location);
}

TEST(VertexLayoutContract, ActualNativeReferenceMatrix) {
    reference_layout(0, Step::eVertex, {}, 0);
    reference_layout(1, Step::eInstance, {}, 5);
    const std::vector mixed{Format::eFloat32x3, Format::eFloat16x2, Format::eUnorm8x4, Format::eFloat32x4};
    reference_layout(2, Step::eVertex, mixed, 0);
    reference_layout(3, Step::eInstance, mixed, 7);
    reference_layout(4, Step::eInstance, {all_formats.begin(), all_formats.end()}, 1);
    reference_layout(5, Step::eVertex, {all_formats.rbegin(), all_formats.rend()}, 0);
    reference_layout(6, Step::eVertex, {Format::eUint8, Format::eFloat32x3, Format::eUint8, Format::eUint8}, 9);
}
}  // namespace
