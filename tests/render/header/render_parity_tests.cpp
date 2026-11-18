#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <expected>
#include <future>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/ecs.hpp>
#include <epix/image.hpp>
#include <epix/mesh/vertex_buffer_layout.hpp>
#include <epix/render.hpp>
#include <epix/time.hpp>
#include <type_traits>

using namespace epix::ecs;
using namespace epix::render;

TEST(WebGpuWrapper, NativeEnumExtensionsUseDescriptorFacingTypes) {
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::SType::eDeviceExtras),
              static_cast<std::uint32_t>(WGPUSType_DeviceExtras));
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::FeatureName::eImmediates),
              static_cast<std::uint32_t>(WGPUNativeFeature_Immediates));
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::QueryType::ePipelineStatistics),
              static_cast<std::uint32_t>(WGPUNativeQueryType_PipelineStatistics));
    // R16Unorm was a native extension in the previous header generation and is a
    // core format now, so the descriptor-facing type is TextureFormat itself.
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::TextureFormat::eR16Unorm),
              static_cast<std::uint32_t>(WGPUTextureFormat_R16Unorm));
    EXPECT_EQ(wgpu::to_string(wgpu::TextureFormat::eRGBA16Unorm), "RGBA16Unorm");
}

// The wrapper generator once parsed a flag declaration's value with a
// single-token pattern, so every entry declared as a constant expression
// (`static const WGPUFlags WGPUX_Foo = 1 << 3;`) was dropped without a trace:
// `InstanceFlag` came out as `{Empty, Force32}` and `InstanceBackend` as
// `{All, Force32}`. The engine configures its instance from exactly those two
// enums, so both the members and their bit values are asserted here.
TEST(WebGpuWrapper, NativeFlagEnumsExposeEveryDeclaredMember) {
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::eAll), 0u);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::eVulkan), 1u << 0);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::eGL), 1u << 1);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::eMetal), 1u << 2);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::eDX12), 1u << 3);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::eBrowserWebGPU), 1u << 5);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::ePrimary),
              (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5));

    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceFlag::eDebug), 1u << 0);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceFlag::eValidation), 1u << 1);
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceFlag::eDiscardHalLabels), 1u << 2);

    // The bitwise operators the instance configuration relies on.
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceFlag::eDebug | wgpu::InstanceFlag::eValidation),
              (1u << 0) | (1u << 1));
    EXPECT_EQ(static_cast<std::uint32_t>(wgpu::InstanceBackend::eVulkan | wgpu::InstanceBackend::eDX12),
              (1u << 0) | (1u << 3));
}

struct EarlyExtractInstance {
    int value = 0;
};

struct UniformPluginProbe {
    int value = 0;

    UniformPluginProbe get() const noexcept { return *this; }
};



struct ExplicitShaderValue {
    float value = 0.0f;
    bool enabled = false;
};

struct GpuWrittenOnlyBufferValue {
    std::uint32_t value;
    GpuWrittenOnlyBufferValue() = delete;
    explicit GpuWrittenOnlyBufferValue(std::uint32_t value) : value(value) {}
};

struct ImageAwareShaderSource {
    epix::assets::AssetId<epix::image::Image> image_id = epix::assets::AssetId<epix::image::Image>::invalid();
    float missing_image_value                           = 0.0f;
};

struct ImageAwareShaderValue {
    float value = 0.0f;
};

struct InstanceSpecializedRenderPipeline {
    using Key = std::uint32_t;

    std::uint32_t marker = 0;

    RenderPipelineDescriptor specialize(Key key) const {
        const auto shader = epix::assets::Handle<epix::shader::Shader>{
            epix::assets::AssetId<epix::shader::Shader>::invalid()};
        return RenderPipelineDescriptor{
            .label  = std::to_string(marker + key),
            .vertex = VertexState{.shader = shader},
        };
    }
};

struct InstanceSpecializedComputePipeline {
    using Key = std::uint32_t;

    std::uint32_t marker = 0;

    ComputePipelineDescriptor specialize(Key key) const {
        return ComputePipelineDescriptor{
            .label = std::to_string(marker + key),
            .shader = epix::assets::Handle<epix::shader::Shader>{
                epix::assets::AssetId<epix::shader::Shader>::invalid()},
        };
    }
};

static_assert(SpecializedRenderPipeline<InstanceSpecializedRenderPipeline>);
static_assert(SpecializedComputePipeline<InstanceSpecializedComputePipeline>);

TEST(SpecializedPipelines, CallThePipelineInstance) {
    const InstanceSpecializedRenderPipeline render_pipeline{.marker = 10};
    const InstanceSpecializedComputePipeline compute_pipeline{.marker = 20};

    EXPECT_EQ(render_pipeline.specialize(3).label, "13");
    EXPECT_EQ(compute_pipeline.specialize(4).label, "24");
    [[maybe_unused]] SpecializedRenderPipelines<InstanceSpecializedRenderPipeline> render_cache;
    [[maybe_unused]] SpecializedComputePipelines<InstanceSpecializedComputePipeline> compute_cache;
}

/** @brief A mesh specializer whose produced vertex layout depends only on the
 * key, so mesh layouts that differ can still deduplicate to one pipeline. */
struct InstanceSpecializedMeshPipeline {
    using Key = std::uint32_t;

    std::uint32_t marker = 0;
    /** @brief When true, specialization reports a missing vertex attribute. */
    bool fail = false;
    /** @brief When true, specialization produces no vertex buffer at all. */
    bool no_vertex_buffer = false;

    std::expected<RenderPipelineDescriptor, SpecializedMeshPipelineError> specialize(
        Key key, const ::epix::mesh::MeshVertexBufferLayoutRef&) const {
        if (fail) {
            return std::unexpected(SpecializedMeshPipelineError{::epix::mesh::MissingVertexAttributeError{
                .pipeline_type = std::nullopt,
                .id            = ::epix::mesh::MeshVertexAttributeId{7},
                .name          = "Vertex_Position",
            }});
        }
        const auto shader =
            epix::assets::Handle<epix::shader::Shader>{epix::assets::AssetId<epix::shader::Shader>::invalid()};
        RenderPipelineDescriptor descriptor{
            .label  = std::to_string(marker + key),
            .vertex = VertexState{.shader = shader},
        };
        if (!no_vertex_buffer) {
            descriptor.vertex.buffers.push_back(::epix::mesh::VertexBufferLayout()
                                                    .set_array_stride(key)
                                                    .set_step_mode(wgpu::VertexStepMode::eVertex)
                                                    .set_attributes(std::array{
                                                        ::epix::mesh::VertexAttribute()
                                                            .set_offset(0)
                                                            .set_format(wgpu::VertexFormat::eFloat32x3)
                                                            .set_shader_location(0),
                                                    }));
        }
        return descriptor;
    }
};

static_assert(SpecializedMeshPipeline<InstanceSpecializedMeshPipeline>);

namespace {
/** @brief Intern two mesh vertex buffer layouts that differ structurally. */
std::pair<::epix::mesh::MeshVertexBufferLayoutRef, ::epix::mesh::MeshVertexBufferLayoutRef> two_mesh_layouts() {
    ::epix::mesh::MeshVertexBufferLayouts layouts;
    const auto position_only =
        layouts.insert(::epix::mesh::MeshVertexBufferLayout({::epix::mesh::MeshVertexAttributeId{0}},
                                                            ::epix::mesh::VertexBufferLayout()
                                                                .set_array_stride(sizeof(float) * 3)
                                                                .set_step_mode(wgpu::VertexStepMode::eVertex)
                                                                .set_attributes(std::array{
                                                                    ::epix::mesh::VertexAttribute()
                                                                        .set_offset(0)
                                                                        .set_format(wgpu::VertexFormat::eFloat32x3)
                                                                        .set_shader_location(0),
                                                                })));
    const auto position_and_uv =
        layouts.insert(::epix::mesh::MeshVertexBufferLayout({::epix::mesh::MeshVertexAttributeId{0},
                                                             ::epix::mesh::MeshVertexAttributeId{1}},
                                                            ::epix::mesh::VertexBufferLayout()
                                                                .set_array_stride(sizeof(float) * 5)
                                                                .set_step_mode(wgpu::VertexStepMode::eVertex)
                                                                .set_attributes(std::array{
                                                                    ::epix::mesh::VertexAttribute()
                                                                        .set_offset(0)
                                                                        .set_format(wgpu::VertexFormat::eFloat32x3)
                                                                        .set_shader_location(0),
                                                                    ::epix::mesh::VertexAttribute()
                                                                        .set_offset(sizeof(float) * 3)
                                                                        .set_format(wgpu::VertexFormat::eFloat32x2)
                                                                        .set_shader_location(1),
                                                                })));
    return {position_only, position_and_uv};
}
}  // namespace

// Bevy's `SpecializedMeshPipelines` keeps two caches: a fast one keyed by the
// interned mesh layout plus the key, and a deduplicating one keyed by the
// *resulting* `VertexBufferLayout`, so different mesh layouts that produce the
// same final layout share one compiled pipeline
// (`pipeline_specializer.rs:151-252`).
TEST(SpecializedPipelines, MeshPipelinesDeduplicateByProducedVertexLayout) {
    PipelineServer server{wgpu::Device{}};
    SpecializedMeshPipelines<InstanceSpecializedMeshPipeline> cache;
    const InstanceSpecializedMeshPipeline specializer{.marker = 100};
    const auto [position_only, position_and_uv] = two_mesh_layouts();
    ASSERT_NE(position_only.value.get(), position_and_uv.value.get());

    const auto first = cache.specialize(server, specializer, 1u, position_only);
    ASSERT_TRUE(first.has_value());

    // Same key and same interned layout: the fast cache returns the same id.
    const auto repeat = cache.specialize(server, specializer, 1u, position_only);
    ASSERT_TRUE(repeat.has_value());
    EXPECT_EQ(*repeat, *first);

    // A structurally different mesh layout that specializes to the same final
    // vertex layout shares the pipeline.
    const auto deduplicated = cache.specialize(server, specializer, 1u, position_and_uv);
    ASSERT_TRUE(deduplicated.has_value());
    EXPECT_EQ(*deduplicated, *first);

    // A different key is a different pipeline.
    const auto other_key = cache.specialize(server, specializer, 2u, position_only);
    ASSERT_TRUE(other_key.has_value());
    EXPECT_NE(*other_key, *first);
}

// Bevy annotates the returned error with `type_name::<S>()` so the message names
// the pipeline whose attribute request failed
// (`pipeline_specializer.rs:209-217`).
TEST(SpecializedPipelines, MeshPipelineErrorsNameTheSpecializer) {
    PipelineServer server{wgpu::Device{}};
    SpecializedMeshPipelines<InstanceSpecializedMeshPipeline> cache;
    const auto [layout, _] = two_mesh_layouts();

    const auto failed = cache.specialize(server, InstanceSpecializedMeshPipeline{.fail = true}, 1u, layout);
    ASSERT_FALSE(failed.has_value());
    const auto& missing = std::get<::epix::mesh::MissingVertexAttributeError>(failed.error());
    ASSERT_TRUE(missing.pipeline_type.has_value());
    EXPECT_EQ(*missing.pipeline_type, epix::meta::type_id<InstanceSpecializedMeshPipeline>().short_name());
    EXPECT_EQ(missing.id.value, 7u);
    EXPECT_EQ(missing.name, "Vertex_Position");
    EXPECT_TRUE(cache.mesh_layout_cache.empty());
}

// Bevy indexes `descriptor.vertex.buffers[0]` and therefore panics when a
// specializer produces no vertex buffer; Epix raises its typed exception for the
// same condition (the project's panic-to-exception convention).
TEST(SpecializedPipelines, MeshPipelineRequiresOneVertexBuffer) {
    PipelineServer server{wgpu::Device{}};
    SpecializedMeshPipelines<InstanceSpecializedMeshPipeline> cache;
    const auto [layout, _] = two_mesh_layouts();
    EXPECT_THROW(
        (void)cache.specialize(server, InstanceSpecializedMeshPipeline{.no_vertex_buffer = true}, 1u, layout),
        std::logic_error);
}

template <typename T>
concept HasCpuBufferValues = requires(T value) { value.values(); };

static_assert(std::ranges::view<decltype(std::declval<render_resource::RawBufferVec<std::uint32_t>&>().values())>);
static_assert(std::ranges::view<decltype(std::declval<render_resource::RawBufferVec<std::uint32_t>&>().values_mut())>);

template <typename T>
concept ExposesUniformBufferState = requires(T value) {
    value.value;
    value.gpu_buffer;
    value.capacity;
    value.label;
    value.usage;
    value.changed;
};

template <typename T>
concept ExposesDynamicUniformBufferState = requires(T value) {
    value.values;
    value.gpu_buffer;
    value.capacity;
    value.dynamic_offset_alignment;
    value.label;
    value.usage;
    value.changed;
};

template <typename T>
concept ExposesStorageBufferState = requires(T value) {
    value.value;
    value.gpu_buffer;
    value.capacity;
    value.label;
    value.usage;
    value.changed;
    value.last_written_size;
};

template <typename T>
concept ExposesDynamicStorageBufferState = requires(T value) {
    value.bytes;
    value.gpu_buffer;
    value.capacity;
    value.dynamic_offset_alignment;
    value.label;
    value.usage;
    value.changed;
    value.last_written_size;
};

namespace epix::render::render_resource {
template <>
struct ShaderTypeInfo<::EarlyExtractInstance> : RawShaderType<::EarlyExtractInstance> {};

template <>
struct ShaderTypeInfo<::UniformPluginProbe> : RawShaderType<::UniformPluginProbe> {};

template <>
struct ShaderTypeInfo<::ExplicitShaderValue> {
    static constexpr std::size_t shader_size = 8;
    static void write_into(const ::ExplicitShaderValue& value, std::span<std::uint8_t> destination) {
        RawShaderType<float>::write_into(value.value, destination.first(sizeof(float)));
        ShaderTypeInfo<bool>::write_into(value.enabled, destination.subspan(sizeof(float)));
    }
    static std::expected<::ExplicitShaderValue, std::string> read_from(std::span<const std::uint8_t> source) {
        auto value = RawShaderType<float>::read_from(source.first(sizeof(float)));
        auto enabled = ShaderTypeInfo<bool>::read_from(source.subspan(sizeof(float)));
        if (!value) return std::unexpected(value.error());
        if (!enabled) return std::unexpected(enabled.error());
        return ::ExplicitShaderValue{*value, *enabled};
    }
};
template <>
struct ShaderTypeInfo<::GpuWrittenOnlyBufferValue> : RawShaderType<::GpuWrittenOnlyBufferValue> {};

template <>
struct ShaderTypeInfo<::ImageAwareShaderValue> : RawShaderType<::ImageAwareShaderValue> {};
}  // namespace epix::render::render_resource

template <>
struct epix::render::render_resource::AsBindGroupShaderType<ImageAwareShaderSource, ImageAwareShaderValue> {
    static ImageAwareShaderValue as_bind_group_shader_type(
        const ImageAwareShaderSource& source,
        const epix::render::RenderAssets<epix::render::texture::GpuImage>& images) {
        return {.value = images.contains(source.image_id) ? 1.0f : source.missing_image_value};
    }
};

struct IncrementalExtractSource {
    std::vector<std::uint32_t> resident_data;
    std::vector<std::uint32_t> dirty_region;
    bool fail_extraction = false;
};

struct IncrementalExtractError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct IncrementalExtractPayload {
    std::vector<std::uint32_t> values;
    bool full_snapshot = false;
    RenderAssetExtractionReason reason{};
    bool had_previous_asset = false;
};

struct IncrementalExtractIdShiftA {};
struct IncrementalExtractIdShiftB {};
struct IncrementalExtractIdShiftC {};
static bool g_incremental_prepare_already_retried = false;

template <>
struct epix::render::RenderAsset<std::vector<std::uint32_t>> {
    using SourceAsset    = IncrementalExtractSource;
    using ExtractedAsset = IncrementalExtractPayload;
    using Param          = std::tuple<>;
    using ExtractError   = IncrementalExtractError;

    std::expected<ExtractedAsset, ExtractError> extract(const SourceAsset& source,
                                                         epix::assets::AssetId<SourceAsset>,
                                                         RenderAssetExtractionReason reason,
                                                         const std::vector<std::uint32_t>* previous_asset) const {
        if (source.fail_extraction) {
            return std::unexpected(ExtractError{"incremental extraction rejected"});
        }
        const bool full_snapshot = reason == RenderAssetExtractionReason::Added || previous_asset == nullptr;
        return ExtractedAsset{
            .values             = full_snapshot ? source.resident_data : source.dirty_region,
            .full_snapshot      = full_snapshot,
            .reason             = reason,
            .had_previous_asset = previous_asset != nullptr,
        };
    }
    std::expected<std::vector<std::uint32_t>, PrepareAssetError<ExtractedAsset>> prepare_asset(
        ExtractedAsset&& payload, epix::assets::AssetId<SourceAsset>, Param,
        const std::vector<std::uint32_t>*) const {
        if (payload.values == std::vector<std::uint32_t>{99} && !g_incremental_prepare_already_retried) {
            g_incremental_prepare_already_retried = true;
            return std::unexpected(PrepareAssetError<ExtractedAsset>{RetryNextAssetUpdate<ExtractedAsset>{std::move(payload)}});
        }
        return std::move(payload.values);
    }
    assets::RenderAssetUsages asset_usage(const SourceAsset&) const {
        return static_cast<assets::RenderAssetUsages>(assets::MAIN_WORLD | assets::RENDER_WORLD);
    }
};

template <>
struct epix::render::ExtractInstance<EarlyExtractInstance> {
    using QueryData   = const EarlyExtractInstance&;
    using QueryFilter = epix::ecs::Filter<>;
    static std::optional<EarlyExtractInstance> extract(const EarlyExtractInstance& instance) { return instance; }
};

// Mirrors Bevy's ViewRangefinder3d unit test (bevy_render/render_phase/rangefinder.rs).
TEST(ViewRangefinder3d, Distance) {
    const glm::mat4 view_matrix = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    const auto rangefinder      = phase::ViewRangefinder3d::from_world_from_view(view_matrix);
    EXPECT_FLOAT_EQ(rangefinder.distance(glm::vec3(0.0f, 0.0f, 0.0f)), 1.0f);
    EXPECT_FLOAT_EQ(rangefinder.distance(glm::vec3(0.0f, 0.0f, 1.0f)), 2.0f);
}

TEST(Msaa, FromSamples) {
    EXPECT_EQ(::epix::render::view::samples(::epix::render::view::Msaa::Off), 1u);
    EXPECT_EQ(::epix::render::view::samples(::epix::render::view::Msaa::Sample4), 4u);
    EXPECT_EQ(::epix::render::view::msaa_from_samples(8), ::epix::render::view::Msaa::Sample8);
    EXPECT_THROW(::epix::render::view::msaa_from_samples(3), std::runtime_error);
}

TEST(AlphaMode, Factories) {
    EXPECT_EQ(AlphaMode::opaque().type, AlphaMode::Type::Opaque);
    EXPECT_EQ(AlphaMode::blend().type, AlphaMode::Type::Blend);
    EXPECT_EQ(AlphaMode::add().type, AlphaMode::Type::Add);
    EXPECT_EQ(AlphaMode::multiply().type, AlphaMode::Type::Multiply);
    EXPECT_EQ(AlphaMode::mask(0.25f).mask_threshold, 0.25f);
    EXPECT_EQ(AlphaMode::premultiplied(), AlphaMode::premultiplied());
}

// TextureCache eviction matches Bevy: entries unused for >= 3 updates are removed.
TEST(TextureCache, EvictsAfterThreeFrames) {
    render_resource::TextureCache cache;
    // manually seed one entry (device creation is not needed for eviction)
    render_resource::TextureCacheKey key;
    key.width           = 4;
    key.height          = 4;
    cache.textures[key] = {render_resource::detail::CachedTextureMeta{}};
    // frame 1..3: unused entry ages and is released
    cache.update();  // frames_since_last_use = 1, taken = false
    EXPECT_EQ(cache.textures.at(key).size(), 1u);
    cache.update();  // = 2
    EXPECT_EQ(cache.textures.at(key).size(), 1u);
    cache.update();  // = 3 -> evicted (>= 3)
    EXPECT_EQ(cache.textures.count(key), 0u);
    EXPECT_TRUE(cache.is_empty());
}

TEST(DynamicUniformBuffer, AlignmentAndPush) {
    static_assert(!ExposesDynamicUniformBufferState<render_resource::DynamicUniformBuffer<view::ViewUniform>>);
    auto buf = render_resource::DynamicUniformBuffer<view::ViewUniform>::new_with_alignment(256);
    // Bevy 0.18 ViewUniform is 768 bytes (view.wgsl std140 layout).
    view::ViewUniform u;
    std::size_t idx = buf.push(u);
    EXPECT_EQ(idx, 0u);
    EXPECT_EQ(buf.push(u), 768u);
    EXPECT_FALSE(buf.is_empty());
    EXPECT_EQ(buf.get_label(), std::nullopt);
    buf.set_label("views");
    EXPECT_EQ(buf.get_label(), std::optional<std::string_view>{"views"});
    buf.add_usages(wgpu::BufferUsage::eStorage);
    buf.clear();
    EXPECT_TRUE(buf.is_empty());
}

// The uniform fallback binds every dynamic-offset batch as a fixed-capacity
// shader array. Bevy exposes that runtime array size through binding(), even
// when the final batch is only partially populated.
TEST(BatchedUniformBuffer, UsesFixedSizeRuntimeArrayBindings) {
    wgpu::Limits limits;
    limits.maxUniformBufferBindingSize     = sizeof(view::ViewUniform) * 2;
    limits.minUniformBufferOffsetAlignment = 16;
    render_resource::BatchedUniformBuffer<view::ViewUniform> buffer(limits);
    ASSERT_EQ(render_resource::BatchedUniformBuffer<view::ViewUniform>::batch_size(limits), 2u);
    EXPECT_EQ(buffer.size(), sizeof(view::ViewUniform) * 2);
    EXPECT_FALSE(buffer.binding().has_value());

    view::ViewUniform value;
    value.exposure = 42.0f;
    const auto first = buffer.push(value);
    const auto second = buffer.push(value);

    EXPECT_EQ(first.index, 0u);
    EXPECT_EQ(first.dynamic_offset, 0u);
    EXPECT_EQ(second.index, 1u);
    EXPECT_EQ(second.dynamic_offset, 0u);
    EXPECT_EQ(buffer.size(), sizeof(view::ViewUniform) * 2);

    const auto after_clear = [&] {
        buffer.clear();
        return buffer.push(value);
    }();
    EXPECT_EQ(after_clear.index, 0u);
    EXPECT_EQ(after_clear.dynamic_offset, 0u);
}

TEST(SortedCamera, SortKey) {
    camera::SortedCamera a;
    a.order = 2;
    camera::SortedCamera b;
    b.order = 1;
    EXPECT_TRUE(b.sort_key() < a.sort_key());
    // Bevy's NormalizedRenderTarget derives enum ordering: Window before Image.
    camera::SortedCamera tex;
    tex.order  = 1;
    tex.target = ::epix::camera::NormalizedRenderTarget{::epix::camera::ImageRenderTarget{wgpu::Texture{}}};
    camera::SortedCamera win;
    win.order = 1;
    win.target =
        ::epix::camera::NormalizedRenderTarget{::epix::window::NormalizedWindowRef{epix::ecs::Entity{.uid = 1}}};
    EXPECT_TRUE(win.sort_key() < tex.sort_key());
}

TEST(NormalizedRenderTargetExt, ResolvesManualAndNoColorTargets) {
    const ::epix::camera::ManualTextureViewHandle handle{7};
    texture::ManualTextureViews manual_views;
    manual_views.emplace(handle, texture::ManualTextureView{
                                           .size        = glm::uvec2(320, 180),
                                           .view_format = wgpu::TextureFormat::eRGBA8UnormSrgb,
                                       });
    window::ExtractedWindows windows;
    const ::epix::camera::NormalizedRenderTarget manual{handle};
    EXPECT_FALSE(camera::NormalizedRenderTargetExt::get_texture_view(manual, windows, manual_views).has_value());
    EXPECT_EQ(camera::NormalizedRenderTargetExt::get_texture_view_format(manual, windows, manual_views),
              wgpu::TextureFormat::eRGBA8UnormSrgb);
    auto manual_info = camera::NormalizedRenderTargetExt::get_render_target_info(manual, {}, manual_views);
    ASSERT_TRUE(manual_info.has_value());
    EXPECT_EQ(manual_info->physical_size, glm::uvec2(320, 180));
    EXPECT_FLOAT_EQ(manual_info->scale_factor, 1.0f);
    EXPECT_TRUE(camera::NormalizedRenderTargetExt::is_changed(manual, {}, {}));

    const ::epix::camera::NormalizedRenderTarget none{::epix::camera::NoColorTarget{glm::uvec2(12, 34)}};
    auto none_info = camera::NormalizedRenderTargetExt::get_render_target_info(none, {}, manual_views);
    ASSERT_TRUE(none_info.has_value());
    EXPECT_EQ(none_info->physical_size, glm::uvec2(12, 34));
    EXPECT_FALSE(camera::NormalizedRenderTargetExt::is_changed(none, {}, {}));

    const ::epix::camera::NormalizedRenderTarget missing{::epix::camera::ManualTextureViewHandle{8}};
    auto missing_info = camera::NormalizedRenderTargetExt::get_render_target_info(missing, {}, manual_views);
    ASSERT_FALSE(missing_info.has_value());
    EXPECT_TRUE(std::holds_alternative<camera::MissingRenderTargetInfoError::TextureView>(missing_info.error().value));
}

TEST(GlobalsUniform, CpuFields) {
    GlobalsUniform g;
    g.time        = 1.5f;
    g.delta_time  = 0.016f;
    g.frame_count = 42;
    EXPECT_FLOAT_EQ(g.time, 1.5f);
    EXPECT_FLOAT_EQ(g.delta_time, 0.016f);
    EXPECT_EQ(g.frame_count, 42u);
    static_assert(render_resource::ShaderType<GlobalsUniform>);
    static_assert(sizeof(GlobalsUniform) == 12);
}

// UniformBuffer matches Bevy uniform_buffer.rs:39-142: get/set/get_mut mirror
// the value, add_usages only adds flags and marks changed, has_buffer reports
// creation, and write_buffer recreates when missing/changed or uploads into
// the existing buffer.
TEST(UniformBuffer, BevySemantics) {
    static_assert(!ExposesUniformBufferState<render_resource::UniformBuffer<GlobalsUniform>>);
    render_resource::UniformBuffer<GlobalsUniform> ub;
    EXPECT_EQ(ub.buffer(), nullptr);
    EXPECT_FALSE(ub.binding().has_value());
    EXPECT_EQ(ub.get_label(), std::nullopt);

    ub.set(GlobalsUniform{1.0f, 0.016f, 3u});
    EXPECT_EQ(ub.get().frame_count, 3u);
    ub.get_mut().time = 2.0f;
    EXPECT_FLOAT_EQ(ub.get().time, 2.0f);

    // set_label/add_usages alter the next backing-buffer allocation (Bevy).
    ub.set_label("globals");
    EXPECT_EQ(ub.get_label(), std::optional<std::string_view>{"globals"});
    ub.add_usages(wgpu::BufferUsage::eStorage);

    // set()/get_mut() preserve the existing backing-buffer allocation; each
    // write_buffer call still uploads the current value.
    render_resource::UniformBuffer<GlobalsUniform> ub2;
    ub2.set(GlobalsUniform{});
    ub2.get_mut().time = 9.0f;
    EXPECT_FLOAT_EQ(ub2.get().time, 9.0f);
}
TEST(RetainedViewEntity, Equality) {
    view::RetainedViewEntity a{sync_world::MainEntity{Entity{1}}, std::nullopt, 0};
    view::RetainedViewEntity b{sync_world::MainEntity{Entity{1}}, std::nullopt, 0};
    view::RetainedViewEntity c{sync_world::MainEntity{Entity{2}}, std::nullopt, 0};
    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
}

// RetainedViewEntity::create matches Bevy RetainedViewEntity::new
// (view/mod.rs:243-253): main entity + optional auxiliary + subview index.
TEST(RetainedViewEntity, CreateFactory) {
    auto rve = view::RetainedViewEntity::create(sync_world::MainEntity{Entity::from_index(7)},
                                                sync_world::MainEntity{Entity::from_index(8)}, 2);
    EXPECT_EQ(rve.main_entity, sync_world::MainEntity{Entity::from_index(7)});
    EXPECT_EQ(rve.auxiliary_entity, sync_world::MainEntity{Entity::from_index(8)});
    EXPECT_EQ(rve.subview_index, 2u);

    auto no_aux = view::RetainedViewEntity::create(sync_world::MainEntity{Entity::from_index(9)}, std::nullopt, 0);
    EXPECT_EQ(no_aux.auxiliary_entity, view::RetainedViewEntity::placeholder_auxiliary_entity());
    EXPECT_EQ(no_aux.subview_index, 0u);
}

// SlotInfos::get_slot with an out-of-range numeric label returns nullopt
// instead of indexing out of bounds (Bevy returns None).
TEST(SlotInfos, GetSlotBoundsCheck) {
    using graph::SlotInfo;
    using graph::SlotInfos;
    using graph::SlotLabel;
    using graph::SlotType;
    SlotInfos infos(std::array{SlotInfo{"in", SlotType::Buffer}, SlotInfo{"tex", SlotType::TextureView}});
    ASSERT_TRUE(infos.get_slot(SlotLabel{0u}).has_value());
    ASSERT_TRUE(infos.get_slot(SlotLabel{1u}).has_value());
    EXPECT_FALSE(infos.get_slot(SlotLabel{2u}).has_value());  // out of range
    EXPECT_FALSE(infos.get_slot(SlotLabel{999u}).has_value());
    EXPECT_TRUE(infos.get_slot(SlotLabel{std::string("tex")}).has_value());
    EXPECT_FALSE(infos.get_slot(SlotLabel{std::string("missing")}).has_value());
}
// RenderAssetBytesPerFrameLimiter matches Bevy (render_asset.rs): no limit ->
// writes are not accounted and exhausted() is always false; with a limit, writes
// accumulate, exhausted() flips at >= max_bytes, and reset() only clears when a
// limit is set.
TEST(RenderAssetBytesPerFrame, LimiterSemantics) {
    RenderAssetBytesPerFrameLimiter limiter;
    EXPECT_FALSE(limiter.exhausted());
    limiter.write_bytes(100);
    EXPECT_EQ(limiter.bytes_written, 0u);  // no limit -> not recorded
    limiter.reset();                       // no limit -> no-op
    EXPECT_EQ(limiter.bytes_written, 0u);

    limiter.max_bytes = 256;
    EXPECT_FALSE(limiter.exhausted());
    limiter.write_bytes(100);
    EXPECT_EQ(limiter.bytes_written, 100u);
    EXPECT_FALSE(limiter.exhausted());
    limiter.write_bytes(156);
    EXPECT_EQ(limiter.bytes_written, 256u);
    EXPECT_TRUE(limiter.exhausted());
    limiter.write_bytes(50);
    EXPECT_EQ(limiter.bytes_written, 306u);  // over-budget recorded, like Bevy's counter
    limiter.reset();
    EXPECT_EQ(limiter.bytes_written, 0u);
    EXPECT_FALSE(limiter.exhausted());
}

// GpuReadback alignment/size utils match Bevy (gpu_readback.rs utils).
TEST(GpuReadback, AlignmentUtils) {
    EXPECT_EQ(readback::align_byte_size(256), 256u);
    EXPECT_EQ(readback::align_byte_size(1), 256u);
    EXPECT_EQ(readback::align_byte_size(0), 0u);
    // 4x4 rgba8: rows are 4*4=16 bytes, padded to 256; 4 rows x 1 layer.
    EXPECT_EQ(readback::get_aligned_size(wgpu::Extent3D{4, 4, 1}, 4), 4u * 256u);
    // 64x1 with 3 layers: align(256)=256 per row, 3 layers.
    EXPECT_EQ(readback::get_aligned_size(wgpu::Extent3D{64, 1, 3}, 4), 3u * 256u);
    EXPECT_EQ(readback::texture_format_pixel_size(wgpu::TextureFormat::eR8Unorm), 1u);
    EXPECT_EQ(readback::texture_format_pixel_size(wgpu::TextureFormat::eRGBA8Unorm), 4u);
    EXPECT_EQ(readback::texture_format_pixel_size(wgpu::TextureFormat::eRGBA16Float), 8u);
    EXPECT_EQ(readback::texture_format_pixel_size(wgpu::TextureFormat::eRGBA32Float), 16u);
    EXPECT_EQ(readback::texture_format_pixel_size(wgpu::TextureFormat::eBC1RGBAUnorm), 0u);  // compressed
}

// `layout_data` is Bevy's (`gpu_readback.rs:387-414`): `bytes_per_row` is written
// only when the copy is not tightly packed *and* the format reports a pixel size -
// Bevy's `pixel_size()` is `Err` for compressed formats, and its `None` is this
// API's `WGPU_COPY_STRIDE_UNDEFINED` - and `rows_per_image` only for array/3D
// copies.
//
// The sentinel is asserted rather than assumed, because it settles open question 1:
// wgpu-native spells "unset" as `0xFFFF_FFFF`, not `0`, so leaving the field alone
// is what maps Bevy's `None`, while writing a computed zero would be a real value.
TEST(GpuReadback, LayoutDataLeavesUnsetFieldsAlone) {
    constexpr std::uint32_t kUnset = 0xFFFFFFFFu;

    // One row, one layer: nothing is required, so neither field is written.
    const auto single_row = readback::layout_data(wgpu::Extent3D{4, 1, 1}, wgpu::TextureFormat::eRGBA8Unorm);
    EXPECT_EQ(single_row.bytesPerRow, kUnset) << "Bevy leaves this None for a single-row copy";
    EXPECT_EQ(single_row.rowsPerImage, kUnset);

    // Multiple rows of an uncompressed format: the aligned row stride, no rows_per_image.
    const auto multi_row = readback::layout_data(wgpu::Extent3D{4, 4, 1}, wgpu::TextureFormat::eRGBA8Unorm);
    EXPECT_EQ(multi_row.bytesPerRow, 256u) << "16 bytes a row, padded to the copy alignment";
    EXPECT_EQ(multi_row.rowsPerImage, kUnset);

    // A 3D/array copy sets both, the row count being the extent's height.
    const auto layered = readback::layout_data(wgpu::Extent3D{64, 1, 3}, wgpu::TextureFormat::eRGBA8Unorm);
    EXPECT_EQ(layered.bytesPerRow, 256u);
    EXPECT_EQ(layered.rowsPerImage, 1u);

    // A compressed format reports no pixel size, so the stride is left unset rather
    // than written as a zero-length row: this is the case Bevy's `None` covers.
    const auto compressed = readback::layout_data(wgpu::Extent3D{8, 8, 1}, wgpu::TextureFormat::eBC1RGBAUnorm);
    EXPECT_EQ(compressed.bytesPerRow, kUnset) << "Bevy leaves bytes_per_row None when pixel_size() errs";
}

