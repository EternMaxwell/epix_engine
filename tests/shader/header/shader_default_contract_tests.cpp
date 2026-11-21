#include <gtest/gtest.h>

#include <epix/shader.hpp>
#include <webgpu/webgpu.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {
using namespace epix::shader;

template <typename T>
concept AcceptsDefine = requires(T input) { ShaderSpecialization::define(input); };

TEST(ShaderSpecializationPayload, OwnsTextAndComparesKindAndExactSpelling) {
    using S = ShaderSpecialization;
    constexpr std::string_view type_name = "Lighting::VeryLongKernelImplementation";
    constexpr std::string_view expression = "Lighting::CalculateWideWorkgroupExtent + 1u";
    const auto owned = [=] {
        std::string text(type_name);
        auto type = S::type(text);
        std::fill(text.begin(), text.end(), 'x');
        text = expression;
        auto value = S::value(text);
        std::fill(text.begin(), text.end(), 'y');
        return std::pair{std::move(type), std::move(value)};
    }();
    EXPECT_EQ(owned.first.kind(), S::Kind::Type);
    EXPECT_EQ(owned.first.text(), type_name);
    EXPECT_EQ(owned.first, S::type(type_name));
    EXPECT_EQ(owned.second.kind(), S::Kind::Value);
    EXPECT_EQ(owned.second.text(), expression);
    EXPECT_EQ(owned.second, S::value(expression));
    EXPECT_NE(S::type(type_name), S::value(type_name));
    EXPECT_NE(S::value("2 + 3"), S::value("2+3"));
    const char* pointer = "2 + 3";
    EXPECT_EQ(S::value(pointer), S::value("2 + 3"));
}

TEST(ShaderSpecializationPayload, DefinePreservesUnsignedSpellingAndNarrowInputs) {
    using S = ShaderSpecialization;
    static_assert(AcceptsDefine<bool> && AcceptsDefine<std::int8_t> && AcceptsDefine<std::uint8_t>);
    static_assert(AcceptsDefine<short> && AcceptsDefine<unsigned short>);
    static_assert(AcceptsDefine<std::int32_t> && AcceptsDefine<std::uint32_t>);
    static_assert(!AcceptsDefine<std::int64_t> && !AcceptsDefine<std::uint64_t>);
    static_assert(!AcceptsDefine<float> && !AcceptsDefine<double>);
    static_assert(!AcceptsDefine<const char*> && !AcceptsDefine<std::string_view>);

    EXPECT_EQ(S::define().kind(), S::Kind::Define);
    EXPECT_EQ(S::define(), S::define(true));
    EXPECT_NE(S::define(), S::define(false));
    EXPECT_NE(S::define(false), S::define(0));
    EXPECT_NE(S::define(true), S::value(true));
    EXPECT_NE(S::define(8), S::define(8u));
    EXPECT_EQ(S::define(-7), S::define(static_cast<std::int32_t>(-7)));
    EXPECT_NE(S::define(-7), S::define(7));
    EXPECT_EQ(S::define(static_cast<std::int8_t>(-3)), S::define(-3));
    EXPECT_EQ(S::define(static_cast<std::uint8_t>(5)), S::define(5u));
    EXPECT_EQ(S::define(static_cast<short>(8)), S::define(8));
    EXPECT_EQ(S::define(static_cast<unsigned short>(8)), S::define(8u));
}

TEST(ShaderSpecializationPayload, IntegralValueRetainsLiteralSpelling) {
    using S = ShaderSpecialization;
    EXPECT_EQ(S::value(true), S::value("true"));
    EXPECT_EQ(S::value(false), S::value("false"));
    EXPECT_EQ(S::value(static_cast<std::int8_t>(-3)), S::value("-3"));
    EXPECT_EQ(S::value(static_cast<std::uint8_t>(5)), S::value("5u"));
    EXPECT_EQ(S::value(static_cast<std::int16_t>(-12)), S::value("-12"));
    EXPECT_EQ(S::value(static_cast<std::uint16_t>(12)), S::value("12u"));
    EXPECT_EQ(S::value(-7), S::value("-7"));
    EXPECT_EQ(S::value(8), S::value("8"));
    EXPECT_EQ(S::value(8u), S::value("8u"));
    EXPECT_NE(S::value(8), S::value(8u));
    // Compare spelling only. Slang validates the destination type separately.
    EXPECT_EQ(S::value((std::numeric_limits<std::int64_t>::min)()), S::value("-9223372036854775808ll"));
    EXPECT_EQ(S::value((std::numeric_limits<std::uint64_t>::max)()), S::value("18446744073709551615ull"));
}

TEST(ShaderSpecializations, SeparatesScopeOwnerAndEntryGroups) {
    using S = ShaderSpecialization;
    epix::assets::Assets<Shader> shaders;
    const auto root = shaders.add(Shader::from_slang("module root;", "root.slang"));
    const auto library = shaders.add(Shader::from_slang("module library;", "library.slang"));
    const epix::assets::Handle<Shader> explicit_default;
    ShaderSpecializations spec;

    spec.add_define("Count", S::define(8u))
        .add_link("Count", S::value(10u));
    spec.module()["Count"] = S::type("Relative");
    spec.module(explicit_default)["Count"] = S::type("ExplicitDefault");
    spec.module(root)["Count"] = S::type("Root");
    spec.module(library)["Count"] = S::type("Library");
    spec.entry()["Count"] = S::value(16u);
    spec.entry("")["Count"] = S::value(32u);
    spec.entry("Lighting::fill")["Count"] = S::value(64u);
    spec.entry("Post::fill")["Count"] = S::value(128u);
    spec.entry(root, "Lighting::fill")["Count"] = S::value(256u);
    spec.entry(library, "Lighting::fill")["Count"] = S::value(512u);
    spec.entry(explicit_default, "Lighting::fill")["Count"] = S::value(1024u);

    static_assert(std::same_as<decltype(spec.defines()), const ShaderSpecializations::Parameters&>);
    static_assert(std::same_as<decltype(spec.links()), const ShaderSpecializations::Parameters&>);
    EXPECT_EQ(spec.defines().at("Count"), S::define(8u));
    EXPECT_EQ(spec.links().at("Count"), S::value("10u"));
    EXPECT_EQ(spec.module().at("Count"), S::type("Relative"));
    EXPECT_EQ(spec.module(explicit_default).at("Count"), S::type("ExplicitDefault"));
    EXPECT_EQ(spec.module(root).at("Count"), S::type("Root"));
    EXPECT_EQ(spec.module(library).at("Count"), S::type("Library"));
    EXPECT_EQ(spec.entry().at("Count"), S::value("16u"));
    EXPECT_EQ(spec.entry("").at("Count"), S::value("32u"));
    EXPECT_TRUE(spec.entry("fill").empty());
    EXPECT_EQ(spec.entry("Lighting::fill").at("Count"), S::value("64u"));
    EXPECT_EQ(spec.entry("Post::fill").at("Count"), S::value("128u"));
    EXPECT_EQ(spec.entry(root, "Lighting::fill").at("Count"), S::value("256u"));
    EXPECT_EQ(spec.entry(library, "Lighting::fill").at("Count"), S::value("512u"));
    EXPECT_EQ(spec.entry(explicit_default, "Lighting::fill").at("Count"), S::value("1024u"));

    auto copy = spec;
    EXPECT_EQ(copy, spec);
    copy.add_define("Count", S::define(9u));
    EXPECT_NE(copy, spec);
    copy = spec;
    copy.add_link("Count", S::value(11u));
    EXPECT_NE(copy, spec);
    copy = spec;
    copy.entry(root, "Lighting::fill")["Count"] = S::value(257u);
    EXPECT_NE(copy, spec);
    copy = spec;
    copy.add_module(root, "Extra", S::type("Added"));
    EXPECT_NE(copy, spec);
    copy = spec;
    copy.add_entry("AddedEntry", "Count", S::value(1u));
    EXPECT_NE(copy, spec);
}

