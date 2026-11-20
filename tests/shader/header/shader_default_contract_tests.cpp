#include <gtest/gtest.h>

#include <epix/shader.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <limits>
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
    EXPECT_EQ(owned.first, S::type(type_name));
    EXPECT_EQ(owned.second.kind(), S::Kind::Value);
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

    spec.defines["Count"] = S::define(8u);
    spec.links["Count"] = S::value(10u);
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

    EXPECT_EQ(spec.defines.at("Count"), S::define(8u));
    EXPECT_EQ(spec.links.at("Count"), S::value("10u"));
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
    copy.defines["Count"] = S::define(9u);
    EXPECT_NE(copy, spec);
    copy = spec;
    copy.links["Count"] = S::value(11u);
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
    EXPECT_EQ(spec.defines.at("VeryLongWorkgroupCountParameter"), S::define(true));
    EXPECT_EQ(spec.links.at("VeryLongWorkgroupCountParameter"), S::value("32u"));
}

TEST(ShaderSpecializations, AddersWriteTheSameMapsAndForwardTheObject) {
    using S = ShaderSpecialization;
    using Config = ShaderSpecializations;
    const epix::assets::Handle<Shader> owner;
    Config spec;
    const auto& defaulted = spec.defines["TRACE"];
    EXPECT_EQ(defaulted, S::define());
    spec.links["Lighting::Scale"] = S::value(1u);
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
    EXPECT_EQ(spec.defines.size(), 1u);
    EXPECT_EQ(spec.defines.at("TRACE"), S::define(1u));
    EXPECT_EQ(spec.links.size(), 1u);
    EXPECT_EQ(spec.links.at("Lighting::Scale"), S::value("0.5f"));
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
    EXPECT_EQ(request.defines.at("TRACE"), S::define(false));
    EXPECT_EQ(request.module().at("Kernel"), S::type("Kernels::Fast"));
    EXPECT_EQ(request.module(owner).at("OwnedKernel"), S::type("Kernels::Owned"));
    EXPECT_EQ(request.entry().at("SelectedCount"), S::value("4u"));
    EXPECT_EQ(request.entry("Lighting::fill").at("Count"), S::value("8u"));
    EXPECT_EQ(request.entry(owner, "Lighting::fill").at("OwnedCount"), S::value("16u"));
    EXPECT_EQ(request.links.at("Lighting::Scale"), S::value("0.5f"));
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
        Case{E::InactiveTarget{E::EntryAt{.entry = "Lighting::fill", .parameter = "Count"}},
             " [pipeline]: specialization 'entry Lighting::fill::Count': target does not belong to the selected entry"},
        Case{E::ConflictingDefaults{E::LinkAt{"Lighting::Scale"}, "a.slang and b.slang"},
             ": specialization 'link Lighting::Scale': conflicting asset defaults: a.slang and b.slang"},
    };
    const auto& empty = std::get<E::EntryAt>(std::get<E::UnknownTarget>(cases[0].cause).target);
    ASSERT_TRUE(empty.entry);
    EXPECT_TRUE(empty.entry->empty());
    EXPECT_EQ(std::get<E::ModuleAt>(std::get<E::AmbiguousTarget>(cases[1].cause).target).parameter, "Kernel");
    EXPECT_EQ(std::get<E::LinkAt>(std::get<E::ConflictingDefaults>(cases[3].cause).target).name,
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
        result.shader_defs = {ShaderDefVal::from_uint("LIBRARY_SETTING", value)};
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
    sibling.shader_defs = {ShaderDefVal::from_int("SIBLING_SETTING", -7)};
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

TEST_F(ShaderDefaultContract, ConflictingDescriptorAndImportedSettingsAreRejected) {
    cache.set_shader(leaf, library(13));
    set_root("import defaults.leaf;\n", {}, "leaf_value()");
    const std::array defs{ShaderDefVal::from_uint("LIBRARY_SETTING", 19)};
    const auto result = cache.get(CachedPipelineId{1}, root, defs);
    EXPECT_FALSE(result) << "Bevy rejects inconsistent imported ShaderSettings, not silently overriding them";
    if (!result) {
        EXPECT_FALSE(result.error().is_recoverable());
        EXPECT_NE(result.error().message().find("LIBRARY_SETTING"), std::string::npos);
    }
    EXPECT_EQ(loads, 0);
}

TEST_F(ShaderDefaultContract, ConsistentDescriptorAndImportedSettingsAreAccepted) {
    cache.set_shader(leaf, library(13));
    set_root("import defaults.leaf;\n", {}, "leaf_value()");
    const std::array defs{ShaderDefVal::from_uint("LIBRARY_SETTING", 13)};
    const auto result = cache.get(CachedPipelineId{1}, root, defs);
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
    const std::array defs{ShaderDefVal::from_uint("LIBRARY_SETTING", 19)};
    const auto result = cache.get(CachedPipelineId{1}, root, defs);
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
    sibling.shader_defs = {ShaderDefVal::from_uint("LIBRARY_SETTING", 19)};
    cache.set_shader(bridge, std::move(sibling));
    set_root("import defaults.leaf;\nimport defaults.sibling;\n", {}, "leaf_value() + sibling_value()");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    EXPECT_FALSE(result);
    if (!result) {
        EXPECT_FALSE(result.error().is_recoverable());
        EXPECT_NE(result.error().message().find("LIBRARY_SETTING"), std::string::npos);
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
    asset.shader_defs = {ShaderDefVal::from_bool("LIBRARY_FLAG", false)};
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
    asset.shader_defs = {ShaderDefVal::from_bool("LIBRARY_FLAG", false)};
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
    asset.shader_defs = {ShaderDefVal::from_uint("NOT A MACRO NAME", 1)};
    cache.set_shader(leaf, std::move(asset));
    set_root({});
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}

TEST_F(ShaderDefaultContract, DisabledInvalidMacroNamesDoNotAffectRootCompilation) {
    auto asset = library(13);
    asset.shader_defs = {ShaderDefVal::from_uint("NOT A MACRO NAME", 1)};
    cache.set_shader(leaf, std::move(asset));
    set_root("#ifdef DISABLED\nimport defaults.leaf;\n#endif\n");
    const auto result = cache.get(CachedPipelineId{1}, root, {});
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1);
}
}  // namespace