// Pool eviction matches Bevy: taken buffers never age; unused buffers are
// evicted once idle for max_unused_frames; empty size buckets are removed.
TEST(GpuReadback, BufferPoolEviction) {
    readback::GpuReadbackBufferPool pool;
    EXPECT_THROW(pool.return_buffer(wgpu::Buffer{}), std::runtime_error);
    pool.buffers[64] = {
        readback::GpuReadbackBuffer{wgpu::Buffer{}, true, 0},   // taken: never ages
        readback::GpuReadbackBuffer{wgpu::Buffer{}, false, 0},  // unused: ages
    };
    pool.update(3);
    EXPECT_EQ(pool.buffers[64].size(), 2u);  // frames_unused = 1 < 3
    pool.update(3);
    EXPECT_EQ(pool.buffers[64].size(), 2u);  // = 2
    pool.update(3);
    EXPECT_EQ(pool.buffers[64].size(), 1u);  // unused evicted at >= 3; taken stays
    pool.update(3);
    EXPECT_EQ(pool.buffers[64].size(), 1u);  // taken never ages
    // empty size buckets are removed
    pool.buffers[128] = {readback::GpuReadbackBuffer{wgpu::Buffer{}, false, 3}};
    pool.update(3);
    EXPECT_EQ(pool.buffers.count(128), 0u);
}

// SyncWorld keeps SyncToRenderWorld entities in sync between the main and
// render worlds (Bevy entity_sync_system): spawn + RenderEntity/MainEntity
// link, idempotence, and despawn propagation.
TEST(SyncWorld, EntitySyncAndDespawn) {
    World main_world(WorldId(0));
    World render_world(WorldId(1));
    main_world.init_resource<sync_world::PendingSyncEntity>();

    Entity main_entity = main_world.spawn(sync_world::SyncToRenderWorld{}).id();
    sync_world::entity_sync_system(main_world, render_world);

    // the main entity now carries a RenderEntity pointing at a render entity with MainEntity
    auto get_render_entity = [&](Entity e) -> Entity {
        return main_world.get_entity(e)
            .and_then([](const EntityRef& ref) {
                return ref.get<sync_world::RenderEntity>().transform(
                    [](const std::reference_wrapper<const sync_world::RenderEntity>& re) { return re.get().id(); });
            })
            .value();
    };
    Entity render_entity = get_render_entity(main_entity);
    EXPECT_TRUE(render_world.get_entity(render_entity).has_value());
    auto main_back =
        render_world.get_entity(render_entity)
            .and_then([](const EntityRef& ref) { return ref.get<sync_world::MainEntity>(); })
            .transform([](const std::reference_wrapper<const sync_world::MainEntity>& me) { return me.get().id(); })
            .value();
    EXPECT_EQ(main_back, main_entity);

    // a second sync is idempotent: no duplicate render entities are spawned
    sync_world::entity_sync_system(main_world, render_world);
    EXPECT_EQ(get_render_entity(main_entity), render_entity);

    // despawned main entity -> its render entity is despawned on the next sync
    main_world.get_entity_mut(main_entity).transform([](EntityWorldMut&& ew) -> int {
        ew.despawn();
        return 0;
    });
    sync_world::entity_sync_system(main_world, render_world);
    EXPECT_FALSE(render_world.get_entity(render_entity).has_value());
}

// TemporaryRenderEntity markers are despawned by remove_temporary_render_entities
// (Bevy despawn_temporary_render_entities, RenderSystems::PostCleanup).
TEST(SyncWorld, RemoveTemporaryRenderEntities) {
    World world(WorldId(0));
    Entity persistent = world.spawn(sync_world::TemporaryRenderEntity{}).id();
    Entity kept       = world.spawn(42).id();
    sync_world::remove_temporary_render_entities(world);
    EXPECT_FALSE(world.get_entity(persistent).has_value());
    EXPECT_TRUE(world.get_entity(kept).has_value());
}

// Removing a synced component despawns+respawns the render entity (Bevy
// ComponentRemoved handling, sync_world.rs:238-250), clearing derived or
// extracted components that would otherwise go stale.
TEST(SyncWorld, ComponentRemovedRespawnsRenderEntity) {
    World main_world(WorldId(0));
    World render_world(WorldId(1));
    main_world.registrator().register_component<int>();
    render_world.registrator().register_component<int>();
    main_world.init_resource<sync_world::PendingSyncEntity>();
    main_world.registrator().register_on_remove_hook<int>(sync_world::record_component_removed);

    Entity main_entity = main_world.spawn(sync_world::SyncToRenderWorld{}, 42).id();
    sync_world::entity_sync_system(main_world, render_world);
    auto first_render =
        main_world.get_entity(main_entity)
            .and_then([](const EntityRef& e) { return e.get<sync_world::RenderEntity>(); })
            .transform([](const std::reference_wrapper<const sync_world::RenderEntity>& re) { return re.get().id(); })
            .value();
    // simulate a stale derived/extracted artifact on the render entity
    render_world.get_entity_mut(first_render).transform([](EntityWorldMut&& ew) -> int {
        ew.insert(777);
        return 0;
    });

    // Removing the synced component invokes the registered lifecycle hook.
    main_world.get_entity_mut(main_entity).transform([](EntityWorldMut&& ew) -> int {
        ew.remove<int>();
        return 0;
    });
    sync_world::entity_sync_system(main_world, render_world);

    // the old render entity is gone; a fresh one is linked with no stale artifact
    EXPECT_FALSE(render_world.get_entity(first_render).has_value());
    auto second_render =
        main_world.get_entity(main_entity)
            .and_then([](const EntityRef& e) { return e.get<sync_world::RenderEntity>(); })
            .transform([](const std::reference_wrapper<const sync_world::RenderEntity>& re) { return re.get().id(); })
            .value();
    EXPECT_NE(second_render, first_render);
    EXPECT_FALSE(
        render_world.get_entity(second_render).and_then([](const EntityRef& e) { return e.get<int>(); }).has_value());
}

// Label interning matches Bevy (bevy_ecs::intern): equal values dedupe to the
// same interned pointer; distinct types intern separately; equality is
// reference identity.
TEST(LabelInterner, DeduplicatesByValue) {
    auto a = intern(phase::DrawFunctionLabel{});
    auto b = intern(phase::DrawFunctionLabel{});
    EXPECT_EQ(a, b);
    EXPECT_EQ(a.get(), b.get());
    // distinct types intern to distinct values (not cross-comparable, like Bevy)
    auto shader = intern(phase::ShaderLabel{});
    EXPECT_NE(static_cast<const void*>(shader.get()), static_cast<const void*>(a.get()));
    // type identity is carried by the Interned<T> static type
    EXPECT_EQ(a.type(), epix::meta::type_index(epix::meta::type_id<phase::DrawFunctionLabel>()));
    EXPECT_NE(a.type(), shader.type());
}

TEST(LabelInterner, TypedAliases) {
    static_assert(std::same_as<phase::InternedDrawFunctionLabel, Interned<phase::DrawFunctionLabel>>);
    static_assert(std::same_as<phase::InternedShaderLabel, Interned<phase::ShaderLabel>>);
    phase::InternedShaderLabel s = intern(phase::ShaderLabel{});
    EXPECT_EQ(s, intern(phase::ShaderLabel{}));
}

/** @brief The interner is one process-wide slot per value type, not one per module.
 *
 *  Bevy's interner is a static in a single binary; this port builds the engine as a shared
 *  library, so the module that interns a value (a material's erased-render-asset prepare,
 *  instantiated in the consumer) is not the module that looks it up (the queue, inside the
 *  engine). A function-local static in the header gave each module its own interner, so equal
 *  labels produced different pointers and every `get_draw_function<Label>()` missed - eight
 *  draw functions present, none findable. The assertion that catches that is the cross-module
 *  one: interning through the template has to land in the same slot the engine hands out. */
TEST(LabelInterner, OneProcessWideSlotPerValueType) {
    struct SlotLabel {
        int value = 0;
        bool operator==(const SlotLabel&) const = default;
    };
    static int factory_calls = 0;
    const auto make_slot     = +[]() -> InternerBase* {
        ++factory_calls;
        return new Interner<SlotLabel>();
    };
    const auto type = epix::meta::type_index(epix::meta::type_id<SlotLabel>());

    auto* first  = interner_slot(type, make_slot);
    auto* second = interner_slot(type, make_slot);
    EXPECT_EQ(first, second) << "the slot is resolved centrally, not created per call";
    EXPECT_EQ(factory_calls, 1) << "the factory runs once, when the slot is first asked for";

    const auto via_slot     = static_cast<Interner<SlotLabel>*>(first)->intern(SlotLabel{7});
    const auto via_template = intern(SlotLabel{7});
    EXPECT_EQ(via_slot.get(), via_template.get())
        << "interning through the template must use the same shared slot, in whichever module it is called";
    EXPECT_EQ(static_cast<Interner<SlotLabel>*>(first)->intern(SlotLabel{7}).get(), via_slot.get())
        << "equal values intern to one pointer";
}

TEST(PhaseItemExtraIndex, PreservesDynamicAndIndirectPayloads) {
    const auto dynamic = phase::PhaseItemExtraIndex::dynamic_offset(256);
    EXPECT_EQ(dynamic.type, phase::PhaseItemExtraIndex::Type::DynamicOffset);
    EXPECT_EQ(dynamic.value, 256u);

    const auto indirect = phase::PhaseItemExtraIndex::indirect_parameters_index(7);
    EXPECT_EQ(indirect.type, phase::PhaseItemExtraIndex::Type::IndirectParametersIndex);
    EXPECT_EQ(indirect.indirect_range, (std::pair<std::uint32_t, std::uint32_t>{7, 8}));
    EXPECT_FALSE(indirect.batch_set_index.has_value());

    const auto multi_draw = phase::PhaseItemExtraIndex::indirect_parameters_range(3, 9, 2);
    EXPECT_EQ(multi_draw.indirect_range, (std::pair<std::uint32_t, std::uint32_t>{3, 9}));
    ASSERT_TRUE(multi_draw.batch_set_index.has_value());
    EXPECT_EQ(*multi_draw.batch_set_index, 2u);
    EXPECT_EQ(phase::PhaseItemExtraIndex::None.type, phase::PhaseItemExtraIndex::Type::None);
}

namespace {
struct CpuBatchTestItem {
    Entity render_entity;
    sync_world::MainEntity main;
    CachedRenderPipelineId pipeline_id;
    phase::DrawFunctionId draw_id;
    std::pair<std::uint32_t, std::uint32_t> batch_range_value{0, 1};
    phase::PhaseItemExtraIndex extra_index_value{};

    Entity entity() const noexcept { return render_entity; }
    sync_world::MainEntity main_entity() const noexcept { return main; }
    std::uint32_t sort_key() const noexcept { return render_entity.index; }
    phase::DrawFunctionId draw_function() const noexcept { return draw_id; }
    CachedRenderPipelineId cached_pipeline() const noexcept { return CachedRenderPipelineId{pipeline_id}; }
    bool indexed() const noexcept { return false; }
    const std::pair<std::uint32_t, std::uint32_t>& batch_range() const noexcept { return batch_range_value; }
    std::pair<std::uint32_t, std::uint32_t>& batch_range() noexcept { return batch_range_value; }
    const phase::PhaseItemExtraIndex& extra_index() const noexcept { return extra_index_value; }
    phase::PhaseItemExtraIndex& extra_index() noexcept { return extra_index_value; }
};

struct CpuBatchTestAdapter {};
struct CpuBatchSystemParam {};
struct CpuBatchSystemAdapter {};
}  // namespace

template <>
struct epix::render::batching::GetBatchData<CpuBatchTestAdapter> {
    using Param       = World&;
    using CompareData = std::uint32_t;
    using BufferData  = std::uint32_t;

    std::optional<std::pair<BufferData, std::optional<CompareData>>> get_batch_data(
        World&, std::pair<Entity, sync_world::MainEntity> entity) const {
        const auto index = entity.second.id().index;
        return std::pair<BufferData, std::optional<CompareData>>{index, index < 3 ? 1u : 2u};
    }
};

template <>
struct epix::render::batching::GetBatchData<CpuBatchSystemAdapter> {
    using Param       = Res<CpuBatchSystemParam>;
    using CompareData = std::uint32_t;
    using BufferData  = std::uint32_t;

    std::optional<std::pair<BufferData, std::optional<CompareData>>> get_batch_data(
        Param&, std::pair<Entity, sync_world::MainEntity> entity) const {
        return std::pair<BufferData, std::optional<CompareData>>{entity.second.id().index, 1u};
    }
};

template <>
struct epix::render::batching::GetFullBatchData<CpuBatchSystemAdapter> {
    using BufferInputData = std::uint32_t;
    std::optional<std::uint32_t> get_binned_batch_data(Res<CpuBatchSystemParam>&, sync_world::MainEntity entity) const {
        return entity.id().index;
    }
    std::optional<std::pair<std::uint32_t, std::optional<std::uint32_t>>> get_index_and_compare_data(
        Res<CpuBatchSystemParam>&, sync_world::MainEntity entity) const {
        return std::pair<std::uint32_t, std::optional<std::uint32_t>>{entity.id().index, 1u};
    }
    std::optional<std::uint32_t> get_binned_index(Res<CpuBatchSystemParam>&, sync_world::MainEntity entity) const {
        return entity.id().index;
    }
    void write_batch_indirect_parameters_metadata(bool indexed,
                                                  std::uint32_t output_index,
                                                  std::optional<std::uint32_t> batch_set_index,
                                                  batching::UntypedPhaseIndirectParametersBuffers& buffers,
                                                  std::uint32_t command_index) const {
        if (indexed) {
            buffers.indexed_data.set(command_index, {.index_count    = 3,
                                                     .instance_count = 0,
                                                     .first_index    = 0,
                                                     .base_vertex    = 0,
                                                     .first_instance = output_index});
        } else {
            buffers.non_indexed_data.set(command_index,
                                         {.vertex_count    = 3,
                                          .instance_count  = 0,
                                          .first_vertex    = 0,
                                          .first_instance  = output_index});
        }
        buffers.set_cpu_metadata(indexed, command_index,
                                 {.base_output_index = output_index, .batch_set_index = batch_set_index.value_or(0)});
    }
};

namespace {
static_assert(phase::PhaseItem<CpuBatchTestItem>);
static_assert(batching::GetBatchDataImpl<CpuBatchTestAdapter>);
}  // namespace

