# Extract

[中文](extract.zh.md)

`Extract<T>` redirects an ECS system parameter to the source world's data while
the system runs in a sub-app. Rendering uses this temporary source-world proxy
to transfer main-world state into render-owned storage.

## Component and resource plugins

`epix.extract` (header `<epix/extract.hpp>`) depends only on App and ECS. Add the
`ExtractPlugin` to the **target** app before adding the plugins for its outputs:

```cpp
// Position and SceneSettings are copyable values in the source world.
// PositionSnapshot is a component owned by the target world.
struct Position { float x; bool enabled = true; };
struct PositionSnapshot { float x; };
struct SceneSettings { int quality; };

template <>
struct epix::extract::ExtractComponent<PositionSnapshot>
    : epix::extract::ExtractComponentBase {
    using Source = epix::ecs::Ref<Position>;

    static std::optional<PositionSnapshot> extract(const epix::ecs::QueryItem<Source>& source) {
        if (!source->enabled) return std::nullopt;
        return PositionSnapshot{source->x};
    }

    static std::expected<void, epix::extract::Remove> sync(
        epix::ecs::Mut<PositionSnapshot> target, const epix::ecs::QueryItem<Source>& source) {
        if (!source->enabled) return std::unexpected(epix::extract::Remove{});
        if (target.get().x != source->x) target.get_mut().x = source->x;
        return {};
    }
};

static_assert(epix::extract::extract_component<PositionSnapshot>);
static_assert(epix::extract::extract_resource<SceneSettings>);

void add_extraction(epix::app::App& source, epix::app::App& target) {
    target.add_plugins(epix::extract::ExtractPlugin{},
                       epix::extract::ExtractComponentPlugin<PositionSnapshot>{},
                       epix::extract::ExtractResourcePlugin<SceneSettings>{});
    const auto world = target.world().id();
    source.world_mut().spawn(epix::extract::SyncToWorld{world}, Position{1.f});
}
```

The template argument is the **target** type. The unspecialized traits copy
construct it from a source component or resource of the same type on first
publication. For an existing target, they copy assign when the source was
added or modified, or when ECS change detection sees a target edit. The
source value wins even if both sides changed. Custom traits must supply both
`extract` and `sync`; their contracts are checked by `extract_component` and
`extract_resource`, respectively.

An existing, matching output goes through `sync` even when the source has not
changed. If an output mixes source-owned values with target-owned state,
use a custom trait whose `sync` updates the source-owned fields and leaves the
target-owned fields intact.

- A component trait defines readonly query data `Source` (for example
  `const T&` or `Ref<T>`), a stable membership `Filter` (not a per-run
  `Added`/`Modified` selection), and a readonly system `Param`; inheriting
  `ExtractComponentBase` supplies default `Filter = ecs::Filter<>` and
  `Param = std::tuple<>` (and allows omitting `param` in `extract`/`sync`
  when `Param` is `std::tuple<>`). A resource trait defines a readonly `Param`,
  which can combine resources and queries. Hooks receive
  `const QueryData<Source>::Item&` (`const QueryItem<Source>&`) and
  `const SystemParam<Param>::Item&` (stripping references before adding
  `const&`; if `Param` is `Context&`, for example, hooks receive
  `const Context&`).
- For a matching component row with no target output, `extract` returns
  `std::optional<Out>`: a value queues insertion; `nullopt` leaves it absent.
  The hook runs again on the next matching extraction, even if the source has not changed.
  For an existing output, `sync` returns `std::expected<void, epix::extract::Remove>`:
  success keeps the component, and `std::unexpected(epix::extract::Remove{})`
  queues its removal without logging an error. To keep the old value while waiting
  for an input, return success without modifying it. Resource traits still
  return `Out` from `extract` and `void` from `sync`. The plugin calls `sync` with a
  mutable wrapper lvalue (`Mut<Out>` for components, `ResMut<Out>` for
  resources). Read through `get()` and write with `get_mut()` to avoid marking
  no-ops as changes. Accepting `Out&` also works, but its implicit mutable
  conversion marks the target changed on entry.
- A source entity selects one destination with `SyncToWorld{target.world().id()}`.
  The marker alone establishes a pair. Losing the Source, Filter match or required
  Param withdraws only an output previously published or synchronized by this
  trait. A manually inserted `Out` on a never-matched peer is left alone; once a
  row matches, even a manually inserted `Out` goes through `sync`. Neither skipping
  nor withdrawing an output destroys the peer or its other components.
  Resource extraction and custom `app::Extract<T>` reads do not require a marker.