TEST(ShaderSpecializations, ExplicitOwnerGroupsDoNotKeepAssetsAlive) {
    using S = ShaderSpecialization;
    epix::assets::Assets<Shader> shaders;
    epix::assets::Handle<Shader> weak;
    ShaderSpecializations spec;
    {
        const auto library = shaders.add(Shader::from_slang("module library;", "library.slang"));
        weak = library.weak();
        // Create the module with a strong owner, and the entry with a weak owner.
        // Lookups in the opposite form must reuse the groups without retaining either handle.
        spec.add_module(library, "Kernel", S::type("Kernels::Fast"));
        spec.add_entry(weak, "Lighting::fill", "Count", S::value(8u));
        EXPECT_EQ(&spec.module(library), &spec.module(weak));
        EXPECT_EQ(&spec.entry(weak, "Lighting::fill"), &spec.entry(library, "Lighting::fill"));
        shaders.handle_events_manual();
        EXPECT_TRUE(shaders.contains(weak.id()));
    }
    shaders.handle_events_manual();
    EXPECT_FALSE(shaders.contains(weak.id()));
    EXPECT_EQ(spec.module(weak).at("Kernel"), S::type("Kernels::Fast"));
    EXPECT_EQ(spec.entry(weak, "Lighting::fill").at("Count"), S::value("8u"));
}

TEST(ShaderSpecializations, OwnsEntryAndParameterNames) {
    using S = ShaderSpecialization;
    ShaderSpecializations spec;
    {
        std::string entry = "Lighting::VeryLongEntryPoint";
        std::string parameter = "VeryLongWorkgroupCountParameter";
        spec.entry(entry)[parameter] = S::value(8u);
        spec.add_entry(entry, parameter, S::value(16u));
        spec.add_define(parameter, S::define(true));
        spec.add_link(parameter, S::value(32u));
        std::fill(entry.begin(), entry.end(), 'e');
        std::fill(parameter.begin(), parameter.end(), 'p');
    }
    EXPECT_EQ(spec.entry("Lighting::VeryLongEntryPoint").at("VeryLongWorkgroupCountParameter"), S::value("16u"));
    EXPECT_EQ(spec.defines().at("VeryLongWorkgroupCountParameter"), S::define(true));
    EXPECT_EQ(spec.links().at("VeryLongWorkgroupCountParameter"), S::value("32u"));
}

TEST(ShaderSpecializations, AddersWriteTheSameMapsAndForwardTheObject) {
    using S = ShaderSpecialization;
    using Config = ShaderSpecializations;
    const epix::assets::Handle<Shader> owner;
    Config spec;
    const auto& defaulted = spec.module()["DefaultCheck"];
    EXPECT_EQ(defaulted, S::define());
    spec.module().clear();
    spec.add_define("TRACE", S::define());
    spec.add_link("Lighting::Scale", S::value(1u));
    spec.module()["Kernel"] = S::type("Old");
    spec.module(owner)["Kernel"] = S::type("OldOwned");
    spec.entry()["Count"] = S::value(1u);
    spec.entry("Lighting::fill")["Count"] = S::value(1u);
    spec.entry(owner, "Lighting::fill")["Count"] = S::value(1u);

    auto&& updated = spec.add_define("TRACE", S::define(1u))
                         .add_link("Lighting::Scale", S::value("0.5f"))
                         .add_module("Kernel", S::type("New"))
                         .add_module(owner, "Kernel", S::type("NewOwned"))
                         .add_entry("Count", S::value(8u))
                         .add_entry("Lighting::fill", "Count", S::value(16u))
                         .add_entry(owner, "Lighting::fill", "Count", S::value(32u));
    static_assert(std::same_as<decltype(updated), Config&>);
    EXPECT_EQ(&updated, &spec);
    EXPECT_EQ(spec.defines().size(), 1u);
    EXPECT_EQ(spec.defines().at("TRACE"), S::define(1u));
    EXPECT_EQ(spec.links().size(), 1u);
    EXPECT_EQ(spec.links().at("Lighting::Scale"), S::value("0.5f"));
    EXPECT_EQ(spec.module().size(), 1u);
    EXPECT_EQ(spec.module().at("Kernel"), S::type("New"));
    EXPECT_EQ(spec.module(owner).size(), 1u);
    EXPECT_EQ(spec.module(owner).at("Kernel"), S::type("NewOwned"));
    EXPECT_EQ(spec.entry().size(), 1u);
    EXPECT_EQ(spec.entry().at("Count"), S::value("8u"));
    EXPECT_EQ(spec.entry("Lighting::fill").size(), 1u);
    EXPECT_EQ(spec.entry("Lighting::fill").at("Count"), S::value("16u"));
    EXPECT_EQ(spec.entry(owner, "Lighting::fill").size(), 1u);
    EXPECT_EQ(spec.entry(owner, "Lighting::fill").at("Count"), S::value("32u"));

    static_assert(std::same_as<decltype(Config{}.add_define("TRACE", S::define())
                                               .add_entry("Count", S::value(8u))), Config&&>);
    auto request = Config{}.add_define("TRACE", S::define(false))
                           .add_module("Kernel", S::type("Kernels::Fast"))
                           .add_module(owner, "OwnedKernel", S::type("Kernels::Owned"))
                           .add_entry("SelectedCount", S::value(4u))
                           .add_entry("Lighting::fill", "Count", S::value(8u))
                           .add_entry(owner, "Lighting::fill", "OwnedCount", S::value(16u))
                           .add_link("Lighting::Scale", S::value("0.5f"));
    EXPECT_EQ(request.defines().at("TRACE"), S::define(false));
    EXPECT_EQ(request.module().at("Kernel"), S::type("Kernels::Fast"));
    EXPECT_EQ(request.module(owner).at("OwnedKernel"), S::type("Kernels::Owned"));
    EXPECT_EQ(request.entry().at("SelectedCount"), S::value("4u"));
    EXPECT_EQ(request.entry("Lighting::fill").at("Count"), S::value("8u"));
    EXPECT_EQ(request.entry(owner, "Lighting::fill").at("OwnedCount"), S::value("16u"));
    EXPECT_EQ(request.links().at("Lighting::Scale"), S::value("0.5f"));

    // Read-only accessors do not insert missing groups, and merge overwrites matching keys cleanly.
    const Config& const_req = request;
    EXPECT_EQ(const_req.modules().size(), 2u);
    EXPECT_EQ(const_req.entries().size(), 3u);
    ASSERT_NE(const_req.find_module(), nullptr);
    EXPECT_EQ(const_req.find_module()->at("Kernel").text(), "Kernels::Fast");
    ASSERT_NE(const_req.find_module(owner), nullptr);
    EXPECT_EQ(const_req.find_module(owner)->at("OwnedKernel").text(), "Kernels::Owned");
    EXPECT_EQ(const_req.find_module(epix::assets::Handle<Shader>{
                  epix::assets::AssetId<Shader>(uuids::uuid::from_string("00000000-0000-0000-0000-000000009999").value())}),
              nullptr);
    ASSERT_NE(const_req.find_entry(), nullptr);
    ASSERT_NE(const_req.find_entry("Lighting::fill"), nullptr);
    EXPECT_EQ(const_req.find_entry("MissingEntry"), nullptr);
    ASSERT_NE(const_req.find_entry(owner, "Lighting::fill"), nullptr);
    EXPECT_EQ(const_req.find_entry(owner, "MissingEntry"), nullptr);

    Config merged;
    merged.add_define("TRACE", S::define(true))
          .add_define("BASE_ONLY", S::define(3u))
          .add_module("Kernel", S::type("Kernels::Base"))
          .add_entry("Lighting::fill", "Count", S::value(1u))
          .add_entry("Lighting::fill", "Keep", S::value(99u))
          .add_link("Lighting::Scale", S::value("0.1f"));
    Config empty_groups;
    (void)empty_groups.module();
    (void)empty_groups.entry("Unused");
    merged.merge(empty_groups);
    EXPECT_EQ(merged.entries().size(), 1u);

    merged.merge(const_req);
    merged.merge(merged);
    EXPECT_EQ(merged.defines().at("TRACE"), S::define(false));
    EXPECT_EQ(merged.defines().at("BASE_ONLY"), S::define(3u));
    EXPECT_EQ(merged.links().at("Lighting::Scale"), S::value("0.5f"));
    EXPECT_EQ(merged.find_module()->at("Kernel"), S::type("Kernels::Fast"));
    EXPECT_EQ(merged.find_entry("Lighting::fill")->at("Count"), S::value("8u"));
    EXPECT_EQ(merged.find_entry("Lighting::fill")->at("Keep"), S::value("99u"));

    Config rvalue_merged = Config{}.merge(
        Config{}.add_define("TRACE", S::define(true)).add_module(owner, "OwnedKernel", S::type("Kernels::Moved")));
    EXPECT_EQ(rvalue_merged.defines().at("TRACE"), S::define(true));
    EXPECT_EQ(rvalue_merged.find_module(owner)->at("OwnedKernel"), S::type("Kernels::Moved"));

    const auto wgsl_spec = Shader::from_wgsl_with_spec(
        "#define_import_path test::with_spec\n#import common::util\n@compute @workgroup_size(1) fn main() {}\n",
        "shaders/with_spec.wgsl", merged);
    EXPECT_TRUE(wgsl_spec.source.is_wgsl());
    EXPECT_EQ(wgsl_spec.import_path, ShaderImport::custom("test/with_spec"));
    ASSERT_EQ(wgsl_spec.imports.size(), 1u);
    EXPECT_EQ(wgsl_spec.specialization, merged);

    const auto slang_spec = Shader::from_slang_with_spec(
        "module slang.with_spec;\nimport lighting.core;\n[shader(\"compute\")][numthreads(1,1,1)] void main() {}\n",
        "shaders/with_spec.slang", rvalue_merged);
    EXPECT_TRUE(slang_spec.source.is_slang());
    EXPECT_EQ(slang_spec.import_path, ShaderImport::custom("slang/with_spec"));
    ASSERT_EQ(slang_spec.imports.size(), 1u);
    EXPECT_EQ(slang_spec.specialization, rvalue_merged);
}

