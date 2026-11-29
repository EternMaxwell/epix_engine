#include <epix/extract.hpp>
#include <gtest/gtest.h>

#include <atomic>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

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
struct FallibleControl {
    bool throw_extract = false;
    bool throw_sync    = false;
    std::optional<int> throw_extract_on_value;
    std::optional<int> throw_extract_on_nth_call;
    std::shared_ptr<std::atomic<int>> extract_attempts;
    std::shared_ptr<std::atomic<int>> extract_succeeded_first_value;
    std::shared_ptr<std::atomic<int>> extract_failed_value;
    std::shared_ptr<std::atomic<int>> sync_attempts;
};
struct FallibleB { int value; };
struct FilteredCopy { int value; };
struct GatedValue { int value; };
struct VoidComponentSync {};
struct CountedSource {};
struct PositiveA {};
template <class Filter>
struct ProbeCopy { int value; };
inline std::atomic<int> payload_fetches = 0;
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
// Validation modifies only local state, which makes repeated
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

template <>
struct WorldQuery<fx::CountedSource> : WorldQuery<const fx::A&> {};
template <>
struct QueryData<fx::CountedSource> : QueryData<const fx::A&> {
    static const fx::A& fetch(WorldQuery<const fx::A&>::Fetch& fetch, Entity e, TableRow row) {
        ++fx::payload_fetches;
        return QueryData<const fx::A&>::fetch(fetch, e, row);
    }
};
template <>
struct WorldQuery<fx::PositiveA> : WorldQuery<const fx::A&> {};
template <>
struct QueryFilter<fx::PositiveA> {
    static constexpr bool archetypal = false;
    static bool filter_fetch(WorldQuery<const fx::A&>::Fetch& fetch, Entity e, TableRow row) {
        return QueryData<const fx::A&>::fetch(fetch, e, row).x > 0;
    }
};
}  // namespace epix::ecs

namespace epix::extract {
using namespace fx;
template <>
struct ExtractComponent<GatedValue> : ExtractComponentBase {
    using Source = const A&;
    using Param = ecs::Res<Scale>;
    static std::optional<GatedValue> extract(const A& a, const Param& scale) {
        if (a.x < 0) return std::nullopt;
        return GatedValue{a.x * scale->x};
    }
    static std::expected<void, Remove> sync(ecs::Mut<GatedValue> out, const A& a, const Param& scale) {
        if (a.x < 0) return std::unexpected(Remove{});
        out->value = a.x * scale->x;
        return {};
    }
};
template <>
struct ExtractComponent<VoidComponentSync> : ExtractComponentBase {
    using Source = const A&;
    static std::optional<VoidComponentSync> extract(const A&);
    static void sync(VoidComponentSync&, const A&);
};
template <class F>
struct ExtractComponent<ProbeCopy<F>> : ExtractComponentBase {
    using Source = CountedSource;
    using Filter = F;
    static std::optional<ProbeCopy<F>> extract(const A& a) { return ProbeCopy<F>{a.x}; }
    static std::expected<void, Remove> sync(ProbeCopy<F>& out, const A& a) { out.value = a.x; return {}; }
};
template <>
struct ExtractComponent<Combined> : ExtractComponentBase {
    using Source = ecs::Item<ecs::Ref<A>, ecs::Ref<B>>;
    using Param = ecs::Res<Scale>;
    static std::optional<Combined> extract(const ecs::QueryItem<Source>& source, const Param& scale) {
        ++combined_creations;
        const auto& [a, b] = source;
        return Combined{(a->x + b->x) * scale->x};
    }
    static std::expected<void, Remove> sync(ecs::Mut<Combined> target, const ecs::QueryItem<Source>& source, const Param& scale) {
        const auto& [a, b] = source;
        if (!a.is_modified() && !a.is_added() && !b.is_modified() && !b.is_added() &&
            !scale.is_modified() && !scale.is_added()) return {};
        auto& current = target.get_mut();
        current.value = (a->x + b->x) * scale->x;
        ++current.syncs;
        return {};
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
    static std::optional<FilteredCopy> extract(const Source& source) { return FilteredCopy{source->x}; }
    static std::expected<void, Remove> sync(ecs::Mut<FilteredCopy> target, const Source& source) {
        if (target.get().value != source->x) target.get_mut().value = source->x;
        return {};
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
    static std::optional<ContextComponent> extract(const Source& data, const Context& context) {
        return ContextComponent{data->x + context.value, context.validations};
    }
    static std::expected<void, Remove> sync(ecs::Mut<ContextComponent> target, const Source& data, const Context& context) {
        if (data.is_modified()) target.get_mut() = {data->x + context.value, context.validations};
        return {};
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
    static std::optional<MutableContextComponent> extract(const A&, Context&);
    static std::expected<void, Remove> sync(MutableContextComponent&, const A&, Context&);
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
    static std::optional<WritableSource> extract(const A&);
    static std::expected<void, Remove> sync(WritableSource&, const A&);
};
template <>
struct ExtractResource<WritableResource> {
    using Param = ecs::ResMut<SourceResource>;
    static WritableResource extract(const Param&);
    static void sync(WritableResource&, const Param&);
};
template <>
struct ExtractComponent<MissingSource> : ExtractComponentBase {
    static std::optional<MissingSource> extract(const A&);
    static std::expected<void, Remove> sync(MissingSource&, const A&);
};
template <>
struct ExtractComponent<MissingFilter> {
    using Source = const A&;
    using Param  = std::tuple<>;
    static std::optional<MissingFilter> extract(const A&);
    static std::expected<void, Remove> sync(ecs::Mut<MissingFilter>, const A&);
};
template <>
struct ExtractResource<MissingParam> {
    static MissingParam extract(const ecs::Res<Scale>&);
    static void sync(MissingParam&, const ecs::Res<Scale>&);
};
template <>
struct ExtractComponent<MissingSync> : ExtractComponentBase {
    using Source = const A&;
    static std::optional<MissingSync> extract(const A&);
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
    static std::expected<void, Remove> sync(WrongExtractReturn&, const A&);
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
    static std::optional<WrongSharedSource> extract(const A&);
    static std::expected<void, Remove> sync(WrongSharedSource&, const B&);
};
template <>
struct ExtractComponent<InvalidFilter> : ExtractComponentBase {
    using Source = const A&;
    using Filter = int;
    static std::optional<InvalidFilter> extract(const A&);
    static std::expected<void, Remove> sync(InvalidFilter&, const A&);
};
template <>
struct ExtractComponent<InvalidComponentParam> : ExtractComponentBase {
    using Source = const A&;
    using Param = int;
    static std::optional<InvalidComponentParam> extract(const A&, const Param&);
    static std::expected<void, Remove> sync(InvalidComponentParam&, const A&, const Param&);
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
    static std::optional<NeedsFilterArgument> extract(const A&);
    static std::expected<void, Remove> sync(NeedsFilterArgument&, const A&);
};
template <>
struct ExtractComponent<ConstRefComponent> : ExtractComponentBase {
    using Source = const A&;
    static std::optional<ConstRefComponent> extract(const A&);
    static std::expected<void, Remove> sync(ecs::Mut<ConstRefComponent>, const A&);
};
template <>
struct ExtractComponent<OptItemComponent> : ExtractComponentBase {
    using Source = ecs::Opt<const A&>;
    static std::optional<OptItemComponent> extract(const std::optional<std::reference_wrapper<const A>>&);
    static std::expected<void, Remove> sync(ecs::Mut<OptItemComponent>, const std::optional<std::reference_wrapper<const A>>&);
};
template <>
struct ExtractComponent<WrongOptDescriptorComponent> : ExtractComponentBase {
    using Source = ecs::Opt<const A&>;
    static std::optional<WrongOptDescriptorComponent> extract(const ecs::Opt<const A&>&);
    static std::expected<void, Remove> sync(ecs::Mut<WrongOptDescriptorComponent>, const ecs::Opt<const A&>&);
};
template <>
struct ExtractComponent<SwapLeft> : ExtractComponentBase {
    using Source = ecs::Ref<A>;
    static std::optional<SwapLeft> extract(const Source& source) { return SwapLeft{source->x}; }
    static std::expected<void, Remove> sync(ecs::Mut<SwapLeft> target, const Source& source) { target.get_mut().value = source->x; return {}; }
};
template <>
struct ExtractComponent<SwapRight> : ExtractComponentBase {
    using Source = ecs::Ref<B>;
    static std::optional<SwapRight> extract(const Source& source) { return SwapRight{source->x}; }
    static std::expected<void, Remove> sync(ecs::Mut<SwapRight> target, const Source& source) { target.get_mut().value = source->x; return {}; }
};
template <>
struct ExtractComponent<FallibleB> : ExtractComponentBase {
    using Source = ecs::Ref<B>;
    using Param  = ecs::Res<FallibleControl>;
    static std::optional<FallibleB> extract(const Source& source, const Param& ctrl) {
        const int call_no = ctrl->extract_attempts ? (++(*ctrl->extract_attempts)) : 0;
        if (ctrl->throw_extract ||
            (ctrl->throw_extract_on_value && source->x == *ctrl->throw_extract_on_value) ||
            (ctrl->throw_extract_on_nth_call && call_no == *ctrl->throw_extract_on_nth_call)) {
            if (ctrl->extract_failed_value) ctrl->extract_failed_value->store(source->x);
            throw std::runtime_error("intentional extract failure");
        }
        if (ctrl->extract_succeeded_first_value) {
            int expected = -1;
            ctrl->extract_succeeded_first_value->compare_exchange_strong(expected, source->x);
        }
        return FallibleB{source->x};
    }
    static std::expected<void, Remove> sync(ecs::Mut<FallibleB> target, const Source& source, const Param& ctrl) {
        if (ctrl->sync_attempts) ++(*ctrl->sync_attempts);
        if (ctrl->throw_sync) {
            throw std::runtime_error("intentional sync failure");
        }
        if (source.is_added() || source.is_modified() || ctrl.is_added() || ctrl.is_modified()) {
            target.get_mut().value = source->x;
        }
        return {};
    }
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
static_assert(!extract_component<VoidComponentSync> && !CanExtractComponent<VoidComponentSync>);
static_assert(!extract_component<WrongSharedSource> && !extract_component<InvalidFilter>);
static_assert(!extract_component<InvalidComponentParam>);
static_assert(extract_component<ConstRefComponent> && CanExtractComponent<ConstRefComponent>);
static_assert(extract_component<OptItemComponent> && CanExtractComponent<OptItemComponent>);
static_assert(!extract_component<WrongOptDescriptorComponent>);
static_assert(epix::ecs::iterable_query<const A&> && !epix::ecs::iterable_query<const A&, ArgumentFilter> &&
              epix::ecs::iterable_query<const A&, ArgumentFilter, int> && !epix::ecs::iterable_query<const A&, int>);
static_assert(!extract_component<NeedsFilterArgument> && !extract_resource<WrongSharedParam>);

static_assert(epix::ecs::readonly_query_data<TargetEntity> && epix::ecs::readonly_query_data<SourceEntity>);
static_assert(std::same_as<epix::ecs::QueryItem<TargetEntity>, TargetEntity>);
static_assert(std::same_as<epix::ecs::QueryItem<SourceEntity>, SourceEntity>);

template <typename D>
auto read_mapping(const epix::app::App& app, epix::ecs::Entity entity) {
    const auto& world = app.world();
    return world.try_query<D>().and_then([&](auto&& state) { return state.query(world).get(entity); });
}

std::optional<epix::ecs::Entity> paired_target(const epix::app::App& source, const epix::app::App& target,
                                               epix::ecs::Entity id) {
    auto link = read_mapping<TargetEntity>(source, id);
    return link && link->world() == target.world().id() ? std::optional{link->id()} : std::nullopt;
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
    auto a = main.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{3}, B{7}).id();
    auto b = main.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{5}, B{2}).id();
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
    EXPECT_EQ(read_mapping<extract::SourceEntity>(target, ta)->id(), a);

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

TEST(extract, unmarked_sources_are_not_paired_or_fetched) {
    using namespace epix;
    using namespace fx;
    using Out = ProbeCopy<ecs::With<Selected>>;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<Out>{});
    const auto yes = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{8}, Selected{}).id();
    const auto no = source.world_mut().spawn(A{9}, Selected{}).id();
    const auto before = payload_fetches.load();
    target.extract(source);
    const auto peer = paired_target(source, target, yes);
    ASSERT_TRUE(peer);
    EXPECT_FALSE(paired_target(source, target, no));
    ASSERT_TRUE(target.world().entity(*peer).get<Out>());
    EXPECT_EQ(target.world().entity(*peer).get<Out>()->get().value, 8);
    EXPECT_EQ(payload_fetches.load() - before, 1);
}

TEST(extract, conditional_output_skips_withdraws_and_recreates_on_the_same_peer) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<GatedValue>{});
    auto& config = target.schedules().schedule_mut(extract::ExtractSchedule).default_schedule_config();
    config.auto_insert_apply_deferred = false;
    config.apply_final_deferred = false;
    auto apply = [&] { target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut()); };
    source.world_mut().insert_resource(Scale{2});
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{-1}).id();

    target.extract(source);
    const auto peer = paired_target(source, target, src).value();
    const auto out = [&] { return target.world().entity(peer).get<GatedValue>(); };
    apply();
    EXPECT_FALSE(out());  // nullopt: even after apply nothing was published.
    target.world_mut().entity_mut(peer).insert(Selected{});

    source.world_mut().entity_mut(src).insert(A{3});
    target.extract(source);
    EXPECT_FALSE(out());
    apply();
    ASSERT_TRUE(out());
    EXPECT_EQ(out()->get().value, 6);

    source.world_mut().entity_mut(src).insert(A{4});
    target.extract(source);
    EXPECT_EQ(out().value().get().value, 8);  // sync is immediate.
    apply();
    source.world_mut().entity_mut(src).insert(A{-1});
    target.extract(source);
    ASSERT_TRUE(out());  // Remove is deferred.
    apply();
    EXPECT_FALSE(out());
    EXPECT_TRUE(target.world().entity(peer).get<Selected>());
    EXPECT_EQ(paired_target(source, target, src), peer);

    source.world_mut().entity_mut(src).insert(A{7});
    target.extract(source);
    apply();
    EXPECT_EQ(out().value().get().value, 14);
    EXPECT_EQ(paired_target(source, target, src), peer);
}