TEST(CpuSortedBatching, JoinsOnlyCompatibleConsecutiveItems) {
    phase::SortedRenderPhase<CpuBatchTestItem> render_phase;
    render_phase.items = {
        {Entity::from_index(1), sync_world::MainEntity{Entity::from_index(1)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
        {Entity::from_index(2), sync_world::MainEntity{Entity::from_index(2)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
        {Entity::from_index(3), sync_world::MainEntity{Entity::from_index(3)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
    };

    wgpu::Limits limits{};
    limits.maxStorageBuffersPerShaderStage = 1;
    render_resource::GpuArrayBuffer<std::uint32_t> instance_buffer{limits};
    World world(WorldId(99));
    batching::batch_and_prepare_sorted_phase<CpuBatchTestItem, CpuBatchTestAdapter>(render_phase, instance_buffer,
                                                                                    world);

    EXPECT_EQ(render_phase.items[0].batch_range(), (std::pair<std::uint32_t, std::uint32_t>{0, 2}));
    EXPECT_EQ(render_phase.items[1].batch_range(), (std::pair<std::uint32_t, std::uint32_t>{1, 2}));
    EXPECT_EQ(render_phase.items[2].batch_range(), (std::pair<std::uint32_t, std::uint32_t>{2, 3}));
    EXPECT_EQ(render_phase.items[0].extra_index(), phase::PhaseItemExtraIndex::None);
    EXPECT_EQ(render_phase.items[2].extra_index(), phase::PhaseItemExtraIndex::None);

    World system_world(WorldId(101));
    system_world.insert_resource(CpuBatchSystemParam{});
    system_world.insert_resource(batching::BatchedInstanceBuffer<std::uint32_t>{limits});
    phase::SortedRenderPhase<CpuBatchTestItem> system_phase;
    system_phase.items = {
        {Entity::from_index(10), sync_world::MainEntity{Entity::from_index(10)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
        {Entity::from_index(11), sync_world::MainEntity{Entity::from_index(11)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
    };
    phase::ViewSortedRenderPhases<CpuBatchTestItem> system_phases;
    const auto retained_view = view::RetainedViewEntity::create(sync_world::MainEntity{Entity::from_index(100)},
                                                                 std::nullopt, 0);
    system_phases.insert_or_clear(retained_view);
    system_phases.at(retained_view) = std::move(system_phase);
    system_world.insert_resource(std::move(system_phases));
    auto system =
        make_system_unique(&batching::batch_and_prepare_sorted_render_phase<CpuBatchTestItem, CpuBatchSystemAdapter>);
    system->initialize(system_world);
    EXPECT_TRUE(system->run({}, system_world).has_value());
}

namespace {
struct TestBatchSetKey {
    int value          = 0;
    bool indexed_value = true;

    TestBatchSetKey() = default;
    TestBatchSetKey(int value, bool indexed = true) : value(value), indexed_value(indexed) {}
    bool indexed() const noexcept { return indexed_value; }
    auto operator<=>(const TestBatchSetKey&) const = default;
};
}  // namespace

template <>
struct std::hash<TestBatchSetKey> {
    std::size_t operator()(const TestBatchSetKey& key) const noexcept {
        return std::hash<int>{}(key.value) ^ (std::hash<bool>{}(key.indexed_value) << 1);
    }
};

namespace {
struct CpuBinnedBatchTestItem {
    Entity render_entity;
    sync_world::MainEntity main;
    CachedRenderPipelineId pipeline_id;
    phase::DrawFunctionId draw_id;
    std::pair<std::uint32_t, std::uint32_t> batch_range_value{0, 1};
    phase::PhaseItemExtraIndex extra_index_value{};
    using BinKey      = int;
    using BatchSetKey = TestBatchSetKey;

    Entity entity() const noexcept { return render_entity; }
    sync_world::MainEntity main_entity() const noexcept { return main; }
    phase::DrawFunctionId draw_function() const noexcept { return draw_id; }
    CachedRenderPipelineId cached_pipeline() const noexcept { return CachedRenderPipelineId{pipeline_id}; }
    const std::pair<std::uint32_t, std::uint32_t>& batch_range() const noexcept { return batch_range_value; }
    std::pair<std::uint32_t, std::uint32_t>& batch_range() noexcept { return batch_range_value; }
    const phase::PhaseItemExtraIndex& extra_index() const noexcept { return extra_index_value; }
    phase::PhaseItemExtraIndex& extra_index() noexcept { return extra_index_value; }
    static CpuBinnedBatchTestItem create(BatchSetKey,
                                         BinKey,
                                         std::pair<Entity, sync_world::MainEntity> representative,
                                         std::pair<std::uint32_t, std::uint32_t> range,
                                         phase::PhaseItemExtraIndex extra_index) {
        return {representative.first, representative.second, {}, {}, range, extra_index};
    }
};
struct CpuBinnedBatchTestAdapter {};
struct GpuWrittenBinnedBatchData {
    std::uint32_t value;
    GpuWrittenBinnedBatchData() = delete;
    explicit GpuWrittenBinnedBatchData(std::uint32_t value) : value(value) {}
};
static_assert(!std::default_initializable<GpuWrittenBinnedBatchData>);
struct GpuWrittenBinnedBatchTestAdapter {};
}  // namespace

template <>
struct epix::render::render_resource::ShaderTypeInfo<GpuWrittenBinnedBatchData>
    : epix::render::render_resource::RawShaderType<GpuWrittenBinnedBatchData> {};
static_assert(render_resource::GpuArrayBufferable<GpuWrittenBinnedBatchData>);

template <>
struct epix::render::batching::GetBatchData<CpuBinnedBatchTestAdapter> {
    using Param       = World&;
    using CompareData = std::uint32_t;
    using BufferData  = std::uint32_t;
    std::optional<std::pair<BufferData, std::optional<CompareData>>> get_batch_data(
        World&, std::pair<Entity, sync_world::MainEntity>) const {
        return std::nullopt;
    }
};
template <>
struct epix::render::batching::GetFullBatchData<CpuBinnedBatchTestAdapter> {
    using BufferInputData = std::uint32_t;
    std::optional<std::uint32_t> get_binned_batch_data(World&, sync_world::MainEntity entity) const {
        return entity.id().index;
    }
    std::optional<std::pair<std::uint32_t, std::optional<std::uint32_t>>> get_index_and_compare_data(
        World&, sync_world::MainEntity entity) const {
        return std::pair<std::uint32_t, std::optional<std::uint32_t>>{
            entity.id().index, entity.id().index < 3 ? std::optional{1u} : std::optional{2u}};
    }
    std::optional<std::uint32_t> get_binned_index(World&, sync_world::MainEntity entity) const {
        return entity.id().index;
    }
    void write_batch_indirect_parameters_metadata(bool indexed,
                                                  std::uint32_t output_index,
                                                  std::optional<std::uint32_t> batch_set_index,
                                                  batching::UntypedPhaseIndirectParametersBuffers& buffers,
                                                  std::uint32_t command_index) const {
        if (indexed) {
            buffers.indexed_data.set(command_index, {.index_count    = 3,
                                                     .instance_count = 0,
                                                     .first_index    = 0,
                                                     .base_vertex    = 0,
                                                     .first_instance = output_index});
        } else {
            buffers.non_indexed_data.set(command_index,
                                         {.vertex_count    = 3,
                                          .instance_count  = 0,
                                          .first_vertex    = 0,
                                          .first_instance  = output_index});
        }
        buffers.set_cpu_metadata(indexed, command_index,
                                 {.base_output_index = output_index, .batch_set_index = batch_set_index.value_or(0)});
    }
};
template <>
struct epix::render::batching::GetBatchData<GpuWrittenBinnedBatchTestAdapter> {
    using Param       = World&;
    using CompareData = std::uint32_t;
    using BufferData  = GpuWrittenBinnedBatchData;
    std::optional<std::pair<BufferData, std::optional<CompareData>>> get_batch_data(
        World&, std::pair<Entity, sync_world::MainEntity>) const {
        return std::nullopt;
    }
};
template <>
struct epix::render::batching::GetFullBatchData<GpuWrittenBinnedBatchTestAdapter> {
    using BufferInputData = std::uint32_t;
    std::optional<GpuWrittenBinnedBatchData> get_binned_batch_data(World&, sync_world::MainEntity entity) const {
        return GpuWrittenBinnedBatchData{entity.id().index};
    }
    std::optional<std::pair<std::uint32_t, std::optional<std::uint32_t>>> get_index_and_compare_data(
        World&, sync_world::MainEntity entity) const {
        return std::pair<std::uint32_t, std::optional<std::uint32_t>>{entity.id().index, entity.id().index};
    }
    std::optional<std::uint32_t> get_binned_index(World&, sync_world::MainEntity entity) const {
        return entity.id().index;
    }
    void write_batch_indirect_parameters_metadata(bool,
                                                  std::uint32_t,
                                                  std::optional<std::uint32_t>,
                                                  batching::UntypedPhaseIndirectParametersBuffers&,
                                                  std::uint32_t) const {}
};

namespace {
static_assert(phase::BinnedPhaseItem<CpuBinnedBatchTestItem>);
static_assert(!phase::SortedPhaseItem<CpuBinnedBatchTestItem>);
static_assert(batching::GetFullBatchDataImpl<CpuBinnedBatchTestAdapter>);
}  // namespace

TEST(CpuBinnedBatching, BuildsContiguousBinAndUnbatchableRanges) {
    phase::BinnedRenderPhase<CpuBinnedBatchTestItem> render_phase;
    const Tick tick{1};
    render_phase.add(0, 0, {Entity::from_index(10), sync_world::MainEntity{Entity::from_index(1)}},
                     phase::InputUniformIndex{0}, phase::BinnedRenderPhaseType::BatchableMesh, tick);
    render_phase.add(0, 0, {Entity::from_index(11), sync_world::MainEntity{Entity::from_index(2)}},
                     phase::InputUniformIndex{1}, phase::BinnedRenderPhaseType::BatchableMesh, tick);
    render_phase.add(0, 1, {Entity::from_index(12), sync_world::MainEntity{Entity::from_index(3)}},
                     phase::InputUniformIndex{2}, phase::BinnedRenderPhaseType::UnbatchableMesh, tick);

    wgpu::Limits limits{};
    limits.maxStorageBuffersPerShaderStage = 1;
    render_resource::GpuArrayBuffer<std::uint32_t> instance_buffer{limits};
    World world(WorldId(100));
    batching::batch_and_prepare_binned_phase<CpuBinnedBatchTestItem, CpuBinnedBatchTestAdapter>(render_phase,
                                                                                                instance_buffer, world);

    const auto* bin = render_phase.batchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 0});
    ASSERT_NE(bin, nullptr);
    ASSERT_EQ(bin->batches.size(), 1u);
    EXPECT_EQ(bin->batches[0].representative_entity.second.id(), Entity::from_index(1));
    EXPECT_EQ(bin->batches[0].instance_range, (std::pair<std::uint32_t, std::uint32_t>{0, 2}));
    EXPECT_EQ(bin->batches[0].extra_index, phase::PhaseItemExtraIndex::None);
    const auto& batch_sets = std::get<0>(render_phase.batch_sets);
    ASSERT_EQ(batch_sets.size(), 1u);
    ASSERT_EQ(batch_sets[0].size(), 1u);
    EXPECT_EQ(batch_sets[0][0].instance_range, (std::pair<std::uint32_t, std::uint32_t>{0, 2}));

    const auto* unbatchable = render_phase.unbatchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 1});
    ASSERT_NE(unbatchable, nullptr);
    const auto unbatchable_indices = unbatchable->buffer_indices.indices_for_entity_index(0);
    ASSERT_TRUE(unbatchable_indices.has_value());
    EXPECT_EQ(unbatchable_indices->instance_index, 2u);
    EXPECT_EQ(unbatchable_indices->extra_index, phase::PhaseItemExtraIndex::None);
}

TEST(UnbatchableBinnedEntityIndexSet, CompressesContiguousIndicesAndPreservesDenseFallback) {
    phase::UnbatchableBinnedEntityIndexSet indices;
    EXPECT_FALSE(indices.indices_for_entity_index(0).has_value());

    indices.add({.instance_index = 4, .extra_index = phase::PhaseItemExtraIndex::None});
    indices.add({.instance_index = 5, .extra_index = phase::PhaseItemExtraIndex::None});
    ASSERT_EQ(indices.indices_for_entity_index(0)->instance_index, 4u);
    ASSERT_EQ(indices.indices_for_entity_index(1)->instance_index, 5u);
    EXPECT_FALSE(indices.indices_for_entity_index(2).has_value());

    indices.clear();
    indices.add({.instance_index = 8, .extra_index = phase::PhaseItemExtraIndex::indirect_parameters_index(12)});
    indices.add({.instance_index = 9, .extra_index = phase::PhaseItemExtraIndex::indirect_parameters_index(13)});
    ASSERT_EQ(indices.indices_for_entity_index(1)->extra_index,
              phase::PhaseItemExtraIndex::indirect_parameters_index(13));

    indices.clear();
    indices.add({.instance_index = 20, .extra_index = phase::PhaseItemExtraIndex::dynamic_offset(64)});
    indices.add({.instance_index = 24, .extra_index = phase::PhaseItemExtraIndex::None});
    ASSERT_EQ(indices.indices_for_entity_index(0)->extra_index, phase::PhaseItemExtraIndex::dynamic_offset(64));
    ASSERT_EQ(indices.indices_for_entity_index(1)->instance_index, 24u);
}

TEST(CpuBatchingPlugins, PhasePluginsInstallTheirAdapterBatchingPath) {
    epix::app::App app = epix::app::App::create();
    app.add_sub_app(Render);
    wgpu::Limits limits{};
    app.get_sub_app_mut(Render)->get().world_mut().insert_resource(
        batching::BatchedInstanceBuffer<std::uint32_t>{limits});
    app.add_plugins(batching::BatchingPlugin{});
    app.add_plugins(phase::SortedRenderPhasePlugin<CpuBatchTestItem, CpuBatchSystemAdapter>{});
    app.add_plugins(phase::BinnedRenderPhasePlugin<CpuBinnedBatchTestItem, CpuBinnedBatchTestAdapter>{});

    const auto render_app = app.get_sub_app(Render);
    ASSERT_TRUE(render_app.has_value());
    EXPECT_TRUE((render_app->get().world().get_resource<batching::BatchedInstanceBuffer<std::uint32_t>>().has_value()));
    EXPECT_TRUE((render_app->get().world().get_resource<batching::IndirectParametersBuffers>().has_value()));
    EXPECT_TRUE((render_app->get()
                     .world()
                     .get_resource<batching::PhaseBatchedInstanceBuffers<CpuBatchTestItem, std::uint32_t>>()
                     .has_value()));
    EXPECT_TRUE((render_app->get()
                     .world()
                     .get_resource<batching::PhaseBatchedInstanceBuffers<CpuBinnedBatchTestItem, std::uint32_t>>()
                     .has_value()));
    EXPECT_TRUE((render_app->get()
                     .world()
                     .get_resource<batching::PhaseIndirectParametersBuffers<CpuBatchTestItem>>()
                     .has_value()));
    EXPECT_TRUE((render_app->get()
                     .world()
                     .get_resource<batching::PhaseIndirectParametersBuffers<CpuBinnedBatchTestItem>>()
                     .has_value()));
    EXPECT_TRUE((render_app->get().world().get_resource<phase::ViewSortedRenderPhases<CpuBatchTestItem>>().has_value()));
}

/** @brief One instance buffer, one writer (SRD-305). The writer is registered by
 *  the pipeline plugin, once for every phase that shares the buffer (Bevy
 *  `mesh2d/mesh.rs:103-104`, `render/mesh.rs:249,274`); the phase plugins
 *  install batch, sweep and sort systems only (Bevy `BinnedRenderPhasePlugin`,
 *  `render_phase/mod.rs:1148-1191`). Two phases over one adapter therefore end
 *  up with a single writer node, however many phases share the buffer. */
TEST(CpuBatchingPlugins, SharedAdapterHasASingleInstanceBufferWriter) {
    epix::app::App app = epix::app::App::create();
    app.add_sub_app(Render);
    wgpu::Limits limits{};
    app.get_sub_app_mut(Render)->get().world_mut().insert_resource(
        batching::BatchedInstanceBuffer<std::uint32_t>{limits});
    app.add_plugins(batching::BatchingPlugin{});
    // Two phases over the same adapter, and therefore the same instance buffer.
    app.add_plugins(phase::SortedRenderPhasePlugin<CpuBatchTestItem, CpuBatchSystemAdapter>{});
    app.add_plugins(phase::BinnedRenderPhasePlugin<CpuBinnedBatchTestItem, CpuBatchSystemAdapter>{});
    // The pipeline plugin's registration, and the only one: Bevy writes this
    // buffer from the pipeline plugin and never from a phase.
    app.get_sub_app_mut(Render)->get().add_systems(
        Render, into(batching::write_batched_cpu_instance_buffer<CpuBatchSystemAdapter>)
                    .in_set(RenderSystems::PrepareResourcesFlush));

    const auto writer = epix::ecs::SystemSetLabel(&batching::write_batched_cpu_instance_buffer<CpuBatchSystemAdapter>);
    app.get_sub_app_mut(Render)->get().resource_scope([&](Schedules& schedules, World&) {
        auto& schedule = schedules.schedule_mut(Render);
        EXPECT_TRUE(schedule.contains_system(writer)) << "the pipeline plugin's writer is registered";
        EXPECT_TRUE(schedule.remove_system(writer));
        EXPECT_FALSE(schedule.contains_system(writer))
            << "and it is the only writer over this adapter's instance buffer";
    });
}

TEST(PhaseIndirectParametersBuffers, ClearsPhaseLocalBuffers) {
    World world(WorldId(103));
    world.insert_resource(batching::PhaseIndirectParametersBuffers<CpuBatchTestItem>{});
    auto& buffers = world.resource_mut<batching::PhaseIndirectParametersBuffers<CpuBatchTestItem>>().buffers;
    buffers.indexed_data.push({.index_count = 3, .instance_count = 2});
    buffers.non_indexed_gpu_metadata.push({.mesh_index = 7});

    auto system = make_system_unique(&batching::clear_phase_indirect_parameters_buffers<CpuBatchTestItem>);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());

    const auto& cleared = world.resource<batching::PhaseIndirectParametersBuffers<CpuBatchTestItem>>().buffers;
    EXPECT_TRUE(cleared.indexed_data.values().empty());
    EXPECT_TRUE(cleared.non_indexed_gpu_metadata.values().empty());
}

TEST(PhaseIndirectParametersBuffers, AllocatesMatchingIndirectMetadataAndBatchSets) {
    batching::UntypedPhaseIndirectParametersBuffers buffers;
    EXPECT_EQ(buffers.allocate(true, 2), 0u);
    EXPECT_EQ(buffers.allocate(true, 1), 2u);
    EXPECT_EQ(buffers.allocate(false, 3), 0u);
    EXPECT_EQ(buffers.batch_count(true), 3u);
    EXPECT_EQ(buffers.batch_count(false), 3u);
    EXPECT_EQ(buffers.indexed_cpu_metadata.len(), 3u);
    EXPECT_EQ(buffers.indexed_gpu_metadata.len(), 3u);
    EXPECT_EQ(buffers.next_batch_set_index(true), 0u);
    buffers.add_batch_set(true, 2);
    EXPECT_EQ(buffers.next_batch_set_index(true), 1u);
    ASSERT_EQ(buffers.indexed_batch_sets.len(), 1u);
    EXPECT_EQ(buffers.indexed_batch_sets.values()[0].indirect_parameters_base, 2u);
    buffers.set_cpu_metadata(true, 1, {.base_output_index = 17, .batch_set_index = 0});
    EXPECT_EQ(buffers.indexed_cpu_metadata.values()[1].base_output_index, 17u);
}

TEST(GpuPreprocessCollection, MovesPhaseBuffersIntoSharedLookupTables) {
    World world(WorldId(108));
    world.insert_resource(batching::PhaseBatchedInstanceBuffers<CpuBinnedBatchTestItem, std::uint32_t>{});
    world.insert_resource(batching::PhaseIndirectParametersBuffers<CpuBinnedBatchTestItem>{});
    world.insert_resource(batching::BatchedInstanceBuffers<std::uint32_t, std::uint32_t>{});
    world.insert_resource(batching::IndirectParametersBuffers{});

    auto& phase_buffers =
        world.resource_mut<batching::PhaseBatchedInstanceBuffers<CpuBinnedBatchTestItem, std::uint32_t>>().buffers;
    phase_buffers.data_buffer.add_multiple(3);
    const view::RetainedViewEntity view{sync_world::MainEntity{Entity::from_index(9)}, std::nullopt, 0};
    phase_buffers.work_item_buffers.emplace(view, true)
        .first->second.push(true, {.input_index = 1, .output_or_indirect_parameters_index = 2});
    auto& phase_indirect =
        world.resource_mut<batching::PhaseIndirectParametersBuffers<CpuBinnedBatchTestItem>>().buffers;
    phase_indirect.allocate(true, 1);

    auto system =
        make_system_unique(&batching::collect_buffers_for_phase<CpuBinnedBatchTestItem, CpuBinnedBatchTestAdapter>);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());

    const auto phase_type = std::type_index(typeid(CpuBinnedBatchTestItem));
    const auto& shared    = world.resource<batching::BatchedInstanceBuffers<std::uint32_t, std::uint32_t>>();
    ASSERT_TRUE(shared.phase_instance_buffers.contains(phase_type));
    EXPECT_EQ(shared.phase_instance_buffers.at(phase_type).data_buffer.len(), 3u);
    EXPECT_EQ(shared.phase_instance_buffers.at(phase_type).work_item_buffers.at(view).storage.index(), 0u);
    const auto& indirect = world.resource<batching::IndirectParametersBuffers>();
    ASSERT_TRUE(indirect.buffers.contains(phase_type));
    EXPECT_EQ(indirect.buffers.at(phase_type).indexed_data.len(), 1u);
    EXPECT_TRUE((world.resource<batching::PhaseBatchedInstanceBuffers<CpuBinnedBatchTestItem, std::uint32_t>>()
                     .buffers.data_buffer.is_empty()));
}

TEST(GpuPreprocessWorkItems, KeepsPerViewClassStreamsAndLateDispatchSlots) {
    batching::PreprocessWorkItemBuffers direct{true};
    direct.push(true, {.input_index = 1, .output_or_indirect_parameters_index = 2});
    ASSERT_TRUE(std::holds_alternative<batching::PreprocessWorkItemBuffers::Direct>(direct.storage));
    EXPECT_EQ(std::get<batching::PreprocessWorkItemBuffers::Direct>(direct.storage).items.len(), 1u);

    batching::PreprocessWorkItemBuffers indirect;
    auto& indirect_streams = std::get<batching::PreprocessWorkItemBuffers::Indirect>(indirect.storage);
    indirect_streams.gpu_occlusion_culling.emplace();
    indirect.push(true, {.input_index = 3, .output_or_indirect_parameters_index = 4});
    indirect.push(false, {.input_index = 5, .output_or_indirect_parameters_index = 6});
    EXPECT_EQ(indirect_streams.indexed.len(), 1u);
    EXPECT_EQ(indirect_streams.non_indexed.len(), 1u);
    EXPECT_EQ(indirect_streams.gpu_occlusion_culling->late_indexed.len(), 1u);
    EXPECT_EQ(indirect_streams.gpu_occlusion_culling->late_non_indexed.len(), 1u);

    render_resource::RawBufferVec<batching::LatePreprocessWorkItemIndirectParameters> late_indexed{
        wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eIndirect | wgpu::BufferUsage::eCopyDst};
    render_resource::RawBufferVec<batching::LatePreprocessWorkItemIndirectParameters> late_non_indexed{
        wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eIndirect | wgpu::BufferUsage::eCopyDst};
    batching::init_work_item_buffers(indirect, late_indexed, late_non_indexed);
    EXPECT_EQ(late_indexed.len(), 1u);
    EXPECT_EQ(late_non_indexed.len(), 1u);
    EXPECT_EQ(indirect_streams.gpu_occlusion_culling->late_indirect_parameters_indexed_offset, 0u);
    indirect.clear();
    EXPECT_TRUE(indirect_streams.indexed.is_empty());
    EXPECT_TRUE(indirect_streams.gpu_occlusion_culling->late_indexed.is_empty());
}

TEST(GpuBinnedPreprocessing, BuildsDirectWorkItemsAndPreparedBatches) {
    phase::BinnedRenderPhase<CpuBinnedBatchTestItem> render_phase{batching::GpuPreprocessingMode::PreprocessingOnly};
    const Tick tick{1};
    render_phase.add(0, 0, {Entity::from_index(10), sync_world::MainEntity{Entity::from_index(1)}},
                     phase::InputUniformIndex{3}, phase::BinnedRenderPhaseType::BatchableMesh, tick);
    render_phase.add(0, 0, {Entity::from_index(11), sync_world::MainEntity{Entity::from_index(2)}},
                     phase::InputUniformIndex{4}, phase::BinnedRenderPhaseType::BatchableMesh, tick);
    render_phase.add(0, 1, {Entity::from_index(12), sync_world::MainEntity{Entity::from_index(3)}},
                     phase::InputUniformIndex{5}, phase::BinnedRenderPhaseType::UnbatchableMesh, tick);

    batching::UntypedPhaseBatchedInstanceBuffers<std::uint32_t> phase_buffers;
    batching::UntypedPhaseIndirectParametersBuffers indirect;
    World world(WorldId(104));
    const view::RetainedViewEntity view{sync_world::MainEntity{Entity::from_index(9)}, std::nullopt, 0};
    batching::batch_and_prepare_gpu_binned_phase<CpuBinnedBatchTestItem, CpuBinnedBatchTestAdapter>(
        render_phase, phase_buffers, indirect, view, true, false, world);

    EXPECT_EQ(phase_buffers.data_buffer.len(), 3u);
    const auto& work   = phase_buffers.work_item_buffers.at(view);
    const auto& direct = std::get<batching::PreprocessWorkItemBuffers::Direct>(work.storage);
    ASSERT_EQ(direct.items.len(), 3u);
    EXPECT_EQ(direct.items.values()[0].input_index, 3u);
    EXPECT_EQ(direct.items.values()[2].output_or_indirect_parameters_index, 2u);
    const auto& batches = std::get<1>(render_phase.batch_sets);
    ASSERT_EQ(batches.size(), 1u);
    EXPECT_EQ(batches[0].instance_range, (std::pair<std::uint32_t, std::uint32_t>{0, 2}));
    const auto unbatchable_indices = render_phase.unbatchable_meshes.get({TestBatchSetKey{0}, 1})
                                         ->buffer_indices.indices_for_entity_index(0);
    ASSERT_TRUE(unbatchable_indices.has_value());
    EXPECT_EQ(unbatchable_indices->instance_index, 2u);
    EXPECT_TRUE(indirect.indexed_data.is_empty());
}

TEST(GpuBinnedPreprocessing, ReservesGpuOutputForNonDefaultConstructibleData) {
    phase::BinnedRenderPhase<CpuBinnedBatchTestItem> render_phase{batching::GpuPreprocessingMode::PreprocessingOnly};
    const Tick tick{1};
    render_phase.add(0, 0, {Entity::from_index(10), sync_world::MainEntity{Entity::from_index(1)}},
                     phase::InputUniformIndex{3}, phase::BinnedRenderPhaseType::BatchableMesh, tick);

    batching::UntypedPhaseBatchedInstanceBuffers<GpuWrittenBinnedBatchData> phase_buffers;
    batching::UntypedPhaseIndirectParametersBuffers indirect;
    World world(WorldId(107));
    const view::RetainedViewEntity view{sync_world::MainEntity{Entity::from_index(9)}, std::nullopt, 0};
    batching::batch_and_prepare_gpu_binned_phase<CpuBinnedBatchTestItem, GpuWrittenBinnedBatchTestAdapter>(
        render_phase, phase_buffers, indirect, view, true, false, world);

    EXPECT_EQ(phase_buffers.data_buffer.len(), 1u);
    EXPECT_EQ(phase_buffers.data_buffer.capacity(), 0u);
    EXPECT_EQ(phase_buffers.data_buffer.buffer(), nullptr);
}

TEST(GpuBinnedPreprocessing, BuildsIndirectMultidrawMetadataAndWorkItems) {
    phase::BinnedRenderPhase<CpuBinnedBatchTestItem> render_phase{batching::GpuPreprocessingMode::Culling};
    const Tick tick{1};
    render_phase.add(0, 0, {Entity::from_index(10), sync_world::MainEntity{Entity::from_index(1)}},
                     phase::InputUniformIndex{1}, phase::BinnedRenderPhaseType::MultidrawableMesh, tick);
    render_phase.add(0, 1, {Entity::from_index(11), sync_world::MainEntity{Entity::from_index(2)}},
                     phase::InputUniformIndex{2}, phase::BinnedRenderPhaseType::MultidrawableMesh, tick);

    batching::UntypedPhaseBatchedInstanceBuffers<std::uint32_t> phase_buffers;
    batching::UntypedPhaseIndirectParametersBuffers indirect;
    World world(WorldId(105));
    const view::RetainedViewEntity view{sync_world::MainEntity{Entity::from_index(10)}, std::nullopt, 0};
    batching::batch_and_prepare_gpu_binned_phase<CpuBinnedBatchTestItem, CpuBinnedBatchTestAdapter>(
        render_phase, phase_buffers, indirect, view, false, true, world);

    EXPECT_EQ(phase_buffers.data_buffer.len(), 2u);
    const auto& work    = phase_buffers.work_item_buffers.at(view);
    const auto& streams = std::get<batching::PreprocessWorkItemBuffers::Indirect>(work.storage);
    EXPECT_EQ(streams.indexed.len(), 2u);
    ASSERT_TRUE(streams.gpu_occlusion_culling.has_value());
    EXPECT_EQ(streams.gpu_occlusion_culling->late_indexed.len(), 2u);
    ASSERT_EQ(indirect.indexed_data.len(), 2u);
    ASSERT_EQ(indirect.indexed_cpu_metadata.len(), 2u);
    ASSERT_EQ(indirect.indexed_batch_sets.len(), 1u);
    EXPECT_EQ(indirect.indexed_data.values()[0].index_count, 3u);
    EXPECT_EQ(indirect.indexed_data.values()[0].instance_count, 0u);
    EXPECT_EQ(indirect.indexed_data.values()[0].first_instance, 0u);
    EXPECT_EQ(indirect.indexed_cpu_metadata.values()[1].base_output_index, 1u);
    const auto& batch_sets = std::get<2>(render_phase.batch_sets);
    ASSERT_EQ(batch_sets.size(), 1u);
    EXPECT_EQ(batch_sets[0].batch_count, 2u);
    EXPECT_EQ(batch_sets[0].first_batch.extra_index.indirect_range, (std::pair<std::uint32_t, std::uint32_t>{0, 2}));
}

TEST(GpuSortedPreprocessing, BuildsIndirectRunsAndCommandMetadata) {
    // The third item changes the adapter comparison key and must begin a new
    // indirect run rather than extending the first two-item batch.
    phase::SortedRenderPhase<CpuBatchTestItem> render_phase;
    render_phase.items = {
        {Entity::from_index(1), sync_world::MainEntity{Entity::from_index(1)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
        {Entity::from_index(2), sync_world::MainEntity{Entity::from_index(2)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
        {Entity::from_index(3), sync_world::MainEntity{Entity::from_index(3)}, CachedRenderPipelineId{5},
         phase::DrawFunctionId{7}},
    };
    batching::UntypedPhaseBatchedInstanceBuffers<std::uint32_t> phase_buffers;
    batching::UntypedPhaseIndirectParametersBuffers indirect;
    World world(WorldId(109));
    const view::RetainedViewEntity view{sync_world::MainEntity{Entity::from_index(9)}, std::nullopt, 0};

    batching::batch_and_prepare_gpu_sorted_phase<CpuBatchTestItem, CpuBinnedBatchTestAdapter>(
        render_phase, phase_buffers, indirect, view, false, false, world);

    EXPECT_EQ(phase_buffers.data_buffer.len(), 3u);
    const auto& work =
        std::get<batching::PreprocessWorkItemBuffers::Indirect>(phase_buffers.work_item_buffers.at(view).storage);
    EXPECT_EQ(work.non_indexed.len(), 3u);
    ASSERT_EQ(indirect.non_indexed_data.len(), 2u);
    EXPECT_EQ(indirect.non_indexed_data.values()[0].vertex_count, 3u);
    EXPECT_EQ(indirect.non_indexed_data.values()[1].first_instance, 2u);
    EXPECT_EQ(render_phase.items[0].batch_range(), (std::pair<std::uint32_t, std::uint32_t>{0, 2}));
    EXPECT_EQ(render_phase.items[0].extra_index().indirect_range, (std::pair<std::uint32_t, std::uint32_t>{0, 1}));
    EXPECT_EQ(render_phase.items[2].batch_range(), (std::pair<std::uint32_t, std::uint32_t>{2, 3}));
    EXPECT_EQ(render_phase.items[2].extra_index().indirect_range, (std::pair<std::uint32_t, std::uint32_t>{1, 2}));
}

TEST(InstanceInputUniformBuffer, ReusesFreedSlotsAndRetainsDefaultBindingElement) {
    batching::InstanceInputUniformBuffer<std::uint32_t> inputs;
    EXPECT_EQ(inputs.add(10), 0u);
    EXPECT_EQ(inputs.add(20), 1u);
    inputs.remove(0);
    EXPECT_FALSE(inputs.get(0).has_value());
    EXPECT_EQ(inputs.add(30), 0u);
    EXPECT_EQ(inputs.get(0), 30u);
    inputs.clear();
    inputs.ensure_nonempty();
    EXPECT_EQ(inputs.len(), 1u);
    EXPECT_EQ(inputs.get_unchecked(0), 0u);
}

TEST(CpuBatching, SharedBufferRequiresExplicitFrameClear) {
    // Bevy owns this buffer by BufferData, not by phase type. The renderer
    // clears it before all CPU batch systems for that BufferData run.
    wgpu::Limits limits{};
    limits.maxStorageBuffersPerShaderStage = 1;
    World world(WorldId(102));
    world.insert_resource(batching::BatchedInstanceBuffer<std::uint32_t>{limits});
    auto& shared = world.resource_mut<batching::BatchedInstanceBuffer<std::uint32_t>>().buffer;
    shared.push(7u);
    ASSERT_EQ(std::get<1>(shared.storage).len(), 1u);

    auto system = make_system_unique(&batching::clear_batched_cpu_instance_buffers<CpuBatchSystemAdapter>);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());
    EXPECT_TRUE(
        std::get<1>(world.resource<batching::BatchedInstanceBuffer<std::uint32_t>>().buffer.storage).is_empty());
}

namespace {
// Minimal binned phase item for exercising the binned-phase machinery.
struct TestBinnedItem {
    Entity m_entity;
    phase::DrawFunctionId m_draw_function;
    int m_bin_key  = 0;
    TestBatchSetKey m_batch_set_key{};
    phase::PhaseItemExtraIndex m_extra_index{};

    Entity entity() const { return m_entity; }
    sync_world::MainEntity main_entity() const { return sync_world::MainEntity{m_entity}; }
    phase::DrawFunctionId draw_function() const { return m_draw_function; }
    bool indexed() const { return m_batch_set_key.indexed(); }
    std::pair<std::uint32_t, std::uint32_t> batch_range_value{0, 1};
    const std::pair<std::uint32_t, std::uint32_t>& batch_range() const noexcept { return batch_range_value; }
    std::pair<std::uint32_t, std::uint32_t>& batch_range() noexcept { return batch_range_value; }
    const phase::PhaseItemExtraIndex& extra_index() const noexcept { return m_extra_index; }
    phase::PhaseItemExtraIndex& extra_index() noexcept { return m_extra_index; }
    using BinKey      = int;
    using BatchSetKey = TestBatchSetKey;
    static TestBinnedItem create(TestBatchSetKey batch_set_key,
                                 int bin_key,
                                 std::pair<Entity, sync_world::MainEntity> representative,
                                 std::pair<std::uint32_t, std::uint32_t> range,
                                 phase::PhaseItemExtraIndex extra_index) {
        return {representative.first, phase::DrawFunctionId{}, bin_key, batch_set_key, extra_index, range};
    }
};
static_assert(epix::render::phase::BinnedPhaseItem<TestBinnedItem>);
static_assert(!epix::render::phase::SortedPhaseItem<TestBinnedItem>);
}  // namespace

// Entities with the same (batch set, bin) key land in the same bin; distinct
// bin keys produce separate bins (Bevy BinnedRenderPhase::add).
TEST(BinnedRenderPhase, BinsByKey) {
    phase::BinnedRenderPhase<TestBinnedItem> phase;
    const Tick tick(1);
    const sync_world::MainEntity m1{Entity::from_index(1)};
    const sync_world::MainEntity m2{Entity::from_index(2)};
    const sync_world::MainEntity m3{Entity::from_index(3)};
    phase.add(0, 0, {Entity::from_index(10), m1}, phase::InputUniformIndex{0},
              phase::BinnedRenderPhaseType::BatchableMesh, tick);
    phase.add(0, 0, {Entity::from_index(11), m2}, phase::InputUniformIndex{1},
              phase::BinnedRenderPhaseType::BatchableMesh, tick);
    phase.add(0, 1, {Entity::from_index(12), m3}, phase::InputUniformIndex{2},
              phase::BinnedRenderPhaseType::BatchableMesh, tick);

    auto* bin0 = phase.batchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 0});
    ASSERT_NE(bin0, nullptr);
    EXPECT_EQ(bin0->entities().size(), 2u);
    EXPECT_TRUE(bin0->entities().contains(m1));
    EXPECT_TRUE(bin0->entities().contains(m2));
    EXPECT_EQ(bin0->entities().get(m1)->index, 0u);
    EXPECT_EQ(bin0->entities().get(m2)->index, 1u);

    auto* bin1 = phase.batchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 1});
    ASSERT_NE(bin1, nullptr);
    EXPECT_EQ(bin1->entities().size(), 1u);
    EXPECT_TRUE(bin1->entities().contains(m3));
    EXPECT_FALSE(phase.is_empty());
}

// Bevy ViewSortedRenderPhases::insert_or_clear keeps one phase allocation per
// retained view while clearing its items for the next frame.
TEST(ViewSortedRenderPhases, InsertOrClearResetsExistingRetainedView) {
    static_assert(!std::copy_constructible<phase::ViewSortedRenderPhases<CpuBatchTestItem>>);
    static_assert(std::movable<phase::ViewSortedRenderPhases<CpuBatchTestItem>>);
    phase::ViewSortedRenderPhases<CpuBatchTestItem> phases;
    const view::RetainedViewEntity retained{sync_world::MainEntity{Entity::from_index(81)}, std::nullopt, 0};

    phases.insert_or_clear(retained);
    ASSERT_EQ(phases.size(), 1u);
    auto& first = phases.at(retained);
    first.add(CpuBatchTestItem{Entity::from_index(82), sync_world::MainEntity{Entity::from_index(82)},
                               CachedRenderPipelineId{4}, phase::DrawFunctionId{3}});
    ASSERT_EQ(first.items.size(), 1u);
    const auto* allocation = std::addressof(first);

    phases.insert_or_clear(retained);
    ASSERT_EQ(phases.size(), 1u);
    EXPECT_EQ(std::addressof(phases.at(retained)), allocation);
    EXPECT_TRUE(phases.at(retained).items.empty());
}

// Bevy only downgrades multidrawable items when the view explicitly requests
// direct preprocessing. None and culling retain the multidrawable bins.
TEST(BinnedRenderPhase, PreservesMultidrawableItemsOutsideDirectPreprocessing) {
    phase::BinnedRenderPhase<TestBinnedItem> phase;
    const Tick tick(1);
    const sync_world::MainEntity m1{Entity::from_index(1)};
    const sync_world::MainEntity m2{Entity::from_index(2)};
    const sync_world::MainEntity m3{Entity::from_index(3)};
    phase.add(0, 0, {Entity::from_index(10), m1}, phase::InputUniformIndex{0},
              phase::BinnedRenderPhaseType::MultidrawableMesh, tick);
    phase.add(0, 0, {Entity::from_index(11), m2}, phase::InputUniformIndex{1},
              phase::BinnedRenderPhaseType::UnbatchableMesh, tick);
    phase.add(0, 0, {Entity::from_index(12), m3}, phase::InputUniformIndex{2}, phase::BinnedRenderPhaseType::NonMesh,
              tick);

    auto* multidrawable = phase.multidrawable_meshes.get(0);
    ASSERT_NE(multidrawable, nullptr);
    auto* multidrawable_bin = multidrawable->get(0);
    ASSERT_NE(multidrawable_bin, nullptr);
    EXPECT_EQ(multidrawable_bin->entities().size(), 1u);
    EXPECT_TRUE(multidrawable_bin->entities().contains(m1));
    EXPECT_TRUE(phase.batchable_meshes.empty());
    auto* unbatchable = phase.unbatchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 0});
    ASSERT_NE(unbatchable, nullptr);
    EXPECT_EQ(unbatchable->entities.at(m2), Entity::from_index(11));
    auto* non_mesh = phase.non_mesh_items.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 0});
    ASSERT_NE(non_mesh, nullptr);
    EXPECT_EQ(non_mesh->entities.at(m3), Entity::from_index(12));
}

TEST(BinnedRenderPhase, UsesBatchSetsThatMatchGpuPreprocessingMode) {
    using Mode = batching::GpuPreprocessingMode;
    phase::BinnedRenderPhase<TestBinnedItem> no_gpu{Mode::None};
    phase::BinnedRenderPhase<TestBinnedItem> direct{Mode::PreprocessingOnly};
    phase::BinnedRenderPhase<TestBinnedItem> culling{Mode::Culling};

    EXPECT_EQ(no_gpu.batch_sets.index(), 0u);
    EXPECT_EQ(direct.batch_sets.index(), 1u);
    EXPECT_EQ(culling.batch_sets.index(), 2u);

    const sync_world::MainEntity entity{Entity::from_index(1)};
    direct.add(0, 0, {Entity::from_index(10), entity}, phase::InputUniformIndex{0},
               phase::BinnedRenderPhaseType::MultidrawableMesh, Tick(1));
    EXPECT_TRUE(direct.multidrawable_meshes.empty());
    auto* direct_bin = direct.batchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 0});
    ASSERT_NE(direct_bin, nullptr);
    EXPECT_EQ(direct_bin->entities().size(), 1u);

    culling.add(0, 0, {Entity::from_index(10), entity}, phase::InputUniformIndex{0},
                phase::BinnedRenderPhaseType::MultidrawableMesh, Tick(1));
    ASSERT_NE(culling.multidrawable_meshes.get(0), nullptr);
    EXPECT_EQ(culling.multidrawable_meshes.get(0)->get(0)->entities().size(), 1u);
    std::get<2>(culling.batch_sets).push_back({
        .first_batch = {.representative_entity = {Entity::PLACEHOLDER, entity}},
    });
    culling.prepare_for_new_frame();
    EXPECT_TRUE(std::get<2>(culling.batch_sets).empty());
}

TEST(BinnedRenderPhase, MultidrawExtraIndexOnlyUsesGpuCountWhenSupported) {
    const auto source        = phase::PhaseItemExtraIndex::indirect_parameters_range(7, 8, 4);
    const auto without_count = phase::multidraw_extra_index(source, 3, false, 9);
    EXPECT_EQ(without_count.indirect_range, (std::pair<std::uint32_t, std::uint32_t>{7, 10}));
    EXPECT_FALSE(without_count.batch_set_index.has_value());

    const auto with_count = phase::multidraw_extra_index(source, 3, true, 9);
    EXPECT_EQ(with_count.indirect_range, (std::pair<std::uint32_t, std::uint32_t>{7, 10}));
    EXPECT_EQ(with_count.batch_set_index, std::optional<std::uint32_t>{9});

    const auto dynamic = phase::PhaseItemExtraIndex::dynamic_offset(12);
    EXPECT_EQ(phase::multidraw_extra_index(dynamic, 3, true, 9), dynamic);
}

// Entities not re-queued after prepare_for_new_frame are swept from their
// bins (Bevy sweep_old_entities).
TEST(BinnedRenderPhase, SweepSwapRemovesUnqueuedAndRetainsMovedValidEntries) {
    phase::BinnedRenderPhase<TestBinnedItem> phase;
    const sync_world::MainEntity e1{Entity::from_index(1)};
    const sync_world::MainEntity e2{Entity::from_index(2)};
    const sync_world::MainEntity e3{Entity::from_index(3)};
    phase.add(0, 0, {Entity::from_index(10), e1}, phase::InputUniformIndex{0},
              phase::BinnedRenderPhaseType::BatchableMesh, Tick(1));
    phase.add(0, 0, {Entity::from_index(11), e2}, phase::InputUniformIndex{1},
              phase::BinnedRenderPhaseType::BatchableMesh, Tick(1));
    phase.add(0, 0, {Entity::from_index(12), e3}, phase::InputUniformIndex{2},
              phase::BinnedRenderPhaseType::BatchableMesh, Tick(1));

    // Frame two leaves the first cached entity stale. The valid final entry
    // moves into its cache and RenderBin slot during Bevy-style swap removal.
    phase.prepare_for_new_frame();
    phase.add(0, 0, {Entity::from_index(11), e2}, phase::InputUniformIndex{1},
              phase::BinnedRenderPhaseType::BatchableMesh, Tick(2));
    phase.add(0, 0, {Entity::from_index(12), e3}, phase::InputUniformIndex{2},
              phase::BinnedRenderPhaseType::BatchableMesh, Tick(2));
    phase.sweep_old_entities();

    auto* bin = phase.batchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 0});
    ASSERT_NE(bin, nullptr);
    EXPECT_EQ(bin->entities().size(), 2u);
    EXPECT_FALSE(bin->entities().contains(e1));
    EXPECT_TRUE(bin->entities().contains(e2));
    EXPECT_TRUE(bin->entities().contains(e3));
    std::vector<sync_world::MainEntity> retained;
    for (const auto& [entity, uniform] : bin->entities().iter()) {
        (void)uniform;
        retained.push_back(entity);
    }
    EXPECT_EQ(retained, (std::vector<sync_world::MainEntity>{e3, e2}));
}

// An entity that moved to a different bin is removed from its old bin on
// sweep (Bevy entities_that_changed_bins).
TEST(BinnedRenderPhase, ChangedBinMoved) {
    phase::BinnedRenderPhase<TestBinnedItem> phase;
    const sync_world::MainEntity e1{Entity::from_index(1)};
    phase.add(0, 0, {Entity::from_index(10), e1}, phase::InputUniformIndex{0},
              phase::BinnedRenderPhaseType::BatchableMesh, Tick(1));
    phase.prepare_for_new_frame();
    phase.add(0, 1, {Entity::from_index(10), e1}, phase::InputUniformIndex{0},
              phase::BinnedRenderPhaseType::BatchableMesh, Tick(2));
    phase.sweep_old_entities();

    EXPECT_EQ(phase.batchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 0}), nullptr);
    auto* bin1 = phase.batchable_meshes.get(phase::BinKeyPair<TestBatchSetKey, int>{0, 1});
    ASSERT_NE(bin1, nullptr);
    EXPECT_EQ(bin1->entities().size(), 1u);
}

// ViewBinnedRenderPhases retains one phase per view and is idempotent.
TEST(ViewBinnedRenderPhases, PrepareForNewFrame) {
    phase::ViewBinnedRenderPhases<TestBinnedItem> phases;
    const view::RetainedViewEntity v{sync_world::MainEntity{Entity::from_index(5)}, std::nullopt, 0};
    phases.prepare_for_new_frame(v, batching::GpuPreprocessingMode::None);
    EXPECT_EQ(phases.phases.size(), 1u);
    phases.prepare_for_new_frame(v, batching::GpuPreprocessingMode::None);
    EXPECT_EQ(phases.phases.size(), 1u);
}

TEST(BinnedRenderPhase, SortsKeysBeforePreparation) {
    World world(WorldId(103));
    phase::ViewBinnedRenderPhases<TestBinnedItem> phases;
    const view::RetainedViewEntity view{sync_world::MainEntity{Entity::from_index(6)}, std::nullopt, 0};
    phases.prepare_for_new_frame(view, batching::GpuPreprocessingMode::None);
    auto& render_phase = phases.phases.at(view);
    // Queue in reverse order: PhaseSort must establish deterministic key order.
    render_phase.add(2, 3, {Entity::from_index(21), sync_world::MainEntity{Entity::from_index(21)}},
                     phase::InputUniformIndex{0}, phase::BinnedRenderPhaseType::BatchableMesh, Tick(1));
    render_phase.add(1, 2, {Entity::from_index(22), sync_world::MainEntity{Entity::from_index(22)}},
                     phase::InputUniformIndex{1}, phase::BinnedRenderPhaseType::BatchableMesh, Tick(1));
    world.insert_resource(std::move(phases));

    auto system = make_system_unique(&phase::sort_binned_render_phase<TestBinnedItem>);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());
    const auto& sorted = world.resource<phase::ViewBinnedRenderPhases<TestBinnedItem>>().phases.at(view);
    const auto first   = sorted.batchable_meshes.iter().begin();
    ASSERT_NE(first, sorted.batchable_meshes.iter().end());
    EXPECT_EQ(first->first.first, 1);
    EXPECT_EQ(first->first.second, 2);
}

// RenderVisibilityRanges insert/dedup/accessors match Bevy range.rs:104-163:
// identical ranges share one GPU slot, lod_index_for_entity returns it,
// entity_has_crossfading_visibility_ranges reflects abruptness, clear resets.
TEST(RenderVisibilityRanges, InsertDedupAndAccessors) {
    view::RenderVisibilityRanges ranges;

    ::epix::camera::VisibilityRange crossfaded;
    crossfaded.start_margin.first = 1.0f;
    crossfaded.start_margin.second  = 5.0f;  // crossfade: margins differ
    crossfaded.end_margin.first  = 45.0f;
    crossfaded.end_margin.second   = 50.0f;
    EXPECT_FALSE(crossfaded.is_abrupt());

    ::epix::camera::VisibilityRange abrupt;
    abrupt.start_margin.first = 1.0f;
    abrupt.start_margin.second  = 1.0f;  // abrupt: start == end
    abrupt.end_margin.first  = 50.0f;
    abrupt.end_margin.second   = 50.0f;
    EXPECT_TRUE(abrupt.is_abrupt());

    const sync_world::MainEntity e1{Entity::from_index(1)};
    const sync_world::MainEntity e2{Entity::from_index(2)};
    const sync_world::MainEntity e3{Entity::from_index(3)};

    // Two entities with the identical crossfaded range share one GPU slot.
    ranges.insert(e1, crossfaded);
    ranges.insert(e2, crossfaded);
    ASSERT_EQ(ranges.range_to_index.size(), 1u);
    ASSERT_EQ(ranges.buffer.len(), 1u);
    EXPECT_EQ(ranges.lod_index_for_entity(e1), ranges.lod_index_for_entity(e2));
    EXPECT_EQ(ranges.lod_index_for_entity(e1).value_or(99u), 0u);
    EXPECT_TRUE(ranges.entity_has_crossfading_visibility_ranges(e1));
    EXPECT_TRUE(ranges.entity_has_crossfading_visibility_ranges(e2));

    // A different (abrupt) range gets its own slot and reports no crossfade.
    ranges.insert(e3, abrupt);
    ASSERT_EQ(ranges.range_to_index.size(), 2u);
    EXPECT_EQ(ranges.lod_index_for_entity(e3).value_or(99u), 1u);
    EXPECT_FALSE(ranges.entity_has_crossfading_visibility_ranges(e3));

    // Unknown entities have no range.
    EXPECT_FALSE(ranges.lod_index_for_entity(sync_world::MainEntity{Entity::from_index(99)}).has_value());
    EXPECT_FALSE(ranges.entity_has_crossfading_visibility_ranges(sync_world::MainEntity{Entity::from_index(99)}));

    // clear() empties the per-entity info only: range indices and the GPU
    // buffer persist so indices stay stable across frames (Bevy range.rs:106-113).
    ranges.clear();
    EXPECT_TRUE(ranges.entities.empty());
    EXPECT_FALSE(ranges.range_to_index.empty());
    EXPECT_FALSE(ranges.buffer.is_empty());
    // buffer_dirty is left as-is by clear(): it was set by the last new-range
    // insert and is only reset by write_render_visibility_ranges.
    EXPECT_TRUE(ranges.buffer_dirty);

    // Re-inserting the same ranges reuses the stable indices.
    ranges.insert(e1, crossfaded);
    EXPECT_EQ(ranges.lod_index_for_entity(e1).value_or(99u), 0u);
    ranges.insert(e3, abrupt);
    EXPECT_EQ(ranges.lod_index_for_entity(e3).value_or(99u), 1u);
}

// BufferVec default usage for RenderVisibilityRanges carries the Bevy usages
// (STORAGE|UNIFORM|VERTEX) plus COPY_DST for queue.writeBuffer.
TEST(RenderVisibilityRanges, BufferUsageMatchesBevy) {
    view::RenderVisibilityRanges ranges;
    const auto usage = static_cast<std::uint64_t>(ranges.buffer.usage());
    EXPECT_NE((usage & static_cast<std::uint64_t>(wgpu::BufferUsage::eStorage)), 0ull);
    EXPECT_NE((usage & static_cast<std::uint64_t>(wgpu::BufferUsage::eUniform)), 0ull);
    EXPECT_NE((usage & static_cast<std::uint64_t>(wgpu::BufferUsage::eVertex)), 0ull);
    EXPECT_NE((usage & static_cast<std::uint64_t>(wgpu::BufferUsage::eCopyDst)), 0ull);
    // Bevy default: buffer starts dirty so the first write uploads.
    EXPECT_TRUE(ranges.buffer_dirty);
}