TEST(ShaderErrorDiagnostic, WrongKindKeepsTheRawTargetAndRequiredKinds) {
    using E = ShaderCacheError::SpecializationConfigError;
    using Kind = ShaderSpecialization::Kind;
    const ShaderCacheError error{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::WrongKind{.target = E::EntryAt{.parameter = "Count"},
                              .origin = E::PipelineOrigin{},
                              .expected = Kind::Value,
                              .found = Kind::Type},
    }};
    const auto* config = std::get_if<E>(&error.data);
    ASSERT_NE(config, nullptr);
    ASSERT_TRUE(config->entry);
    EXPECT_EQ(*config->entry, "Lighting::fill");
    const auto* wrong = std::get_if<E::WrongKind>(&config->cause);
    ASSERT_NE(wrong, nullptr);
    const auto* target = std::get_if<E::EntryAt>(&wrong->target);
    ASSERT_NE(target, nullptr);
    EXPECT_EQ(target->parameter, "Count");
    EXPECT_FALSE(target->entry);
    EXPECT_FALSE(target->owner);
    EXPECT_TRUE(std::holds_alternative<E::PipelineOrigin>(wrong->origin));
    EXPECT_EQ(wrong->expected, Kind::Value);
    EXPECT_EQ(wrong->found, Kind::Type);
    EXPECT_EQ(error.message(), "dispatch.slang [entry Lighting::fill] [pipeline]: specialization "
                               "'entry <selected>::Count': expected Value, got Type");
    EXPECT_FALSE(error.is_recoverable());
}

TEST(ShaderErrorDiagnostic, InvalidEntryContextDistinguishesAssetAndAbsentRequestEntry) {
    using E = ShaderCacheError::SpecializationConfigError;
    const epix::assets::AssetPath library_path{"library.slang"};
    const ShaderCacheError asset_error{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::InvalidEntryContext{.target = E::EntryAt{.parameter = "Count"}, .origin = E::AssetOrigin{library_path}},
    }};
    const auto* context = std::get_if<E::InvalidEntryContext>(&std::get<E>(asset_error.data).cause);
    ASSERT_NE(context, nullptr);
    const auto& target = std::get<E::EntryAt>(context->target);
    EXPECT_FALSE(target.entry);
    EXPECT_EQ(target.parameter, "Count");
    const auto* asset = std::get_if<E::AssetOrigin>(&context->origin);
    ASSERT_NE(asset, nullptr);
    EXPECT_EQ(asset->source_asset, library_path);
    EXPECT_EQ(asset_error.message(), "dispatch.slang [entry Lighting::fill] [asset library.slang]: specialization "
                                    "'entry <selected>::Count': entry shorthand requires a pipeline request with a selected entry");

    const ShaderCacheError pipeline_error{E{
        .shader = "dispatch.slang",
        .entry = std::nullopt,
        .cause = E::InvalidEntryContext{.target = E::EntryAt{.parameter = "Count"}, .origin = E::PipelineOrigin{}},
    }};
    EXPECT_FALSE(std::get<E>(pipeline_error.data).entry);
    EXPECT_EQ(pipeline_error.message(), "dispatch.slang [pipeline]: specialization 'entry <selected>::Count': "
                                        "entry shorthand requires a pipeline request with a selected entry");
}

TEST(ShaderErrorDiagnostic, DuplicateAndMissingParametersKeepWeakResolvedTargets) {
    using E = ShaderCacheError::SpecializationConfigError;
    epix::assets::Assets<Shader> shaders;
    const auto root = shaders.add(Shader::from_slang("module dispatch;", epix::assets::AssetPath{"dispatch.slang"}));
    const E::EntryAt resolved{.owner = root.weak(), .entry = "Lighting::fill", .parameter = "Count"};
    const ShaderCacheError duplicate{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::DuplicateTarget{.target = resolved,
                                    .origin = E::PipelineOrigin{},
                                    .detail = "selected-entry and explicit-owner aliases"},
    }};
    const ShaderCacheError missing{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::MissingParameter{.target = resolved},
    }};
    const auto& dupe = std::get<E::DuplicateTarget>(std::get<E>(duplicate.data).cause);
    const auto& absent = std::get<E::MissingParameter>(std::get<E>(missing.data).cause);
    for (const auto* target : {&dupe.target, &absent.target}) {
        const auto* at = std::get_if<E::EntryAt>(target);
        ASSERT_NE(at, nullptr);
        ASSERT_TRUE(at->entry);
        EXPECT_EQ(*at->entry, "Lighting::fill");
        EXPECT_EQ(at->parameter, "Count");
        ASSERT_TRUE(at->owner);
        EXPECT_TRUE(at->owner->is_weak());
        EXPECT_EQ(at->owner->id(), root.id());
    }
    EXPECT_TRUE(std::holds_alternative<E::PipelineOrigin>(dupe.origin));
    const auto duplicate_message = duplicate.message();
    EXPECT_TRUE(duplicate_message.starts_with("dispatch.slang [entry Lighting::fill] [pipeline]: specialization "
                                             "'entry Lighting::fill::Count (owner ")) << duplicate_message;
    EXPECT_TRUE(duplicate_message.ends_with(": duplicate target: selected-entry and explicit-owner aliases"));
    const auto missing_message = missing.message();
    EXPECT_TRUE(missing_message.starts_with("dispatch.slang [entry Lighting::fill]: specialization "
                                           "'entry Lighting::fill::Count (owner ")) << missing_message;
    EXPECT_TRUE(missing_message.ends_with(": missing required parameter"));
}