TEST(extract, unmatched_manual_output_is_preserved_after_skip_or_explicit_withdrawal) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<GatedValue>{});
    source.world_mut().insert_resource(Scale{1});
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}).id();
    target.extract(source);
    const auto peer = paired_target(source, target, src).value();
    auto out = [&] { return target.world().entity(peer).get<GatedValue>(); };
    target.world_mut().entity_mut(peer).insert(GatedValue{31});
    target.extract(source);
    EXPECT_EQ(out().value().get().value, 31);  // Source has never matched.

    source.world_mut().entity_mut(src).insert(A{-1});
    target.extract(source);  // The matched hook may withdraw even a manually inserted Out.
    EXPECT_FALSE(out());
    source.world_mut().entity_mut(src).insert(A{2});
    target.extract(source);
    ASSERT_TRUE(out());
    source.world_mut().entity_mut(src).insert(A{-1});
    target.extract(source);
    EXPECT_FALSE(out());
    target.world_mut().entity_mut(peer).insert(GatedValue{41});
    source.world_mut().remove_resource<Scale>();
    target.extract(source);
    EXPECT_EQ(out().value().get().value, 41);  // Explicit Remove ended ownership.

    source.world_mut().insert_resource(Scale{2});
    source.world_mut().entity_mut(src).insert(A{5});
    target.extract(source);
    EXPECT_EQ(out().value().get().value, 10);
    target.world_mut().entity_mut(peer).remove<GatedValue>();
    source.world_mut().entity_mut(src).insert(A{-1});
    target.extract(source);  // No target Out; nullopt must release the old publication too.
    EXPECT_FALSE(out());
    target.world_mut().entity_mut(peer).insert(GatedValue{51});
    source.world_mut().entity_mut(src).remove<A>();
    target.extract(source);
    EXPECT_EQ(out().value().get().value, 51);
    EXPECT_EQ(paired_target(source, target, src), peer);
}

TEST(extract, row_filter_controls_output_independently_of_pairing) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<ProbeCopy<PositiveA>>{});
    const auto yes = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{1}).id();
    const auto no = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{-1}).id();
    target.extract(source);
    EXPECT_TRUE(target.world().entity(paired_target(source, target, yes).value()).get<ProbeCopy<PositiveA>>());
    EXPECT_FALSE(target.world().entity(paired_target(source, target, no).value()).get<ProbeCopy<PositiveA>>());
    source.world_mut().entity_mut(yes).insert(A{-1});
    source.world_mut().entity_mut(no).insert(A{1});
    target.extract(source);
    EXPECT_FALSE(target.world().entity(paired_target(source, target, yes).value()).get<ProbeCopy<PositiveA>>());
    EXPECT_TRUE(target.world().entity(paired_target(source, target, no).value()).get<ProbeCopy<PositiveA>>());
}

