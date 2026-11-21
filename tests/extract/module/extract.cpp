#include <gtest/gtest.h>
#ifndef EPIX_IMPORT_STD
#include <atomic>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#endif
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.app;
import epix.ecs;
import epix.extract;

namespace fx {
struct A { int x; };
struct B { int x; };
struct Scale { int x; };
struct Offset { int x; };
struct Late {};
struct PlainResource { int value; };
struct Summary { int value; };
struct Recovered { int value; };
inline struct PublishTag {} PublishExtract;
struct Combined { int value; int syncs = 0; };
struct Count { std::size_t value; };
struct Selected {};
struct SwapLeft { int value; };
struct SwapRight { int value; };
struct FilteredCopy { int value; };
struct ResourceOutput { std::unique_ptr<int> value; int syncs = 0; };
struct SourceResource { int value; };
struct OptionalResource { int value; };
struct ContextSettings { int value; };
struct Context { int value = 0; int validations = 0; };
struct ContextComponent { int value; int validations; };
struct ContextResource { int value; int validations; };
struct MutableContextComponent {};
struct MutableContextResource {};
inline std::atomic<int> context_inits = 0;
inline std::atomic<int> context_fetches = 0;
struct WritableSource {};
struct WritableResource {};
struct MissingSource {};
struct MissingFilter {};
struct MissingParam {};
struct MissingSync {};
struct MissingResourceSync {};
struct WrongExtractReturn {};
struct WrongSyncReturn {};
struct WrongSharedSource {};
struct InvalidFilter {};
struct InvalidComponentParam {};
struct WrongSharedParam {};
struct ArgumentFilter {};
struct NeedsFilterArgument {};
struct ConstRefComponent {};
struct OptItemComponent {};
struct WrongOptDescriptorComponent {};
inline std::atomic<int> combined_creations = 0;
inline std::atomic<int> resource_creations = 0;
}

namespace epix::ecs {
// The reference aliases this system's local cache, not mutable world storage.
// Validation modifies only local state, which makes separate discovery and
// scheduled states observable in the extracted value.
template <>
struct SystemParam<fx::Context&> : ParamBase {
    using Resource = SystemParam<Res<fx::ContextSettings>>;
    using Item = fx::Context&;
    struct State {
        Resource::State input;
        fx::Context context;
    };
    static constexpr bool readonly = true;

    static State init_state(World& world) {
        ++fx::context_inits;
        return {Resource::init_state(world), {}};
    }
    static void init_access(const State& state, SystemMeta& meta, FilteredAccessSet& access, const World& world) {
        Resource::init_access(state.input, meta, access, world);
    }
    static std::expected<void, ValidateParamError> validate_param(State& state, const SystemMeta& meta, World& world) {
        ++state.context.validations;
        return Resource::validate_param(state.input, meta, world);
    }
    static Item get_param(State& state, const SystemMeta& meta, World& world, Tick tick) {
        ++fx::context_fetches;
        state.context.value = Resource::get_param(state.input, meta, world, tick)->value;
        return state.context;
    }
};
static_assert(readonly_system_param<fx::Context&>);

template <>
struct WorldQuery<fx::ArgumentFilter> : WorldQuery<Filter<>> {
    using Args = int;
    static Fetch init_fetch(World& world, const State& state, Tick previous, Tick current, const int&) {
        return WorldQuery<Filter<>>::init_fetch(world, state, previous, current);
    }
};
template <>
struct QueryFilter<fx::ArgumentFilter> : QueryFilter<Filter<>> {};
static_assert(query_filter<fx::ArgumentFilter>);
}  // namespace epix::ecs

namespace epix::extract {
using namespace fx;
template <>
struct ExtractComponent<Combined> : ExtractComponentBase {
    using Source = ecs::Item<ecs::Ref<A>, ecs::Ref<B>>;
    using Param = ecs::Res<Scale>;
    static Combined extract(const ecs::QueryItem<Source>& source, const Param& scale) {
        ++combined_creations;
        const auto& [a, b] = source;
        return {(a->x + b->x) * scale->x};
    }
    static void sync(ecs::Mut<Combined> target, const ecs::QueryItem<Source>& source, const Param& scale) {
        const auto& [a, b] = source;
        if (!a.is_modified() && !a.is_added() && !b.is_modified() && !b.is_added() &&
            !scale.is_modified() && !scale.is_added()) return;
        auto& current = target.get_mut();
        current.value = (a->x + b->x) * scale->x;
        ++current.syncs;
    }
};
template <>
struct ExtractResource<Count> {
    using Param = ecs::Query<ecs::Item<ecs::Entity, const A&>>;
    static Count extract(const Param& query) { return {query.iter().size()}; }
    static void sync(Count& target, const Param& query) { target.value = query.iter().size(); }
};
template <>
struct ExtractResource<Summary> {
    using Param = std::tuple<ecs::Res<Scale>, ecs::Res<Offset>, ecs::Query<const A&>>;
    static int value(const Param& input) {
        const auto& [scale, offset, query] = input;
        int sum = 0;
        for (const auto& a : query.iter()) sum += a.x;
        return sum * scale->x + offset->x;
    }
    static Summary extract(const Param& input) { return {value(input)}; }
    static void sync(Summary& target, const Param& input) { target.value = value(input); }
};

template <>
struct ExtractComponent<FilteredCopy> : ExtractComponentBase {
    using Source = ecs::Ref<A>;
    using Filter = ecs::With<Selected>;
    static FilteredCopy extract(const Source& source) { return {source->x}; }
    static void sync(ecs::Mut<FilteredCopy> target, const Source& source) {
        if (target.get().value != source->x) target.get_mut().value = source->x;
    }
};
template <>
struct ExtractResource<ResourceOutput> {
    using Param = ecs::Res<SourceResource>;
    static ResourceOutput extract(const Param& input) {
        ++resource_creations;
        return ResourceOutput{std::make_unique<int>(input->value)};
    }
    static void sync(ecs::ResMut<ResourceOutput>& target, const Param& input) {
        if (!input.is_added() && !input.is_modified()) return;
        auto& current = target.get_mut();
        *current.value = input->value;
        ++current.syncs;
    }
};
template <>
struct ExtractResource<OptionalResource> {
    using Param = std::optional<ecs::Res<SourceResource>>;
    static int value(const Param& input) { return input ? (*input)->value : -1; }
    static OptionalResource extract(const Param& input) { return {value(input)}; }
    // Raw references remain valid hooks through the wrapper conversion.
    static void sync(OptionalResource& target, const Param& input) { target.value = value(input); }
};

template <>
struct ExtractComponent<ContextComponent> : ExtractComponentBase {
    using Source = ecs::Ref<A>;
    using Param = Context&;
    static ContextComponent extract(const Source& data, const Context& context) {
        return {data->x + context.value, context.validations};
    }
    static void sync(ecs::Mut<ContextComponent> target, const Source& data, const Context& context) {
        if (data.is_modified()) target.get_mut() = {data->x + context.value, context.validations};
    }
};
template <>
struct ExtractResource<ContextResource> {
    using Param = Context&;
    static ContextResource extract(const Context& context) { return {context.value, context.validations}; }
    static void sync(ecs::ResMut<ContextResource> target, const Context& context) {
        target.get_mut() = {context.value, context.validations};
    }
};
template <>
struct ExtractComponent<MutableContextComponent> : ExtractComponentBase {
    using Source = const A&;
    using Param = Context&;
    static MutableContextComponent extract(const A&, Context&);
    static void sync(MutableContextComponent&, const A&, Context&);
};
template <>
struct ExtractResource<MutableContextResource> {
    using Param = Context&;
    static MutableContextResource extract(Context&);
    static void sync(MutableContextResource&, Context&);
};

template <>
struct ExtractComponent<WritableSource> : ExtractComponentBase {
    using Source = A&;
    static WritableSource extract(const A&);
    static void sync(WritableSource&, const A&);
};
template <>
struct ExtractResource<WritableResource> {
    using Param = ecs::ResMut<SourceResource>;
    static WritableResource extract(const Param&);
    static void sync(WritableResource&, const Param&);
};
template <>
struct ExtractComponent<MissingSource> : ExtractComponentBase {
    static MissingSource extract(const A&);
    static void sync(MissingSource&, const A&);
};
template <>
struct ExtractComponent<MissingFilter> {
    using Source = const A&;
    using Param  = std::tuple<>;
    static MissingFilter extract(const A&);
    static void sync(ecs::Mut<MissingFilter>, const A&);
};
template <>
struct ExtractResource<MissingParam> {
    static MissingParam extract(const ecs::Res<Scale>&);
    static void sync(MissingParam&, const ecs::Res<Scale>&);
};
template <>
struct ExtractComponent<MissingSync> : ExtractComponentBase {
    using Source = const A&;
    static MissingSync extract(const A&);
};
template <>
struct ExtractResource<MissingResourceSync> {
    using Param = ecs::Res<Scale>;
    static MissingResourceSync extract(const Param&);
};
template <>
struct ExtractComponent<WrongExtractReturn> : ExtractComponentBase {
    using Source = const A&;
    static const WrongExtractReturn& extract(const A&);
    static void sync(WrongExtractReturn&, const A&);
};
template <>
struct ExtractResource<WrongSyncReturn> {
    using Param = ecs::Res<Scale>;
    static WrongSyncReturn extract(const Param&);
    static bool sync(WrongSyncReturn&, const Param&);
};
template <>
struct ExtractComponent<WrongSharedSource> : ExtractComponentBase {
    using Source = const A&;
    static WrongSharedSource extract(const A&);
    static void sync(WrongSharedSource&, const B&);
};
template <>
struct ExtractComponent<InvalidFilter> : ExtractComponentBase {
    using Source = const A&;
    using Filter = int;
    static InvalidFilter extract(const A&);
    static void sync(InvalidFilter&, const A&);
};
template <>
struct ExtractComponent<InvalidComponentParam> : ExtractComponentBase {
    using Source = const A&;
    using Param = int;
    static InvalidComponentParam extract(const A&, const Param&);
    static void sync(InvalidComponentParam&, const A&, const Param&);
};
template <>
struct ExtractResource<WrongSharedParam> {
    using Param = ecs::Res<Scale>;
    static WrongSharedParam extract(const Param&);
    static void sync(WrongSharedParam&, const ecs::Res<Offset>&);
};
template <>
struct ExtractComponent<NeedsFilterArgument> : ExtractComponentBase {
    using Source = const A&;
    using Filter = ArgumentFilter;
    static NeedsFilterArgument extract(const A&);
    static void sync(NeedsFilterArgument&, const A&);
};
template <>
struct ExtractComponent<ConstRefComponent> : ExtractComponentBase {
    using Source = const A&;
    static ConstRefComponent extract(const A&);
    static void sync(ecs::Mut<ConstRefComponent>, const A&);
};
template <>
struct ExtractComponent<OptItemComponent> : ExtractComponentBase {
    using Source = ecs::Opt<const A&>;
    static OptItemComponent extract(const std::optional<std::reference_wrapper<const A>>&);
    static void sync(ecs::Mut<OptItemComponent>, const std::optional<std::reference_wrapper<const A>>&);
};
template <>
struct ExtractComponent<WrongOptDescriptorComponent> : ExtractComponentBase {
    using Source = ecs::Opt<const A&>;
    static WrongOptDescriptorComponent extract(const ecs::Opt<const A&>&);
    static void sync(ecs::Mut<WrongOptDescriptorComponent>, const ecs::Opt<const A&>&);
};
template <>
struct ExtractComponent<SwapLeft> : ExtractComponentBase {
    using Source = ecs::Ref<A>;
    static SwapLeft extract(const Source& source) { return {source->x}; }
    static void sync(ecs::Mut<SwapLeft> target, const Source& source) { target.get_mut().value = source->x; }
};
template <>
struct ExtractComponent<SwapRight> : ExtractComponentBase {
    using Source = ecs::Ref<B>;
    static SwapRight extract(const Source& source) { return {source->x}; }
    static void sync(ecs::Mut<SwapRight> target, const Source& source) { target.get_mut().value = source->x; }
};
}  // namespace epix::extract