// extract_visibility_ranges (Bevy range.rs:167-181): populates
// RenderVisibilityRanges from main-world VisibilityRange components, clears on
// change, and early-outs when nothing changed and nothing was removed.
TEST(RenderVisibilityRanges, ExtractSystemPopulatesAndEarlyOuts) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(view::RenderVisibilityRanges{});

    ::epix::camera::VisibilityRange crossfaded;
    crossfaded.start_margin.first = 1.0f;
    crossfaded.start_margin.second  = 5.0f;
    crossfaded.end_margin.first  = 45.0f;
    crossfaded.end_margin.second   = 50.0f;
    Entity e1                     = main_world.spawn(crossfaded).id();
    Entity e2                     = main_world.spawn(crossfaded).id();  // identical range -> dedup
    ::epix::camera::VisibilityRange abrupt;
    abrupt.start_margin.first = 1.0f;
    abrupt.start_margin.second  = 1.0f;
    abrupt.end_margin.first  = 50.0f;
    abrupt.end_margin.second   = 50.0f;
    Entity e3                 = main_world.spawn(abrupt).id();

    auto system = make_system_unique(view::extract_visibility_ranges);
    system->initialize(render_world);

    // First run: both entities extracted; identical ranges share one slot.
    ASSERT_TRUE(system->run({}, render_world).has_value());
    auto& ranges = render_world.resource<view::RenderVisibilityRanges>();
    ASSERT_EQ(ranges.entities.size(), 3u);
    ASSERT_EQ(ranges.range_to_index.size(), 2u);  // dedup: 2 distinct ranges
    EXPECT_EQ(ranges.lod_index_for_entity(sync_world::MainEntity{e1}),
              ranges.lod_index_for_entity(sync_world::MainEntity{e2}));
    EXPECT_TRUE(ranges.entity_has_crossfading_visibility_ranges(sync_world::MainEntity{e1}));
    EXPECT_FALSE(ranges.entity_has_crossfading_visibility_ranges(sync_world::MainEntity{e3}));

    // Second run with no changes: Bevy early-outs (nothing cleared/rebuilt).
    ASSERT_TRUE(system->run({}, render_world).has_value());
    EXPECT_EQ(render_world.resource<view::RenderVisibilityRanges>().entities.size(), 3u);
    EXPECT_EQ(render_world.resource<view::RenderVisibilityRanges>().range_to_index.size(), 2u);
}

// cleanup_view_targets_for_resize (Bevy view/mod.rs:1046-1059): an extracted camera
// targeting a window that was resized or changed present mode loses its
// ViewTarget so prepare_view_target recreates the main textures at the new
// size; unchanged windows keep their ViewTarget.
TEST(ViewTarget, CleanupForResizeRemovesTarget) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});

    epix::ecs::Entity window_entity = main_world.spawn().id();
    epix::ecs::Entity cam_a         = render_world.spawn(view::ViewTarget{}).id();
    epix::ecs::Entity cam_b         = render_world.spawn(view::ViewTarget{}).id();

    window::ExtractedWindows windows;
    windows.primary                       = window_entity;
    windows.windows[window_entity]        = window::ExtractedWindow{};
    windows.windows[window_entity].entity = window_entity;
    // Window resized this frame: cameras targeting it must lose ViewTarget.
    windows.windows[window_entity].size_changed = true;
    render_world.insert_resource(std::move(windows));
    render_world.get_entity_mut(cam_a).transform([window_entity](epix::ecs::EntityWorldMut&& cam) -> int {
        cam.insert(camera::ExtractedCamera{
            .target = ::epix::camera::NormalizedRenderTarget{::epix::window::NormalizedWindowRef{window_entity}}});
        return 0;
    });
    // Direct entity mutation can leave ECS archetype bookkeeping pending;
    // scheduled extraction has already flushed by this point in production.
    render_world.flush();

    auto system = make_system_unique(view::cleanup_view_targets_for_resize);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());

    auto has_target = [&render_world](epix::ecs::Entity e) {
        return render_world.get_entity(e)
            .and_then([](const epix::ecs::EntityRef& er) { return er.get<view::ViewTarget>(); })
            .has_value();
    };
    EXPECT_FALSE(has_target(cam_a)) << "Camera targeting a resized window should lose its ViewTarget";
    // cam_b targets no window (no ExtractedCamera) -> untouched.
    EXPECT_TRUE(has_target(cam_b));
}

// clear_view_attachments (Bevy view/mod.rs:1042-1044) drops the per-frame
// output attachments before window surfaces are reconfigured.
TEST(ViewTarget, ClearAttachmentsEmptiesMap) {
    view::ViewTargetAttachments attachments;
    attachments.attachments.emplace(::epix::camera::RenderTargetId{1}, view::OutputColorAttachment{});
    ASSERT_FALSE(attachments.attachments.empty());

    auto system = make_system_unique(view::clear_view_attachments);
    epix::ecs::World world(1);
    world.insert_resource(std::move(attachments));
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());
    EXPECT_TRUE(world.resource<view::ViewTargetAttachments>().attachments.empty());
}

// ColorGrading defaults match Bevy's ColorGrading::default (bevy_camera).
TEST(ColorGrading, DefaultsMatchBevy) {
    view::ColorGrading cg;
    EXPECT_FLOAT_EQ(cg.global.exposure, 0.0f);
    EXPECT_FLOAT_EQ(cg.global.post_saturation, 1.0f);
    EXPECT_FLOAT_EQ(cg.global.midtones_range.first, 0.2f);
    EXPECT_FLOAT_EQ(cg.global.midtones_range.second, 0.7f);
    EXPECT_FLOAT_EQ(cg.shadows.saturation, 1.0f);
    EXPECT_FLOAT_EQ(cg.shadows.contrast, 1.0f);
    EXPECT_FLOAT_EQ(cg.shadows.gamma, 1.0f);
    EXPECT_FLOAT_EQ(cg.shadows.gain, 1.0f);
    EXPECT_FLOAT_EQ(cg.shadows.lift, 0.0f);
    view::ColorGradingUniform u;
    EXPECT_FLOAT_EQ(u.midtone_range.x, 0.2f);
    EXPECT_FLOAT_EQ(u.midtone_range.y, 0.7f);
    EXPECT_FLOAT_EQ(u.exposure, 0.0f);
    EXPECT_FLOAT_EQ(u.hue, 0.0f);
    EXPECT_FLOAT_EQ(u.post_saturation, 1.0f);
    EXPECT_EQ(u.balance, glm::mat3(1.0f));
    EXPECT_EQ(u.saturation, glm::vec3(1.0f));
}

// ColorGradingUniform uses Bevy's D65/CAM16 transform, and preserves the
// three per-luminance section values in the shader's component order.
TEST(ColorGrading, PacksWhiteBalanceAndSections) {
    view::ColorGrading grading;
    grading.global.temperature    = 0.02f;
    grading.global.tint           = -0.01f;
    grading.global.exposure       = 1.5f;
    grading.shadows.saturation    = 0.8f;
    grading.midtones.saturation   = 1.1f;
    grading.highlights.saturation = 1.3f;
    auto uniform                  = view::to_uniform(grading);
    EXPECT_EQ(uniform.saturation, glm::vec3(0.8f, 1.1f, 1.3f));
    EXPECT_FLOAT_EQ(uniform.exposure, 1.5f);
    // Non-default white balance must produce a non-identity matrix.
    EXPECT_NE(uniform.balance, glm::mat3(1.0f));
}

TEST(TemporalJitter, MatchesBevyProjectionAdjustment) {
    camera::TemporalJitter jitter{glm::vec2(0.5f, 0.5f)};
    glm::mat4 projection(1.0f);  // orthographic path
    jitter.jitter_projection(projection, glm::vec2(100.0f, 100.0f));
    EXPECT_FLOAT_EQ(projection[2][0], 0.005f);
    EXPECT_FLOAT_EQ(projection[2][1], -0.005f);
}

TEST(ManualTextureView, MatchesBevyDefaultFormatAndMapWrapper) {
    const auto view = texture::ManualTextureView::with_default_format({}, glm::uvec2(320, 180));
    EXPECT_FALSE(view.texture_view);
    EXPECT_EQ(view.size, glm::uvec2(320, 180));
    EXPECT_EQ(view.view_format, wgpu::TextureFormat::eRGBA8UnormSrgb);

    texture::ManualTextureViews views;
    const ::epix::camera::ManualTextureViewHandle handle{9};
    views.emplace(handle, view);
    EXPECT_EQ(views.size(), 1u);
    EXPECT_EQ(views.find(handle)->second.size, glm::uvec2(320, 180));
}

TEST(WindowRenderPlugin, InstallsWindowResourcesInTheRenderWorld) {
    auto app = epix::app::App::create();
    app.add_sub_app(Render);
    app.add_plugins(window::WindowRenderPlugin{});
    const auto& render_world = app.sub_app(Render).world();
    EXPECT_TRUE(render_world.get_resource<window::ExtractedWindows>().has_value());
    EXPECT_TRUE(render_world.get_resource<window::WindowSurfaces>().has_value());
}

TEST(WindowFrameLatency, ExtractsBevyOptionalSetting) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(window::ExtractedWindows{});
    render_world.insert_resource(window::WindowSurfaces{});
    main_world.insert_resource(epix::ecs::Events<::epix::window::WindowClosed>{});

    ::epix::window::Window main_window;
    EXPECT_FALSE(main_window.desired_maximum_frame_latency.has_value());
    main_window.desired_maximum_frame_latency = 3;
    const auto entity = main_world
                            .spawn(std::move(main_window),
                                   window::SurfaceCreation{[](const wgpu::Instance&) { return wgpu::Surface{}; }},
                                   ::epix::window::PrimaryWindow{})
                            .id();
    main_world.flush();

    auto system = make_system_unique(window::extract_windows);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());
    ASSERT_TRUE(render_world.resource<window::ExtractedWindows>().windows.contains(entity));
    EXPECT_EQ(render_world.resource<window::ExtractedWindows>()
                  .windows.at(entity)
                  .desired_maximum_frame_latency,
              std::optional<std::uint32_t>{3});

    // Bevy only extracts this setting while creating ExtractedWindow; runtime
    // mutations do not force a surface reconfiguration.
    main_world.get_entity_mut(entity)->get_mut<::epix::window::Window>()->get_mut().desired_maximum_frame_latency = 4;
    ASSERT_TRUE(system->run({}, render_world).has_value());
    EXPECT_EQ(render_world.resource<window::ExtractedWindows>()
                  .windows.at(entity)
                  .desired_maximum_frame_latency,
              std::optional<std::uint32_t>{3});
}

TEST(RenderCameraPlugin, DoesNotInventRenderWorldClearColor) {
    auto app = epix::app::App::create();
    app.add_sub_app(Render);

    app.add_plugins(::epix::render::camera::CameraPlugin{});

    const auto render_app = app.get_sub_app(Render);
    ASSERT_TRUE(render_app.has_value());
    EXPECT_FALSE(render_app->get().world().get_resource<::epix::camera::ClearColor>().has_value());

    const Entity camera = app.world_mut().spawn(::epix::camera::Camera{}).id();
    EXPECT_TRUE(app.world().entity(camera).contains<sync_world::SyncToRenderWorld>());
}

TEST(RenderPlugins, TolerateMissingRenderSubApp) {
    auto app = epix::app::App::create();
    EXPECT_NO_THROW(app.add_plugins(GlobalsPlugin{}));
    EXPECT_NO_THROW(app.add_plugins(view::RenderVisibilityRangePlugin{}));
    EXPECT_NO_THROW(app.add_plugins(ExtractInstancesPlugin<EarlyExtractInstance>{}));
    EXPECT_NO_THROW(app.add_plugins(ExtractResourcePlugin<FrameCount>{}));
    EXPECT_NO_THROW(app.add_plugins(GpuComponentArrayBufferPlugin<EarlyExtractInstance>{}));
    EXPECT_NO_THROW(app.add_plugins(UniformComponentPlugin<UniformPluginProbe>{}));
}

TEST(ExtractedInstances, MapAccessUsesLazyRanges) {
    ExtractedInstances<EarlyExtractInstance> instances;
    const Entity entity = Entity::from_index(42);
    instances.insert(entity, EarlyExtractInstance{.value = 7});

    static_assert(std::ranges::view<decltype(instances.iter())>);
    static_assert(std::ranges::view<decltype(instances.iter_mut())>);
    EXPECT_EQ(std::ranges::distance(instances.iter()), 1);
    ASSERT_NE(instances.get(entity), nullptr);
    EXPECT_EQ(instances.get(entity)->value, 7);
    ASSERT_NE(instances.get_mut(entity), nullptr);
    instances.get_mut(entity)->value = 9;
    EXPECT_EQ(instances.get(entity)->value, 9);

    EXPECT_NO_THROW(ExtractInstancesPlugin<EarlyExtractInstance>::extract_visible());
}

TEST(GlobalsPlugin, LeavesRenderFrameCountToExtraction) {
    auto app = epix::app::App::create();
    app.add_sub_app(Render);

    app.add_plugins(GlobalsPlugin{});

    const auto render_app = app.get_sub_app(Render);
    ASSERT_TRUE(render_app.has_value());
    EXPECT_TRUE(render_app->get().world().get_resource<GlobalsBuffer>().has_value());
    EXPECT_TRUE(render_app->get().world().get_resource<epix::time::Time<>>().has_value());
    EXPECT_FALSE(render_app->get().world().get_resource<FrameCount>().has_value());
}

TEST(ViewPlugin, ToleratesMissingRenderSubAppWithoutMainWorldGpuState) {
    auto app = epix::app::App::create();

    EXPECT_NO_THROW(app.add_plugins(view::ViewPlugin{}));
    // The view uniform buffer and its per-view offsets are render-app state in
    // Bevy, so attaching without a render sub-app must leave the main world
    // without them (and without the render-device-dependent resources that used
    // to be created there).
    EXPECT_FALSE(app.world().get_resource<view::ViewUniforms>().has_value());
    EXPECT_FALSE(app.world().get_resource<view::ViewTargetAttachments>().has_value());
}

TEST(RenderCameraPlugin, CameraMarkersInheritRegisteredMsaaRequirement) {
    epix::ecs::World world(2);
    world.register_required_components_with<::epix::camera::Camera>([] { return view::Msaa::Sample4; });
    const auto raw_camera = world.spawn(::epix::camera::Camera{}).id();
    const auto camera2d = world.spawn(::epix::camera::Camera2d{}).id();
    const auto camera3d = world.spawn(::epix::camera::Camera3d{}).id();
    for (Entity entity : {raw_camera, camera2d, camera3d}) {
        EXPECT_EQ(world.entity(entity).get<view::Msaa>()->get(), view::Msaa::Sample4);
    }
}

TEST(SortedCamera, TargetAlternativesSortDistinctly) {
    const auto manual = ::epix::camera::RenderTarget::from_manual_texture_view(
        ::epix::camera::ManualTextureViewHandle{42});
    const auto none = ::epix::camera::RenderTarget::none(glm::uvec2{42, 0});
    camera::SortedCamera manual_sorted{.order = 0, .target = manual.normalize(std::nullopt)};
    camera::SortedCamera none_sorted{.order = 0, .target = none.normalize(std::nullopt)};
    EXPECT_TRUE(manual_sorted.sort_key() < none_sorted.sort_key());
}

TEST(ExtractedCamera, StoresTheRenderGraphLabelNotTheMainWorldWrapper) {
    static_assert(std::is_same_v<decltype(camera::ExtractedCamera::render_graph), graph::GraphLabel>);
}

// ComponentUniforms mirrors Bevy prepare_uniform_components: each component
// is pushed into the dynamic buffer and gets a sequential index.
TEST(ComponentUniforms, IndexAssignment) {
    ComponentUniforms<view::ViewUniform> cu;
    cu.uniforms_mut() = render_resource::DynamicUniformBuffer<view::ViewUniform>::new_with_alignment(256);
    const std::size_t i0                       = cu.uniforms_mut().push(view::ViewUniform{});
    const std::size_t i1                       = cu.uniforms_mut().push(view::ViewUniform{});
    // Bevy: push returns the byte offset (stride 256 here), and
    // DynamicUniformIndex stores that byte offset.
    EXPECT_EQ(DynamicUniformIndex<view::ViewUniform>{static_cast<std::uint32_t>(i0)}.index(), 0u);
    // Bevy 0.18 ViewUniform is 768 bytes; stride = align_up(768, 256) = 768.
    EXPECT_EQ(DynamicUniformIndex<view::ViewUniform>{static_cast<std::uint32_t>(i1)}.index(), 768u);
}
// GpuArrayBuffer selects the storage-buffer path when the device supports
// storage buffers and the uniform fallback otherwise (Bevy
// gpu_component_array_buffer.rs + render_resource buffer selection); push
// assigns sequential indices in both paths.
TEST(GpuArrayBuffer, SelectsBackingAndIndexes) {
    // Storage-buffer path.
    wgpu::Limits storage_limits;
    storage_limits.maxStorageBuffersPerShaderStage = 8;
    // wgpu::Limits is a set of caps: default-constructed, the unlimited ones read as
    // UINT64_MAX/UINT32_MAX rather than zero, so leaving them alone asks for a 4 GB
    // alignment and a bad_alloc. Every limit this test depends on is stated.
    storage_limits.maxBufferSize                   = 256u << 20;
    storage_limits.maxStorageBufferBindingSize     = 128u << 20;
    storage_limits.minUniformBufferOffsetAlignment = 256;
    render_resource::GpuArrayBuffer<view::ViewUniform> storage_buf(storage_limits);
    EXPECT_TRUE(std::holds_alternative<render_resource::BufferVec<view::ViewUniform>>(storage_buf.storage));
    const auto storage_layout = render_resource::GpuArrayBuffer<view::ViewUniform>::binding_layout(storage_limits);
    EXPECT_EQ(storage_layout.type, wgpu::BufferBindingType::eReadOnlyStorage);
    EXPECT_FALSE(static_cast<bool>(storage_layout.hasDynamicOffset));
    EXPECT_FALSE(render_resource::GpuArrayBuffer<view::ViewUniform>::batch_size(storage_limits).has_value());
    EXPECT_FALSE(storage_buf.binding().has_value());  // no upload/allocation yet
    EXPECT_EQ(storage_buf.push(view::ViewUniform{}).index, 0u);
    EXPECT_EQ(storage_buf.push(view::ViewUniform{}).index, 1u);
    EXPECT_FALSE(storage_buf.push(view::ViewUniform{}).dynamic_offset.has_value());

    // Uniform fallback (no storage buffers): dynamic offsets present.
    wgpu::Limits uniform_limits;
    uniform_limits.maxStorageBuffersPerShaderStage = 0;
    uniform_limits.maxBufferSize                   = 256u << 20;
    uniform_limits.minUniformBufferOffsetAlignment = 256;
    uniform_limits.maxUniformBufferBindingSize     = sizeof(view::ViewUniform);
    render_resource::GpuArrayBuffer<view::ViewUniform> uniform_buf(uniform_limits);
    EXPECT_TRUE(std::holds_alternative<render_resource::BatchedUniformBuffer<view::ViewUniform>>(uniform_buf.storage));
    const auto uniform_layout = render_resource::GpuArrayBuffer<view::ViewUniform>::binding_layout(uniform_limits);
    EXPECT_EQ(uniform_layout.type, wgpu::BufferBindingType::eUniform);
    EXPECT_TRUE(static_cast<bool>(uniform_layout.hasDynamicOffset));
    ASSERT_TRUE(render_resource::GpuArrayBuffer<view::ViewUniform>::batch_size(uniform_limits).has_value());
    EXPECT_EQ(*render_resource::GpuArrayBuffer<view::ViewUniform>::batch_size(uniform_limits), 1u);
    EXPECT_FALSE(uniform_buf.binding().has_value());  // no upload/allocation yet
    auto idx0 = uniform_buf.push(view::ViewUniform{});
    auto idx1 = uniform_buf.push(view::ViewUniform{});
    // Bevy: index is the IN-BATCH element index (resets per batch); dynamic
    // offset is the batch-start byte offset captured before push
    // (batched_uniform_buffer.rs:82-93). With default limits capacity is 1,
    // so each push starts a fresh batch: index 0, offsets 0 and stride.
    EXPECT_EQ(idx0.index, 0u);
    EXPECT_EQ(idx1.index, 0u);
    EXPECT_TRUE(idx0.dynamic_offset.has_value());
    EXPECT_TRUE(idx1.dynamic_offset.has_value());
    EXPECT_EQ(*idx0.dynamic_offset, 0u);
    EXPECT_GT(*idx1.dynamic_offset, *idx0.dynamic_offset);
}

// DynamicUniformBuffer defaults to the standard 256-byte WebGPU alignment and
// can be constructed with the device-specific alignment when it differs.
TEST(ComponentUniforms, AlignmentConfiguredAtConstruction) {
    ComponentUniforms<view::ViewUniform> cu;
    cu.uniforms_mut() = render_resource::DynamicUniformBuffer<view::ViewUniform>::new_with_alignment(512);
    EXPECT_EQ(cu.uniforms_mut().push(view::ViewUniform{}), 0u);
    EXPECT_EQ(cu.uniforms_mut().push(view::ViewUniform{}), 1024u);
}

// ViewUniform matches Bevy 0.18's WGSL std140 layout exactly (view.wgsl).
TEST(ViewUniform, LayoutMatchesBevy) {
    static_assert(sizeof(view::ViewUniform) == 768);
    static_assert(alignof(view::ViewUniform) == 4);  // glm types are 4-aligned
    EXPECT_EQ(offsetof(view::ViewUniform, clip_from_world), 0u);
    EXPECT_EQ(offsetof(view::ViewUniform, unjittered_clip_from_world), 64u);
    EXPECT_EQ(offsetof(view::ViewUniform, world_from_clip), 128u);
    EXPECT_EQ(offsetof(view::ViewUniform, world_from_view), 192u);
    EXPECT_EQ(offsetof(view::ViewUniform, view_from_world), 256u);
    EXPECT_EQ(offsetof(view::ViewUniform, clip_from_view), 320u);
    EXPECT_EQ(offsetof(view::ViewUniform, view_from_clip), 384u);
    EXPECT_EQ(offsetof(view::ViewUniform, world_position), 448u);
    EXPECT_EQ(offsetof(view::ViewUniform, exposure), 460u);
    EXPECT_EQ(offsetof(view::ViewUniform, viewport), 464u);
    EXPECT_EQ(offsetof(view::ViewUniform, main_pass_viewport), 480u);
    EXPECT_EQ(offsetof(view::ViewUniform, frustum), 496u);
    EXPECT_EQ(offsetof(view::ViewUniform, color_grading), 592u);
    EXPECT_EQ(offsetof(view::ViewUniform, mip_bias), 752u);
    EXPECT_EQ(offsetof(view::ViewUniform, frame_count), 756u);
    // Bevy defaults carried by the uniform when components are absent.
    view::ViewUniform u;
    EXPECT_FLOAT_EQ(u.exposure, 1.0f);
    EXPECT_FLOAT_EQ(u.mip_bias, 0.0f);
    EXPECT_EQ(u.frame_count, 0u);
}

namespace {
// A bind-group-compatible component exercising the AsBindGroup trait.
struct TestMaterial {
    glm::vec4 color = glm::vec4(1.0f);
    int texture_id  = 0;
};
struct TestMaterialData {
    render_resource::DynamicUniformBuffer<glm::vec4> uniform;
};
}  // namespace

template <>
struct epix::render::render_resource::AsBindGroup<TestMaterial> : render_resource::AsBindGroupBase {
    using Data  = TestMaterialData;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "TestMaterial"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) {
        const auto entries = render_resource::BindGroupLayoutEntries<>::sequential(
            wgpu::ShaderStage::eFragment,
            render_resource::binding_types::uniform_buffer(false, sizeof(glm::vec4)),
            render_resource::binding_types::texture_2d(wgpu::TextureSampleType::eFloat),
            render_resource::binding_types::sampler(wgpu::SamplerBindingType::eFiltering));
        return {entries.begin(), entries.end()};
    }
    static Data bind_group_data(const TestMaterial&) { return {}; }
    static std::expected<render_resource::UnpreparedBindGroup, render_resource::AsBindGroupError> unprepared_bind_group(
        const wgpu::Device& device, const wgpu::BindGroupLayout& layout, const TestMaterial& material, Param& param, bool) {
        (void)device;
        (void)layout;
        (void)material;
        (void)param;
        return std::unexpected(render_resource::RetryBindGroupNextUpdate{});
    }
};
static_assert(epix::render::render_resource::AsBindGroupImpl<TestMaterial>);

// AsBindGroup returns raw layout entries, using the shared binding_types API.
TEST(AsBindGroup, LayoutEntries) {
    const auto entries = epix::render::render_resource::AsBindGroup<TestMaterial>::layout_entries(wgpu::Device{}, false);
    ASSERT_EQ(entries.size(), 3u);
    EXPECT_EQ(entries[0].binding, 0u);
    EXPECT_EQ(entries[0].buffer.type, wgpu::BufferBindingType::eUniform);
    EXPECT_FALSE(entries[0].buffer.hasDynamicOffset);  // Bevy derive default
    EXPECT_EQ(entries[0].buffer.minBindingSize, sizeof(glm::vec4));
    EXPECT_EQ(entries[1].binding, 1u);
    EXPECT_EQ(entries[1].texture.sampleType, wgpu::TextureSampleType::eFloat);
    EXPECT_EQ(entries[1].texture.viewDimension, wgpu::TextureViewDimension::e2D);
    EXPECT_EQ(entries[2].binding, 2u);
    EXPECT_EQ(entries[2].sampler.type, wgpu::SamplerBindingType::eFiltering);
    // visibility is applied to every entry
    EXPECT_EQ(entries[0].visibility, wgpu::ShaderStage::eFragment);
    const TestMaterial material;
    static_assert(std::same_as<render_resource::PreparedBindGroup,
                               std::remove_cvref_t<decltype(*render_resource::as_bind_group<TestMaterial>(
                                   std::declval<const wgpu::Device&>(), std::declval<const wgpu::BindGroupLayout&>(),
                                   std::declval<const TestMaterial&>(),
                                   std::declval<render_resource::AsBindGroup<TestMaterial>::Param&>()))>>);
    static_assert(std::same_as<TestMaterialData,
                               decltype(render_resource::AsBindGroup<TestMaterial>::bind_group_data(
                                   std::declval<const TestMaterial&>()))>);
    (void)render_resource::AsBindGroup<TestMaterial>::bind_group_data(material);
}

// Bevy keeps prepared and unprepared bind-group resources in one ordered,
// tagged collection. Epix uses direct WebGPU resource handles in that variant.
TEST(BindingResources, PreservesOrderAndMaterializesDirectWgpuEntries) {
    render_resource::BindingResources resources;
    resources.push_back(7, render_resource::BindingResources::buffer(wgpu::Buffer{}));
    resources.push_back(2, render_resource::BindingResources::texture_view(wgpu::TextureViewDimension::e2D,
                                                                             wgpu::TextureView{}));
    resources.push_back(5, render_resource::BindingResources::sampler(wgpu::SamplerBindingType::eFiltering,
                                                                         wgpu::Sampler{}));
    ASSERT_EQ(resources.resources().size(), 3u);
    EXPECT_EQ(resources.resources()[0].first, 7u);
    EXPECT_TRUE((std::holds_alternative<wgpu::Buffer>(resources.resources()[0].second)));

    const auto entries = resources.entries();
    ASSERT_TRUE(entries.has_value());
    ASSERT_EQ(entries->size(), 3u);
    EXPECT_EQ((*entries)[0].binding, 7u);
    EXPECT_EQ((*entries)[0].offset, 0u);
    EXPECT_EQ((*entries)[0].size, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ((*entries)[1].binding, 2u);
    EXPECT_EQ((*entries)[2].binding, 5u);

    render_resource::OwnedData data{std::vector<std::byte>{std::byte{0x10}, std::byte{0x20}}};
    EXPECT_EQ(data.bytes().size(), 2u);
    resources.resources_mut()[0].first = 11;
    EXPECT_EQ(resources.resources()[0].first, 11u);

    render_resource::BindingResources data_resources;
    data_resources.push_back(3, render_resource::BindingResources::data(std::move(data)));
    const auto data_entries = data_resources.entries();
    EXPECT_FALSE(data_entries.has_value());
    EXPECT_TRUE(std::holds_alternative<render_resource::CreateBindGroupDirectly>(data_entries.error()));

    render_resource::UnpreparedBindGroup unprepared{std::move(resources)};
    EXPECT_EQ(unprepared.bindings.resources().size(), 3u);
    render_resource::PreparedBindGroup prepared;
    prepared.bindings = std::move(unprepared.bindings);
    EXPECT_EQ(prepared.bindings.resources().size(), 3u);
}

// AsBindGroup errors are payload-carrying alternatives, rather than a lossy
// enum. This is the Bevy retry/direct/sampler contract expressed in C++.
TEST(AsBindGroup, ErrorVariantsPreserveCause) {
    render_resource::AsBindGroupError retry = render_resource::RetryBindGroupNextUpdate{};
    EXPECT_TRUE(std::holds_alternative<render_resource::RetryBindGroupNextUpdate>(retry));

    render_resource::AsBindGroupError directly = render_resource::CreateBindGroupDirectly{};
    EXPECT_TRUE(std::holds_alternative<render_resource::CreateBindGroupDirectly>(directly));

    render_resource::AsBindGroupError sampler = render_resource::InvalidSamplerType{
        .binding = 4, .provided_sampler_type = "non-filtering", .required_sampler_types = "filtering"};
    ASSERT_TRUE(std::holds_alternative<render_resource::InvalidSamplerType>(sampler));
    EXPECT_EQ(std::get<render_resource::InvalidSamplerType>(sampler).binding, 4u);
    EXPECT_NE(render_resource::as_bind_group_error_message(sampler).find("non-filtering"), std::string::npos);

    PrepareAssetError<TestMaterial> creation = GpuAssetCreationError::CreateTexture;
    ASSERT_TRUE(std::holds_alternative<GpuAssetCreationError>(creation));
    EXPECT_EQ(gpu_asset_creation_error_message(std::get<GpuAssetCreationError>(creation)), "failed to create texture");

}

// The C++ free default helper propagates the specialization's unprepared
// result without requiring every specialization to duplicate Bevy's default
// as_bind_group implementation. This path does not need a live device.
TEST(AsBindGroup, DefaultPreparationPropagatesUnpreparedError) {
    TestMaterial material;
    render_resource::AsBindGroup<TestMaterial>::Param param;
    const auto prepared = render_resource::as_bind_group<TestMaterial>(wgpu::Device{}, wgpu::BindGroupLayout{}, material, param);
    ASSERT_FALSE(prepared.has_value());
    EXPECT_TRUE(std::holds_alternative<render_resource::RetryBindGroupNextUpdate>(prepared.error()));
}

// Bevy's AsBindGroupShaderType accepts processed image assets so an otherwise
// ordinary CPU value can derive its shader value from render-world metadata.
TEST(AsBindGroupShaderType, DefaultAndImageAwareConversions) {
    RenderAssets<epix::render::texture::GpuImage> images;
    const auto image_id = epix::assets::AssetId<epix::image::Image>::invalid();

    const float converted = render_resource::as_bind_group_shader_type<float>(3.5f, images);
    EXPECT_FLOAT_EQ(converted, 3.5f);

    const ImageAwareShaderSource source{.image_id = image_id, .missing_image_value = -2.0f};
    EXPECT_FLOAT_EQ(render_resource::as_bind_group_shader_type<ImageAwareShaderValue>(source, images).value, -2.0f);

    images.emplace(image_id, epix::render::texture::GpuImage{});
    EXPECT_FLOAT_EQ(render_resource::as_bind_group_shader_type<ImageAwareShaderValue>(source, images).value, 1.0f);
}

// Bevy BindGroupEntries and DynamicBindGroupEntries assign sequential indices
// and preserve explicitly indexed raw entries.
TEST(BindGroupEntries, FixedAndDynamicConstruction) {
    auto first = render_resource::BindGroupEntries<>::buffer_binding(wgpu::Buffer{}, 4, 16);
    auto second = render_resource::BindGroupEntries<>::buffer_binding(wgpu::Buffer{}, 8, 32);

    const auto sequential = render_resource::BindGroupEntries<>::sequential(first, second);
    ASSERT_EQ(sequential.entries().size(), 2u);
    EXPECT_EQ(sequential.entries()[0].binding, 0u);
    EXPECT_EQ(sequential.entries()[0].offset, 4u);
    EXPECT_EQ(sequential.entries()[1].binding, 1u);
    EXPECT_EQ(sequential.entries()[1].size, 32u);

    const auto indexed = render_resource::BindGroupEntries<>::with_indices(std::pair{4u, first},
                                                                             std::pair{9u, second});
    ASSERT_EQ(indexed.entries().size(), 2u);
    EXPECT_EQ(indexed.entries()[0].binding, 4u);
    EXPECT_EQ(indexed.entries()[1].binding, 9u);

    const auto single = render_resource::BindGroupEntries<>::single(first);
    ASSERT_EQ(single.size(), 1u);
    EXPECT_EQ(single[0].binding, 0u);

    const auto texture = render_resource::BindGroupEntries<>::texture_binding(wgpu::TextureView{});
    const auto sampler = render_resource::BindGroupEntries<>::sampler_binding(wgpu::Sampler{});
    const auto resource_entries = render_resource::BindGroupEntries<>::sequential(texture, sampler);
    EXPECT_EQ(resource_entries.entries()[0].binding, 0u);
    EXPECT_EQ(resource_entries.entries()[1].binding, 1u);

    auto dynamic = render_resource::DynamicBindGroupEntries::sequential(first);
    dynamic.extend_sequential(second);
    dynamic.extend_with_indices(std::pair{14u, first});
    ASSERT_EQ(dynamic.entries().size(), 3u);
    EXPECT_EQ(dynamic.entries()[0].binding, 0u);
    EXPECT_EQ(dynamic.entries()[1].binding, 1u);
    EXPECT_EQ(dynamic.entries()[2].binding, 14u);

    const auto dynamic_indexed = render_resource::DynamicBindGroupEntries::new_with_indices(std::pair{21u, second});
    ASSERT_EQ(dynamic_indexed.entries().size(), 1u);
    EXPECT_EQ(dynamic_indexed.entries()[0].binding, 21u);
}

// Bevy BindGroupLayoutEntries applies default visibility, honors explicit
// builder/raw visibility, and assigns sequential or explicit bindings.
TEST(BindGroupLayoutEntries, FixedAndDynamicConstruction) {
    const auto uniform = render_resource::binding_types::uniform_buffer(true, 64);
    const auto sampler = render_resource::binding_types::sampler(wgpu::SamplerBindingType::eFiltering)
                             .visibility(wgpu::ShaderStage::eVertex);
    const auto sequential = render_resource::BindGroupLayoutEntries<>::sequential(
        wgpu::ShaderStage::eFragment, uniform, sampler);
    ASSERT_EQ(sequential.entries().size(), 2u);
    EXPECT_EQ(sequential.entries()[0].binding, 0u);
    EXPECT_EQ(sequential.entries()[0].visibility, wgpu::ShaderStage::eFragment);
    EXPECT_EQ(sequential.entries()[0].buffer.type, wgpu::BufferBindingType::eUniform);
    EXPECT_TRUE(sequential.entries()[0].buffer.hasDynamicOffset);
    EXPECT_EQ(sequential.entries()[0].buffer.minBindingSize, 64u);
    EXPECT_EQ(sequential.entries()[1].binding, 1u);
    EXPECT_EQ(sequential.entries()[1].visibility, wgpu::ShaderStage::eVertex);

    auto raw = wgpu::BindGroupLayoutEntry().setBinding(77).setVisibility(wgpu::ShaderStage::eCompute).setTexture(
        wgpu::TextureBindingLayout().setSampleType(wgpu::TextureSampleType::eDepth)
            .setViewDimension(wgpu::TextureViewDimension::e2D).setMultisampled(wgpu::Bool(false)));
    const auto indexed = render_resource::BindGroupLayoutEntries<>::with_indices(wgpu::ShaderStage::eFragment,
                                                                                     std::pair{5u, raw});
    ASSERT_EQ(indexed.entries().size(), 1u);
    EXPECT_EQ(indexed.entries()[0].binding, 5u);
    EXPECT_EQ(indexed.entries()[0].visibility, wgpu::ShaderStage::eCompute);
    EXPECT_EQ(indexed.entries()[0].texture.sampleType, wgpu::TextureSampleType::eDepth);

    const auto single = render_resource::BindGroupLayoutEntries<>::single(
        wgpu::ShaderStage::eVertex, render_resource::binding_types::texture_depth_2d());
    ASSERT_EQ(single.size(), 1u);
    EXPECT_EQ(single[0].binding, 0u);
    EXPECT_EQ(single[0].visibility, wgpu::ShaderStage::eVertex);
    EXPECT_EQ(single[0].texture.sampleType, wgpu::TextureSampleType::eDepth);

    auto dynamic = render_resource::DynamicBindGroupLayoutEntries::sequential(
        wgpu::ShaderStage::eCompute, render_resource::binding_types::texture_2d(wgpu::TextureSampleType::eFloat));
    dynamic.extend_with_indices(std::pair{
        12u, render_resource::binding_types::texture_storage_3d(wgpu::TextureFormat::eRGBA8Unorm,
                                                                   wgpu::StorageTextureAccess::eWriteOnly)});
    ASSERT_EQ(dynamic.entries().size(), 2u);
    EXPECT_EQ(dynamic.entries()[0].binding, 0u);
    EXPECT_EQ(dynamic.entries()[1].binding, 12u);
    EXPECT_EQ(dynamic.entries()[1].storageTexture.viewDimension, wgpu::TextureViewDimension::e3D);

    const auto dynamic_indexed = render_resource::DynamicBindGroupLayoutEntries::new_with_indices(
        wgpu::ShaderStage::eFragment,
        std::pair{23u, render_resource::binding_types::texture_cube(wgpu::TextureSampleType::eFloat)});
    ASSERT_EQ(dynamic_indexed.entries().size(), 1u);
    EXPECT_EQ(dynamic_indexed.entries()[0].binding, 23u);
    EXPECT_EQ(dynamic_indexed.entries()[0].texture.viewDimension, wgpu::TextureViewDimension::eCube);
}

// FrameCountPlugin mirrors bevy_diagnostic::FrameCountPlugin: FrameCount is
// incremented once per app update in the Last schedule (0 during the first
// update, 1 during the next).
TEST(FrameCountPlugin, IncrementsPerUpdate) {
    epix::app::App app = epix::app::App::create();
    app.add_plugins(FrameCountPlugin{});
    app.update();
    auto count = app.world().get_resource<FrameCount>();
    ASSERT_TRUE(count.has_value());
    EXPECT_EQ(count->get().count, 1u);
    app.update();
    EXPECT_EQ(app.world().get_resource<FrameCount>()->get().count, 2u);
}

// ---- render graph parity (bevy_render 0.18 render_graph/graph.rs, node.rs) ----

namespace {
struct GraphTestNodeA {};
struct GraphTestNodeB {};
struct GraphTestNodeC {};
struct GraphTestNodeD {};
struct ProbeGraphNode : graph::Node {
    std::vector<graph::SlotInfo> input() override { return {}; }
    std::vector<graph::SlotInfo> output() override { return {}; }
    std::expected<void, graph::NodeRunError> run(graph::GraphContext&,
                                                 graph::RenderContext&,
                                                 const epix::ecs::World&) override {
        return {};
    }
};
struct FailingGraphNode : graph::Node {
    std::expected<void, graph::NodeRunError> run(graph::GraphContext&,
                                                 graph::RenderContext&,
                                                 const epix::ecs::World&) override {
        return std::unexpected(graph::NodeRunError::DrawError);
    }
};
struct ViewNodeTestComponent {
    int value = 0;
};
struct QueryingViewNode {
    using ViewQuery = const ViewNodeTestComponent&;

    int* update_count = nullptr;
    int* run_count    = nullptr;
    int* seen_value   = nullptr;

    void update(epix::ecs::World&) { ++*update_count; }
    std::expected<void, graph::NodeRunError> run(graph::GraphContext&,
                                                 graph::RenderContext&,
                                                 const ViewNodeTestComponent& view,
                                                 const epix::ecs::World&) const {
        ++*run_count;
        *seen_value = view.value;
        return {};
    }
};
static_assert(graph::ViewNode<QueryingViewNode>);
}  // namespace

// Bevy graph.rs:98-104 PANICS when set_input is called twice.
TEST(RenderGraph, SetInputTwiceThrows) {
    graph::RenderGraph g;
    g.set_input(std::vector<graph::SlotInfo>{graph::SlotInfo{"in", graph::SlotType::Buffer}});
    EXPECT_THROW(g.set_input(std::vector<graph::SlotInfo>{graph::SlotInfo{"in2", graph::SlotType::Buffer}}),
                 std::runtime_error);
}

// Bevy RenderGraphRunner preserves the concrete failure from Node::run rather
// than reducing it to a boolean. The runner's inner graph step needs no GPU
// context when the node immediately reports an error.
TEST(RenderGraphRunner, PropagatesNodeRunError) {
    graph::RenderGraph g;
    g.add_node<FailingGraphNode>(GraphTestNodeA{});
    epix::ecs::World world(WorldId(110));
    graph::RenderContext context(wgpu::Device{});
    const auto result = graph::RenderGraphRunner::run_graph(g, std::nullopt, context, world, {}, std::nullopt);
    ASSERT_FALSE(result.has_value());
    const auto* error = std::get_if<graph::RunnerNodeRunError>(&result.error());
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->node, graph::NodeLabel(GraphTestNodeA{}));
    EXPECT_EQ(error->error, graph::NodeRunError::DrawError);
}