TEST(ShaderErrorDiagnostic, WholeRequestFailuresDoNotFabricateTargetOrOrigin) {
    using E = ShaderCacheError::SpecializationConfigError;
    const ShaderCacheError reflection{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::ReflectionUnavailable{.detail = "cannot enumerate component slots"},
    }};
    const auto* unavailable = std::get_if<E::ReflectionUnavailable>(&std::get<E>(reflection.data).cause);
    ASSERT_NE(unavailable, nullptr);
    EXPECT_EQ(unavailable->detail, "cannot enumerate component slots");
    EXPECT_EQ(reflection.message(), "dispatch.slang [entry Lighting::fill]: specialization: "
                                    "reflection unavailable: cannot enumerate component slots");
    const ShaderCacheError whole_request{E{
        .shader = "dispatch.slang",
        .entry = std::nullopt,
        .cause = E::UnsupportedConfiguration{.detail = "request-wide reason"},
    }};
    const auto& cause = std::get<E::UnsupportedConfiguration>(std::get<E>(whole_request.data).cause);
    EXPECT_FALSE(cause.target);
    EXPECT_FALSE(cause.origin);
    EXPECT_EQ(whole_request.message(), "dispatch.slang: specialization: unsupported configuration: request-wide reason");
}

TEST(ShaderErrorDiagnostic, UnsupportedConfigurationRetainsKnownRawTargetAndOrigin) {
    using E = ShaderCacheError::SpecializationConfigError;
    const epix::assets::AssetPath library_path{"settings.slang"};
    const ShaderCacheError error{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::UnsupportedConfiguration{.target = E::DefineAt{"QUALITY"},
                                              .origin = E::AssetOrigin{library_path},
                                              .detail = "assignment-specific reason"},
    }};
    const auto& cause = std::get<E::UnsupportedConfiguration>(std::get<E>(error.data).cause);
    ASSERT_TRUE(cause.target);
    EXPECT_EQ(std::get<E::DefineAt>(*cause.target).name, "QUALITY");
    ASSERT_TRUE(cause.origin);
    const auto* asset = std::get_if<E::AssetOrigin>(&*cause.origin);
    ASSERT_NE(asset, nullptr);
    EXPECT_EQ(asset->source_asset, library_path);
    EXPECT_EQ(error.message(), "dispatch.slang [entry Lighting::fill] [asset settings.slang]: specialization "
                               "'define QUALITY': unsupported configuration: assignment-specific reason");
}

TEST(ShaderErrorDiagnostic, FormatsOtherTargetCausesWithoutChangingTheirMeaning) {
    using E = ShaderCacheError::SpecializationConfigError;
    const E::AssetOrigin library{epix::assets::AssetPath{"library.slang"}};
    struct Case {
        E::Cause cause;
        std::string_view suffix;
    };
    const std::array cases{
        Case{E::UnknownTarget{E::EntryAt{.entry = "", .parameter = "Count"}, library, {}},
             " [asset library.slang]: specialization 'entry <empty>::Count': unknown target"},
        Case{E::AmbiguousTarget{E::ModuleAt{.parameter = "Kernel"}, library, "multiple matching slots"},
             " [asset library.slang]: specialization 'module Kernel': ambiguous target: multiple matching slots"},
        Case{E::ConflictingDefaults{E::LinkAt{"Lighting::Scale"}, "a.slang and b.slang"},
             ": specialization 'link Lighting::Scale': conflicting asset defaults: a.slang and b.slang"},
    };
    const auto& empty = std::get<E::EntryAt>(std::get<E::UnknownTarget>(cases[0].cause).target);
    ASSERT_TRUE(empty.entry);
    EXPECT_TRUE(empty.entry->empty());
    EXPECT_EQ(std::get<E::ModuleAt>(std::get<E::AmbiguousTarget>(cases[1].cause).target).parameter, "Kernel");
    EXPECT_EQ(std::get<E::LinkAt>(std::get<E::ConflictingDefaults>(cases[2].cause).target).name,
              "Lighting::Scale");
    for (const auto& item : cases) {
        const ShaderCacheError error{E{.shader = "dispatch.slang", .entry = "Lighting::clear", .cause = item.cause}};
        EXPECT_EQ(error.message(), std::string("dispatch.slang [entry Lighting::clear]") + std::string(item.suffix));
    }

    epix::assets::HandleProvider provider(epix::meta::type_id<Shader>{});
    const epix::assets::AssetPath library_owner_path{"shaders/library.slang"};
    const epix::assets::Handle<Shader> path_owner(provider.reserve(false, library_owner_path));
    const epix::assets::Handle<Shader> id_only_owner = path_owner.weak();
    const std::string expected_owner_path = library_owner_path.string();

    const ShaderCacheError module_path_owner{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::UnknownTarget{.target = E::ModuleAt{.owner = path_owner, .parameter = "Kernel"},
                                  .origin = E::AssetOrigin{},
                                  .detail = "missing in module"},
    }};
    EXPECT_EQ(module_path_owner.message(),
              "dispatch.slang [entry Lighting::fill] [asset]: specialization "
              "'module Kernel (owner " + expected_owner_path + ")': unknown target: missing in module");

    const ShaderCacheError entry_path_owner{E{
        .shader = "dispatch.slang",
        .entry = "Lighting::fill",
        .cause = E::WrongKind{.target = E::EntryAt{.owner = path_owner, .entry = "Lighting::fill", .parameter = "Mode"},
                              .origin = E::PipelineOrigin{},
                              .expected = ShaderSpecialization::Kind::Define,
                              .found = static_cast<ShaderSpecialization::Kind>(99)},
    }};
    EXPECT_EQ(entry_path_owner.message(),
              "dispatch.slang [entry Lighting::fill] [pipeline]: specialization "
              "'entry Lighting::fill::Mode (owner " + expected_owner_path + ")': expected Define, got unknown kind");

    const ShaderCacheError module_id_owner{E{
        .shader = "dispatch.slang",
        .entry = std::nullopt,
        .cause = E::UnsupportedConfiguration{.target = E::ModuleAt{.owner = id_only_owner, .parameter = "Kernel"},
                                             .origin = std::nullopt,
                                             .detail = ""},
    }};
    EXPECT_TRUE(module_id_owner.message().starts_with(
        "dispatch.slang: specialization 'module Kernel (owner ")) << module_id_owner.message();
    EXPECT_TRUE(module_id_owner.message().ends_with(")': unsupported configuration")) << module_id_owner.message();

    const ShaderCacheError origin_only_unsupported{E{
        .shader = "dispatch.slang",
        .entry = std::nullopt,
        .cause = E::UnsupportedConfiguration{.target = std::nullopt,
                                             .origin = E::AssetOrigin{epix::assets::AssetPath{"root.slang"}},
                                             .detail = "global limit"},
    }};
    EXPECT_EQ(origin_only_unsupported.message(),
              "dispatch.slang [asset root.slang]: specialization: unsupported configuration: global limit");
}