namespace {
using namespace epix::extract;
using namespace fx;
template <typename T>
concept CanExtractComponent = requires { typename ExtractComponentPlugin<T>; };
template <typename T>
concept CanExtractResource = requires { typename ExtractResourcePlugin<T>; };
static_assert(extract_component<A> && extract_component<Combined> && extract_component<FilteredCopy>);
static_assert(extract_resource<PlainResource> && extract_resource<Summary> && extract_resource<OptionalResource>);
static_assert(CanExtractComponent<Combined> && CanExtractResource<ResourceOutput>);
static_assert(CanExtractComponent<ContextComponent> && CanExtractResource<ContextResource>);
static_assert(!extract_component<MutableContextComponent> && !CanExtractComponent<MutableContextComponent>);
static_assert(!extract_resource<MutableContextResource> && !CanExtractResource<MutableContextResource>);
static_assert(!extract_component<WritableSource> && !CanExtractComponent<WritableSource>);
static_assert(!extract_resource<WritableResource> && !CanExtractResource<WritableResource>);
static_assert(!extract_component<MissingSource> && !extract_component<MissingFilter> && !extract_resource<MissingParam>);
static_assert(!extract_component<MissingSync> && !extract_resource<MissingResourceSync>);
static_assert(!extract_component<WrongExtractReturn> && !extract_resource<WrongSyncReturn>);
static_assert(!extract_component<WrongSharedSource> && !extract_component<InvalidFilter>);
static_assert(!extract_component<InvalidComponentParam>);
static_assert(extract_component<ConstRefComponent> && CanExtractComponent<ConstRefComponent>);
static_assert(extract_component<OptItemComponent> && CanExtractComponent<OptItemComponent>);
static_assert(!extract_component<WrongOptDescriptorComponent>);
static_assert(epix::ecs::iterable_query<const A&> && !epix::ecs::iterable_query<const A&, ArgumentFilter> &&
              epix::ecs::iterable_query<const A&, ArgumentFilter, int> && !epix::ecs::iterable_query<const A&, int>);
static_assert(!extract_component<NeedsFilterArgument> && !extract_resource<WrongSharedParam>);

std::optional<epix::ecs::Entity> paired_target(const epix::app::App& source, const epix::app::App& target,
                                               epix::ecs::Entity id) {
    return source.world().get_entity(id)
        .and_then([](const auto& ref) { return ref.template get<TargetEntities>(); })
        .and_then([&](const auto& links) { return links.get().get(target.world().id()); });
}
}  // namespace

TEST(extract, same_component_inputs_create_and_sync_and_withdraw_when_required_param_is_missing) {
    using namespace epix;
    using namespace fx;
    auto main = app::App::create();
    main.add_sub_app(extract::ExtractSchedule);
    auto& target = main.sub_app_mut(extract::ExtractSchedule);
    target.add_plugins(extract::ExtractPlugin{});
    target.add_plugins(extract::ExtractComponentPlugin<A>{}, extract::ExtractComponentPlugin<Combined>{},
                       extract::ExtractResourcePlugin<Count>{});
    target.add_plugins(extract::ExtractComponentPlugin<Combined>{});  // The update below must sync only once.
    main.world_mut().insert_resource(Scale{2});
    auto a = main.world_mut().spawn(A{3}, B{7}).id();
    auto b = main.world_mut().spawn(A{5}, B{2}).id();
    const int initial_creations = combined_creations.load();
    target.extract(main);
    EXPECT_EQ(combined_creations.load(), initial_creations + 2);

    auto target_for = [&](auto id) { return paired_target(main, target, id).value(); };
    auto ta = target_for(a);
    auto tb = target_for(b);
    ASSERT_NE(ta, tb);
    ASSERT_TRUE(target.world().entity(ta).get<Combined>());
    EXPECT_EQ(target.world().entity(ta).get<Combined>()->get().value, 20);
    EXPECT_EQ(target.world().resource<Count>().value, 2);
    EXPECT_EQ(target.world().entity(ta).get<extract::SourceEntity>()->get().id(), a);

    target.world_mut().entity_mut(ta).remove<A>(); // default copy must recover even if source unchanged
    target.extract(main);
    EXPECT_EQ(target.world().entity(ta).get<A>()->get().x, 3);
    auto combined = [&]() -> const Combined& { return target.world().entity(ta).get<Combined>().value().get(); };
    main.world_mut().entity_mut(a).insert(B{8});  // B alone changes.
    target.extract(main);
    EXPECT_EQ(combined().value, 22);
    EXPECT_EQ(combined().syncs, 1);
    main.world_mut().resource_mut<Scale>().x = 3;  // Scale alone changes.
    target.extract(main);
    EXPECT_EQ(combined().value, 33);
    EXPECT_EQ(combined().syncs, 2);
    main.world_mut().entity_mut(a).insert(A{4});  // A alone changes.
    target.extract(main);
    EXPECT_EQ(combined().value, 36);
    EXPECT_EQ(combined().syncs, 3);
    EXPECT_EQ(combined_creations.load(), initial_creations + 2);  // sync never calls extract.

    main.world_mut().remove_resource<Scale>();
    main.world_mut().entity_mut(a).insert(A{10});
    main.world_mut().entity_mut(b).remove<B>();
    target.extract(main);
    EXPECT_FALSE(target.world().entity(ta).get<Combined>());
    EXPECT_FALSE(target.world().entity(tb).get<Combined>());
    EXPECT_EQ(target.world().entity(tb).get<A>()->get().x, 5);
    EXPECT_EQ(combined_creations.load(), initial_creations + 2);
    main.world_mut().insert_resource(Scale{4});
    target.extract(main);
    EXPECT_EQ(combined().value, 72);
    EXPECT_EQ(combined().syncs, 0);
    EXPECT_EQ(combined_creations.load(), initial_creations + 3);
    target.extract(main);
    EXPECT_EQ(combined().syncs, 0);

    main.world_mut().entity_mut(a).remove<B>();
    target.extract(main);
    EXPECT_FALSE(target.world().entity(ta).get<Combined>());
    EXPECT_TRUE(target.world().entity(ta).get<A>());
    main.world_mut().entity_mut(b).despawn();
    target.extract(main);
    EXPECT_FALSE(target.world().get_entity(tb));
    EXPECT_EQ(target.world().resource<Count>().value, 1);
}


