#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/extract.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/render/schedule.hpp>
#include <epix/render/views.hpp>
#include <epix/render/window.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <mutex>
#include <stdexcept>

#include "../../../examples/render_f/support/clear_color_graph.hpp"

namespace {
using namespace epix;
using namespace epix::ecs;
using camera::RenderLayers;
using render::camera::ExtractedCamera;
using render::view::ExtractedView;

class WindowExtraction : public ::testing::Test {
   protected:
    app::App main    = app::App::create();
    app::App& target = main.add_sub_app(render::Render).sub_app_mut(render::Render);
    World& src       = main.world_mut();

    void SetUp() override {
        target.add_plugins(extract::ExtractPlugin{});
        target.add_schedule(render::RenderT::render_schedule());
        main.add_plugins(render::window::WindowRenderPlugin{});
    }

    Entity spawn_window() {
        return src.spawn(window::Window{}, render::window::SurfaceCreation{}).id();
    }

    const render::window::ExtractedWindows& extract_windows() {
        target.extract(main);
        return target.world().resource<render::window::ExtractedWindows>();
    }
};

TEST_F(WindowExtraction, primary_follows_the_current_marker) {
    const auto a = spawn_window();
    const auto b = spawn_window();
    src.entity_mut(a).insert(window::PrimaryWindow{});
    EXPECT_EQ(extract_windows().primary, a);

    src.entity_mut(a).remove<window::PrimaryWindow>();
    EXPECT_FALSE(extract_windows().primary);

    src.entity_mut(b).insert(window::PrimaryWindow{});
    EXPECT_EQ(extract_windows().primary, b);

    src.resource_mut<Events<window::WindowClosed>>().push(window::WindowClosed{b});
    const auto& extracted = extract_windows();
    EXPECT_FALSE(extracted.primary);
    EXPECT_FALSE(extracted.windows.contains(b));
    EXPECT_TRUE(extracted.windows.contains(a));
}

TEST_F(WindowExtraction, drops_windows_that_stop_matching_without_a_close_event) {
    const auto despawned  = spawn_window();
    const auto no_window  = spawn_window();
    const auto no_surface = spawn_window();
    const auto retained   = spawn_window();
    src.entity_mut(no_surface).insert(window::PrimaryWindow{});
    ASSERT_EQ(extract_windows().windows.size(), 4u);
    target.world_mut().resource_mut<render::window::ExtractedWindows>()
        .windows.at(retained).needs_initial_present = false;

    src.entity_mut(despawned).despawn();
    src.entity_mut(no_window).remove<window::Window>();
    src.entity_mut(no_surface).remove<render::window::SurfaceCreation>();
    const auto& extracted = extract_windows();
    EXPECT_FALSE(extracted.primary);
    ASSERT_EQ(extracted.windows.size(), 1u);
    ASSERT_TRUE(extracted.windows.contains(retained));
    EXPECT_FALSE(extracted.windows.at(retained).needs_initial_present);

    src.entity_mut(no_surface).insert(render::window::SurfaceCreation{});
    const auto& restored = extract_windows();
    EXPECT_EQ(restored.primary, no_surface);
    ASSERT_TRUE(restored.windows.contains(no_surface));
    EXPECT_TRUE(restored.windows.at(no_surface).needs_initial_present);
}

class CameraViews : public ::testing::Test {
   protected:
    app::App main    = app::App::create();
    app::App& target = main.add_sub_app(render::Render).sub_app_mut(render::Render);
    World& src       = main.world_mut();
    World& dst       = target.world_mut();