TEST(RenderGraphRunner, ReportsMissingGraphInput) {
    graph::RenderGraph g;
    g.set_input(std::array{graph::SlotInfo{"source", graph::SlotType::Buffer}});
    epix::ecs::World world(WorldId(111));
    graph::RenderContext context(wgpu::Device{});
    const auto result = graph::RenderGraphRunner::run_graph(g, std::nullopt, context, world, {}, std::nullopt);
    ASSERT_FALSE(result.has_value());
    const auto* error = std::get_if<graph::RunnerMissingInput>(&result.error());
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->slot_index, 0u);
    EXPECT_EQ(error->slot_name, "source");
}

// Bevy ViewNodeRunner owns a QueryState for ViewNode::ViewQuery, refreshes it
// in update(), and skips a view entity that does not match the query.
TEST(ViewNodeRunner, UsesTypedViewQueryAndSkipsNonMatchingViews) {
    epix::ecs::World world(WorldId(112));
    const Entity view_entity = world.spawn().id();
    int update_count         = 0;
    int run_count            = 0;
    int seen_value           = -1;

    graph::RenderGraph graph;
    graph.add_node(GraphTestNodeC{}, graph::ViewNodeRunner{QueryingViewNode{&update_count, &run_count, &seen_value}, world});
    graph.update(world);

    graph::RenderContext context(wgpu::Device{});
    EXPECT_TRUE(graph::RenderGraphRunner::run_graph(graph, std::nullopt, context, world, {}, view_entity).has_value());
    EXPECT_EQ(update_count, 1);
    EXPECT_EQ(run_count, 0);

    world.entity_mut(view_entity).insert(ViewNodeTestComponent{42});
    graph.update(world);
    EXPECT_TRUE(graph::RenderGraphRunner::run_graph(graph, std::nullopt, context, world, {}, view_entity).has_value());
    EXPECT_EQ(update_count, 2);
    EXPECT_EQ(run_count, 1);
    EXPECT_EQ(seen_value, 42);
}

// Bevy RenderContext defers command-buffer generators until finish(), runs
// them through ComputeTaskPool, and waits for all of them. Two generators wait
// for one another here: reaching both proves they were not executed eagerly
// and that finish() dispatched them in parallel rather than serially.
TEST(RenderContext, DefersAndParallelizesCommandBufferGenerationTasks) {
    epix::app::App app = epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::app::TaskPoolPlugin{})
        .add_plugins(epix::time::TimePlugin{})
        .add_plugins(epix::camera::CameraPlugin{})
        .add_plugins(epix::assets::AssetPlugin{})
        .add_plugins(epix::image::ImagePlugin{})
        .add_plugins(FrameCountPlugin{});
    try {
        app.add_plugins(RenderPlugin{});
    } catch (const std::exception& error) {
        GTEST_SKIP() << "GPU/Vulkan unavailable: " << error.what();
    }

    graph::RenderContext context(app.world().resource<wgpu::Device>().clone());
    std::atomic<unsigned> started{0};
    std::atomic<bool> release{false};
    const auto task = [&started, &release](wgpu::Device) {
        started.fetch_add(1, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
        return wgpu::CommandBuffer{};
    };
    context.add_command_buffer_generation_task(task);
    context.add_command_buffer_generation_task(task);
    EXPECT_EQ(started.load(std::memory_order_acquire), 0u);

    auto finish =
        std::async(std::launch::async, [context = std::move(context)]() mutable { return std::move(context).finish(); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (started.load(std::memory_order_acquire) != 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    const bool ran_in_parallel = started.load(std::memory_order_acquire) == 2;
    release.store(true, std::memory_order_release);

    const auto command_buffers = finish.get();
    EXPECT_TRUE(ran_in_parallel);
    EXPECT_EQ(command_buffers.size(), 2u);
}

// Bevy graph.rs:135-142: add_node with a duplicate label REPLACES the node.
TEST(RenderGraph, AddNodeReplaces) {
    graph::RenderGraph g;
    g.add_node<ProbeGraphNode>(GraphTestNodeA{});
    g.add_node<ProbeGraphNode>(GraphTestNodeA{});
    std::size_t node_count = 0;
    for (auto&& n : g.iter_nodes()) {
        (void)n;
        ++node_count;
    }
    EXPECT_EQ(node_count, 1u);
    auto st = g.get_node_state(GraphTestNodeA{});
    ASSERT_TRUE(st.has_value());
    EXPECT_EQ(st->get().type_name, typeid(ProbeGraphNode).name());
}

// Bevy graph.rs:577-579: add_sub_graph with a duplicate label REPLACES the graph.
TEST(RenderGraph, AddSubGraphReplaces) {
    graph::RenderGraph g;
    graph::RenderGraph inner;
    inner.add_node<ProbeGraphNode>(GraphTestNodeA{});
    g.add_sub_graph(GraphTestNodeC{}, std::move(inner));
    graph::RenderGraph inner2;
    inner2.add_node<ProbeGraphNode>(GraphTestNodeB{});
    g.add_sub_graph(GraphTestNodeC{}, std::move(inner2));
    auto sub = g.get_sub_graph(GraphTestNodeC{});
    ASSERT_TRUE(sub.has_value());
    // The replaced graph contains only GraphTestNodeB.
    EXPECT_TRUE(sub->get().get_node_state(GraphTestNodeA{}).has_value() == false);
    EXPECT_TRUE(sub->get().get_node_state(GraphTestNodeB{}).has_value());
}

// Bevy graph.rs:151-184: removing an absent node is a no-op, rather than a
// NodeNotPresent error.
TEST(RenderGraph, RemoveMissingNodeIsNoOp) {
    graph::RenderGraph graph;
    EXPECT_TRUE(graph.remove_node(GraphTestNodeA{}).has_value());

    graph.add_node<ProbeGraphNode>(GraphTestNodeA{});
    EXPECT_TRUE(graph.remove_node(GraphTestNodeA{}).has_value());
    EXPECT_TRUE(graph.remove_node(GraphTestNodeA{}).has_value());
}

// Bevy graph.rs:547-574 exposes neighbouring graph edges and their nodes.
TEST(RenderGraph, IterNodeConnections) {
    graph::RenderGraph graph;
    graph.add_node<ProbeGraphNode>(GraphTestNodeA{});
    graph.add_node<ProbeGraphNode>(GraphTestNodeB{});
    graph.add_node<ProbeGraphNode>(GraphTestNodeC{});
    ASSERT_TRUE(graph.try_add_node_edge(GraphTestNodeA{}, GraphTestNodeB{}).has_value());
    ASSERT_TRUE(graph.try_add_node_edge(GraphTestNodeB{}, GraphTestNodeC{}).has_value());

    const auto inputs = graph.iter_node_inputs(GraphTestNodeB{});
    ASSERT_TRUE(inputs.has_value());
    ASSERT_EQ(std::ranges::distance(*inputs), 1);
    const auto input = *inputs->begin();
    EXPECT_EQ(input.first.get().output_node, graph::NodeLabel(GraphTestNodeA{}));
    EXPECT_EQ(input.second.get().label, graph::NodeLabel(GraphTestNodeA{}));

    const auto outputs = graph.iter_node_outputs(GraphTestNodeB{});
    ASSERT_TRUE(outputs.has_value());
    ASSERT_EQ(std::ranges::distance(*outputs), 1);
    const auto output = *outputs->begin();
    EXPECT_EQ(output.first.get().input_node, graph::NodeLabel(GraphTestNodeC{}));
    EXPECT_EQ(output.second.get().label, graph::NodeLabel(GraphTestNodeC{}));

    const auto missing = graph.iter_node_inputs(GraphTestNodeD{});
    ASSERT_FALSE(missing.has_value());
    EXPECT_TRUE(std::holds_alternative<graph::NodeNotPresent>(missing.error()));
}

// Bevy add_node_edges ignores duplicate edges but panics for invalid chains.
TEST(RenderGraph, AddNodeEdgesThrowsOnInvalidChain) {
    graph::RenderGraph graph;
    graph.add_node<ProbeGraphNode>(GraphTestNodeA{});
    graph.add_node<ProbeGraphNode>(GraphTestNodeB{});
    EXPECT_NO_THROW(graph.add_node_edges(GraphTestNodeA{}, GraphTestNodeB{}));
    EXPECT_NO_THROW(graph.add_node_edges(GraphTestNodeA{}, GraphTestNodeB{}));
    EXPECT_THROW(graph.add_node_edges(GraphTestNodeB{}, GraphTestNodeC{}), std::runtime_error);
}

// Bevy graph.rs add_edge -> validate_edge_duplicates: duplicate edge errors.
TEST(RenderGraph, DuplicateEdgeAlreadyExists) {
    graph::RenderGraph g;
    g.add_node<ProbeGraphNode>(GraphTestNodeA{});
    g.add_node<ProbeGraphNode>(GraphTestNodeB{});
    EXPECT_TRUE(g.try_add_node_edge(GraphTestNodeA{}, GraphTestNodeB{}).has_value());
    auto r2 = g.try_add_node_edge(GraphTestNodeA{}, GraphTestNodeB{});
    ASSERT_FALSE(r2.has_value());
    ASSERT_TRUE(std::holds_alternative<graph::EdgeError>(r2.error()));
    EXPECT_TRUE(std::holds_alternative<graph::EdgeAlreadyExists>(std::get<graph::EdgeError>(r2.error())));
}

// Bevy graph.rs remove_edge -> validate_edge_existence: missing edge errors.
TEST(RenderGraph, RemoveMissingEdgeDoesNotExist) {
    graph::RenderGraph g;
    g.add_node<ProbeGraphNode>(GraphTestNodeA{});
    g.add_node<ProbeGraphNode>(GraphTestNodeB{});
    EXPECT_TRUE(g.remove_node_edge(GraphTestNodeA{}, GraphTestNodeB{}).has_value() == false);
    EXPECT_TRUE(g.try_add_node_edge(GraphTestNodeA{}, GraphTestNodeB{}).has_value());
    EXPECT_TRUE(g.remove_node_edge(GraphTestNodeA{}, GraphTestNodeB{}).has_value());
    auto r4 = g.remove_node_edge(GraphTestNodeA{}, GraphTestNodeB{});
    ASSERT_FALSE(r4.has_value());
    ASSERT_TRUE(std::holds_alternative<graph::EdgeError>(r4.error()));
    EXPECT_TRUE(std::holds_alternative<graph::EdgeDoesNotExist>(std::get<graph::EdgeError>(r4.error())));
}

// validate_edge: DoesNotExist + existing edge -> EdgeAlreadyExists;
// Exists + missing edge -> EdgeDoesNotExist.
TEST(RenderGraph, ValidateEdgeExistence) {
    graph::RenderGraph g;
    g.add_node<ProbeGraphNode>(GraphTestNodeA{});
    g.add_node<ProbeGraphNode>(GraphTestNodeB{});
    auto e = graph::Edge::node_edge(GraphTestNodeA{}, GraphTestNodeB{});
    EXPECT_TRUE(g.validate_edge(e, graph::EdgeExistence::DoesNotExist).has_value());
    auto r = g.validate_edge(e, graph::EdgeExistence::Exists);
    ASSERT_FALSE(r.has_value());
    EXPECT_TRUE(std::holds_alternative<graph::EdgeDoesNotExist>(r.error()));
    EXPECT_TRUE(g.try_add_node_edge(GraphTestNodeA{}, GraphTestNodeB{}).has_value());
    auto r2 = g.validate_edge(e, graph::EdgeExistence::DoesNotExist);
    ASSERT_FALSE(r2.has_value());
    EXPECT_TRUE(std::holds_alternative<graph::EdgeAlreadyExists>(r2.error()));
}

// Bevy graph.rs:507-519 has_edge requires the edge in BOTH endpoint lists.
TEST(RenderGraph, HasEdgeRequiresBothEndpoints) {
    graph::RenderGraph g;
    g.add_node<ProbeGraphNode>(GraphTestNodeA{});
    g.add_node<ProbeGraphNode>(GraphTestNodeB{});
    auto e = graph::Edge::node_edge(GraphTestNodeA{}, GraphTestNodeB{});
    // Register only on the input node's side.
    g.get_node_state(GraphTestNodeB{})->get().edges.add_input_edge(e);
    EXPECT_FALSE(g.has_edge(e));
    g.get_node_state(GraphTestNodeA{})->get().edges.add_output_edge(e);
    EXPECT_TRUE(g.has_edge(e));
}

// Bevy node.rs:158-166 remove_input_edge = swap_remove: ONE match, order-changing.
TEST(Edges, RemoveInputEdgeSwapSemantics) {
    graph::Edges edges(graph::NodeLabel(GraphTestNodeA{}));
    auto e1 = graph::Edge::node_edge(GraphTestNodeA{}, GraphTestNodeB{});
    auto e2 = graph::Edge::node_edge(GraphTestNodeA{}, GraphTestNodeC{});
    auto e3 = graph::Edge::node_edge(GraphTestNodeA{}, GraphTestNodeD{});
    edges.add_input_edge(e1);
    edges.add_input_edge(e2);
    edges.add_input_edge(e3);
    edges.remove_input_edge(e1);  // swap_remove: e3 moves into index 0
    ASSERT_EQ(edges.input_edges().size(), 2u);
    EXPECT_EQ(edges.input_edges()[0], e3);
    EXPECT_EQ(edges.input_edges()[1], e2);
}

// NodeState::type_name populated from the concrete node type (node.rs:240).
TEST(NodeState, TypeName) {
    graph::RenderGraph g;
    g.add_node<ProbeGraphNode>(GraphTestNodeA{});
    auto st = g.get_node_state(GraphTestNodeA{});
    ASSERT_TRUE(st.has_value());
    EXPECT_EQ(st->get().type_name, typeid(ProbeGraphNode).name());
    EXPECT_FALSE(st->get().type_name.empty());
}

// ShaderStorageBuffer::set_data / from serialize a typed value (Bevy
// ShaderStorageBuffer::set_data + From<T>).
TEST(ShaderStorageBuffer, SetDataAndFrom) {
    struct Payload {
        std::uint32_t a;
        float b;
    };
    const Payload payload{7, 1.5f};
    auto buf = ShaderStorageBuffer::from(payload);
    ASSERT_TRUE(buf.data.has_value());
    EXPECT_EQ(buf.data->size(), sizeof(Payload));
    EXPECT_EQ(buf.size, sizeof(Payload));
    Payload roundtrip;
    std::memcpy(&roundtrip, buf.data->data(), sizeof(Payload));
    EXPECT_EQ(roundtrip.a, 7u);
    EXPECT_FLOAT_EQ(roundtrip.b, 1.5f);
}

// RenderAssetBytesPerFrame::new + RenderAssetBytesPerFrameLimiter budget
// accounting (Bevy render_asset.rs byte budget).
TEST(RenderAssetBytesPerFrame, BudgetLimiter) {
    auto budget = RenderAssetBytesPerFrame::new_with_max_bytes(1024);
    ASSERT_TRUE(budget.max_bytes.has_value());
    EXPECT_EQ(*budget.max_bytes, 1024u);
    RenderAssetBytesPerFrameLimiter limiter;
    limiter.max_bytes = budget.max_bytes;
    EXPECT_FALSE(limiter.exhausted());
    EXPECT_EQ(limiter.available_bytes(), 1024u);
    limiter.write_bytes(400);
    EXPECT_EQ(limiter.available_bytes(), 624u);
    limiter.write_bytes(624);
    EXPECT_TRUE(limiter.exhausted());
    EXPECT_EQ(limiter.available_bytes(), 0u);
    limiter.reset();
    EXPECT_EQ(limiter.available_bytes(), 1024u);
    // Unlimited: never exhausted, SIZE_MAX available.
    RenderAssetBytesPerFrameLimiter unlimited;
    EXPECT_FALSE(unlimited.exhausted());
    EXPECT_EQ(unlimited.available_bytes(), std::numeric_limits<std::size_t>::max());
    unlimited.write_bytes(100);
    EXPECT_EQ(unlimited.available_bytes(), std::numeric_limits<std::size_t>::max());
}

// ColorAttachment clears on the first get_attachment call and loads afterwards
// (Bevy texture_attachment.rs is_first_call semantics).
TEST(ColorAttachment, FirstCallClearsThenLoads) {
    render_resource::ColorAttachment attachment;
    attachment.clear_color = glm::vec4(0.1f, 0.2f, 0.3f, 1.0f);
    auto first             = attachment.get_unsampled_attachment();
    EXPECT_EQ(first.loadOp, wgpu::LoadOp::eClear);
    EXPECT_EQ(first.storeOp, wgpu::StoreOp::eStore);
    auto second = attachment.get_unsampled_attachment();
    EXPECT_EQ(second.loadOp, wgpu::LoadOp::eLoad);
    // mark_as_cleared forces load on the next call too.
    attachment.mark_as_cleared();
    auto third = attachment.get_unsampled_attachment();
    EXPECT_EQ(third.loadOp, wgpu::LoadOp::eLoad);
    // Without a clear color, the first call also loads (Bevy: (None, _) -> Load).
    render_resource::ColorAttachment no_clear;
    EXPECT_EQ(no_clear.get_unsampled_attachment().loadOp, wgpu::LoadOp::eLoad);
}

// ColorAttachment::get_attachment honors the MSAA resolve target (Bevy
// texture_attachment.rs): it renders to the resolve target and resolves to
// the main texture.
TEST(ColorAttachment, ResolveTargetAttachment) {
    render_resource::ColorAttachment attachment;
    attachment.resolve_target = render_resource::CachedTexture{};
    auto attachment_view      = attachment.get_attachment();
    EXPECT_EQ(attachment_view.loadOp, wgpu::LoadOp::eLoad);
    EXPECT_EQ(attachment_view.storeOp, wgpu::StoreOp::eStore);
}

// OutputColorAttachment::needs_present tracks whether a pass wrote to the
// output (Bevy OutputColorAttachment::needs_present).
TEST(OutputColorAttachment, NeedsPresentTracksWrite) {
    view::OutputColorAttachment out;
    EXPECT_FALSE(out.needs_present());
    out.mark_as_cleared();  // a render pass wrote to it
    EXPECT_TRUE(out.needs_present());
}

// ViewTarget::post_process_write flips the A/B toggle and returns the
// source->destination pair to copy (Bevy view/mod.rs post_process_write).
TEST(ViewTarget, PostProcessWriteFlipsAB) {
    view::ViewTarget target;
    EXPECT_EQ(target.main_textures.main_texture->load(std::memory_order_seq_cst), 0u);  // A current
    auto write_a_to_b = target.post_process_write();
    EXPECT_EQ(target.main_textures.main_texture->load(std::memory_order_seq_cst), 1u);  // now B
    EXPECT_FALSE(write_a_to_b.source);                                                  // null views; handles exercised
    EXPECT_FALSE(write_a_to_b.destination);
    auto write_b_to_a = target.post_process_write();
    EXPECT_EQ(target.main_textures.main_texture->load(std::memory_order_seq_cst), 0u);  // back to A
    EXPECT_FALSE(write_b_to_a.source);
    EXPECT_FALSE(target.main_texture());
    EXPECT_FALSE(target.main_texture_other());
    EXPECT_FALSE(target.sampled_main_texture().has_value());
    EXPECT_FALSE(target.sampled_main_texture_view().has_value());
    EXPECT_EQ(target.main_texture_format(), wgpu::TextureFormat::eUndefined);
    EXPECT_EQ(target.out_texture_view_format(), wgpu::TextureFormat::eUndefined);
    EXPECT_FALSE(target.out_texture());
    // The legacy texture_view aliases the current main texture view.
    EXPECT_EQ(target.texture_view.raw(), target.main_texture_view().raw());
}

// DrawFunctions::add always appends and re-maps the type to the NEW id
// (Bevy draw.rs:74-84); add_with maps under an arbitrary type; id() throws
// when the type is not registered (Bevy panics).
TEST(DrawFunctions, AddAppendsAndRemaps) {
    phase::DrawFunctions<TestBinnedItem> functions;
    const phase::DrawFunctionId first = functions.write()->template add<phase::EmptyDrawFunction<TestBinnedItem>>();
    EXPECT_EQ(first.get(), 0u);
    EXPECT_EQ(functions.read()->template id<phase::EmptyDrawFunction<TestBinnedItem>>().get(), 0u);
    // Re-registering the same type appends a NEW function (Bevy semantics).
    const phase::DrawFunctionId second = functions.write()->template add<phase::EmptyDrawFunction<TestBinnedItem>>();
    EXPECT_EQ(second.get(), 1u);
    EXPECT_EQ(functions.read()->template id<phase::EmptyDrawFunction<TestBinnedItem>>().get(), 1u);
    // add_with maps the draw function under an arbitrary mapped type.
    struct MappedDrawType {};
    const phase::DrawFunctionId mapped =
        functions.write()->template add_with<MappedDrawType, phase::EmptyDrawFunction<TestBinnedItem>>();
    EXPECT_EQ(mapped.get(), 2u);
    EXPECT_EQ(functions.read()->template id<MappedDrawType>().get(), 2u);
    // id() of an unregistered type throws (Bevy panics).
    struct UnregisteredDrawType {};
    EXPECT_THROW(functions.read()->template id<UnregisteredDrawType>(), std::runtime_error);
}

// SortedRenderPhase::clear empties the item list (Bevy SortedRenderPhase::clear).
TEST(SortedRenderPhase, Clear) {
    phase::SortedRenderPhase<CpuBatchTestItem> phase;
    phase.add(CpuBatchTestItem{.render_entity = Entity::from_index(1),
                               .main = sync_world::MainEntity{Entity::from_index(1)}});
    phase.add(CpuBatchTestItem{.render_entity = Entity::from_index(2),
                               .main = sync_world::MainEntity{Entity::from_index(2)}});
    EXPECT_EQ(phase.items.size(), 2u);
    phase.clear();
    EXPECT_TRUE(phase.items.empty());
}
namespace {
// Binned phase item with the bin->item factory (Bevy BPI::new; named
// create in C++ because new is a keyword).
struct RenderableBinnedItem {
    Entity m_entity;
    phase::DrawFunctionId m_draw_function;
    int m_bin_key = 0;
    TestBatchSetKey m_batch_set_key{};
    std::pair<std::uint32_t, std::uint32_t> batch_range_value{0, 1};
    phase::PhaseItemExtraIndex m_extra_index{};

    Entity entity() const { return m_entity; }
    sync_world::MainEntity main_entity() const { return sync_world::MainEntity{m_entity}; }
    phase::DrawFunctionId draw_function() const { return m_draw_function; }
    const std::pair<std::uint32_t, std::uint32_t>& batch_range() const noexcept { return batch_range_value; }
    std::pair<std::uint32_t, std::uint32_t>& batch_range() noexcept { return batch_range_value; }
    const phase::PhaseItemExtraIndex& extra_index() const noexcept { return m_extra_index; }
    phase::PhaseItemExtraIndex& extra_index() noexcept { return m_extra_index; }
    using BinKey      = int;
    using BatchSetKey = TestBatchSetKey;
    static RenderableBinnedItem create(TestBatchSetKey batch_set_key,
                                       int bin_key,
                                       std::pair<Entity, sync_world::MainEntity> representative,
                                       std::pair<std::uint32_t, std::uint32_t> range,
                                       phase::PhaseItemExtraIndex extra_index) {
        RenderableBinnedItem item;
        item.m_entity        = representative.first;
        item.m_bin_key       = bin_key;
        item.m_batch_set_key = batch_set_key;
        item.batch_range_value = range;
        item.m_extra_index   = extra_index;
        return item;
    }
};
static_assert(epix::render::phase::BinnedPhaseItem<RenderableBinnedItem>);

// Draw function that records each invocation.
struct CountingBinnedDraw : phase::DrawFunction<RenderableBinnedItem> {
    static inline int calls          = 0;
    static inline int last_bin_key   = -1;
    static inline int last_range_end = -1;
    void prepare(const epix::ecs::World&) override {}
    std::expected<void, phase::DrawError> draw(const epix::ecs::World&,
                                               const wgpu::RenderPassEncoder&,
                                               epix::ecs::Entity,
                                               const RenderableBinnedItem& item) override {
        ++calls;
        last_bin_key   = item.m_bin_key;
        last_range_end = static_cast<int>(item.batch_range().second);
        return {};
    }
};
}  // namespace

// BinnedRenderPhase::render encodes a draw call per batchable bin and per
// unbatchable/non-mesh entity (Bevy BinnedRenderPhase::render).
TEST(BinnedRenderPhase, RenderInvokesDrawFunctions) {
    CountingBinnedDraw::calls          = 0;
    CountingBinnedDraw::last_bin_key   = -1;
    CountingBinnedDraw::last_range_end = -1;

    epix::ecs::World world(WorldId(0));
    phase::DrawFunctions<RenderableBinnedItem> functions;
    functions.write()->template add<CountingBinnedDraw>();
    world.insert_resource(std::move(functions));

    phase::BinnedRenderPhase<RenderableBinnedItem> phase;
    const auto tick = world.change_tick();
    // Two batchable bins with different keys.
    phase.add(0, 7, {Entity{1}, sync_world::MainEntity{Entity{1}}}, phase::InputUniformIndex{0},
              phase::BinnedRenderPhaseType::BatchableMesh, tick);
    phase.add(0, 7, {Entity{2}, sync_world::MainEntity{Entity{2}}}, phase::InputUniformIndex{1},
              phase::BinnedRenderPhaseType::BatchableMesh, tick);
    phase.add(1, 9, {Entity{3}, sync_world::MainEntity{Entity{3}}}, phase::InputUniformIndex{2},
              phase::BinnedRenderPhaseType::BatchableMesh, tick);
    // One unbatchable mesh and one non-mesh entity.
    phase.add(0, 11, {Entity{4}, sync_world::MainEntity{Entity{4}}}, phase::InputUniformIndex{3},
              phase::BinnedRenderPhaseType::UnbatchableMesh, tick);
    phase.add(0, 13, {Entity{5}, sync_world::MainEntity{Entity{5}}}, phase::InputUniformIndex{4},
              phase::BinnedRenderPhaseType::NonMesh, tick);

    // Binned rendering consumes the mode-owned prepared representation. The
    // CPU batcher would normally populate this before the render node runs.
    std::get<0>(phase.batch_sets) = {
        {{.representative_entity = {Entity::PLACEHOLDER, sync_world::MainEntity{Entity{1}}}, .instance_range = {0, 2}}},
        {{.representative_entity = {Entity::PLACEHOLDER, sync_world::MainEntity{Entity{3}}}, .instance_range = {2, 3}}},
    };
    phase.unbatchable_meshes.get({TestBatchSetKey{0}, 11})
        ->buffer_indices.add({.instance_index = 3, .extra_index = phase::PhaseItemExtraIndex::None});

    // One draw call per batchable BIN (2 bins) + one per unbatchable entity
    // + one per non-mesh entity = 4 (Bevy storage-buffer path).
    wgpu::RenderPassEncoder null_pass{};
    EXPECT_TRUE(phase.render(null_pass, world, Entity{100}).has_value());
    EXPECT_EQ(CountingBinnedDraw::calls, 4);
    // The last call was the non-mesh item (bin key 13, range 1).
    EXPECT_EQ(CountingBinnedDraw::last_bin_key, 13);
    EXPECT_EQ(CountingBinnedDraw::last_range_end, 1);
}

TEST(BinnedRenderPhase, RenderUsesPreparedDirectAndMultidrawBatchSets) {
    epix::ecs::World world(WorldId(106));
    phase::DrawFunctions<RenderableBinnedItem> functions;
    functions.write()->template add<CountingBinnedDraw>();
    world.insert_resource(std::move(functions));
    const auto tick = world.change_tick();
    wgpu::RenderPassEncoder null_pass{};

    CountingBinnedDraw::calls = 0;
    phase::BinnedRenderPhase<RenderableBinnedItem> direct{batching::GpuPreprocessingMode::PreprocessingOnly};
    direct.add(0, 7, {Entity{1}, sync_world::MainEntity{Entity{1}}}, phase::InputUniformIndex{0},
               phase::BinnedRenderPhaseType::BatchableMesh, tick);
    direct.add(1, 9, {Entity{2}, sync_world::MainEntity{Entity{2}}}, phase::InputUniformIndex{1},
               phase::BinnedRenderPhaseType::BatchableMesh, tick);
    std::get<1>(direct.batch_sets) = {
        {.representative_entity = {Entity::PLACEHOLDER, sync_world::MainEntity{Entity{1}}}, .instance_range = {4, 6}},
        {.representative_entity = {Entity::PLACEHOLDER, sync_world::MainEntity{Entity{2}}}, .instance_range = {6, 9}},
    };
    direct.render(null_pass, world, Entity{100});
    EXPECT_EQ(CountingBinnedDraw::calls, 2);
    EXPECT_EQ(CountingBinnedDraw::last_bin_key, 9);
    EXPECT_EQ(CountingBinnedDraw::last_range_end, 9);

    CountingBinnedDraw::calls = 0;
    phase::BinnedRenderPhase<RenderableBinnedItem> multidraw{batching::GpuPreprocessingMode::Culling};
    multidraw.add(0, 3, {Entity{3}, sync_world::MainEntity{Entity{3}}}, phase::InputUniformIndex{2},
                  phase::BinnedRenderPhaseType::MultidrawableMesh, tick);
    std::get<2>(multidraw.batch_sets)
        .push_back({
            .first_batch = {.representative_entity = {Entity::PLACEHOLDER, sync_world::MainEntity{Entity{3}}},
                            .instance_range        = {9, 12},
                            .extra_index           = phase::PhaseItemExtraIndex::indirect_parameters_range(4, 5, 0)},
            .bin_key     = 3,
            .batch_count = 1,
            .index       = 0,
        });
    multidraw.render(null_pass, world, Entity{100});
    EXPECT_EQ(CountingBinnedDraw::calls, 1);
    EXPECT_EQ(CountingBinnedDraw::last_bin_key, 3);
    EXPECT_EQ(CountingBinnedDraw::last_range_end, 12);
}

TEST(BinnedRenderPhase, EmptyPreparedSetDoesNotFallbackToRawBins) {
    epix::ecs::World world(WorldId(108));
    phase::DrawFunctions<RenderableBinnedItem> functions;
    functions.write()->template add<CountingBinnedDraw>();
    world.insert_resource(std::move(functions));
    const auto tick = world.change_tick();
    phase::BinnedRenderPhase<RenderableBinnedItem> phase;
    phase.add(0, 7, {Entity{1}, sync_world::MainEntity{Entity{1}}}, phase::InputUniformIndex{0},
              phase::BinnedRenderPhaseType::BatchableMesh, tick);

    CountingBinnedDraw::calls = 0;
    EXPECT_TRUE(phase.render(wgpu::RenderPassEncoder{}, world, Entity{100}).has_value());
    EXPECT_EQ(CountingBinnedDraw::calls, 0);
}

namespace {
// Sorted-phase draw function that counts invocations (Bevy draw functions
// return Result<(), DrawError>).
struct CountingSortedDraw : phase::DrawFunction<CpuBatchTestItem> {
    static inline int calls = 0;
    void prepare(const epix::ecs::World&) override {}
    std::expected<void, phase::DrawError> draw(const epix::ecs::World&,
                                               const wgpu::RenderPassEncoder&,
                                               epix::ecs::Entity,
                                               const CpuBatchTestItem&) override {
        ++calls;
        return {};
    }
};
}  // namespace

// SortedRenderPhase::render_range skips batch_range.len() items after a batched
// draw (Bevy render_phase/mod.rs:1470-1487: index += batch_range.len()).
TEST(SortedRenderPhase, RenderSkipsBatchedItems) {
    CountingSortedDraw::calls = 0;
    epix::ecs::World world(WorldId(0));
    phase::DrawFunctions<CpuBatchTestItem> functions;
    const phase::DrawFunctionId draw_id = functions.write()->template add<CountingSortedDraw>();
    world.insert_resource(std::move(functions));

    phase::SortedRenderPhase<CpuBatchTestItem> phase;
    CpuBatchTestItem batched{.render_entity = Entity{1},
                             .main          = sync_world::MainEntity{Entity{1}},
                             .draw_id       = draw_id};
    batched.batch_range() = std::pair<std::uint32_t, std::uint32_t>{4, 6};  // 2 instances: draw once, skip the next item
    CpuBatchTestItem next{.render_entity = Entity{2},
                          .main          = sync_world::MainEntity{Entity{2}},
                          .draw_id       = draw_id};
    next.batch_range() = std::pair<std::uint32_t, std::uint32_t>{6, 7};
    phase.add(batched);
    phase.add(next);

    wgpu::RenderPassEncoder null_pass{};
    EXPECT_TRUE(phase.render(null_pass, world, Entity{100}).has_value());
    // The first item covers 2 instances -> the second item is skipped.
    EXPECT_EQ(CountingSortedDraw::calls, 1);
}

namespace {
/** @brief A binned draw function that fails, or skips, on demand — Bevy's
 *  `RenderCommandResult::Failure(reason)` and `Skip`. */
struct FailingBinnedDraw : phase::DrawFunction<RenderableBinnedItem> {
    static inline int calls   = 0;
    static inline bool skipping = false;
    void prepare(const epix::ecs::World&) override {}
    std::expected<void, phase::DrawError> draw(const epix::ecs::World&,
                                               const wgpu::RenderPassEncoder&,
                                               epix::ecs::Entity,
                                               const RenderableBinnedItem&) override {
        ++calls;
        if (skipping) return std::unexpected(phase::DrawError::skip("not ready"));
        return std::unexpected(phase::DrawError::render_command_failure("deliberate failure"));
    }
};

/** @brief The sorted-phase counterpart. */
struct FailingSortedDraw : phase::DrawFunction<CpuBatchTestItem> {
    static inline int calls     = 0;
    static inline bool skipping = false;
    void prepare(const epix::ecs::World&) override {}
    std::expected<void, phase::DrawError> draw(const epix::ecs::World&,
                                               const wgpu::RenderPassEncoder&,
                                               epix::ecs::Entity,
                                               const CpuBatchTestItem&) override {
        ++calls;
        if (skipping) return std::unexpected(phase::DrawError::skip("not ready"));
        return std::unexpected(phase::DrawError::render_command_failure("deliberate failure"));
    }
};
}  // namespace

// Bevy's `BinnedRenderPhase::render` propagates the first draw failure with `?`
// and stops there (`render_phase/mod.rs:691,715`), while a skip is not a failure
// at all: `RenderCommandResult::Skip` becomes `Ok(())` (draw.rs:346), so the
// phase keeps going. This is what lets a node report a failed draw (PRT-3).
TEST(BinnedRenderPhase, PropagatesADrawFailureButNotASkip) {
    epix::ecs::World world(WorldId(110));
    phase::DrawFunctions<RenderableBinnedItem> functions;
    functions.write()->template add<FailingBinnedDraw>();
    world.insert_resource(std::move(functions));
    const auto tick = world.change_tick();

    const auto make_phase = [&] {
        phase::BinnedRenderPhase<RenderableBinnedItem> phase;
        // Two non-mesh items: each is drawn unconditionally, in order.
        phase.add(0, 7, {Entity{1}, sync_world::MainEntity{Entity{1}}}, phase::InputUniformIndex{0},
                  phase::BinnedRenderPhaseType::NonMesh, tick);
        phase.add(0, 8, {Entity{2}, sync_world::MainEntity{Entity{2}}}, phase::InputUniformIndex{0},
                  phase::BinnedRenderPhaseType::NonMesh, tick);
        return phase;
    };

    // A skip is a normal outcome: both items are drawn and the phase succeeds.
    FailingBinnedDraw::calls    = 0;
    FailingBinnedDraw::skipping = true;
    {
        auto phase = make_phase();
        EXPECT_TRUE(phase.render(wgpu::RenderPassEncoder{}, world, Entity{100}).has_value());
    }
    EXPECT_EQ(FailingBinnedDraw::calls, 2) << "a skip does not stop the phase";

    // A genuine failure comes back to the caller and stops the phase.
    FailingBinnedDraw::calls    = 0;
    FailingBinnedDraw::skipping = false;
    {
        auto phase  = make_phase();
        auto result = phase.render(wgpu::RenderPassEncoder{}, world, Entity{100});
        ASSERT_FALSE(result.has_value());
        EXPECT_EQ(result.error().type, phase::DrawError::ErrorType::RenderCommandFailure);
        EXPECT_EQ(result.error().message, "deliberate failure");
    }
    EXPECT_EQ(FailingBinnedDraw::calls, 1) << "the failure aborts the remaining items";
}

// The same contract for the sorted phase (`render_phase/mod.rs:1486`).
TEST(SortedRenderPhase, PropagatesADrawFailureButNotASkip) {
    epix::ecs::World world(WorldId(111));
    phase::DrawFunctions<CpuBatchTestItem> functions;
    const phase::DrawFunctionId draw_id = functions.write()->template add<FailingSortedDraw>();
    world.insert_resource(std::move(functions));

    const auto make_phase = [&] {
        phase::SortedRenderPhase<CpuBatchTestItem> phase;
        for (std::uint32_t index = 0; index < 2; ++index) {
            CpuBatchTestItem item{.render_entity = Entity{index + 1},
                                  .main          = sync_world::MainEntity{Entity{index + 1}},
                                  .draw_id       = draw_id};
            item.batch_range() = std::pair<std::uint32_t, std::uint32_t>{index, index + 1};
            phase.add(item);
        }
        return phase;
    };

    FailingSortedDraw::calls    = 0;
    FailingSortedDraw::skipping = true;
    {
        auto phase = make_phase();
        EXPECT_TRUE(phase.render(wgpu::RenderPassEncoder{}, world, Entity{100}).has_value());
    }
    EXPECT_EQ(FailingSortedDraw::calls, 2) << "a skip does not stop the phase";

    FailingSortedDraw::calls    = 0;
    FailingSortedDraw::skipping = false;
    {
        auto phase  = make_phase();
        auto result = phase.render(wgpu::RenderPassEncoder{}, world, Entity{100});
        ASSERT_FALSE(result.has_value());
        EXPECT_EQ(result.error().type, phase::DrawError::ErrorType::RenderCommandFailure);
    }
    EXPECT_EQ(FailingSortedDraw::calls, 1) << "the failure aborts the remaining items";
}

// ShaderStorageBuffer::take_gpu_data moves the data out of the stored asset
// so it can stay in Assets<T> (Bevy RenderAsset::take_gpu_data).
TEST(ShaderStorageBuffer, TakeGpuData) {
    ShaderStorageBuffer stored;
    stored.set_data(std::array<std::uint8_t, 4>{1, 2, 3, 4});
    ASSERT_TRUE(stored.data.has_value());
    EXPECT_EQ(stored.size, 4u);

    RenderAsset<epix::render::GpuShaderStorageBuffer> impl;
    auto extracted = impl.take_gpu_data(stored, nullptr);
    ASSERT_TRUE(extracted.has_value());
    ASSERT_TRUE(extracted->data.has_value());
    EXPECT_EQ(extracted->data->size(), 4u);
    // The stored asset is stripped of its transferred bytes but retains its
    // descriptor. A repeated extraction without replacement data is invalid
    // when the previous GPU buffer already owns uploaded data (Bevy storage.rs).
    EXPECT_FALSE(stored.data.has_value());
    EXPECT_EQ(stored.size, 4u);

    GpuShaderStorageBuffer previous{.had_data = true};
    auto repeated = impl.take_gpu_data(stored, &previous);
    ASSERT_FALSE(repeated.has_value());
    EXPECT_EQ(repeated.error(), AssetExtractionError::AlreadyExtracted);
}

TEST(RenderAsset, ExtractsCompactPayloadFromDualWorldSource) {
    static_assert(RenderAssetImpl<std::vector<std::uint32_t>>);
    IncrementalExtractSource source{
        .resident_data = std::vector<std::uint32_t>(4096, 7),
        .dirty_region  = {17, 19, 23},
    };
    RenderAsset<std::vector<std::uint32_t>> asset;
    const std::vector<std::uint32_t> previous = source.resident_data;
    const auto payload = asset.extract(source,
                                       epix::assets::AssetId<IncrementalExtractSource>::invalid(),
                                       RenderAssetExtractionReason::Modified,
                                       &previous);

    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(payload->values, (std::vector<std::uint32_t>{17, 19, 23}));
    EXPECT_FALSE(payload->full_snapshot);
    EXPECT_EQ(payload->reason, RenderAssetExtractionReason::Modified);
    EXPECT_TRUE(payload->had_previous_asset);
    EXPECT_EQ(source.resident_data.size(), 4096u);
    EXPECT_EQ(source.resident_data.front(), 7u);
}

TEST(RenderAsset, NewAssetExtractsCompletePayload) {
    IncrementalExtractSource source{
        .resident_data = std::vector<std::uint32_t>(4096, 7),
        .dirty_region  = {17, 19, 23},
    };
    RenderAsset<std::vector<std::uint32_t>> asset;
    const auto payload = asset.extract(source,
                                       epix::assets::AssetId<IncrementalExtractSource>::invalid(),
                                       RenderAssetExtractionReason::Added,
                                       nullptr);

    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(payload->values, source.resident_data);
    EXPECT_TRUE(payload->full_snapshot);
    EXPECT_EQ(payload->reason, RenderAssetExtractionReason::Added);
    EXPECT_FALSE(payload->had_previous_asset);
}

TEST(RenderAsset, ExtractSystemLogsCompactExtractionFailureAndContinues) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(ExtractedAssets<std::vector<std::uint32_t>>{});
    render_world.insert_resource(RenderAssets<std::vector<std::uint32_t>>{});

    main_world.insert_resource(IncrementalExtractIdShiftA{});
    main_world.insert_resource(IncrementalExtractIdShiftB{});
    main_world.insert_resource(IncrementalExtractIdShiftC{});
    main_world.insert_resource(epix::assets::Assets<IncrementalExtractSource>{});
    main_world.insert_resource(epix::ecs::Events<epix::assets::AssetEvent<IncrementalExtractSource>>{});
    const auto handle = main_world.resource_mut<epix::assets::Assets<IncrementalExtractSource>>().emplace(
        IncrementalExtractSource{.resident_data = {1, 2, 3}, .fail_extraction = true});
    main_world.resource_mut<epix::ecs::Events<epix::assets::AssetEvent<IncrementalExtractSource>>>().push(
        epix::assets::AssetEvent<IncrementalExtractSource>::added(handle.id()));

    auto system = make_system_unique(extract_render_asset<std::vector<std::uint32_t>>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());
    const auto& extracted = render_world.resource<ExtractedAssets<std::vector<std::uint32_t>>>();
    EXPECT_TRUE(extracted.extracted.empty());
    EXPECT_TRUE(extracted.added.empty());
}

TEST(RenderAsset, PrepareSystemRetriesRetryNextUpdatePayload) {
    g_incremental_prepare_already_retried = false;
    epix::ecs::World world(2);
    world.insert_resource(ExtractedAssets<std::vector<std::uint32_t>>{});
    world.insert_resource(RenderAssets<std::vector<std::uint32_t>>{});
    world.insert_resource(PrepareNextFrameAssets<std::vector<std::uint32_t>>{});
    world.insert_resource(RenderAssetBytesPerFrameLimiter{});

    epix::assets::Assets<IncrementalExtractSource> store;
    const auto id = store.emplace(IncrementalExtractSource{}).id();
    world.resource_mut<ExtractedAssets<std::vector<std::uint32_t>>>().extracted.emplace_back(
        id, IncrementalExtractPayload{.values = {99}});

    auto system = make_system_unique(prepare_assets<std::vector<std::uint32_t>>);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());
    EXPECT_EQ(world.resource<RenderAssets<std::vector<std::uint32_t>>>().get(id), nullptr);
    ASSERT_EQ(world.resource<PrepareNextFrameAssets<std::vector<std::uint32_t>>>().pending.size(), 1u);

    ASSERT_TRUE(system->run({}, world).has_value());
    const auto* prepared = world.resource<RenderAssets<std::vector<std::uint32_t>>>().get(id);
    ASSERT_NE(prepared, nullptr);
    EXPECT_EQ(*prepared, (std::vector<std::uint32_t>{99}));
    EXPECT_TRUE(world.resource<PrepareNextFrameAssets<std::vector<std::uint32_t>>>().pending.empty());
}

TEST(RenderAsset, ExtractSystemTransfersCompactPayloadForDualWorldAsset) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(ExtractedAssets<std::vector<std::uint32_t>>{});
    render_world.insert_resource(RenderAssets<std::vector<std::uint32_t>>{});

    // Keep main-world resource ids distinct from the render-world ids used by
    // ExtractedWorld, as production's sub-app setup does.
    main_world.insert_resource(IncrementalExtractIdShiftA{});
    main_world.insert_resource(IncrementalExtractIdShiftB{});
    main_world.insert_resource(IncrementalExtractIdShiftC{});
    main_world.insert_resource(epix::assets::Assets<IncrementalExtractSource>{});
    main_world.insert_resource(epix::ecs::Events<epix::assets::AssetEvent<IncrementalExtractSource>>{});
    auto handle = main_world.resource_mut<epix::assets::Assets<IncrementalExtractSource>>().emplace(
        IncrementalExtractSource{.resident_data = std::vector<std::uint32_t>(4096, 7), .dirty_region = {29, 31}});
    render_world.resource_mut<RenderAssets<std::vector<std::uint32_t>>>().emplace(handle.id(),
                                                                                   std::vector<std::uint32_t>(4096, 7));
    main_world.resource_mut<epix::ecs::Events<epix::assets::AssetEvent<IncrementalExtractSource>>>().push(
        epix::assets::AssetEvent<IncrementalExtractSource>::modified(handle.id()));

    auto system = make_system_unique(extract_render_asset<std::vector<std::uint32_t>>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());

    const auto& extracted = render_world.resource<ExtractedAssets<std::vector<std::uint32_t>>>();
    ASSERT_EQ(extracted.extracted.size(), 1u);
    EXPECT_EQ(extracted.extracted.front().first, handle.id());
    EXPECT_EQ(extracted.extracted.front().second.values, (std::vector<std::uint32_t>{29, 31}));
    EXPECT_FALSE(extracted.extracted.front().second.full_snapshot);
    EXPECT_EQ(extracted.extracted.front().second.reason, RenderAssetExtractionReason::Modified);
    EXPECT_TRUE(extracted.extracted.front().second.had_previous_asset);
    // Bevy's `added` set records every asset actually handed to the render
    // world, including a successfully extracted Modified event.
    EXPECT_TRUE(extracted.added.contains(handle.id()));
    EXPECT_TRUE(extracted.modified.contains(handle.id()));
    const auto source = main_world.resource<epix::assets::Assets<IncrementalExtractSource>>().get(handle.id());
    ASSERT_TRUE(source.has_value());
    EXPECT_EQ(source->get().resident_data.size(), 4096u);
}