TEST(ShaderErrorDiagnostic, KeepsCompilerAndComposerContextWithoutRetryingHardErrors) {
    using SlangError = ShaderCacheError::SlangCompileError;
    struct StageCase {
        SlangError::Stage stage;
        std::string_view label;
    };
    for (const auto& item : std::array{
             StageCase{SlangError::Stage::SessionCreation, "session creation"},
             StageCase{SlangError::Stage::ModuleLoad, "module load"},
             StageCase{SlangError::Stage::Compose, "composition"},
             StageCase{SlangError::Stage::Specialize, "specialization"},
             StageCase{SlangError::Stage::Link, "link"},
             StageCase{SlangError::Stage::CodeGeneration, "code generation"},
             StageCase{SlangError::Stage::NoEntryPoints, "entry point discovery"},
             StageCase{static_cast<SlangError::Stage>(99), "unknown stage"},
         }) {
        const auto slang_error = ShaderCacheError::slang_error(item.stage, "detail text");
        EXPECT_EQ(std::get<SlangError>(slang_error.data).stage, item.stage);
        EXPECT_EQ(slang_error.message(),
                  std::string("Slang compilation failed (") + std::string(item.label) + "): detail text");
        EXPECT_FALSE(slang_error.is_recoverable());
    }

    const auto parse = ShaderCacheError::process_error({ComposeError::ParseError{"lighting", "expected #endif"}});
    EXPECT_TRUE(std::holds_alternative<ComposeError::ParseError>(
        std::get<ShaderCacheError::ProcessShaderError>(parse.data).error.data));
    EXPECT_EQ(parse.message(), "WGSL composition failed in 'lighting': expected #endif");
    EXPECT_FALSE(parse.is_recoverable());
    const auto import = ShaderCacheError::process_error({ComposeError::ImportNotFound{"lighting"}});
    EXPECT_EQ(import.message(), "WGSL composition failed: import 'lighting' not found");
    EXPECT_FALSE(import.is_recoverable());
    const auto cycle = ShaderCacheError::process_error({ComposeError::CircularImport{{"fog", "lighting", "fog"}}});
    EXPECT_NE(cycle.message().find("circular imports"), std::string::npos);
    EXPECT_NE(cycle.message().find("fog"), std::string::npos);
    EXPECT_NE(cycle.message().find("lighting"), std::string::npos);
    EXPECT_FALSE(cycle.is_recoverable());

    const auto not_loaded = ShaderCacheError::not_loaded(epix::assets::AssetId<Shader>{});
    EXPECT_TRUE(not_loaded.is_recoverable());
    EXPECT_NE(not_loaded.message().find("shader not loaded (id="), std::string::npos);

    const auto missing_empty = ShaderCacheError::import_not_available();
    EXPECT_TRUE(missing_empty.is_recoverable());
    EXPECT_EQ(missing_empty.message(), "shader import not yet available");

    const auto missing_named = ShaderCacheError::import_not_available(
        {ShaderImport::custom("lighting/common"), ShaderImport::asset_path("shaders/util.slang")});
    EXPECT_TRUE(missing_named.is_recoverable());
    EXPECT_NE(missing_named.message().find("shader imports not yet available: "), std::string::npos);
    EXPECT_NE(missing_named.message().find("lighting/common"), std::string::npos);
    EXPECT_NE(missing_named.message().find("shaders/util.slang"), std::string::npos);

    const auto create_failed = ShaderCacheError::create_module_failed("validation error");
    EXPECT_FALSE(create_failed.is_recoverable());
    EXPECT_EQ(create_failed.message(), "create shader module failed: validation error");
}

class ShaderDefaultContract : public testing::Test {
   protected:
    int loads = 0;
    ShaderCache cache{
        wgpu::Device{},
        [this](const wgpu::Device&, const ShaderCacheSource& source,
               ValidateShader) -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
            EXPECT_TRUE(std::holds_alternative<ShaderCacheSource::SpirV>(source.data));
            ++loads;
            return wgpu::ShaderModule{};
        }};
    const epix::assets::AssetId<Shader> root{uuids::uuid::from_string("00000000-0000-0000-0000-00000defa011").value()};
    const epix::assets::AssetId<Shader> leaf{uuids::uuid::from_string("00000000-0000-0000-0000-00000defa012").value()};
    const epix::assets::AssetId<Shader> bridge{uuids::uuid::from_string("00000000-0000-0000-0000-00000defa013").value()};

    static Shader library(unsigned value) {
        auto result = Shader::from_slang(R"slang(
module defaults.leaf;
public float leaf_value() { return 1.0; }
)slang", "defaults/leaf.slang");
        result.specialization.add_define("LIBRARY_SETTING", ShaderSpecialization::define(value));
        return result;
    }

    void set_root(std::string_view imports, std::string_view probe = {}, std::string_view value = "0.0") {
        cache.set_shader(root, Shader::from_slang(std::string(imports) + std::string(probe) + R"slang(
[shader("vertex")]
float4 vertex() : SV_Position { return float4()slang" + std::string(value) + R"slang(, 0.0, 0.5, 1.0); }
)slang", "defaults/root.slang"));
    }
};