TEST(extract, stable_filter_controls_only_its_output_and_false_policy_reads_stable_source) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{});
    target.add_plugins(extract::ExtractComponentPlugin<A>{}, extract::ExtractComponentPlugin<FilteredCopy>{});
    const auto id = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{17}, Selected{}).id();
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
    const auto first = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{3}).id();
    target.extract(source);
    auto mapped = [&](auto id) { return paired_target(source, target, id); };
    const auto old = mapped(first).value();
    target.world_mut().entity_mut(old).despawn();
    target.extract(source);
    const auto repaired = mapped(first).value();
    EXPECT_NE(old, repaired);
    EXPECT_EQ(read_mapping<extract::SourceEntity>(target, repaired)->id(), first);
    source.world_mut().entity_mut(first).despawn();
    const auto next = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{6}).id();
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
    const auto id = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{4}).id();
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
    EXPECT_FALSE(source_flushed);
    EXPECT_FALSE(wrong_flushed);
    EXPECT_EQ(source.world().change_tick(), source_tick);
    EXPECT_EQ(wrong.world().change_tick(), wrong_tick);
    EXPECT_EQ(target.world().change_tick(), target_tick);
    EXPECT_FALSE(paired_target(wrong, target, wrong_id));
    EXPECT_EQ(paired_target(source, target, id), dst);
    const auto reverse = read_mapping<extract::SourceEntity>(target, dst);
    ASSERT_TRUE(reverse);
    EXPECT_EQ(reverse->id(), id);
    EXPECT_EQ(reverse->world(), source.world().id());
    EXPECT_EQ(target.world().entity(dst).get<A>()->get().x, 4);
    // The source world identity and the initialized queries follow App move.
    const auto source_id = source.world().id();
    auto moved = std::move(source);
    ASSERT_EQ(moved.world().id(), source_id);
    ASSERT_NO_THROW(target.extract(moved));
    EXPECT_TRUE(source_flushed);
    EXPECT_FALSE(wrong_flushed);
    EXPECT_EQ(paired_target(moved, target, id), dst);
    EXPECT_EQ(target.world().entity(dst).get<A>()->get().x, 8);
}

TEST(extract, plugin_add_is_idempotent_after_initial_publication) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{2}).id();
    target.extract(source);
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    ASSERT_NO_THROW(target.add_plugins(extract::ExtractPlugin{}));
    source.world_mut().entity_mut(src).insert(A{4});
    target.extract(source);
    EXPECT_EQ(paired_target(source, target, src), dst);
    EXPECT_EQ(target.world().entity(*dst).get<A>().value().get().x, 4);
}

TEST(extract, default_component_restores_target_edits_without_recopying_unchanged_values) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{3}).id();
    target.extract(source);
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    target.extract(source);  // Consume the initial publication before editing the target.

    target.world_mut().entity_mut(*dst).get_mut<A>()->get_mut().x = 7;
    target.extract(source);
    const auto read = [&] { return target.world().entity(*dst).get_ref<A>().value(); };
    EXPECT_EQ(read()->x, 3);
    const auto restored_tick = read().last_modified();
    target.extract(source);
    EXPECT_EQ(read().last_modified(), restored_tick);
}

TEST(extract, default_resource_copies_source_changes_and_restores_edited_or_missing_target) {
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
    target.extract(source);
    target.resource_mut<PlainResource>().value = 6;
    target.extract(source);
    EXPECT_EQ(target.resource<PlainResource>().value, 5);
    const auto entity = target.world().resource_entity<PlainResource>().value();
    const auto restored_tick = target.world().entity(entity).get_ref<PlainResource>()->last_modified();
    target.extract(source);
    EXPECT_EQ(target.world().entity(entity).get_ref<PlainResource>()->last_modified(), restored_tick);

    source.resource_mut<PlainResource>().value = 9;
    target.resource_mut<PlainResource>().value = 7;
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

    const auto late = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{4}, Late{}).id();  // New matching archetype after initialization.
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
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{3}).id();
    using SourceLinks = ecs::Query<ecs::Item<ecs::Entity, extract::TargetEntity>>;
    std::optional<ecs::Entity> observed_pair;
    target.add_systems(extract::ExtractSchedule, ecs::into(
        [&](ecs::WorldId destination, app::Extract<SourceLinks> links, ecs::Query<extract::SourceEntity> markers) {
            const auto entry = links.get(src);
            if (!entry) return;
            if (std::get<1>(*entry).world() == destination) observed_pair = std::get<1>(*entry).id();
            if (!observed_pair) return;
            const auto marker = markers.get(*observed_pair);
            ASSERT_TRUE(marker);
            EXPECT_EQ(marker->id(), src);
            EXPECT_EQ(marker->world(), source.world().id());
        }));
    source.world_mut().insert_resource(SourceResource{11});
    target.extract(source);
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    EXPECT_EQ(observed_pair, dst);  // Both components were readable inside ExtractSchedule.
    EXPECT_FALSE(target.world().entity(*dst).get<A>());
    const auto marker = read_mapping<extract::SourceEntity>(target, *dst);
    ASSERT_TRUE(marker);
    EXPECT_EQ(marker->id(), src);
    EXPECT_EQ(marker->world(), source.world().id());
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
    EXPECT_EQ(target.world().entity(*dst).get<A>().value().get().x, 7);
    EXPECT_EQ(*target.resource<ResourceOutput>().value, 22);
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 1);
    EXPECT_EQ(resource_creations.load(), created);
    ASSERT_TRUE(target.run_schedule(PublishExtract));
    EXPECT_EQ(target.resource<ResourceOutput>().syncs, 1);

    source.world_mut().entity_mut(src).remove<A>();
    source.world_mut().remove_resource<SourceResource>();
    target.extract(source);
    EXPECT_TRUE(target.world().entity(*dst).get<A>());
    EXPECT_TRUE(target.get_resource<ResourceOutput>());
    ASSERT_TRUE(target.run_schedule(PublishExtract));
    EXPECT_FALSE(target.world().entity(*dst).get<A>());
    EXPECT_FALSE(target.get_resource<ResourceOutput>());

    // The marker kept the peer alive; publish the output again on that peer.
    source.world_mut().entity_mut(src).insert(A{9});
    source.world_mut().insert_resource(SourceResource{33});
    target.extract(source);
    const auto repaired = paired_target(source, target, src);
    ASSERT_TRUE(repaired);
    EXPECT_EQ(repaired, dst);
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
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{4}, Selected{}).id();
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
    EXPECT_FALSE(target.get_resource<Recovered>());
    ASSERT_TRUE(target.schedules().get_schedule(extract::ExtractSchedule));
    EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
    target.update();
    EXPECT_EQ(target.resource<int>(), 1);

    ASSERT_NO_THROW(target.extract(source));  // The failing producer was deferred, even though it queued nothing.
    EXPECT_FALSE(target.get_resource<Recovered>());
    target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    EXPECT_FALSE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
    ASSERT_NO_THROW(target.extract(source));
    ASSERT_TRUE(target.get_resource<Recovered>());
    EXPECT_EQ(target.resource<Recovered>().value, 2);  // Same system state after failure.
    target.update();
    EXPECT_EQ(target.resource<int>(), 2);
}

TEST(extract, required_param_gates_outputs_but_never_pairing) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    const auto inits_before = context_inits.load();
    const auto fetches_before = context_fetches.load();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<ContextComponent>{},
                       extract::ExtractResourcePlugin<ContextResource>{});
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{2}).id();
    target.extract(source);
    EXPECT_TRUE(paired_target(source, target, src));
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
    EXPECT_EQ(component()->get().validations, 2);  // Only the scheduled system validates its input.
    ASSERT_TRUE(target.get_resource<ContextResource>());
    EXPECT_EQ(target.resource<ContextResource>().value, 5);
    EXPECT_EQ(target.resource<ContextResource>().validations, 2);
    EXPECT_EQ(context_fetches.load() - fetches_before, 2);  // Only the formal systems fetched Param.

    source.world_mut().entity_mut(src).insert(A{10});
    source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{30});
    source.resource_mut<ContextSettings>().value = 8;
    target.extract(source);
    ASSERT_TRUE(component());
    EXPECT_EQ(component()->get().value, 18);
    EXPECT_EQ(target.resource<ContextResource>().value, 8);
    EXPECT_EQ(context_inits.load() - inits_before, 2);

    source.world_mut().remove_resource<ContextSettings>();
    target.extract(source);
    EXPECT_FALSE(target.world().entity(*dst).get<ContextComponent>());
    EXPECT_TRUE(paired_target(source, target, src));
    EXPECT_TRUE(read_mapping<extract::TargetEntity>(source, src));
    EXPECT_FALSE(target.get_resource<ContextResource>());
    source.world_mut().insert_resource(ContextSettings{20});
    target.extract(source);
    const auto repaired = paired_target(source, target, src);
    ASSERT_TRUE(repaired);
    EXPECT_EQ(repaired, dst);
    const auto repaired_component = target.world().entity(*repaired).get<ContextComponent>();
    ASSERT_TRUE(repaired_component);
    EXPECT_EQ(repaired_component->get().value, 30);
}