TEST(extract, resource_sync_preserves_move_only_state_and_recreates_after_withdrawal) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    auto without_extract_plugin = app::App::create();
    EXPECT_THROW(without_extract_plugin.add_plugins(extract::ExtractResourcePlugin<ResourceOutput>{}), std::logic_error);
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractResourcePlugin<ResourceOutput>{});
    target.add_plugins(extract::ExtractResourcePlugin<ResourceOutput>{});
    const int initial_creations = resource_creations.load();
    source.world_mut().insert_resource(SourceResource{11});
    target.extract(source);
    ASSERT_TRUE(target.world().get_resource<ResourceOutput>());
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 11);
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 0);
    EXPECT_EQ(resource_creations.load(), initial_creations + 1);
    const auto* cache = target.resource<ResourceOutput>().value.get();
    source.world_mut().resource_mut<SourceResource>().value = 22;
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 11);  // not a source borrow
    target.extract(source);
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 22);
    EXPECT_EQ(target.resource<ResourceOutput>().value.get(), cache);
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 1);
    target.extract(source);
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 1);
    EXPECT_EQ(resource_creations.load(), initial_creations + 1);

    source.world_mut().remove_resource<SourceResource>();
    target.extract(source);
    EXPECT_FALSE(target.world().get_resource<ResourceOutput>());
    source.world_mut().insert_resource(SourceResource{33});
    target.extract(source);
    ASSERT_TRUE(target.world().get_resource<ResourceOutput>());
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 33);
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 0);
    EXPECT_EQ(resource_creations.load(), initial_creations + 2);
    target.world_mut().remove_resource<ResourceOutput>();
    target.extract(source);  // Unchanged source still restores a missing output.
    ASSERT_TRUE(target.world().get_resource<ResourceOutput>());
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 33);
    EXPECT_EQ(resource_creations.load(), initial_creations + 3);
}

TEST(extract, stable_filter_controls_only_its_output_and_false_policy_reads_stable_source) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{});
    target.add_plugins(extract::ExtractComponentPlugin<A>{}, extract::ExtractComponentPlugin<FilteredCopy>{});
    const auto id = source.world_mut().spawn(A{17}, Selected{}).id();
    target.extract(source);
    const auto dst = paired_target(source, target, id).value();
    auto output = [&] { return target.world().entity(dst).get<FilteredCopy>(); };
    ASSERT_TRUE(output());
    target.world_mut().entity_mut(dst).insert(FilteredCopy{99});
    target.extract(source);
    EXPECT_EQ(output()->get().value, 17);
    source.world_mut().entity_mut(id).remove<Selected>();
    target.extract(source);
    EXPECT_FALSE(output());
    EXPECT_TRUE(target.world().entity(dst).get<A>());
    source.world_mut().entity_mut(id).insert(Selected{});
    target.extract(source);
    EXPECT_EQ(paired_target(source, target, id), dst);
    ASSERT_TRUE(output());
    EXPECT_EQ(output()->get().value, 17);
}

TEST(extract, stale_target_and_recycled_source_do_not_reuse_old_identity) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{});
    target.add_plugins(extract::ExtractComponentPlugin<A>{});
    const auto first = source.world_mut().spawn(A{3}).id();
    target.extract(source);
    auto mapped = [&](auto id) { return paired_target(source, target, id); };
    const auto old = mapped(first).value();
    target.world_mut().entity_mut(old).despawn();
    target.extract(source);
    const auto repaired = mapped(first).value();
    EXPECT_NE(old, repaired);
    EXPECT_EQ(target.world().entity(repaired).get<extract::SourceEntity>()->get().id(), first);
    source.world_mut().entity_mut(first).despawn();
    const auto next = source.world_mut().spawn(A{6}).id();
    ASSERT_NE(next, first);
    ASSERT_EQ(next.index, first.index);
    target.extract(source);
    EXPECT_FALSE(mapped(first));
    EXPECT_FALSE(target.world().get_entity(repaired));
    const auto replacement = mapped(next).value();
    EXPECT_NE(replacement, repaired);
    EXPECT_EQ(target.world().entity(replacement).get<A>()->get().x, 6);
}

TEST(extract, rejecting_another_world_releases_proxy_and_preserves_pair) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto wrong = app::App::create();
    ASSERT_NE(source.world().id(), wrong.world().id());
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{});
    target.add_plugins(extract::ExtractComponentPlugin<A>{});
    const auto id = source.world_mut().spawn(A{4}).id();
    const auto wrong_id = wrong.world_mut().spawn(A{90}).id();
    target.extract(source);
    const auto dst = paired_target(source, target, id).value();
    bool source_flushed = false;
    bool wrong_flushed = false;
    source.world_mut().command_queue().push([&, id](ecs::World& world) {
        source_flushed = true;
        world.entity_mut(id).insert(A{8});
    });
    wrong.world_mut().command_queue().push([&](ecs::World&) { wrong_flushed = true; });
    const auto source_tick = source.world().change_tick();
    const auto wrong_tick = wrong.world().change_tick();
    const auto target_tick = target.world().change_tick();

    ASSERT_NO_THROW(target.extract(wrong));
    EXPECT_FALSE(target.world().get_resource<app::ExtractedWorld>());
    EXPECT_FALSE(source_flushed);
    EXPECT_FALSE(wrong_flushed);
    EXPECT_EQ(source.world().change_tick(), source_tick);
    EXPECT_EQ(wrong.world().change_tick(), wrong_tick);
    EXPECT_EQ(target.world().change_tick(), target_tick);
    EXPECT_FALSE(paired_target(wrong, target, wrong_id));
    EXPECT_EQ(paired_target(source, target, id), dst);
    const auto reverse = target.world().entity(dst).get<extract::SourceEntity>();
    ASSERT_TRUE(reverse);
    EXPECT_EQ(reverse->get().id(), id);
    EXPECT_EQ(reverse->get().world(), source.world().id());
    EXPECT_EQ(target.world().entity(dst).get<A>()->get().x, 4);
    // The source world identity and the initialized queries follow App move.
    const auto source_id = source.world().id();
    auto moved = std::move(source);
    ASSERT_EQ(moved.world().id(), source_id);
    ASSERT_NO_THROW(target.extract(moved));
    EXPECT_TRUE(source_flushed);
    EXPECT_FALSE(wrong_flushed);
    EXPECT_FALSE(target.world().get_resource<app::ExtractedWorld>());
    EXPECT_EQ(paired_target(moved, target, id), dst);
    EXPECT_EQ(target.world().entity(dst).get<A>()->get().x, 8);
}

TEST(extract, plugin_add_is_idempotent_after_initial_publication) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    const auto src = source.world_mut().spawn(A{2}).id();
    target.extract(source);
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    ASSERT_NO_THROW(target.add_plugins(extract::ExtractPlugin{}));
    source.world_mut().entity_mut(src).insert(A{4});
    target.extract(source);
    EXPECT_EQ(paired_target(source, target, src), dst);
    EXPECT_EQ(target.world().entity(*dst).get<A>().value().get().x, 4);
}

