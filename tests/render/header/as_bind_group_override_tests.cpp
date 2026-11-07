#include <gtest/gtest.h>

#include <epix/render/as_bind_group.hpp>

namespace rr = epix::render::render_resource;
namespace {
struct DirectBinding { unsigned value = 17; };
struct DefaultFailure {};
struct DefaultDirectError {};
struct WrongDirectReturn {};
struct WrongDirectArguments {};
struct NonstaticDirect {};
struct DeletedDirect {};
struct OverloadedDirect {};
struct FullyExplicitBinding {};
enum class DirectResult { Retry, InvalidSampler, Success };
struct Calls {
    unsigned direct = 0;
    unsigned unprepared = 0;
    bool force = true;
    const wgpu::Device* device = nullptr;
    const wgpu::BindGroupLayout* layout = nullptr;
    const DirectBinding* component = nullptr;
    std::tuple<>* param = nullptr;
    DirectResult result = DirectResult::Retry;
} calls;
}

template <typename C>
struct OverrideBindingShape : rr::AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "override-contract"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const C&) { return {}; }
    static std::expected<rr::UnpreparedBindGroup, rr::AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const C&, Param&, bool force) {
        ++calls.unprepared;
        calls.force = force;
        return std::unexpected(rr::AsBindGroupError{rr::CreateBindGroupDirectly{}});
    }
};

template <>
struct epix::render::render_resource::AsBindGroup<DirectBinding> : OverrideBindingShape<DirectBinding> {
    static std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group(
        const wgpu::Device& device, const wgpu::BindGroupLayout& layout, const DirectBinding& component, Param& param) {
        ++calls.direct;
        calls.device = &device;
        calls.layout = &layout;
        calls.component = &component;
        calls.param = &param;
        if (calls.result == DirectResult::Retry) return std::unexpected(AsBindGroupError{RetryBindGroupNextUpdate{}});
        if (calls.result == DirectResult::InvalidSampler)
            return std::unexpected(AsBindGroupError{InvalidSamplerType{component.value, "direct", "filtering"}});
        PreparedBindGroup prepared;
        prepared.bindings.push_back(7, OwnedData{std::vector{std::byte{1}, std::byte{2}, std::byte{3}}});
        // This tests dispatch and owned return values, not GPU-group validity.
        return prepared;
    }
};

template <>
struct epix::render::render_resource::AsBindGroup<DefaultFailure> : OverrideBindingShape<DefaultFailure> {
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const DefaultFailure&, Param&, bool force) {
        ++calls.unprepared;
        calls.force = force;
        return std::unexpected(AsBindGroupError{InvalidSamplerType{23, "default", "non-filtering"}});
    }
};
template <>
struct epix::render::render_resource::AsBindGroup<DefaultDirectError> : OverrideBindingShape<DefaultDirectError> {};
template <>
struct epix::render::render_resource::AsBindGroup<WrongDirectReturn> : OverrideBindingShape<WrongDirectReturn> {
    static int as_bind_group(const wgpu::Device&, const wgpu::BindGroupLayout&, const WrongDirectReturn&, Param&) {
        return 0;
    }
};
template <>
struct epix::render::render_resource::AsBindGroup<WrongDirectArguments> : OverrideBindingShape<WrongDirectArguments> {
    static std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group() { return PreparedBindGroup{}; }
};
template <>
struct epix::render::render_resource::AsBindGroup<NonstaticDirect> : OverrideBindingShape<NonstaticDirect> {
    std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const NonstaticDirect&, Param&) { return PreparedBindGroup{}; }
};
template <>
struct epix::render::render_resource::AsBindGroup<DeletedDirect> : OverrideBindingShape<DeletedDirect> {
    static std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const DeletedDirect&, Param&) = delete;
};
template <>
struct epix::render::render_resource::AsBindGroup<OverloadedDirect> : OverrideBindingShape<OverloadedDirect> {
    static int as_bind_group() { return 0; }
    static std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const OverloadedDirect&, Param&) {
        return std::unexpected(AsBindGroupError{RetryBindGroupNextUpdate{}});
    }
};
template <>
struct epix::render::render_resource::AsBindGroup<FullyExplicitBinding> {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "no-default-base"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const FullyExplicitBinding&) { return {}; }
    static std::optional<BindlessSlabResourceLimit> bindless_slot_count() { return {}; }
    static std::optional<BindlessDescriptor> bindless_descriptor() { return {}; }
    static bool bindless_supported(const wgpu::Device&) { return true; }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const FullyExplicitBinding&, Param&, bool) {
        return std::unexpected(AsBindGroupError{CreateBindGroupDirectly{}});
    }
    static std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const FullyExplicitBinding&, Param&) {
        return std::unexpected(AsBindGroupError{RetryBindGroupNextUpdate{}});
    }
};