TEST(extract, marked_entities_pair_without_extractors_and_unmarked_entities_do_not) {
    using namespace epix;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{});
    const auto dst = target.world().id();
    source.world_mut().register_required_components_with<fx::Selected>([dst] { return extract::SyncToWorld{dst}; });
    const auto tagged = source.world_mut().spawn(fx::Selected{}, fx::A{5}).id();
    const auto unrelated = source.world_mut().spawn(fx::A{9}).id();
    const auto bare = source.world_mut().spawn(extract::SyncToWorld{dst}).id();
    const auto cancelled = source.world_mut().spawn(extract::SyncToWorld{dst}, fx::A{13}).id();
    source.world_mut().entity_mut(cancelled).remove<extract::SyncToWorld>();
    target.extract(source);
    const auto peer = paired_target(source, target, tagged);
    ASSERT_TRUE(peer);
    EXPECT_TRUE(paired_target(source, target, bare));
    EXPECT_FALSE(paired_target(source, target, cancelled));
    EXPECT_FALSE(paired_target(source, target, unrelated));
    target.add_plugins(extract::ExtractComponentPlugin<fx::A>{});
    target.extract(source);
    EXPECT_EQ(target.world().entity(*peer).get<fx::A>()->get().x, 5);
    EXPECT_FALSE(paired_target(source, target, unrelated));
    source.world_mut().entity_mut(tagged).remove<fx::Selected>();
    source.world_mut().entity_mut(tagged).remove<fx::A>();
    target.extract(source);
    EXPECT_EQ(paired_target(source, target, tagged), peer);
    EXPECT_FALSE(target.world().entity(*peer).get<fx::A>());
    source.world_mut().entity_mut(tagged).remove<extract::SyncToWorld>();
    target.extract(source);
    EXPECT_FALSE(paired_target(source, target, tagged));
    EXPECT_FALSE(target.world().get_entity(*peer));
}

TEST(extract, retargeting_is_local_to_each_world_in_either_execution_order) {
    using namespace epix;
    for (bool new_first : {false, true}) {
        SCOPED_TRACE(new_first);
        auto source = app::App::create(), b = app::App::create(), c = app::App::create();
        for (auto app : {&b, &c}) app->add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<fx::A>{});
        const auto id = source.world_mut().spawn(extract::SyncToWorld{b.world().id()}, fx::A{7}).id();
        const auto stationary = source.world_mut().spawn(extract::SyncToWorld{b.world().id()}, fx::A{11}).id();
        b.extract(source);
        c.extract(source);
        const auto first = paired_target(source, b, id).value();
        const auto untouched = paired_target(source, b, stationary).value();
        EXPECT_FALSE(paired_target(source, c, id));
        source.world_mut().entity_mut(id).insert(extract::SyncToWorld{c.world().id()});
        if (new_first) {
            c.extract(source);
            ASSERT_TRUE(paired_target(source, c, id));
            ASSERT_TRUE(b.world().get_entity(first));
            b.extract(source);
        } else {
            b.extract(source);
            EXPECT_FALSE(read_mapping<extract::TargetEntity>(source, id));
            c.extract(source);
        }
        EXPECT_FALSE(b.world().get_entity(first));
        EXPECT_EQ(paired_target(source, b, stationary), untouched);
        const auto second = paired_target(source, c, id).value();
        EXPECT_EQ(c.world().entity(second).get<fx::A>()->get().x, 7);
        // Same-world replacement preserves identity, and clearing source during
        // another retarget never resurrects it on either destination.
        source.world_mut().entity_mut(id).insert(extract::SyncToWorld{c.world().id()});
        c.extract(source);
        EXPECT_EQ(paired_target(source, c, id), second);
        source.world_mut().entity_mut(id).insert(extract::SyncToWorld{b.world().id()});
        source.world_mut().entity_mut(id).clear();
        b.extract(source);
        c.extract(source);
        EXPECT_FALSE(read_mapping<extract::TargetEntity>(source, id));
        EXPECT_FALSE(c.world().get_entity(second));
        EXPECT_EQ(paired_target(source, b, stationary), untouched);
    }
}

TEST(extract, retarget_with_old_commands_pending_and_target_clear_keeps_the_new_mapping) {
    using namespace epix;
    auto source = app::App::create(), old = app::App::create(), next = app::App::create();
    for (auto* app : {&old, &next}) app->add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<fx::A>{});
    auto schedule = [&]() -> ecs::Schedule& { return old.schedules().schedule_mut(extract::ExtractSchedule); };
    schedule().default_schedule_config().apply_final_deferred = false;
    const auto id = source.world_mut().spawn(extract::SyncToWorld{old.world().id()}, fx::A{3}).id();
    old.extract(source);
    const auto prior = paired_target(source, old, id).value();
    source.world_mut().entity_mut(id).insert(extract::SyncToWorld{next.world().id()});
    next.extract(source);
    const auto current = paired_target(source, next, id).value();
    old.world_mut().entity_mut(prior).clear();
    schedule().apply_deferred(old.world_mut());
    EXPECT_FALSE(old.world().entity(prior).get<fx::A>());
    old.extract(source);
    EXPECT_EQ(paired_target(source, next, id), current);
    EXPECT_EQ(next.world().entity(current).get<fx::A>()->get().x, 3);
    schedule().apply_deferred(old.world_mut());
}

TEST(extract, deferred_publication_never_retargets_a_recycled_entity) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    auto& schedule = target.schedules().schedule_mut(extract::ExtractSchedule);
    schedule.default_schedule_config().apply_final_deferred = false;
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{5}).id();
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
    const auto gone = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{7}).id();
    target.extract(source);
    const auto pending = paired_target(source, target, gone);
    ASSERT_TRUE(pending);
    EXPECT_FALSE(target.world().entity(*pending).get<A>());
    source.world_mut().entity_mut(gone).despawn();
    const auto late = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{11}).id();
    bool source_flushed = false;
    source.world_mut().command_queue().push([&](ecs::World&) { source_flushed = true; });
    target.extract(source);
    EXPECT_FALSE(source_flushed);
    EXPECT_FALSE(paired_target(source, target, late));
    ASSERT_TRUE(target.world().get_entity(*pending));
    EXPECT_FALSE(target.world().entity(*pending).get<A>());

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

TEST(extract, source_commands_are_flushed_before_synchronization) {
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
            const auto warm = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{1}, B{1}, Selected{}).id();
            target.extract(source);
            ASSERT_TRUE(paired_target(source, target, warm));
            source.world_mut().entity_mut(warm).despawn();
        }
        const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{3}, B{4}, Selected{}).id();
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
        const auto early = paired_target(source, target, src).value();
        EXPECT_FALSE(target.world().entity(early).get<FilteredCopy>());
        EXPECT_FALSE(target.world().entity(early).get<Combined>());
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
    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{2}).id();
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
    const auto s1 = src_a.world_mut().spawn(extract::SyncToWorld{dst_a.world().id()}, A{1}).id();
    const auto s2 = src_a.world_mut().spawn(extract::SyncToWorld{dst_a.world().id()}, A{2}).id();
    const auto s3 = src_b.world_mut().spawn(extract::SyncToWorld{dst_b.world().id()}, A{3}).id();
    dst_a.extract(src_a);
    dst_b.extract(src_b);

    const auto m1 = read_mapping<extract::SourceEntity>(dst_a, paired_target(src_a, dst_a, s1).value()).value();
    const auto m2 = read_mapping<extract::SourceEntity>(dst_a, paired_target(src_a, dst_a, s2).value()).value();
    const auto m3 = read_mapping<extract::SourceEntity>(dst_b, paired_target(src_b, dst_b, s3).value()).value();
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

            const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{10}).id();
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

            source.world_mut().entity_mut(src).remove<B>();
            target.extract(source);
            apply();
            EXPECT_FALSE(target.world().entity(*dst).get<SwapRight>());
            if (deferred) {
                // Reconciled on the next extract when apply_final_deferred was false.
                target.extract(source);
            }
            EXPECT_TRUE(paired_target(source, target, src));
            EXPECT_TRUE(read_mapping<extract::TargetEntity>(source, src));
        }
    }
}