TEST(extract, default_resource_copies_changes_and_restores_missing_target) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractResourcePlugin<PlainResource>{});
    target.extract(source);
    EXPECT_FALSE(target.get_resource<PlainResource>());

    source.world_mut().insert_resource(PlainResource{5});
    target.extract(source);
    ASSERT_TRUE(target.get_resource<PlainResource>());
    EXPECT_EQ(target.resource<PlainResource>().value, 5);
    target.resource_mut<PlainResource>().value = 6;
    target.extract(source);
    EXPECT_EQ(target.resource<PlainResource>().value, 6);  // No source change: do not copy.

    source.resource_mut<PlainResource>().value = 9;
    target.extract(source);
    EXPECT_EQ(target.resource<PlainResource>().value, 9);
    target.world_mut().remove_resource<PlainResource>();
    target.extract(source);
    ASSERT_TRUE(target.get_resource<PlainResource>());
    EXPECT_EQ(target.resource<PlainResource>().value, 9);
    source.world_mut().remove_resource<PlainResource>();
    target.extract(source);
    EXPECT_FALSE(target.get_resource<PlainResource>());
    source.world_mut().insert_resource(PlainResource{10});
    target.extract(source);
    EXPECT_EQ(target.resource<PlainResource>().value, 10);
}

TEST(extract, resource_combines_readonly_inputs_and_sees_new_source_archetypes) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                       extract::ExtractResourcePlugin<Summary>{});
    source.world_mut().insert_resource(Scale{2});
    source.world_mut().insert_resource(Offset{1});
    source.world_mut().spawn(A{3});
    target.extract(source);
    ASSERT_TRUE(target.get_resource<Summary>());
    EXPECT_EQ(target.resource<Summary>().value, 7);

    const auto late = source.world_mut().spawn(A{4}, Late{}).id();  // New matching archetype after initialization.
    target.extract(source);
    EXPECT_EQ(target.resource<Summary>().value, 15);
    const auto dst = paired_target(source, target, late);
    ASSERT_TRUE(dst);
    EXPECT_EQ(target.world().entity(*dst).get<A>().value().get().x, 4);
    source.resource_mut<Scale>().x = 3;
    target.extract(source);
    EXPECT_EQ(target.resource<Summary>().value, 22);
    source.resource_mut<Offset>().x = 5;
    target.extract(source);
    EXPECT_EQ(target.resource<Summary>().value, 26);
    source.world_mut().remove_resource<Scale>();
    source.world_mut().entity_mut(late).insert(A{5});
    target.extract(source);
    EXPECT_FALSE(target.get_resource<Summary>());
    source.world_mut().insert_resource(Scale{2});
    target.extract(source);
    EXPECT_EQ(target.resource<Summary>().value, 21);
}

TEST(extract, deferred_creation_and_withdrawal_but_existing_sync_is_immediate) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                       extract::ExtractResourcePlugin<ResourceOutput>{});
    auto& config = target.schedules().schedule_mut(extract::ExtractSchedule).default_schedule_config();
    config.auto_insert_apply_deferred = false;
    config.apply_final_deferred = false;
    target.add_systems(PublishExtract, ecs::into([](ecs::World& world) {
        world.resource_mut<ecs::Schedules>().schedule_mut(extract::ExtractSchedule).apply_deferred(world);
    }));
    const auto src = source.world_mut().spawn(A{3}).id();
    using SourceLinks = ecs::Query<ecs::Item<ecs::Entity, const extract::TargetEntities&>>;
    std::optional<ecs::Entity> observed_pair;
    target.add_systems(extract::ExtractSchedule, ecs::into(
        [&](ecs::WorldId destination, app::Extract<SourceLinks> links, ecs::Query<const extract::SourceEntity&> markers) {
            const auto entry = links.get(src);
            if (!entry) return;
            observed_pair = std::get<1>(*entry).get(destination);
            if (!observed_pair) return;
            const auto marker = markers.get(*observed_pair);
            ASSERT_TRUE(marker);
            EXPECT_EQ(marker->get().id(), src);
            EXPECT_EQ(marker->get().world(), source.world().id());
        }));
    source.world_mut().insert_resource(SourceResource{11});
    target.extract(source);
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    EXPECT_EQ(observed_pair, dst);  // Both components were readable inside ExtractSchedule.
    EXPECT_FALSE(target.world().entity(*dst).get<A>());
    const auto marker = target.world().entity(*dst).get<extract::SourceEntity>();
    ASSERT_TRUE(marker);
    EXPECT_EQ(marker->get().id(), src);
    EXPECT_EQ(marker->get().world(), source.world().id());
    EXPECT_FALSE(target.get_resource<ResourceOutput>());

    source.world_mut().entity_mut(src).insert(A{7});
    source.resource_mut<SourceResource>().value = 22;
    ASSERT_TRUE(target.run_schedule(PublishExtract));
    EXPECT_EQ(paired_target(source, target, src), dst);
    EXPECT_EQ(target.world().entity(*dst).get<A>().value().get().x, 3);
    ASSERT_TRUE(target.get_resource<ResourceOutput>());
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 11);

    const int created = resource_creations.load();
    target.extract(source);
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());
    EXPECT_EQ(target.world().entity(*dst).get<A>().value().get().x, 7);
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 22);
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 1);
    EXPECT_EQ(resource_creations.load(), created);
    ASSERT_TRUE(target.run_schedule(PublishExtract));
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 1);

    source.world_mut().entity_mut(src).remove<A>();
    source.world_mut().remove_resource<SourceResource>();
    target.extract(source);
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());
    EXPECT_TRUE(target.world().entity(*dst).get<A>());
    EXPECT_TRUE(target.get_resource<ResourceOutput>());
    ASSERT_TRUE(target.run_schedule(PublishExtract));
    EXPECT_FALSE(target.world().get_entity(*dst));
    EXPECT_FALSE(target.get_resource<ResourceOutput>());

    // Re-adding an extractable component after the empty target entity was
    // auto-despawned creates a fresh paired entity after deferred publication.
    source.world_mut().entity_mut(src).insert(A{9});
    source.world_mut().insert_resource(SourceResource{33});
    target.extract(source);
    const auto repaired = paired_target(source, target, src);
    ASSERT_TRUE(repaired);
    EXPECT_NE(repaired, dst);
    EXPECT_FALSE(target.world().entity(*repaired).get<A>());
    EXPECT_FALSE(target.get_resource<ResourceOutput>());
    ASSERT_TRUE(target.run_schedule(PublishExtract));
    ASSERT_TRUE(target.world().entity(*repaired).get<A>());
    ASSERT_TRUE(target.get_resource<ResourceOutput>());
    EXPECT_EQ(target.world().entity(*repaired).get<A>()->get().x, 9);
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 33);
}

TEST(extract, wrapper_noop_does_not_mark_changed_and_raw_sync_does) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<FilteredCopy>{},
                       extract::ExtractResourcePlugin<OptionalResource>{});
    const auto src = source.world_mut().spawn(A{4}, Selected{}).id();
    target.extract(source);  // An empty optional source is still a valid Param.
    ASSERT_TRUE(target.get_resource<OptionalResource>());
    EXPECT_EQ(target.resource<OptionalResource>().value, -1);
    std::vector<std::pair<bool, bool>> changed;
    auto observe = ecs::make_system_unique([&](ecs::Query<ecs::Ref<FilteredCopy>> copies, ecs::Res<OptionalResource> raw) {
        const auto copy = copies.single_ro();
        ASSERT_TRUE(copy);
        changed.emplace_back(copy->is_modified(), raw.is_modified());
    });
    observe->initialize(target.world_mut());
    ASSERT_TRUE(observe->run({}, target.world_mut()));
    target.extract(source);
    ASSERT_TRUE(observe->run({}, target.world_mut()));
    ASSERT_EQ(changed.size(), 2u);
    EXPECT_EQ(changed.back(), (std::pair{false, true}));

    source.world_mut().entity_mut(src).insert(A{9});
    source.world_mut().insert_resource(SourceResource{7});
    target.extract(source);
    EXPECT_EQ(target.resource<OptionalResource>().value, 7);
    ASSERT_TRUE(observe->run({}, target.world_mut()));
    EXPECT_EQ(changed.back(), (std::pair{true, true}));
    source.world_mut().remove_resource<SourceResource>();
    target.extract(source);
    ASSERT_TRUE(target.get_resource<OptionalResource>());
    EXPECT_EQ(target.resource<OptionalResource>().value, -1);
}