namespace {
template <typename C>
concept PreparedBridgeCallable = requires(const wgpu::Device& device, const wgpu::BindGroupLayout& layout,
                                         const C& component, typename rr::AsBindGroup<C>::Param& param) {
    { rr::as_bind_group<C>(device, layout, component, param) }
        -> std::same_as<std::expected<rr::PreparedBindGroup, rr::AsBindGroupError>>;
};

TEST(AsBindGroupOverride, DirectMethodReplacesTheUnpreparedDefaultPath) {
    calls = {};
    rr::AsBindGroup<DirectBinding>::Param param;
    auto result = rr::as_bind_group(wgpu::Device{}, wgpu::BindGroupLayout{}, DirectBinding{}, param);
    ASSERT_FALSE(result);
    EXPECT_TRUE(std::holds_alternative<rr::RetryBindGroupNextUpdate>(result.error()));
    EXPECT_EQ(calls.direct, 1u);
    EXPECT_EQ(calls.unprepared, 0u);
}
TEST(AsBindGroupOverride, DirectMethodPreservesErrorPayloads) {
    calls = {};
    calls.result = DirectResult::InvalidSampler;
    rr::AsBindGroup<DirectBinding>::Param param;
    auto result = rr::as_bind_group(wgpu::Device{}, wgpu::BindGroupLayout{}, DirectBinding{91}, param);
    ASSERT_FALSE(result);
    const auto* error = std::get_if<rr::InvalidSamplerType>(&result.error());
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->binding, 91u);
    EXPECT_EQ(error->provided_sampler_type, "direct");
    EXPECT_EQ(error->required_sampler_types, "filtering");
}
TEST(AsBindGroupOverride, DirectMethodReturnsItsOwnedPreparedResources) {
    calls = {};
    calls.result = DirectResult::Success;
    rr::AsBindGroup<DirectBinding>::Param param;
    auto result = rr::as_bind_group(wgpu::Device{}, wgpu::BindGroupLayout{}, DirectBinding{}, param);
    ASSERT_TRUE(result);
    ASSERT_EQ(result->bindings.resources().size(), 1u);
    EXPECT_EQ(result->bindings.resources()[0].first, 7u);
    const auto* data = std::get_if<rr::OwnedData>(&result->bindings.resources()[0].second);
    ASSERT_NE(data, nullptr);
    ASSERT_EQ(data->bytes().size(), 3u);
    EXPECT_EQ(data->bytes()[2], std::byte{3});
    EXPECT_EQ(calls.unprepared, 0u);
}
TEST(AsBindGroupOverride, DirectMethodReceivesTheExactCallerReferences) {
    calls = {};
    const wgpu::Device device;
    const wgpu::BindGroupLayout layout;
    const DirectBinding component;
    rr::AsBindGroup<DirectBinding>::Param param;
    (void)rr::as_bind_group(device, layout, component, param);
    EXPECT_EQ(calls.device, &device);
    EXPECT_EQ(calls.layout, &layout);
    EXPECT_EQ(calls.component, &component);
    EXPECT_EQ(calls.param, &param);
}
TEST(AsBindGroupOverride, InheritedDefaultPreservesUnpreparedErrorsAndFalseMode) {
    calls = {};
    rr::AsBindGroup<DefaultFailure>::Param param;
    auto result = rr::as_bind_group(wgpu::Device{}, wgpu::BindGroupLayout{}, DefaultFailure{}, param);
    ASSERT_FALSE(result);
    const auto* error = std::get_if<rr::InvalidSamplerType>(&result.error());
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->binding, 23u);
    EXPECT_EQ(error->provided_sampler_type, "default");
    EXPECT_EQ(calls.unprepared, 1u);
    EXPECT_FALSE(calls.force);
}
TEST(AsBindGroupOverride, CreateDirectlyWithoutAnOverrideRemainsAnError) {
    calls = {};
    rr::AsBindGroup<DefaultDirectError>::Param param;
    auto result = rr::as_bind_group(wgpu::Device{}, wgpu::BindGroupLayout{}, DefaultDirectError{}, param);
    ASSERT_FALSE(result);
    EXPECT_TRUE(std::holds_alternative<rr::CreateBindGroupDirectly>(result.error()));
    EXPECT_EQ(calls.unprepared, 1u);
}
TEST(AsBindGroupOverride, InvalidDirectMethodsAreRejectedBeforeBodyInstantiation) {
    EXPECT_FALSE(rr::AsBindGroupImpl<WrongDirectReturn>);
    EXPECT_FALSE(rr::AsBindGroupImpl<WrongDirectArguments>);
    EXPECT_FALSE(rr::AsBindGroupImpl<NonstaticDirect>);
    EXPECT_FALSE(rr::AsBindGroupImpl<DeletedDirect>);
    EXPECT_FALSE(PreparedBridgeCallable<WrongDirectReturn>);
    EXPECT_FALSE(PreparedBridgeCallable<WrongDirectArguments>);
    EXPECT_FALSE(PreparedBridgeCallable<NonstaticDirect>);
    EXPECT_FALSE(PreparedBridgeCallable<DeletedDirect>);
}
TEST(AsBindGroupOverride, AUsableOverloadIsNotRejectedForHavingOtherOverloads) {
    rr::AsBindGroup<OverloadedDirect>::Param param;
    auto result = rr::as_bind_group(wgpu::Device{}, wgpu::BindGroupLayout{}, OverloadedDirect{}, param);
    ASSERT_FALSE(result);
    EXPECT_TRUE(std::holds_alternative<rr::RetryBindGroupNextUpdate>(result.error()));
}
TEST(AsBindGroupOverride, FullyExplicitSpecializationsDoNotNeedTheDefaultBase) {
    static_assert(rr::AsBindGroupImpl<FullyExplicitBinding>);
    rr::AsBindGroup<FullyExplicitBinding>::Param param;
    auto result = rr::as_bind_group(wgpu::Device{}, wgpu::BindGroupLayout{}, FullyExplicitBinding{}, param);
    ASSERT_FALSE(result);
    EXPECT_TRUE(std::holds_alternative<rr::RetryBindGroupNextUpdate>(result.error()));
}
}