    void SetUp() override {
        target.add_plugins(extract::ExtractPlugin{});
        target.add_schedule(render::RenderT::render_schedule());
        main.add_plugins(render::camera::CameraPlugin{});
    }
    void frame() {
        target.extract(main);
        ASSERT_TRUE(target.run_schedule(render::Render));
    }
    std::optional<Entity> peer(Entity entity) {
        return src.try_query<extract::TargetEntity>()
            .and_then([&](auto&& state) { return state.query(src).get(entity); })
            .transform([](auto mapping) { return mapping.id(); });
    }
    Entity camera_source() {
        camera::Camera c;
        c.computed.target_info = camera::RenderTargetInfo{{640, 480}};
        return src.spawn(c, transform::GlobalTransform{}).id();
    }
    template <class T>
    const T& read(Entity id) {
        return dst.entity(id).get<T>().value().get();
    }
    auto members(Entity id) {
        auto query = dst.query<render::ViewEntities>();
        return query.get(dst, id);
    }
};

TEST_F(CameraViews, independent_outputs_share_the_camera_peer_and_follow_readiness) {
    const auto source               = camera_source();
    auto edit                       = [&] { return src.entity_mut(source).get_mut<camera::Camera>().value(); };
    edit()->viewport                = camera::Viewport{{4, 8}, {120, 90}};
    edit()->invert_culling          = true;
    edit()->computed.clip_from_view = glm::mat4(2.f);
    src.entity_mut(source).insert(render::view::Hdr{}, render::view::NoIndirectDrawing{}, camera::Exposure::SUNLIGHT);
    const auto unrouted = src.spawn(transform::GlobalTransform{}).id();
    frame();
    ASSERT_TRUE(peer(source));
    EXPECT_FALSE(peer(unrouted));
    auto id = *peer(source);
    EXPECT_FALSE(read<ExtractedCamera>(id).target);
    EXPECT_EQ(read<ExtractedCamera>(id).physical_target_size, glm::uvec2(640, 480));
    EXPECT_EQ(read<ExtractedCamera>(id).exposure, camera::Exposure::SUNLIGHT.exposure());
    EXPECT_TRUE(read<ExtractedCamera>(id).hdr);
    EXPECT_TRUE(read<ExtractedView>(id).hdr);
    EXPECT_TRUE(read<ExtractedView>(id).invert_culling);
    EXPECT_EQ(read<ExtractedView>(id).viewport, glm::uvec4(4, 8, 120, 90));
    EXPECT_EQ(read<ExtractedView>(id).clip_from_world_or_derived(), glm::mat4(2.f));
    EXPECT_TRUE(dst.entity(id).contains<render::view::NoIndirectDrawing>());
    EXPECT_TRUE(members(id));

    dst.entity_mut(id).get_mut<ExtractedCamera>().value()->sorted_camera_index_for_target = 12;
    dst.entity_mut(id).get_mut<ExtractedView>().value()->clip_from_world                  = glm::mat4(3.f);
    const auto window = src.spawn(window::Window{}, window::PrimaryWindow{}).id();
    target.extract(main);  // The primary window changed, even though the camera did not.
    ASSERT_TRUE(read<ExtractedCamera>(id).target);
    EXPECT_EQ(std::get<window::NormalizedWindowRef>(*read<ExtractedCamera>(id).target).entity(), window);
    EXPECT_EQ(read<ExtractedCamera>(id).sorted_camera_index_for_target, 12);
    EXPECT_EQ(read<ExtractedView>(id).clip_from_world_or_derived(), glm::mat4(3.f));

    ASSERT_TRUE(target.run_schedule(render::Render));
    EXPECT_EQ(read<ExtractedCamera>(id).sorted_camera_index_for_target, 0);
    const auto camera_tick = dst.entity(id).get_ref<ExtractedCamera>()->last_modified();
    const auto view_tick   = dst.entity(id).get_ref<ExtractedView>()->last_modified();
    frame();
    EXPECT_EQ(dst.entity(id).get_ref<ExtractedCamera>()->last_modified(), camera_tick);
    EXPECT_EQ(dst.entity(id).get_ref<ExtractedView>()->last_modified(), view_tick);
    edit()->computed.target_info.reset();
    edit()->order = 9;
    frame();
    EXPECT_NE(read<ExtractedCamera>(id).order, 9);
    EXPECT_EQ(read<ExtractedView>(id).viewport, glm::uvec4(4, 8, 120, 90));
    edit()->computed.target_info = camera::RenderTargetInfo{{0, 480}};
    frame();
    EXPECT_FALSE(dst.entity(id).contains<ExtractedCamera>());
    EXPECT_FALSE(dst.entity(id).contains<ExtractedView>());
    EXPECT_FALSE(members(id));

    src.entity_mut(source).remove<render::view::Hdr, render::view::NoIndirectDrawing, camera::Exposure>();
    edit()->computed.target_info = camera::RenderTargetInfo{{256, 256}};
    frame();
    EXPECT_EQ(peer(source), id);
    EXPECT_EQ(read<ExtractedCamera>(id).order, 9);
    EXPECT_FALSE(read<ExtractedView>(id).hdr);
    EXPECT_EQ(read<ExtractedCamera>(id).exposure, camera::Exposure{}.exposure());
    EXPECT_FALSE(dst.entity(id).contains<render::view::NoIndirectDrawing>());
    edit()->is_active = false;
    frame();
    EXPECT_EQ(peer(source), id);
    EXPECT_FALSE(dst.entity(id).contains<ExtractedView>());
    EXPECT_FALSE(dst.entity(id).contains<ExtractedCamera>());
}

TEST_F(CameraViews, primary_window_switch_reaches_extracted_camera_and_view) {
    main.add_plugins(transform::TransformPlugin{}, camera::CameraPlugin{});
    src.init_resource<assets::Assets<mesh::Mesh>>();
    const auto a = src.spawn(window::Window{.physical_size = {400, 200}}, window::PrimaryWindow{}).id();
    const auto b = src.spawn(window::Window{.physical_size = {600, 400}, .scale_factor = 2.f}).id();
    const auto source = src.spawn(camera::Camera3d{}).id();
    main.update();
    frame();
    const auto id = peer(source);
    ASSERT_TRUE(id);
    ASSERT_TRUE(dst.entity(*id).contains<ExtractedView>());
    const auto expect_window = [&](Entity window_id, glm::uvec2 size) {
        const auto& extracted = read<ExtractedCamera>(*id);
        ASSERT_TRUE(extracted.target);
        EXPECT_EQ(std::get<window::NormalizedWindowRef>(*extracted.target).entity(), window_id);
        EXPECT_EQ(extracted.physical_target_size, size);
        EXPECT_EQ(read<ExtractedView>(*id).clip_from_view,
                  src.entity(source).get<camera::Camera>()->get().clip_from_view());
    };
    expect_window(a, {400, 200});
    const auto old_clip = read<ExtractedView>(*id).clip_from_view;

    src.entity_mut(a).remove<window::PrimaryWindow>();
    src.entity_mut(b).insert(window::PrimaryWindow{});
    main.update();
    frame();
    expect_window(b, {600, 400});
    EXPECT_NE(read<ExtractedView>(*id).clip_from_view, old_clip);

    src.entity_mut(b).remove<window::PrimaryWindow>();
    main.update();
    frame();
    EXPECT_FALSE(read<ExtractedCamera>(*id).target);
}

TEST_F(CameraViews, graph_route_follows_its_own_component_even_without_new_dimensions) {
    enum class Scene { Left, Right };
    const auto source = camera_source();
    src.entity_mut(source).insert(render::camera::CameraRenderGraph{Scene::Left});
    frame();
    ASSERT_TRUE(peer(source));
    const auto id = *peer(source);
    EXPECT_EQ(read<ExtractedCamera>(id).render_graph, render::graph::GraphLabel{Scene::Left});

    src.entity_mut(source).get_mut<camera::Camera>().value()->computed.target_info.reset();
    src.entity_mut(source).insert(render::camera::CameraRenderGraph{Scene::Right});
    frame();
    EXPECT_EQ(read<ExtractedCamera>(id).render_graph, render::graph::GraphLabel{Scene::Right});
    EXPECT_EQ(read<ExtractedCamera>(id).physical_target_size, glm::uvec2(640, 480));

    src.entity_mut(source).remove<render::camera::CameraRenderGraph>();
    frame();
    EXPECT_EQ(peer(source), id);
    EXPECT_FALSE(read<ExtractedCamera>(id).render_graph);
}

TEST_F(CameraViews, camera_subsystems_can_query_and_track_the_original_component_types) {
    using camera::CameraMainTextureUsages;
    using camera::Frustum;
    using camera::Projection;
    const auto source = camera_source();
    frame();
    ASSERT_TRUE(peer(source));
    const auto id = *peer(source);
    ASSERT_TRUE(dst.entity(id).contains<Frustum>());
    ASSERT_TRUE(dst.entity(id).contains<CameraMainTextureUsages>());
    EXPECT_FALSE(dst.entity(id).contains<Projection>());  // A bare Camera does not require one.

    auto projection = Projection::orthographic(camera::OrthographicProjection::default_2d());
    src.entity_mut(source).insert(projection);
    auto plane = camera::HalfSpace::from_normal_d({1.f, 0.f, 0.f, 12.f});
    src.entity_mut(source).get_mut<Frustum>().value()->planes[0] = plane;
    auto usage = wgpu::TextureUsage::eCopyDst | wgpu::TextureUsage::eRenderAttachment;
    src.entity_mut(source).get_mut<CameraMainTextureUsages>().value()->usage = usage;
    frame();
    auto query =
        dst.query<Item<const ExtractedView&, const Frustum&, const Projection&, const CameraMainTextureUsages&>>();
    auto row = query.query(dst).get(id);
    ASSERT_TRUE(row);
    EXPECT_EQ(std::get<1>(*row).planes[0], plane);
    EXPECT_TRUE(std::holds_alternative<camera::OrthographicProjection>(std::get<2>(*row).projection));
    EXPECT_EQ(std::get<3>(*row).usage, usage);

    const auto frustum_tick = dst.entity(id).get_ref<Frustum>()->last_modified();
    const auto usage_tick   = dst.entity(id).get_ref<CameraMainTextureUsages>()->last_modified();
    src.entity_mut(source).insert(Projection::perspective());
    frame();
    EXPECT_TRUE(std::holds_alternative<camera::PerspectiveProjection>(read<Projection>(id).projection));
    EXPECT_EQ(dst.entity(id).get_ref<Frustum>()->last_modified(), frustum_tick);
    EXPECT_EQ(dst.entity(id).get_ref<CameraMainTextureUsages>()->last_modified(), usage_tick);
    src.entity_mut(source).remove<Projection>();
    frame();
    EXPECT_FALSE(query.query(dst).get(id));
    EXPECT_TRUE(dst.entity(id).contains<ExtractedView>());
    EXPECT_TRUE(dst.entity(id).contains<Frustum>());
    EXPECT_TRUE(dst.entity(id).contains<CameraMainTextureUsages>());
}

TEST_F(CameraViews, create_gather_bake_use_render_entities_and_layer_changes) {
    struct Procedural {};
    const auto left_src = camera_source(), right_src = camera_source();
    src.entity_mut(right_src).insert(RenderLayers::layer(7));
    const auto actor  = src.spawn(extract::SyncToWorld{dst.id()}, RenderLayers::layer(7)).id();
    const auto half_a = dst.spawn(ExtractedCamera{}).id();
    const auto half_b = dst.spawn(ExtractedView{}).id();
    Entity procedural = Entity::PLACEHOLDER;
    target.add_systems(render::Render, into([&](Commands commands) {
                                           if (procedural == Entity::PLACEHOLDER)
                                               procedural = commands.spawn(Procedural{}).id();
                                       }).in_set(render::RenderSystems::Create));
    std::vector<Entity> seen;
    target.add_systems(render::Render, into([&](Query<Item<Entity, render::ViewEntities>> views,
                                                Query<Item<Entity, const Procedural&>, render::InView> sources) {
                                           seen.clear();
                                           for (auto&& [id, _] : views.iter())
                                               for (auto&& [e, tag] : sources.iter(id))
                                                   if (e == procedural) seen.push_back(id);
                                       }).in_set(render::RenderSystems::Queue));
    frame();
    ASSERT_TRUE(peer(left_src));
    ASSERT_TRUE(peer(right_src));
    ASSERT_TRUE(peer(actor));
    const auto left = *peer(left_src), right = *peer(right_src), actor_peer = *peer(actor);
    EXPECT_EQ(seen, (std::vector<Entity>{left}));
    EXPECT_FALSE(members(half_a));
    EXPECT_FALSE(members(half_b));
    EXPECT_TRUE(members(right).value().contains(actor_peer));
    EXPECT_FALSE(read<render::InViews>(actor_peer).contains(left));
    src.entity_mut(actor).remove<RenderLayers>();
    frame();
    EXPECT_FALSE(dst.entity(actor_peer).contains<RenderLayers>());
    EXPECT_TRUE(read<render::InViews>(actor_peer).contains(left));
    EXPECT_FALSE(members(right).value().contains(actor_peer));

    dst.entity_mut(procedural).insert(render::InViews{});  // One frame of editor overrides.
    EXPECT_FALSE(read<render::InViews>(procedural).contains(left));
    EXPECT_FALSE(members(left).value().contains(procedural));
    frame();
    EXPECT_EQ(seen, (std::vector<Entity>{left}));
    EXPECT_TRUE(read<render::InViews>(actor_peer).contains(left));
    src.entity_mut(right_src).remove<RenderLayers>();
    frame();
    EXPECT_TRUE(read<render::InViews>(procedural).contains(right));
    src.entity_mut(right_src).get_mut<camera::Camera>().value()->is_active = false;
    frame();
    EXPECT_EQ(peer(right_src), right);
    EXPECT_FALSE(members(right));
    EXPECT_FALSE(read<render::InViews>(procedural).contains(right));
    EXPECT_TRUE(members(left).value().contains(procedural));
    src.entity_mut(right_src).get_mut<camera::Camera>().value()->is_active = true;
    frame();
    EXPECT_TRUE(members(right).value().contains(procedural));
    EXPECT_TRUE(read<render::InViews>(procedural).contains(right));
    src.entity_mut(right_src).despawn();
    frame();
    EXPECT_FALSE(dst.get_entity(right));
    EXPECT_FALSE(read<render::InViews>(procedural).contains(right));
}
TEST_F(CameraViews, main_camera_systems_publish_bounds_settings_and_sorted_peers) {
    main.add_plugins(transform::TransformPlugin{}, camera::CameraPlugin{});
    src.init_resource<assets::Assets<mesh::Mesh>>();
    const auto a = src.spawn(camera::Camera3d{}, camera::RenderTarget::none({256, 128}), render::camera::MipBias{0.5f},
                             render::camera::TemporalJitter{{1.f, -1.f}}, camera::MainPassResolutionOverride{{64, 32}})
                       .id();
    camera::Camera earlier;
    earlier.order     = -2;
    const auto b      = src.spawn(camera::Camera2d{}, earlier, camera::RenderTarget::none({256, 128})).id();
    const auto bounds = camera::Aabb::from_min_max(glm::vec3(-1), glm::vec3(3));
    const auto routed = src.spawn(extract::SyncToWorld{dst.id()}, bounds).id();
    const auto other  = src.spawn(bounds).id();
    main.update();
    frame();
    ASSERT_TRUE(peer(a));
    ASSERT_TRUE(peer(b));
    ASSERT_TRUE(peer(routed));
    const auto id = *peer(a);
    EXPECT_FALSE(peer(other));
    ASSERT_TRUE(src.entity(a).contains<camera::Exposure>());
    EXPECT_TRUE(dst.entity(id).contains<camera::Camera3d>());
    EXPECT_TRUE(dst.entity(*peer(b)).contains<camera::Camera2d>());
    EXPECT_EQ(read<ExtractedView>(id).viewport, glm::uvec4(0, 0, 256, 128));
    EXPECT_EQ(read<ExtractedView>(id).clip_from_view,
              src.entity(a).get<camera::Projection>()->get().get_clip_from_view());
    EXPECT_EQ(read<camera::Frustum>(id).planes, src.entity(a).get<camera::Frustum>()->get().planes);
    EXPECT_EQ(read<render::view::Msaa>(id), render::view::Msaa::Sample4);
    EXPECT_EQ(read<render::camera::MipBias>(id).bias, 0.5f);
    EXPECT_EQ(read<render::camera::TemporalJitter>(id).offset, glm::vec2(1, -1));
    EXPECT_EQ(read<camera::MainPassResolutionOverride>(id).size, glm::uvec2(64, 32));
    EXPECT_EQ(read<camera::Aabb>(*peer(routed)).center, bounds.center);
    EXPECT_TRUE(members(id).value().contains(*peer(routed)));
    ASSERT_EQ(dst.resource<render::camera::SortedCameras>().cameras.size(), 2u);
    EXPECT_EQ(dst.resource<render::camera::SortedCameras>().cameras.front(), *peer(b));
    EXPECT_EQ(read<ExtractedCamera>(id).sorted_camera_index_for_target, 1u);
    src.entity_mut(a)
        .remove<render::camera::MipBias, render::camera::TemporalJitter, camera::MainPassResolutionOverride>();
    src.entity_mut(routed).remove<camera::Aabb>();
    frame();
    EXPECT_FALSE(dst.entity(id).contains<render::camera::MipBias>());
    EXPECT_FALSE(dst.entity(id).contains<render::camera::TemporalJitter>());
    EXPECT_FALSE(dst.entity(id).contains<camera::MainPassResolutionOverride>());
    EXPECT_FALSE(dst.entity(*peer(routed)).contains<camera::Aabb>());
    EXPECT_TRUE(members(id).value().contains(*peer(routed)));

    // Cameras can share a target and still have independent HDR and SDR indices.
    const auto earlier_peer = *peer(b);
    src.entity_mut(a).insert(render::view::Hdr{});
    frame();
    EXPECT_EQ(read<ExtractedCamera>(id).sorted_camera_index_for_target, 0u);
    EXPECT_EQ(read<ExtractedCamera>(earlier_peer).sorted_camera_index_for_target, 0u);

    src.entity_mut(a).remove<render::view::Hdr>();
    src.entity_mut(a).get_mut<camera::Camera>().value()->order = -3;
    frame();
    EXPECT_EQ(dst.resource<render::camera::SortedCameras>().cameras, (std::vector<Entity>{id, earlier_peer}));
    EXPECT_EQ(read<ExtractedCamera>(id).sorted_camera_index_for_target, 0u);
    EXPECT_EQ(read<ExtractedCamera>(earlier_peer).sorted_camera_index_for_target, 1u);
}

TEST(CameraRenderPlugin, deferred_extraction_is_published_before_gather_and_bake) {
    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto main = app::App::create();
    main.add_events<window::WindowClosed>();
    main.add_plugins(time::TimePlugin{}, assets::AssetPlugin{});
    try {
        main.add_plugins(render::RenderPlugin{});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& target = main.sub_app_mut(render::Render);
    camera::Camera c;
    c.computed.target_info = camera::RenderTargetInfo{{320, 200}};
    const auto source      = main.world_mut().spawn(c, transform::GlobalTransform{}).id();
    const auto actor       = target.world_mut().spawn().id();
    std::vector<Entity> baked;
    target.add_systems(render::Render, into([&](Query<Item<extract::SourceEntity, const ExtractedCamera&,
                                                           const ExtractedView&, render::ViewEntities>> views) {
                                           for (auto&& [origin, camera, view, members] : views.iter())
                                               if (members.contains(actor)) baked.push_back(origin.id());
                                       }).in_set(render::RenderSystems::Queue));
    main.update();
    target.extract(main);
    EXPECT_TRUE(target.schedules().schedule_mut(extract::ExtractSchedule).needs_apply_deferred());
    target.update();
    EXPECT_FALSE(target.schedules().schedule_mut(extract::ExtractSchedule).needs_apply_deferred());
    EXPECT_EQ(baked, (std::vector<Entity>{source}));
}
TEST(CameraRenderPlugin, automatically_drives_each_routed_camera_in_order_with_prepared_uniforms) {
    namespace graph = render::graph;
    using render::camera::CameraNode;
    using render::camera::CameraRenderGraph;
    using render::view::ViewUniformOffset;
    using render::view::ViewUniforms;
    enum class Scene { Main, Overlay, Missing, Empty, Throwing };
    struct Visit {
        Scene graph;
        Entity entity;
        std::uint32_t uniform_offset;
    };
    struct Output final : graph::Node {
        Scene label;
        std::vector<Visit>& visits;

        Output(Scene label, std::vector<Visit>& visits) : label(label), visits(visits) {}

        STDEXEC::task<std::expected<void, graph::RunError>> run(
            graph::GraphContext&, graph::RenderContext&, const World& world, std::optional<Entity> view) const override {
            if (label == Scene::Throwing) throw std::runtime_error("camera output failed");
            if (label == Scene::Empty) {
                // A fallback from the empty route would run before the later cameras.
                EXPECT_EQ(visits.size(), 3u);
                co_return std::expected<void, graph::RunError>{};
            }
            if (!view) co_return std::unexpected(graph::RunError{graph::NodeRunError::MissingView{}});
            auto offset = world.entity(*view).get<ViewUniformOffset>();
            EXPECT_TRUE(offset);
            EXPECT_TRUE(world.resource<ViewUniforms>().buffer);
            if (offset) visits.push_back({label, *view, offset->get().offset});
            co_return std::expected<void, graph::RunError>{};
        }
    };

    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto main = app::App::create();
    main.add_plugins(time::TimePlugin{}, assets::AssetPlugin{});
    try {
        main.add_plugins(render::RenderPlugin{});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& target = main.sub_app_mut(render::Render);
    auto& root = target.world_mut().resource_mut<graph::FrameGraph>();
    std::vector<Visit> visits;
    for (auto label : {Scene::Main, Scene::Overlay, Scene::Throwing}) {
        auto child = root.add_sub_graph(label);
        ASSERT_TRUE(child);
        ASSERT_TRUE(child->get().add_node<Output>(CameraNode::Output, label, visits));
    }
    ASSERT_TRUE(root.add_sub_graph(Scene::Empty));
    ASSERT_TRUE(root.add_node<Output>(CameraNode::Output, Scene::Empty, visits));
    ASSERT_TRUE(root.add_edge(CameraNode::Driver, CameraNode::Output));
    unsigned cleanups = 0;
    target.add_systems(render::Render, into([&] { ++cleanups; }).in_set(render::RenderSystems::Cleanup));

    auto& source = main.world_mut();
    auto spawn = [&](std::ptrdiff_t order, std::optional<Scene> route) {
        camera::Camera camera;
        camera.order = order;
        camera.computed.target_info = camera::RenderTargetInfo{{320, 240}};
        auto row = source.spawn(camera, transform::GlobalTransform{});
        if (route) row.insert(CameraRenderGraph{*route});
        return row.id();
    };
    const auto last = spawn(4, Scene::Main);
    spawn(1, std::nullopt);
    const auto first = spawn(0, Scene::Main);
    spawn(2, Scene::Missing);
    spawn(2, Scene::Empty);
    const auto middle = spawn(3, Scene::Overlay);

    main.update();
    target.extract(main);
    ASSERT_TRUE(target.run_schedule(render::Render));
    ASSERT_EQ(visits.size(), 3u);

    auto peers = source.query<extract::TargetEntity>();
    auto peer = [&](Entity entity) { return peers.get(source, entity).value().id(); };
    EXPECT_EQ(visits[0].entity, peer(first));
    EXPECT_EQ(visits[1].entity, peer(middle));
    EXPECT_EQ(visits[2].entity, peer(last));
    EXPECT_EQ(visits[0].graph, Scene::Main);
    EXPECT_EQ(visits[1].graph, Scene::Overlay);
    EXPECT_EQ(visits[2].graph, Scene::Main);
    const auto& world = target.world();
    const auto alignment = world.resource<wgpu::Limits>().minUniformBufferOffsetAlignment;
    EXPECT_NE(visits[0].uniform_offset, visits[2].uniform_offset);
    for (auto visit : visits) {
        EXPECT_EQ(visit.uniform_offset % alignment, 0u);
        const auto offset = world.entity(visit.entity).get<ViewUniformOffset>();
        ASSERT_TRUE(offset);
        EXPECT_EQ(offset->get().offset, visit.uniform_offset);
    }

    ASSERT_EQ(cleanups, 1u);
    // Prepare overwrites the previous value without a remove/reinsert cycle.
    constexpr auto stale_offset = std::uint32_t{1};
    target.world_mut().entity_mut(peer(first)).insert(ViewUniformOffset{stale_offset});
    source.entity_mut(middle).insert(CameraRenderGraph{Scene::Throwing});
    visits.clear();
    main.update();
    target.extract(main);
    ASSERT_NO_THROW(target.update());
    EXPECT_EQ(cleanups, 2u);
    ASSERT_EQ(visits.size(), 1u);
    EXPECT_EQ(visits.front().entity, peer(first));
    EXPECT_NE(visits.front().uniform_offset, stale_offset);
    const auto offset = world.entity(peer(first)).get<ViewUniformOffset>();
    ASSERT_TRUE(offset);
    EXPECT_EQ(offset->get().offset, visits.front().uniform_offset);

    source.entity_mut(middle).insert(CameraRenderGraph{Scene::Overlay});
    visits.clear();
    main.update();
    target.extract(main);
    ASSERT_NO_THROW(target.update());
    EXPECT_EQ(cleanups, 3u);
    EXPECT_EQ(visits.size(), 3u);
}

TEST(CameraRenderPlugin, top_level_consumer_reuses_camera_output_and_discards_only_failed_recordings) {
    namespace graph = render::graph;
    using render::camera::CameraNode;
    using Result = std::expected<void, graph::RunError>;
    enum class Scene { Main };
    enum class Frame { Consume, Independent };

    struct Produce final : graph::Node {
        const wgpu::Buffer& seed;
        const wgpu::Buffer& readback;
        unsigned& runs;

        Produce(const wgpu::Buffer& seed, const wgpu::Buffer& readback, unsigned& runs)
            : seed(seed), readback(readback), runs(runs) {}

        STDEXEC::task<Result> run(graph::GraphContext& ctx, graph::RenderContext& render, const World& world,
                                 std::optional<Entity> view) const override {
            if (!view) co_return std::unexpected(graph::RunError{graph::NodeRunError::MissingView{}});
            ++runs;
            const auto scratch = world.resource<wgpu::Device>().createBuffer(
                wgpu::BufferDescriptor{}.setSize(4).setUsage(wgpu::BufferUsage::eCopySrc | wgpu::BufferUsage::eCopyDst));
            const auto& encoder = render.command_encoder();
            encoder.copyBufferToBuffer(seed, 0, scratch, 0, 4);
            encoder.copyBufferToBuffer(scratch, 0, readback, 0, 4);
            co_return ctx.set_slot("scratch", {scratch});
        }
    };
    struct Consume final : graph::Node {
        const wgpu::Buffer& readback;
        const unsigned& camera_runs;
        const bool& fail;
        unsigned& rejected;

        Consume(const wgpu::Buffer& readback, const unsigned& camera_runs, const bool& fail, unsigned& rejected)
            : readback(readback), camera_runs(camera_runs), fail(fail), rejected(rejected) {}

        STDEXEC::task<Result> run(graph::GraphContext& ctx, graph::RenderContext& render, const World& world,
                                 std::optional<Entity>) const override {
            EXPECT_EQ(camera_runs, 1u);  // The Driver edge must run before this node starts.
            const auto& views = world.resource<render::camera::SortedCameras>().cameras;
            if (views.empty()) co_return std::unexpected(graph::RunError{graph::NodeRunError::MissingView{}});
            const auto camera = ctx.subgraph(Scene::Main, views.front());
            auto output = co_await camera.get_slot(CameraNode::Output, "scratch");
            if (!output) co_return std::unexpected(std::move(output.error()));
            const auto& scratch = std::get<wgpu::Buffer>(output->data);
            render.command_encoder().copyBufferToBuffer(scratch, 0, readback, 4, 4);
            // Even a cached graph request ends the current recording section.
            if (auto done = co_await camera.run_node(CameraNode::Output); !done) co_return std::move(done);
            render.command_encoder().copyBufferToBuffer(scratch, 0, readback, 8, 4);
            if (fail) {
                ++rejected;
                co_return std::unexpected(graph::RunError{graph::NodeRunError::Custom{
                    std::make_error_code(std::errc::operation_canceled), "discard recorded work"}});
            }
            co_return Result{};
        }
    };
    struct CopyIndependent final : graph::Node {
        const wgpu::Buffer& seed;
        const wgpu::Buffer& readback;
        unsigned& runs;

        CopyIndependent(const wgpu::Buffer& seed, const wgpu::Buffer& readback, unsigned& runs)
            : seed(seed), readback(readback), runs(runs) {}

        STDEXEC::task<Result> run(graph::GraphContext&, graph::RenderContext& render, const World&,
                                 std::optional<Entity>) const override {
            ++runs;
            render.command_encoder().copyBufferToBuffer(seed, 0, readback, 12, 4);
            co_return Result{};
        }
    };

    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto main = app::App::create();
    main.add_plugins(time::TimePlugin{}, assets::AssetPlugin{});
    try {
        main.add_plugins(render::RenderPlugin{});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& target = main.sub_app_mut(render::Render);
    const auto& device = target.world().resource<wgpu::Device>();
    const auto seed = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(4).setUsage(wgpu::BufferUsage::eCopySrc | wgpu::BufferUsage::eCopyDst));
    const auto readback = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(16).setUsage(wgpu::BufferUsage::eMapRead | wgpu::BufferUsage::eCopyDst));
    const std::uint32_t value = 73;
    const std::uint32_t sentinel = 19;
    const auto& queue = target.world().resource<wgpu::Queue>();

    unsigned camera_runs = 0;
    unsigned independent_runs = 0;
    unsigned rejected = 0;
    bool fail = false;
    auto& parent = target.world_mut().resource_mut<graph::FrameGraph>();
    auto scene = parent.add_sub_graph(Scene::Main);
    ASSERT_TRUE(scene);
    ASSERT_TRUE(scene->get().add_node<Produce>(CameraNode::Output, seed, readback, camera_runs));
    ASSERT_TRUE(parent.add_node<Consume>(Frame::Consume, readback, camera_runs, fail, rejected));
    ASSERT_TRUE(parent.add_node<CopyIndependent>(Frame::Independent, seed, readback, independent_runs));
    ASSERT_TRUE(parent.add_edge(CameraNode::Driver, Frame::Consume));

    camera::Camera camera;
    camera.computed.target_info = camera::RenderTargetInfo{{32, 32}};
    main.world_mut().spawn(camera, transform::GlobalTransform{}, render::camera::CameraRenderGraph{Scene::Main});
    // Establish a baseline, reject only the consumer's two writes, then recover.
    for (unsigned frame = 0; frame < 3; ++frame) {
        const auto input = frame == 0 ? sentinel : value;
        fail = frame == 1;
        queue.writeBuffer(seed, 0, &input, sizeof(input));
        camera_runs = 0;
        independent_runs = 0;
        main.update();
        target.extract(main);
        ASSERT_TRUE(target.run_schedule(render::Render));
        EXPECT_EQ(camera_runs, 1u);
        EXPECT_EQ(independent_runs, 1u);

        std::optional<wgpu::MapAsyncStatus> mapped;
        std::array<std::uint32_t, 4> actual{};
        readback.mapAsync(wgpu::MapMode::eRead, 0, sizeof(actual),
                          wgpu::BufferMapCallbackInfo{}
                              .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                              .setCallback([&](wgpu::MapAsyncStatus status, wgpu::StringView) { mapped = status; }));
        device.poll(true);
        ASSERT_EQ(mapped, wgpu::MapAsyncStatus::eSuccess);
        std::memcpy(actual.data(), readback.getConstMappedRange(0, sizeof(actual)), sizeof(actual));
        readback.unmap();
        const auto consumed = fail ? sentinel : input;
        EXPECT_EQ(actual, (std::array{input, consumed, consumed, input})) << "frame " << frame;
    }
    EXPECT_EQ(rejected, 1u);
}

TEST(FrameGraphRecording, parallel_recording_consumes_gpu_slots_in_submission_order) {
    namespace graph = render::graph;
    enum class Pass { Initialize, Clear, Copy, Readback };
    using Result = std::expected<void, graph::RunError>;
    struct RecordingGate {
        std::mutex mutex;
        std::condition_variable ready;
        unsigned arrived = 0;
        std::atomic<unsigned> initialize_calls{0};

        bool meet() {
            std::unique_lock lock(mutex);
            if (++arrived == 2) ready.notify_all();
            return ready.wait_for(lock, std::chrono::seconds(3), [&] { return arrived == 2; });
        }
    } gate;
    struct Record final : graph::Node {
        Pass operation;
        const wgpu::Buffer& source;
        const wgpu::Buffer& seed;
        const wgpu::Texture& texture;
        const wgpu::Buffer& readback;
        RecordingGate& gate;

        Record(Pass operation, const wgpu::Buffer& source, const wgpu::Buffer& seed, const wgpu::Texture& texture,
               const wgpu::Buffer& readback, RecordingGate& gate)
            : operation(operation), source(source), seed(seed), texture(texture), readback(readback), gate(gate) {}

        STDEXEC::task<Result> run(graph::GraphContext& ctx, graph::RenderContext& render, const World& world,
                                 std::optional<Entity>) const override {
            if (operation == Pass::Readback) {
                render.command_encoder().copyBufferToBuffer(source, 0, seed, 0, 12);
                auto [clear, copy] = co_await STDEXEC::when_all(ctx.run_node(Pass::Clear), ctx.run_node(Pass::Copy));
                if (!clear) co_return std::move(clear);
                if (!copy) co_return std::move(copy);
                auto input = co_await ctx.get_slot(Pass::Initialize, "scratch");
                if (!input) co_return std::unexpected(std::move(input).error());
                const auto& encoder = render.command_encoder();
                encoder.copyBufferToBuffer(std::get<wgpu::Buffer>(input->data), 0, readback, 0, 12);
                encoder.copyTextureToBuffer(
                    wgpu::TexelCopyTextureInfo{}.setTexture(texture),
                    wgpu::TexelCopyBufferInfo{}.setBuffer(readback).setLayout(
                        wgpu::TexelCopyBufferLayout{}.setOffset(12).setBytesPerRow(256).setRowsPerImage(1)),
                    {1, 1, 1});
            } else if (operation == Pass::Initialize) {
                ++gate.initialize_calls;
                auto scratch = world.resource<wgpu::Device>().createBuffer(
                    wgpu::BufferDescriptor{}.setSize(12).setUsage(wgpu::BufferUsage::eCopySrc |
                                                                 wgpu::BufferUsage::eCopyDst));
                render.command_encoder().copyBufferToBuffer(seed, 0, scratch, 0, 12);
                if (auto result = ctx.set_slot("scratch", {std::move(scratch)}); !result) co_return result;
                co_return ctx.set_slot("color", {texture.createView()});
            } else {
                auto input = co_await ctx.get_slot(Pass::Initialize, "scratch");
                if (!input) co_return std::unexpected(std::move(input).error());
                std::expected<graph::SlotValue, graph::RunError> color;
                if (operation == Pass::Clear) {
                    color = co_await ctx.get_slot(Pass::Initialize, "color");
                    if (!color) co_return std::unexpected(std::move(color).error());
                }
                const auto& buffer = std::get<wgpu::Buffer>(input->data);
                const auto& encoder = render.command_encoder();
                EXPECT_EQ(&encoder, &render.command_encoder());
                auto pass = encoder.beginComputePass();
                if (!gate.meet()) {
                    pass.end();
                    throw std::runtime_error("both branches must be able to record at once");
                }
                pass.end();
                if (operation == Pass::Clear) {
                    encoder.clearBuffer(buffer, 4, 4);
                    const auto attachment = wgpu::RenderPassColorAttachment{}
                                                .setView(std::get<wgpu::TextureView>(color->data))
                                                .setDepthSlice(~0u)
                                                .setLoadOp(wgpu::LoadOp::eClear)
                                                .setStoreOp(wgpu::StoreOp::eStore)
                                                .setClearValue({0.0, 1.0, 0.0, 1.0});
                    encoder.beginRenderPass(
                        wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&attachment, 1})).end();
                } else {
                    encoder.copyBufferToBuffer(source, 0, buffer, 8, 4);
                }
            }
            co_return Result{};
        }
    };

    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto main = app::App::create();
    main.add_plugins(time::TimePlugin{}, assets::AssetPlugin{});
    try {
        main.add_plugins(render::RenderPlugin{});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    const auto& world = main.sub_app(render::Render).world();
    const auto& device = world.resource<wgpu::Device>();
    const auto& queue = world.resource<wgpu::Queue>();
    const auto copy_desc =
        wgpu::BufferDescriptor{}.setSize(12).setUsage(wgpu::BufferUsage::eCopySrc | wgpu::BufferUsage::eCopyDst);
    const auto source = device.createBuffer(copy_desc);
    const auto seed = device.createBuffer(copy_desc);
    const auto texture = device.createTexture(
        wgpu::TextureDescriptor{}.setSize({1, 1, 1}).setFormat(wgpu::TextureFormat::eRGBA8Unorm).setUsage(
            wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc));
    const auto readback = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(16).setUsage(wgpu::BufferUsage::eMapRead | wgpu::BufferUsage::eCopyDst));
    const std::array<std::uint32_t, 3> input{7, 9, 13};
    queue.writeBuffer(source, 0, input.data(), sizeof(input));