TEST(extract, extract_schedule_exception_is_logged_and_next_update_can_publish) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto& target = source.sub_app_or_insert(1);
    target.add_plugins(app::MainSchedulePlugin{}, extract::ExtractPlugin{});
    target.schedules().schedule_mut(extract::ExtractSchedule)
        .set_executor(std::make_unique<ecs::executors::SingleThreadExecutor>());
    target.world_mut().insert_resource(0);
    target.add_systems(app::Update, ecs::into([](ecs::ResMut<int> count) { ++*count; }));
    target.add_systems(extract::ExtractSchedule, ecs::into([](ecs::Local<int> attempts, ecs::Commands commands) {
        if (++*attempts == 1) throw std::runtime_error("test extraction system failure");
        commands.insert_resource(Recovered{*attempts});
    }));

    ASSERT_NO_THROW(target.extract(source));
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());
    EXPECT_FALSE(target.get_resource<Recovered>());
    ASSERT_TRUE(target.schedules().get_schedule(extract::ExtractSchedule));
    EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
    target.update();
    EXPECT_EQ(target.resource<int>(), 1);

    ASSERT_NO_THROW(target.extract(source));  // The failing producer was deferred, even though it queued nothing.
    EXPECT_FALSE(target.get_resource<Recovered>());
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());
    target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    EXPECT_FALSE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
    ASSERT_NO_THROW(target.extract(source));
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());
    ASSERT_TRUE(target.get_resource<Recovered>());
    EXPECT_EQ(target.resource<Recovered>().value, 2);  // Same system state after failure.
    target.update();
    EXPECT_EQ(target.resource<int>(), 2);
}

TEST(extract, reference_params_gate_first_pair_and_share_discovery_state_without_consuming_changes) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    const auto inits_before = context_inits.load();
    const auto fetches_before = context_fetches.load();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<ContextComponent>{},
                       extract::ExtractResourcePlugin<ContextResource>{});
    const auto src = source.world_mut().spawn(A{2}).id();
    target.extract(source);
    EXPECT_FALSE(paired_target(source, target, src));
    EXPECT_FALSE(target.get_resource<ContextResource>());
    EXPECT_EQ(context_inits.load() - inits_before, 2);
    EXPECT_EQ(context_fetches.load(), fetches_before);

    source.world_mut().insert_resource(ContextSettings{5});
    target.extract(source);
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    const auto component = [&] { return target.world().entity(*dst).get<ContextComponent>(); };
    ASSERT_TRUE(component());
    EXPECT_EQ(component()->get().value, 7);
    EXPECT_EQ(component()->get().validations, 4);  // Discovery and runtime both used this state twice.
    ASSERT_TRUE(target.get_resource<ContextResource>());
    EXPECT_EQ(target.resource<ContextResource>().value, 5);
    EXPECT_EQ(target.resource<ContextResource>().validations, 2);
    EXPECT_EQ(context_fetches.load() - fetches_before, 2);  // Only the formal systems fetched Param.

    source.world_mut().entity_mut(src).insert(A{10});
    source.world_mut().spawn(A{30});  // Force discovery to run in the same frame as an existing output's sync.
    source.resource_mut<ContextSettings>().value = 8;
    target.extract(source);
    ASSERT_TRUE(component());
    EXPECT_EQ(component()->get().value, 18);
    EXPECT_EQ(target.resource<ContextResource>().value, 8);
    EXPECT_EQ(context_inits.load() - inits_before, 2);

    source.world_mut().remove_resource<ContextSettings>();
    target.extract(source);
    EXPECT_FALSE(target.world().get_entity(*dst));
    EXPECT_FALSE(paired_target(source, target, src));
    EXPECT_FALSE(source.world().entity(src).get<extract::TargetEntities>());
    EXPECT_FALSE(target.get_resource<ContextResource>());
    source.world_mut().insert_resource(ContextSettings{20});
    target.extract(source);
    const auto repaired = paired_target(source, target, src);
    ASSERT_TRUE(repaired);
    EXPECT_NE(repaired, dst);
    const auto repaired_component = target.world().entity(*repaired).get<ContextComponent>();
    ASSERT_TRUE(repaired_component);
    EXPECT_EQ(repaired_component->get().value, 30);
}

TEST(extract, independent_targets_keep_reciprocal_links_across_trait_removal_repairs_and_moves) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto first = app::App::create();
    auto second = app::App::create();
    first.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                      extract::ExtractComponentPlugin<FilteredCopy>{});
    second.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    const auto src = source.world_mut().spawn(A{4}, Selected{}).id();
    first.extract(source);
    second.extract(source);
    const auto one = paired_target(source, first, src);
    const auto two = paired_target(source, second, src);
    ASSERT_TRUE(one);
    ASSERT_TRUE(two);
    EXPECT_TRUE(first.world().entity(*one).get<A>());
    EXPECT_TRUE(first.world().entity(*one).get<FilteredCopy>());
    const auto source_links = source.world().entity(src).get<extract::TargetEntities>();
    ASSERT_TRUE(source_links);
    EXPECT_EQ(source_links->get().entries().size(), 2u);
    EXPECT_EQ(source_links->get().get(first.world().id()), one);
    EXPECT_EQ(source_links->get().get(second.world().id()), two);
    const auto marker = second.world().entity(*two).get<extract::SourceEntity>();
    ASSERT_TRUE(marker);
    EXPECT_EQ(marker->get().world(), source.world().id());
    EXPECT_EQ(marker->get().id(), src);

    first.world_mut().entity_mut(*one).remove<FilteredCopy>();
    EXPECT_TRUE(second.world().entity(*two).get<A>());
    first.extract(source);
    EXPECT_EQ(paired_target(source, first, src), one);
    EXPECT_TRUE(first.world().entity(*one).get<FilteredCopy>());
    first.world_mut().entity_mut(*one).despawn();
    const auto unrelated = first.world_mut().spawn(B{70}).id();
    EXPECT_EQ(unrelated.index, one->index);
    EXPECT_NE(unrelated, *one);
    first.extract(source);
    const auto repaired = paired_target(source, first, src);
    ASSERT_TRUE(repaired);
    EXPECT_NE(repaired, one);
    EXPECT_EQ(first.world().entity(unrelated).get<B>()->get().x, 70);
    EXPECT_FALSE(first.world().entity(unrelated).get<A>());
    EXPECT_EQ(paired_target(source, second, src), two);
    EXPECT_EQ(second.world().entity(*two).get<A>()->get().x, 4);

    auto moved_first = std::move(first);
    auto moved_source = std::move(source);
    moved_source.world_mut().entity_mut(src).insert(A{6});
    moved_first.extract(moved_source);
    second.extract(moved_source);
    EXPECT_EQ(paired_target(moved_source, moved_first, src), repaired);
    EXPECT_EQ(paired_target(moved_source, second, src), two);
    EXPECT_EQ(moved_first.world().entity(*repaired).get<A>()->get().x, 6);
    EXPECT_EQ(second.world().entity(*two).get<A>()->get().x, 6);

    moved_source.world_mut().entity_mut(src).despawn();
    moved_first.extract(moved_source);
    EXPECT_FALSE(moved_first.world().get_entity(*repaired));
    EXPECT_TRUE(second.world().get_entity(*two));
    second.extract(moved_source);
    EXPECT_FALSE(second.world().get_entity(*two));
}