TEST_F(ShaderDefaultContract, ImportedSettingsReachRootAndSiblingModules) {
    cache.set_shader(leaf, library(13));
    auto sibling = Shader::from_slang(R"slang(
module defaults.sibling;
#if LIBRARY_SETTING != 13
#error missing_setting_in_sibling
#endif
public float sibling_value() { return 2.0; }
)slang", "defaults/sibling.slang");
    sibling.specialization.add_define("SIBLING_SETTING", ShaderSpecialization::define(-7));
    cache.set_shader(bridge, std::move(sibling));
    set_root("import defaults.leaf;\nimport defaults.sibling;\n", R"slang(
#ifndef LIBRARY_SETTING
#error missing_imported_settings_in_root
#endif
#ifndef SIBLING_SETTING
#error missing_sibling_setting_in_root
#endif
static float check_values[(LIBRARY_SETTING == 13 && SIBLING_SETTING == -7) ? 1 : -1];
)slang", "leaf_value() + sibling_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, TransitiveImportedSettingsReachRoot) {
    cache.set_shader(leaf, library(13));
    cache.set_shader(bridge, Shader::from_slang(R"slang(
module defaults.bridge;
import defaults.leaf;
public float bridge_value() { return leaf_value(); }
)slang", "defaults/bridge.slang"));
    set_root("import defaults.bridge;\n", R"slang(
#ifndef LIBRARY_SETTING
#error missing_transitive_setting
#endif
static float check_value[(LIBRARY_SETTING == 13) ? 1 : -1];
)slang", "bridge_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, UnimportedLibrarySettingsDoNotLeak) {
    cache.set_shader(leaf, library(13));
    set_root({}, "#ifdef LIBRARY_SETTING\n#error leaked_unimported_setting\n#endif\n");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, DescriptorSettingsOverrideImportedDefaults) {
    cache.set_shader(leaf, library(13));
    set_root("import defaults.leaf;\n",
             "static float check_override[(LIBRARY_SETTING == 19) ? 1 : -1];\n",
             "leaf_value()");
    const auto spec   = ShaderSpecializations{}.add_define("LIBRARY_SETTING", ShaderSpecialization::define(19u));
    const auto result = cache.get(CachedPipelineId{1}, root, spec);
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, ConsistentDescriptorAndImportedSettingsAreAccepted) {
    cache.set_shader(leaf, library(13));
    set_root("import defaults.leaf;\n", {}, "leaf_value()");
    const auto spec   = ShaderSpecializations{}.add_define("LIBRARY_SETTING", ShaderSpecialization::define(13u));
    const auto result = cache.get(CachedPipelineId{1}, root, spec);
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, ModifiedLibrarySettingsInvalidateRootAndTransitiveModules) {
    cache.set_shader(leaf, library(13));
    cache.set_shader(bridge, Shader::from_slang(R"slang(
module defaults.bridge;
import defaults.leaf;
public float bridge_value() { return leaf_value(); }
)slang", "defaults/bridge.slang"));
    set_root("import defaults.bridge;\n", R"slang(
#ifdef LIBRARY_SETTING
static float expected_setting[(LIBRARY_SETTING == 13) ? 1 : -1];
#endif
)slang", "bridge_value()");
    const CachedPipelineId pipeline{1};
    const auto first = cache.get(pipeline, root, {});
    ASSERT_TRUE(first) << first.error().message();
    const auto affected = cache.set_shader(leaf, library(19));
    EXPECT_NE(std::ranges::find(affected, pipeline), affected.end());
    const auto second = cache.get(pipeline, root, {});
    EXPECT_FALSE(second) << "the root must be compiled again with the changed imported setting";
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, InactiveImportsDoNotContributeSettings) {
    cache.set_shader(leaf, library(13));
    set_root("#if defined(DISABLED) && DISABLED != 0\nimport defaults.leaf;\n#endif\n");
    const auto spec   = ShaderSpecializations{}.add_define("LIBRARY_SETTING", ShaderSpecialization::define(19u));
    const auto result = cache.get(CachedPipelineId{1}, root, spec);
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, ConflictingSourceDefineAndImportedSettingAreRejected) {
    cache.set_shader(leaf, library(13));
    set_root("import defaults.leaf;\n", "#define LIBRARY_SETTING 19\n", "leaf_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    EXPECT_FALSE(result);
    if (!result) {
        EXPECT_FALSE(result.error().is_recoverable());
        EXPECT_NE(result.error().message().find("LIBRARY_SETTING"), std::string::npos);
    }
    EXPECT_EQ(loads, 0);
}

TEST_F(ShaderDefaultContract, ConflictingSiblingLibrarySettingsAreRejected) {
    cache.set_shader(leaf, library(13));
    auto sibling = Shader::from_slang(R"slang(
module defaults.sibling;
public float sibling_value() { return 2.0; }
)slang", "defaults/sibling.slang");
    sibling.specialization.add_define("LIBRARY_SETTING", ShaderSpecialization::define(19u));
    cache.set_shader(bridge, std::move(sibling));
    set_root("import defaults.leaf;\nimport defaults.sibling;\n", {}, "leaf_value() + sibling_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    EXPECT_FALSE(result);
    if (!result) {
        EXPECT_FALSE(result.error().is_recoverable());
        EXPECT_NE(result.error().message().find("LIBRARY_SETTING"), std::string::npos);
        ASSERT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError>(result.error().data));
        const auto& cfg_err = std::get<ShaderCacheError::SpecializationConfigError>(result.error().data);
        EXPECT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError::ConflictingDefaults>(
            cfg_err.cause));
    }
    EXPECT_EQ(loads, 0);
}

TEST_F(ShaderDefaultContract, ModifiedLeafSourceInvalidatesTransitiveSerializedModules) {
    cache.set_shader(leaf, library(13));
    cache.set_shader(bridge, Shader::from_slang(R"slang(
module defaults.bridge;
import defaults.leaf;
public float bridge_value() { return leaf_value(); }
)slang", "defaults/bridge.slang"));
    set_root("import defaults.bridge;\n", {}, "bridge_value()");
    const CachedPipelineId pipeline{1};
    const auto first = cache.get(pipeline, root, {});
    ASSERT_TRUE(first) << first.error().message();
    auto changed = library(13);
    changed.source = Source::slang("module defaults.leaf;\npublic float leaf_value( { return 1.0; }\n");
    const auto affected = cache.set_shader(leaf, std::move(changed));
    EXPECT_NE(std::ranges::find(affected, pipeline), affected.end());
    const auto second = cache.get(pipeline, root, {});
    EXPECT_FALSE(second) << "serialized parent IR cannot conceal an invalid changed dependency";
    if (!second) EXPECT_FALSE(second.error().is_recoverable());
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, CustomModuleNamesIgnoreTokenWhitespace) {
    cache.set_shader(leaf, library(13));
    set_root("import defaults . leaf;\n", {}, "leaf_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, MultipleImportsOnOneLineRemainDistinctModules) {
    cache.set_shader(leaf, library(13));
    cache.set_shader(bridge, Shader::from_slang(
        "module defaults.sibling; public float sibling_value() { return 2.0; }", "defaults/sibling.slang"));
    set_root("import defaults.leaf; import defaults.sibling;\n", {}, "leaf_value() + sibling_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST(ShaderDirectiveMetadata, CommentsStringsAndQuotedSemicolonsDoNotCreateFalseImports) {
    const auto source = Shader::from_slang(R"slang(
/* import ignored.block; */ module actual . library;
// import ignored.line;
#define FAKE_IMPORT import ignored.macro;
static const char* ignored = "import ignored.string;";
import "quoted folder/with;semicolon.slang"; import actual . sibling;
)slang", "directives/root.slang");
    EXPECT_EQ(source.import_path, ShaderImport::custom("actual/library"));
    ASSERT_EQ(source.imports.size(), 2u);
    EXPECT_EQ(source.imports[0], ShaderImport::asset_path(epix::assets::AssetPath{"directives/quoted folder/with;semicolon.slang"}));
    EXPECT_EQ(source.imports[1], ShaderImport::custom("actual/sibling"));
}

TEST_F(ShaderDefaultContract, FalseBooleanLibrarySettingRemainsDefinedAndFalse) {
    auto asset = library(13);
    asset.specialization.add_define("LIBRARY_FLAG", ShaderSpecialization::define(false));
    cache.set_shader(leaf, std::move(asset));
    set_root("import defaults.leaf;\n", R"slang(
#ifndef LIBRARY_FLAG
#error missing_false_library_flag
#endif
static float check_false[LIBRARY_FLAG ? -1 : 1];
)slang", "leaf_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, SourceBooleanConflictIsRejected) {
    auto asset = library(13);
    asset.specialization.add_define("LIBRARY_FLAG", ShaderSpecialization::define(false));
    cache.set_shader(leaf, std::move(asset));
    set_root("import defaults.leaf;\n", "#define LIBRARY_FLAG true\n", "leaf_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    EXPECT_FALSE(result);
    if (!result) {
        EXPECT_FALSE(result.error().is_recoverable());
        EXPECT_NE(result.error().message().find("LIBRARY_FLAG"), std::string::npos);
    }
    EXPECT_EQ(loads, 0);
}

TEST_F(ShaderDefaultContract, UnrelatedInvalidMacroNamesDoNotAffectRootCompilation) {
    auto asset = library(13);
    asset.specialization.add_define("NOT A MACRO NAME", ShaderSpecialization::define(1u));
    cache.set_shader(leaf, std::move(asset));
    set_root({});
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, DisabledInvalidMacroNamesDoNotAffectRootCompilation) {
    auto asset = library(13);
    asset.specialization.add_define("NOT A MACRO NAME", ShaderSpecialization::define(1u));
    cache.set_shader(leaf, std::move(asset));
    set_root("#ifdef DISABLED\nimport defaults.leaf;\n#endif\n");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}
}  // namespace

TEST_F(ShaderDefaultContract, UnspecializedRequestsShareOneMultiEntryModule) {
    cache.set_shader(root, Shader::from_slang(R"slang(
RWStructuredBuffer<uint> output;
[shader("compute")] [numthreads(2, 1, 1)]
void first(uint3 tid : SV_DispatchThreadID) { output[tid.x] = 1; }
[shader("compute")] [numthreads(4, 1, 1)]
void second(uint3 tid : SV_DispatchThreadID) { output[tid.x] = 2; }
)slang", "defaults/root.slang"));
    auto one = cache.get(CachedPipelineId{1}, root, {}, "first");
    ASSERT_TRUE(one) << one.error().message();
    const auto two = cache.get(CachedPipelineId{2}, root, {}, "second");
    ASSERT_TRUE(two) << two.error().message();
    using Result = std::remove_cvref_t<decltype(one)>;
    static_assert(std::same_as<Result::value_type, CompiledShader>);
    ASSERT_TRUE(one->interface);
    ASSERT_TRUE(two->interface);
    EXPECT_EQ(&one->interface->get(), &two->interface->get());
    const auto entries = two->interface->get().entries();
    one->interface.reset();  // Independent wrapper, not a mutation of the cache record.
    const auto again = cache.get(CachedPipelineId{3}, root, {}, "first");
    ASSERT_TRUE(again) << again.error().message();
    ASSERT_TRUE(again->interface);
    EXPECT_EQ(&again->interface->get(), &two->interface->get());
    ASSERT_EQ(entries.size(), 2u);
    for (const auto& [name, width] : std::array{std::pair{"first", 2u}, std::pair{"second", 4u}}) {
        const auto match = std::ranges::find_if(entries, [&](const auto& entry) { return entry.name() == name; });
        ASSERT_NE(match, entries.end());
        EXPECT_EQ((*match).workgroup_size(), (std::array<std::uint32_t, 3>{width, 1, 1}));
    }
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, OrderedSpecializationIsCachedAndInvalidatedWithItsImport) {
    auto provider = [](float output, unsigned tile_width) {
        auto shader = Shader::from_slang("module defaults.leaf;\n"
            "public interface IGenerator { float intensity(); }\n"
            "namespace Provider { public struct Concrete : IGenerator { "
            "public float intensity() { return " + std::to_string(output) + "; } }; }", "defaults/leaf.slang");
        shader.specialization.add_define("TILE_WIDTH", ShaderSpecialization::define(tile_width));
        return shader;
    };
    cache.set_shader(leaf, provider(0.5f, 2));
    cache.set_shader(root, Shader::from_slang(R"slang(
import defaults.leaf;
RWStructuredBuffer<float> result;
[shader("compute")] [numthreads(TILE_WIDTH, 1, 1)]
void generate<T : IGenerator, let N : int>(uint3 tid : SV_DispatchThreadID) {
    T source;
    result[tid.x] = source.intensity() * N;
}
[shader("compute")] [numthreads(4, 1, 1)]
void alternate<T : IGenerator, let N : int>(uint3 tid : SV_DispatchThreadID) {
    T source;
    result[tid.x] = source.intensity() + N;
}
)slang", "defaults/root.slang"));
    auto make_spec = [](std::string_view type_name, int n_val) {
        return ShaderSpecializations{}
            .add_entry("T", ShaderSpecialization::type(type_name))
            .add_entry("N", ShaderSpecialization::value(n_val));
    };
    auto compile = [&](const ShaderSpecializations& values, std::string_view entry = "generate") {
        return cache.get(CachedPipelineId{9}, root, values, entry);
    };
    const auto spec2 = make_spec("Provider::Concrete", 2);
    auto one = compile(spec2);
    ASSERT_TRUE(one) << one.error().message();
    ASSERT_TRUE(one->interface);
    ASSERT_EQ(one->interface->get().entry_count(), 1u);
    EXPECT_EQ(one->interface->get().entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{2, 1, 1}));
    ASSERT_TRUE(compile(spec2));
    EXPECT_EQ(loads, 1);
    const auto spec3 = make_spec("Provider::Concrete", 3);
    auto other = compile(spec3);
    ASSERT_TRUE(other) << other.error().message();
    ASSERT_TRUE(other->interface);
    EXPECT_NE(&one->interface->get(), &other->interface->get());
    EXPECT_EQ(loads, 2);
    auto alternate = compile(spec3, "alternate");
    ASSERT_TRUE(alternate) << alternate.error().message();
    ASSERT_TRUE(other->interface);
    ASSERT_TRUE(alternate->interface);
    EXPECT_NE(&other->interface->get(), &alternate->interface->get());
    ASSERT_EQ(alternate->interface->get().entry_count(), 1u);
    EXPECT_EQ(alternate->interface->get().entries()[0].name(), "alternate");
    EXPECT_EQ(loads, 3);

    const ShaderInterface old_interface = other->interface->get();
    auto dirty = cache.set_shader(leaf, provider(1.0f, 8));
    EXPECT_TRUE(std::ranges::contains(dirty, CachedPipelineId{9}));
    auto reloaded = compile(spec3);
    ASSERT_TRUE(reloaded) << reloaded.error().message();
    ASSERT_TRUE(reloaded->interface);
    ASSERT_EQ(reloaded->interface->get().entry_count(), 1u);
    EXPECT_EQ(reloaded->interface->get().entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{8, 1, 1}));
    EXPECT_EQ(old_interface.entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{2, 1, 1}));
    EXPECT_EQ(loads, 4);
    auto invalid = compile(make_spec("Provider::Unknown", 3));
    ASSERT_FALSE(invalid);
    EXPECT_NE(invalid.error().message().find("Provider::Unknown"), std::string::npos);
}

TEST(ShaderCacheNative, ReturnedModuleIsARetainedHandleAndReflectionIsOptional) {
    const auto instance = wgpu::createInstance();
    ASSERT_TRUE(instance);
    const auto adapter = instance.requestAdapter(wgpu::RequestAdapterOptions{});
    if (!adapter) GTEST_SKIP() << "No native WebGPU adapter";
    const auto device = adapter.requestDevice(wgpu::DeviceDescriptor{});
    ASSERT_TRUE(device);

    int loads = 0;
    ShaderCache cache(device, [&](const wgpu::Device& dev, const ShaderCacheSource& source,
                                  ValidateShader) -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
        const auto* wgsl = std::get_if<ShaderCacheSource::Wgsl>(&source.data);
        if (!wgsl) return std::unexpected(ShaderCacheError::create_module_failed("expected WGSL"));
        ++loads;
        return dev.createShaderModule(wgpu::ShaderModuleDescriptor{}.setNextInChain(
            wgpu::ShaderSourceWGSL{}.setCode(std::string_view(wgsl->source))));
    });
    const epix::assets::AssetId<Shader> root{uuids::uuid::from_string("00000000-0000-0000-0000-00000defa014").value()};
    auto source = [](int size) {
        return Shader::from_wgsl("@compute @workgroup_size(1) fn first() {}\n"
            "@compute @workgroup_size(" + std::to_string(size) + ") fn second() {}", "multientry.wgsl");
    };
    cache.set_shader(root, source(2));
    auto first = cache.get(CachedPipelineId{1}, root, {}, "first");
    auto second = cache.get(CachedPipelineId{2}, root, {}, "second");
    ASSERT_TRUE(first) << first.error().message();
    ASSERT_TRUE(second) << second.error().message();
    ASSERT_TRUE(first->module);
    ASSERT_EQ(first->module, second->module);
    EXPECT_FALSE(first->interface);
    EXPECT_FALSE(second->interface);
    EXPECT_EQ(loads, 1);

    first->module = nullptr;
    first->interface.reset();
    const auto again = cache.get(CachedPipelineId{1}, root, {}, "first");
    ASSERT_TRUE(again) << again.error().message();
    EXPECT_EQ(again->module, second->module);
    EXPECT_EQ(loads, 1);
    const auto dirty = cache.set_shader(root, source(8));
    EXPECT_TRUE(std::ranges::contains(dirty, CachedPipelineId{1}));
    EXPECT_TRUE(std::ranges::contains(dirty, CachedPipelineId{2}));
    const auto rebuilt = cache.get(CachedPipelineId{2}, root, {}, "second");
    ASSERT_TRUE(rebuilt) << rebuilt.error().message();
    EXPECT_NE(rebuilt->module, second->module);
    EXPECT_EQ(loads, 2);

    // The old native handle still builds pipelines from both entry points
    // after the cache invalidated its copy. No old reflection is dereferenced.
    for (auto entry : {"first", "second"}) {
        const auto pipeline = device.createComputePipeline(wgpu::ComputePipelineDescriptor{}.setCompute(
            wgpu::ComputeState{}.setModule(second->module).setEntryPoint(entry)));
        EXPECT_TRUE(pipeline) << entry;
    }
}

TEST(ShaderCacheNative, QualifiedEntriesWithTheSameShortNameDispatchIndependently) {
    const auto instance = wgpu::createInstance();
    ASSERT_TRUE(instance);
    const auto adapter = instance.requestAdapter(wgpu::RequestAdapterOptions{});
    if (!adapter) GTEST_SKIP() << "No native WebGPU adapter";
    const auto device = adapter.requestDevice(wgpu::DeviceDescriptor{});
    ASSERT_TRUE(device);
    const auto queue = device.getQueue();
    int loads = 0;
    ShaderCache cache(device, [&](const wgpu::Device& dev, const ShaderCacheSource& source,
                                  ValidateShader) -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
        const auto* spirv = std::get_if<ShaderCacheSource::SpirV>(&source.data);
        if (!spirv) return std::unexpected(ShaderCacheError::create_module_failed("expected SPIR-V"));
        ++loads;
        return dev.createShaderModule(wgpu::ShaderModuleDescriptor{}.setNextInChain(wgpu::ShaderSourceSPIRV{}
            .setCode(reinterpret_cast<const std::uint32_t*>(spirv->bytes.data()))
            .setCodeSize(static_cast<std::uint32_t>(spirv->bytes.size() / sizeof(std::uint32_t)))));
    });
    const epix::assets::AssetId<Shader> root;
    cache.set_shader(root, Shader::from_slang(R"slang(
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> output;
namespace A {
    [shader("compute")] [numthreads(Count, 1, 1)]
    void fill<let Count:uint>(uint tid : SV_GroupIndex) { output[tid] = 100 + Count + tid; }
}
namespace B {
    [shader("compute")] [numthreads(Count, 1, 1)]
    void fill<let Count:uint>(uint tid : SV_GroupIndex) { output[tid] = 200 + Count + tid; }
    [shader("compute")] [numthreads(1, 1, 1)]
    void clear() { output[0] = 42; }
}
[shader("compute")] [numthreads(1, 1, 1)]
void fill() { output[0] = 7; }
)slang", "qualified.slang"));
    const auto args = ShaderSpecializations{}.add_entry("Count", ShaderSpecialization::value(2u));
    const auto short_alias = cache.get(CachedPipelineId{1}, root, {}, "clear");
    ASSERT_FALSE(short_alias);
    EXPECT_NE(short_alias.error().message().find("requires a qualified name: clear"), std::string::npos);
    EXPECT_EQ(loads, 0);

    using Output = std::array<std::uint32_t, 2>;
    struct Case {
        std::string_view entry;
        ShaderSpecializations spec;
        Output expected;
        std::uint32_t workgroup_x;
    };
    for (const auto& test : {Case{"A::fill", args, {102, 103}, 2}, Case{"B::fill", args, {202, 203}, 2},
                             Case{"B::clear", {}, {42, 0}, 1}, Case{"fill", {}, {7, 0}, 1}}) {
        SCOPED_TRACE(test.entry);
        const auto compiled = cache.get(CachedPipelineId{1}, root, test.spec, test.entry);
        ASSERT_TRUE(compiled) << compiled.error().message();
        ASSERT_TRUE(compiled->interface);
        const auto& iface = compiled->interface->get();
        ASSERT_EQ(iface.entry_count(), 1u);
        const auto entry = *iface.entries().begin();
        EXPECT_EQ(entry.name(), test.entry);
        EXPECT_EQ(entry.workgroup_size(), (std::array<std::uint32_t, 3>{test.workgroup_x, 1, 1}));
        const auto pipeline = device.createComputePipeline(wgpu::ComputePipelineDescriptor{}.setCompute(
            wgpu::ComputeState{}.setModule(compiled->module).setEntryPoint(test.entry)));
        ASSERT_TRUE(pipeline);
        const auto output = device.createBuffer(wgpu::BufferDescriptor{}.setSize(sizeof(Output))
            .setUsage(wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eCopySrc));
        const auto readback = device.createBuffer(wgpu::BufferDescriptor{}.setSize(sizeof(Output))
            .setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
        const auto group = device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(pipeline.getBindGroupLayout(0))
            .setEntries(std::array{wgpu::BindGroupEntry{}.setBinding(0).setBuffer(output).setSize(sizeof(Output))}));
        ASSERT_TRUE(group);
        const auto encoder = device.createCommandEncoder();
        const auto pass = encoder.beginComputePass();
        pass.setPipeline(pipeline);
        pass.setBindGroup(0, group, std::span<const std::uint32_t>{});
        pass.dispatchWorkgroups(1, 1, 1);
        pass.end();
        encoder.copyBufferToBuffer(output, 0, readback, 0, sizeof(Output));
        queue.submit(encoder.finish());
        struct Readback { bool complete = false; std::optional<Output> values; };
        const auto result = std::make_shared<Readback>();
        readback.mapAsync(wgpu::MapMode::eRead, 0, sizeof(Output), wgpu::BufferMapCallbackInfo{}
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::BufferMapCallback([result, readback](wgpu::MapAsyncStatus status, wgpu::StringView) {
                if (status == wgpu::MapAsyncStatus::eSuccess) {
                    auto& values = result->values.emplace();
                    std::memcpy(values.data(), readback.getConstMappedRange(0, sizeof(Output)), sizeof(Output));
                    readback.unmap();
                }
                result->complete = true;
            })));
        for (int attempt = 0; attempt < 1000 && !result->complete; ++attempt) device.poll(wgpu::Bool(true));
        ASSERT_TRUE(result->values);
        EXPECT_EQ(*result->values, test.expected);
        const auto again = cache.get(CachedPipelineId{2}, root, test.spec, test.entry);
        ASSERT_TRUE(again) << again.error().message();
        EXPECT_EQ(again->module, compiled->module);
    }
    EXPECT_EQ(loads, 4);
    // Compiling the qualified name does not introduce a short-name cache alias.
    EXPECT_FALSE(cache.get(CachedPipelineId{3}, root, {}, "clear"));
    EXPECT_EQ(loads, 4);
}
