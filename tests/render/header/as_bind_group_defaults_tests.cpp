#include <gtest/gtest.h>

#include <epix/render/as_bind_group.hpp>

namespace {
namespace rr = epix::render::render_resource;

struct HandwrittenBinding {};
}  // namespace

template <>
struct epix::render::render_resource::AsBindGroup<HandwrittenBinding> : AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "handwritten-default-support"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const HandwrittenBinding&) { return {}; }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const HandwrittenBinding&, Param&, bool) {
        return std::unexpected(AsBindGroupError{RetryBindGroupNextUpdate{}});
    }
    static std::optional<BindlessSlabResourceLimit> bindless_slot_count() {
        return BindlessSlabResourceLimit{.custom = 2};
    }
};

static_assert(rr::AsBindGroupImpl<HandwrittenBinding>);

TEST(AsBindGroupDefaults, DefaultSupportMatchesTheNativeTrait) {
    // The trait default is independent of hardware. Derived bindless layouts
    // override it with their counted device-feature checks.
    EXPECT_TRUE(rr::AsBindGroupBase::bindless_supported(wgpu::Device{}));
}

TEST(AsBindGroupDefaults, DefaultSupportIsNotAnOptIn) {
    EXPECT_FALSE(rr::AsBindGroupBase::bindless_slot_count());
    EXPECT_FALSE(rr::AsBindGroupBase::bindless_descriptor());
}

TEST(AsBindGroupDefaults, HandwrittenBindingsCanUseTheInheritedSupportDefault) {
    EXPECT_TRUE(rr::AsBindGroup<HandwrittenBinding>::bindless_slot_count());
    EXPECT_TRUE(rr::AsBindGroup<HandwrittenBinding>::bindless_supported(wgpu::Device{}));
}