TEST(extract, high_publication_word_can_retire_and_regrow_after_an_empty_frame) {
    using namespace epix;
    using namespace fx;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                       extract::ExtractComponentPlugin<FilteredCopy>{});
    const auto low = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{1}, Selected{}).id();
    target.extract(source);
    const auto low_peer = paired_target(source, target, low);
    ASSERT_TRUE(low_peer);
    for (int i = 0; i < 160; ++i) target.world_mut().spawn(B{i});
    const auto high = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{2}, Selected{}).id();
    target.extract(source);
    const auto high_peer = paired_target(source, target, high);
    ASSERT_TRUE(high_peer);
    ASSERT_GT(high_peer->index / 64, low_peer->index / 64 + 1);
    auto has_output = [&](ecs::Entity e) { return target.world().entity(e).get<FilteredCopy>().has_value(); };
    EXPECT_TRUE(has_output(*high_peer));
    source.world_mut().entity_mut(high).remove<Selected>();
    target.extract(source);
    EXPECT_TRUE(has_output(*low_peer));
    EXPECT_FALSE(has_output(*high_peer));
    source.world_mut().entity_mut(low).remove<Selected>();
    target.extract(source);
    target.extract(source);
    EXPECT_FALSE(has_output(*low_peer));
    source.world_mut().entity_mut(high).insert(Selected{});
    target.extract(source);
    EXPECT_TRUE(has_output(*high_peer));
    source.world_mut().entity_mut(high).remove<Selected>();
    target.extract(source);
    EXPECT_FALSE(has_output(*high_peer));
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
                srcs.push_back(source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{i + 1}, Selected{}).id());
            } else {
                srcs.push_back(source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{i + 1}).id());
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

        EXPECT_FALSE(target.world().entity(initial_dsts[5]).get<A>());
        EXPECT_FALSE(target.world().entity(initial_dsts[71]).get<A>());
        EXPECT_TRUE(paired_target(source, target, srcs[5]));
        EXPECT_TRUE(paired_target(source, target, srcs[71]));
        EXPECT_EQ(local_b_updates, 3);
    }
}

namespace {
void set_test_executor(epix::ecs::Schedule& schedule, int executor_kind) {
    using namespace epix::ecs::executors;
    if (executor_kind == 0) {
        schedule.set_executor(std::make_unique<SingleThreadExecutor>());
    } else if (executor_kind == 1) {
        schedule.set_executor(std::make_unique<MultithreadClassicExecutor>());
    } else {
        schedule.set_executor(std::make_unique<TaskflowExecutor>(4));
    }
}
}  // namespace

TEST(extract, throwing_first_extract_preserves_live_outputs_through_recovery_and_partial_withdrawal) {
    using namespace epix;
    using namespace fx;

    for (const int executor_kind : {0, 1, 2}) {
        for (const bool deferred : {false, true}) {
            for (const bool a_first : {true, false}) {
                SCOPED_TRACE(testing::Message()
                             << "executor=" << executor_kind << " deferred=" << deferred << " a_first=" << a_first);
                auto source = app::App::create();
                auto target = app::App::create();
                target.add_plugins(extract::ExtractPlugin{});
                if (a_first) {
                    target.add_plugins(extract::ExtractComponentPlugin<A>{},
                                       extract::ExtractComponentPlugin<FallibleB>{});
                } else {
                    target.add_plugins(extract::ExtractComponentPlugin<FallibleB>{},
                                       extract::ExtractComponentPlugin<A>{});
                }
                auto& sched = target.schedules().schedule_mut(extract::ExtractSchedule);
                set_test_executor(sched, executor_kind);
                if (deferred) {
                    auto& cfg                      = sched.default_schedule_config();
                    cfg.auto_insert_apply_deferred = false;
                    cfg.apply_final_deferred       = false;
                }
                auto flush = [&] {
                    auto& extract_sched = target.schedules().schedule_mut(extract::ExtractSchedule);
                    if (extract_sched.needs_apply_deferred()) extract_sched.apply_deferred(target.world_mut());
                };

                auto extract_attempts = std::make_shared<std::atomic<int>>(0);
                source.world_mut().insert_resource(
                    FallibleControl{.throw_extract = true, .extract_attempts = extract_attempts});
                const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{1}, B{10}).id();

                ASSERT_NO_THROW(target.extract(source));
                EXPECT_EQ(extract_attempts->load(), 1);
                EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
                flush();
                EXPECT_FALSE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
                const auto dst = paired_target(source, target, src);
                ASSERT_TRUE(dst);
                EXPECT_FALSE(target.world().entity(*dst).get<FallibleB>());
                if (executor_kind != 0) {
                    EXPECT_TRUE(target.world().entity(*dst).get<A>());
                }

                extract_attempts->store(0);
                source.resource_mut<FallibleControl>().throw_extract = false;
                target.extract(source);
                flush();
                EXPECT_EQ(extract_attempts->load(), 1);
                ASSERT_TRUE(target.world().entity(*dst).get<A>());
                ASSERT_TRUE(target.world().entity(*dst).get<FallibleB>());
                EXPECT_EQ(target.world().entity(*dst).get<FallibleB>()->get().value, 10);

                // Withdrawing A leaves the other published output intact.
                source.world_mut().entity_mut(src).remove<A>();
                target.extract(source);
                flush();
                EXPECT_EQ(paired_target(source, target, src), dst);
                ASSERT_TRUE(target.world().get_entity(*dst));
                EXPECT_FALSE(target.world().entity(*dst).get<A>());
                ASSERT_TRUE(target.world().entity(*dst).get<FallibleB>());
                EXPECT_EQ(target.world().entity(*dst).get<FallibleB>()->get().value, 10);

                source.world_mut().entity_mut(src).remove<B>();
                target.extract(source);
                flush();
                EXPECT_FALSE(target.world().entity(*dst).get<FallibleB>());
                if (deferred) target.extract(source);
                EXPECT_TRUE(paired_target(source, target, src));
                EXPECT_TRUE(read_mapping<extract::TargetEntity>(source, src));
            }
        }
    }
}

TEST(extract, throwing_first_extract_single_component_preserves_marker_pair_on_withdrawal) {
    using namespace epix;
    using namespace fx;

    for (const int executor_kind : {0, 1, 2}) {
        for (const bool deferred : {false, true}) {
            for (const bool recover : {false, true}) {
                SCOPED_TRACE(testing::Message()
                             << "executor=" << executor_kind << " deferred=" << deferred << " recover=" << recover);
                auto source = app::App::create();
                auto target = app::App::create();
                target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<FallibleB>{});
                auto& sched = target.schedules().schedule_mut(extract::ExtractSchedule);
                set_test_executor(sched, executor_kind);
                if (deferred) {
                    auto& cfg                      = sched.default_schedule_config();
                    cfg.auto_insert_apply_deferred = false;
                    cfg.apply_final_deferred       = false;
                }
                auto flush = [&] {
                    auto& extract_sched = target.schedules().schedule_mut(extract::ExtractSchedule);
                    if (extract_sched.needs_apply_deferred()) extract_sched.apply_deferred(target.world_mut());
                };

                auto extract_attempts = std::make_shared<std::atomic<int>>(0);
                source.world_mut().insert_resource(
                    FallibleControl{.throw_extract = true, .extract_attempts = extract_attempts});
                const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, B{20}).id();

                ASSERT_NO_THROW(target.extract(source));
                EXPECT_EQ(extract_attempts->load(), 1);
                EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
                flush();
                EXPECT_FALSE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());

                if (recover) {
                    extract_attempts->store(0);
                    source.resource_mut<FallibleControl>().throw_extract = false;
                    target.extract(source);
                    flush();
                    EXPECT_EQ(extract_attempts->load(), 1);
                    const auto dst = paired_target(source, target, src);
                    ASSERT_TRUE(dst);
                    ASSERT_TRUE(target.world().get_entity(*dst));
                    ASSERT_TRUE(target.world().entity(*dst).get<FallibleB>());
                    EXPECT_EQ(target.world().entity(*dst).get<FallibleB>()->get().value, 20);
                }

                source.world_mut().entity_mut(src).remove<B>();
                target.extract(source);
                flush();
                if (deferred) target.extract(source);

                EXPECT_TRUE(paired_target(source, target, src));
                EXPECT_TRUE(read_mapping<extract::TargetEntity>(source, src));
                auto targets_query =
                    target.world_mut().query<extract::SourceEntity>();
                EXPECT_EQ(targets_query.query(target.world()).iter().size(), 1u);
            }
        }
    }
}

