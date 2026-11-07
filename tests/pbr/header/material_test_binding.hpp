#pragma once

#include <epix/render/as_bind_group.hpp>

namespace material_test {
/** Valid bindings for metadata/extraction-only material fixtures. These tests
 * render no material assets. Preparation explicitly retries rather than
 * inventing a GPU group or skipping the native registration path. */
template <typename M>
struct EmptyBinding : epix::render::render_resource::AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "metadata-material-fixture"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const M&) { return {}; }
    static std::expected<epix::render::render_resource::UnpreparedBindGroup,
                         epix::render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&, const wgpu::BindGroupLayout&, const M&, Param&, bool) {
        namespace rr = epix::render::render_resource;
        return std::unexpected(rr::AsBindGroupError{rr::RetryBindGroupNextUpdate{}});
    }
};
}