    graph::FrameGraph root;
    for (auto operation : {Pass::Initialize, Pass::Clear, Pass::Copy, Pass::Readback})
        ASSERT_TRUE(root.add_node<Record>(operation, operation, source, seed, texture, readback, gate));
    graph::RunnerContext runner(root, world);
    ASSERT_TRUE(runner.run_node(Pass::Readback));
    EXPECT_EQ(gate.initialize_calls.load(), 1u);
    auto commands = runner.finish_commands();
    ASSERT_EQ(commands.size(), 5u);
    ASSERT_TRUE(runner.run_node(Pass::Initialize));
    EXPECT_TRUE(runner.finish_commands().empty());
    queue.submit(commands);

    std::array<std::uint32_t, 4> actual{};
    std::optional<wgpu::MapAsyncStatus> status;
    readback.mapAsync(wgpu::MapMode::eRead, 0, sizeof(actual),
                      wgpu::BufferMapCallbackInfo{}
                          .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                          .setCallback([&](wgpu::MapAsyncStatus result, wgpu::StringView) {
                              if (result == wgpu::MapAsyncStatus::eSuccess) {
                                   std::memcpy(actual.data(), readback.getConstMappedRange(0, sizeof(actual)),
                                               sizeof(actual));
                                  readback.unmap();
                              }
                              status = result;
                          }));
    device.poll(wgpu::Bool{true});
    ASSERT_EQ(status, wgpu::MapAsyncStatus::eSuccess);
    EXPECT_EQ(actual, (std::array<std::uint32_t, 4>{7, 0, 7, 0xff00ff00}));
}