TEST(extract, throwing_extract_target_index_reuse_with_new_generation_preserves_marker_pair) {
    using namespace epix;
    using namespace fx;

    for (const bool deferred : {false, true}) {
        for (const bool recover : {false, true}) {
            SCOPED_TRACE(testing::Message() << "deferred=" << deferred << " recover=" << recover);
            auto source = app::App::create();
            auto target = app::App::create();
            target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<FallibleB>{});
            auto& sched = target.schedules().schedule_mut(extract::ExtractSchedule);
            sched.set_executor(std::make_unique<ecs::executors::SingleThreadExecutor>());
            if (deferred) {
                auto& cfg                      = sched.default_schedule_config();
                cfg.auto_insert_apply_deferred = false;
                cfg.apply_final_deferred       = false;
            }
            auto flush = [&] {
                auto& extract_sched = target.schedules().schedule_mut(extract::ExtractSchedule);
                if (extract_sched.needs_apply_deferred()) extract_sched.apply_deferred(target.world_mut());
            };

            auto extract_attempts = std::make_shared<std::atomic<int>>(0);
            source.world_mut().insert_resource(
                FallibleControl{.throw_extract = true, .extract_attempts = extract_attempts});
            const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, B{20}).id();

            // A failing extractor does not revoke the route.
            ASSERT_NO_THROW(target.extract(source));
            EXPECT_EQ(extract_attempts->load(), 1);
            EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
            flush();
            const auto dst_v1 = paired_target(source, target, src);
            ASSERT_TRUE(dst_v1);
            ASSERT_TRUE(target.world().get_entity(*dst_v1));

            // Despawn the target; Frame 2 spawns a replacement reusing dst_v1->index with incremented generation.
            target.world_mut().entity_mut(*dst_v1).despawn();
            ASSERT_NO_THROW(target.extract(source));
            EXPECT_EQ(extract_attempts->load(), 2);
            EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
            flush();
            const auto dst_v2 = paired_target(source, target, src);
            ASSERT_TRUE(dst_v2);
            EXPECT_EQ(dst_v2->index, dst_v1->index);
            EXPECT_NE(dst_v2->generation, dst_v1->generation);
            ASSERT_TRUE(target.world().get_entity(*dst_v2));
            EXPECT_FALSE(target.world().entity(*dst_v2).get<FallibleB>());

            if (recover) {
                source.resource_mut<FallibleControl>().throw_extract = false;
                target.extract(source);
                flush();
                EXPECT_EQ(extract_attempts->load(), 3);
                ASSERT_TRUE(target.world().get_entity(*dst_v2));
                ASSERT_TRUE(target.world().entity(*dst_v2).get<FallibleB>());
                EXPECT_EQ(target.world().entity(*dst_v2).get<FallibleB>()->get().value, 20);
            }

            source.world_mut().entity_mut(src).remove<B>();
            target.extract(source);
            flush();
            if (deferred) target.extract(source);

            EXPECT_FALSE(target.world().entity(*dst_v2).get<FallibleB>());
            EXPECT_TRUE(paired_target(source, target, src));
            EXPECT_TRUE(read_mapping<extract::TargetEntity>(source, src));
            auto targets_query =
                target.world_mut().query<extract::SourceEntity>();
            EXPECT_EQ(targets_query.query(target.world()).iter().size(), 1u);
        }
    }
}

TEST(extract, mid_batch_extract_exception_preserves_succeeded_and_recovers_failed_and_withdraws_removed) {
    using namespace epix;
    using namespace fx;

    for (const int executor_kind : {0, 2}) {
        SCOPED_TRACE(testing::Message() << "executor=" << executor_kind);
        auto source = app::App::create();
        auto target = app::App::create();
        target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                           extract::ExtractComponentPlugin<FallibleB>{});
        set_test_executor(target.schedules().schedule_mut(extract::ExtractSchedule), executor_kind);
        auto flush = [&] {
            auto& sched = target.schedules().schedule_mut(extract::ExtractSchedule);
            if (sched.needs_apply_deferred()) sched.apply_deferred(target.world_mut());
        };

        auto extract_attempts              = std::make_shared<std::atomic<int>>(0);
        auto extract_succeeded_first_value = std::make_shared<std::atomic<int>>(-1);
        auto extract_failed_value          = std::make_shared<std::atomic<int>>(-1);
        source.world_mut().insert_resource(FallibleControl{
            .extract_attempts              = extract_attempts,
            .extract_succeeded_first_value = extract_succeeded_first_value,
            .extract_failed_value          = extract_failed_value,
        });
        const auto s1 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{1}, B{100}).id();
        const auto s3 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{3}, B{300}).id();

        target.extract(source);
        flush();
        const auto d1 = paired_target(source, target, s1);
        const auto d3 = paired_target(source, target, s3);
        ASSERT_TRUE(d1 && d3);
        ASSERT_TRUE(target.world().entity(*d1).get<FallibleB>());
        ASSERT_TRUE(target.world().entity(*d3).get<FallibleB>());

        // Deterministic mid-batch failure on the 2nd extract call: whichever of {s2, s4} is visited first succeeds.
        const auto s2 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{2}, B{200}).id();
        const auto s4 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{4}, B{400}).id();
        source.world_mut().entity_mut(s3).remove<B>();
        extract_attempts->store(0);
        extract_succeeded_first_value->store(-1);
        extract_failed_value->store(-1);
        source.resource_mut<FallibleControl>().throw_extract_on_nth_call = 2;

        ASSERT_NO_THROW(target.extract(source));
        EXPECT_EQ(extract_attempts->load(), 2);
        EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
        flush();
        EXPECT_FALSE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());

        const int succeeded_val = extract_succeeded_first_value->load();
        const int failed_val    = extract_failed_value->load();
        ASSERT_TRUE((succeeded_val == 200 && failed_val == 400) || (succeeded_val == 400 && failed_val == 200));

        const auto succeeded_src = (succeeded_val == 200) ? s2 : s4;
        const auto failed_src    = (failed_val == 200) ? s2 : s4;
        const auto succeeded_dst = paired_target(source, target, succeeded_src);
        const auto failed_dst    = paired_target(source, target, failed_src);
        ASSERT_TRUE(succeeded_dst && failed_dst);

        // Before clearing the fault, flush() must already apply the succeeded item while leaving the failed item absent.
        ASSERT_TRUE(target.world().entity(*succeeded_dst).get<FallibleB>());
        EXPECT_EQ(target.world().entity(*succeeded_dst).get<FallibleB>()->get().value, succeeded_val);
        EXPECT_FALSE(target.world().entity(*failed_dst).get<FallibleB>());
        ASSERT_TRUE(target.world().entity(*d3).get<FallibleB>());

        // Clear fault condition: only failed_src needs extracting; s3's B must withdraw.
        extract_attempts->store(0);
        source.resource_mut<FallibleControl>().throw_extract_on_nth_call = std::nullopt;
        target.extract(source);
        flush();
        EXPECT_EQ(extract_attempts->load(), 1);

        ASSERT_TRUE(target.world().entity(*d1).get<FallibleB>());
        ASSERT_TRUE(target.world().entity(*succeeded_dst).get<FallibleB>());
        EXPECT_EQ(target.world().entity(*succeeded_dst).get<FallibleB>()->get().value, succeeded_val);
        ASSERT_TRUE(target.world().entity(*failed_dst).get<A>());
        ASSERT_TRUE(target.world().entity(*failed_dst).get<FallibleB>());
        EXPECT_EQ(target.world().entity(*failed_dst).get<FallibleB>()->get().value, failed_val);
        ASSERT_TRUE(target.world().entity(*d3).get<A>());
        EXPECT_FALSE(target.world().entity(*d3).get<FallibleB>());

        source.world_mut().entity_mut(succeeded_src).remove<A>();
        source.world_mut().entity_mut(failed_src).remove<A>();
        source.world_mut().entity_mut(s3).remove<A>();
        target.extract(source);
        flush();
        ASSERT_TRUE(target.world().get_entity(*succeeded_dst));
        ASSERT_TRUE(target.world().entity(*succeeded_dst).get<FallibleB>());
        ASSERT_TRUE(target.world().get_entity(*failed_dst));
        ASSERT_TRUE(target.world().entity(*failed_dst).get<FallibleB>());
        EXPECT_FALSE(target.world().entity(*d3).get<A>());
        EXPECT_TRUE(paired_target(source, target, s3));

        source.world_mut().entity_mut(succeeded_src).remove<B>();
        source.world_mut().entity_mut(failed_src).remove<B>();
        target.extract(source);
        flush();
        EXPECT_FALSE(target.world().entity(*succeeded_dst).get<FallibleB>());
        EXPECT_FALSE(target.world().entity(*failed_dst).get<FallibleB>());
        EXPECT_TRUE(paired_target(source, target, succeeded_src));
        EXPECT_TRUE(paired_target(source, target, failed_src));
    }
}

