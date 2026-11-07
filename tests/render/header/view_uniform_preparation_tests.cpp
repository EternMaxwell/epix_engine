#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>

#include <array>
#include <cstring>
#include <memory>
#include <vector>

namespace {
namespace ecs = epix::ecs;
namespace render = epix::render;

class ViewUniformPreparation : public testing::Test {
   protected:
    epix::app::App app = epix::app::App::create();
    epix::app::App* render_app = nullptr;
    ecs::World* world = nullptr;
    wgpu::Device device;
    wgpu::Queue queue;
    bool scoped = false;

    void SetUp() override {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, epix::assets::AssetPlugin{},
                        epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::transform::TransformPlugin{},
                        epix::shader::ShaderPlugin{});
        ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{.synchronous_pipeline_compilation = true}));
        app.add_plugins(render::FrameCountPlugin{});
        app.resource_scope([&](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });
        render_app = &app.get_sub_app_mut(render::Render)->get();
        world = &render_app->world_mut();
        ASSERT_TRUE(render_app->run_schedule(render::RenderStartup));
        // Populate normal extracted resources (clear colour, manual texture
        // views, time, etc.) before exercising the complete preparation path.
        auto extracted_app = app.take_sub_app(render::Render);
        ASSERT_TRUE(extracted_app);
        extracted_app->extract(app);
        extracted_app->resource_scope([](ecs::Schedules& schedules, ecs::World& world) {
            schedules.schedule_mut(render::ExtractSchedule).apply_deferred(world);
        });
        app.insert_sub_app(render::Render, std::move(extracted_app));
        render_app = &app.get_sub_app_mut(render::Render)->get();
        world = &render_app->world_mut();
        world->insert_resource(render::FrameCount{.count = 77});
        // Run the real preparation schedule, not a copied writer or a public
        // test-only entry point. Only graph submission is disabled: these
        // synthetic views intentionally have no surface or render graph.
        render_app->configure_sets(render::Render,
            ecs::sets(ecs::SystemSetLabel(render::render_system)).run_if([] { return false; }));
        world->resource_mut<render::view::ViewUniforms>().uniforms.add_usages(wgpu::BufferUsage::eCopySrc);
        device = world->resource<wgpu::Device>();
        queue = world->resource<wgpu::Queue>();
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
        scoped = true;
    }

    void TearDown() override {
        if (!scoped) return;
        struct Result { bool done = false; wgpu::ErrorType type{}; std::string message; };
        const auto result = std::make_shared<Result>();
        device.popErrorScope(wgpu::PopErrorScopeCallbackInfo().setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::PopErrorScopeCallback(
                [result](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
                    EXPECT_EQ(status, wgpu::PopErrorScopeStatus::eSuccess);
                    result->type = type;
                    if (type != wgpu::ErrorType::eNoError) result->message = std::string(std::string_view(message));
                    result->done = true;
                })));
        for (unsigned i = 0; i < 1000 && !result->done; ++i) device.poll(wgpu::Bool(true));
        EXPECT_TRUE(result->done);
        EXPECT_EQ(result->type, wgpu::ErrorType::eNoError) << result->message;
    }

    static render::view::ExtractedView view(unsigned id) {
        return {.retained_view_entity = render::view::RetainedViewEntity{
                    render::sync_world::MainEntity{ecs::Entity::from_index(id)}},
                .clip_from_view = glm::mat4(1.0f),
                .world_from_view = epix::transform::GlobalTransform{glm::mat4(1.0f)},
                .viewport = {15,25,1280,720}};
    }

    void prepare() { ASSERT_TRUE(render_app->run_schedule(render::Render)); }

    std::vector<std::uint8_t> read_uniforms() {
        const auto* source = world->resource<render::view::ViewUniforms>().uniforms.buffer();
        if (!source) { ADD_FAILURE() << "the scheduled writer did not allocate a uniform buffer"; return {}; }
        const auto size = source->getSize();
        const auto readback = device.createBuffer(wgpu::BufferDescriptor().setSize(size)
            .setUsage(wgpu::BufferUsage::eMapRead | wgpu::BufferUsage::eCopyDst));
        const auto encoder = device.createCommandEncoder();
        encoder.copyBufferToBuffer(*source, 0, readback, 0, size);
        queue.submit(encoder.finish());
        struct Pixels { bool done = false; std::vector<std::uint8_t> bytes; };
        const auto result = std::make_shared<Pixels>();
        readback.mapAsync(wgpu::MapMode::eRead, 0, size, wgpu::BufferMapCallbackInfo()
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::BufferMapCallback([result, readback, size](wgpu::MapAsyncStatus status, wgpu::StringView) {
                result->done = true;
                if (status != wgpu::MapAsyncStatus::eSuccess) return;
                result->bytes.resize(size);
                std::memcpy(result->bytes.data(), readback.getConstMappedRange(0,size), size);
                readback.unmap();
            })));
        for (unsigned i = 0; i < 1000 && !result->done; ++i) device.poll(wgpu::Bool(true));
        EXPECT_TRUE(result->done);
        EXPECT_EQ(result->bytes.size(), size);
        return std::move(result->bytes);
    }

    std::optional<render::view::ViewUniform> record(ecs::Entity entity, const std::vector<std::uint8_t>& bytes) {
        const auto offset = world->entity(entity).get<render::view::ViewUniformOffset>();
        EXPECT_TRUE(offset) << "all ExtractedViews, not only cameras, need the current-view offset";
        if (!offset || offset->get().offset + sizeof(render::view::ViewUniform) > bytes.size()) return std::nullopt;
        render::view::ViewUniform result;
        std::memcpy(&result, bytes.data()+offset->get().offset, sizeof(result));
        return result;
    }
};

