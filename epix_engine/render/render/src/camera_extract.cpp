#include <epix/extract.hpp>

#include "camera_systems.hpp"

namespace epix::extract {
template <>
struct ExtractComponent<render::camera::ExtractedCamera> : ExtractComponentBase {
    using Out    = render::camera::ExtractedCamera;
    using Source = ecs::Item<ecs::Ref<camera::Camera>,
                             const camera::RenderTarget&,
                             ecs::Has<render::view::Hdr>,
                             ecs::Opt<const camera::Exposure&>,
                             ecs::Opt<const render::camera::CameraRenderGraph&>>;
    using Param  = ecs::Query<ecs::Entity, ecs::With<window::PrimaryWindow, window::Window>>;
    static std::optional<Out> extract(const ecs::QueryItem<Source>&, const Param&);
    static std::expected<void, Remove> sync(ecs::Mut<Out>, const ecs::QueryItem<Source>&, const Param&);
};

template <>
struct ExtractComponent<render::view::ExtractedView> : ExtractComponentBase {
    using Out    = render::view::ExtractedView;
    using Source = ecs::Item<const camera::Camera&, const transform::GlobalTransform&, ecs::Has<render::view::Hdr>>;
    static std::optional<Out> extract(const ecs::QueryItem<Source>&);
    static std::expected<void, Remove> sync(ecs::Mut<Out>, const ecs::QueryItem<Source>&);
};

namespace {
using CameraOut   = render::camera::ExtractedCamera;
using ViewOut     = render::view::ExtractedView;
using CameraTrait = ExtractComponent<CameraOut>;
using ViewTrait   = ExtractComponent<ViewOut>;

// No dimensions yet: keep last frame. Inactive or explicitly zero-sized: withdraw.
struct Dimensions {
    glm::uvec2 target;
    math::URect viewport;
};
std::expected<std::optional<Dimensions>, Remove> dimensions(const camera::Camera& camera) {
    if (!camera.is_active) return std::unexpected(Remove{});
    const auto size = camera.physical_target_size();
    const auto rect = camera.physical_viewport_rect();
    if (!size || !rect) return std::nullopt;
    if (!size->x || !size->y) return std::unexpected(Remove{});
    return Dimensions{*size, *rect};
}

using Normalized = std::optional<camera::NormalizedRenderTarget>;
void update(
    CameraOut& out, const camera::Camera& camera, bool hdr, float exposure, const Dimensions& d, Normalized target) {
    out.target                 = std::move(target);
    out.physical_viewport_size = d.viewport.max - d.viewport.min;
    out.physical_target_size   = d.target;
    out.viewport               = camera.viewport;
    out.order                  = camera.order;
    out.clear_color            = camera.clear_color;
    out.hdr                    = hdr;
    out.exposure               = exposure;
    out.output_mode            = camera.output_mode;
    out.msaa_writeback         = camera.msaa_writeback;
}

void update(ViewOut& out, const ecs::QueryItem<ViewTrait::Source>& input, const Dimensions& d) {
    const auto& [camera, transform, hdr] = input;
    out.clip_from_view                   = camera.computed.clip_from_view;
    out.world_from_view                  = transform;
    out.viewport                         = glm::uvec4(d.viewport.min, d.viewport.max - d.viewport.min);
    out.hdr                              = hdr;
    out.invert_culling                   = camera.invert_culling;
}
}  // namespace

std::optional<CameraOut> CameraTrait::extract(const ecs::QueryItem<Source>& input, const Param& windows) {
    auto d = dimensions(std::get<0>(input));
    if (!d || !*d) return std::nullopt;
    CameraOut out;
    const auto& [camera, target, hdr, exposure, route] = input;
    if (route) out.render_graph = route->get().graph;
    update(out, camera, hdr, exposure ? exposure->get().exposure() : camera::Exposure{}.exposure(), **d,
           target.normalize(windows.single_ro()));
    return out;
}
std::expected<void, Remove> CameraTrait::sync(ecs::Mut<Out> out,
                                              const ecs::QueryItem<Source>& input,
                                              const Param& windows) {
    auto d = dimensions(std::get<0>(input));
    if (!d) return std::unexpected(Remove{});
    const auto& [camera, target, hdr, exposure, route] = input;
    const auto graph = route.transform([](const auto& entry) { return entry.get().graph; });
    if (out.get().render_graph != graph) out->render_graph = graph;
    if (!*d) return {};
    auto normalized                             = target.normalize(windows.single_ro());
    const auto exposure_value                   = exposure ? exposure->get().exposure() : camera::Exposure{}.exposure();
    const auto& old                             = out.get();
    // The primary window and optional components can change independently of Camera.
    auto identity = [](const auto& t) { return t.identity(); };
    if (camera.is_added() || camera.is_modified() || old.hdr != hdr || old.exposure != exposure_value ||
        old.target.transform(identity) != normalized.transform(identity))
        update(out.get_mut(), camera, hdr, exposure_value, **d, std::move(normalized));
    return {};
}
std::optional<ViewOut> ViewTrait::extract(const ecs::QueryItem<Source>& input) {
    auto d = dimensions(std::get<0>(input));
    if (!d || !*d) return std::nullopt;
    ViewOut out;
    update(out, input, **d);
    return out;
}
std::expected<void, Remove> ViewTrait::sync(ecs::Mut<Out> out, const ecs::QueryItem<Source>& input) {
    auto d = dimensions(std::get<0>(input));
    if (!d) return std::unexpected(Remove{});
    if (!*d) return {};
    const auto& [camera, transform, hdr] = input;
    const auto& rect                     = (**d).viewport;
    const auto& old                      = out.get();
    if (old.clip_from_view != camera.computed.clip_from_view || old.world_from_view.matrix != transform.matrix ||
        old.hdr != hdr || old.invert_culling != camera.invert_culling ||
        old.viewport != glm::uvec4(rect.min, rect.max - rect.min))
        update(out.get_mut(), input, **d);
    return {};
}
}  // namespace epix::extract

namespace epix::render::detail {
void install_camera_extractors(app::App& target) {
    target.add_plugins(
        extract::ExtractComponentPlugin<camera::ExtractedCamera>{},
        extract::ExtractComponentPlugin<view::ExtractedView>{},
        extract::ExtractComponentPlugin<::epix::camera::Camera2d>{},
        extract::ExtractComponentPlugin<::epix::camera::Camera3d>{},
        extract::ExtractComponentPlugin<::epix::camera::MainPassResolutionOverride>{},
        extract::ExtractComponentPlugin<::epix::camera::Aabb>{},
        extract::ExtractComponentPlugin<camera::TemporalJitter>{}, extract::ExtractComponentPlugin<camera::MipBias>{},
        extract::ExtractComponentPlugin<view::Msaa>{}, extract::ExtractResourcePlugin<texture::ManualTextureViews>{},
        extract::ExtractComponentPlugin<::epix::camera::Frustum>{},
        extract::ExtractComponentPlugin<::epix::camera::Projection>{},
        extract::ExtractComponentPlugin<::epix::camera::CameraMainTextureUsages>{},
        extract::ExtractComponentPlugin<::epix::camera::RenderLayers>{},
        extract::ExtractComponentPlugin<view::NoIndirectDrawing>{},
        extract::ExtractResourcePlugin<::epix::camera::ClearColor>{});
}
}  // namespace epix::render::detail