TEST(extract, deferred_publication_never_retargets_a_recycled_entity) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    auto& schedule = target.schedules().schedule_mut(extract::ExtractSchedule);
    schedule.default_schedule_config().apply_final_deferred = false;
    const auto src = source.world_mut().spawn(A{5}).id();
    target.extract(source);
    const auto old = paired_target(source, target, src);
    ASSERT_TRUE(old);
    target.world_mut().entity_mut(*old).despawn();
    const auto unrelated = target.world_mut().spawn(B{9}).id();
    ASSERT_EQ(unrelated.index, old->index);
    ASSERT_NE(unrelated, *old);
    target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    EXPECT_FALSE(target.world().entity(unrelated).get<A>());
    target.extract(source);
    const auto repaired = paired_target(source, target, src);
    ASSERT_TRUE(repaired);
    EXPECT_NE(repaired, old);
    target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    EXPECT_EQ(target.world().entity(*repaired).get<A>()->get().x, 5);
    EXPECT_EQ(target.world().entity(unrelated).get<B>()->get().x, 9);
    EXPECT_FALSE(target.world().entity(unrelated).get<A>());

    // A missed boundary must not retire the old pair or discover a new one.
    // The old buffer remains owned by the schedule until the caller applies it.
    const auto gone = source.world_mut().spawn(A{7}).id();
    target.extract(source);
    const auto pending = paired_target(source, target, gone);
    ASSERT_TRUE(pending);
    EXPECT_FALSE(target.world().entity(*pending).get<A>());
    source.world_mut().entity_mut(gone).despawn();
    const auto late = source.world_mut().spawn(A{11}).id();
    bool source_flushed = false;
    source.world_mut().command_queue().push([&](ecs::World&) { source_flushed = true; });
    target.extract(source);
    EXPECT_FALSE(source_flushed);
    EXPECT_FALSE(paired_target(source, target, late));
    ASSERT_TRUE(target.world().get_entity(*pending));
    EXPECT_FALSE(target.world().entity(*pending).get<A>());
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());

    target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    ASSERT_TRUE(target.world().entity(*pending).get<A>());
    EXPECT_EQ(target.world().entity(*pending).get<A>()->get().x, 7);
    target.extract(source);
    EXPECT_TRUE(source_flushed);
    EXPECT_FALSE(target.world().get_entity(*pending));
    EXPECT_TRUE(paired_target(source, target, late));
    target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    EXPECT_FALSE(target.world().get_entity(*pending));
    EXPECT_FALSE(paired_target(source, target, gone));
}

TEST(extract, source_link_replacement_checks_final_pairs_and_each_target_consumes_its_own_removal) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto first = app::App::create();
    auto second = app::App::create();
    first.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    second.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    const auto src = source.world_mut().spawn(A{3}).id();
    first.extract(source);
    second.extract(source);
    const auto one = paired_target(source, first, src);
    const auto two = paired_target(source, second, src);
    ASSERT_TRUE(one);
    ASSERT_TRUE(two);

    // Insert replaces the component and runs its replace hook, but the final
    // value still names both live targets. Neither should be retired.
    auto replacement = source.world().entity(src).get<extract::TargetEntities>()->get();
    source.world_mut().entity_mut(src).insert(std::move(replacement));
    first.extract(source);
    second.extract(source);
    EXPECT_EQ(paired_target(source, first, src), one);
    EXPECT_EQ(paired_target(source, second, src), two);
    EXPECT_TRUE(first.world().get_entity(*one));
    EXPECT_TRUE(second.world().get_entity(*two));

    // Remove the source marker and also stop matching, to isolate retirement
    // from the discovery that would otherwise establish a fresh pair.
    source.world_mut().entity_mut(src).remove<extract::TargetEntities>();
    source.world_mut().entity_mut(src).remove<A>();
    first.extract(source);
    EXPECT_FALSE(first.world().get_entity(*one));
    EXPECT_TRUE(second.world().get_entity(*two));
    second.extract(source);
    EXPECT_FALSE(second.world().get_entity(*two));
    EXPECT_TRUE(source.world().get_entity(src));
    EXPECT_FALSE(paired_target(source, first, src));
    EXPECT_FALSE(paired_target(source, second, src));
}

TEST(extract, missed_resource_boundary_skips_invalidation_until_its_own_run) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractResourcePlugin<ResourceOutput>{});
    auto& config = target.schedules().schedule_mut(extract::ExtractSchedule).default_schedule_config();
    config.apply_final_deferred = false;
    auto apply = [&] {
        target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    };
    source.world_mut().insert_resource(SourceResource{12});
    target.extract(source);
    EXPECT_FALSE(target.get_resource<ResourceOutput>());
    source.world_mut().remove_resource<SourceResource>();
    target.extract(source);  // Rejected, so the old write is still unpublished and untouched.
    EXPECT_FALSE(target.get_resource<ResourceOutput>());
    apply();
    ASSERT_TRUE(target.get_resource<ResourceOutput>());
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 12);
    target.extract(source);
    EXPECT_TRUE(target.get_resource<ResourceOutput>());
    apply();
    EXPECT_FALSE(target.get_resource<ResourceOutput>());

    source.world_mut().insert_resource(SourceResource{34});
    target.extract(source);
    apply();
    ASSERT_TRUE(target.get_resource<ResourceOutput>());
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 34);
}

TEST(extract, source_world_commands_are_flushed_before_first_pair_validation) {
    using namespace epix;
    using namespace fx;
    enum class Invalidate { required_param, source_component, membership_filter };
    for (const auto invalidated : {Invalidate::required_param, Invalidate::source_component,
                                    Invalidate::membership_filter}) {
        SCOPED_TRACE(static_cast<int>(invalidated));
        auto source = app::App::create();
        auto target = app::App::create();
        target.add_plugins(extract::ExtractPlugin{});
        if (invalidated == Invalidate::membership_filter) {
            target.add_plugins(extract::ExtractComponentPlugin<FilteredCopy>{});
        } else {
            target.add_plugins(extract::ExtractComponentPlugin<Combined>{});
        }
        source.world_mut().insert_resource(Scale{2});
        if (invalidated != Invalidate::required_param) {
            // Warm the source-side queue in these cases. Even with the queue
            // resource already installed, a backlink insertion can flush.
            const auto warm = source.world_mut().spawn(A{1}, B{1}, Selected{}).id();
            target.extract(source);
            ASSERT_TRUE(paired_target(source, target, warm));
            source.world_mut().entity_mut(warm).despawn();
        }
        const auto src = source.world_mut().spawn(A{3}, B{4}, Selected{}).id();
        bool applied = false;
        source.world_mut().command_queue().push([src, invalidated, &applied](ecs::World& world) {
            applied = true;
            switch (invalidated) {
                case Invalidate::required_param: world.remove_resource<Scale>(); break;
                case Invalidate::source_component: world.entity_mut(src).remove<B>(); break;
                case Invalidate::membership_filter: world.entity_mut(src).remove<Selected>(); break;
            }
        });
        target.extract(source);
        EXPECT_TRUE(applied);
        ASSERT_TRUE(source.world().get_entity(src));
        EXPECT_FALSE(paired_target(source, target, src));
        switch (invalidated) {
            case Invalidate::required_param: source.world_mut().insert_resource(Scale{2}); break;
            case Invalidate::source_component: source.world_mut().entity_mut(src).insert(B{4}); break;
            case Invalidate::membership_filter: source.world_mut().entity_mut(src).insert(Selected{}); break;
        }
        target.extract(source);
        const auto peer = paired_target(source, target, src);
        ASSERT_TRUE(peer);
        if (invalidated == Invalidate::membership_filter) {
            const auto output = target.world().entity(*peer).get<FilteredCopy>();
            ASSERT_TRUE(output);
            EXPECT_EQ(output->get().value, 3);
        } else {
            const auto output = target.world().entity(*peer).get<Combined>();
            ASSERT_TRUE(output);
            EXPECT_EQ(output->get().value, 14);
        }
    }
}

TEST(extract, custom_deferred_producers_need_an_apply_boundary_even_with_an_empty_buffer) {
    using namespace epix;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{});
    target.schedules().schedule_mut(extract::ExtractSchedule).default_schedule_config().apply_final_deferred = false;
    auto apply = [&] {
        target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    };
    int plain_runs = 0;
    target.add_systems(extract::ExtractSchedule, ecs::into([&](ecs::WorldId) { ++plain_runs; }));
    target.extract(source);
    target.extract(source);
    EXPECT_EQ(plain_runs, 2);  // No deferred producer ran, so nothing blocks the next Extract.

    int deferred_runs = 0;
    int effects = 0;
    target.add_systems(extract::ExtractSchedule, ecs::into([&](ecs::Commands commands) {
        if (++deferred_runs == 1) commands.queue([&](ecs::World&) { ++effects; });
    }));
    target.extract(source);
    ASSERT_EQ(deferred_runs, 1);
    target.extract(source);
    EXPECT_EQ(deferred_runs, 1);
    EXPECT_EQ(plain_runs, 3);
    EXPECT_EQ(effects, 0);
    apply();
    EXPECT_EQ(effects, 1);
    target.extract(source);
    EXPECT_EQ(deferred_runs, 2);
    target.extract(source);  // Run 2 accepted Commands but enqueued nothing.
    EXPECT_EQ(deferred_runs, 2);
    EXPECT_FALSE(target.get_resource<app::ExtractedWorld>());
    apply();
    target.extract(source);
    EXPECT_EQ(deferred_runs, 3);
    EXPECT_EQ(effects, 1);
    apply();
}