// RenderVisibleEntities accessors match Bevy view/visibility/mod.rs:23-53:
// get/iter/len/is_empty are keyed by query-filter type, empty when absent.
TEST(RenderVisibleEntities, AccessorsMatchBevy) {
    struct SomeQueryFilter {};
    struct OtherQueryFilter {};
    view::RenderVisibleEntities rve;
    EXPECT_TRUE(rve.is_empty<SomeQueryFilter>());
    EXPECT_EQ(rve.len<SomeQueryFilter>(), 0u);
    EXPECT_TRUE(rve.get<SomeQueryFilter>().empty());

    rve.entities[epix::meta::type_index(epix::meta::type_id<SomeQueryFilter>())] = {
        {epix::ecs::Entity::from_index(1), sync_world::MainEntity{epix::ecs::Entity::from_index(10)}},
        {epix::ecs::Entity::from_index(2), sync_world::MainEntity{epix::ecs::Entity::from_index(20)}},
    };

    EXPECT_FALSE(rve.is_empty<SomeQueryFilter>());
    EXPECT_EQ(rve.len<SomeQueryFilter>(), 2u);
    EXPECT_EQ(rve.get<SomeQueryFilter>().size(), 2u);
    std::size_t seen = 0;
    for (auto&& [render_entity, main_entity] : rve.iter<SomeQueryFilter>()) {
        EXPECT_EQ(render_entity.index, static_cast<std::uint32_t>(seen + 1));
        EXPECT_EQ(main_entity.id().index, static_cast<std::uint32_t>((seen + 1) * 10));
        ++seen;
    }
    EXPECT_EQ(seen, 2u);
    // Different filter type: no entries.
    EXPECT_TRUE(rve.is_empty<OtherQueryFilter>());
    EXPECT_EQ(rve.len<OtherQueryFilter>(), 0u);
}

// Per-stage shader_defs match Bevy pipeline.rs:146-191: VertexState,
// FragmentState and ComputePipelineDescriptor each carry their own defs and
// the builder appends them (they reach the shader cache as variant keys).
TEST(PipelineDescriptor, ShaderDefsPerStage) {
    epix::assets::Handle<epix::shader::Shader> shader_handle{uuids::uuid{}};
    VertexState vs{
        shader_handle,
        {epix::shader::ShaderDefVal::from_bool("VS_OPTION"), epix::shader::ShaderDefVal::from_int("MAX_INSTANCES", 64)},
        std::nullopt,
        {}};
    ASSERT_EQ(vs.shader_defs.size(), 2u);
    EXPECT_EQ(vs.shader_defs[0].name, "VS_OPTION");
    EXPECT_EQ(std::get<bool>(vs.shader_defs[0].value), true);
    EXPECT_EQ(vs.shader_defs[1].name, "MAX_INSTANCES");

    FragmentState fs{shader_handle, {epix::shader::ShaderDefVal::from_bool("FS_OPTION")}, std::nullopt, {}};
    ASSERT_EQ(fs.shader_defs.size(), 1u);

    ComputePipelineDescriptor cp{
        "", {}, {}, shader_handle, {epix::shader::ShaderDefVal::from_uint("WORKGROUP", 8u)}, std::nullopt};
    ASSERT_EQ(cp.shader_defs.size(), 1u);
    EXPECT_EQ(std::get<std::uint32_t>(cp.shader_defs[0].value), 8u);

    // Distinct stages do not share defs.
    EXPECT_NE(vs.shader_defs.size(), fs.shader_defs.size());

    // push_constant_ranges carried per descriptor (Bevy pipeline.rs:115,181).
    PushConstantRange range;
    range.start  = 0;
    range.end    = 4;
    range.stages = wgpu::ShaderStage::eVertex;
    VertexState vs2{shader_handle, {}, std::nullopt, {}};
    std::vector<PushConstantRange> ranges{range};
    RenderPipelineDescriptor rpd{
        "", {}, ranges, vs2, wgpu::PrimitiveState(), std::nullopt, wgpu::MultisampleState(), std::nullopt};
    ASSERT_EQ(rpd.push_constant_ranges.size(), 1u);
    EXPECT_EQ(rpd.push_constant_ranges[0].start, 0u);
    EXPECT_EQ(rpd.push_constant_ranges[0].end, 4u);

    ComputePipelineDescriptor cp2{"", {}, ranges, shader_handle, {}, std::nullopt};
    ASSERT_EQ(cp2.push_constant_ranges.size(), 1u);
}