TEST(CameraRenderPlugin, real_manual_and_image_targets_share_resolve_swap_resize_and_withdraw) {
    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto main = app::App::create();
    main.add_plugins(time::TimePlugin{}, assets::AssetPlugin{}, transform::TransformPlugin{}, camera::CameraPlugin{});
    auto& source = main.world_mut();
    source.init_resource<assets::Assets<mesh::Mesh>>();
    try {
        main.add_plugins(render::RenderPlugin{});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app         = main.sub_app_mut(render::Render);
    auto& world       = app.world_mut();
    const auto device = world.resource<wgpu::Device>();
    const auto& queue = world.resource<wgpu::Queue>();
    const auto make   = [&](uint32_t width) {
        return device.createTexture(wgpu::TextureDescriptor{}
                                        .setSize({width, 24, 1})
                                        .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                        .setUsage(wgpu::TextureUsage::eRenderAttachment));
    };
    camera::ManualTextureViewHandle handle{3};
    const auto set_manual = [&](uint32_t width) {
        source.resource_mut<render::texture::ManualTextureViews>()[handle] = {
            make(width).createView(), {width, 24}, wgpu::TextureFormat::eRGBA8Unorm};
    };
    set_manual(48);
    auto spec = camera::RenderTarget::from_manual_texture_view(handle);
    camera::Camera upper;
    upper.order     = 1;
    upper.viewport  = camera::Viewport{{1, 1}, {12, 12}};
    camera::Camera lower;
    lower.clear_color = camera::ClearColorConfig::None{};
    const auto a    = source.spawn(camera::Camera2d{}, spec, lower).id();
    const auto b    = source.spawn(camera::Camera2d{}, spec, upper).id();
    const auto peer = [&](Entity id) {
        return source.query<extract::TargetEntity>().query(source).get(id).value().id();
    };
    const auto frame = [&] {
        main.update();
        app.extract(main);
        app.update();
    };
    using T           = render::view::ViewTarget;
    const auto target = [&](Entity id) -> const T& { return world.entity(peer(id)).get<T>().value().get(); };
    frame();
    ASSERT_TRUE(world.entity(peer(a)).contains<T>());
    ASSERT_TRUE(world.entity(peer(b)).contains<T>());
    auto old = target(a).main_texture();
    EXPECT_EQ(old.raw(), target(b).main_texture().raw());
    EXPECT_EQ(old.getWidth(), 48u);
    EXPECT_EQ(target(b).color_attachment_sample_count(), 4u);
    EXPECT_EQ(old.getSampleCount(), 1u);
    auto lower_attachment = target(a).get_color_attachment();
    auto main_attachment  = target(b).get_color_attachment();
    EXPECT_EQ(lower_attachment.loadOp, wgpu::LoadOp::eLoad);
    EXPECT_EQ(main_attachment.loadOp, wgpu::LoadOp::eClear);
    EXPECT_EQ(lower_attachment.view.raw(), main_attachment.view.raw());
    EXPECT_EQ(main_attachment.resolveTarget.raw(), target(a).main_texture_view().raw());
    EXPECT_NE(main_attachment.view.raw(), main_attachment.resolveTarget.raw());
    auto output          = target(a).output().color_attachment(glm::vec4(0, 1, 0, 1));
    EXPECT_EQ(output.loadOp, wgpu::LoadOp::eClear);
    EXPECT_EQ(target(b).output().color_attachment(glm::vec4(1)).loadOp, wgpu::LoadOp::eLoad);
    auto encoder = device.createCommandEncoder();
    encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&main_attachment, 1})).end();
    encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&output, 1})).end();
    queue.submit(encoder.finish());
    auto swap = target(b).post_process_write();
    EXPECT_EQ(swap.source.texture.raw(), old.raw());
    EXPECT_EQ(swap.destination.texture.raw(), target(a).main_texture().raw());
    EXPECT_EQ(swap.destination.default_view.raw(), target(b).main_texture_view().raw());
    EXPECT_EQ(target(b).get_unsampled_color_attachment().loadOp, wgpu::LoadOp::eLoad);
    frame();
    EXPECT_EQ(target(a).main_texture().raw(), old.raw());
    EXPECT_FALSE(target(b).output().was_written());
    EXPECT_EQ(target(a).output().color_attachment(std::nullopt).loadOp, wgpu::LoadOp::eLoad);
    EXPECT_TRUE(target(b).output().was_written());
    EXPECT_EQ(target(b).output().color_attachment(glm::vec4(1)).loadOp, wgpu::LoadOp::eLoad);
    EXPECT_EQ(target(a).get_color_attachment().loadOp, wgpu::LoadOp::eLoad);
    EXPECT_EQ(target(b).get_color_attachment().loadOp, wgpu::LoadOp::eClear);
    set_manual(64);
    frame();
    EXPECT_EQ(target(a).main_texture().getWidth(), 64u);
    EXPECT_NE(target(a).main_texture().raw(), old.raw());

    auto resized_msaa = target(a).get_color_attachment().view;
    auto resized      = target(a).post_process_write();
    const camera::ManualTextureViewHandle other{4};
    auto& manual = source.resource_mut<render::texture::ManualTextureViews>();
    manual[other] = {make(64).createView(), {64, 24}, wgpu::TextureFormat::eRGBA8Unorm};
    source.entity_mut(b).insert(camera::RenderTarget::from_manual_texture_view(other));
    frame();
    const auto attachment_a = target(a).get_color_attachment();
    const auto attachment_b = target(b).get_color_attachment();
    EXPECT_NE(attachment_a.view.raw(), attachment_b.view.raw());
    EXPECT_NE(attachment_a.resolveTarget.raw(), attachment_b.resolveTarget.raw());
    EXPECT_NE(target(a).output().view().raw(), target(b).output().view().raw());
    EXPECT_NE(target(a).post_process_write().destination.texture.raw(),
              target(b).post_process_write().destination.texture.raw());

    source.resource_mut<render::texture::ManualTextureViews>().erase(handle);
    frame();
    EXPECT_FALSE(world.entity(peer(a)).contains<T>());
    ASSERT_TRUE(world.entity(peer(b)).contains<T>());
    EXPECT_EQ(target(b).main_texture().raw(), resized.source.texture.raw());
    EXPECT_EQ(target(b).get_color_attachment().view.raw(), resized_msaa.raw());
    EXPECT_EQ(target(b).post_process_write().destination.texture.raw(), resized.destination.texture.raw());

    auto image = make(32);
    source.entity_mut(b).insert(camera::RenderTarget::from_texture(image), render::view::Msaa::Off,
                                render::view::Hdr{});
    frame();
    EXPECT_FALSE(world.entity(peer(a)).contains<T>());
    ASSERT_TRUE(world.entity(peer(b)).contains<T>());
    EXPECT_TRUE(target(b).is_hdr());
    EXPECT_EQ(target(b).main_texture().getWidth(), 32u);
    EXPECT_EQ(target(b).color_attachment_sample_count(), 1u);
    EXPECT_EQ(target(b).output().format(), image.getFormat());

    // Losing only one required input must also withdraw the old target.
    world.entity_mut(peer(b)).remove<ExtractedView>();
    ASSERT_TRUE(app.run_schedule(render::Render));
    EXPECT_TRUE(world.entity(peer(b)).contains<ExtractedCamera>());
    EXPECT_FALSE(world.entity(peer(b)).contains<T>());
    frame();
    ASSERT_TRUE(world.entity(peer(b)).contains<T>());

    source.entity_mut(b).get_mut<camera::Camera>().value()->is_active = false;
    frame();
    EXPECT_FALSE(world.entity(peer(b)).contains<T>());
}
TEST(CameraRenderPlugin, cameras_composite_into_the_same_window_target_in_order) {
    namespace graph = render::graph;
    using render::camera::CameraNode;
    using render::view::OutputColorAttachment;
    using render::view::ViewTargetAttachments;
    enum class Scene { Window };
    enum class Pass { ReadPixels };

    constexpr std::uint32_t width = 8, height = 6, row_pitch = 256;
    struct ReadPixels final : graph::Node {
        wgpu::Texture source;
        wgpu::Buffer destination;

        ReadPixels(wgpu::Texture source, wgpu::Buffer destination)
            : source(std::move(source)), destination(std::move(destination)) {}

        STDEXEC::task<std::expected<void, graph::RunError>> run(graph::GraphContext&,
                                                                graph::RenderContext& ctx,
                                                                const World&,
                                                                std::optional<Entity>) const override {
            ctx.command_encoder().copyTextureToBuffer(
                wgpu::TexelCopyTextureInfo{}.setTexture(source),
                wgpu::TexelCopyBufferInfo{}
                    .setBuffer(destination)
                    .setLayout(wgpu::TexelCopyBufferLayout{}.setBytesPerRow(row_pitch).setRowsPerImage(height)),
                {width, height, 1});
            co_return std::expected<void, graph::RunError>{};
        }
    };

    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto main = app::App::create();
    main.add_plugins(time::TimePlugin{}, assets::AssetPlugin{}, transform::TransformPlugin{}, camera::CameraPlugin{});
    main.world_mut().init_resource<assets::Assets<mesh::Mesh>>();
    try {
        main.add_plugins(render::RenderPlugin{.synchronous_pipeline_compilation = true});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }

    auto& source = main.world_mut();
    window::Window logical_window;
    logical_window.physical_size = {width, height};
    const auto window_id = source.spawn(logical_window, window::PrimaryWindow{}).id();
    const render::camera::CameraRenderGraph route{Scene::Window};
    camera::Camera base;
    base.clear_color = color::Color::linear_rgba(0, 0, 1, 1);
    camera::Camera inset;
    inset.order       = 1;
    inset.viewport    = camera::Viewport{{2, 1}, {3, 2}};
    inset.clear_color = color::Color::linear_rgba(1, 0, 0, 1);
    // Spawn the overlay first so spawn order cannot account for the result.
    const auto overlay = source.spawn(camera::Camera2d{}, inset, route, render::view::Msaa::Off).id();
    source.spawn(camera::Camera2d{}, base, route, render::view::Msaa::Off);
    camera_windows::install_clear_color_graph(main, Scene::Window);

    auto& target          = main.sub_app_mut(render::Render);
    const auto& device    = target.world().resource<wgpu::Device>();
    constexpr auto format = wgpu::TextureFormat::eRGBA8Unorm;
    const auto texture =
        device.createTexture(wgpu::TextureDescriptor{}
                                 .setSize({width, height, 1})
                                 .setFormat(format)
                                 .setUsage(wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc));
    const auto output   = texture.createView();
    const auto readback = device.createBuffer(wgpu::BufferDescriptor{}
                                                  .setSize(row_pitch * height)
                                                  .setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));

    // Redirect the logical window output to a copyable attachment. This tests
    // composition with the example's actual graph without reading a swapchain image.
    const auto id = camera::NormalizedRenderTarget{window::NormalizedWindowRef{window_id}}.identity();
    target.add_systems(render::Render, into([=](ResMut<ViewTargetAttachments> outputs) {
                                           outputs->attachments.insert_or_assign(id,
                                                                                 OutputColorAttachment{output, format});
                                       }).in_set(render::RenderSystems::Create));
    auto& root = target.world_mut().resource_mut<graph::FrameGraph>();
    ASSERT_TRUE(root.add_node<ReadPixels>(Pass::ReadPixels, texture, readback));
    ASSERT_TRUE(root.add_edge(CameraNode::Driver, Pass::ReadPixels));

    using Pixel = std::array<std::uint8_t, 4>;
    for (const bool overlay_on_top : {true, false}) {
        if (!overlay_on_top) source.entity_mut(overlay).get_mut<camera::Camera>()->get_mut().order = -1;

        main.update();
        target.extract(main);
        ASSERT_TRUE(target.run_schedule(render::Render));

        std::optional<wgpu::MapAsyncStatus> status;
        readback.mapAsync(wgpu::MapMode::eRead, 0, row_pitch * height,
                          wgpu::BufferMapCallbackInfo{}
                              .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                              .setCallback([&](wgpu::MapAsyncStatus value, wgpu::StringView) { status = value; }));
        device.poll(true);
        ASSERT_EQ(status, wgpu::MapAsyncStatus::eSuccess);
        const auto* bytes = static_cast<const std::uint8_t*>(readback.getConstMappedRange(0, row_pitch * height));
        ASSERT_NE(bytes, nullptr);
        for (std::uint32_t y = 0; y < height; ++y) {
            for (std::uint32_t x = 0; x < width; ++x) {
                Pixel pixel;
                std::memcpy(pixel.data(), bytes + y * row_pitch + x * pixel.size(), pixel.size());
                const bool in_overlay = overlay_on_top && x >= 2 && x < 5 && y >= 1 && y < 3;
                const auto expected   = in_overlay ? Pixel{255, 0, 0, 255} : Pixel{0, 0, 255, 255};
                EXPECT_EQ(pixel, expected) << "pixel (" << x << ", " << y << "), overlay on top: " << overlay_on_top;
            }
        }
        readback.unmap();
    }
}