TEST(extract, a_skipped_run_does_not_consume_source_changes_or_param_state) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<ContextComponent>{});
    target.schedules().schedule_mut(extract::ExtractSchedule).default_schedule_config().apply_final_deferred = false;
    auto apply = [&] {
        target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    };
    source.world_mut().insert_resource(ContextSettings{5});
    const auto src = source.world_mut().spawn(A{2}).id();
    target.extract(source);
    apply();
    const auto pair = paired_target(source, target, src);
    ASSERT_TRUE(pair);
    auto output = [&] { return target.world().entity(*pair).get<ContextComponent>(); };
    ASSERT_TRUE(output());
    const auto first_validations = output()->get().validations;
    EXPECT_EQ(output()->get().value, 7);

    target.extract(source);  // No structural output work, but a deferred producer ran.
    const auto fetches_before_skip = context_fetches.load();
    source.world_mut().entity_mut(src).insert(A{10});
    source.resource_mut<ContextSettings>().value = 8;
    const auto tick_before_skip = source.world().change_tick();
    target.extract(source);
    EXPECT_EQ(source.world().change_tick(), tick_before_skip);
    EXPECT_EQ(context_fetches.load(), fetches_before_skip);
    EXPECT_EQ(paired_target(source, target, src), pair);
    ASSERT_TRUE(output());
    EXPECT_EQ(output()->get().value, 7);
    EXPECT_EQ(output()->get().validations, first_validations);

    apply();
    target.extract(source);
    EXPECT_EQ(paired_target(source, target, src), pair);
    ASSERT_TRUE(output());
    EXPECT_EQ(output()->get().value, 18);  // Existing Out syncs in this run, before deferred application.
    EXPECT_EQ(output()->get().validations, first_validations + 2);
    EXPECT_EQ(context_fetches.load(), fetches_before_skip + 1);
    apply();
}

TEST(extract, source_entity_equality_and_hash) {
    using namespace epix;

    // Construct matching and differing SourceEntity instances through real extract runs.
    auto src_a = app::App::create();
    auto src_b = app::App::create();
    auto dst_a = app::App::create();
    auto dst_b = app::App::create();
    dst_a.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    dst_b.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    const auto s1 = src_a.world_mut().spawn(A{1}).id();
    const auto s2 = src_a.world_mut().spawn(A{2}).id();
    const auto s3 = src_b.world_mut().spawn(A{3}).id();
    dst_a.extract(src_a);
    dst_b.extract(src_b);

    const auto& m1 = dst_a.world().entity(paired_target(src_a, dst_a, s1).value()).get<extract::SourceEntity>()->get();
    const auto& m2 = dst_a.world().entity(paired_target(src_a, dst_a, s2).value()).get<extract::SourceEntity>()->get();
    const auto& m3 = dst_b.world().entity(paired_target(src_b, dst_b, s3).value()).get<extract::SourceEntity>()->get();
    const auto m1_copy = m1;

    EXPECT_EQ(m1, m1_copy);
    EXPECT_NE(m1, m2);
    EXPECT_NE(m1, m3);
    EXPECT_NE(m1.world(), m3.world());
    EXPECT_NE(m1.id(), m2.id());

    std::unordered_map<extract::SourceEntity, int> map;
    map.emplace(m1, 10);
    map.emplace(m2, 20);
    map.emplace(m3, 30);
    EXPECT_EQ(map.at(m1_copy), 10);
    EXPECT_EQ(map.at(m2), 20);
    EXPECT_EQ(map.at(m3), 30);
}

TEST(extract, auto_despawns_target_only_when_last_extracted_component_is_withdrawn) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                       extract::ExtractComponentPlugin<FilteredCopy>{});
    const auto src = source.world_mut().spawn(A{7}, Selected{}).id();
    target.extract(source);
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    ASSERT_TRUE(target.world().entity(*dst).get<A>());
    ASSERT_TRUE(target.world().entity(*dst).get<FilteredCopy>());

    // Removing only FilteredCopy's membership keeps dst alive because A remains.
    source.world_mut().entity_mut(src).remove<Selected>();
    target.extract(source);
    EXPECT_EQ(paired_target(source, target, src), dst);
    ASSERT_TRUE(target.world().get_entity(*dst));
    EXPECT_TRUE(target.world().entity(*dst).get<A>());
    EXPECT_FALSE(target.world().entity(*dst).get<FilteredCopy>());

    // Removing A withdraws the last extracted component -> auto-despawn dst and clear TargetEntities.
    source.world_mut().entity_mut(src).remove<A>();
    target.extract(source);
    EXPECT_FALSE(target.world().get_entity(*dst));
    EXPECT_FALSE(paired_target(source, target, src));
    EXPECT_FALSE(source.world().entity(src).get<extract::TargetEntities>());

    // Pre-populated target component before first publish is counted as newly synced.
    source.world_mut().entity_mut(src).insert(A{9});
    target.extract(source);
    const auto next = paired_target(source, target, src);
    ASSERT_TRUE(next);
    target.world_mut().entity_mut(*next).insert(SwapRight{55});
    source.world_mut().entity_mut(src).insert(B{12});
    target.add_plugins(extract::ExtractComponentPlugin<SwapRight>{});
    target.extract(source);
    EXPECT_EQ(target.world().entity(*next).get<SwapRight>()->get().value, 12);
    source.world_mut().entity_mut(src).remove<A>();
    target.extract(source);
    ASSERT_TRUE(target.world().get_entity(*next));
    EXPECT_TRUE(target.world().entity(*next).get<SwapRight>());
    source.world_mut().entity_mut(src).remove<B>();
    target.extract(source);
    EXPECT_FALSE(target.world().get_entity(*next));
    EXPECT_FALSE(source.world().entity(src).get<extract::TargetEntities>());
}

TEST(extract, simultaneous_component_swap_preserves_target_entity_across_registration_orders) {
    using namespace epix;
    using namespace fx;
    for (const bool deferred : {false, true}) {
        for (const bool left_first : {true, false}) {
            SCOPED_TRACE(testing::Message() << "deferred=" << deferred << " left_first=" << left_first);
            auto source = app::App::create();
            auto target = app::App::create();
            target.add_plugins(extract::ExtractPlugin{});
            if (left_first) {
                target.add_plugins(extract::ExtractComponentPlugin<SwapLeft>{},
                                   extract::ExtractComponentPlugin<SwapRight>{});
            } else {
                target.add_plugins(extract::ExtractComponentPlugin<SwapRight>{},
                                   extract::ExtractComponentPlugin<SwapLeft>{});
            }
            if (deferred) {
                auto& config = target.schedules().schedule_mut(extract::ExtractSchedule).default_schedule_config();
                config.auto_insert_apply_deferred = false;
                config.apply_final_deferred       = false;
            }
            auto apply = [&] {
                if (deferred) {
                    target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
                }
            };

            const auto src = source.world_mut().spawn(A{10}).id();
            target.extract(source);
            apply();
            const auto dst = paired_target(source, target, src);
            ASSERT_TRUE(dst);
            ASSERT_TRUE(target.world().entity(*dst).get<SwapLeft>());
            EXPECT_EQ(target.world().entity(*dst).get<SwapLeft>()->get().value, 10);

            // Swap A -> B in the same frame: target identity must stay identical.
            source.world_mut().entity_mut(src).remove<A>();
            source.world_mut().entity_mut(src).insert(B{42});
            target.extract(source);
            apply();
            EXPECT_EQ(paired_target(source, target, src), dst);
            ASSERT_TRUE(target.world().get_entity(*dst));
            EXPECT_FALSE(target.world().entity(*dst).get<SwapLeft>());
            ASSERT_TRUE(target.world().entity(*dst).get<SwapRight>());
            EXPECT_EQ(target.world().entity(*dst).get<SwapRight>()->get().value, 42);

            // Withdrawing the remaining SwapRight despawns dst.
            source.world_mut().entity_mut(src).remove<B>();
            target.extract(source);
            apply();
            EXPECT_FALSE(target.world().get_entity(*dst));
            if (deferred) {
                // Reconciled on the next extract when apply_final_deferred was false.
                target.extract(source);
            }
            EXPECT_FALSE(paired_target(source, target, src));
            EXPECT_FALSE(source.world().entity(src).get<extract::TargetEntities>());
        }
    }
}