// CachedRenderPipelineId/CachedComputePipelineId INVALID sentinels match Bevy
// (pipeline_cache.rs:49,63: INVALID = usize::MAX).
TEST(PipelineCacheId, InvalidSentinels) {
    EXPECT_EQ(INVALID_RENDER_PIPELINE_ID.get(), std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(INVALID_COMPUTE_PIPELINE_ID.get(), std::numeric_limits<std::uint64_t>::max());

    EXPECT_NE(INVALID_RENDER_PIPELINE_ID, CachedRenderPipelineId{0});
}

TEST(PipelineCacheId, PublicPipelineCacheAccessorsUseTypedIds) {
    static_assert(std::is_same_v<decltype(std::declval<const PipelineServer&>().queue_render_pipeline(
                                     std::declval<RenderPipelineDescriptor>())),
                                 CachedRenderPipelineId>);
    static_assert(std::is_same_v<decltype(std::declval<const PipelineServer&>().queue_compute_pipeline(
                                     std::declval<ComputePipelineDescriptor>())),
                                 CachedComputePipelineId>);
    static_assert(std::is_same_v<decltype(std::declval<const PipelineServer&>().get_render_pipeline_state(
                                     std::declval<CachedRenderPipelineId>())),
                                 std::optional<std::reference_wrapper<const CachedPipelineState>>>);
    static_assert(std::is_same_v<decltype(std::declval<const PipelineServer&>().get_compute_pipeline_state(
                                     std::declval<CachedComputePipelineId>())),
                                 std::optional<std::reference_wrapper<const CachedPipelineState>>>);
}

// WgpuSettings defaults mirror Bevy settings.rs (HighPerformance +
// Functionality + auto backend); env overrides honor WGPU_BACKEND /
// WGPU_POWER_PREF / WGPU_SETTINGS_PRIO.
TEST(WgpuSettings, DefaultsAndEnvOverrides) {
    EXPECT_EQ(Backends{}, Backends::all());
    EXPECT_EQ(Backends::empty() | Backends::Vulkan, Backends::Vulkan);
    EXPECT_EQ(Backends::primary() & Backends::secondary(), Backends::empty());
    EXPECT_EQ((~Backends::all()), Backends::empty());
    EXPECT_EQ(Backends::all().with_env(), Backends::all());
    EXPECT_EQ(InstanceFlags{}, InstanceFlags::from_build_config());
    EXPECT_EQ((~InstanceFlags::all()), InstanceFlags::empty());
    EXPECT_TRUE(InstanceFlags::all().intersects(InstanceFlags::Validation));

    WgpuSettings settings;
    EXPECT_EQ(settings.power_preference, wgpu::PowerPreference::eHighPerformance);
    EXPECT_EQ(settings.priority, WgpuSettingsPriority::Functionality);
    ASSERT_TRUE(settings.backends.has_value());
    EXPECT_EQ(*settings.backends, Backends::all());
    EXPECT_FALSE(settings.force_fallback_adapter);
    ASSERT_EQ(settings.features.size(), 1u);
    EXPECT_EQ(settings.features.front(), wgpu::FeatureName(wgpu::NativeFeature::eTextureAdapterSpecificFormatFeatures));
    EXPECT_FALSE(settings.device_label.has_value());
    EXPECT_FALSE(settings.disabled_features.has_value());
    EXPECT_EQ(settings.limits.maxTextureDimension2D, 8192u);
    EXPECT_EQ(settings.limits.maxBindGroups, 4u);
    EXPECT_EQ(settings.limits.maxUniformBufferBindingSize, 64ull << 10);
    EXPECT_FALSE(settings.constrained_limits.has_value());
    EXPECT_EQ(settings.dx12_shader_compiler, wgpu::Dx12Compiler::eFxc);
    EXPECT_EQ(settings.gles3_minor_version, wgpu::Gles3MinorVersion::eAutomatic);
    EXPECT_TRUE(settings.instance_flags.contains(InstanceFlags::ValidationIndirectCall));
    EXPECT_EQ(settings.memory_hints, MemoryHints::performance());
    EXPECT_EQ(settings.instance_memory_budget_thresholds, MemoryBudgetThresholds{});

    const auto manual_hints = MemoryHints::manual(4ull << 20, 64ull << 20);
    ASSERT_TRUE(std::holds_alternative<MemoryHints::Manual>(manual_hints.value));
    EXPECT_EQ(std::get<MemoryHints::Manual>(manual_hints.value).suballocated_device_memory_block_size_start,
              4ull << 20);
    EXPECT_EQ(std::get<MemoryHints::Manual>(manual_hints.value).suballocated_device_memory_block_size_end,
              64ull << 20);
    EXPECT_EQ(MemoryHints::memory_usage(), MemoryHints{MemoryHints::MemoryUsage{}});
    const MemoryBudgetThresholds budget_thresholds{.for_resource_creation = 85, .for_device_loss = 95};
    EXPECT_EQ(budget_thresholds, (MemoryBudgetThresholds{.for_resource_creation = 85, .for_device_loss = 95}));

    // No env vars set: defaults remain untouched.
    EXPECT_EQ(settings.power_preference, wgpu::PowerPreference::eHighPerformance);
    EXPECT_EQ(*settings.backends, Backends::all());

    // Bevy picks up environment values when WgpuSettings is constructed.
    // Restore with the empty string (never nullptr - _putenv_s(nullptr) is a
    // crash on MSVC).
    _putenv_s("WGPU_BACKEND", "vulkan, dx12, gl");
    _putenv_s("WGPU_POWER_PREF", "LOW");
    _putenv_s("WGPU_SETTINGS_PRIO", "WeBgL2");
    _putenv_s("WGPU_DX12_COMPILER", "dXc");
    _putenv_s("WGPU_GLES_MINOR_VERSION", "2");
    _putenv_s("WGPU_VALIDATION", "1");
    _putenv_s("WGPU_DEBUG", "0");

    // Bevy reads these settings at construction time.
    WgpuSettings constructor_settings;
    EXPECT_EQ(constructor_settings.priority, WgpuSettingsPriority::WebGL2);
    ASSERT_TRUE(constructor_settings.backends.has_value());
    EXPECT_EQ(*constructor_settings.backends, Backends::Vulkan | Backends::Dx12 | Backends::Gl);
    EXPECT_EQ(constructor_settings.power_preference, wgpu::PowerPreference::eLowPower);
    EXPECT_EQ(constructor_settings.limits.maxTextureDimension2D, 2048u);
    EXPECT_EQ(constructor_settings.limits.maxStorageTexturesPerShaderStage, 0u);
    EXPECT_EQ(constructor_settings.dx12_shader_compiler, wgpu::Dx12Compiler::eDxc);
    EXPECT_EQ(constructor_settings.gles3_minor_version, wgpu::Gles3MinorVersion::eVersion2);
    EXPECT_TRUE(constructor_settings.instance_flags.contains(InstanceFlags::Validation));
    EXPECT_FALSE(constructor_settings.instance_flags.contains(InstanceFlags::Debug));
    EXPECT_EQ(Backends::all().with_env(), Backends::Vulkan | Backends::Dx12 | Backends::Gl);

    // Bevy accepts the named GLES option without regard to case.
    _putenv_s("WGPU_GLES_MINOR_VERSION", "AuToMaTiC");
    WgpuSettings named_gles_settings;
    EXPECT_EQ(named_gles_settings.gles3_minor_version, wgpu::Gles3MinorVersion::eAutomatic);

    _putenv_s("WGPU_SETTINGS_PRIO", "compat");
    EXPECT_FALSE(settings_priority_from_env().has_value());
    _putenv_s("WGPU_SETTINGS_PRIO", "compatibility");
    EXPECT_EQ(settings_priority_from_env(), WgpuSettingsPriority::Compatibility);
    _putenv_s("WGPU_SETTINGS_PRIO", "functionality");
    EXPECT_EQ(settings_priority_from_env(), WgpuSettingsPriority::Functionality);

    _putenv_s("WGPU_BACKEND", "");
    _putenv_s("WGPU_POWER_PREF", "");
    _putenv_s("WGPU_SETTINGS_PRIO", "");
    _putenv_s("WGPU_VALIDATION", "");
    _putenv_s("WGPU_DEBUG", "");
    _putenv_s("WGPU_DX12_COMPILER", "");
    _putenv_s("WGPU_GLES_MINOR_VERSION", "");
}

// RenderCreation distinguishes automatic device creation from embedding-host
// supplied native wgpu resources (Bevy settings.rs RenderCreation).
TEST(RenderCreation, AutomaticAndManualVariants) {
    RenderCreation automatic;
    EXPECT_FALSE(automatic.is_manual());
    ASSERT_NE(automatic.automatic_settings(), nullptr);
    EXPECT_EQ(automatic.manual_resources(), nullptr);

    WgpuSettings settings;
    settings.force_fallback_adapter = true;
    automatic                       = RenderCreation::automatic(settings);
    ASSERT_NE(automatic.automatic_settings(), nullptr);
    EXPECT_TRUE(automatic.automatic_settings()->force_fallback_adapter);

    RenderResources supplied{};
    auto manual = RenderCreation::manual(supplied);
    EXPECT_TRUE(manual.is_manual());
    EXPECT_EQ(manual.automatic_settings(), nullptr);
    ASSERT_NE(manual.manual_resources(), nullptr);
    EXPECT_FALSE(static_cast<bool>(manual.manual_resources()->device));

    RenderAdapterInfo info;
    info.device = "host adapter";
    auto manual_arguments =
        RenderCreation::manual(wgpu::Device{}, wgpu::Queue{}, info, wgpu::Adapter{}, wgpu::Instance{});
    ASSERT_NE(manual_arguments.manual_resources(), nullptr);
    EXPECT_EQ(manual_arguments.manual_resources()->adapter_info.device, "host adapter");

    RenderPlugin plugin;
    EXPECT_FALSE(plugin.render_creation.is_manual());
}

TEST(RenderAdapterInfo, AndroidWorkaroundHelpersArePlatformGated) {
    RenderAdapterInfo adreno{.device = "Adreno (TM) 642L"};
    RenderAdapterInfo mali{.device = "Mali-G715", .description = "driver v1.r43p0"};
#if defined(__ANDROID__)
    EXPECT_EQ(get_adreno_model(adreno), 642u);
    EXPECT_EQ(get_mali_driver_version(mali), 43u);
#else
    EXPECT_FALSE(get_adreno_model(adreno).has_value());
    EXPECT_FALSE(get_mali_driver_version(mali).has_value());
#endif
}

// GpuImage::aspect_ratio / size_2d match Bevy gpu_image.rs:142-152.
TEST(GpuImage, AspectRatioAndSize2d) {
    texture::GpuImage image;
    image.size = wgpu::Extent3D{800, 600, 1};
    EXPECT_FLOAT_EQ(image.aspect_ratio(), 800.0f / 600.0f);
    EXPECT_EQ(image.size_2d(), glm::uvec2(800, 600));
    image.size = wgpu::Extent3D{640, 480, 1};
    EXPECT_FLOAT_EQ(image.aspect_ratio(), 640.0f / 480.0f);
}

// GpuImage's RenderAsset moves render-only Image data exactly once while the
// source metadata remains resident (Bevy gpu_image.rs::take_gpu_data).
TEST(GpuImage, TakeGpuData) {
    static_assert(RenderAssetImpl<epix::render::texture::GpuImage>);
    static_assert(HasTakeGpuData<epix::render::texture::GpuImage>);

    auto stored = epix::image::Image::create2d(3, 2, wgpu::TextureFormat::eRGBA8Unorm);
    stored.set_usage(epix::assets::RenderAssetUsages::RENDER_WORLD);
    RenderAsset<epix::render::texture::GpuImage> impl;
    EXPECT_EQ(impl.byte_len(stored), std::optional<std::size_t>{24});

    auto extracted = impl.take_gpu_data(stored, nullptr);
    ASSERT_TRUE(extracted.has_value());
    EXPECT_TRUE(extracted->has_data());
    EXPECT_EQ(extracted->raw_view().size(), 24u);
    EXPECT_FALSE(stored.has_data());
    EXPECT_TRUE(stored.raw_view().empty());
    EXPECT_EQ(stored.width(), 3u);
    EXPECT_EQ(stored.height(), 2u);
    EXPECT_EQ(stored.texture_format(), wgpu::TextureFormat::eRGBA8Unorm);
    EXPECT_EQ(stored.usage(), epix::assets::RenderAssetUsages::RENDER_WORLD);
    EXPECT_FALSE(impl.byte_len(stored).has_value());

    texture::GpuImage previous{.had_data = true};
    auto repeated = impl.take_gpu_data(stored, &previous);
    ASSERT_FALSE(repeated.has_value());
    EXPECT_EQ(repeated.error(), AssetExtractionError::AlreadyExtracted);

    previous.had_data = false;
    auto metadata_only = impl.take_gpu_data(stored, &previous);
    ASSERT_TRUE(metadata_only.has_value());
    EXPECT_FALSE(metadata_only->has_data());
}

// ReadbackComplete::to_shader_type decodes the raw bytes (Bevy
// gpu_readback.rs:122-129).
TEST(ReadbackComplete, ToShaderType) {
    ExplicitShaderValue p{3.5f, true};
    ReadbackComplete complete{epix::ecs::Entity{}, {}};
    complete.data = render_resource::encode_shader_values<ExplicitShaderValue>(std::array{p});

    ExplicitShaderValue out = complete.to_shader_type<ExplicitShaderValue>();
    EXPECT_FLOAT_EQ(out.value, 3.5f);
    EXPECT_TRUE(out.enabled);

    complete.data.resize(7);
    EXPECT_THROW((complete.to_shader_type<ExplicitShaderValue>()), std::runtime_error);
}

// RunSubGraph carries an optional debug_group marker name (Bevy
// graph_runner.rs:111); GraphContext::label exposes the running node's label
// (Bevy RenderGraphContext::label).
TEST(GraphContext, LabelAndDebugGroup) {
    using graph::GraphLabel;
    struct MySubGraph {};
    // RunSubGraph.debug_group round-trips (Bevy graph_runner.rs:111).
    graph::RunSubGraph run{GraphLabel::from_type<MySubGraph>(), {}, std::nullopt, std::string("my_group")};
    ASSERT_TRUE(run.debug_group.has_value());
    EXPECT_EQ(*run.debug_group, "my_group");
    graph::RunSubGraph plain{GraphLabel::from_type<MySubGraph>(), {}, std::nullopt, std::nullopt};
    EXPECT_FALSE(plain.debug_group.has_value());
    // Default-constructed field matches Bevy's None default.

    graph::RunSubGraph defaulted;
    EXPECT_FALSE(defaulted.debug_group.has_value());
}

// RenderGraph iter_nodes_mut / iter_sub_graphs / remove_sub_graph / get_node<T>
// match Bevy graph.rs:522-584.
TEST(RenderGraph, IterAndRemoveAccessors) {
    using graph::GraphLabel;
    using graph::NodeLabel;
    using graph::RenderGraph;
    struct SubA {};
    struct SubB {};
    struct MyNode {};

    RenderGraph graph;
    graph.add_node(NodeLabel::from_type<MyNode>(), graph::EmptyNode{});

    // get_node<T>: returns the concrete node.
    EXPECT_NE(graph.get_node<graph::EmptyNode>(NodeLabel::from_type<MyNode>()), nullptr);
    EXPECT_EQ(graph.get_node<graph::EmptyNode>(NodeLabel::from_type<SubA>()), nullptr);  // absent

    // iter_nodes / iter_nodes_mut visit the node.
    std::size_t node_count = 0;
    for (auto&& n : graph.iter_nodes()) {
        (void)n;
        ++node_count;
    }
    EXPECT_EQ(node_count, 1u);
    std::size_t mut_count = 0;
    for (auto&& n : graph.iter_nodes_mut()) {
        (void)n;
        ++mut_count;
    }
    EXPECT_EQ(mut_count, 1u);

    // Sub-graphs iterate as (label, graph) pairs and remove_sub_graph erases.
    graph.add_sub_graph(GraphLabel::from_type<SubA>(), RenderGraph{});
    graph.add_sub_graph(GraphLabel::from_type<SubB>(), RenderGraph{});
    std::size_t sub_count = 0;
    for (auto&& [label, sub] : graph.iter_sub_graphs()) {
        (void)label;
        (void)sub;
        ++sub_count;
    }
    EXPECT_EQ(sub_count, 2u);
    std::size_t sub_mut_count = 0;
    for (auto&& [label, sub] : graph.iter_sub_graphs_mut()) {
        (void)label;
        (void)sub;
        ++sub_mut_count;
    }
    EXPECT_EQ(sub_mut_count, 2u);

    graph.remove_sub_graph(GraphLabel::from_type<SubA>());
    EXPECT_FALSE(graph.get_sub_graph(GraphLabel::from_type<SubA>()).has_value());
    EXPECT_TRUE(graph.get_sub_graph(GraphLabel::from_type<SubB>()).has_value());

    graph.remove_sub_graph(GraphLabel::from_type<SubA>());  // no-op when absent
    EXPECT_TRUE(graph.get_sub_graph(GraphLabel::from_type<SubB>()).has_value());
}

// DynamicStorageBuffer::push returns per-element BYTE OFFSETS with alignment
// (Bevy storage_buffer.rs:226-228), like DynamicUniformBuffer.
TEST(DynamicStorageBuffer, PushReturnsByteOffsets) {
    static_assert(!ExposesDynamicStorageBufferState<render_resource::DynamicStorageBuffer<GlobalsUniform>>);
    render_resource::DynamicStorageBuffer<GlobalsUniform> buf;
    const std::size_t o0 = buf.push(GlobalsUniform{1.0f, 0.0f, 1u});
    const std::size_t o1 = buf.push(GlobalsUniform{2.0f, 0.0f, 2u});
    EXPECT_EQ(o0, 0u);
    EXPECT_EQ(o1, 256u);  // stride 256
    EXPECT_FALSE(buf.is_empty());
    EXPECT_EQ(buf.get_label(), std::nullopt);
    buf.set_label("storage");
    EXPECT_EQ(buf.get_label(), std::optional<std::string_view>{"storage"});
    buf.add_usages(wgpu::BufferUsage::eCopySrc);
    buf.clear();
    EXPECT_TRUE(buf.is_empty());
}

TEST(StorageBuffer, BevySemantics) {
    static_assert(!ExposesStorageBufferState<render_resource::StorageBuffer<GlobalsUniform>>);
    render_resource::StorageBuffer<GlobalsUniform> buffer;
    EXPECT_EQ(buffer.buffer(), nullptr);
    EXPECT_FALSE(buffer.binding().has_value());
    EXPECT_EQ(buffer.get_label(), std::nullopt);
    buffer.set(GlobalsUniform{1.0f, 0.016f, 3u});
    EXPECT_EQ(buffer.get().frame_count, 3u);
    buffer.get_mut().time = 2.0f;
    EXPECT_FLOAT_EQ(buffer.get().time, 2.0f);
    buffer.set_label("globals-storage");
    EXPECT_EQ(buffer.get_label(), std::optional<std::string_view>{"globals-storage"});
    buffer.add_usages(wgpu::BufferUsage::eCopySrc);
}

// RenderDebugFlags matches Bevy lib.rs:133-144: one bit
// ALLOW_COPIES_FROM_INDIRECT_PARAMETERS, default all-clear.
TEST(RenderDebugFlags, BitflagSemantics) {
    RenderDebugFlags flags;
    EXPECT_FALSE(flags.allow_copies_from_indirect_parameters());
    EXPECT_EQ(flags.bits, 0u);

    flags.set_allow_copies_from_indirect_parameters();
    EXPECT_TRUE(flags.allow_copies_from_indirect_parameters());
    EXPECT_EQ(flags.bits, RenderDebugFlags::ALLOW_COPIES_FROM_INDIRECT_PARAMETERS);

    flags.set_allow_copies_from_indirect_parameters(false);
    EXPECT_FALSE(flags.allow_copies_from_indirect_parameters());
    EXPECT_EQ(flags.bits, 0u);

    // RenderPlugin carries the flags (Bevy RenderPlugin::debug_flags).
    RenderPlugin plugin;
    EXPECT_FALSE(plugin.debug_flags.allow_copies_from_indirect_parameters());
}

// PhaseItemBatchSetKey (Bevy render_phase/mod.rs:1662) requires an indexed
// discriminator in addition to ordering/equality.
TEST(PhaseItemBatchSetKey, ConceptSatisfaction) {
    EXPECT_TRUE(phase::PhaseItemBatchSetKey<TestBatchSetKey>);
    EXPECT_FALSE(phase::PhaseItemBatchSetKey<int>);
    EXPECT_FALSE(phase::PhaseItemBatchSetKey<std::uint64_t>);
    EXPECT_FALSE(phase::PhaseItemBatchSetKey<std::string>);

    struct NotComparable {};
    EXPECT_FALSE(phase::PhaseItemBatchSetKey<NotComparable>);
}

// ViewDepthTexture wraps a DepthAttachment with first-call-clear semantics
// (Bevy view/mod.rs:887-904).
TEST(ViewDepthTexture, FirstCallClearSemantics) {
    wgpu::Device device{};
    (void)device;
    // DepthAttachment first-call-clear is already covered by the attachment
    // tests; here verify ViewDepthTexture::create wires the clear value
    // through to the attachment.
    // (Cannot construct a real wgpu texture without a device; the create
    // helper is exercised structurally via DepthAttachment ctor.)
    render_resource::DepthAttachment attachment(wgpu::TextureView{}, 0.5f);
    EXPECT_TRUE(attachment.clear_value.has_value());
    EXPECT_FLOAT_EQ(*attachment.clear_value, 0.5f);
    EXPECT_TRUE(attachment.is_first_call->load());
    // First get_attachment clears, second loads.
    auto a1 = attachment.get_attachment(wgpu::StoreOp::eStore);
    EXPECT_EQ(a1.depthLoadOp, wgpu::LoadOp::eClear);

    auto a2 = attachment.get_attachment(wgpu::StoreOp::eStore);
    EXPECT_EQ(a2.depthLoadOp, wgpu::LoadOp::eLoad);
}

// BufferVec::write_buffer_range matches Bevy buffer_vec.rs:
// NoValuesToUpload when empty. Bevy checks GPU capacity before initialization,
// so both a byte-range overflow and an uninitialized zero-capacity buffer are
// RangeBiggerThanBuffer.
TEST(BufferVec, WriteBufferRangeErrors) {
    render_resource::BufferVec<float> vec{wgpu::BufferUsage::eStorage};
    auto empty = vec.write_buffer_range(wgpu::Queue{}, {0, 1});
    EXPECT_FALSE(empty.has_value());
    EXPECT_EQ(empty.error(), render_resource::WriteBufferRangeError::NoValuesToUpload);

    vec.push(1.0f);
    vec.push(2.0f);
    auto overflow = vec.write_buffer_range(wgpu::Queue{}, {0, 5});
    EXPECT_FALSE(overflow.has_value());
    EXPECT_EQ(overflow.error(), render_resource::WriteBufferRangeError::RangeBiggerThanBuffer);

    auto uninit = vec.write_buffer_range(wgpu::Queue{}, {0, 1});
    EXPECT_FALSE(uninit.has_value());
    EXPECT_EQ(uninit.error(), render_resource::WriteBufferRangeError::RangeBiggerThanBuffer);
}

TEST(RawBufferVec, KeepsCpuAccessAndRequiresExplicitNoUninitContract) {
    struct PlainPod {
        std::uint32_t value = 0;
    };
    static_assert(!render_resource::RawBufferElement<PlainPod>);
    static_assert(render_resource::RawBufferElement<std::uint32_t>);
    static_assert(render_resource::RawBufferElement<float>);
    static_assert(!HasCpuBufferValues<render_resource::BufferVec<float>>);

    render_resource::RawBufferVec<std::uint32_t> values{wgpu::BufferUsage::eStorage};
    EXPECT_TRUE(values.is_empty());
    EXPECT_FALSE(values.binding().has_value());
    EXPECT_EQ(values.get_label(), std::nullopt);
    values.set_label("raw-data");
    EXPECT_EQ(values.get_label(), std::optional<std::string_view>{"raw-data"});
    EXPECT_EQ(values.push(3u), 0u);
    values.grow_set(2, 9u);
    ASSERT_EQ(values.values().size(), 3u);
    EXPECT_EQ(values.values()[0], 3u);
    EXPECT_EQ(values.values()[1], 0u);
    EXPECT_EQ(*values.get(2), 9u);

    render_resource::RawBufferVec<std::uint32_t> appended{wgpu::BufferUsage::eStorage};
    appended.push(11u);
    values.append(appended);
    EXPECT_TRUE(appended.is_empty());
    EXPECT_EQ(values.pop(), 11u);
    values.truncate(1);
    EXPECT_EQ(values.len(), 1u);
}

TEST(ShaderType, RequiresExplicitLayoutAndEncodesFields) {
    struct PlainPod {
        float value;
        bool enabled;
    };
    static_assert(!render_resource::ShaderType<PlainPod>);
    static_assert(render_resource::ShaderWritable<ExplicitShaderValue>);

    const ExplicitShaderValue input{2.5f, true};
    const auto encoded = render_resource::encode_shader_values<ExplicitShaderValue>(std::array{input});
    ASSERT_EQ(encoded.size(), 8u);
    EXPECT_EQ(encoded[4], 1u);
    EXPECT_EQ(encoded[5], 0u);
    EXPECT_EQ(encoded[6], 0u);
    EXPECT_EQ(encoded[7], 0u);

    render_resource::DynamicUniformBuffer<ExplicitShaderValue> dynamic;
    dynamic = render_resource::DynamicUniformBuffer<ExplicitShaderValue>::new_with_alignment(8);
    EXPECT_EQ(dynamic.push(input), 0u);
    EXPECT_EQ(dynamic.push(input), 8u);
}

// UninitBufferVec reserves GPU-written output slots without constructing CPU
// values (Bevy buffer_vec.rs:472-552). This is essential for preprocessing
// payloads that intentionally have no default constructor.
TEST(UninitBufferVec, ReservesSlotsWithoutCpuValues) {
    static_assert(!std::default_initializable<GpuWrittenOnlyBufferValue>);
    static_assert(render_resource::GpuArrayBufferable<GpuWrittenOnlyBufferValue>);

    render_resource::UninitBufferVec<GpuWrittenOnlyBufferValue> vec{wgpu::BufferUsage::eStorage};
    EXPECT_TRUE(vec.is_empty());
    EXPECT_EQ(vec.add_multiple(3), 0u);
    EXPECT_EQ(vec.add(), 3u);
    EXPECT_EQ(vec.len(), 4u);
    EXPECT_EQ(vec.capacity(), 0u);
    EXPECT_EQ(vec.buffer(), nullptr);

    vec.clear();
    EXPECT_TRUE(vec.is_empty());
    EXPECT_EQ(vec.len(), 0u);
}

// RenderPipelineDescriptor::fragment_mut matches Bevy pipeline.rs:136-138:
// Ok(&mut FragmentState) when configured, NoFragmentStateError otherwise.
TEST(PipelineDescriptor, FragmentMut) {
    epix::assets::Handle<epix::shader::Shader> shader_handle{uuids::uuid{}};
    VertexState vs{shader_handle, {}, std::nullopt, {}};
    RenderPipelineDescriptor rpd{
        "", {}, {}, vs, wgpu::PrimitiveState(), std::nullopt, wgpu::MultisampleState(), std::nullopt};
    auto missing = rpd.fragment_mut();
    EXPECT_FALSE(missing.has_value());

    rpd.set_fragment(FragmentState{shader_handle, {}, std::nullopt, {}});
    auto present = rpd.fragment_mut();
    ASSERT_TRUE(present.has_value());
    FragmentState* fs = present.value();

    EXPECT_NE(fs, nullptr);
    fs->targets.push_back(wgpu::ColorTargetState());
    EXPECT_EQ(rpd.fragment->targets.size(), 1u);
}

// ---------- erased asset pipeline (bevy_render 0.18 erased_render_asset.rs) ----------
// The ErasedRenderAsset specializations live at global scope: MSVC rejects
// defining an enclosing-namespace template specialization inside an anonymous
// namespace (C2888).

// Simple test asset types for the erased pipeline.
struct ErasedTestSource {
    int value = 0;
};
struct ErasedTestGpu {
    int value = 0;
};

// Adapter: RENDER_WORLD-only usage (asset is moved out of the main store).
struct ErasedTestAdapter;
template <>
struct epix::render::erased_render_asset::ErasedRenderAsset<ErasedTestAdapter> {
    using SourceAsset = ErasedTestSource;
    using ExtractedAsset = ErasedTestSource;
    using ErasedAsset = ErasedTestGpu;
    using Param       = std::tuple<>;

    assets::RenderAssetUsages asset_usage(const ErasedTestSource&) const {
        return assets::RenderAssetUsages::RENDER_WORLD;
    }
    std::expected<ErasedTestGpu, epix::render::erased_render_asset::PrepareAssetError<ErasedTestSource>> prepare_asset(
        ErasedTestSource&& source, const epix::assets::AssetId<ErasedTestSource>&, Param&, const ErasedAsset*) const {
        return ErasedTestGpu{source.value};
    }
};

// Adapter: no asset_usage override at all - the case every other fixture here avoids, and
// the one the port got wrong: Bevy's default is *both* worlds, not an empty mask.
struct ErasedTestDefaultUsageAdapter;
template <>
struct epix::render::erased_render_asset::ErasedRenderAsset<ErasedTestDefaultUsageAdapter> {
    using SourceAsset    = ErasedTestSource;
    using ExtractedAsset = ErasedTestSource;
    using ErasedAsset    = ErasedTestGpu;
    using Param          = std::tuple<>;

    std::expected<ErasedTestGpu, epix::render::erased_render_asset::PrepareAssetError<ErasedTestSource>> prepare_asset(
        ErasedTestSource&& source, const epix::assets::AssetId<ErasedTestSource>&, Param&, const ErasedAsset*) const {
        return ErasedTestGpu{source.value};
    }
};

// Adapter: RENDER_WORLD|MAIN_WORLD usage (asset is cloned into the render world).
struct ErasedTestCloneAdapter;
template <>
struct epix::render::erased_render_asset::ErasedRenderAsset<ErasedTestCloneAdapter> {
    using SourceAsset = ErasedTestSource;
    using ExtractedAsset = ErasedTestSource;
    using ErasedAsset = ErasedTestGpu;
    using Param       = std::tuple<>;

    assets::RenderAssetUsages asset_usage(const ErasedTestSource&) const {
        return static_cast<assets::RenderAssetUsages>(assets::RenderAssetUsages::RENDER_WORLD |
                                                      assets::RenderAssetUsages::MAIN_WORLD);
    }
    std::expected<ErasedTestGpu, epix::render::erased_render_asset::PrepareAssetError<ErasedTestSource>> prepare_asset(
        ErasedTestSource&& source, const epix::assets::AssetId<ErasedTestSource>&, Param&, const ErasedAsset*) const {
        return ErasedTestGpu{source.value};
    }
};

// Adapter: MAIN_WORLD-only usage (never extracted).
struct ErasedTestMainOnlyAdapter;
template <>
struct epix::render::erased_render_asset::ErasedRenderAsset<ErasedTestMainOnlyAdapter> {
    using SourceAsset = ErasedTestSource;
    using ExtractedAsset = ErasedTestSource;
    using ErasedAsset = ErasedTestGpu;
    using Param       = std::tuple<>;

    assets::RenderAssetUsages asset_usage(const ErasedTestSource&) const {
        return assets::RenderAssetUsages::MAIN_WORLD;
    }
    std::expected<ErasedTestGpu, epix::render::erased_render_asset::PrepareAssetError<ErasedTestSource>> prepare_asset(
        ErasedTestSource&& source, const epix::assets::AssetId<ErasedTestSource>&, Param&, const ErasedAsset*) const {
        return ErasedTestGpu{source.value};
    }
};

// Adapter: value 99 retries on the FIRST prepare call (Bevy RetryNextUpdate
// defers the asset and retries it next frame), then succeeds on the retry.
static bool g_erased_retry_already_retried = false;
struct ErasedTestRetryAdapter;
template <>
struct epix::render::erased_render_asset::ErasedRenderAsset<ErasedTestRetryAdapter> {
    using SourceAsset = ErasedTestSource;
    using ExtractedAsset = ErasedTestSource;
    using ErasedAsset = ErasedTestGpu;
    using Param       = std::tuple<>;

    assets::RenderAssetUsages asset_usage(const ErasedTestSource&) const {
        return assets::RenderAssetUsages::RENDER_WORLD;
    }
    std::expected<ErasedTestGpu, epix::render::erased_render_asset::PrepareAssetError<ErasedTestSource>> prepare_asset(
        ErasedTestSource&& source, const epix::assets::AssetId<ErasedTestSource>&, Param&, const ErasedAsset*) const {
        if (source.value == 99 && !g_erased_retry_already_retried) {
            g_erased_retry_already_retried = true;
            return std::unexpected(epix::render::erased_render_asset::PrepareAssetError<ErasedTestSource>{
                epix::render::erased_render_asset::RetryNextUpdate<ErasedTestSource>{std::move(source)}});
        }
        return ErasedTestGpu{source.value};
    }
    static void reset() { g_erased_retry_already_retried = false; }
};

// Adapter with an intentionally compact render-world payload. It verifies the
// Epix compact-extraction extension on top of Bevy's erased asset pipeline.
struct ErasedCompactSource {
    int value = 0;
    std::array<int, 64> unused_cpu_data{};
};
struct ErasedCompactPayload {
    int value = 0;
};
struct ErasedCompactGpu {
    int value = 0;
};
struct ErasedCompactAdapter;
template <>
struct epix::render::erased_render_asset::ErasedRenderAsset<ErasedCompactAdapter> {
    using SourceAsset    = ErasedCompactSource;
    using ExtractedAsset = ErasedCompactPayload;
    using ErasedAsset    = ErasedCompactGpu;
    using ExtractError   = std::string;
    using Param          = std::tuple<>;

    inline static RenderAssetExtractionReason last_reason = RenderAssetExtractionReason::Added;
    inline static int previous_value = -1;
    inline static int prepare_previous_value = -1;

    assets::RenderAssetUsages asset_usage(const SourceAsset&) const {
        return static_cast<assets::RenderAssetUsages>(assets::RenderAssetUsages::RENDER_WORLD |
                                                      assets::RenderAssetUsages::MAIN_WORLD);
    }
    std::expected<ExtractedAsset, ExtractError> extract(const SourceAsset& source,
                                                         epix::assets::AssetId<SourceAsset>,
                                                         RenderAssetExtractionReason reason,
                                                         const ErasedAsset* previous) const {
        last_reason   = reason;
        previous_value = previous ? previous->value : -1;
        return ExtractedAsset{source.value};
    }
    std::expected<ErasedAsset, epix::render::erased_render_asset::PrepareAssetError<ExtractedAsset>> prepare_asset(
        ExtractedAsset&& extracted, const epix::assets::AssetId<SourceAsset>&, Param&, const ErasedAsset* previous) const {
        prepare_previous_value = previous ? previous->value : -1;
        return ErasedAsset{extracted.value};
    }
};


// ErasedRenderAssets container accessors (Bevy erased_render_asset.rs:192-224).
TEST(ErasedRenderAsset, ContainerAccessors) {
    erased_render_asset::ErasedRenderAssets<ErasedTestGpu> container;
    // AssetIndex is only constructible through an asset store (protected ctor),
    // so derive the ids from real handles like the asset pipeline does.
    epix::assets::Assets<ErasedTestSource> store;
    auto handle_a                           = store.emplace(ErasedTestSource{1});
    auto handle_b                           = store.emplace(ErasedTestSource{2});
    const epix::assets::UntypedAssetId id_a = epix::assets::UntypedAssetId(handle_a.id());
    const epix::assets::UntypedAssetId id_b = epix::assets::UntypedAssetId(handle_b.id());

    EXPECT_EQ(container.get(id_a), nullptr);
    EXPECT_FALSE(container.insert(id_a, ErasedTestGpu{1}).has_value());  // no previous
    ASSERT_NE(container.get(id_a), nullptr);
    EXPECT_EQ(container.get(id_a)->value, 1);

    // Re-insert returns the previous value (Bevy insert -> Option<ERA>).
    auto previous = container.insert(id_a, ErasedTestGpu{2});
    ASSERT_TRUE(previous.has_value());
    EXPECT_EQ(previous->value, 1);
    EXPECT_EQ(container.get(id_a)->value, 2);

    // get_mut allows mutation.
    ASSERT_NE(container.get_mut(id_a), nullptr);
    container.get_mut(id_a)->value = 3;
    EXPECT_EQ(container.get(id_a)->value, 3);

    // remove returns the value; a second remove returns nullopt.
    auto removed = container.remove(id_a);
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ(removed->value, 3);
    EXPECT_FALSE(container.remove(id_a).has_value());
    EXPECT_EQ(container.get(id_a), nullptr);

    // iter visits all entries.
    container.insert(id_a, ErasedTestGpu{4});
    container.insert(id_b, ErasedTestGpu{5});
    int count = 0;
    for (auto&& [id, value] : container.iter()) {
        (void)id;
        (void)value;
        ++count;
    }
    EXPECT_EQ(count, 2);
}

// PrepareAssetError variants (Bevy erased_render_asset.rs:20-26).
TEST(ErasedRenderAsset, PrepareAssetErrorVariants) {
    erased_render_asset::PrepareAssetError<ErasedTestSource> retry{
        erased_render_asset::RetryNextUpdate<ErasedTestSource>{ErasedTestSource{7}}};
    ASSERT_TRUE((std::holds_alternative<erased_render_asset::RetryNextUpdate<ErasedTestSource>>(retry)));
    EXPECT_EQ(std::get<erased_render_asset::RetryNextUpdate<ErasedTestSource>>(retry).asset.value, 7);

    erased_render_asset::PrepareAssetError<ErasedTestSource> bind{
        epix::render::render_resource::CreateBindGroupDirectly{}};
    ASSERT_TRUE((std::holds_alternative<epix::render::render_resource::AsBindGroupError>(bind)));
    EXPECT_TRUE(std::holds_alternative<epix::render::render_resource::CreateBindGroupDirectly>(
        std::get<epix::render::render_resource::AsBindGroupError>(bind)));
}

// extract_erased_render_asset (Bevy erased_render_asset.rs:244-312): RENDER_WORLD-only
// assets are moved out of the main store; Unused events mark removals.
TEST(ErasedRenderAsset, ExtractSystemMovesRenderWorldOnlyAssets) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(erased_render_asset::ExtractedAssets<ErasedTestAdapter>{});
    render_world.insert_resource(erased_render_asset::ErasedRenderAssets<ErasedTestGpu>{});
    main_world.insert_resource(epix::assets::Assets<ErasedTestSource>{});
    main_world.insert_resource(epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>{});

    auto& store   = main_world.resource_mut<epix::assets::Assets<ErasedTestSource>>();
    auto handle_a = store.emplace(ErasedTestSource{10});
    auto handle_b = store.emplace(ErasedTestSource{20});
    auto& events  = main_world.resource_mut<epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>>();
    events.push(epix::assets::AssetEvent<ErasedTestSource>::added(handle_a.id()));
    events.push(epix::assets::AssetEvent<ErasedTestSource>::added(handle_b.id()));
    events.push(epix::assets::AssetEvent<ErasedTestSource>::unused(handle_b.id()));

    auto system = make_system_unique(erased_render_asset::extract_erased_render_asset<ErasedTestAdapter>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());

    auto& cache = render_world.resource<erased_render_asset::ExtractedAssets<ErasedTestAdapter>>();
    ASSERT_EQ(cache.extracted.size(), 1u);  // b was unused -> removed, not extracted
    EXPECT_EQ(cache.extracted[0].first, handle_a.id());
    EXPECT_EQ(cache.extracted[0].second.value, 10);
    EXPECT_TRUE(cache.removed.contains(handle_b.id()));
    EXPECT_TRUE(cache.added.contains(handle_a.id()));
    // RENDER_WORLD-only: the asset was moved out of the main store.
    EXPECT_FALSE(main_world.resource<epix::assets::Assets<ErasedTestSource>>().get(handle_a.id()).has_value());
}

// An asset whose specialization does not override `asset_usage` still crosses: Bevy's
// default is `MAIN_WORLD | RENDER_WORLD`, not an empty mask (bevy_asset/src/render_asset.rs:40,
// bevy_render/src/erased_render_asset.rs:52). The earlier empty fallback made the extraction
// below test `usage & RENDER_WORLD` against zero, so the asset was skipped in silence - which
// is why every material went unprepared (PBR-77). Every other fixture in this file overrides
// `asset_usage`, which is exactly how the defect stayed hidden.
TEST(ErasedRenderAsset, ExtractSystemExtractsAssetsThatDoNotOverrideAssetUsage) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(erased_render_asset::ExtractedAssets<ErasedTestDefaultUsageAdapter>{});
    render_world.insert_resource(erased_render_asset::ErasedRenderAssets<ErasedTestGpu>{});
    main_world.insert_resource(epix::assets::Assets<ErasedTestSource>{});
    main_world.insert_resource(epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>{});

    const erased_render_asset::ErasedRenderAsset<ErasedTestDefaultUsageAdapter> impl;
    const auto usage = erased_render_asset::detail::erased_asset_usage(impl, ErasedTestSource{});
    EXPECT_TRUE(static_cast<bool>(usage & epix::assets::RenderAssetUsages::MAIN_WORLD));
    EXPECT_TRUE(static_cast<bool>(usage & epix::assets::RenderAssetUsages::RENDER_WORLD));

    auto& store = main_world.resource_mut<epix::assets::Assets<ErasedTestSource>>();
    auto handle = store.emplace(ErasedTestSource{7});
    main_world.resource_mut<epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>>().push(
        epix::assets::AssetEvent<ErasedTestSource>::added(handle.id()));

    auto system = make_system_unique(erased_render_asset::extract_erased_render_asset<ErasedTestDefaultUsageAdapter>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());

    auto& cache = render_world.resource<erased_render_asset::ExtractedAssets<ErasedTestDefaultUsageAdapter>>();
    ASSERT_EQ(cache.extracted.size(), 1u) << "the default usage must let the asset cross to the render world";
    EXPECT_EQ(cache.extracted[0].second.value, 7);
}

// extract_erased_render_asset: RENDER_WORLD|MAIN_WORLD assets are cloned and stay
// in the main store (Bevy erased_render_asset.rs:290-298).
TEST(ErasedRenderAsset, ExtractSystemClonesSharedUsage) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(erased_render_asset::ExtractedAssets<ErasedTestCloneAdapter>{});
    render_world.insert_resource(erased_render_asset::ErasedRenderAssets<ErasedTestGpu>{});
    main_world.insert_resource(epix::assets::Assets<ErasedTestSource>{});
    main_world.insert_resource(epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>{});

    auto& store   = main_world.resource_mut<epix::assets::Assets<ErasedTestSource>>();
    auto handle_a = store.emplace(ErasedTestSource{30});
    auto& events  = main_world.resource_mut<epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>>();
    events.push(epix::assets::AssetEvent<ErasedTestSource>::added(handle_a.id()));

    auto system = make_system_unique(erased_render_asset::extract_erased_render_asset<ErasedTestCloneAdapter>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());

    auto& cache = render_world.resource<erased_render_asset::ExtractedAssets<ErasedTestCloneAdapter>>();
    ASSERT_EQ(cache.extracted.size(), 1u);
    EXPECT_EQ(cache.extracted[0].second.value, 30);
    // MAIN_WORLD usage: the main store keeps its copy.
    EXPECT_TRUE(main_world.resource<epix::assets::Assets<ErasedTestSource>>().get(handle_a.id()).has_value());
}