// A real SDL video driver is required. Enable explicitly on a window-capable test host.
TEST(CameraRenderPlugin, hidden_sdl_window_redirects_resizes_and_presents_native_output) {
    if (!std::getenv("EPIX_TEST_SDL_PRESENT")) GTEST_SKIP() << "Set EPIX_TEST_SDL_PRESENT=1 on a desktop";
    namespace graph = render::graph;
    enum class Scene { Window };
    struct ClearOutput final : graph::Node {
        const bool& reject;

        explicit ClearOutput(const bool& reject) : reject(reject) {}

        STDEXEC::task<std::expected<void, graph::RunError>> run(
            graph::GraphContext&, graph::RenderContext& ctx, const World& world, std::optional<Entity> view) const override {
            if (!view) co_return std::unexpected(graph::RunError{graph::NodeRunError::MissingView{}});
            if (const auto target = world.entity(*view).get<render::view::ViewTarget>()) {
                const auto color = target->get().output().color_attachment(glm::vec4(0, 1, 0, 1));
                ctx.command_encoder()
                    .beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&color, 1}))
                    .end();
                if (reject) {
                    co_return std::unexpected(graph::RunError{graph::NodeRunError::Custom{
                        std::make_error_code(std::errc::operation_canceled), "discard window output"}});
                }
            }
            co_return std::expected<void, graph::RunError>{};
        }
    };
    std::atomic_uint presented{0};
    std::atomic_bool checked_redirect{false};
    std::atomic_bool resized_presented{false};
    bool reject_output = false;
    bool checked_rejection = false;
    bool redirecting = false;
    glm::ivec2 redirected_extent{};
    auto main = app::App::create();
    window::Window win;
    win.visible = false;
    win.size    = {64, 48};
    win.title   = "F camera test";
    main.add_plugins(app::TaskPoolPlugin{}, window::WindowPlugin{.primary_window = win}, input::InputPlugin{},
                     time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{}, assets::AssetPlugin{},
                     transform::TransformPlugin{}, camera::CameraPlugin{});
    main.world_mut().init_resource<assets::Assets<mesh::Mesh>>();
    main.world_mut().init_resource<assets::Assets<image::Image>>();
    main.add_plugins(render::RenderPlugin{});
    main.world_mut().spawn(camera::Camera2d{}, render::camera::CameraRenderGraph{Scene::Window});
    auto& target = main.sub_app_mut(render::Render);
    auto& root = target.world_mut().resource_mut<graph::FrameGraph>();
    auto scene = root.add_sub_graph(Scene::Window);
    ASSERT_TRUE(scene);
    ASSERT_TRUE(scene->get().add_node<ClearOutput>(render::camera::CameraNode::Output, reject_output));
    target.add_systems(
        render::Render,
        into([&](Res<render::window::ExtractedWindows> windows, Res<wgpu::Device> device,
                 ResMut<render::view::ViewTargetAttachments> outputs) {
            reject_output = presented.load() == 1 && !checked_rejection;
            if (reject_output) return;
            if (presented.load() != 1 || checked_redirect.load()) return;
            ASSERT_TRUE(windows->primary);
            const auto& window = windows->windows.at(*windows->primary);
            ASSERT_TRUE(window.has_swapchain_texture());
            redirected_extent  = {window.physical_width, window.physical_height};
            const auto native_format = window.swapchain_texture.texture.getFormat();
            EXPECT_EQ(window.swapchain_texture_format, native_format);
            const auto format  = window.swapchain_texture_view_format;
            const auto texture = device->createTexture(wgpu::TextureDescriptor{}
                                                           .setSize({static_cast<uint32_t>(redirected_extent.x),
                                                                     static_cast<uint32_t>(redirected_extent.y), 1})
                                                           .setFormat(format)
                                                           .setUsage(wgpu::TextureUsage::eRenderAttachment));
            const auto id = camera::NormalizedRenderTarget{epix::window::NormalizedWindowRef{window.entity}}.identity();
            outputs->attachments.insert_or_assign(id,
                                                  render::view::OutputColorAttachment{texture.createView(), format});
            redirecting = true;
        }).in_set(render::RenderSystems::Create));
    target.add_systems(
        render::Render,
        into([&](Res<render::window::ExtractedWindows> windows, Query<const render::view::ViewTarget&> targets) {
            if (!windows->primary) return;
            const auto& window = windows->windows.at(*windows->primary);
            for (const auto& view : targets.iter()) {
                if (!view.output().was_written()) continue;
                if (reject_output) {
                    EXPECT_FALSE(window.has_swapchain_texture());
                    checked_rejection = true;
                } else if (redirecting) {
                    EXPECT_TRUE(window.has_swapchain_texture());
                    EXPECT_NE(window.swapchain_texture_view.raw(), view.output().view().raw());
                    checked_redirect.store(true);
                    redirecting = false;
                } else if (!window.needs_initial_present && !window.has_swapchain_texture()) {
                    ++presented;
                    if (checked_redirect.load() &&
                        glm::ivec2(window.physical_width, window.physical_height) != redirected_extent) {
                        EXPECT_EQ(view.main_texture().getWidth(), static_cast<unsigned>(window.physical_width));
                        EXPECT_EQ(view.main_texture().getHeight(), static_cast<unsigned>(window.physical_height));
                        resized_presented.store(true);
                    }
                }
            }
        }).after(render::RenderSystems::Cleanup));
    unsigned frames       = 0;
    bool requested_resize = false;
    main.add_systems(app::Update, into([&](Query<Mut<window::Window>, With<window::PrimaryWindow>> windows,
                                           EventWriter<app::AppExit> exit) {
                         if (!requested_resize && checked_redirect.load()) {
                             for (auto window : windows.iter()) {
                                 const auto [width, height] = window.get().size;
                                 window->size               = {width + 128, height + 96};
                             }
                             requested_resize = true;
                         }
                         if (++frames == 80 || resized_presented.load()) exit.write(app::AppExit{});
                     }));
    main.run();
    EXPECT_GE(presented.load(), 2u);
    EXPECT_TRUE(checked_rejection);
    EXPECT_TRUE(checked_redirect.load());
    EXPECT_TRUE(resized_presented.load());
}