TEST(extract, target_entities_sbo_multi_target_overflow_copy_move_and_shrink) {
    using namespace epix;
    using namespace fx;

    extract::TargetEntities empty_links;
    EXPECT_TRUE(empty_links.entries().empty());
    EXPECT_FALSE(empty_links.get(ecs::WorldId{999}));

    auto source = app::App::create();
    std::vector<app::App> targets;
    for (int i = 0; i < 4; ++i) {
        targets.push_back(app::App::create());
        targets.back().add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    }

    const auto src = source.world_mut().spawn(A{11}).id();
    std::vector<ecs::Entity> peers;

    // 1 target: inline SBO=1 storage.
    targets[0].extract(source);
    peers.push_back(paired_target(source, targets[0], src).value());
    {
        const auto sbo_ref = source.world().entity(src).get<extract::TargetEntities>();
        ASSERT_TRUE(sbo_ref);
        EXPECT_EQ(sbo_ref->get().entries().size(), 1u);
        EXPECT_EQ(sbo_ref->get().get(targets[0].world().id()), peers[0]);
        EXPECT_FALSE(sbo_ref->get().get(targets[1].world().id()));

        extract::TargetEntities sbo_copy(sbo_ref->get());
        EXPECT_EQ(sbo_copy.get(targets[0].world().id()), peers[0]);
        auto* sbo_ptr = &sbo_copy;
        sbo_copy      = *sbo_ptr;
        extract::TargetEntities sbo_assign;
        sbo_assign = sbo_copy;
        EXPECT_EQ(sbo_assign.entries().size(), 1u);
        extract::TargetEntities sbo_moved(std::move(sbo_copy));
        EXPECT_EQ(sbo_moved.get(targets[0].world().id()), peers[0]);
        EXPECT_TRUE(sbo_copy.entries().empty());
        sbo_ptr   = &sbo_moved;
        sbo_moved = std::move(*sbo_ptr);
        sbo_assign = std::move(sbo_moved);
        EXPECT_EQ(sbo_assign.get(targets[0].world().id()), peers[0]);
    }

    // 2 -> 3 -> 4 targets: heap overflow + capacity doubling (2 -> 4).
    for (std::size_t i = 1; i < 4; ++i) {
        targets[i].extract(source);
        peers.push_back(paired_target(source, targets[i], src).value());
    }
    {
        const auto heap_ref = source.world().entity(src).get<extract::TargetEntities>();
        ASSERT_TRUE(heap_ref);
        EXPECT_EQ(heap_ref->get().entries().size(), 4u);
        for (std::size_t i = 0; i < 4; ++i) {
            EXPECT_EQ(heap_ref->get().get(targets[i].world().id()), peers[i]);
        }
        EXPECT_FALSE(heap_ref->get().get(source.world().id()));

        extract::TargetEntities heap_copy(heap_ref->get());
        EXPECT_EQ(heap_copy.entries().size(), 4u);
        extract::TargetEntities heap_assign;
        heap_assign = heap_copy;
        for (std::size_t i = 0; i < 4; ++i) {
            EXPECT_EQ(heap_assign.get(targets[i].world().id()), peers[i]);
        }
        extract::TargetEntities heap_moved(std::move(heap_copy));
        EXPECT_EQ(heap_moved.entries().size(), 4u);
        EXPECT_TRUE(heap_copy.entries().empty());
        heap_assign = std::move(heap_moved);
        EXPECT_EQ(heap_assign.entries().size(), 4u);
    }

    // Shrink 4 -> 3 -> 2 -> 1 (inline demotion) -> 0 via withdrawn target components.
    source.world_mut().entity_mut(src).remove<A>();
    targets[1].extract(source);
    EXPECT_EQ(source.world().entity(src).get<extract::TargetEntities>()->get().entries().size(), 3u);
    targets[3].extract(source);
    EXPECT_EQ(source.world().entity(src).get<extract::TargetEntities>()->get().entries().size(), 2u);
    targets[0].extract(source);
    {
        const auto shrunk_ref = source.world().entity(src).get<extract::TargetEntities>();
        ASSERT_TRUE(shrunk_ref);
        EXPECT_EQ(shrunk_ref->get().entries().size(), 1u);
        EXPECT_EQ(shrunk_ref->get().get(targets[2].world().id()), peers[2]);
    }
    targets[2].extract(source);
    EXPECT_FALSE(source.world().entity(src).get<extract::TargetEntities>());
}

TEST(extract, parallel_executors_and_multi_word_steady_state_preserve_identity_and_isolation) {
    using namespace epix;
    using namespace fx;

    for (const bool use_taskflow : {true, false}) {
        SCOPED_TRACE(testing::Message() << "use_taskflow=" << use_taskflow);
        auto source = app::App::create();
        auto target = app::App::create();
        target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                           extract::ExtractComponentPlugin<FilteredCopy>{},
                           extract::ExtractComponentPlugin<SwapLeft>{},
                           extract::ExtractComponentPlugin<SwapRight>{});
        auto& schedule = target.schedules().schedule_mut(extract::ExtractSchedule);
        if (use_taskflow) {
            schedule.set_executor(std::make_unique<ecs::executors::TaskflowExecutor>(4));
        } else {
            schedule.set_executor(std::make_unique<ecs::executors::MultithreadClassicExecutor>());
        }

        // Add a target-world writer touching B while SwapRight reads source B, verifying cross-world isolation.
        target.world_mut().spawn(B{1});
        int local_b_updates = 0;
        target.add_systems(extract::ExtractSchedule, ecs::into([&](ecs::Query<ecs::Mut<B>> local_bs) {
                               for (auto&& b : local_bs.iter()) b->x += 1;
                               ++local_b_updates;
                           }));

        std::vector<ecs::Entity> srcs;
        srcs.reserve(80);
        for (int i = 0; i < 80; ++i) {
            if (i % 2 == 0) {
                srcs.push_back(source.world_mut().spawn(A{i + 1}, Selected{}).id());
            } else {
                srcs.push_back(source.world_mut().spawn(A{i + 1}).id());
            }
        }

        // Frame 1: initial extraction across >64 entities (multiple bitset words).
        target.extract(source);
        std::vector<ecs::Entity> initial_dsts;
        initial_dsts.reserve(srcs.size());
        for (std::size_t i = 0; i < srcs.size(); ++i) {
            const auto dst = paired_target(source, target, srcs[i]);
            ASSERT_TRUE(dst);
            initial_dsts.push_back(*dst);
            EXPECT_EQ(target.world().entity(*dst).get<A>()->get().x, static_cast<int>(i + 1));
            EXPECT_EQ(target.world().entity(*dst).get<SwapLeft>()->get().value, static_cast<int>(i + 1));
            EXPECT_EQ(static_cast<bool>(target.world().entity(*dst).get<FilteredCopy>()), i % 2 == 0);
        }

        // Frame 2: steady-state unchanged frame exercises fast paths with zero structural changes.
        target.extract(source);
        for (std::size_t i = 0; i < srcs.size(); ++i) {
            EXPECT_EQ(paired_target(source, target, srcs[i]), initial_dsts[i]);
        }

        // Frame 3: swap A -> B on entities spanning both bitset words while retiring the last component on idx 5 & 71.
        source.world_mut().entity_mut(srcs[70]).remove<A>();
        source.world_mut().entity_mut(srcs[70]).remove<Selected>();
        source.world_mut().entity_mut(srcs[70]).insert(B{700});
        source.world_mut().entity_mut(srcs[5]).remove<A>();
        source.world_mut().entity_mut(srcs[71]).remove<A>();

        target.extract(source);
        EXPECT_EQ(paired_target(source, target, srcs[70]), initial_dsts[70]);
        ASSERT_TRUE(target.world().get_entity(initial_dsts[70]));
        EXPECT_FALSE(target.world().entity(initial_dsts[70]).get<A>());
        EXPECT_FALSE(target.world().entity(initial_dsts[70]).get<SwapLeft>());
        ASSERT_TRUE(target.world().entity(initial_dsts[70]).get<SwapRight>());
        EXPECT_EQ(target.world().entity(initial_dsts[70]).get<SwapRight>()->get().value, 700);

        EXPECT_FALSE(target.world().get_entity(initial_dsts[5]));
        EXPECT_FALSE(target.world().get_entity(initial_dsts[71]));
        EXPECT_FALSE(paired_target(source, target, srcs[5]));
        EXPECT_FALSE(paired_target(source, target, srcs[71]));
        EXPECT_EQ(local_b_updates, 3);
    }
}