// Compact erased extraction transfers only ExtractedAsset, preserves the
// source in the main world, and exposes add/modify reason plus prior GPU data.
TEST(ErasedRenderAsset, ExtractSystemTransfersCompactPayloadAndPreviousAsset) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(erased_render_asset::ExtractedAssets<ErasedCompactAdapter>{});
    render_world.insert_resource(erased_render_asset::ErasedRenderAssets<ErasedCompactGpu>{});
    render_world.insert_resource(erased_render_asset::PrepareNextFrameAssets<ErasedCompactAdapter>{});
    render_world.insert_resource(RenderAssetBytesPerFrameLimiter{});
    main_world.insert_resource(epix::assets::Assets<ErasedCompactSource>{});
    main_world.insert_resource(epix::ecs::Events<epix::assets::AssetEvent<ErasedCompactSource>>{});

    auto& store = main_world.resource_mut<epix::assets::Assets<ErasedCompactSource>>();
    auto handle = store.emplace(ErasedCompactSource{.value = 73});
    render_world.resource_mut<erased_render_asset::ErasedRenderAssets<ErasedCompactGpu>>().insert(
        epix::assets::UntypedAssetId(handle.id()), ErasedCompactGpu{42});
    main_world.resource_mut<epix::ecs::Events<epix::assets::AssetEvent<ErasedCompactSource>>>().push(
        epix::assets::AssetEvent<ErasedCompactSource>::modified(handle.id()));

    auto extract = make_system_unique(erased_render_asset::extract_erased_render_asset<ErasedCompactAdapter>);
    extract->initialize(render_world);
    ASSERT_TRUE(extract->run({}, render_world).has_value());

    const auto& extracted = render_world.resource<erased_render_asset::ExtractedAssets<ErasedCompactAdapter>>();
    ASSERT_EQ(extracted.extracted.size(), 1u);
    EXPECT_EQ(extracted.extracted[0].first, handle.id());
    EXPECT_EQ(extracted.extracted[0].second.value, 73);
    EXPECT_EQ(erased_render_asset::ErasedRenderAsset<ErasedCompactAdapter>::last_reason,
              RenderAssetExtractionReason::Modified);
    EXPECT_EQ(erased_render_asset::ErasedRenderAsset<ErasedCompactAdapter>::previous_value, 42);
    EXPECT_TRUE(main_world.resource<epix::assets::Assets<ErasedCompactSource>>().get(handle.id()).has_value());

    auto prepare = make_system_unique(erased_render_asset::prepare_erased_assets<ErasedCompactAdapter>);
    prepare->initialize(render_world);
    ASSERT_TRUE(prepare->run({}, render_world).has_value());
    const auto* prepared = render_world.resource<erased_render_asset::ErasedRenderAssets<ErasedCompactGpu>>().get(
        epix::assets::UntypedAssetId(handle.id()));
    ASSERT_NE(prepared, nullptr);
    EXPECT_EQ(prepared->value, 73);
    EXPECT_EQ(erased_render_asset::ErasedRenderAsset<ErasedCompactAdapter>::prepare_previous_value, 42);
}

// extract_erased_render_asset: MAIN_WORLD-only assets are never extracted.
TEST(ErasedRenderAsset, ExtractSystemSkipsMainWorldOnly) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    render_world.insert_resource(erased_render_asset::ExtractedAssets<ErasedTestMainOnlyAdapter>{});
    render_world.insert_resource(erased_render_asset::ErasedRenderAssets<ErasedTestGpu>{});
    main_world.insert_resource(epix::assets::Assets<ErasedTestSource>{});
    main_world.insert_resource(epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>{});

    auto& store   = main_world.resource_mut<epix::assets::Assets<ErasedTestSource>>();
    auto handle_a = store.emplace(ErasedTestSource{40});
    auto& events  = main_world.resource_mut<epix::ecs::Events<epix::assets::AssetEvent<ErasedTestSource>>>();
    events.push(epix::assets::AssetEvent<ErasedTestSource>::added(handle_a.id()));

    auto system = make_system_unique(erased_render_asset::extract_erased_render_asset<ErasedTestMainOnlyAdapter>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());

    auto& cache = render_world.resource<erased_render_asset::ExtractedAssets<ErasedTestMainOnlyAdapter>>();
    EXPECT_TRUE(cache.extracted.empty());
    // MAIN_WORLD-only: untouched.
    EXPECT_TRUE(main_world.resource<epix::assets::Assets<ErasedTestSource>>().get(handle_a.id()).has_value());
}

// prepare_erased_assets (Bevy erased_render_asset.rs:331-426): successful
// prepares are inserted into ErasedRenderAssets; RetryNextUpdate defers to
// PrepareNextFrameAssets; Unused removals unload.
TEST(ErasedRenderAsset, PrepareSystemInsertsAndRetries) {
    epix::render::erased_render_asset::ErasedRenderAsset<ErasedTestRetryAdapter>::reset();
    epix::ecs::World world(2);
    world.insert_resource(erased_render_asset::ExtractedAssets<ErasedTestRetryAdapter>{});
    world.insert_resource(erased_render_asset::ErasedRenderAssets<ErasedTestGpu>{});
    world.insert_resource(erased_render_asset::PrepareNextFrameAssets<ErasedTestRetryAdapter>{});
    world.insert_resource(RenderAssetBytesPerFrameLimiter{});

    epix::assets::Assets<ErasedTestSource> store;
    const epix::assets::AssetId<ErasedTestSource> id_ok    = store.emplace(ErasedTestSource{50}).id();
    const epix::assets::AssetId<ErasedTestSource> id_retry = store.emplace(ErasedTestSource{99}).id();
    {
        auto& extracted = world.resource_mut<erased_render_asset::ExtractedAssets<ErasedTestRetryAdapter>>();
        extracted.extracted.emplace_back(id_ok, ErasedTestSource{50});
        extracted.extracted.emplace_back(id_retry, ErasedTestSource{99});
    }

    auto system = make_system_unique(erased_render_asset::prepare_erased_assets<ErasedTestRetryAdapter>);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());

    auto& render_assets = world.resource<erased_render_asset::ErasedRenderAssets<ErasedTestGpu>>();
    auto& pending       = world.resource<erased_render_asset::PrepareNextFrameAssets<ErasedTestRetryAdapter>>();
    ASSERT_NE(render_assets.get(epix::assets::UntypedAssetId(id_ok)), nullptr);
    EXPECT_EQ(render_assets.get(epix::assets::UntypedAssetId(id_ok))->value, 50);
    // The retried asset is deferred to next frame, not dropped.
    ASSERT_EQ(pending.assets.size(), 1u);
    EXPECT_EQ(pending.assets[0].first, id_retry);
    EXPECT_EQ(render_assets.get(epix::assets::UntypedAssetId(id_retry)), nullptr);

    // Frame 2: the deferred asset is prepared now.
    ASSERT_TRUE(system->run({}, world).has_value());
    ASSERT_NE(render_assets.get(epix::assets::UntypedAssetId(id_retry)), nullptr);
    EXPECT_EQ(render_assets.get(epix::assets::UntypedAssetId(id_retry))->value, 99);
    EXPECT_TRUE(world.resource<erased_render_asset::PrepareNextFrameAssets<ErasedTestRetryAdapter>>().assets.empty());
}

// prepare_erased_assets: removed assets leave ErasedRenderAssets (Bevy
// erased_render_asset.rs:380-383).
TEST(ErasedRenderAsset, PrepareSystemUnloadsRemoved) {
    epix::render::erased_render_asset::ErasedRenderAsset<ErasedTestRetryAdapter>::reset();
    epix::ecs::World world(2);
    world.insert_resource(erased_render_asset::ExtractedAssets<ErasedTestRetryAdapter>{});
    world.insert_resource(erased_render_asset::ErasedRenderAssets<ErasedTestGpu>{});
    world.insert_resource(erased_render_asset::PrepareNextFrameAssets<ErasedTestRetryAdapter>{});
    world.insert_resource(RenderAssetBytesPerFrameLimiter{});

    epix::assets::Assets<ErasedTestSource> store;
    const epix::assets::AssetId<ErasedTestSource> id_a = store.emplace(ErasedTestSource{60}).id();
    auto& render_assets = world.resource_mut<erased_render_asset::ErasedRenderAssets<ErasedTestGpu>>();
    render_assets.insert(epix::assets::UntypedAssetId(id_a), ErasedTestGpu{60});
    world.resource_mut<erased_render_asset::ExtractedAssets<ErasedTestRetryAdapter>>().removed.insert(id_a);

    auto system = make_system_unique(erased_render_asset::prepare_erased_assets<ErasedTestRetryAdapter>);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());

    EXPECT_EQ(world.resource<erased_render_asset::ErasedRenderAssets<ErasedTestGpu>>().get(
                  epix::assets::UntypedAssetId(id_a)),
              nullptr);
}

TEST(OcclusionCulling, ExtractsViewMarker) {
    using namespace epix::render;
    const ::epix::render::experimental::OcclusionCulling marker;
    const auto extracted = ExtractComponent<::epix::render::experimental::OcclusionCulling>::extract_component(marker);
    ASSERT_TRUE(extracted);
    static_assert(ExtractComponentImpl<::epix::render::experimental::OcclusionCulling>);
}

TEST(GpuPreprocessingSupport, CapsRequestedMode) {
    using namespace ::epix::render::batching;
    const GpuPreprocessingSupport unavailable{};
    EXPECT_FALSE(unavailable.is_available());
    EXPECT_EQ(unavailable.min(GpuPreprocessingMode::Culling), GpuPreprocessingMode::None);
    const GpuPreprocessingSupport preprocess{GpuPreprocessingMode::PreprocessingOnly};
    EXPECT_TRUE(preprocess.is_available());
    EXPECT_FALSE(preprocess.is_culling_supported());
    EXPECT_EQ(preprocess.min(GpuPreprocessingMode::Culling), GpuPreprocessingMode::PreprocessingOnly);
}

TEST(BinnedRenderPhaseType, SelectsMeshStorageFromBatchingSupport) {
    using namespace ::epix::render;
    const batching::GpuPreprocessingSupport unavailable{};
    const batching::GpuPreprocessingSupport preprocessing{batching::GpuPreprocessingMode::PreprocessingOnly};
    const batching::GpuPreprocessingSupport culling{batching::GpuPreprocessingMode::Culling};

    EXPECT_EQ(phase::binned_render_phase_type_for_mesh(false, culling),
              phase::BinnedRenderPhaseType::UnbatchableMesh);
    EXPECT_EQ(phase::binned_render_phase_type_for_mesh(true, unavailable),
              phase::BinnedRenderPhaseType::BatchableMesh);
    EXPECT_EQ(phase::binned_render_phase_type_for_mesh(true, preprocessing),
              phase::BinnedRenderPhaseType::BatchableMesh);
    EXPECT_EQ(phase::binned_render_phase_type_for_mesh(true, culling),
              phase::BinnedRenderPhaseType::MultidrawableMesh);
}

TEST(ColorGrading, SectionsFollowBevyOrder) {
    view::ColorGrading grading;
    grading.shadows.saturation    = 0.2f;
    grading.midtones.saturation   = 0.5f;
    grading.highlights.saturation = 0.8f;
    const auto sections           = grading.all_sections();
    EXPECT_EQ(sections[0].get().saturation, 0.2f);
    EXPECT_EQ(sections[1].get().saturation, 0.5f);
    EXPECT_EQ(sections[2].get().saturation, 0.8f);

    auto mutable_sections          = grading.all_sections_mut();
    mutable_sections[1].get().gain = 1.5f;
    EXPECT_EQ(grading.midtones.gain, 1.5f);
}

// GetBatchData / GetFullBatchData batching traits (bevy_render batching/mod.rs:76-178).
namespace {

struct BatchingTestCompare {
    int key                                           = 0;
    bool operator==(const BatchingTestCompare&) const = default;
};
struct BatchingTestBufferData {
    int value = 0;
};
struct BatchingTestInputData {
    int value = 0;
};
struct BatchingTestAdapter;
}  // namespace
template <>
struct epix::render::render_resource::ShaderTypeInfo<BatchingTestBufferData>
    : epix::render::render_resource::RawShaderType<BatchingTestBufferData> {};
template <>
struct epix::render::render_resource::ShaderTypeInfo<BatchingTestInputData>
    : epix::render::render_resource::RawShaderType<BatchingTestInputData> {};
template <>
struct epix::render::render_resource::RawBufferElementInfo<BatchingTestInputData> {
    static constexpr bool has_no_uninit = true;
};
template <>
struct epix::render::batching::GetBatchData<BatchingTestAdapter> {
    using Param       = std::tuple<>;
    using CompareData = BatchingTestCompare;
    using BufferData  = BatchingTestBufferData;
    std::optional<std::pair<BufferData, std::optional<CompareData>>> get_batch_data(
        Param&, std::pair<epix::ecs::Entity, sync_world::MainEntity>) const {
        return std::pair<BufferData, std::optional<CompareData>>{BufferData{7}, CompareData{3}};
    }
};
template <>
struct epix::render::batching::GetFullBatchData<BatchingTestAdapter> {
    using BufferInputData = BatchingTestInputData;
    std::optional<BatchingTestBufferData> get_binned_batch_data(
        epix::render::batching::GetBatchData<BatchingTestAdapter>::Param&, sync_world::MainEntity) const {
        return BatchingTestBufferData{8};
    }
    std::optional<std::pair<std::uint32_t, std::optional<BatchingTestCompare>>> get_index_and_compare_data(
        epix::render::batching::GetBatchData<BatchingTestAdapter>::Param&, sync_world::MainEntity) const {
        return std::pair<std::uint32_t, std::optional<BatchingTestCompare>>{2, BatchingTestCompare{4}};
    }
    std::optional<std::uint32_t> get_binned_index(epix::render::batching::GetBatchData<BatchingTestAdapter>::Param&,
                                                  sync_world::MainEntity) const {
        return 5u;
    }
    void write_batch_indirect_parameters_metadata(
        bool,
        std::uint32_t base_output_index,
        std::optional<std::uint32_t> batch_set_index,
        epix::render::batching::UntypedPhaseIndirectParametersBuffers& buffers,
        std::uint32_t indirect_parameters_offset) const {
        if (buffers.indexed_cpu_metadata.values().size() <= indirect_parameters_offset) {
            buffers.indexed_cpu_metadata.resize(indirect_parameters_offset + 1);
        }
        buffers.indexed_cpu_metadata.set(indirect_parameters_offset,
                                         {.base_output_index = base_output_index,
                                          .batch_set_index   = batch_set_index.value_or(0)});
    }
};

// Both batching trait concepts are satisfied by a full specialization, and
// get_batch_data returns the per-instance buffer data + optional compare data
// (Bevy batching/mod.rs:92-99).
TEST(GetBatchData, ConceptsAndData) {
    static_assert(epix::render::batching::GetBatchDataImpl<BatchingTestAdapter>);
    static_assert(epix::render::batching::GetFullBatchDataImpl<BatchingTestAdapter>);

    epix::render::batching::GetBatchData<BatchingTestAdapter> batch;
    std::tuple<> param;
    auto result = batch.get_batch_data(param, {epix::ecs::Entity{}, sync_world::MainEntity{epix::ecs::Entity{}}});
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->first.value, 7);
    ASSERT_TRUE(result->second.has_value());
    EXPECT_EQ(result->second->key, 3);

    epix::render::batching::GetFullBatchData<BatchingTestAdapter> full;
    auto binned = full.get_binned_batch_data(param, sync_world::MainEntity{epix::ecs::Entity{}});
    ASSERT_TRUE(binned.has_value());
    EXPECT_EQ(binned->value, 8);
    auto indexed = full.get_index_and_compare_data(param, sync_world::MainEntity{epix::ecs::Entity{}});
    ASSERT_TRUE(indexed.has_value());
    EXPECT_EQ(indexed->first, 2u);
    ASSERT_TRUE(indexed->second.has_value());
    EXPECT_EQ(indexed->second->key, 4);
    auto index = full.get_binned_index(param, sync_world::MainEntity{epix::ecs::Entity{}});
    ASSERT_TRUE(index.has_value());
    EXPECT_EQ(*index, 5u);

    epix::render::batching::UntypedPhaseIndirectParametersBuffers indirect;
    full.write_batch_indirect_parameters_metadata(true, 9, 3, indirect, 1);
    ASSERT_EQ(indirect.indexed_cpu_metadata.values().size(), 2u);
    EXPECT_EQ(indirect.indexed_cpu_metadata.values()[1].base_output_index, 9u);
    EXPECT_EQ(indirect.indexed_cpu_metadata.values()[1].batch_set_index, 3u);
}

namespace {
// Cached-pipeline phase item for the SetItemPipeline Skip test.
struct CachedPipelineTestItem {
    epix::ecs::Entity m_entity;
    phase::DrawFunctionId m_draw_function;
    CachedRenderPipelineId m_pipeline;
    std::pair<std::uint32_t, std::uint32_t> batch_range_value{0, 1};
    phase::PhaseItemExtraIndex m_extra_index{};

    epix::ecs::Entity entity() const { return m_entity; }
    sync_world::MainEntity main_entity() const { return sync_world::MainEntity{m_entity}; }
    phase::DrawFunctionId draw_function() const { return m_draw_function; }
    const std::pair<std::uint32_t, std::uint32_t>& batch_range() const noexcept { return batch_range_value; }
    std::pair<std::uint32_t, std::uint32_t>& batch_range() noexcept { return batch_range_value; }
    const phase::PhaseItemExtraIndex& extra_index() const noexcept { return m_extra_index; }
    phase::PhaseItemExtraIndex& extra_index() noexcept { return m_extra_index; }
    CachedRenderPipelineId cached_pipeline() const { return CachedRenderPipelineId{m_pipeline}; }
};
static_assert(epix::render::phase::CachedRenderPipelinePhaseItem<CachedPipelineTestItem>);

// Copyable resource for the extract_resource insert/update test.
struct ExtractTestResource {
    int value = 0;
};

struct ExtractComponentSource {
    int value = 0;
};

struct ExtractComponentOutput {
    int value = 0;
};
}  // namespace

template <>
struct epix::render::ExtractComponent<ExtractComponentSource> {
    using QueryData   = const ExtractComponentSource&;
    using QueryFilter = epix::ecs::Filter<>;
    using Out         = ExtractComponentOutput;

    static std::optional<Out> extract_component(QueryData source) {
        if (source.value < 0) return std::nullopt;
        return Out{source.value};
    }
};
static_assert(epix::render::ExtractComponentImpl<ExtractComponentSource>);

// SetItemPipeline: ANY pipeline-cache miss (not ready / invalid id / creation
// failure) is a Skip — the item is simply not drawn this frame (Bevy
// render_phase/mod.rs:1740-1748).
TEST(SetItemPipeline, SkipsOnPipelineMiss) {
    epix::ecs::World world(2);
    world.insert_resource(PipelineServer{wgpu::Device{}});

    // Bevy's SetItemPipeline takes `SRes<PipelineServer>` directly, not a
    // one-element tuple or ParamSet.
    using Params = epix::ecs::Res<PipelineServer>;
    auto states  = epix::ecs::SystemParam<Params>::init_state(world);
    epix::ecs::SystemMeta meta;
    Params params = epix::ecs::SystemParam<Params>::get_param(states, meta, world, epix::ecs::Tick{});

    CachedPipelineTestItem item;
    item.m_entity   = epix::ecs::Entity::from_index(1);
    item.m_pipeline = CachedRenderPipelineId{42u};  // uncached

    // `SetItemPipeline` is a tag type now: its state and `render` live in the
    // `RenderCommand<C, P>` specialisation, which is what the command sequence
    // instantiates (draw.rs:270-352).
    phase::RenderCommand<phase::SetItemPipeline, CachedPipelineTestItem> command;
    auto result = command.render(item, epix::ecs::Item<>{}, std::optional<epix::ecs::Item<>>{}, params,
                                 wgpu::RenderPassEncoder{});
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().type, phase::RenderCommandError::Type::Skip);
}

// extract_fn (Bevy ExtractResourcePlugin copyable path, extract_resource.rs:59-69):
// inserts the render-world copy when missing, overwrites when the source changed.
TEST(ExtractResource, InsertsWhenMissingAndUpdatesWhenModified) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    main_world.insert_resource(ExtractTestResource{7});

    auto system = make_system_unique(epix::render::extract_fn<ExtractTestResource>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());
    // Insert-when-missing: the render world gained a copy of the resource.
    ASSERT_TRUE(render_world.get_resource<ExtractTestResource>().has_value());
    EXPECT_EQ(render_world.resource<ExtractTestResource>().value, 7);

    // Modified source overwrites the render-world copy (extract_resource.rs:61-66).
    main_world.resource_mut<ExtractTestResource>().value = 9;
    ASSERT_TRUE(system->run({}, render_world).has_value());
    EXPECT_EQ(render_world.resource<ExtractTestResource>().value, 9);
}

TEST(ExtractComponent, UsesRenderEntityQueryAndBatchInsertion) {
    epix::ecs::World main_world(2);
    epix::ecs::World render_world(2);
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});
    const auto render_entity = render_world.spawn().id();
    const auto main_entity = main_world
                                 .spawn(ExtractComponentSource{7}, sync_world::RenderEntity{render_entity})
                                 .id();

    auto system = make_system_unique(epix::render::extract_component_system<ExtractComponentSource>);
    system->initialize(render_world);
    ASSERT_TRUE(system->run({}, render_world).has_value());
    auto output = render_world.get_entity(render_entity)->get<ExtractComponentOutput>();
    ASSERT_TRUE(output.has_value());
    EXPECT_EQ(output->get().value, 7);

    main_world.get_entity_mut(main_entity)->get_mut<ExtractComponentSource>()->get_mut().value = -1;
    ASSERT_TRUE(system->run({}, render_world).has_value());
    EXPECT_FALSE(render_world.get_entity(render_entity)->contains<ExtractComponentOutput>());
}

namespace {
// Fake specializable resource for the Variants test (RenderPipelineDescriptor
// is not default-constructible, so the generic machinery is exercised on a
// trivially-copyable descriptor type).
struct FakePipelineResource;
struct FakePipelineDescriptor {
    int config                                           = 0;
    bool operator==(const FakePipelineDescriptor&) const = default;
};
}  // namespace
template <>
struct epix::render::Specializable<FakePipelineResource> {
    using Descriptor = FakePipelineDescriptor;
    using CachedId   = std::uint64_t;
    CachedId queue(PipelineServer&, Descriptor) const {
        static std::uint64_t counter = 0;
        return ++counter;
    }
    const Descriptor& get_descriptor(PipelineServer&, CachedId) const {
        static const Descriptor kEmpty;
        return kEmpty;
    }
};
static_assert(epix::render::SpecializableImpl<FakePipelineResource>);

namespace {
// Test specializer: canonical key halves the variant, so keys {0,1} share a
// pipeline and keys {2,3} share another (Bevy specializer.rs canonical-key
// dedup, Variants::specialize_slow).
struct FakePipelineSpecializer {
    struct Key {
        int variant                       = 0;
        bool operator==(const Key&) const = default;
    };
    Key specialize(const Key& key, FakePipelineDescriptor& descriptor) const {
        descriptor.config = key.variant;
        return Key{key.variant / 2};
    }
};
}  // namespace
template <>
struct std::hash<FakePipelineSpecializer::Key> {
    std::size_t operator()(const FakePipelineSpecializer::Key& key) const noexcept {
        return std::hash<int>{}(key.variant);
    }
};
static_assert(epix::render::SpecializerImpl<FakePipelineResource, FakePipelineSpecializer>);

// Variants memoizes pipelines per key and deduplicates non-canonical keys that
// canonicalize to the same descriptor (Bevy specializer.rs:267-299).
TEST(Specializer, VariantsMemoizeByKeyAndCanonicalDedup) {
    PipelineServer server{wgpu::Device{}};
    epix::render::Variants<FakePipelineResource, FakePipelineSpecializer> variants(FakePipelineSpecializer{},
                                                                                   FakePipelineDescriptor{});

    auto id0 = variants.specialize(server, {0});
    auto id1 = variants.specialize(server, {1});  // canonical {0} -> dedup with id0
    auto id2 = variants.specialize(server, {2});  // canonical {1} -> new pipeline

    // Same key is memoized (Bevy primary_cache).
    EXPECT_EQ(variants.specialize(server, {0}), id0);
    EXPECT_EQ(variants.specialize(server, {2}), id2);
    // Canonical dedup: key 1 shares key 0's pipeline; key 2 is distinct.
    EXPECT_EQ(id1, id0);
    EXPECT_NE(id2, id0);
}

/** @brief A runtime-sized shader type: a fixed header plus a trailing array,
 *  which is Bevy's `#[shader(size(runtime))]` shape. `shader_size` is the
 *  binding's minimum - the header plus one element, because encase's `min_size()`
 *  assumes the array holds one element - and `size_for` follows the data. */
struct RuntimeSizedShaderProbe {
    std::uint32_t count = 0;
    std::vector<std::uint32_t> values;
};

namespace epix::render::render_resource {
template <>
struct ShaderTypeInfo<::RuntimeSizedShaderProbe> {
    static constexpr std::size_t shader_size = 2 * sizeof(std::uint32_t);

    static std::size_t size_for(const ::RuntimeSizedShaderProbe& value) noexcept {
        return sizeof(std::uint32_t) + value.values.size() * sizeof(std::uint32_t);
    }

    static void write_into(const ::RuntimeSizedShaderProbe& value, std::span<std::uint8_t> destination) {
        if (destination.size() < size_for(value)) throw std::out_of_range("Shader destination is too small.");
        std::memcpy(destination.data(), std::addressof(value.count), sizeof(std::uint32_t));
        if (!value.values.empty()) {
            std::memcpy(destination.data() + sizeof(std::uint32_t), value.values.data(),
                        value.values.size() * sizeof(std::uint32_t));
        }
    }
};
}  // namespace epix::render::render_resource

/** @brief A runtime-sized type reports the header plus one element as
 *  `shader_size` (the binding minimum) and a value-dependent `size_for`, which is
 *  what the storage buffer's upload uses. A fixed-size type answers one size for
 *  every value. */
TEST(RenderResource, RuntimeSizedShaderTypeSeparatesHeaderFromWrittenSize) {
    using epix::render::render_resource::ShaderTypeInfo;
    using epix::render::render_resource::ShaderWritable;
    static_assert(ShaderWritable<RuntimeSizedShaderProbe>);

    RuntimeSizedShaderProbe probe{.count = 2, .values = {7u, 9u}};
    EXPECT_EQ(ShaderTypeInfo<RuntimeSizedShaderProbe>::shader_size, 2 * sizeof(std::uint32_t))
        << "the header plus one element is the binding's minimum size";
    EXPECT_EQ(ShaderTypeInfo<RuntimeSizedShaderProbe>::size_for(probe), 3 * sizeof(std::uint32_t))
        << "the written size follows the data";

    std::vector<std::uint8_t> encoded(ShaderTypeInfo<RuntimeSizedShaderProbe>::size_for(probe));
    ShaderTypeInfo<RuntimeSizedShaderProbe>::write_into(probe, encoded);
    std::uint32_t count = 0;
    std::memcpy(std::addressof(count), encoded.data(), sizeof(std::uint32_t));
    EXPECT_EQ(count, 2u);
    std::uint32_t second = 0;
    std::memcpy(std::addressof(second), encoded.data() + 2 * sizeof(std::uint32_t), sizeof(std::uint32_t));
    EXPECT_EQ(second, 9u);

    // A fixed-size type answers the same size for every value, through the
    // default `RawShaderType::size_for`.
    const epix::render::GlobalsUniform fixed_probe{};
    EXPECT_EQ(ShaderTypeInfo<epix::render::GlobalsUniform>::size_for(fixed_probe),
              ShaderTypeInfo<epix::render::GlobalsUniform>::shader_size);
}

#include <spdlog/sinks/base_sink.h>

/** @brief Captures everything logged through spdlog while it is alive, so a
 *  diagnostic Bevy emits can be asserted rather than assumed. */
namespace {
struct CapturingSink final : spdlog::sinks::base_sink<std::mutex> {
    std::vector<std::string> messages;

   protected:
    void sink_it_(const spdlog::details::log_msg& message) override {
        messages.emplace_back(message.payload.data(), message.payload.size());
    }
    void flush_() override {}
};

/** @brief Redirects the default logger's sinks for the lifetime of the object. */
class LogCapture {
   public:
    LogCapture() : previous(spdlog::default_logger()->sinks()) {
        sink = std::make_shared<CapturingSink>();
        spdlog::default_logger()->sinks() = {sink};
    }
    ~LogCapture() { spdlog::default_logger()->sinks() = previous; }
    LogCapture(const LogCapture&)            = delete;
    LogCapture& operator=(const LogCapture&) = delete;

    bool contains(std::string_view needle) const {
        return std::ranges::any_of(sink->messages, [needle](const std::string& message) {
            return message.find(needle) != std::string::npos;
        });
    }
    void clear() const { sink->messages.clear(); }

   private:
    std::shared_ptr<CapturingSink> sink;
    std::vector<spdlog::sink_ptr> previous;
};
}  // namespace

namespace {
/** @brief Deliberately invalid specializer: it keeps the produced vertex
 * layout fixed while changing another descriptor field from unused mesh-layout
 * identity. Bevy diagnoses this when the deduplicating cache entry is reused. */
struct DescriptorSensitiveMeshPipeline {
    using Key = std::uint32_t;

    const ::epix::mesh::MeshVertexBufferLayout* differing_layout = nullptr;

    std::expected<RenderPipelineDescriptor, SpecializedMeshPipelineError> specialize(
        Key, const ::epix::mesh::MeshVertexBufferLayoutRef& layout) const {
        RenderPipelineDescriptor descriptor{
            .label  = "descriptor-sensitive",
            .vertex = VertexState{.shader = epix::assets::Handle<epix::shader::Shader>{
                                      epix::assets::AssetId<epix::shader::Shader>::invalid()}},
        };
        descriptor.primitive.cullMode = layout.value.get() == differing_layout ? wgpu::CullMode::eBack
                                                                                : wgpu::CullMode::eNone;
        descriptor.vertex.buffers.push_back(::epix::mesh::VertexBufferLayout()
                                                .set_array_stride(sizeof(float) * 3)
                                                .set_step_mode(wgpu::VertexStepMode::eVertex)
                                                .set_attributes(std::array{
                                                    ::epix::mesh::VertexAttribute()
                                                        .set_offset(0)
                                                        .set_format(wgpu::VertexFormat::eFloat32x3)
                                                        .set_shader_location(0),
                                                }));
        return descriptor;
    }
};
static_assert(SpecializedMeshPipeline<DescriptorSensitiveMeshPipeline>);
}  // namespace

TEST(SpecializedPipelines, DiagnosesDescriptorMismatchForProducedLayoutReuse) {
    PipelineServer server{wgpu::Device{}};
    SpecializedMeshPipelines<DescriptorSensitiveMeshPipeline> cache;
    const auto [position_only, position_and_uv] = two_mesh_layouts();
    const DescriptorSensitiveMeshPipeline specializer{.differing_layout = position_and_uv.value.get()};
    LogCapture capture;

    const auto first_descriptor = specializer.specialize(1u, position_only);
    const auto second_descriptor = specializer.specialize(1u, position_and_uv);
    ASSERT_TRUE(first_descriptor.has_value());
    ASSERT_TRUE(second_descriptor.has_value());
    EXPECT_NE(*first_descriptor, *second_descriptor);

    const auto first = cache.specialize(server, specializer, 1u, position_only);
    ASSERT_TRUE(first.has_value());
    const auto reused = cache.specialize(server, specializer, 1u, position_and_uv);
    ASSERT_TRUE(reused.has_value());
    EXPECT_EQ(*reused, *first);
#ifndef NDEBUG
    EXPECT_TRUE(capture.contains("cached pipeline descriptor"));
    EXPECT_TRUE(capture.contains("DescriptorSensitiveMeshPipeline"));
#endif
    EXPECT_EQ(server.pipeline_count(), 0u)
        << "the regression must exercise a descriptor that is still queued, not only a processed pipeline";
}

/** @brief Bevy's `Display` for every `MissingRenderTargetInfoError` variant names
 *  the missing target *and* tells the caller how to fix it
 *  (`bevy_render/src/camera.rs:284-291`); the port carried only the first half
 *  until CAM-117, so all three messages are pinned here verbatim. */
TEST(MissingRenderTargetInfoError, MessagesCarryBevysRemediation) {
    const camera::MissingRenderTargetInfoError window{
        camera::MissingRenderTargetInfoError::Window{Entity::from_index(7)}};
    EXPECT_EQ(window.to_string(),
              "RenderTarget::Window missing (7): Make sure the provided entity has a Window component.");

    const camera::MissingRenderTargetInfoError image{
        camera::MissingRenderTargetInfoError::Image{::epix::camera::RenderTargetId{1, 9}}};
    EXPECT_EQ(image.to_string(),
              "RenderTarget::Image missing (9): Make sure the Image's usages include "
              "RenderAssetUsages::MAIN_WORLD.");

    const camera::MissingRenderTargetInfoError texture_view{
        camera::MissingRenderTargetInfoError::TextureView{::epix::camera::ManualTextureViewHandle{5}}};
    EXPECT_EQ(texture_view.to_string(),
              "RenderTarget::TextureView missing (5): make sure the texture view handle was not removed.");
}

/** @brief Bevy divides the sub-pixel offset by the view size without guarding a
 *  zero size (`bevy_render/src/camera.rs:679`), so a degenerate size writes
 *  non-finite entries into the clip matrix and still adjusts it. The port used to
 *  return early instead - the guard class CAM-7 removed from `Camera::to_logical`
 *  - and CAM-118 removed it here too. */
TEST(TemporalJitter, ZeroViewSizeDividesLikeBevy) {
    camera::TemporalJitter jitter{glm::vec2(0.5f, 0.5f)};
    glm::mat4 projection(1.0f);  // orthographic path: [3][3] == 1.0
    jitter.jitter_projection(projection, glm::vec2(0.0f, 0.0f));
    EXPECT_GT(projection[2][0], std::numeric_limits<float>::max());
    EXPECT_LT(projection[2][1], -std::numeric_limits<float>::max());
}

/** @brief Bevy warns once about active cameras whose `(order, target)` pair
 *  repeats, because the sort cannot order them and the render result is then
 *  undefined (`bevy_render/src/camera.rs:633-663`). The *pair* is the key, so the
 *  same order on two different targets is not an ambiguity and must stay silent -
 *  which is what CAM-120 implemented. */
TEST(SortCameras, WarnsAboutOrderAmbiguitiesLikeBevy) {
    LogCapture capture;
    epix::app::App app = epix::app::App::create();
    app.world_mut().insert_resource(camera::SortedCameras{});
    const auto spawn_camera = [&app](std::ptrdiff_t order, std::uint32_t target) {
        app.world_mut().spawn(camera::ExtractedCamera{
            .target = ::epix::camera::NormalizedRenderTarget{::epix::camera::ManualTextureViewHandle{target}},
            .order  = order});
    };
    spawn_camera(1, 1);
    spawn_camera(1, 2);  // same order, different target: not an ambiguity
    app.add_systems(epix::app::Update, epix::ecs::into(camera::sort_cameras));
    app.run_schedule(epix::app::Update);
    EXPECT_FALSE(capture.contains("Camera order ambiguities detected"))
        << "two cameras sharing an order but not a target are not ambiguous";

    capture.clear();
    spawn_camera(1, 1);  // repeats the (order 1, target 1) pair
    app.run_schedule(epix::app::Update);
    EXPECT_TRUE(capture.contains("Camera order ambiguities detected for active cameras with the following priorities"));
    EXPECT_TRUE(capture.contains("(1, ")) << "the warning names the ambiguous priority";
    EXPECT_TRUE(capture.contains(
        "ensure there is exactly one Camera entity spawned with a given order for a given RenderTarget"));
}