TEST(extract, steady_state_sync_exception_and_recovery_preserves_outputs) {
    using namespace epix;
    using namespace fx;

    for (const int executor_kind : {0, 2}) {
        SCOPED_TRACE(testing::Message() << "executor=" << executor_kind);
        auto source = app::App::create();
        auto target = app::App::create();
        target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                           extract::ExtractComponentPlugin<FallibleB>{});
        set_test_executor(target.schedules().schedule_mut(extract::ExtractSchedule), executor_kind);
        auto flush = [&] {
            auto& sched = target.schedules().schedule_mut(extract::ExtractSchedule);
            if (sched.needs_apply_deferred()) sched.apply_deferred(target.world_mut());
        };

        auto sync_attempts = std::make_shared<std::atomic<int>>(0);
        source.world_mut().insert_resource(FallibleControl{.sync_attempts = sync_attempts});
        const auto s1 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{1}, B{10}).id();

        target.extract(source);
        flush();
        const auto d1 = paired_target(source, target, s1);
        ASSERT_TRUE(d1);
        ASSERT_TRUE(target.world().entity(*d1).get<FallibleB>());
        EXPECT_EQ(sync_attempts->load(), 0);

        // Steady-state sync throws on s1.
        source.resource_mut<FallibleControl>().throw_sync = true;
        source.world_mut().entity_mut(s1).insert(B{11});

        ASSERT_NO_THROW(target.extract(source));
        EXPECT_EQ(sync_attempts->load(), 1);
        EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
        flush();
        EXPECT_EQ(target.world().entity(*d1).get<FallibleB>()->get().value, 10);

        sync_attempts->store(0);
        source.resource_mut<FallibleControl>().throw_sync = false;
        target.extract(source);
        flush();
        EXPECT_EQ(sync_attempts->load(), 1);
        EXPECT_EQ(target.world().entity(*d1).get<FallibleB>()->get().value, 11);

        // Remove A: d1 remains alive with FallibleB{11}.
        source.world_mut().entity_mut(s1).remove<A>();
        target.extract(source);
        flush();
        ASSERT_TRUE(target.world().get_entity(*d1));
        EXPECT_EQ(target.world().entity(*d1).get<FallibleB>()->get().value, 11);

        // Removing B withdraws its output, keeping the same peer.
        source.world_mut().entity_mut(s1).remove<B>();
        target.extract(source);
        flush();
        EXPECT_FALSE(target.world().entity(*d1).get<FallibleB>());
        EXPECT_TRUE(paired_target(source, target, s1));
        EXPECT_TRUE(read_mapping<extract::TargetEntity>(source, s1));
    }
}

TEST(extract, preexisting_component_first_sync_exception_and_recovery_preserves_outputs) {
    using namespace epix;
    using namespace fx;

    for (const int executor_kind : {0, 2}) {
        SCOPED_TRACE(testing::Message() << "executor=" << executor_kind);
        auto source = app::App::create();
        auto target = app::App::create();
        target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                           extract::ExtractComponentPlugin<FallibleB>{});
        set_test_executor(target.schedules().schedule_mut(extract::ExtractSchedule), executor_kind);
        auto flush = [&] {
            auto& sched = target.schedules().schedule_mut(extract::ExtractSchedule);
            if (sched.needs_apply_deferred()) sched.apply_deferred(target.world_mut());
        };

        auto sync_attempts = std::make_shared<std::atomic<int>>(0);
        source.world_mut().insert_resource(FallibleControl{.sync_attempts = sync_attempts});
        const auto s2 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{2}).id();

        target.extract(source);
        flush();
        const auto d2 = paired_target(source, target, s2);
        ASSERT_TRUE(d2);
        EXPECT_FALSE(target.world().entity(*d2).get<FallibleB>());

        // Pre-existing FallibleB on d2 (was_published == false) throws on its first sync.
        target.world_mut().entity_mut(*d2).insert(FallibleB{99});
        source.resource_mut<FallibleControl>().throw_sync = true;
        source.world_mut().entity_mut(s2).insert(B{20});

        ASSERT_NO_THROW(target.extract(source));
        EXPECT_EQ(sync_attempts->load(), 1);
        EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
        flush();
        EXPECT_EQ(target.world().entity(*d2).get<FallibleB>()->get().value, 99);

        sync_attempts->store(0);
        source.resource_mut<FallibleControl>().throw_sync = false;
        target.extract(source);
        flush();
        EXPECT_EQ(sync_attempts->load(), 1);
        EXPECT_EQ(target.world().entity(*d2).get<FallibleB>()->get().value, 20);

        source.world_mut().entity_mut(s2).remove<A>();
        target.extract(source);
        flush();
        ASSERT_TRUE(target.world().get_entity(*d2));
        EXPECT_EQ(target.world().entity(*d2).get<FallibleB>()->get().value, 20);

        source.world_mut().entity_mut(s2).remove<B>();
        target.extract(source);
        flush();
        EXPECT_FALSE(target.world().entity(*d2).get<FallibleB>());
        EXPECT_TRUE(paired_target(source, target, s2));
        EXPECT_TRUE(read_mapping<extract::TargetEntity>(source, s2));
    }
}

TEST(extract, source_detach_retries_failed_and_remaining_peer_despawns) {
    using namespace epix;
    using fx::A;
    int attempts = 0;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    target.world_mut().add_observer([&](ecs::On<ecs::Despawn, A>) {
        if (++attempts == 2) throw std::runtime_error("interrupt source detach");
    });
    std::vector<ecs::Entity> sources, peers;
    for (int i = 0; i < 3; ++i) sources.push_back(source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{i}).id());
    target.extract(source);
    for (auto src : sources) {
        const auto peer = paired_target(source, target, src);
        ASSERT_TRUE(peer);
        peers.push_back(*peer);
        source.world_mut().entity_mut(src).despawn();
    }
    target.extract(source);
    ASSERT_EQ(attempts, 2);
    target.extract(source);
    // Detach despawns all three peers, including the interrupted one.
    EXPECT_EQ(attempts, 4);
    for (auto peer : peers) EXPECT_FALSE(target.world().get_entity(peer));
}

TEST(extract, target_detach_retries_interrupted_last_backlink_removal_and_remaining_notifications) {
    using namespace epix;
    using fx::A;
    int attempts = 0;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{});
    std::vector<ecs::Entity> sources, old;
    for (int i = 0; i < 3; ++i) sources.push_back(source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{i}).id());
    target.extract(source);
    // A component listener enables Remove dispatch on the source archetype.
    // The global listener can then interrupt removal of the private backlink.
    source.world_mut().add_observer([](ecs::On<ecs::Remove, A>) {});
    source.world_mut().add_observer([&](ecs::On<ecs::Remove> event) {
        for (auto src : sources)
            if (src == event->entity && ++attempts == 2) throw std::runtime_error("interrupt target detach");
    });
    source.world_mut().flush();
    for (auto src : sources) {
        const auto peer = paired_target(source, target, src);
        ASSERT_TRUE(peer);
        old.push_back(*peer);
        target.world_mut().entity_mut(*peer).clear();
    }
    target.extract(source);
    ASSERT_EQ(attempts, 2);
    target.extract(source);
    EXPECT_EQ(attempts, 4);
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto peer = paired_target(source, target, sources[i]);
        ASSERT_TRUE(peer);
        EXPECT_NE(*peer, old[i]);
        EXPECT_TRUE(target.world().get_entity(old[i]));  // Clear left the old entity alive.
        const auto marker = read_mapping<extract::SourceEntity>(target, *peer);
        ASSERT_TRUE(marker);
        EXPECT_EQ(marker->id(), sources[i]);
    }
}