- `target.extract(source)` establishes and repairs **entity identity** before
  running `ExtractSchedule`. It syncs existing outputs **during** the schedule.
  Output creation and withdrawal are structural commands: the default final
  apply publishes them before `extract` returns. If you disable final apply,
  apply that run's deferred buffers before starting another extraction on the
  same target. F does this in Render's `Begin` stage. Use `target.extract(source)`
  rather than running `ExtractSchedule` directly: the extraction callback
  maintains pairs and enforces this boundary. Do not loop extraction systems
  with unapplied buffers from the previous iteration. Hooks must not retain
  source items or references after returning.
- If `Schedule::needs_apply_deferred()` reports an unfinished apply boundary,
  `target.extract(source)` logs an error and skips the new run before changing
  pairs or reading source parameters. It does not apply old buffers for you.
  An executed deferred producer can still need an apply boundary even if it
  enqueued no commands, for example when the schedule aborts before final
  apply. After a failed apply, retry `Schedule::apply_deferred` successfully
  before extracting again. The O(1) status is for use between schedule
  operations, including after an exception, not while a schedule operation is
  running. It checks the schedule's producers, not either World's own queue.

### Reading entity pairs

`TargetEntity` on the source and `SourceEntity` on the target are read-only
QueryData. Each returns a value with `.world()` and `.id()`. The marker specifies
the requested destination; the pair represents the last synchronization.
A subsystem can opt its entities in using a required component:

```cpp
struct Renderable {};
void setup(epix::app::App& source, epix::app::App& target) {
    const auto world = target.world().id();
    source.world_mut().register_required_components_with<Renderable>(
        [world] { return epix::extract::SyncToWorld{world}; });
    auto e = source.world_mut().spawn(Renderable{}, Position{2.f}).id();
    auto logic = source.world_mut().spawn(Position{3.f}).id();
    target.extract(source);
    // Only e has a peer; an ordinary source Query still sees both.
}

void read_pairs(epix::ecs::WorldId world,
    epix::app::Extract<epix::ecs::Query<epix::extract::TargetEntity>> sources,
    epix::ecs::Query<epix::extract::SourceEntity> targets) {
    for (auto link : sources.iter()) {
        if (link.world() != world) continue;
        auto peer = targets.get(link.id());
        // peer->world() and peer->id() identify the source.
    }
}
```

Retarget with `entity.insert(SyncToWorld{other_id})`, not assignment through a
mutable reference: structural replacement runs the component hooks. The new target
may create its peer before the old target synchronizes and removes its copy.
Late cleanup cannot erase the new mapping. Removing the marker, clearing the source
or despawning it ends the pair. Clearing a target peer leaves the cleared entity
alive and unpaired; if still routed there, the next synchronization creates a fresh
peer. Interrupted detach notifications are retried at the next boundary.

## Setting up a custom sub-app

```cpp
struct RenderAppTag {};
AppLabel render_label{RenderAppTag{}};
inline struct ExtractScheduleTag {} ExtractSchedule;

App& render_app = app.sub_app_or_insert(render_label);
render_app
    .add_schedule(Schedule{ExtractSchedule})
    .set_extract_fn([](App& sub_app, World&) {
        sub_app.run_schedule(ExtractSchedule);
    });
```

`App::extract(source_app)` temporarily inserts `ExtractedWorld` into the
destination world, calls the configured extract function, and removes the
temporary resource afterward. Runners that pipeline sub-apps call this method
at the synchronization boundary.

If the callback throws, `App::extract` logs the exception and returns after
removing the temporary resource. The built-in renderer installs `ExtractPlugin`
on its `render::Render` target app.

## Using `Extract<T>`

```cpp
void extract_sprites(
    Extract<Query<Item<Entity, const Position&, const Sprite&>>> sprites,
    ResMut<ExtractedSprites> destination)
{
    for (auto&& [entity, position, sprite] : sprites.iter()) {
        destination->update(entity, position, sprite);
    }
}

render_app.add_systems(ExtractSchedule, into(extract_sprites));
```

`Extract<Query<...>>` reads the source world while the unwrapped
`ResMut<ExtractedSprites>` accesses the sub-app world. The same pattern works
for resources, events, and other non-deferred system parameters. `Extract<T>`
preserves the wrapped parameter's mutability: `Extract<ResMut<T>>` is valid and
mutates the source-world resource. Rendering code usually reads or takes data
and stores independent render-world state rather than retaining aliases.

## Constraints

- The destination app must be running inside `App::extract()` so its temporary
  `ExtractedWorld` resource exists.
- Deferred parameters are rejected. `Extract<Commands>` and
  `Extract<Deferred<...>>` throw during system initialization.
- Extracted and sub-app-local access belong to different worlds. They may refer
  to the same C++ type without representing the same storage.
- The source-world reference exists only during `App::extract()`. Do not retain
  references or parameter items after the extract system returns.
- `Extract<T>` publicly inherits the fetched `T` item, so its normal operations
  are available directly.