TEST_F(ViewUniformPreparation, MixedCameraAndCameraLessViewsReceiveTheirOwnUniforms) {
    const auto camera = world->spawn(view(100), render::camera::ExtractedCamera{.exposure = 0.625f}).id();
    auto light_view = view(101);
    light_view.world_from_view.matrix[3] = glm::vec4(3,4,5,1);
    light_view.clip_from_world = glm::mat4(2.0f);
    const auto light = world->spawn(light_view).id();
    const auto auxiliary = world->spawn(view(102)).id();
    prepare();
    EXPECT_EQ(world->resource<render::view::ViewUniforms>().offsets.size(), 3u);
    const auto bytes = read_uniforms();
    const auto camera_record = record(camera, bytes);
    ASSERT_TRUE(camera_record);
    EXPECT_FLOAT_EQ(camera_record->exposure, 0.625f);
    const auto light_record = record(light, bytes);
    ASSERT_TRUE(light_record);
    EXPECT_FLOAT_EQ(light_record->exposure, epix::camera::Exposure{}.exposure());
    EXPECT_EQ(light_record->world_position, glm::vec3(3,4,5));
    EXPECT_EQ(light_record->clip_from_world, *light_view.clip_from_world);
    EXPECT_EQ(light_record->frame_count, 77u);
    const auto auxiliary_record = record(auxiliary, bytes);
    ASSERT_TRUE(auxiliary_record);
    EXPECT_FLOAT_EQ(auxiliary_record->exposure, epix::camera::Exposure{}.exposure());
    EXPECT_EQ(auxiliary_record->frustum, (std::array<glm::vec4,6>{}));
    const auto first = world->entity(camera).get<render::view::ViewUniformOffset>()->get().offset;
    const auto second = world->entity(light).get<render::view::ViewUniformOffset>()->get().offset;
    const auto third = world->entity(auxiliary).get<render::view::ViewUniformOffset>()->get().offset;
    EXPECT_NE(first, second); EXPECT_NE(first, third); EXPECT_NE(second, third);
}

TEST_F(ViewUniformPreparation, CameraLessOnlyViewsAreUploadedAndRetiredByTheRegisteredWriter) {
    const auto first = world->spawn(view(200)).id();
    const auto second = world->spawn(view(201)).id();
    prepare();
    EXPECT_EQ(world->resource<render::view::ViewUniforms>().offsets.size(), 2u);
    EXPECT_TRUE(world->entity(first).contains<render::view::ViewUniformOffset>());
    EXPECT_TRUE(world->entity(second).contains<render::view::ViewUniformOffset>());
    world->entity_mut(first).despawn();
    prepare();
    EXPECT_EQ(world->resource<render::view::ViewUniforms>().offsets.size(), 1u);
    world->entity_mut(second).despawn();
    prepare();
    EXPECT_TRUE(world->resource<render::view::ViewUniforms>().offsets.empty());
}

TEST_F(ViewUniformPreparation, JitterUsesTheMainPassResolutionAndIgnoresTheCachedClipMatrix) {
    auto extracted = view(300);
    // Infinite reverse-Z perspective; jitter is expressed in render texels.
    extracted.clip_from_view = glm::mat4(1.0f);
    extracted.clip_from_view[2][2] = 0.0f; extracted.clip_from_view[2][3] = -1.0f;
    extracted.clip_from_view[3][2] = 0.1f; extracted.clip_from_view[3][3] = 0.0f;
    extracted.clip_from_world = glm::mat4(100.0f);
    const auto entity = world->spawn(extracted, render::camera::ExtractedCamera{},
        render::camera::TemporalJitter{.offset = {0.5f,-0.25f}},
        epix::camera::MainPassResolutionOverride{glm::uvec2{640,360}}).id();
    prepare();
    const auto actual = record(entity, read_uniforms());
    ASSERT_TRUE(actual);
    EXPECT_EQ(actual->viewport, glm::vec4(15,25,1280,720));
    EXPECT_EQ(actual->main_pass_viewport, glm::vec4(15,25,640,360));
    EXPECT_FLOAT_EQ(actual->clip_from_view[2][0], 1.0f/640.0f);
    EXPECT_FLOAT_EQ(actual->clip_from_view[2][1], 0.5f/360.0f);
    EXPECT_EQ(actual->unjittered_clip_from_world, extracted.clip_from_view);
    EXPECT_EQ(actual->clip_from_world, actual->clip_from_view);
}
}  // namespace