namespace fx {
struct DeferredRetryOut { std::unique_ptr<int> value; };
}  // namespace fx

namespace epix::extract {
template <>
struct ExtractComponent<fx::DeferredRetryOut> : ExtractComponentBase {
    using Source = const fx::A&;
    static std::optional<fx::DeferredRetryOut> extract(const fx::A& source) {
        return fx::DeferredRetryOut{std::make_unique<int>(source.x)};
    }
    static std::expected<void, Remove> sync(ecs::Mut<fx::DeferredRetryOut>, const fx::A&) { return {}; }
};
}  // namespace epix::extract

TEST(extract, deferred_insert_observer_failure_does_not_replay_publications) {
    using namespace epix;
    using namespace fx;

    int inserts = 0;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<DeferredRetryOut>{});
    {
        auto& schedule = target.schedules().schedule_mut(extract::ExtractSchedule);
        set_test_executor(schedule, 0);
        auto& config = schedule.default_schedule_config();
        config.auto_insert_apply_deferred = false;
        config.apply_final_deferred = false;
    }
    auto apply = [&] {
        target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    };
    auto needs_apply = [&] {
        return target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred();
    };
    target.world_mut().add_observer([&](ecs::On<ecs::Insert, DeferredRetryOut>) {
        if (++inserts == 2) throw std::runtime_error("intentional second insert observer failure");
    });
    target.world_mut().flush();

    const auto s1 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{101}).id();
    const auto s2 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{202}).id();
    target.extract(source);
    const auto d1 = paired_target(source, target, s1);
    const auto d2 = paired_target(source, target, s2);
    ASSERT_TRUE(d1 && d2);
    ASSERT_NE(d1, d2);
    ASSERT_TRUE(needs_apply());
    EXPECT_EQ(inserts, 0);

    auto expect_values = [&] {
        for (const auto& [dst, expected] : {std::pair{*d1, 101}, std::pair{*d2, 202}}) {
            const auto out = target.world().get_entity(dst).and_then([](const auto& entity) {
                return entity.template get<DeferredRetryOut>();
            });
            EXPECT_EQ(out && out->get().value ? *out->get().value : -1, expected);
        }
    };

    EXPECT_THROW(apply(), std::runtime_error);
    EXPECT_TRUE(needs_apply());
    EXPECT_EQ(inserts, 2);
    expect_values();  // Both values are already in storage, even the one whose observer threw.

    ASSERT_NO_THROW(apply());
    EXPECT_FALSE(needs_apply());
    EXPECT_EQ(inserts, 2);
    expect_values();  // Replaying either write would replace its value with a moved-from one.

    // Retrying the failed observer must not prevent a later withdrawal.
    source.world_mut().entity_mut(s1).remove<A>();
    source.world_mut().entity_mut(s2).remove<A>();
    target.extract(source);
    ASSERT_NO_THROW(apply());
    EXPECT_FALSE(target.world().entity(*d1).get<DeferredRetryOut>());
    EXPECT_FALSE(target.world().entity(*d2).get<DeferredRetryOut>());
    target.extract(source);  // Reconcile backlinks after the manual apply.
    EXPECT_TRUE(paired_target(source, target, s1));
    EXPECT_TRUE(paired_target(source, target, s2));
}

TEST(extract, deferred_remove_observer_failure_does_not_replay_withdrawals) {
    using namespace epix;
    using namespace fx;

    int removals = 0;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<A>{},
                       extract::ExtractComponentPlugin<B>{});
    {
        auto& schedule = target.schedules().schedule_mut(extract::ExtractSchedule);
        set_test_executor(schedule, 0);
        auto& config = schedule.default_schedule_config();
        config.auto_insert_apply_deferred = false;
        config.apply_final_deferred = false;
    }
    auto apply = [&] {
        target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    };
    target.world_mut().add_observer([&](ecs::On<ecs::Remove, A>) {
        if (++removals == 2) throw std::runtime_error("intentional second remove observer failure");
    });
    target.world_mut().flush();

    const auto s1 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{1}, B{10}).id();
    const auto s2 = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{2}, B{20}).id();
    target.extract(source);
    ASSERT_NO_THROW(apply());
    const auto d1 = paired_target(source, target, s1);
    const auto d2 = paired_target(source, target, s2);
    ASSERT_TRUE(d1 && d2);
    ASSERT_NE(d1, d2);

    source.world_mut().entity_mut(s1).remove<A>();
    source.world_mut().entity_mut(s2).remove<A>();
    target.extract(source);
    EXPECT_THROW(apply(), std::runtime_error);
    EXPECT_EQ(removals, 2);
    EXPECT_TRUE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());

    ASSERT_NO_THROW(apply());
    EXPECT_EQ(removals, 3);
    EXPECT_FALSE(target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred());
    for (const auto& [dst, expected] : {std::pair{*d1, 10}, std::pair{*d2, 20}}) {
        const auto entity = target.world().get_entity(dst);
        ASSERT_TRUE(entity);
        EXPECT_FALSE(entity->get<A>());
        const auto b = entity->get<B>();
        ASSERT_TRUE(b);
        EXPECT_EQ(b->get().x, expected);
    }

    source.world_mut().entity_mut(s1).remove<B>();
    source.world_mut().entity_mut(s2).remove<B>();
    target.extract(source);
    ASSERT_NO_THROW(apply());
    EXPECT_FALSE(target.world().entity(*d1).get<B>());
    EXPECT_FALSE(target.world().entity(*d2).get<B>());
}

TEST(extract, deferred_replacement_retries_only_if_the_write_did_not_happen) {
    using namespace epix;
    using namespace fx;

    int replaces = 0;
    int inserts = 0;
    auto source = app::App::create();
    auto target = app::App::create();
    target.add_plugins(extract::ExtractPlugin{}, extract::ExtractComponentPlugin<DeferredRetryOut>{});
    {
        auto& schedule = target.schedules().schedule_mut(extract::ExtractSchedule);
        set_test_executor(schedule, 0);
        auto& config = schedule.default_schedule_config();
        config.auto_insert_apply_deferred = false;
        config.apply_final_deferred = false;
    }
    auto apply = [&] {
        target.schedules().schedule_mut(extract::ExtractSchedule).apply_deferred(target.world_mut());
    };
    auto needs_apply = [&] {
        return target.schedules().schedule(extract::ExtractSchedule).needs_apply_deferred();
    };

    const auto src = source.world_mut().spawn(extract::SyncToWorld{target.world().id()}, A{101}).id();
    target.extract(source);
    const auto dst = paired_target(source, target, src);
    ASSERT_TRUE(dst);
    ASSERT_TRUE(needs_apply());
    ASSERT_FALSE(target.world().entity(*dst).get<DeferredRetryOut>());
    target.world_mut().entity_mut(*dst).insert(DeferredRetryOut{std::make_unique<int>(7)});
    target.world_mut().add_observer([&](ecs::On<ecs::Replace, DeferredRetryOut>) {
        if (++replaces == 1) throw std::runtime_error("intentional pre-write failure");
    });
    target.world_mut().add_observer([&](ecs::On<ecs::Insert, DeferredRetryOut>) {
        if (++inserts == 1) throw std::runtime_error("intentional post-write failure");
    });
    target.world_mut().flush();
    auto value = [&] {
        const auto out = target.world().get_entity(*dst).and_then([](const auto& entity) {
            return entity.template get<DeferredRetryOut>();
        });
        return out && out->get().value ? *out->get().value : -1;
    };

    ASSERT_THROW(apply(), std::runtime_error);  // OnReplace: keep the old value and the pending write.
    EXPECT_TRUE(needs_apply());
    EXPECT_EQ(replaces, 1);
    EXPECT_EQ(inserts, 0);
    EXPECT_EQ(value(), 7);

    ASSERT_THROW(apply(), std::runtime_error);  // OnInsert: storage already contains the replacement.
    EXPECT_TRUE(needs_apply());
    EXPECT_EQ(replaces, 2);
    EXPECT_EQ(inserts, 1);
    EXPECT_EQ(value(), 101);

    ASSERT_NO_THROW(apply());  // Finish the pending write without replaying the replacement.
    EXPECT_FALSE(needs_apply());
    EXPECT_EQ(replaces, 2);
    EXPECT_EQ(inserts, 1);
    EXPECT_EQ(value(), 101);

    source.world_mut().entity_mut(src).remove<A>();
    target.extract(source);
    ASSERT_NO_THROW(apply());
    EXPECT_FALSE(target.world().entity(*dst).get<DeferredRetryOut>());
}