enum class CameraResizeChange { Retarget, Deactivate };

class WindowResizeWithUnpresentedImage : public ::testing::TestWithParam<CameraResizeChange> {};

TEST_P(WindowResizeWithUnpresentedImage, reacquires_the_resized_surface_when_the_camera_leaves) {
    if (!std::getenv("EPIX_TEST_SDL_PRESENT")) GTEST_SKIP() << "Set EPIX_TEST_SDL_PRESENT=1 on a desktop";
    enum class Stage { HoldImage, RequestResize, WaitForResize, Verify, Done };
    std::atomic<Stage> stage{Stage::HoldImage};
    const bool retarget = GetParam() == CameraResizeChange::Retarget;

    auto main = app::App::create();
    window::Window win;
    win.visible = false;
    win.size    = {64, 48};
    win.title   = "F window resize test";
    auto old_extent = win.physical_size;
    main.add_plugins(app::TaskPoolPlugin{}, window::WindowPlugin{.primary_window = win}, input::InputPlugin{},
                     time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{}, assets::AssetPlugin{},
                     transform::TransformPlugin{}, camera::CameraPlugin{});
    auto& source = main.world_mut();
    source.init_resource<assets::Assets<mesh::Mesh>>();
    source.init_resource<assets::Assets<image::Image>>();
    main.add_plugins(render::RenderPlugin{});
    const auto other_window  = source.spawn(win).id();
    const auto source_camera = source.spawn(camera::Camera2d{}).id();
    auto& target = main.sub_app_mut(render::Render);
    using ViewTarget = render::view::ViewTarget;
    target.add_systems(
        render::Render,
        into([&](Res<render::window::ExtractedWindows> windows,
                 Query<Item<extract::SourceEntity, Opt<const ViewTarget&>>> peers) {
            const auto current = stage.load();
            if (current != Stage::HoldImage && current != Stage::Verify) return;
            if (!windows->primary) return;
            const auto& resized = windows->windows.at(*windows->primary);
            for (auto&& [mapping, view] : peers.iter()) {
                if (mapping.id() != source_camera) continue;
                if (current == Stage::HoldImage) {
                    // With no graph route, only the window's initial image is presented.
                    // Wait for the camera to hold the subsequent, unpresented attachment.
                    if (!resized.needs_initial_present && resized.has_swapchain_texture() && view &&
                        view->get().output().view().raw() == resized.swapchain_texture_view.raw())
                        stage.store(Stage::RequestResize);
                    return;
                }
                // SDL's Main update can overlap the preceding Render update.
                if (old_extent == std::pair{resized.physical_width, resized.physical_height}) return;
                ASSERT_TRUE(resized.has_swapchain_texture());
                EXPECT_EQ(resized.swapchain_texture.texture.getWidth(), static_cast<unsigned>(resized.physical_width));
                EXPECT_EQ(resized.swapchain_texture.texture.getHeight(), static_cast<unsigned>(resized.physical_height));
                if (retarget) {
                    ASSERT_TRUE(view);
                    const auto& other = windows->windows.at(other_window);
                    ASSERT_TRUE(other.has_swapchain_texture());
                    EXPECT_EQ(view->get().output().view().raw(), other.swapchain_texture_view.raw());
                } else {
                    EXPECT_FALSE(view);
                }
                stage.store(Stage::Done);
                return;
            }
        }).after(render::RenderSystems::Cleanup));

    unsigned frames = 0;
    main.add_systems(app::Update, into([&](Query<Mut<window::Window>, With<window::PrimaryWindow>> windows,
                                           Query<Mut<camera::Camera>> cameras,
                                           Commands commands,
                                           EventWriter<app::AppExit> exit) {
                         const auto current = stage.load();
                         if (++frames == 80 || current == Stage::Done) {
                             exit.write(app::AppExit{});
                             return;
                         }
                         if (current != Stage::RequestResize && current != Stage::WaitForResize) return;

                         auto primary = windows.single();
                         ASSERT_TRUE(primary);
                         if (current == Stage::RequestResize) {
                             old_extent = primary->get().physical_size;
                             const auto [width, height] = primary->get().size;
                             primary->get_mut().size = {width + 128, height + 96};
                             stage.store(Stage::WaitForResize);
                         } else if (primary->get().physical_size != old_extent) {
                             // Change the camera in the same Main update that first sees the resize.
                             if (retarget)
                                 commands.entity(source_camera).insert(camera::RenderTarget::from_window(other_window));
                             else
                                 cameras.get(source_camera).value()->is_active = false;
                             stage.store(Stage::Verify);
                         }
                     }));

    main.run();
    EXPECT_EQ(stage.load(), Stage::Done);
}

INSTANTIATE_TEST_SUITE_P(CameraLeavesWindow,
                         WindowResizeWithUnpresentedImage,
                         ::testing::Values(CameraResizeChange::Retarget, CameraResizeChange::Deactivate),
                         [](const auto& info) {
                             return info.param == CameraResizeChange::Retarget ? "Retarget" : "Deactivate";
                         });
}  // namespace
